// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm WCN6750 Bluetooth power controller (/dev/btpower) for SM7325.
 *
 * Drives BT_EN (GPIO85), SW_CTRL (GPIO86), and WCN6750 regulators on
 * BT_CMD_PWR_CTRL ioctls from vendor.qti.bluetooth@1.0-service.
 */

#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/uaccess.h>

#define BT_CMD_SLIM_TEST		0xbfac
#define BT_CMD_PWR_CTRL			0xbfad
#define BT_CMD_CHIPSET_VERS		0xbfae
#define BT_CMD_GET_CHIPSET_ID		0xbfaf
#define BT_CMD_CHECK_SW_CTRL		0xbfb0
#define BT_CMD_GETVAL_POWER_SRCS	0xbfb1
#define BT_CMD_SET_IPA_TCS_INFO		0xbfc0

#define BTPOWER_MAX_PROP_SIZE		32
#define BTPOWER_SRC_ARRAY_LEN		32

static const char * const wcn6750_vreg_names[] = {
	"vddio",
	"vddaon",
	"vddbtcxmx",
	"vddrfacmn",
	"vddrfa0p8",
	"vddrfa1p7",
	"vddrfa1p2",
	"vddrfa2p2",
	"vddasd",
};

struct sm7325_btpower {
	struct device *dev;
	struct miscdevice misc;
	struct mutex lock;
	struct gpio_desc *bt_en;
	struct gpio_desc *sw_ctrl;
	struct regulator_bulk_data vregs[ARRAY_SIZE(wcn6750_vreg_names)];
	int pwr_state;
	u32 soc_id;
	bool vregs_on;
};

static struct sm7325_btpower *g_btpwr;

static int sm7325_btpower_set(struct sm7325_btpower *bp, int on)
{
	int ret = 0;

	if (on == 1) {
		if (!bp->vregs_on) {
			ret = regulator_bulk_enable(ARRAY_SIZE(bp->vregs), bp->vregs);
			if (ret) {
				dev_err(bp->dev, "regulator_bulk_enable failed: %d\n", ret);
				return ret;
			}
			bp->vregs_on = true;
		}
		if (bp->bt_en) {
			gpiod_set_value_cansleep(bp->bt_en, 0);
			msleep(50);
			gpiod_set_value_cansleep(bp->bt_en, 1);
			msleep(100);
		}
		dev_info(bp->dev, "WCN6750 BT powered ON (sw_ctrl=%d)\n",
			 bp->sw_ctrl ? gpiod_get_value_cansleep(bp->sw_ctrl) : -1);
	} else {
		if (bp->bt_en) {
			gpiod_set_value_cansleep(bp->bt_en, 0);
			msleep(100);
		}
		if (bp->vregs_on) {
			regulator_bulk_disable(ARRAY_SIZE(bp->vregs), bp->vregs);
			bp->vregs_on = false;
		}
		dev_info(bp->dev, "WCN6750 BT powered OFF\n");
	}

	return 0;
}

static long sm7325_btpower_ioctl(struct file *file, unsigned int cmd,
				 unsigned long arg)
{
	struct sm7325_btpower *bp = g_btpwr;
	int ret = 0;

	if (!bp)
		return -ENODEV;

	mutex_lock(&bp->lock);
	switch (cmd) {
	case BT_CMD_SLIM_TEST:
	case BT_CMD_SET_IPA_TCS_INFO:
		ret = 0;
		break;
	case BT_CMD_PWR_CTRL: {
		int pwr_ctrl = (int)arg;

		if (bp->pwr_state != pwr_ctrl) {
			ret = sm7325_btpower_set(bp, pwr_ctrl);
			if (!ret)
				bp->pwr_state = pwr_ctrl;
		}
		break;
	}
	case BT_CMD_CHIPSET_VERS:
		bp->soc_id = (u32)arg;
		dev_info(bp->dev, "BT chipset version: 0x%08x\n", bp->soc_id);
		break;
	case BT_CMD_GET_CHIPSET_ID: {
		char compat[BTPOWER_MAX_PROP_SIZE] = "qcom,wcn6750-bt";

		if (copy_to_user((void __user *)arg, compat, sizeof(compat)))
			ret = -EFAULT;
		break;
	}
	case BT_CMD_CHECK_SW_CTRL:
		if (bp->sw_ctrl) {
			int val = gpiod_get_value_cansleep(bp->sw_ctrl);

			dev_info(bp->dev, "BT_CMD_CHECK_SW_CTRL=%d\n", val);
		}
		break;
	case BT_CMD_GETVAL_POWER_SRCS: {
		int status[BTPOWER_SRC_ARRAY_LEN] = { 0 };

		if (bp->bt_en)
			status[0] = gpiod_get_value_cansleep(bp->bt_en);
		if (bp->sw_ctrl)
			status[1] = gpiod_get_value_cansleep(bp->sw_ctrl);
		if (copy_to_user((void __user *)arg, status, sizeof(status)))
			ret = -EFAULT;
		break;
	}
	default:
		ret = -ENOIOCTLCMD;
		break;
	}
	mutex_unlock(&bp->lock);
	return ret;
}

static const struct file_operations sm7325_btpower_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = sm7325_btpower_ioctl,
	.compat_ioctl = sm7325_btpower_ioctl,
};

static int sm7325_btpower_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct sm7325_btpower *bp;
	int i, ret;

	bp = devm_kzalloc(dev, sizeof(*bp), GFP_KERNEL);
	if (!bp)
		return -ENOMEM;

	bp->dev = dev;
	mutex_init(&bp->lock);

	bp->bt_en = devm_gpiod_get_optional(dev, "enable", GPIOD_OUT_LOW);
	if (IS_ERR(bp->bt_en))
		return dev_err_probe(dev, PTR_ERR(bp->bt_en), "failed to get enable gpio\n");

	bp->sw_ctrl = devm_gpiod_get_optional(dev, "swctrl", GPIOD_IN);
	if (IS_ERR(bp->sw_ctrl))
		return dev_err_probe(dev, PTR_ERR(bp->sw_ctrl), "failed to get swctrl gpio\n");

	for (i = 0; i < ARRAY_SIZE(wcn6750_vreg_names); i++)
		bp->vregs[i].supply = wcn6750_vreg_names[i];

	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(bp->vregs), bp->vregs);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get WCN6750 BT regulators\n");

	bp->misc.minor = MISC_DYNAMIC_MINOR;
	bp->misc.name = "btpower";
	bp->misc.fops = &sm7325_btpower_fops;

	ret = misc_register(&bp->misc);
	if (ret)
		return dev_err_probe(dev, ret, "failed to register /dev/btpower\n");

	g_btpwr = bp;
	platform_set_drvdata(pdev, bp);
	dev_info(dev, "WCN6750 /dev/btpower ready\n");
	return 0;
}

static void sm7325_btpower_remove(struct platform_device *pdev)
{
	struct sm7325_btpower *bp = platform_get_drvdata(pdev);

	g_btpwr = NULL;
	misc_deregister(&bp->misc);
	if (bp->pwr_state)
		sm7325_btpower_set(bp, 0);
}

static const struct of_device_id sm7325_btpower_of_match[] = {
	{ .compatible = "qcom,wcn6750-btpower" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm7325_btpower_of_match);

static struct platform_driver sm7325_btpower_driver = {
	.driver = {
		.name = "sm7325-btpower",
		.of_match_table = sm7325_btpower_of_match,
	},
	.probe = sm7325_btpower_probe,
	.remove = sm7325_btpower_remove,
};
module_platform_driver(sm7325_btpower_driver);

MODULE_DESCRIPTION("Qualcomm WCN6750 /dev/btpower driver for SM7325");
MODULE_LICENSE("GPL");
