// SPDX-License-Identifier: GPL-2.0-only
/*
 * Native Linux 6.18 SLIMbus codec driver for Qualcomm QCA6490 BT/FM slave
 * (elemental address 0217:0221, PGD dev_index=1, IFD dev_index=0).
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/slimbus.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#define SLAVE_SLIM_REG_OFFSET			0x0800
#define SLAVE_SB_SLAVE_HW_REV_MSB		0x0001
#define SLAVE_SB_SLAVE_HW_REV_LSB		0x0002
#define SLAVE_SB_PGD_PORT_RX_CFGN(n)		(0x0040 + (n))
#define SLAVE_SB_PGD_PORT_TX_CFGN(n)		(0x0050 + (n))
#define SLAVE_SB_PGD_TX_PORTn_MULTI_CHNL_0(n)	(0x0100 + 0x4 * (n))
#define SLAVE_SB_PGD_RX_PORTn_MULTI_CHNL_0(n)	(0x0180 + 0x4 * (n))
#define SLAVE_SB_PGD_PORT_TX_OR_UR_CFGN(n)	(0x01F0 + (n))

#define SLAVE_ENABLE_OVERRUN_AUTO_RECOVERY	BIT(1)
#define SLAVE_ENABLE_UNDERRUN_AUTO_RECOVERY	BIT(0)
#define SLAVE_SB_PGD_PORT_ENABLE		BIT(0)
#define SLAVE_SB_PGD_PORT_DISABLE		0x0
#define SLAVE_SB_PGD_PORT_WM_L1			(0x1 << 1)
#define SLAVE_SB_PGD_PORT_WM_LB			(0xB << 1)

#define SLAVE_SB_PGD_PORT_TX_SCO		0
#define SLAVE_SB_PGD_PORT_RX_SCO		16
#define SLAVE_SB_PGD_PORT_RX_A2P		17

#define BTFM_DAI_SCO_A2DP_RX			0
#define BTFM_DAI_SCO_TX				1
#define BTFM_DAI_SPLIT_A2DP_RX			2

struct btfm_slim_priv {
	struct slim_device *pgd;
	struct slim_device *ifd;
	struct mutex lock;
	struct slim_stream_runtime *rx_stream;
	struct slim_stream_runtime *tx_stream;
	u32 rx_ch;
	u32 tx_ch;
	u32 sample_rate;
	int bt_soc_status;
	int feedback_ch_setting;
	bool rx_active;
	bool tx_active;
};

static int btfm_ifd_readb(struct btfm_slim_priv *priv, u16 reg, u8 *val)
{
	int ret = -ENODEV, tries;

	if (!priv->ifd)
		return -ENODEV;

	for (tries = 0; tries < 5; tries++) {
		ret = slim_readb(priv->ifd, SLAVE_SLIM_REG_OFFSET + reg);
		if (ret >= 0) {
			*val = (u8)ret;
			return 0;
		}
		usleep_range(5000, 6000);
	}
	return ret;
}

static int btfm_ifd_writeb(struct btfm_slim_priv *priv, u16 reg, u8 val)
{
	int ret = -ENODEV, tries;

	if (!priv->ifd)
		return -ENODEV;

	for (tries = 0; tries < 5; tries++) {
		ret = slim_writeb(priv->ifd, SLAVE_SLIM_REG_OFFSET + reg, val);
		if (ret == 0)
			return 0;
		usleep_range(5000, 6000);
	}
	return ret;
}

static int btfm_ensure_laddr(struct btfm_slim_priv *priv)
{
	int ret;

	ret = slim_get_logical_addr(priv->pgd);
	if (ret)
		return ret;
	if (priv->ifd) {
		ret = slim_get_logical_addr(priv->ifd);
		if (ret)
			return ret;
	}
	return 0;
}

static int btfm_enable_slave_port(struct btfm_slim_priv *priv, u8 port_num,
				  bool is_rx, bool enable, u32 rate)
{
	u8 reg_val, en;
	u16 reg;
	int ret;

	if (is_rx) {
		u8 rxport_num = port_num - 16;

		if (enable && rate != 44100 && rate != 88200) {
			reg_val = BIT(rxport_num);
			reg = SLAVE_SB_PGD_RX_PORTn_MULTI_CHNL_0(rxport_num);
			ret = btfm_ifd_writeb(priv, reg, reg_val);
			if (ret)
				return ret;
		}
		reg = SLAVE_SB_PGD_PORT_RX_CFGN(rxport_num);
		en = enable ? SLAVE_SB_PGD_PORT_ENABLE : SLAVE_SB_PGD_PORT_DISABLE;
		reg_val = enable ? (en | SLAVE_SB_PGD_PORT_WM_LB) : en;
		return btfm_ifd_writeb(priv, reg, reg_val);
	}

	if (enable) {
		reg_val = BIT(port_num);
		reg = SLAVE_SB_PGD_TX_PORTn_MULTI_CHNL_0(port_num);
		ret = btfm_ifd_writeb(priv, reg, reg_val);
		if (ret)
			return ret;

		reg_val = SLAVE_ENABLE_OVERRUN_AUTO_RECOVERY |
			  SLAVE_ENABLE_UNDERRUN_AUTO_RECOVERY;
		ret = btfm_ifd_writeb(priv,
				      SLAVE_SB_PGD_PORT_TX_OR_UR_CFGN(port_num),
				      reg_val);
		if (ret)
			return ret;
	}

	reg = SLAVE_SB_PGD_PORT_TX_CFGN(port_num);
	en = enable ? SLAVE_SB_PGD_PORT_ENABLE : SLAVE_SB_PGD_PORT_DISABLE;
	reg_val = enable ? (en | SLAVE_SB_PGD_PORT_WM_L1) : en;
	return btfm_ifd_writeb(priv, reg, reg_val);
}

static int btfm_soc_status_get(struct snd_kcontrol *kcontrol,
			       struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *comp = snd_soc_kcontrol_component(kcontrol);
	struct btfm_slim_priv *priv = snd_soc_component_get_drvdata(comp);

	ucontrol->value.integer.value[0] = priv->bt_soc_status;
	return 0;
}

static int btfm_soc_status_put(struct snd_kcontrol *kcontrol,
			       struct snd_ctl_elem_value *ucontrol)
{
	return 0;
}

static int btfm_fb_ch_get(struct snd_kcontrol *kcontrol,
			  struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *comp = snd_soc_kcontrol_component(kcontrol);
	struct btfm_slim_priv *priv = snd_soc_component_get_drvdata(comp);

	ucontrol->value.integer.value[0] = priv->feedback_ch_setting;
	return 0;
}

static int btfm_fb_ch_put(struct snd_kcontrol *kcontrol,
			  struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *comp = snd_soc_kcontrol_component(kcontrol);
	struct btfm_slim_priv *priv = snd_soc_component_get_drvdata(comp);

	priv->feedback_ch_setting = ucontrol->value.integer.value[0];
	return 0;
}

static const struct snd_kcontrol_new btfm_controls[] = {
	SOC_SINGLE_EXT("BT SOC status", 0, 0, 1, 0,
		       btfm_soc_status_get, btfm_soc_status_put),
	SOC_SINGLE_EXT("BT set feedback channel", 0, 0, 1, 0,
		       btfm_fb_ch_get, btfm_fb_ch_put),
};

static int btfm_dai_hw_params(struct snd_pcm_substream *substream,
			      struct snd_pcm_hw_params *params,
			      struct snd_soc_dai *dai)
{
	struct btfm_slim_priv *priv = snd_soc_component_get_drvdata(dai->component);

	priv->sample_rate = params_rate(params);
	return 0;
}

static int btfm_dai_prepare(struct snd_pcm_substream *substream,
			    struct snd_soc_dai *dai)
{
	struct btfm_slim_priv *priv = snd_soc_component_get_drvdata(dai->component);
	struct slim_stream_config sconfig = { 0 };
	struct slim_stream_runtime **stream_p;
	bool is_rx = (substream->stream == SNDRV_PCM_STREAM_PLAYBACK);
	u8 port_num;
	u32 ch;
	int ret;

	mutex_lock(&priv->lock);
	priv->bt_soc_status = 0;

	ret = btfm_ensure_laddr(priv);
	if (ret) {
		dev_err(&priv->pgd->dev, "btfm: SLIMbus logical addr unavailable (%d)\n", ret);
		goto out;
	}

	if (is_rx) {
		if (priv->rx_active) {
			priv->bt_soc_status = 1;
			ret = 0;
			goto out;
		}
		port_num = (dai->id == BTFM_DAI_SPLIT_A2DP_RX) ?
			   SLAVE_SB_PGD_PORT_RX_A2P : SLAVE_SB_PGD_PORT_RX_SCO;
		ch = priv->rx_ch ? priv->rx_ch : 157;
		stream_p = &priv->rx_stream;
	} else {
		if (priv->tx_active) {
			priv->bt_soc_status = 1;
			ret = 0;
			goto out;
		}
		port_num = SLAVE_SB_PGD_PORT_TX_SCO;
		ch = priv->tx_ch ? priv->tx_ch : 159;
		stream_p = &priv->tx_stream;
	}

	if (!*stream_p) {
		*stream_p = slim_stream_allocate(priv->pgd,
						 is_rx ? "btfm-rx" : "btfm-tx");
		if (IS_ERR(*stream_p)) {
			ret = PTR_ERR(*stream_p);
			*stream_p = NULL;
			goto out;
		}
	}

	ret = btfm_enable_slave_port(priv, port_num, is_rx, true,
				     priv->sample_rate ? priv->sample_rate : 48000);
	if (ret) {
		dev_err(&priv->pgd->dev, "btfm: enable slave port %u failed (%d)\n",
			port_num, ret);
		goto out;
	}

	sconfig.rate = priv->sample_rate ? priv->sample_rate : 48000;
	sconfig.bps = 16;
	sconfig.direction = substream->stream;
	sconfig.ch_count = 1;
	sconfig.chs = &ch;
	sconfig.port_mask = BIT(port_num);

	ret = slim_stream_prepare(*stream_p, &sconfig);
	if (ret) {
		dev_err(&priv->pgd->dev, "btfm: slim_stream_prepare failed (%d)\n", ret);
		btfm_enable_slave_port(priv, port_num, is_rx, false, sconfig.rate);
		goto out;
	}

	ret = slim_stream_enable(*stream_p);
	if (ret) {
		dev_err(&priv->pgd->dev, "btfm: slim_stream_enable failed (%d)\n", ret);
		slim_stream_unprepare(*stream_p);
		btfm_enable_slave_port(priv, port_num, is_rx, false, sconfig.rate);
		goto out;
	}

	if (is_rx)
		priv->rx_active = true;
	else
		priv->tx_active = true;
	priv->bt_soc_status = 1;

out:
	mutex_unlock(&priv->lock);
	return ret;
}

static void btfm_dai_shutdown(struct snd_pcm_substream *substream,
			      struct snd_soc_dai *dai)
{
	struct btfm_slim_priv *priv = snd_soc_component_get_drvdata(dai->component);
	bool is_rx = (substream->stream == SNDRV_PCM_STREAM_PLAYBACK);
	u8 port_num;

	mutex_lock(&priv->lock);
	if (is_rx && priv->rx_active) {
		port_num = (dai->id == BTFM_DAI_SPLIT_A2DP_RX) ?
			   SLAVE_SB_PGD_PORT_RX_A2P : SLAVE_SB_PGD_PORT_RX_SCO;
		if (priv->rx_stream) {
			slim_stream_disable(priv->rx_stream);
			slim_stream_unprepare(priv->rx_stream);
		}
		btfm_enable_slave_port(priv, port_num, true, false, priv->sample_rate);
		priv->rx_active = false;
	} else if (!is_rx && priv->tx_active) {
		port_num = SLAVE_SB_PGD_PORT_TX_SCO;
		if (priv->tx_stream) {
			slim_stream_disable(priv->tx_stream);
			slim_stream_unprepare(priv->tx_stream);
		}
		btfm_enable_slave_port(priv, port_num, false, false, priv->sample_rate);
		priv->tx_active = false;
	}
	mutex_unlock(&priv->lock);
}

static int btfm_dai_set_channel_map(struct snd_soc_dai *dai,
				    unsigned int tx_num, const unsigned int *tx_slot,
				    unsigned int rx_num, const unsigned int *rx_slot)
{
	struct btfm_slim_priv *priv = snd_soc_component_get_drvdata(dai->component);

	if (rx_num > 0 && rx_slot)
		priv->rx_ch = rx_slot[0];
	if (tx_num > 0 && tx_slot)
		priv->tx_ch = tx_slot[0];
	return 0;
}

static int btfm_dai_get_channel_map(const struct snd_soc_dai *dai,
				    unsigned int *tx_num, unsigned int *tx_slot,
				    unsigned int *rx_num, unsigned int *rx_slot)
{
	struct btfm_slim_priv *priv = snd_soc_component_get_drvdata(dai->component);

	if (dai->id == BTFM_DAI_SCO_TX) {
		if (tx_num && tx_slot) {
			*tx_num = 1;
			tx_slot[0] = priv->tx_ch ? priv->tx_ch : 159;
		}
		if (rx_num)
			*rx_num = 0;
	} else {
		if (rx_num && rx_slot) {
			*rx_num = 1;
			rx_slot[0] = priv->rx_ch ? priv->rx_ch : 157;
		}
		if (tx_num)
			*tx_num = 0;
	}
	return 0;
}

static const struct snd_soc_dai_ops btfm_dai_ops = {
	.hw_params = btfm_dai_hw_params,
	.prepare = btfm_dai_prepare,
	.shutdown = btfm_dai_shutdown,
	.set_channel_map = btfm_dai_set_channel_map,
	.get_channel_map = btfm_dai_get_channel_map,
};

static struct snd_soc_dai_driver btfm_slim_dais[] = {
	{
		.name = "btfm_bt_sco_a2dp_slim_rx",
		.id = BTFM_DAI_SCO_A2DP_RX,
		.playback = {
			.stream_name = "SCO A2DP RX Playback",
			.rates = SNDRV_PCM_RATE_8000 | SNDRV_PCM_RATE_16000 |
				 SNDRV_PCM_RATE_44100 | SNDRV_PCM_RATE_48000 |
				 SNDRV_PCM_RATE_88200 | SNDRV_PCM_RATE_96000,
			.formats = SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S24_LE,
			.rate_min = 8000,
			.rate_max = 96000,
			.channels_min = 1,
			.channels_max = 2,
		},
		.ops = &btfm_dai_ops,
	},
	{
		.name = "btfm_bt_sco_slim_tx",
		.id = BTFM_DAI_SCO_TX,
		.capture = {
			.stream_name = "SCO TX Capture",
			.rates = SNDRV_PCM_RATE_8000 | SNDRV_PCM_RATE_16000 |
				 SNDRV_PCM_RATE_44100 | SNDRV_PCM_RATE_48000 |
				 SNDRV_PCM_RATE_88200 | SNDRV_PCM_RATE_96000,
			.formats = SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S24_LE,
			.rate_min = 8000,
			.rate_max = 96000,
			.channels_min = 1,
			.channels_max = 2,
		},
		.ops = &btfm_dai_ops,
	},
};

static const struct snd_soc_dapm_widget btfm_dapm_widgets[] = {
	SND_SOC_DAPM_OUTPUT("BTFM RX Out"),
	SND_SOC_DAPM_INPUT("BTFM TX In"),
};

static const struct snd_soc_dapm_route btfm_dapm_routes[] = {
	{ "BTFM RX Out", NULL, "SCO A2DP RX Playback" },
	{ "SCO TX Capture", NULL, "BTFM TX In" },
};

static const struct snd_soc_component_driver btfm_slim_component_drv = {
	.name = "btfm-slim-martini",
	.controls = btfm_controls,
	.num_controls = ARRAY_SIZE(btfm_controls),
	.dapm_widgets = btfm_dapm_widgets,
	.num_dapm_widgets = ARRAY_SIZE(btfm_dapm_widgets),
	.dapm_routes = btfm_dapm_routes,
	.num_dapm_routes = ARRAY_SIZE(btfm_dapm_routes),
};

static ssize_t btfm_status_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct btfm_slim_priv *priv = dev_get_drvdata(dev);
	u8 msb = 0, lsb = 0;
	int lret = -ENODEV, rret = -ENODEV;

	mutex_lock(&priv->lock);
	lret = btfm_ensure_laddr(priv);
	if (!lret && priv->ifd) {
		rret = btfm_ifd_readb(priv, SLAVE_SB_SLAVE_HW_REV_MSB, &msb);
		if (!rret)
			rret = btfm_ifd_readb(priv, SLAVE_SB_SLAVE_HW_REV_LSB, &lsb);
	}
	mutex_unlock(&priv->lock);

	return sysfs_emit(buf,
			  "pgd_status=%d pgd_laddr=0x%x ifd_status=%d ifd_laddr=0x%x lret=%d hw_rev=0x%02x%02x rret=%d\n",
			  priv->pgd->status, priv->pgd->laddr,
			  priv->ifd ? priv->ifd->status : -1,
			  priv->ifd ? priv->ifd->laddr : 0,
			  lret, msb, lsb, rret);
}
static DEVICE_ATTR_RO(btfm_status);

static struct attribute *btfm_attributes[] = {
	&dev_attr_btfm_status.attr,
	NULL,
};

static const struct attribute_group btfm_attribute_group = {
	.attrs = btfm_attributes,
};

static void btfm_put_ifd(void *device)
{
	put_device(device);
}

static int btfm_slim_probe(struct slim_device *sdev)
{
	struct device *dev = &sdev->dev;
	struct device_node *ifd_np;
	struct btfm_slim_priv *priv;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	mutex_init(&priv->lock);
	priv->pgd = sdev;
	priv->rx_ch = 157;
	priv->tx_ch = 159;

	ifd_np = of_parse_phandle(dev->of_node, "slim-ifc-dev", 0);
	if (ifd_np) {
		priv->ifd = of_slim_get_device(sdev->ctrl, ifd_np);
		of_node_put(ifd_np);
		if (!priv->ifd)
			dev_warn(dev, "btfm: slim-ifc-dev not found yet\n");
		else {
			ret = devm_add_action_or_reset(dev, btfm_put_ifd, &priv->ifd->dev);
			if (ret)
				return ret;
		}
	}

	dev_set_drvdata(dev, priv);

	ret = devm_snd_soc_register_component(dev, &btfm_slim_component_drv,
					      btfm_slim_dais,
					      ARRAY_SIZE(btfm_slim_dais));
	if (ret) {
		dev_err(dev, "btfm: failed to register ASoC component: %d\n", ret);
		return ret;
	}

	ret = devm_device_add_group(dev, &btfm_attribute_group);
	if (ret)
		return ret;
	dev_info(dev, "btfm-slim-martini probed (ifd=%s)\n",
		 priv->ifd ? "ok" : "missing");
	return 0;
}

static void btfm_slim_remove(struct slim_device *sdev)
{
	struct btfm_slim_priv *priv = dev_get_drvdata(&sdev->dev);

	if (priv->rx_stream)
		slim_stream_free(priv->rx_stream);
	if (priv->tx_stream)
		slim_stream_free(priv->tx_stream);
}

static const struct slim_device_id btfm_slim_id[] = {
	{ 0x0217, 0x0221, 0x01, 0x00 },
	{}
};
MODULE_DEVICE_TABLE(slim, btfm_slim_id);

static struct slim_driver btfm_slim_driver = {
	.driver = {
		.name = "btfm-slim-martini",
	},
	.probe = btfm_slim_probe,
	.remove = btfm_slim_remove,
	.defer_laddr = true,
	.id_table = btfm_slim_id,
};
module_slim_driver(btfm_slim_driver);

MODULE_DESCRIPTION("Qualcomm QCA6490 SLIMbus codec driver for Martini");
MODULE_LICENSE("GPL");
