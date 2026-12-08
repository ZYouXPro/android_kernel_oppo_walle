// SPDX-License-Identifier: GPL-2.0-only
/* Report the stock Martini RF cable detector to modem SMEM item 136. */
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/soc/qcom/smem.h>

struct martini_rf_info {
	u8 cable[4];
	u8 pds[4];
	u32 reserved[6];
};

struct martini_rf_cable {
	struct device *dev;
	struct gpio_desc *gpio;
	struct martini_rf_info *info;
	struct proc_dir_entry *proc;
};

static int martini_rf_cable_update(struct martini_rf_cable *rf)
{
	int value = gpiod_get_raw_value_cansleep(rf->gpio);

	if (value < 0)
		return value;
	/* Stock describes one cable detector and no PDS detectors. */
	WRITE_ONCE(rf->info->cable[0], value);
	WRITE_ONCE(rf->info->cable[1], 0xff);
	WRITE_ONCE(rf->info->cable[2], 0xff);
	WRITE_ONCE(rf->info->cable[3], 0xff);
	memset(rf->info->pds, 0xff, sizeof(rf->info->pds));
	wmb();
	dev_info(rf->dev, "Martini RF cable: gpio165=%d SMEM136 updated\n", value);
	return 0;
}

static irqreturn_t martini_rf_cable_irq(int irq, void *data)
{
	struct martini_rf_cable *rf = data;

	usleep_range(10000, 20000);
	martini_rf_cable_update(rf);
	return IRQ_HANDLED;
}

static int martini_rf_cable_show(struct seq_file *file, void *unused)
{
	struct martini_rf_cable *rf = file->private;

	seq_printf(file, "%u,%u,%u,%u\n", READ_ONCE(rf->info->cable[0]),
		   READ_ONCE(rf->info->cable[1]), READ_ONCE(rf->info->cable[2]),
		   READ_ONCE(rf->info->cable[3]));
	return 0;
}

static void martini_rf_cable_remove_proc(void *data)
{
	proc_remove(data);
}

static int martini_rf_cable_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct martini_rf_cable *rf;
	size_t size;
	int ret, irq;

	rf = devm_kzalloc(dev, sizeof(*rf), GFP_KERNEL);
	if (!rf)
		return -ENOMEM;
	rf->dev = dev;
	rf->gpio = devm_gpiod_get(dev, "cable", GPIOD_IN);
	if (IS_ERR(rf->gpio))
		return dev_err_probe(dev, PTR_ERR(rf->gpio), "RF detector GPIO unavailable\n");
	ret = qcom_smem_alloc(0, 136, sizeof(*rf->info));
	if (ret && ret != -EEXIST)
		return dev_err_probe(dev, ret, "RF SMEM allocation failed\n");
	rf->info = qcom_smem_get(0, 136, &size);
	if (IS_ERR(rf->info))
		return dev_err_probe(dev, PTR_ERR(rf->info), "RF SMEM unavailable\n");
	if (size < sizeof(*rf->info))
		return -EINVAL;
	dev_info(dev, "Martini RF cable: inherited SMEM=%02x,%02x,%02x,%02x size=%zu\n",
		 rf->info->cable[0], rf->info->cable[1], rf->info->cable[2],
		 rf->info->cable[3], size);
	ret = martini_rf_cable_update(rf);
	if (ret)
		return ret;
	rf->proc = proc_mkdir("oplus_rf", NULL);
	if (!rf->proc)
		return -ENOMEM;
	ret = devm_add_action_or_reset(dev, martini_rf_cable_remove_proc, rf->proc);
	if (ret)
		return ret;
	if (!proc_create_single_data("rf_cable", 0444, rf->proc,
				     martini_rf_cable_show, rf))
		return -ENOMEM;
	irq = gpiod_to_irq(rf->gpio);
	if (irq < 0)
		return irq;
	return devm_request_threaded_irq(dev, irq, NULL, martini_rf_cable_irq,
					 IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING |
					 IRQF_ONESHOT, dev_name(dev), rf);
}

static const struct of_device_id martini_rf_cable_match[] = {
	{ .compatible = "oneplus,martini-rf-cable" },
	{},
};
MODULE_DEVICE_TABLE(of, martini_rf_cable_match);

static struct platform_driver martini_rf_cable_driver = {
	.probe = martini_rf_cable_probe,
	.driver = {
		.name = "martini-rf-cable",
		.of_match_table = martini_rf_cable_match,
	},
};
module_platform_driver(martini_rf_cable_driver);
MODULE_LICENSE("GPL");
