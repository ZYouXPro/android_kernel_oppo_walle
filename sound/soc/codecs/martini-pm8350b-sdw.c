// SPDX-License-Identifier: GPL-2.0

#include <linux/device.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/soundwire/sdw.h>
#include <linux/soundwire/sdw_type.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

struct martini_pm8350b {
	struct device *dev;
	struct sdw_slave *slave;
	struct regmap *regmap;
	struct delayed_work probe_work;
	u32 address;
};

static const u32 martini_probe_regs[] = {
	0x0040, 0x0044,
	0x2000,
	0x3000, 0x3008,
	0xf808, 0xf846,
	0xf908, 0xf946,
	0xfa08, 0xfa46,
	0x3804, 0x3808, 0x3809, 0x380c,
	0x3840, 0x3841, 0x3844, 0x3846, 0x3847, 0x3850, 0x385a,
	0x3904, 0x3908, 0x3909, 0x390c,
	0x3940, 0x3941, 0x3944, 0x3946, 0x3947, 0x3950, 0x395a,
	0x3a04, 0x3a08, 0x3a09, 0x3a0c,
	0x3a40, 0x3a41, 0x3a44, 0x3a46, 0x3a47, 0x3a50, 0x3a5a,
};

static const u32 martini_page_dump_offsets[] = {
	0x04, 0x05, 0x08, 0x09, 0x0c,
	0x40, 0x41, 0x44, 0x46, 0x47,
	0x50, 0x5f, 0x60, 0x65, 0x70, 0x78, 0xd0,
};

static ssize_t martini_probe_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct martini_pm8350b *priv = dev_get_drvdata(dev);
	ssize_t count = 0;
	unsigned int value;
	int ret;
	int i;

	for (i = 0; i < ARRAY_SIZE(martini_probe_regs) && count < PAGE_SIZE; i++) {
		u32 address = martini_probe_regs[i];

		ret = regmap_read(priv->regmap, address, &value);
		count += scnprintf(buf + count, PAGE_SIZE - count,
				   "0x%04x 0x%02x %d\n",
				   address, ret ? 0 : value, ret);
	}

	return count;
}

static ssize_t martini_address_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct martini_pm8350b *priv = dev_get_drvdata(dev);

	return sysfs_emit(buf, "0x%04x\n", priv->address);
}

static ssize_t martini_address_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct martini_pm8350b *priv = dev_get_drvdata(dev);
	u32 address;
	int ret;

	ret = kstrtou32(buf, 0, &address);
	if (ret)
		return ret;
	if (address > 0xffff)
		return -ERANGE;

	priv->address = address;
	return count;
}

static ssize_t martini_value_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct martini_pm8350b *priv = dev_get_drvdata(dev);
	unsigned int value;
	int ret;

	ret = regmap_read(priv->regmap, priv->address, &value);
	if (ret)
		return ret;

	return sysfs_emit(buf, "0x%02x\n", value);
}

static ssize_t martini_write_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct martini_pm8350b *priv = dev_get_drvdata(dev);
	u32 address;
	u32 value;
	int ret;

	ret = sscanf(buf, "%x %x", &address, &value);
	if (ret != 2)
		return -EINVAL;
	if (address > 0xffff || value > 0xff)
		return -ERANGE;

	ret = regmap_write(priv->regmap, address, value);
	if (ret)
		return ret;

	return count;
}

static DEVICE_ATTR_RO(martini_probe);
static DEVICE_ATTR_RW(martini_address);
static DEVICE_ATTR_RO(martini_value);
static DEVICE_ATTR_WO(martini_write);

static struct attribute *martini_pm8350b_attrs[] = {
	&dev_attr_martini_probe.attr,
	&dev_attr_martini_address.attr,
	&dev_attr_martini_value.attr,
	&dev_attr_martini_write.attr,
	NULL,
};
ATTRIBUTE_GROUPS(martini_pm8350b);

static void martini_pm8350b_probe_work(struct work_struct *work)
{
	struct martini_pm8350b *priv = container_of(to_delayed_work(work),
						   struct martini_pm8350b,
						   probe_work);
	unsigned long timeout;
	unsigned int value;
	int ret;
	int i;
	int matches = 0;

	timeout = wait_for_completion_timeout(&priv->slave->enumeration_complete,
					      msecs_to_jiffies(8000));
	if (!timeout) {
		pr_alert("martini_sdw_bias: enumeration timeout\n");
		return;
	}
	pr_alert("martini_sdw_bias: enumerated dev_num=%u status=%u\n",
		 priv->slave->dev_num, priv->slave->status);

	timeout = wait_for_completion_timeout(&priv->slave->initialization_complete,
					      msecs_to_jiffies(8000));
	if (!timeout)
		pr_alert("martini_sdw_bias: initialization timeout\n");
	else
		pr_alert("martini_sdw_bias: initialization complete status=%u\n",
			 priv->slave->status);

	for (i = 0; i < ARRAY_SIZE(martini_probe_regs); i++) {
		u32 address = martini_probe_regs[i];

		ret = regmap_read(priv->regmap, address, &value);
		if (ret) {
			pr_alert("martini_sdw_bias: reg=0x%04x read=%d\n",
				 address, ret);
			continue;
		}
		pr_alert("martini_sdw_bias: reg=0x%04x val=0x%02x\n",
			 address, value);
	}

	for (i = 0; i <= 0xff; i++) {
		u32 base = i << 8;
		u32 offset;
		int j;

		ret = regmap_read(priv->regmap, base + 0x04, &value);
		if (ret || (value != 0x20 && value != 0x24 && value != 0x2c))
			continue;

		matches++;
		pr_alert("martini_sdw_bias: peripheral page=0x%04x type=0x%02x\n",
			 base, value);
		for (j = 0; j < ARRAY_SIZE(martini_page_dump_offsets); j++) {
			offset = martini_page_dump_offsets[j];
			ret = regmap_read(priv->regmap, base + offset, &value);
			if (ret)
				pr_alert("martini_sdw_bias: page=0x%04x off=0x%02x read=%d\n",
					 base, offset, ret);
			else
				pr_alert("martini_sdw_bias: page=0x%04x off=0x%02x val=0x%02x\n",
					 base, offset, value);
		}
	}
	pr_alert("martini_sdw_bias: peripheral scan complete matches=%d\n",
		 matches);
}

static int martini_pm8350b_probe(struct sdw_slave *slave,
				 const struct sdw_device_id *id)
{
	static const struct regmap_config config = {
		.reg_bits = 32,
		.val_bits = 8,
		.cache_type = REGCACHE_NONE,
	};
	struct martini_pm8350b *priv;
	int ret;

	priv = devm_kzalloc(&slave->dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dev = &slave->dev;
	priv->slave = slave;
	priv->address = 0x2000;
	INIT_DELAYED_WORK(&priv->probe_work, martini_pm8350b_probe_work);
	priv->regmap = devm_regmap_init_sdw(slave, &config);
	if (IS_ERR(priv->regmap))
		return dev_err_probe(priv->dev, PTR_ERR(priv->regmap),
				     "failed to initialize SoundWire regmap\n");

	dev_set_drvdata(priv->dev, priv);
	ret = device_add_groups(priv->dev, martini_pm8350b_groups);
	if (ret)
		return ret;
	ret = sysfs_chmod_file(&priv->dev->kobj,
			       &dev_attr_martini_address.attr, 0666);
	if (ret)
		dev_warn(priv->dev, "cannot expose martini_address: %d\n", ret);
	ret = sysfs_chmod_file(&priv->dev->kobj,
			       &dev_attr_martini_write.attr, 0222);
	if (ret)
		dev_warn(priv->dev, "cannot expose martini_write: %d\n", ret);

	pr_alert("martini_sdw_bias: bound %s\n", dev_name(priv->dev));
	schedule_delayed_work(&priv->probe_work, msecs_to_jiffies(100));

	return 0;
}

static int martini_pm8350b_remove(struct sdw_slave *slave)
{
	struct martini_pm8350b *priv = dev_get_drvdata(&slave->dev);

	cancel_delayed_work_sync(&priv->probe_work);
	device_remove_groups(&slave->dev, martini_pm8350b_groups);
	return 0;
}

static const struct sdw_device_id martini_pm8350b_id[] = {
	SDW_SLAVE_ENTRY(0x0217, 0xf001, 0),
	{},
};
MODULE_DEVICE_TABLE(sdw, martini_pm8350b_id);

static struct sdw_driver martini_pm8350b_driver = {
	.probe = martini_pm8350b_probe,
	.remove = martini_pm8350b_remove,
	.id_table = martini_pm8350b_id,
	.driver = {
		.name = "martini-pm8350b-sdw",
	},
};
module_sdw_driver(martini_pm8350b_driver);

MODULE_DESCRIPTION("Martini PM8350B SoundWire diagnostics");
MODULE_LICENSE("GPL");
