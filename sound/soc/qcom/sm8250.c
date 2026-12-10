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
#include "qdsp6/q6afe-bt-a2dp.h"
#include "common.h"
#include "usb_offload_utils.h"
#include "sdw.h"

#define MI2S_BCLK_RATE		1536000

struct sm8250_snd_data {
	bool stream_prepared[AFE_PORT_MAX];
	struct snd_soc_card *card;
	struct sdw_stream_runtime *sruntime[AFE_PORT_MAX];
	struct mutex sdw_lock;
	unsigned long sdw_rx_open_mask;
	unsigned long sdw_rx_prep_mask;
	bool sdw_rx_prepared;
	bool sdw_rx0_pins_off;
	bool sdw_rx1_pins_off;
	struct sdw_stream_runtime *sdw_rx_sruntime;
	unsigned long sdw_tx_open_mask;
	unsigned long sdw_tx_prep_mask;
	bool sdw_tx_prepared;
	struct sdw_stream_runtime *sdw_tx_sruntime;
	struct snd_soc_jack jack;
	struct snd_soc_jack usb_offload_jack;
	bool usb_offload_jack_setup;
	struct snd_soc_jack dp_jack;
	bool jack_setup;
};

static bool sm8250_is_shared_rx_sdw(int id)
{
	return id == RX_CODEC_DMA_RX_0 || id == RX_CODEC_DMA_RX_1;
}

static unsigned long sm8250_shared_rx_bit(int id)
{
	return id == RX_CODEC_DMA_RX_0 ? BIT(0) : BIT(1);
}

static bool sm8250_is_shared_tx_sdw(int id)
{
	return id == TX_CODEC_DMA_TX_3 || id == TX_CODEC_DMA_TX_4;
}

static unsigned long sm8250_shared_tx_bit(int id)
{
	return id == TX_CODEC_DMA_TX_3 ? BIT(0) : BIT(1);
}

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
static unsigned int martini_tx_cdc_dma_tx4_ch = 1;
static unsigned int martini_rx_cdc_dma_rx0_ch = 2;
static unsigned int martini_rx_cdc_dma_rx0_fmt = 0;
static unsigned int martini_rx_cdc_dma_rx0_rate = 0;
static unsigned int martini_rx_cdc_dma_rx1_ch = 1;
static unsigned int martini_rx_cdc_dma_rx1_fmt = 0;
static unsigned int martini_rx_cdc_dma_rx1_rate = 0;
static unsigned int martini_rx_ear_mode = 0;
static unsigned int martini_rx_hph_pwr_mode = 0;
static unsigned int martini_tert_mi2s_rx_ch = 2;
static unsigned int martini_tert_mi2s_rx_fmt = 0; /* 0: S16_LE, 1: S24_LE, 2: S24_3LE, 3: S32_LE */
static unsigned int martini_tert_mi2s_rx_rate = 0; /* 0: KHZ_48 */
static unsigned int martini_tx_cdc_dma_tx3_fmt = 0;
static unsigned int martini_tx_cdc_dma_tx3_rate = 0;
static unsigned int martini_bt_rate_rx = 48000;
static unsigned int martini_bt_rate_tx = 16000;

static int sm8250_be_hw_params_fixup(struct snd_soc_pcm_runtime *rtd,
				     struct snd_pcm_hw_params *params)
{
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct snd_interval *rate = hw_param_interval(params,
					SNDRV_PCM_HW_PARAM_RATE);
	struct snd_interval *channels = hw_param_interval(params,
					SNDRV_PCM_HW_PARAM_CHANNELS);
	struct snd_mask *fmt = hw_param_mask(params, SNDRV_PCM_HW_PARAM_FORMAT);

	if (cpu_dai->id == SLIMBUS_7_RX) {
		rate->min = rate->max = q6afe_bt_a2dp_is_configured() ?
			q6afe_bt_a2dp_get_sample_rate(martini_bt_rate_rx) :
			martini_bt_rate_rx;
		channels->min = channels->max = 1;
		snd_mask_set_format(fmt, SNDRV_PCM_FORMAT_S16_LE);
		return 0;
	} else if (cpu_dai->id == SLIMBUS_7_TX) {
		rate->min = rate->max = martini_bt_rate_tx;
		channels->min = channels->max = 1;
		snd_mask_set_format(fmt, SNDRV_PCM_FORMAT_S16_LE);
		return 0;
	}

	rate->min = rate->max = 48000;
	if (cpu_dai->id == TX_CODEC_DMA_TX_3)
		channels->min = channels->max = martini_tx_cdc_dma_tx3_ch;
	else if (cpu_dai->id == TX_CODEC_DMA_TX_4)
		channels->min = channels->max = martini_tx_cdc_dma_tx4_ch;
	else if (cpu_dai->id == RX_CODEC_DMA_RX_0)
		channels->min = channels->max = martini_rx_cdc_dma_rx0_ch;
	else if (cpu_dai->id == RX_CODEC_DMA_RX_1)
		channels->min = channels->max = martini_rx_cdc_dma_rx1_ch;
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

	{
		struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
		int ret = 0;

		if (sm8250_is_shared_rx_sdw(cpu_dai->id)) {
			unsigned long bit = sm8250_shared_rx_bit(cpu_dai->id);

			mutex_lock(&data->sdw_lock);
			if (!data->sdw_rx_open_mask) {
				ret = qcom_snd_sdw_startup(substream);
				if (!ret)
					data->sdw_rx_sruntime = qcom_snd_sdw_get_stream(substream);
			}
			if (!ret)
				data->sdw_rx_open_mask |= bit;
			mutex_unlock(&data->sdw_lock);
			return ret;
		}
		if (sm8250_is_shared_tx_sdw(cpu_dai->id)) {
			unsigned long bit = sm8250_shared_tx_bit(cpu_dai->id);

			mutex_lock(&data->sdw_lock);
			if (!data->sdw_tx_open_mask) {
				ret = qcom_snd_sdw_startup(substream);
				if (!ret)
					data->sdw_tx_sruntime = qcom_snd_sdw_get_stream(substream);
			}
			if (!ret)
				data->sdw_tx_open_mask |= bit;
			mutex_unlock(&data->sdw_lock);
			return ret;
		}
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

	if (sm8250_is_shared_rx_sdw(cpu_dai->id)) {
		unsigned long bit = sm8250_shared_rx_bit(cpu_dai->id);

		mutex_lock(&data->sdw_lock);
		data->sruntime[cpu_dai->id] = NULL;
		data->sdw_rx_prep_mask &= ~bit;
		data->sdw_rx_open_mask &= ~bit;
		if (!data->sdw_rx_open_mask) {
			if (data->sdw_rx_prepared && data->sdw_rx_sruntime)
				qcom_snd_sdw_hw_free(substream, data->sdw_rx_sruntime,
						     &data->sdw_rx_prepared);
			if (data->sdw_rx_sruntime) {
				sdw_release_stream(data->sdw_rx_sruntime);
				data->sdw_rx_sruntime = NULL;
			}
		}
		mutex_unlock(&data->sdw_lock);
		return;
	}
	if (sm8250_is_shared_tx_sdw(cpu_dai->id)) {
		unsigned long bit = sm8250_shared_tx_bit(cpu_dai->id);

		mutex_lock(&data->sdw_lock);
		data->sruntime[cpu_dai->id] = NULL;
		data->sdw_tx_prep_mask &= ~bit;
		data->sdw_tx_open_mask &= ~bit;
		if (!data->sdw_tx_open_mask) {
			if (data->sdw_tx_prepared && data->sdw_tx_sruntime)
				qcom_snd_sdw_hw_free(substream, data->sdw_tx_sruntime,
						     &data->sdw_tx_prepared);
			if (data->sdw_tx_sruntime) {
				sdw_release_stream(data->sdw_tx_sruntime);
				data->sdw_tx_sruntime = NULL;
			}
		}
		mutex_unlock(&data->sdw_lock);
		return;
	}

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

	if (cpu_dai->id == SLIMBUS_7_RX) {
		const unsigned int rx_ch[1] = { 157 };

		snd_soc_dai_set_channel_map(codec_dai, 0, NULL, 1, rx_ch);
		snd_soc_dai_set_channel_map(cpu_dai, 0, NULL, 1, rx_ch);
		return 0;
	} else if (cpu_dai->id == SLIMBUS_7_TX) {
		const unsigned int tx_ch[1] = { 159 };

		snd_soc_dai_set_channel_map(codec_dai, 1, tx_ch, 0, NULL);
		snd_soc_dai_set_channel_map(cpu_dai, 1, tx_ch, 0, NULL);
		return 0;
	}

	if (sm8250_is_shared_rx_sdw(cpu_dai->id)) {
		mutex_lock(&pdata->sdw_lock);
		pdata->sruntime[cpu_dai->id] = pdata->sdw_rx_sruntime;
		mutex_unlock(&pdata->sdw_lock);
		return 0;
	}
	if (sm8250_is_shared_tx_sdw(cpu_dai->id)) {
		struct snd_soc_dai *c_dai;
		unsigned int tx_ch[SDW_MAX_PORTS] = { 0 };
		unsigned int rx_ch[SDW_MAX_PORTS] = { 0 };
		unsigned int tx_ch_cnt = 0, rx_ch_cnt = 0;
		int j;

		for_each_rtd_codec_dais(rtd, j, c_dai) {
			/* Only query lpass_tx_macro DAI for active decimator bitmask */
			if (!c_dai->name || !strstr(c_dai->name, "tx_macro"))
				continue;
			if (!snd_soc_dai_get_channel_map(c_dai, &tx_ch_cnt, tx_ch,
							 &rx_ch_cnt, rx_ch))
				break;
		}
		if (tx_ch_cnt && tx_ch[0])
			snd_soc_dai_set_channel_map(cpu_dai, tx_ch_cnt, tx_ch, 0, NULL);
		else {
			unsigned int zero_mask = 0;
			snd_soc_dai_set_channel_map(cpu_dai, 0, &zero_mask, 0, NULL);
		}

		mutex_lock(&pdata->sdw_lock);
		pdata->sruntime[cpu_dai->id] = pdata->sdw_tx_sruntime;
		mutex_unlock(&pdata->sdw_lock);
		return 0;
	}

	return qcom_snd_sdw_hw_params(substream, params, &pdata->sruntime[cpu_dai->id]);
}

/*
 * Analog output endpoints that must be shut down *before* the stream stops,
 * grouped by playback backend so stopping one BE never kills an active path
 * on the other BE (e.g. dual speakers or speaker-and-headphones):
 *  - RX_CODEC_DMA_RX_0 (AIF1_PB): "EAR" (top earpiece / top stereo speaker),
 *                                 "HPHL" & "HPHR" (wired headphones)
 *  - RX_CODEC_DMA_RX_1 (AIF2_PB): "SIA8109 SPK" (bottom external speaker PA)
 */
static const char *const sm8250_rx0_out_pins[] = { "EAR", "HPHL", "HPHR" };
static const char *const sm8250_rx1_out_pins[] = { "SIA8109 SPK" };

static void sm8250_rx_out_pins_ctrl(struct snd_soc_pcm_runtime *rtd,
				    int dai_id, bool on)
{
	struct snd_soc_dapm_context *dapm = snd_soc_card_to_dapm(rtd->card);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	const char *const *pins;
	size_t npins, i;

	if (dai_id == RX_CODEC_DMA_RX_0) {
		pins = sm8250_rx0_out_pins;
		npins = ARRAY_SIZE(sm8250_rx0_out_pins);
		data->sdw_rx0_pins_off = !on;
	} else if (dai_id == RX_CODEC_DMA_RX_1) {
		pins = sm8250_rx1_out_pins;
		npins = ARRAY_SIZE(sm8250_rx1_out_pins);
		data->sdw_rx1_pins_off = !on;
	} else {
		return;
	}

	for (i = 0; i < npins; i++) {
		if (on)
			snd_soc_dapm_enable_pin(dapm, pins[i]);
		else
			snd_soc_dapm_disable_pin(dapm, pins[i]);
	}
}

static bool sm8250_rx_out_pins_are_off(struct sm8250_snd_data *data, int dai_id)
{
	if (dai_id == RX_CODEC_DMA_RX_0)
		return data->sdw_rx0_pins_off;
	if (dai_id == RX_CODEC_DMA_RX_1)
		return data->sdw_rx1_pins_off;
	return false;
}

static int sm8250_snd_trigger(struct snd_pcm_substream *substream, int cmd)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);

	if (substream->stream != SNDRV_PCM_STREAM_PLAYBACK ||
	    !sm8250_is_shared_rx_sdw(cpu_dai->id))
		return 0;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
		if (sm8250_rx_out_pins_are_off(data, cpu_dai->id)) {
			struct snd_soc_dai *dai;
			int i;

			sm8250_rx_out_pins_ctrl(rtd, cpu_dai->id, true);
			snd_soc_dapm_sync(snd_soc_card_to_dapm(rtd->card));
			for_each_rtd_codec_dais(rtd, i, dai)
				if (snd_soc_dai_stream_valid(dai, substream->stream))
					snd_soc_dai_digital_mute(dai, 0, substream->stream);
		}
		break;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	{
		struct snd_soc_dai *dai;
		int i;

		/*
		 * Stock order (wcd937x HPH/EAR/AUX PA PRE_PMD -> SLV_BOLERO_EVT_RX_MUTE):
		 * RX_MACRO digital mute first, let the soft-mute ramp settle,
		 * then power down this BE's analog PAs while the stream still runs.
		 */
		for_each_rtd_codec_dais(rtd, i, dai)
			if (snd_soc_dai_stream_valid(dai, substream->stream))
				snd_soc_dai_digital_mute(dai, 1, substream->stream);
		usleep_range(5000, 5500);

		dev_info(rtd->dev, "POP332 BE STOP (dai=%d): RX muted, PAs off first\n",
			 cpu_dai->id);
		sm8250_rx_out_pins_ctrl(rtd, cpu_dai->id, false);
		snd_soc_dapm_sync(snd_soc_card_to_dapm(rtd->card));
		dev_info(rtd->dev, "POP332 BE STOP (dai=%d): analog paths down\n",
			 cpu_dai->id);
		break;
	}
	}
	return 0;
}

static int sm8250_snd_prepare(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct sdw_stream_runtime *sruntime = data->sruntime[cpu_dai->id];
	int ret = 0;

	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK &&
	    sm8250_is_shared_rx_sdw(cpu_dai->id))
		sm8250_rx_out_pins_ctrl(rtd, cpu_dai->id, true);

	if (sm8250_is_shared_rx_sdw(cpu_dai->id)) {
		unsigned long bit = sm8250_shared_rx_bit(cpu_dai->id);

		mutex_lock(&data->sdw_lock);
		if (!data->sdw_rx_prepared)
			ret = qcom_snd_sdw_prepare(substream, data->sdw_rx_sruntime,
						   &data->sdw_rx_prepared);
		if (!ret)
			data->sdw_rx_prep_mask |= bit;
		mutex_unlock(&data->sdw_lock);
		return ret;
	}
	if (sm8250_is_shared_tx_sdw(cpu_dai->id)) {
		unsigned long bit = sm8250_shared_tx_bit(cpu_dai->id);

		mutex_lock(&data->sdw_lock);
		if (!data->sdw_tx_prepared)
			ret = qcom_snd_sdw_prepare(substream, data->sdw_tx_sruntime,
						   &data->sdw_tx_prepared);
		if (!ret)
			data->sdw_tx_prep_mask |= bit;
		mutex_unlock(&data->sdw_lock);
		return ret;
	}

	return qcom_snd_sdw_prepare(substream, sruntime,
				    &data->stream_prepared[cpu_dai->id]);
}

static int sm8250_snd_hw_free(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct sdw_stream_runtime *sruntime = data->sruntime[cpu_dai->id];
	int ret = 0;

	if (sm8250_is_shared_rx_sdw(cpu_dai->id)) {
		unsigned long bit = sm8250_shared_rx_bit(cpu_dai->id);

		mutex_lock(&data->sdw_lock);
		data->sdw_rx_prep_mask &= ~bit;
		if (!data->sdw_rx_prep_mask && data->sdw_rx_prepared)
			ret = qcom_snd_sdw_hw_free(substream, data->sdw_rx_sruntime,
						   &data->sdw_rx_prepared);
		mutex_unlock(&data->sdw_lock);
		return ret;
	}
	if (sm8250_is_shared_tx_sdw(cpu_dai->id)) {
		unsigned long bit = sm8250_shared_tx_bit(cpu_dai->id);

		mutex_lock(&data->sdw_lock);
		data->sdw_tx_prep_mask &= ~bit;
		if (!data->sdw_tx_prep_mask && data->sdw_tx_prepared)
			ret = qcom_snd_sdw_hw_free(substream, data->sdw_tx_sruntime,
						   &data->sdw_tx_prepared);
		mutex_unlock(&data->sdw_lock);
		return ret;
	}

	return qcom_snd_sdw_hw_free(substream, sruntime,
				    &data->stream_prepared[cpu_dai->id]);
}

static const struct snd_soc_ops sm8250_be_ops = {
	.startup = sm8250_snd_startup,
	.shutdown = sm8250_snd_shutdown,
	.hw_params = sm8250_snd_hw_params,
	.hw_free = sm8250_snd_hw_free,
	.prepare = sm8250_snd_prepare,
	.trigger = sm8250_snd_trigger,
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

static const char *const martini_bt_rate_text[] = {
	"KHZ_8", "KHZ_16", "KHZ_44P1", "KHZ_48", "KHZ_88P2", "KHZ_96"
};
static const unsigned int martini_bt_rates[] = {
	8000, 16000, 44100, 48000, 88200, 96000
};
static const struct soc_enum martini_bt_rate_enum =
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(martini_bt_rate_text), martini_bt_rate_text);

static unsigned int martini_bt_rate_to_idx(unsigned int rate)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(martini_bt_rates); i++)
		if (martini_bt_rates[i] == rate)
			return i;
	return 3; /* KHZ_48 */
}

static int martini_bt_rate_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = martini_bt_rate_to_idx(martini_bt_rate_rx);
	return 0;
}

static int martini_bt_rate_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	unsigned int idx = u->value.enumerated.item[0];

	if (idx < ARRAY_SIZE(martini_bt_rates)) {
		martini_bt_rate_rx = martini_bt_rates[idx];
		martini_bt_rate_tx = martini_bt_rates[idx];
	}
	return 0;
}

static int martini_bt_rate_rx_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = martini_bt_rate_to_idx(martini_bt_rate_rx);
	return 0;
}

static int martini_bt_rate_rx_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	unsigned int idx = u->value.enumerated.item[0];

	if (idx < ARRAY_SIZE(martini_bt_rates))
		martini_bt_rate_rx = martini_bt_rates[idx];
	return 0;
}

static int martini_bt_rate_tx_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = martini_bt_rate_to_idx(martini_bt_rate_tx);
	return 0;
}

static int martini_bt_rate_tx_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	unsigned int idx = u->value.enumerated.item[0];

	if (idx < ARRAY_SIZE(martini_bt_rates))
		martini_bt_rate_tx = martini_bt_rates[idx];
	return 0;
}

static const char *const martini_on_off_text[] = { "OFF", "ON" };
static const char *const martini_hph_pwr_text[] = { "ULP", "LOHIFI", "HIFI" };
static const struct soc_enum martini_on_off_enum =
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(martini_on_off_text), martini_on_off_text);
static const struct soc_enum martini_hph_pwr_enum =
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(martini_hph_pwr_text), martini_hph_pwr_text);

static int martini_tx4_ch_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = (martini_tx_cdc_dma_tx4_ch > 0 && martini_tx_cdc_dma_tx4_ch <= 4) ?
		(martini_tx_cdc_dma_tx4_ch - 1) : 0;
	return 0;
}
static int martini_tx4_ch_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	if (u->value.enumerated.item[0] < ARRAY_SIZE(martini_ch_text))
		martini_tx_cdc_dma_tx4_ch = u->value.enumerated.item[0] + 1;
	return 0;
}
static int martini_rx0_ch_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = (martini_rx_cdc_dma_rx0_ch > 0 && martini_rx_cdc_dma_rx0_ch <= 4) ?
		(martini_rx_cdc_dma_rx0_ch - 1) : 1;
	return 0;
}
static int martini_rx0_ch_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	if (u->value.enumerated.item[0] < ARRAY_SIZE(martini_ch_text))
		martini_rx_cdc_dma_rx0_ch = u->value.enumerated.item[0] + 1;
	return 0;
}
static int martini_rx0_fmt_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = martini_rx_cdc_dma_rx0_fmt;
	return 0;
}
static int martini_rx0_fmt_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	if (u->value.enumerated.item[0] < ARRAY_SIZE(martini_fmt_text))
		martini_rx_cdc_dma_rx0_fmt = u->value.enumerated.item[0];
	return 0;
}
static int martini_rx0_rate_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = martini_rx_cdc_dma_rx0_rate;
	return 0;
}
static int martini_rx0_rate_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	if (u->value.enumerated.item[0] < ARRAY_SIZE(martini_rate_text))
		martini_rx_cdc_dma_rx0_rate = u->value.enumerated.item[0];
	return 0;
}
static int martini_rx1_ch_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = (martini_rx_cdc_dma_rx1_ch > 0 && martini_rx_cdc_dma_rx1_ch <= 4) ?
		(martini_rx_cdc_dma_rx1_ch - 1) : 0;
	return 0;
}
static int martini_rx1_ch_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	if (u->value.enumerated.item[0] < ARRAY_SIZE(martini_ch_text))
		martini_rx_cdc_dma_rx1_ch = u->value.enumerated.item[0] + 1;
	return 0;
}
static int martini_rx1_fmt_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = martini_rx_cdc_dma_rx1_fmt;
	return 0;
}
static int martini_rx1_fmt_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	if (u->value.enumerated.item[0] < ARRAY_SIZE(martini_fmt_text))
		martini_rx_cdc_dma_rx1_fmt = u->value.enumerated.item[0];
	return 0;
}
static int martini_rx1_rate_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = martini_rx_cdc_dma_rx1_rate;
	return 0;
}
static int martini_rx1_rate_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	if (u->value.enumerated.item[0] < ARRAY_SIZE(martini_rate_text))
		martini_rx_cdc_dma_rx1_rate = u->value.enumerated.item[0];
	return 0;
}
static int martini_ear_mode_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = martini_rx_ear_mode;
	return 0;
}
static int martini_ear_mode_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	if (u->value.enumerated.item[0] < ARRAY_SIZE(martini_on_off_text))
		martini_rx_ear_mode = u->value.enumerated.item[0];
	return 0;
}
static int martini_hph_pwr_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = martini_rx_hph_pwr_mode;
	return 0;
}
static int martini_hph_pwr_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	if (u->value.enumerated.item[0] < ARRAY_SIZE(martini_hph_pwr_text))
		martini_rx_hph_pwr_mode = u->value.enumerated.item[0];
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
	SOC_ENUM_EXT("BT SampleRate", martini_bt_rate_enum,
		     martini_bt_rate_get, martini_bt_rate_put),
	SOC_ENUM_EXT("BT SampleRate RX", martini_bt_rate_enum,
		     martini_bt_rate_rx_get, martini_bt_rate_rx_put),
	SOC_ENUM_EXT("BT SampleRate TX", martini_bt_rate_enum,
		     martini_bt_rate_tx_get, martini_bt_rate_tx_put),
	SOC_ENUM_EXT("TX_CDC_DMA_TX_4 Channels", martini_ch_enum,
		     martini_tx4_ch_get, martini_tx4_ch_put),
	SOC_ENUM_EXT("RX_CDC_DMA_RX_0 Channels", martini_ch_enum,
		     martini_rx0_ch_get, martini_rx0_ch_put),
	SOC_ENUM_EXT("RX_CDC_DMA_RX_0 Format", martini_fmt_enum,
		     martini_rx0_fmt_get, martini_rx0_fmt_put),
	SOC_ENUM_EXT("RX_CDC_DMA_RX_0 SampleRate", martini_rate_enum,
		     martini_rx0_rate_get, martini_rx0_rate_put),
	SOC_ENUM_EXT("RX_CDC_DMA_RX_1 Channels", martini_ch_enum,
		     martini_rx1_ch_get, martini_rx1_ch_put),
	SOC_ENUM_EXT("RX_CDC_DMA_RX_1 Format", martini_fmt_enum,
		     martini_rx1_fmt_get, martini_rx1_fmt_put),
	SOC_ENUM_EXT("RX_CDC_DMA_RX_1 SampleRate", martini_rate_enum,
		     martini_rx1_rate_get, martini_rx1_rate_put),
	SOC_ENUM_EXT("RX_EAR Mode", martini_on_off_enum,
		     martini_ear_mode_get, martini_ear_mode_put),
	SOC_ENUM_EXT("RX_HPH_PWR_MODE", martini_hph_pwr_enum,
		     martini_hph_pwr_get, martini_hph_pwr_put),
};

static int martini_audio_late_probe(struct snd_soc_card *card)
{
	return q6afe_bt_a2dp_add_controls(card);
}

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

	mutex_init(&data->sdw_lock);
	card->dev = dev;
	dev_set_drvdata(dev, card);
	snd_soc_card_set_drvdata(card, data);
	ret = qcom_snd_parse_of(card);
	if (ret)
		return ret;

	card->driver_name = of_device_get_match_data(dev);
	if (of_device_is_compatible(dev->of_node, "oneplus,martini-sndcard") ||
	    of_device_is_compatible(dev->of_node, "oplus,sm7325-sndcard")) {
		card->late_probe = martini_audio_late_probe;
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
	{ .compatible = "oplus,sm7325-sndcard", .data = "sm7325" },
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
