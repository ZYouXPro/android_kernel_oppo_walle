// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2020, Linaro Limited

#include <dt-bindings/sound/qcom,q6afe.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <sound/soc.h>
#include <sound/soc-dapm.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <linux/soundwire/sdw.h>
#include <sound/jack.h>
#include <linux/input-event-codes.h>
#include "qdsp6/q6afe.h"
#include "common.h"
#include "usb_offload_utils.h"
#include "sdw.h"

#define MI2S_BCLK_RATE		1536000

struct sm8250_snd_data {
	bool stream_prepared[AFE_PORT_MAX];
	struct snd_soc_card *card;
	struct sdw_stream_runtime *sruntime[AFE_PORT_MAX];
	struct snd_soc_jack jack;
	struct snd_soc_jack usb_offload_jack;
	bool usb_offload_jack_setup;
	struct snd_soc_jack dp_jack;
	bool jack_setup;
};

static int sm8250_snd_init(struct snd_soc_pcm_runtime *rtd)
{
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);

	switch (cpu_dai->id) {
	case DISPLAY_PORT_RX:
		return qcom_snd_dp_jack_setup(rtd, &data->dp_jack, 0);
	case USB_RX:
		return qcom_snd_usb_offload_jack_setup(rtd, &data->usb_offload_jack,
						       &data->usb_offload_jack_setup);
	default:
		return qcom_snd_wcd_jack_setup(rtd, &data->jack, &data->jack_setup);
	}
}

static void sm8250_snd_exit(struct snd_soc_pcm_runtime *rtd)
{
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);

	if (cpu_dai->id == USB_RX)
		qcom_snd_usb_offload_jack_remove(rtd,
						 &data->usb_offload_jack_setup);

}

static unsigned int martini_tx_cdc_dma_tx3_ch = 2;
static unsigned int martini_tert_mi2s_rx_ch = 2;
static unsigned int martini_tert_mi2s_rx_fmt = 0; /* 0: S16_LE, 1: S24_LE, 2: S24_3LE, 3: S32_LE */
static unsigned int martini_tert_mi2s_rx_rate = 0; /* 0: KHZ_48 */
static unsigned int martini_tx_cdc_dma_tx3_fmt = 0;
static unsigned int martini_tx_cdc_dma_tx3_rate = 0;

static int sm8250_be_hw_params_fixup(struct snd_soc_pcm_runtime *rtd,
				     struct snd_pcm_hw_params *params)
{
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct snd_interval *rate = hw_param_interval(params,
					SNDRV_PCM_HW_PARAM_RATE);
	struct snd_interval *channels = hw_param_interval(params,
					SNDRV_PCM_HW_PARAM_CHANNELS);
	struct snd_mask *fmt = hw_param_mask(params, SNDRV_PCM_HW_PARAM_FORMAT);

	rate->min = rate->max = 48000;
	if (cpu_dai->id == TX_CODEC_DMA_TX_3)
		channels->min = channels->max = martini_tx_cdc_dma_tx3_ch;
	else
		channels->min = channels->max = 2;
	if (cpu_dai->id == TERTIARY_MI2S_RX || cpu_dai->id == TERTIARY_MI2S_TX)
		snd_mask_set_format(fmt, SNDRV_PCM_FORMAT_S24_LE);
	else
		snd_mask_set_format(fmt, SNDRV_PCM_FORMAT_S16_LE);

	return 0;
}

static int sm8250_snd_startup(struct snd_pcm_substream *substream)
{
	unsigned int fmt = SND_SOC_DAIFMT_BP_FP;
	unsigned int codec_dai_fmt = SND_SOC_DAIFMT_BC_FC;
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct snd_soc_dai *codec_dai = snd_soc_rtd_to_codec(rtd, 0);

	switch (cpu_dai->id) {
	case PRIMARY_MI2S_RX:
		codec_dai_fmt |= SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S;
		snd_soc_dai_set_sysclk(cpu_dai,
			Q6AFE_LPASS_CLK_ID_PRI_MI2S_IBIT,
			MI2S_BCLK_RATE, SNDRV_PCM_STREAM_PLAYBACK);
		snd_soc_dai_set_fmt(cpu_dai, fmt);
		snd_soc_dai_set_fmt(codec_dai, codec_dai_fmt);
		break;
	case SECONDARY_MI2S_RX:
		codec_dai_fmt |= SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S;
		snd_soc_dai_set_sysclk(cpu_dai,
			Q6AFE_LPASS_CLK_ID_SEC_MI2S_IBIT,
			MI2S_BCLK_RATE, SNDRV_PCM_STREAM_PLAYBACK);
		snd_soc_dai_set_fmt(cpu_dai, fmt);
		snd_soc_dai_set_fmt(codec_dai, codec_dai_fmt);
		break;
	case TERTIARY_MI2S_RX:
	case TERTIARY_MI2S_TX: {
		struct snd_soc_dai *c_dai;
		int j;

		codec_dai_fmt |= SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S;
		snd_soc_dai_set_sysclk(cpu_dai,
			Q6AFE_LPASS_CLK_ID_TER_MI2S_IBIT,
			MI2S_BCLK_RATE * 2, substream->stream);
		snd_soc_dai_set_fmt(cpu_dai, fmt);
		for_each_rtd_codec_dais(rtd, j, c_dai)
			snd_soc_dai_set_fmt(c_dai, codec_dai_fmt);
		break;
	}
	default:
		break;
	}

	return qcom_snd_sdw_startup(substream);
}

static void sm8250_snd_shutdown(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct sdw_stream_runtime *sruntime = qcom_snd_sdw_get_stream(substream);

	if (cpu_dai->id == TERTIARY_MI2S_RX || cpu_dai->id == TERTIARY_MI2S_TX)
		snd_soc_dai_set_sysclk(cpu_dai,
			Q6AFE_LPASS_CLK_ID_TER_MI2S_IBIT,
			0, substream->stream);

	data->sruntime[cpu_dai->id] = NULL;
	sdw_release_stream(sruntime);
}

static int sm8250_snd_hw_params(struct snd_pcm_substream *substream,
				struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct snd_soc_dai *codec_dai = snd_soc_rtd_to_codec(rtd, 0);
	struct sm8250_snd_data *pdata = snd_soc_card_get_drvdata(rtd->card);

	return qcom_snd_sdw_hw_params(substream, params, &pdata->sruntime[cpu_dai->id]);
}

static int sm8250_snd_prepare(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct sdw_stream_runtime *sruntime = data->sruntime[cpu_dai->id];

	return qcom_snd_sdw_prepare(substream, sruntime,
				    &data->stream_prepared[cpu_dai->id]);
}

static int sm8250_snd_hw_free(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct sdw_stream_runtime *sruntime = data->sruntime[cpu_dai->id];

	return qcom_snd_sdw_hw_free(substream, sruntime,
				    &data->stream_prepared[cpu_dai->id]);
}

static const struct snd_soc_ops sm8250_be_ops = {
	.startup = sm8250_snd_startup,
	.shutdown = sm8250_snd_shutdown,
	.hw_params = sm8250_snd_hw_params,
	.hw_free = sm8250_snd_hw_free,
	.prepare = sm8250_snd_prepare,
};

static void sm8250_add_be_ops(struct snd_soc_card *card)
{
	struct snd_soc_dai_link *link;
	int i;

	for_each_card_prelinks(card, i, link) {
		if (link->no_pcm == 1) {
			link->init = sm8250_snd_init;
			link->exit = sm8250_snd_exit;
			link->be_hw_params_fixup = sm8250_be_hw_params_fixup;
			link->ops = &sm8250_be_ops;
		}
	}
}

#define MARTINI_CVD_VERSION_SIZE 31

static int martini_cvd_version_info(struct snd_kcontrol *control,
				    struct snd_ctl_elem_info *info)
{
	info->type = SNDRV_CTL_ELEM_TYPE_BYTES;
	info->count = MARTINI_CVD_VERSION_SIZE;
	return 0;
}

static int martini_cvd_version_get(struct snd_kcontrol *control,
				   struct snd_ctl_elem_value *value)
{
	/* Match the stock fallback until the MVM version query is ported. */
	static const char fallback[MARTINI_CVD_VERSION_SIZE] = "0.0";

	memcpy(value->value.bytes.data, fallback, sizeof(fallback));
	return 0;
}

static const char *const martini_ch_text[] = { "One", "Two", "Three", "Four" };
static const char *const martini_fmt_text[] = { "S16_LE", "S24_LE", "S24_3LE", "S32_LE", "UNPACKED" };
static const char *const martini_rate_text[] = { "KHZ_48", "KHZ_8", "KHZ_16", "KHZ_32", "KHZ_44P1", "KHZ_96", "KHZ_192" };

static const struct soc_enum martini_ch_enum =
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(martini_ch_text), martini_ch_text);
static const struct soc_enum martini_fmt_enum =
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(martini_fmt_text), martini_fmt_text);
static const struct soc_enum martini_rate_enum =
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(martini_rate_text), martini_rate_text);

static int martini_tx3_ch_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.enumerated.item[0] = (martini_tx_cdc_dma_tx3_ch > 0 && martini_tx_cdc_dma_tx3_ch <= 4) ?
		(martini_tx_cdc_dma_tx3_ch - 1) : 1;
	return 0;
}

static int martini_tx3_ch_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned int val = ucontrol->value.enumerated.item[0];
	if (val < ARRAY_SIZE(martini_ch_text))
		martini_tx_cdc_dma_tx3_ch = val + 1;
	return 0;
}

static int martini_tert_ch_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.enumerated.item[0] = (martini_tert_mi2s_rx_ch > 0 && martini_tert_mi2s_rx_ch <= 4) ?
		(martini_tert_mi2s_rx_ch - 1) : 1;
	return 0;
}

static int martini_tert_ch_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned int val = ucontrol->value.enumerated.item[0];
	if (val < ARRAY_SIZE(martini_ch_text))
		martini_tert_mi2s_rx_ch = val + 1;
	return 0;
}

static int martini_tert_fmt_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.enumerated.item[0] = martini_tert_mi2s_rx_fmt;
	return 0;
}

static int martini_tert_fmt_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned int val = ucontrol->value.enumerated.item[0];
	if (val < ARRAY_SIZE(martini_fmt_text))
		martini_tert_mi2s_rx_fmt = val;
	return 0;
}

static int martini_tert_rate_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.enumerated.item[0] = martini_tert_mi2s_rx_rate;
	return 0;
}

static int martini_tert_rate_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned int val = ucontrol->value.enumerated.item[0];
	if (val < ARRAY_SIZE(martini_rate_text))
		martini_tert_mi2s_rx_rate = val;
	return 0;
}

static int martini_tx3_fmt_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.enumerated.item[0] = martini_tx_cdc_dma_tx3_fmt;
	return 0;
}

static int martini_tx3_fmt_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned int val = ucontrol->value.enumerated.item[0];
	if (val < ARRAY_SIZE(martini_fmt_text))
		martini_tx_cdc_dma_tx3_fmt = val;
	return 0;
}

static int martini_tx3_rate_get(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	ucontrol->value.enumerated.item[0] = martini_tx_cdc_dma_tx3_rate;
	return 0;
}

static int martini_tx3_rate_put(struct snd_kcontrol *kcontrol, struct snd_ctl_elem_value *ucontrol)
{
	unsigned int val = ucontrol->value.enumerated.item[0];
	if (val < ARRAY_SIZE(martini_rate_text))
		martini_tx_cdc_dma_tx3_rate = val;
	return 0;
}

static const struct snd_kcontrol_new martini_extra_controls[] = {
	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "CVD Version",
		.access = SNDRV_CTL_ELEM_ACCESS_READ,
		.info = martini_cvd_version_info,
		.get = martini_cvd_version_get,
	},
	SOC_ENUM_EXT("TX_CDC_DMA_TX_3 Channels", martini_ch_enum,
		     martini_tx3_ch_get, martini_tx3_ch_put),
	SOC_ENUM_EXT("TX_CDC_DMA_TX_3 Format", martini_fmt_enum,
		     martini_tx3_fmt_get, martini_tx3_fmt_put),
	SOC_ENUM_EXT("TX_CDC_DMA_TX_3 SampleRate", martini_rate_enum,
		     martini_tx3_rate_get, martini_tx3_rate_put),
	SOC_ENUM_EXT("TERT_MI2S_RX Channels", martini_ch_enum,
		     martini_tert_ch_get, martini_tert_ch_put),
	SOC_ENUM_EXT("TERT_MI2S_RX Format", martini_fmt_enum,
		     martini_tert_fmt_get, martini_tert_fmt_put),
	SOC_ENUM_EXT("TERT_MI2S_RX SampleRate", martini_rate_enum,
		     martini_tert_rate_get, martini_tert_rate_put),
};

static int sm8250_platform_probe(struct platform_device *pdev)
{
	struct snd_soc_card *card;
	struct sm8250_snd_data *data;
	struct device *dev = &pdev->dev;
	int ret;

	card = devm_kzalloc(dev, sizeof(*card), GFP_KERNEL);
	if (!card)
		return -ENOMEM;

	card->owner = THIS_MODULE;
	/* Allocate the private data */
	data = devm_kzalloc(dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	card->dev = dev;
	dev_set_drvdata(dev, card);
	snd_soc_card_set_drvdata(card, data);
	ret = qcom_snd_parse_of(card);
	if (ret)
		return ret;

	card->driver_name = of_device_get_match_data(dev);
	if (of_device_is_compatible(dev->of_node, "oneplus,martini-sndcard")) {
		card->controls = martini_extra_controls;
		card->num_controls = ARRAY_SIZE(martini_extra_controls);
	}
	sm8250_add_be_ops(card);
	return devm_snd_soc_register_card(dev, card);
}

static const struct of_device_id snd_sm8250_dt_match[] = {
	{ .compatible = "fairphone,fp4-sndcard", .data = "sm7225" },
	{ .compatible = "fairphone,fp5-sndcard", .data = "qcm6490" },
	{ .compatible = "qcom,qrb4210-rb2-sndcard", .data = "sm4250" },
	{ .compatible = "qcom,qrb5165-rb5-sndcard", .data = "sm8250" },
	{ .compatible = "qcom,sm8250-sndcard", .data = "sm8250" },
	{ .compatible = "oneplus,martini-sndcard", .data = "sm8350" },
	{}
};

MODULE_DEVICE_TABLE(of, snd_sm8250_dt_match);

static struct platform_driver snd_sm8250_driver = {
	.probe  = sm8250_platform_probe,
	.driver = {
		.name = "snd-sm8250",
		.of_match_table = snd_sm8250_dt_match,
	},
};
module_platform_driver(snd_sm8250_driver);
MODULE_AUTHOR("Srinivas Kandagatla <srinivas.kandagatla@linaro.org");
MODULE_DESCRIPTION("SM8250 ASoC Machine Driver");
MODULE_LICENSE("GPL");
