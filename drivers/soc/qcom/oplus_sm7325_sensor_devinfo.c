// SPDX-License-Identifier: GPL-2.0-only
/*
 * OPLUS SM7325 Sensor DevInfo (SMEM_SENSOR=130) & Feedback (SMEM_SENSOR_FEEDBACK=128)
 * Populates ADSP SEE sensor configuration in SMEM and exposes compat /proc & sysfs nodes.
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/soc/qcom/smem.h>

#define SMEM_SENSOR			130
#define SMEM_SENSOR_FEEDBACK		128

#define REG_NUM				10
#define PARAMETER_NUM			25
#define FEATURE_NUM			10
#define SOURCE_NUM			3
#define ALGO_PARAMETER_NUM		15
#define ALGO_FEATURE_NUM		5
#define DEFAULT_CONFIG			0xff
#define ALS_DEFAULT_PROPERTY_VALUE	1000

enum oplus_sensor_id {
	OPLUS_ACCEL,
	OPLUS_GYRO,
	OPLUS_MAG,
	OPLUS_LIGHT,
	OPLUS_PROXIMITY,
	OPLUS_SAR,
	OPLUS_CCT,
	OPLUS_CCT_REAR,
	OPLUS_BAROMETER,
	OPLUS_SARS,
	OPLUS_LIGHT_REAR,
	SENSORS_NUM
};

enum oplus_sensor_algo_id {
	OPLUS_PICKUP_DETECT,
	OPLUS_LUX_AOD,
	OPLUS_TP_GESTURE,
	OPLUS_FP_DISPLAY,
	OPLUS_FREE_FALL,
	OPLUS_CAMERA_PROTECT,
	OPLUS_MAG_FUSION,
	OPLUS_MEASUREMENT,
	SENSOR_ALGO_NUM
};

struct oplus_sensor_feature {
	int reg[REG_NUM];
	int parameter[PARAMETER_NUM];
	int feature[FEATURE_NUM];
};

struct oplus_sensor_hw {
	u8 sensor_name;
	u8 bus_number;
	u8 direction;
	u8 irq_number;
	struct oplus_sensor_feature feature;
};

struct oplus_sensor_vector {
	int sensor_id;
	struct oplus_sensor_hw hw[SOURCE_NUM];
};

struct oplus_sensor_algorithm {
	int sensor_id;
	int parameter[ALGO_PARAMETER_NUM];
	int feature[ALGO_FEATURE_NUM];
};

struct oplus_sensor_info {
	int magic_num;
	struct oplus_sensor_vector s_vector[SENSORS_NUM];
	struct oplus_sensor_algorithm a_vector[SENSOR_ALGO_NUM];
};

struct oplus_als_cali_data {
	int red_max_lux;
	int green_max_lux;
	int blue_max_lux;
	int white_max_lux;
	int cali_coe;
	int row_coe;
	int dev_coef_1;
	int dev_coef_2;
	int dev_coef_h2l;
	int dev_coef_l2h;
	struct proc_dir_entry *proc_sensor;
	struct proc_dir_entry *proc_als_cali;
};

static struct oplus_sensor_info *g_sensor_info;
static struct oplus_als_cali_data *g_als_data;

static void parse_physical_sensor_common_dts(struct oplus_sensor_hw *hw,
					     struct device_node *ch_node)
{
	u32 val = 0;

	hw->sensor_name = of_property_read_u32(ch_node, "sensor-name", &val) ? 0 : val;
	hw->bus_number = of_property_read_u32(ch_node, "bus-number", &val) ? DEFAULT_CONFIG : val;
	hw->direction = of_property_read_u32(ch_node, "sensor-direction", &val) ? DEFAULT_CONFIG : val;
	hw->irq_number = of_property_read_u32(ch_node, "irq-number", &val) ? DEFAULT_CONFIG : val;
}

static void parse_magnetic_sensor_dts(struct oplus_sensor_hw *hw,
				      struct device_node *ch_node)
{
	static const int soft_default_para[18] = {
		10000, 0, 0, 0, 0, 0,
		0, 0, 10000, 0, 0, 0,
		0, 0, 0, 0, 10000, 0
	};
	u32 value = 0;

	memcpy(hw->feature.parameter, soft_default_para, sizeof(soft_default_para));
	if (!of_property_read_u32(ch_node, "parameter-number", &value) &&
	    value > 0 && value < PARAMETER_NUM) {
		of_property_read_u32_array(ch_node, "soft-mag-parameter",
					   (u32 *)hw->feature.parameter, value);
	}
}

static void parse_proximity_sensor_dts(struct oplus_sensor_hw *hw,
				       struct device_node *ch_node)
{
	static const char * const param[] = {
		"low_step",
		"high_step",
		"low_limit",
		"high_limit",
		"dirty_low_step",
		"dirty_high_step",
		"ps_dirty_limit",
		"ps_ir_limit",
		"ps_adjust_min",
		"ps_adjust_max",
		"sampling_count",
		"step_max",
		"step_min",
		"step_div",
		"anti_shake_delta",
		"dynamic_cali_max",
		"raw2offset_radio",
		"offset_max",
		"offset_range_min",
		"offset_range_max",
		"force_cali_limit",
		"cali_jitter_limit",
		"cal_offset_margin",
		"esd_gpio_use",
	};
	u32 val = 0;
	int i;

	if (!of_property_read_u32(ch_node, "ps-type", &val))
		hw->feature.feature[0] = val;
	if (!of_property_read_u32(ch_node, "ps_saturation", &val))
		hw->feature.feature[1] = val;
	hw->feature.feature[2] = 0;
	if (!of_property_read_u32(ch_node, "is_need_close_pd", &val) && val == 1)
		hw->feature.feature[2] = 1;
	if (!of_property_read_u32(ch_node, "ps_factory_cali_max", &val))
		hw->feature.feature[3] = val;

	for (i = 0; i < ARRAY_SIZE(param); i++) {
		if (!of_property_read_u32(ch_node, param[i], &val))
			hw->feature.parameter[i] = val;
	}

	if (!of_property_read_u32(ch_node, "parameter-number", &val) &&
	    val > 0 && val < REG_NUM - 1) {
		hw->feature.reg[0] = val;
		of_property_read_u32_array(ch_node, "sensor-reg",
					   (u32 *)&hw->feature.reg[1], val);
	}
}

static void parse_light_sensor_dts(struct oplus_sensor_hw *hw,
				   struct device_node *ch_node)
{
	static const char * const als_feature[] = {
		"als-type",
		"is-unit-device",
		"is-als-dri",
		"als-factor",
		"is_als_initialed",
		"als_buffer_length",
		"normalization_value",
		"use_lb_algo",
		"para-matrix",
		"als_ratio_type",
	};
	static const char * const light_para[] = {
		"coef_a",
		"coef_b",
		"coef_c",
		"coef_d",
		"coef_e",
		"coef_ratio",
		"gold-reset-scale",
		"lcd_type",
		"linear_comp_scope",
		"linear_comp_intercept",
		"temp_lux",
		"coef",
		"bal_coef",
		"ir_coef_stage_0",
		"ir_coef_stage_1",
		"ir_coef_stage_2",
		"ir_coef_stage_3",
		"ir_coef_val_0",
		"ir_coef_val_1",
		"ir_coef_val_2",
		"ir_coef_val_3",
		"ir_coef_val_4",
		"lb-dbv-coefs-id",
		"light-cut",
	};
	u32 val = 0;
	int i;

	if (g_als_data)
		g_als_data->row_coe = 1000;

	for (i = 0; i < ARRAY_SIZE(als_feature); i++) {
		if (!of_property_read_u32(ch_node, als_feature[i], &val)) {
			hw->feature.feature[i] = val;
			if (!strncmp(als_feature[i], "als-factor", 10) && g_als_data)
				g_als_data->row_coe = val;
		} else if (!strncmp(als_feature[i], "norm", 4)) {
			hw->feature.feature[i] = 1057;
		} else if (!strcmp(als_feature[i], "als_ratio_type")) {
			hw->feature.feature[i] = 0;
		}
	}

	for (i = 0; i < ARRAY_SIZE(light_para); i++) {
		if (!of_property_read_u32(ch_node, light_para[i], &val))
			hw->feature.parameter[i] = val;
		else if (!strcmp(light_para[i], "gold-reset-scale"))
			hw->feature.parameter[i] = 1001;
		else
			hw->feature.parameter[i] = 0;
	}
}

static void parse_accelerometer_sensor_dts(struct oplus_sensor_hw *hw,
					   struct device_node *ch_node)
{
	static const char * const feature[] = { "use-sois", "single-acc" };
	u32 val = 0;
	int i;

	hw->feature.feature[0] = 0;
	for (i = 0; i < ARRAY_SIZE(feature); i++) {
		if (!of_property_read_u32(ch_node, feature[i], &val))
			hw->feature.feature[i] = val;
	}
}

static void parse_each_physical_sensor_dts(struct oplus_sensor_hw *hw,
					   struct device_node *ch_node)
{
	if (!strncmp(ch_node->name, "msensor", 7))
		parse_magnetic_sensor_dts(hw, ch_node);
	else if (!strncmp(ch_node->name, "psensor", 7))
		parse_proximity_sensor_dts(hw, ch_node);
	else if (!strncmp(ch_node->name, "lsensor", 7))
		parse_light_sensor_dts(hw, ch_node);
	else if (!strncmp(ch_node->name, "gsensor", 7))
		parse_accelerometer_sensor_dts(hw, ch_node);
}

static void parse_each_virtual_sensor_dts(struct oplus_sensor_algorithm *algo,
					  struct device_node *ch_node)
{
	u32 val = 0;

	if (!strncmp(ch_node->name, "pickup", 6)) {
		if (!of_property_read_u32(ch_node, "is-need-prox", &val))
			algo->feature[0] = val;
		if (!of_property_read_u32(ch_node, "prox-type", &val))
			algo->parameter[0] = val;
	} else if (!strncmp(ch_node->name, "lux_aod", 7)) {
		if (!of_property_read_u32(ch_node, "thrd-low", &val))
			algo->parameter[0] = val;
		if (!of_property_read_u32(ch_node, "thrd-high", &val))
			algo->parameter[1] = val;
		if (!of_property_read_u32(ch_node, "als-type", &val))
			algo->parameter[2] = val;
		if (!of_property_read_u32(ch_node, "fold-feature", &val))
			algo->feature[0] = val;
	} else if (!strncmp(ch_node->name, "fp_display", 10)) {
		if (!of_property_read_u32(ch_node, "prox-type", &val))
			algo->parameter[0] = val;
	} else if (!strncmp(ch_node->name, "mag_fusion", 10)) {
		if (!of_property_read_u32(ch_node, "fusion-type", &val))
			algo->feature[0] = val;
		if (!of_property_read_u32(ch_node, "mag-type", &val))
			algo->feature[1] = val;
	} else if (!strncmp(ch_node->name, "oplus_measurement", 17)) {
		if (!of_property_read_u32(ch_node, "acc-range", &val))
			algo->parameter[0] = val;
		if (!of_property_read_u32(ch_node, "gyro-range", &val))
			algo->parameter[1] = val;
	}
}

static void oplus_sensor_parse_dts(struct platform_device *pdev,
				   struct oplus_sensor_info *chip)
{
	struct device_node *node = pdev->dev.of_node;
	struct device_node *ch_node;
	u32 val = 0;

	for_each_child_of_node(node, ch_node) {
		bool is_virtual = of_property_read_bool(ch_node, "is-virtual-sensor");
		u32 sensor_type = 0, sensor_index = 0;

		if (of_property_read_u32(ch_node, "sensor-type", &sensor_type))
			continue;
		if ((is_virtual && sensor_type >= SENSOR_ALGO_NUM) ||
		    (!is_virtual && sensor_type >= SENSORS_NUM))
			continue;

		if (!is_virtual) {
			struct oplus_sensor_hw *hw;

			chip->s_vector[sensor_type].sensor_id = sensor_type;
			if (of_property_read_u32(ch_node, "sensor-index", &sensor_index) ||
			    sensor_index >= SOURCE_NUM)
				continue;

			hw = &chip->s_vector[sensor_type].hw[sensor_index];
			parse_physical_sensor_common_dts(hw, ch_node);
			parse_each_physical_sensor_dts(hw, ch_node);
		} else {
			struct oplus_sensor_algorithm *algo = &chip->a_vector[sensor_type];

			algo->sensor_id = sensor_type;
			parse_each_virtual_sensor_dts(algo, ch_node);
		}
	}

	if (g_als_data) {
		g_als_data->dev_coef_1 = of_property_read_u32(node, "als-dev_coef_1", &val) ?
			ALS_DEFAULT_PROPERTY_VALUE :
			(val == ALS_DEFAULT_PROPERTY_VALUE ? val - 1 : val);
		g_als_data->dev_coef_2 = of_property_read_u32(node, "als-dev_coef_2", &val) ?
			ALS_DEFAULT_PROPERTY_VALUE :
			(val == ALS_DEFAULT_PROPERTY_VALUE ? val - 1 : val);
		g_als_data->dev_coef_h2l = of_property_read_u32(node, "als-dev_coef_h2l", &val) ?
			ALS_DEFAULT_PROPERTY_VALUE :
			(val == ALS_DEFAULT_PROPERTY_VALUE ? val - 1 : val);
		g_als_data->dev_coef_l2h = of_property_read_u32(node, "als-dev_coef_l2h", &val) ?
			ALS_DEFAULT_PROPERTY_VALUE :
			(val == ALS_DEFAULT_PROPERTY_VALUE ? val - 1 : val);
	}
}

static ssize_t oplus_als_int_read(struct file *file, char __user *buf,
				  size_t count, loff_t *ppos)
{
	int *val = pde_data(file_inode(file));
	char tmp[32];
	int len;

	if (!val)
		return -EINVAL;
	len = scnprintf(tmp, sizeof(tmp), "%d", *val);
	return simple_read_from_buffer(buf, count, ppos, tmp, len);
}

static ssize_t oplus_als_int_write(struct file *file, const char __user *buf,
				   size_t count, loff_t *ppos)
{
	int *val = pde_data(file_inode(file));
	char tmp[32];
	unsigned int input;
	size_t n = min(count, sizeof(tmp) - 1);

	if (!val)
		return -EINVAL;
	if (copy_from_user(tmp, buf, n))
		return -EFAULT;
	tmp[n] = '\0';
	if (kstrtouint(strim(tmp), 10, &input))
		return -EINVAL;
	*val = input;
	return count;
}

static const struct proc_ops oplus_als_int_fops = {
	.proc_read = oplus_als_int_read,
	.proc_write = oplus_als_int_write,
};

static ssize_t als_type_read_proc(struct file *file, char __user *buf,
				  size_t count, loff_t *ppos)
{
	char tmp[32];
	int len;

	if (!g_sensor_info)
		return -ENODEV;
	len = scnprintf(tmp, sizeof(tmp), "%d",
			g_sensor_info->s_vector[OPLUS_LIGHT].hw[0].feature.feature[0]);
	return simple_read_from_buffer(buf, count, ppos, tmp, len);
}

static const struct proc_ops als_type_fops = {
	.proc_read = als_type_read_proc,
};

static ssize_t dev_coef_read_proc(struct file *file, char __user *buf,
				  size_t count, loff_t *ppos)
{
	char tmp[64];
	int len;

	if (!g_als_data)
		return -ENODEV;
	len = scnprintf(tmp, sizeof(tmp), "%d %d %d %d",
			g_als_data->dev_coef_1, g_als_data->dev_coef_2,
			g_als_data->dev_coef_h2l, g_als_data->dev_coef_l2h);
	return simple_read_from_buffer(buf, count, ppos, tmp, len);
}

static ssize_t dev_coef_write_proc(struct file *file, const char __user *buf,
				   size_t count, loff_t *ppos)
{
	char tmp[64];
	size_t n = min(count, sizeof(tmp) - 1);

	if (!g_als_data)
		return -ENODEV;
	if (copy_from_user(tmp, buf, n))
		return -EFAULT;
	tmp[n] = '\0';
	if (sscanf(tmp, "%d %d %d %d", &g_als_data->dev_coef_1,
		   &g_als_data->dev_coef_2, &g_als_data->dev_coef_h2l,
		   &g_als_data->dev_coef_l2h) != 4)
		return -EINVAL;
	return count;
}

static const struct proc_ops dev_coef_fops = {
	.proc_read = dev_coef_read_proc,
	.proc_write = dev_coef_write_proc,
};

static void oplus_als_proc_init(struct oplus_als_cali_data *data)
{
	data->proc_sensor = proc_mkdir("sensor", NULL);
	if (!data->proc_sensor)
		return;
	data->proc_als_cali = proc_mkdir("als_cali", data->proc_sensor);
	if (!data->proc_als_cali)
		return;

	proc_create_data("red_max_lux", 0666, data->proc_als_cali,
			 &oplus_als_int_fops, &data->red_max_lux);
	proc_create_data("green_max_lux", 0666, data->proc_als_cali,
			 &oplus_als_int_fops, &data->green_max_lux);
	proc_create_data("blue_max_lux", 0666, data->proc_als_cali,
			 &oplus_als_int_fops, &data->blue_max_lux);
	proc_create_data("white_max_lux", 0666, data->proc_als_cali,
			 &oplus_als_int_fops, &data->white_max_lux);
	proc_create_data("cali_coe", 0666, data->proc_als_cali,
			 &oplus_als_int_fops, &data->cali_coe);
	proc_create_data("row_coe", 0666, data->proc_als_cali,
			 &oplus_als_int_fops, &data->row_coe);
	proc_create("dev_coef", 0666, data->proc_als_cali, &dev_coef_fops);
	proc_create("als_type", 0666, data->proc_als_cali, &als_type_fops);
}

static int oplus_sensor_devinfo_probe(struct platform_device *pdev)
{
	struct oplus_sensor_info *chip;
	size_t smem_size = ALIGN(sizeof(*chip), 4);
	void *smem_addr;
	int rc;

	rc = qcom_smem_alloc(QCOM_SMEM_HOST_ANY, SMEM_SENSOR, smem_size);
	if (rc == -EPROBE_DEFER)
		return rc;
	if (rc < 0 && rc != -EEXIST) {
		dev_err(&pdev->dev, "qcom_smem_alloc(SMEM_SENSOR) failed: %d\n", rc);
		return rc;
	}

	smem_addr = qcom_smem_get(QCOM_SMEM_HOST_ANY, SMEM_SENSOR, &smem_size);
	if (IS_ERR(smem_addr)) {
		dev_err(&pdev->dev, "qcom_smem_get(SMEM_SENSOR) failed: %ld\n",
			PTR_ERR(smem_addr));
		return -EPROBE_DEFER;
	}

	chip = smem_addr;
	memset(chip, 0, sizeof(*chip));

	g_als_data = devm_kzalloc(&pdev->dev, sizeof(*g_als_data), GFP_KERNEL);
	if (!g_als_data)
		return -ENOMEM;

	oplus_sensor_parse_dts(pdev, chip);
	g_sensor_info = chip;
	oplus_als_proc_init(g_als_data);

	dev_info(&pdev->dev,
		 "SMEM_SENSOR(%d) populated (%zu bytes): acc=0x%x mag=0x%x als=0x%x/0x%x ps=0x%x/0x%x\n",
		 SMEM_SENSOR, sizeof(*chip),
		 chip->s_vector[OPLUS_ACCEL].hw[0].sensor_name,
		 chip->s_vector[OPLUS_MAG].hw[0].sensor_name,
		 chip->s_vector[OPLUS_LIGHT].hw[0].sensor_name,
		 chip->s_vector[OPLUS_LIGHT].hw[1].sensor_name,
		 chip->s_vector[OPLUS_PROXIMITY].hw[0].sensor_name,
		 chip->s_vector[OPLUS_PROXIMITY].hw[1].sensor_name);

	return 0;
}

static const struct of_device_id oplus_sensor_devinfo_of_match[] = {
	{ .compatible = "oplus,sensor-devinfo" },
	{ }
};
MODULE_DEVICE_TABLE(of, oplus_sensor_devinfo_of_match);

static struct platform_driver oplus_sensor_devinfo_driver = {
	.probe = oplus_sensor_devinfo_probe,
	.driver = {
		.name = "sensor_devinfo",
		.of_match_table = oplus_sensor_devinfo_of_match,
	},
};

/*
 * OPLUS Sensor Feedback compat driver (/sys/devices/platform/soc/soc:sensor_fb/adsp_notify)
 */
struct oplus_sns_fb_event {
	u16 event_id;
	u32 count;
	s32 buff[3];
};

#define OPLUS_FB_EVENT_MAX	109

struct oplus_sensor_fb_ctx {
	spinlock_t lock;
	u16 adsp_event_counts;
	u16 node_type;
	u32 sensor_list[2];
};

static ssize_t adsp_notify_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct oplus_sensor_fb_ctx *ctx = dev_get_drvdata(dev);
	u16 val;

	spin_lock(&ctx->lock);
	val = ctx->adsp_event_counts;
	spin_unlock(&ctx->lock);
	return sysfs_emit(buf, "%u\n", val);
}

static ssize_t adsp_notify_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct oplus_sensor_fb_ctx *ctx = dev_get_drvdata(dev);
	u16 node_type = 0, event_counts = 0;

	if (sscanf(buf, "%hu %hu", &node_type, &event_counts) < 1)
		return -EINVAL;

	spin_lock(&ctx->lock);
	ctx->node_type = node_type;
	ctx->adsp_event_counts = event_counts;
	spin_unlock(&ctx->lock);
	return count;
}
static DEVICE_ATTR_RW(adsp_notify);

static ssize_t hal_info_store(struct device *dev,
			      struct device_attribute *attr,
			      const char *buf, size_t count)
{
	return count;
}
static DEVICE_ATTR_WO(hal_info);

static ssize_t test_id_store(struct device *dev,
			     struct device_attribute *attr,
			     const char *buf, size_t count)
{
	return count;
}
static DEVICE_ATTR_WO(test_id);

static ssize_t sensor_list_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct oplus_sensor_fb_ctx *ctx = dev_get_drvdata(dev);
	u32 phy, virt;

	spin_lock(&ctx->lock);
	phy = ctx->sensor_list[0];
	virt = ctx->sensor_list[1];
	spin_unlock(&ctx->lock);
	return sysfs_emit(buf, "phy = 0x%x, virt = 0x%x\n", phy, virt);
}
static DEVICE_ATTR_RO(sensor_list);

static struct attribute *oplus_sensor_fb_attrs[] = {
	&dev_attr_adsp_notify.attr,
	&dev_attr_hal_info.attr,
	&dev_attr_test_id.attr,
	&dev_attr_sensor_list.attr,
	NULL,
};

static const struct attribute_group oplus_sensor_fb_group = {
	.attrs = oplus_sensor_fb_attrs,
};

static int oplus_sensor_fb_probe(struct platform_device *pdev)
{
	struct oplus_sensor_fb_ctx *ctx;
	size_t smem_size = ALIGN(sizeof(struct oplus_sns_fb_event) * OPLUS_FB_EVENT_MAX, 4);
	int rc;

	rc = qcom_smem_alloc(QCOM_SMEM_HOST_ANY, SMEM_SENSOR_FEEDBACK, smem_size);
	if (rc == -EPROBE_DEFER)
		return rc;

	ctx = devm_kzalloc(&pdev->dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	spin_lock_init(&ctx->lock);
	platform_set_drvdata(pdev, ctx);

	rc = sysfs_create_group(&pdev->dev.kobj, &oplus_sensor_fb_group);
	if (rc)
		return rc;

	dev_info(&pdev->dev, "oplus_sensor_fb initialized (SMEM %d)\n",
		 SMEM_SENSOR_FEEDBACK);
	return 0;
}

static void oplus_sensor_fb_remove(struct platform_device *pdev)
{
	sysfs_remove_group(&pdev->dev.kobj, &oplus_sensor_fb_group);
}

static const struct of_device_id oplus_sensor_fb_of_match[] = {
	{ .compatible = "oplus,sensor-feedback" },
	{ }
};
MODULE_DEVICE_TABLE(of, oplus_sensor_fb_of_match);

static struct platform_driver oplus_sensor_fb_driver = {
	.probe = oplus_sensor_fb_probe,
	.remove = oplus_sensor_fb_remove,
	.driver = {
		.name = "sensor_fb",
		.of_match_table = oplus_sensor_fb_of_match,
	},
};

static int __init oplus_sm7325_sensor_init(void)
{
	platform_driver_register(&oplus_sensor_devinfo_driver);
	platform_driver_register(&oplus_sensor_fb_driver);
	return 0;
}
arch_initcall(oplus_sm7325_sensor_init);

MODULE_DESCRIPTION("OPLUS SM7325 Sensor DevInfo and Feedback Driver");
MODULE_LICENSE("GPL");
