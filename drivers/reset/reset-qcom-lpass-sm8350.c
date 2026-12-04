// SPDX-License-Identifier: GPL-2.0-only
/* SM8350 LPASS SoundWire clock-gating initialization. */

#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/reset-controller.h>

#include <dt-bindings/reset/qcom,sm8350-lpass-audio.h>

#define LPASS_SWR_HW_CTL	BIT(1)

struct sm8350_lpass_reset {
	struct reset_controller_dev rcdev;
	struct regmap *regmap;
};

static const unsigned int sm8350_lpass_cgcr[] = {
	[LPASS_AUDIO_SWR_RX_CGCR] = 0xa0,
	[LPASS_AUDIO_SWR_TX_CGCR] = 0xa8,
	[LPASS_AUDIO_SWR_WSA_CGCR] = 0xb0,
};

static int sm8350_lpass_swr_reset(struct reset_controller_dev *rcdev,
				unsigned long id)
{
	struct sm8350_lpass_reset *rst = container_of(rcdev,
						struct sm8350_lpass_reset, rcdev);
	unsigned int value;
	int ret;

	if (id >= ARRAY_SIZE(sm8350_lpass_cgcr))
		return -EINVAL;

	/*
	 * The SoundWire consumer holds its interface clock here. Like the
	 * SM8350 firmware-backed audio driver, disable hardware clock gating
	 * before starting the link. This is not a reset of the LPASS DSP.
	 * Preserve the other CSR bits and do not pulse HW_CTL high.
	 */
	ret = regmap_write_bits(rst->regmap, sm8350_lpass_cgcr[id],
				LPASS_SWR_HW_CTL, 0);
	if (ret)
		return ret;

	usleep_range(500, 505);

	ret = regmap_read(rst->regmap, sm8350_lpass_cgcr[id], &value);
	if (ret)
		return ret;
	if (value & LPASS_SWR_HW_CTL)
		return -EIO;

	return 0;
}

static const struct reset_control_ops sm8350_lpass_reset_ops = {
	.reset = sm8350_lpass_swr_reset,
};

static const struct regmap_config sm8350_lpass_reset_regmap_config = {
	.reg_bits = 32,
	.reg_stride = 4,
	.val_bits = 32,
	.fast_io = true,
	.max_register = 0xb0,
};

static int sm8350_lpass_reset_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct sm8350_lpass_reset *rst;
	void __iomem *base;

	rst = devm_kzalloc(dev, sizeof(*rst), GFP_KERNEL);
	if (!rst)
		return -ENOMEM;

	base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(base))
		return PTR_ERR(base);

	rst->regmap = devm_regmap_init_mmio(dev, base,
					  &sm8350_lpass_reset_regmap_config);
	if (IS_ERR(rst->regmap))
		return PTR_ERR(rst->regmap);

	rst->rcdev.owner = THIS_MODULE;
	rst->rcdev.ops = &sm8350_lpass_reset_ops;
	rst->rcdev.nr_resets = ARRAY_SIZE(sm8350_lpass_cgcr);
	rst->rcdev.of_node = dev->of_node;

	return devm_reset_controller_register(dev, &rst->rcdev);
}

static const struct of_device_id sm8350_lpass_reset_match[] = {
	{ .compatible = "qcom,sm8350-lpass-audio-reset" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm8350_lpass_reset_match);

static struct platform_driver sm8350_lpass_reset_driver = {
	.probe = sm8350_lpass_reset_probe,
	.driver = {
		.name = "qcom-sm8350-lpass-audio-reset",
		.of_match_table = sm8350_lpass_reset_match,
	},
};
module_platform_driver(sm8350_lpass_reset_driver);

MODULE_DESCRIPTION("Qualcomm SM8350 LPASS SoundWire clock-gating reset");
MODULE_LICENSE("GPL");
