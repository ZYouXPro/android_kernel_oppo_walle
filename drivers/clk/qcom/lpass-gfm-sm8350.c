// SPDX-License-Identifier: GPL-2.0-only
/* SM8350 RX MCLK/NPL share one GFM selector. */
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>

#include <dt-bindings/clock/qcom,sm8350-lpass-rx-gfm.h>

#define RX_GFM_INPUTS 4
#define RX_GFM_ALL_INPUTS GENMASK(3, 0)

struct rx_gfm;

struct rx_gfm_clock {
	struct clk_hw hw;
	struct rx_gfm *gfm;
	unsigned int id;
};

struct rx_gfm {
	struct device *dev;
	void __iomem *selector;
	struct clk *inputs[RX_GFM_INPUTS];
	struct clk_bulk_data votes[2];
	struct rx_gfm_clock outputs[2];
	struct clk_hw_onecell_data *onecell;
	/* CCF prepare_lock serializes prepare, unprepare and parent changes. */
	unsigned int users;
	unsigned int held;
	unsigned int protected;
	u8 selected;
	bool changing;
	bool failed;
	bool votes_held;
	struct rx_gfm_recovery *recovery;
};

struct rx_gfm_recovery {
	struct rx_gfm *gfm;
	struct delayed_work work;
	spinlock_t lock;
	unsigned int delay;
	bool ready;
	bool stopping;
};

static void rx_gfm_queue_recovery(struct rx_gfm *gfm)
{
	struct rx_gfm_recovery *recovery = gfm->recovery;
	unsigned long flags;

	if (!recovery)
		return;
	spin_lock_irqsave(&recovery->lock, flags);
	if (recovery->ready && !recovery->stopping) {
		if (READ_ONCE(gfm->failed))
			mod_delayed_work(system_unbound_wq, &recovery->work,
					 msecs_to_jiffies(recovery->delay));
		else
			recovery->delay = 100;
	}
	spin_unlock_irqrestore(&recovery->lock, flags);
}

static void rx_gfm_recovery_work(struct work_struct *work)
{
	struct rx_gfm_recovery *recovery = container_of(to_delayed_work(work),
						struct rx_gfm_recovery, work);
	struct rx_gfm *gfm = recovery->gfm;
	struct clk *clk = gfm->outputs[LPASS_RX_GFM_MCLK].hw.clk;
	unsigned long flags;
	bool admitted;
	int ret;

	spin_lock_irqsave(&recovery->lock, flags);
	admitted = recovery->ready && !recovery->stopping;
	spin_unlock_irqrestore(&recovery->lock, flags);
	if (!admitted || !READ_ONCE(gfm->failed))
		return;

	/* Keep functional votes while CCF serializes the existing recovery
	 * with both coupled outputs. Never retire a live sibling here.
	 */
	ret = pm_runtime_resume_and_get(gfm->dev);
	if (ret >= 0) {
		if (READ_ONCE(gfm->failed)) {
			/* Use the provider handle; a new consumer pins our own module. */
			ret = clk_prepare_enable(clk);
			if (!ret)
				clk_disable_unprepare(clk);
		}
		pm_runtime_mark_last_busy(gfm->dev);
		pm_runtime_put_autosuspend(gfm->dev);
	}
	spin_lock_irqsave(&recovery->lock, flags);
	recovery->delay = READ_ONCE(gfm->failed) ?
		min(recovery->delay * 2, 2000U) : 100;
	spin_unlock_irqrestore(&recovery->lock, flags);
	rx_gfm_queue_recovery(gfm);
}

static void rx_gfm_recovery_stop(void *data)
{
	struct rx_gfm_recovery *recovery = data;
	unsigned long flags;

	spin_lock_irqsave(&recovery->lock, flags);
	recovery->stopping = true;
	recovery->ready = false;
	spin_unlock_irqrestore(&recovery->lock, flags);
	cancel_delayed_work_sync(&recovery->work);
}

#define to_rx_gfm_clock(_hw) container_of(_hw, struct rx_gfm_clock, hw)

/* TX core/NPL, RX core/NPL: the two verified input frequency families. */
static const unsigned long rx_gfm_rates[] = { 19200000, 22579200 };
static const char * const rx_gfm_input_names[] = {
	"tx-mclk", "tx-npl", "rx-mclk", "rx-npl",
};

static void rx_gfm_release_inputs(struct rx_gfm *gfm, unsigned int mask)
{
	int i;

	for (i = RX_GFM_INPUTS - 1; i >= 0; i--) {
		if (!(mask & gfm->held & BIT(i)))
			continue;
		clk_disable_unprepare(gfm->inputs[i]);
		gfm->held &= ~BIT(i);
	}
}

static int rx_gfm_enable_inputs(struct rx_gfm *gfm)
{
	unsigned int acquired = 0;
	int i, ret;

	for (i = 0; i < RX_GFM_INPUTS; i++) {
		if (gfm->held & BIT(i))
			continue;
		ret = clk_prepare_enable(gfm->inputs[i]);
		if (ret) {
			rx_gfm_release_inputs(gfm, acquired);
			return ret;
		}
		gfm->held |= BIT(i);
		acquired |= BIT(i);
	}
	return 0;
}

static int rx_gfm_write_selector(struct rx_gfm *gfm, u8 index)
{
	/* Stock writes full words 0/1, with both core/NPL pairs running. */
	if (index > 1 || !gfm->votes_held || gfm->held != RX_GFM_ALL_INPUTS)
		return -EINVAL;
	writel(index, gfm->selector);
	return readl(gfm->selector) == index ? 0 : -EIO;
}

static int rx_gfm_stop(struct rx_gfm *gfm)
{
	int ret;

	if (!gfm->held)
		return 0;
	ret = rx_gfm_enable_inputs(gfm);
	if (!ret)
		ret = rx_gfm_write_selector(gfm, 0);
	if (ret) {
		/* unprepare cannot return errors; retain power until stop succeeds. */
		gfm->failed = true;
		return ret;
	}
	rx_gfm_release_inputs(gfm, RX_GFM_ALL_INPUTS);
	return 0;
}

/* Called under CCF prepare_lock, before acquiring a new output vote. */
static int rx_gfm_recover(struct rx_gfm *gfm)
{
	int ret;

	if (!gfm->failed)
		return 0;
	/* Neither a live peer nor a nested parent change can be retired here. */
	if (gfm->users || gfm->changing)
		return -EBUSY;
	ret = rx_gfm_stop(gfm);
	if (ret)
		return ret;
	gfm->failed = false;
	return 0;
}

static int rx_gfm_prepare(struct clk_hw *hw)
{
	struct rx_gfm *gfm = to_rx_gfm_clock(hw)->gfm;
	int ret;

	ret = rx_gfm_recover(gfm);
	if (ret)
		return ret;
	if (gfm->changing)
		return -EBUSY;
	if (gfm->users) {
		gfm->users++;
		return 0;
	}
	ret = rx_gfm_enable_inputs(gfm);
	if (ret)
		return ret;
	ret = rx_gfm_write_selector(gfm, gfm->selected);
	if (ret) {
		rx_gfm_stop(gfm);
		return ret;
	}
	/* Keep the selected pair, release the temporary switch-over pair. */
	rx_gfm_release_inputs(gfm, 3U << (2 * !gfm->selected));
	gfm->users = 1;
	return 0;
}

static void rx_gfm_unprepare(struct clk_hw *hw)
{
	struct rx_gfm *gfm = to_rx_gfm_clock(hw)->gfm;
	int ret;

	if (WARN_ON(!gfm->users))
		return;
	if (--gfm->users)
		return;
	ret = rx_gfm_stop(gfm);
	if (ret)
		dev_err(gfm->dev, "RX GFM shutdown failed: %d\n", ret);
}

static u8 rx_gfm_get_parent(struct clk_hw *hw)
{
	/* Hardware is parked on TX when idle and restored at prepare. */
	return to_rx_gfm_clock(hw)->gfm->selected;
}

static int rx_gfm_set_parent(struct clk_hw *hw, u8 index)
{
	struct rx_gfm_clock *clock = to_rx_gfm_clock(hw);
	struct rx_gfm *gfm = clock->gfm;
	struct clk_hw *other = &gfm->outputs[!clock->id].hw;
	struct clk_hw *parent;
	int ret, stop_ret;

	if (index > 1)
		return -EINVAL;
	ret = rx_gfm_recover(gfm);
	if (ret)
		return ret;
	if (gfm->users)
		return -EBUSY;
	/* The nested sibling change uses the full CCF checks and notifications. */
	if (gfm->changing)
		return 0;
	parent = clk_hw_get_parent_by_index(other, index);
	if (!parent)
		return -ENODEV;

	ret = rx_gfm_enable_inputs(gfm);
	if (ret)
		return ret;
	ret = rx_gfm_write_selector(gfm, index);
	stop_ret = rx_gfm_stop(gfm);
	if (ret || stop_ret)
		return ret ? ret : stop_ret;

	/*
	 * Both outputs are unprepared. Unlike clk_hw_reparent(), this respects
	 * a sibling rate-exclusivity claim or a notifier veto. No parent votes
	 * need migrating. If it fails, CCF rolls back the requesting output.
	 */
	gfm->changing = true;
	ret = clk_hw_set_parent(other, parent);
	gfm->changing = false;
	if (ret)
		return ret > 0 ? -EBUSY : ret;
	gfm->selected = index;
	return 0;
}

static int rx_gfm_determine_rate(struct clk_hw *hw, struct clk_rate_request *req)
{
	struct rx_gfm *gfm = to_rx_gfm_clock(hw)->gfm;
	struct clk_hw *parent;
	unsigned int index;

	for (index = 0; index < ARRAY_SIZE(rx_gfm_rates); index++)
		if (req->rate == rx_gfm_rates[index])
			break;
	if (index == ARRAY_SIZE(rx_gfm_rates) || req->rate < req->min_rate ||
	    req->rate > req->max_rate)
		return -EINVAL;
	/*
	 * CCF clk_change_rate() ignores a set_parent callback's error. Require
	 * explicit clk_set_parent(), which propagates clock/vote/MMIO failures.
	 */
	if (index != gfm->selected)
		return -EINVAL;
	if (gfm->failed)
		return -EIO;
	parent = clk_hw_get_parent_by_index(hw, index);
	if (!parent || clk_hw_get_rate(parent) != req->rate)
		return -EINVAL;
	req->best_parent_hw = parent;
	req->best_parent_rate = req->rate;
	return 0;
}

static int rx_gfm_prepare_recovery(struct clk_hw *hw)
{
	struct rx_gfm *gfm = to_rx_gfm_clock(hw)->gfm;
	int ret = rx_gfm_prepare(hw);

	rx_gfm_queue_recovery(gfm);
	return ret;
}

static void rx_gfm_unprepare_recovery(struct clk_hw *hw)
{
	struct rx_gfm *gfm = to_rx_gfm_clock(hw)->gfm;

	rx_gfm_unprepare(hw);
	rx_gfm_queue_recovery(gfm);
}

static int rx_gfm_set_parent_recovery(struct clk_hw *hw, u8 index)
{
	struct rx_gfm *gfm = to_rx_gfm_clock(hw)->gfm;
	int ret = rx_gfm_set_parent(hw, index);

	rx_gfm_queue_recovery(gfm);
	return ret;
}

static const struct clk_ops rx_gfm_ops = {
	.prepare = rx_gfm_prepare_recovery,
	.unprepare = rx_gfm_unprepare_recovery,
	.get_parent = rx_gfm_get_parent,
	.set_parent = rx_gfm_set_parent_recovery,
	.determine_rate = rx_gfm_determine_rate,
};

static int rx_gfm_runtime_resume(struct device *dev)
{
	struct rx_gfm *gfm = dev_get_drvdata(dev);
	int ret;

	ret = clk_bulk_prepare_enable(ARRAY_SIZE(gfm->votes), gfm->votes);
	if (ret)
		return ret;
	gfm->votes_held = true;
	return 0;
}

static int rx_gfm_runtime_suspend(struct device *dev)
{
	struct rx_gfm *gfm = dev_get_drvdata(dev);

	if (gfm->failed || gfm->held || gfm->users)
		return -EBUSY;
	clk_bulk_disable_unprepare(ARRAY_SIZE(gfm->votes), gfm->votes);
	gfm->votes_held = false;
	return 0;
}

static void rx_gfm_cleanup(void *data)
{
	struct rx_gfm *gfm = data;
	int i, ret;

	/* Output clocks and OF provider have already been withdrawn. */
	pm_runtime_disable(gfm->dev);
	if (gfm->held) {
		ret = rx_gfm_stop(gfm);
		if (ret)
			dev_err(gfm->dev, "Final RX GFM shutdown failed: %d\n", ret);
		rx_gfm_release_inputs(gfm, RX_GFM_ALL_INPUTS);
	}
	if (gfm->votes_held) {
		clk_bulk_disable_unprepare(ARRAY_SIZE(gfm->votes), gfm->votes);
		gfm->votes_held = false;
	}
	pm_runtime_set_suspended(gfm->dev);
	for (i = RX_GFM_INPUTS - 1; i >= 0; i--)
		if (gfm->protected & BIT(i))
			clk_rate_exclusive_put(gfm->inputs[i]);
}

static int rx_gfm_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct clk_parent_data parents[2];
	struct clk_init_data init = {};
	struct rx_gfm *gfm;
	unsigned int i;
	int ret;

	gfm = devm_kzalloc(dev, sizeof(*gfm), GFP_KERNEL);
	if (!gfm)
		return -ENOMEM;
	gfm->dev = dev;
	gfm->recovery = devm_kzalloc(dev, sizeof(*gfm->recovery), GFP_KERNEL);
	if (!gfm->recovery)
		return -ENOMEM;
	gfm->recovery->gfm = gfm;
	gfm->recovery->delay = 100;
	spin_lock_init(&gfm->recovery->lock);
	INIT_DELAYED_WORK(&gfm->recovery->work, rx_gfm_recovery_work);
	gfm->selector = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(gfm->selector))
		return PTR_ERR(gfm->selector);
	for (i = 0; i < RX_GFM_INPUTS; i++) {
		gfm->inputs[i] = devm_clk_get(dev, rx_gfm_input_names[i]);
		if (IS_ERR(gfm->inputs[i]))
			return dev_err_probe(dev, PTR_ERR(gfm->inputs[i]),
					     "Missing %s clock\n", rx_gfm_input_names[i]);
	}
	gfm->votes[0].id = "macro";
	gfm->votes[1].id = "dcodec";
	ret = devm_clk_bulk_get(dev, ARRAY_SIZE(gfm->votes), gfm->votes);
	if (ret)
		return dev_err_probe(dev, ret, "Missing hardware vote clocks\n");
	gfm->onecell = devm_kzalloc(dev, struct_size(gfm->onecell, hws, 2), GFP_KERNEL);
	if (!gfm->onecell)
		return -ENOMEM;
	gfm->onecell->num = 2;
	dev_set_drvdata(dev, gfm);
	pm_runtime_enable(dev);
	ret = devm_add_action_or_reset(dev, rx_gfm_cleanup, gfm);
	if (ret)
		return ret;

	for (i = 0; i < RX_GFM_INPUTS; i++) {
		/*
		 * Q6AFE rate clocks must have CLK_SET_RATE_GATE: its lock-protected
		 * check also closes the race between this check and the rate claim.
		 */
		if (clk_hw_is_prepared(__clk_get_hw(gfm->inputs[i])) &&
		    clk_get_rate(gfm->inputs[i]) != rx_gfm_rates[i / 2])
			return -EBUSY;
		ret = clk_set_rate_exclusive(gfm->inputs[i], rx_gfm_rates[i / 2]);
		if (ret)
			return ret;
		gfm->protected |= BIT(i);
	}
	for (i = 0; i < 2; i++) {
		struct rx_gfm_clock *clock = &gfm->outputs[i];

		clock->gfm = gfm;
		clock->id = i;
		parents[0] = (struct clk_parent_data){ .hw = __clk_get_hw(gfm->inputs[i]) };
		parents[1] = (struct clk_parent_data){ .hw = __clk_get_hw(gfm->inputs[i + 2]) };
		init.name = devm_kasprintf(dev, GFP_KERNEL, "%s-%s", dev_name(dev),
					   i == LPASS_RX_GFM_MCLK ? "mclk" : "npl");
		if (!init.name)
			return -ENOMEM;
		init.ops = &rx_gfm_ops;
		init.flags = CLK_SET_PARENT_GATE | CLK_SET_RATE_GATE |
			     CLK_SET_RATE_NO_REPARENT;
		init.parent_data = parents;
		init.num_parents = ARRAY_SIZE(parents);
		clock->hw.init = &init;
		ret = devm_clk_hw_register(dev, &clock->hw);
		if (ret) {
			/* martini_gfm_probe_retry: DSP service can still be starting. */
			if (ret == -ETIMEDOUT || ret == -EINVAL || ret == -EAGAIN)
				ret = -EPROBE_DEFER;
			return dev_err_probe(dev, ret, "RX GFM output registration failed\n");
		}
		gfm->onecell->hws[i] = &clock->hw;
	}
	ret = devm_add_action_or_reset(dev, rx_gfm_recovery_stop, gfm->recovery);
	if (ret)
		return ret;
	ret = devm_of_clk_add_hw_provider(dev, of_clk_hw_onecell_get, gfm->onecell);
	if (ret)
		return ret;
	spin_lock_irq(&gfm->recovery->lock);
	gfm->recovery->ready = true;
	spin_unlock_irq(&gfm->recovery->lock);
	rx_gfm_queue_recovery(gfm);
	return 0;
}

static const struct of_device_id rx_gfm_match[] = {
	{ .compatible = "qcom,sm8350-lpass-rx-gfm" },
	{ }
};
MODULE_DEVICE_TABLE(of, rx_gfm_match);

static const struct dev_pm_ops rx_gfm_pm_ops = {
	RUNTIME_PM_OPS(rx_gfm_runtime_suspend, rx_gfm_runtime_resume, NULL)
};

static struct platform_driver rx_gfm_driver = {
	.probe = rx_gfm_probe,
	.driver = {
		.name = "sm8350-lpass-rx-gfm",
		.of_match_table = rx_gfm_match,
		.pm = pm_ptr(&rx_gfm_pm_ops),
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(rx_gfm_driver);

MODULE_DESCRIPTION("SM8350 coupled RX GFM clocks");
MODULE_LICENSE("GPL");
