// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm WCN6750 Bluetooth power controller (/dev/btpower + rfkill0) for SM7325.
 *
 * Drives BT_EN (GPIO85), SW_CTRL (GPIO86), and WCN6750 regulators with
 * stock Yupik voltage & load votes for vendor.qti.bluetooth@1.0-service.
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
#include <linux/rfkill.h>
#include <linux/uaccess.h>

#define BT_POWER_DISABLE		0
#define BT_POWER_ENABLE			1
#define BT_POWER_RETENTION		2

#define BT_CMD_SLIM_TEST		0xbfac
#define BT_CMD_PWR_CTRL			0xbfad
#define BT_CMD_CHIPSET_VERS		0xbfae
#define BT_CMD_GET_CHIPSET_ID		0xbfaf
#define BT_CMD_CHECK_SW_CTRL		0xbfb0
#define BT_CMD_GETVAL_POWER_SRCS	0xbfb1
#define BT_CMD_SET_IPA_TCS_INFO		0xbfc0

#define BTPOWER_MAX_PROP_SIZE		32
#define BTPOWER_SRC_ARRAY_LEN		32

struct wcn6750_vreg_cfg {
	const char *name;
	int min_uv;
	int max_uv;
	int load_ua;
};

static const struct wcn6750_vreg_cfg wcn6750_vregs[] = {
	{ "vddio",     1800000, 2000000,    5000 },
	{ "vddaon",     952000, 1120000,   26000 },
	{ "vddbtcxmx",  952000, 1120000,  126000 },
	{ "vddrfacmn",  952000, 1120000,   12500 },
	{ "vddrfa0p8",  952000, 1120000,  102000 },
	{ "vddrfa1p7", 1872000, 2040000,  302000 },
	{ "vddrfa1p2", 1272000, 1500000,  257000 },
	{ "vddrfa2p2", 2200000, 2210000, 1700000 },
	{ "vddasd",    2800000, 3544000,     200 },
};

struct sm7325_btpower {
	struct device *dev;
	struct miscdevice misc;
	struct rfkill *rfkill;
	struct mutex lock;
	struct gpio_desc *bt_en;
	struct gpio_desc *sw_ctrl;
	struct regulator *vregs[ARRAY_SIZE(wcn6750_vregs)];
	int pwr_state;
	u32 soc_id;
	bool vregs_on;
};

static struct sm7325_btpower *g_btpwr;

static int sm7325_btpower_enable_vregs(struct sm7325_btpower *bp)
{
	int i, ret;

	if (bp->vregs_on)
		return 0;

	for (i = 0; i < ARRAY_SIZE(wcn6750_vregs); i++) {
		const struct wcn6750_vreg_cfg *cfg = &wcn6750_vregs[i];
		struct regulator *reg = bp->vregs[i];

		ret = regulator_set_voltage(reg, cfg->min_uv, cfg->max_uv);
		if (ret) {
			dev_err(bp->dev, "%s set_voltage(%d,%d) failed: %d\n",
				cfg->name, cfg->min_uv, cfg->max_uv, ret);
			goto err_unwind;
		}
		if (cfg->load_ua) {
			ret = regulator_set_load(reg, cfg->load_ua);
			if (ret)
				dev_warn(bp->dev, "%s set_load(%d) failed: %d\n",
					 cfg->name, cfg->load_ua, ret);
		}
		ret = regulator_enable(reg);
		if (ret) {
			dev_err(bp->dev, "%s enable failed: %d\n", cfg->name, ret);
			goto err_unwind;
		}
	}

	bp->vregs_on = true;
	return 0;

err_unwind:
	while (--i >= 0) {
		regulator_disable(bp->vregs[i]);
		regulator_set_load(bp->vregs[i], 0);
		regulator_set_voltage(bp->vregs[i], 0, INT_MAX);
	}
	return ret;
}

static void sm7325_btpower_disable_vregs(struct sm7325_btpower *bp)
{
	int i;

	if (!bp->vregs_on)
		return;

	for (i = ARRAY_SIZE(wcn6750_vregs) - 1; i >= 0; i--) {
		regulator_disable(bp->vregs[i]);
		regulator_set_load(bp->vregs[i], 0);
		regulator_set_voltage(bp->vregs[i], 0, INT_MAX);
	}
	bp->vregs_on = false;
}

static int sm7325_btpower_set_locked(struct sm7325_btpower *bp, int mode)
{
	int ret;

	if (bp->pwr_state == mode)
		return 0;

	if (mode == BT_POWER_ENABLE) {
		ret = sm7325_btpower_enable_vregs(bp);
		if (ret)
			return ret;
		if (bp->bt_en) {
			gpiod_set_value_cansleep(bp->bt_en, 0);
			msleep(100);
			gpiod_set_value_cansleep(bp->bt_en, 1);
			msleep(100);
		}
		dev_info(bp->dev, "WCN6750 BT powered ON (sw_ctrl=%d)\n",
			 bp->sw_ctrl ? gpiod_get_value_cansleep(bp->sw_ctrl) : -1);
	} else if (mode == BT_POWER_RETENTION) {
		/*
		 * QTI BT HAL enters retention mode immediately after firmware
		 * download; keep BT_EN asserted and regulators enabled so the
		 * running WCN6750 firmware stays alive.
		 */
		dev_info(bp->dev, "WCN6750 BT retention mode (BT_EN stays high)\n");
	} else {
		if (bp->bt_en) {
			gpiod_set_value_cansleep(bp->bt_en, 0);
			msleep(100);
		}
		sm7325_btpower_disable_vregs(bp);
		dev_info(bp->dev, "WCN6750 BT powered OFF\n");
	}

	bp->pwr_state = mode;
	return 0;
}

static int sm7325_btpower_rfkill_set_block(void *data, bool blocked)
{
	struct sm7325_btpower *bp = data;
	int ret;

	mutex_lock(&bp->lock);
	ret = sm7325_btpower_set_locked(bp, blocked ? BT_POWER_DISABLE : BT_POWER_ENABLE);
	mutex_unlock(&bp->lock);
	return ret;
}

static const struct rfkill_ops sm7325_btpower_rfkill_ops = {
	.set_block = sm7325_btpower_rfkill_set_block,
};

static ssize_t extldo_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	return sysfs_emit(buf, "false\n");
}
static DEVICE_ATTR_RO(extldo);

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
	case BT_CMD_PWR_CTRL:
		ret = sm7325_btpower_set_locked(bp, (int)arg);
		break;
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
		int status[BTPOWER_SRC_ARRAY_LEN];
		int k, en = bp->bt_en ? gpiod_get_value_cansleep(bp->bt_en) : -2;
		int sw = bp->sw_ctrl ? gpiod_get_value_cansleep(bp->sw_ctrl) : -2;

		for (k = 0; k < BTPOWER_SRC_ARRAY_LEN; k++)
			status[k] = -2;
		status[0] = en;
		status[1] = sw;
		status[14] = en;
		status[15] = sw;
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

	for (i = 0; i < ARRAY_SIZE(wcn6750_vregs); i++) {
		bp->vregs[i] = devm_regulator_get(dev, wcn6750_vregs[i].name);
		if (IS_ERR(bp->vregs[i]))
			return dev_err_probe(dev, PTR_ERR(bp->vregs[i]),
					     "failed to get %s regulator\n",
					     wcn6750_vregs[i].name);
	}

	ret = device_create_file(dev, &dev_attr_extldo);
	if (ret)
		dev_warn(dev, "failed to create extldo sysfs: %d\n", ret);

	bp->rfkill = rfkill_alloc("bt_power", dev, RFKILL_TYPE_BLUETOOTH,
				  &sm7325_btpower_rfkill_ops, bp);
	if (!bp->rfkill) {
		device_remove_file(dev, &dev_attr_extldo);
		return -ENOMEM;
	}
	rfkill_init_sw_state(bp->rfkill, true);
	ret = rfkill_register(bp->rfkill);
	if (ret) {
		rfkill_destroy(bp->rfkill);
		device_remove_file(dev, &dev_attr_extldo);
		return dev_err_probe(dev, ret, "failed to register bt rfkill\n");
	}

	bp->misc.minor = MISC_DYNAMIC_MINOR;
	bp->misc.name = "btpower";
	bp->misc.fops = &sm7325_btpower_fops;

	ret = misc_register(&bp->misc);
	if (ret) {
		rfkill_unregister(bp->rfkill);
		rfkill_destroy(bp->rfkill);
		device_remove_file(dev, &dev_attr_extldo);
		return dev_err_probe(dev, ret, "failed to register /dev/btpower\n");
	}

	g_btpwr = bp;
	platform_set_drvdata(pdev, bp);
	dev_info(dev, "WCN6750 /dev/btpower + rfkill ready\n");
	return 0;
}

static void sm7325_btpower_remove(struct platform_device *pdev)
{
	struct sm7325_btpower *bp = platform_get_drvdata(pdev);

	g_btpwr = NULL;
	misc_deregister(&bp->misc);
	if (bp->rfkill) {
		rfkill_unregister(bp->rfkill);
		rfkill_destroy(bp->rfkill);
	}
	device_remove_file(&pdev->dev, &dev_attr_extldo);
	mutex_lock(&bp->lock);
	sm7325_btpower_set_locked(bp, BT_POWER_DISABLE);
	mutex_unlock(&bp->lock);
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

MODULE_DESCRIPTION("Qualcomm WCN6750 /dev/btpower + rfkill driver for SM7325");
MODULE_LICENSE("GPL");
