// SPDX-License-Identifier: GPL-2.0-only
/*
 * Siproin SIA8109 analog-input Class-K smart speaker amplifier driver
 * for OPLUS SM7325 (OPPO K9s / realme Q3s)
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <sound/soc.h>

#define SIA8109_REG_SYSCTRL		0x00
#define SIA8109_REG_BOOST_CFG		0x02
#define SIA8109_REG_CHIP_ID		0x41
#define SIA8109_CHIP_ID_V0_1		0x09
#define SIA8109_CHIP_ID_V1		0x9b

/* Time for SIA8109 output/boost to fully settle after reset low */
#define SIA8109_OFF_SETTLE_MS		60

/* Playback defaults from stock sia8109_regs.c (0x00..0x0d) */
static const u8 sia8109_playback_defaults[14] = {
	0x07, /* 0x00 SYSCTRL */
	0x80, /* 0x01 AGCCTRL */
	0xCC, /* 0x02 BOOST_CFG */
	0x19, /* 0x03 CLSD_CFG1 */
	0x26, /* 0x04 CLSD_CFG2 */
	0x0A, /* 0x05 BSG_CFG */
	0x02, /* 0x06 SML_CFG1 */
	0x28, /* 0x07 SML_CFG2 */
	0x05, /* 0x08 SML_CFG3 */
	0x8A, /* 0x09 SML_CFG4 */
	0x00, /* 0x0A Excur_CTRL_1 */
	0x00, /* 0x0B Excur_CTRL_2 */
	0x00, /* 0x0C Excur_CTRL_3 */
	0x00, /* 0x0D Excur_CTRL_4 */
};

static const char *const sia8109_boost_text[] = {
	"Voltage8_5", "Voltage7", "Voltage6_5", "Voltage5",
};

static const u8 sia8109_boost_regvals[] = {
	0xCC, 0xC8, 0xC6, 0xCC,
};

struct sia8109_priv {
	struct i2c_client *client;
	struct regmap *regmap;
	struct gpio_desc *reset_gpio;
	struct mutex lock;
	bool user_enabled;
	bool dapm_active;
	bool enabled;
	unsigned int boost_val;
	u8 cur_boost_reg;
};

static const struct regmap_config sia8109_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x50,
	.cache_type = REGCACHE_NONE,
};

static int sia8109_power_on(struct sia8109_priv *sia)
{
	unsigned int chip_id = 0;
	u8 regs[ARRAY_SIZE(sia8109_playback_defaults)];
	int ret;

	if (sia->enabled)
		return 0;

	/*
	 * OWI mode 1 startup sequence (matching stock sia81xx.c):
	 * Reset low > 1ms, pull high, wait 1ms + 39ms gain ramp, then write
	 * playback register defaults atomically over I2C.
	 */
	gpiod_set_value_cansleep(sia->reset_gpio, 0);
	usleep_range(1500, 2000);
	gpiod_set_value_cansleep(sia->reset_gpio, 1);
	msleep(40);

	memcpy(regs, sia8109_playback_defaults, sizeof(regs));
	regs[SIA8109_REG_BOOST_CFG] = sia8109_boost_regvals[sia->boost_val];

	ret = regmap_bulk_write(sia->regmap, SIA8109_REG_SYSCTRL,
				regs, sizeof(regs));
	if (ret) {
		dev_err(&sia->client->dev,
			"failed to write playback defaults: %d\n", ret);
		gpiod_set_value_cansleep(sia->reset_gpio, 0);
		return ret;
	}
	udelay(100);

	ret = regmap_read(sia->regmap, SIA8109_REG_CHIP_ID, &chip_id);
	if (ret) {
		dev_err(&sia->client->dev, "failed to read chip_id: %d\n", ret);
		gpiod_set_value_cansleep(sia->reset_gpio, 0);
		return ret;
	}

	if (chip_id != SIA8109_CHIP_ID_V0_1 && chip_id != SIA8109_CHIP_ID_V1)
		dev_warn(&sia->client->dev, "unexpected chip_id 0x%02x\n", chip_id);

	sia->cur_boost_reg = regs[SIA8109_REG_BOOST_CFG];
	sia->enabled = true;
	return 0;
}

static int sia8109_power_off(struct sia8109_priv *sia)
{
	int ret;

	if (!sia->enabled)
		return 0;

	/* Set RCV mode to suppress pop noise before shutdown */
	ret = regmap_write(sia->regmap, SIA8109_REG_SYSCTRL, 0x06);
	if (ret)
		dev_warn(&sia->client->dev, "sia8109 sysctrl 0x06 failed: %d\n", ret);
	udelay(10);
	gpiod_set_value_cansleep(sia->reset_gpio, 0);
	mdelay(1);
	sia->enabled = false;
	return 0;
}

static int sia8109_sync_power_locked(struct sia8109_priv *sia)
{
	if (sia->user_enabled && sia->dapm_active)
		return sia8109_power_on(sia);
	return sia8109_power_off(sia);
}

/*
 * Sequencing against WCD9370 AUX output via SND_SOC_DAPM_SPK:
 * - Power-up (dapm_up_seq=13): SIA8109 powers ON last, strictly after
 *   WCD9370 RX_BIAS, Buck/Flyback, and AUX PGA (dapm_up_seq=10) settle.
 * - Power-down (dapm_down_seq=4): SIA8109 powers OFF first (after RX_MACRO
 *   digital pre-mute), strictly before WCD9370 AUX PGA (dapm_down_seq=6)
 *   disables Buck/Flyback supplies, eliminating the Buck/Flyback shutdown pop.
 */
static int sia8109_spk_event(struct snd_soc_dapm_widget *w,
			     struct snd_kcontrol *kcontrol, int event)
{
	struct snd_soc_component *comp = snd_soc_dapm_to_component(w->dapm);
	struct sia8109_priv *sia = snd_soc_component_get_drvdata(comp);
	bool was_en;
	int ret = 0;

	mutex_lock(&sia->lock);
	was_en = sia->enabled;
	switch (event) {
	case SND_SOC_DAPM_POST_PMU:
		sia->dapm_active = true;
		ret = sia8109_sync_power_locked(sia);
		dev_info(&sia->client->dev, "POP329 SPK POST_PMU en %d->%d\n",
			 was_en, sia->enabled);
		break;
	case SND_SOC_DAPM_PRE_PMD:
		sia->dapm_active = false;
		ret = sia8109_sync_power_locked(sia);
		dev_info(&sia->client->dev, "POP329 SPK PRE_PMD en %d->%d gpio=%d\n",
			 was_en, sia->enabled,
			 gpiod_get_value_cansleep(sia->reset_gpio));
		break;
	}
	mutex_unlock(&sia->lock);

	/*
	 * Block the DAPM power-down sequence until the amplifier is fully
	 * quiet, so that the following WCD9370 AUX PA / Buck / Flyback /
	 * RX_BIAS shutdown steps cannot leak through into the speaker.
	 */
	if (event == SND_SOC_DAPM_PRE_PMD && was_en)
		msleep(SIA8109_OFF_SETTLE_MS);
	return ret;
}

static const struct snd_soc_dapm_widget sia8109_dapm_widgets[] = {
	SND_SOC_DAPM_INPUT("SIA8109 IN"),
	SND_SOC_DAPM_SPK("SIA8109 SPK", sia8109_spk_event),
};

static const struct snd_soc_dapm_route sia8109_dapm_routes[] = {
	{ "SIA8109 SPK", NULL, "SIA8109 IN" },
};

static const char *const sia8109_power_text[] = { "Off", "On" };
static SOC_ENUM_SINGLE_EXT_DECL(sia8109_power_enum, sia8109_power_text);

static int sia8109_power_get(struct snd_kcontrol *kcontrol,
			     struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *comp = snd_soc_kcontrol_component(kcontrol);
	struct sia8109_priv *sia = snd_soc_component_get_drvdata(comp);

	mutex_lock(&sia->lock);
	ucontrol->value.enumerated.item[0] = sia->user_enabled ? 1 : 0;
	mutex_unlock(&sia->lock);
	return 0;
}

static int sia8109_power_put(struct snd_kcontrol *kcontrol,
			     struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *comp = snd_soc_kcontrol_component(kcontrol);
	struct sia8109_priv *sia = snd_soc_component_get_drvdata(comp);
	bool want = !!ucontrol->value.enumerated.item[0];
	int ret;

	mutex_lock(&sia->lock);
	if (want == sia->user_enabled) {
		mutex_unlock(&sia->lock);
		return 0;
	}
	sia->user_enabled = want;
	ret = sia8109_sync_power_locked(sia);
	dev_info(&sia->client->dev, "POP329 kctl power=%d dapm=%d en=%d\n",
		 want, sia->dapm_active, sia->enabled);
	mutex_unlock(&sia->lock);

	return ret ? ret : 1;
}

static SOC_ENUM_SINGLE_EXT_DECL(sia8109_boost_enum, sia8109_boost_text);

static int sia8109_boost_get(struct snd_kcontrol *kcontrol,
			     struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *comp = snd_soc_kcontrol_component(kcontrol);
	struct sia8109_priv *sia = snd_soc_component_get_drvdata(comp);

	mutex_lock(&sia->lock);
	ucontrol->value.enumerated.item[0] = sia->boost_val;
	mutex_unlock(&sia->lock);
	return 0;
}

static int sia8109_boost_put(struct snd_kcontrol *kcontrol,
			     struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *comp = snd_soc_kcontrol_component(kcontrol);
	struct sia8109_priv *sia = snd_soc_component_get_drvdata(comp);
	unsigned int idx = ucontrol->value.enumerated.item[0];
	u8 regval;
	int ret = 0;

	if (idx >= ARRAY_SIZE(sia8109_boost_text))
		return 0;

	mutex_lock(&sia->lock);
	sia->boost_val = idx;
	regval = sia8109_boost_regvals[idx];
	if (sia->enabled && regval != sia->cur_boost_reg) {
		ret = regmap_write(sia->regmap, SIA8109_REG_BOOST_CFG, regval);
		if (!ret)
			sia->cur_boost_reg = regval;
	}
	mutex_unlock(&sia->lock);
	return ret ? ret : 1;
}

static const struct snd_kcontrol_new sia8109_controls[] = {
	SOC_ENUM_EXT("Sia81xx Power", sia8109_power_enum,
		     sia8109_power_get, sia8109_power_put),
	SOC_ENUM_EXT("Sia81xx Volme Boost", sia8109_boost_enum,
		     sia8109_boost_get, sia8109_boost_put),
};

static const struct snd_soc_component_driver sia8109_component_driver = {
	.controls = sia8109_controls,
	.num_controls = ARRAY_SIZE(sia8109_controls),
	.dapm_widgets = sia8109_dapm_widgets,
	.num_dapm_widgets = ARRAY_SIZE(sia8109_dapm_widgets),
	.dapm_routes = sia8109_dapm_routes,
	.num_dapm_routes = ARRAY_SIZE(sia8109_dapm_routes),
};

static int sia8109_i2c_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct sia8109_priv *sia;
	unsigned int chip_id = 0;
	int ret;

	sia = devm_kzalloc(dev, sizeof(*sia), GFP_KERNEL);
	if (!sia)
		return -ENOMEM;

	sia->client = client;
	sia->cur_boost_reg = sia8109_playback_defaults[SIA8109_REG_BOOST_CFG];
	mutex_init(&sia->lock);
	i2c_set_clientdata(client, sia);

	sia->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(sia->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(sia->reset_gpio),
				     "failed to get reset gpio\n");

	sia->regmap = devm_regmap_init_i2c(client, &sia8109_regmap_config);
	if (IS_ERR(sia->regmap))
		return dev_err_probe(dev, PTR_ERR(sia->regmap),
				     "failed to init regmap\n");

	/* Brief probe check to verify hardware presence, then power down */
	gpiod_set_value_cansleep(sia->reset_gpio, 1);
	msleep(2);
	ret = regmap_read(sia->regmap, SIA8109_REG_CHIP_ID, &chip_id);
	gpiod_set_value_cansleep(sia->reset_gpio, 0);
	if (ret)
		dev_warn(dev, "probe chip_id read returned %d (continuing)\n", ret);
	else
		dev_info(dev, "detected SIA8109 PA (chip_id=0x%02x)\n", chip_id);

	return devm_snd_soc_register_component(dev, &sia8109_component_driver,
					       NULL, 0);
}

static void sia8109_i2c_remove(struct i2c_client *client)
{
	struct sia8109_priv *sia = i2c_get_clientdata(client);

	mutex_lock(&sia->lock);
	sia->user_enabled = false;
	sia->dapm_active = false;
	sia8109_power_off(sia);
	mutex_unlock(&sia->lock);
}

static const struct of_device_id sia8109_of_match[] = {
	{ .compatible = "si,sia8109" },
	{ }
};
MODULE_DEVICE_TABLE(of, sia8109_of_match);

static const struct i2c_device_id sia8109_i2c_id[] = {
	{ "sia8109", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, sia8109_i2c_id);

static struct i2c_driver sia8109_i2c_driver = {
	.driver = {
		.name = "sia8109",
		.of_match_table = sia8109_of_match,
	},
	.probe = sia8109_i2c_probe,
	.remove = sia8109_i2c_remove,
	.id_table = sia8109_i2c_id,
};
module_i2c_driver(sia8109_i2c_driver);

MODULE_DESCRIPTION("Siproin SIA8109 Analog Smart Speaker PA Driver");
MODULE_LICENSE("GPL");
