// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm ADSP Bluetooth A2DP Hardware Offload encoder configuration
 * for SLIMBUS_7_RX (0x400e) on SM8350/Martini.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <sound/pcm.h>
#include <sound/soc.h>
#include "q6afe.h"
#include "q6core.h"
#include "q6afe-bt-a2dp.h"

#define AFE_PORT_ID_SLIMBUS_7_RX	0x400e

static DEFINE_MUTEX(bt_a2dp_lock);

struct bt_a2dp_state {
	struct afe_enc_config enc_cfg;
	u32 afe_in_channels;
	u32 afe_in_bit_width;
	u32 slim7_rx_adm_ch;
	u32 slim7_tx_adm_ch;
	struct avcs_load_unload_modules_payload *loaded_mods;
	bool mods_loaded;
};

static struct bt_a2dp_state g_a2dp = {
	.afe_in_channels = 2,
	.afe_in_bit_width = 16,
	.slim7_rx_adm_ch = 2,
	.slim7_tx_adm_ch = 1,
};

bool q6afe_bt_a2dp_is_configured(void)
{
	return g_a2dp.enc_cfg.format != 0;
}
EXPORT_SYMBOL_GPL(q6afe_bt_a2dp_is_configured);

u32 q6afe_bt_a2dp_get_in_channels(void)
{
	if (g_a2dp.afe_in_channels >= 1 && g_a2dp.afe_in_channels <= 2)
		return g_a2dp.afe_in_channels;
	if (g_a2dp.slim7_rx_adm_ch >= 1 && g_a2dp.slim7_rx_adm_ch <= 2)
		return g_a2dp.slim7_rx_adm_ch;
	return 2;
}
EXPORT_SYMBOL_GPL(q6afe_bt_a2dp_get_in_channels);

u32 q6afe_bt_a2dp_get_in_bit_width(void)
{
	if (g_a2dp.afe_in_bit_width == 16 || g_a2dp.afe_in_bit_width == 24 ||
	    g_a2dp.afe_in_bit_width == 32)
		return g_a2dp.afe_in_bit_width;
	return 16;
}
EXPORT_SYMBOL_GPL(q6afe_bt_a2dp_get_in_bit_width);

u32 q6afe_bt_a2dp_get_sample_rate(u32 fallback_rate)
{
	u32 fmt = g_a2dp.enc_cfg.format;
	u32 sr = 0;

	/* Per vendor q6afe.c: SBC & AAC_V2 use SLIMBUS_7_RX backend rate (BT SampleRate) */
	switch (fmt) {
	case ASM_MEDIA_FMT_LDAC:
		sr = g_a2dp.enc_cfg.data.ldac_config.custom_config.sample_rate;
		break;
	case ASM_MEDIA_FMT_APTX_ADAPTIVE:
		sr = g_a2dp.enc_cfg.data.aptx_ad_config.custom_cfg.sample_rate;
		break;
	case ASM_MEDIA_FMT_LC3:
		sr = g_a2dp.enc_cfg.data.lc3_enc_config.enc_codec.to_Air_cfg.toAirConfig.sampling_freq;
		break;
	default:
		break;
	}
	switch (sr) {
	case 8000:
	case 16000:
	case 32000:
	case 44100:
	case 48000:
	case 88200:
	case 96000:
	case 176400:
	case 192000:
		return sr;
	default:
		return fallback_rate;
	}
}
EXPORT_SYMBOL_GPL(q6afe_bt_a2dp_get_sample_rate);

void q6afe_bt_a2dp_pre_start(u16 port_id, u16 *data_format)
{
	if (port_id != AFE_PORT_ID_SLIMBUS_7_RX || !data_format)
		return;
	mutex_lock(&bt_a2dp_lock);
	if (g_a2dp.enc_cfg.format != 0)
		*data_format = AFE_SB_DATA_FORMAT_GENERIC_COMPRESSED;
	mutex_unlock(&bt_a2dp_lock);
}
EXPORT_SYMBOL_GPL(q6afe_bt_a2dp_pre_start);

static int bt_a2dp_load_avcs_modules_locked(u32 format)
{
	size_t psz;
	int ret;

	if (g_a2dp.mods_loaded && g_a2dp.loaded_mods) {
		q6core_avcs_load_unload_modules(g_a2dp.loaded_mods, false);
		kfree(g_a2dp.loaded_mods);
		g_a2dp.loaded_mods = NULL;
		g_a2dp.mods_loaded = false;
	}

	psz = sizeof(uint32_t) +
	      2 * sizeof(struct avcs_load_unload_modules_sec_payload);
	g_a2dp.loaded_mods = kzalloc(psz, GFP_KERNEL);
	if (!g_a2dp.loaded_mods)
		return -ENOMEM;

	g_a2dp.loaded_mods->num_modules = 2;
	g_a2dp.loaded_mods->load_unload_info[0].module_type =
		AMDB_MODULE_TYPE_PACKETIZER;
	g_a2dp.loaded_mods->load_unload_info[0].id1 =
		(format == ASM_MEDIA_FMT_LC3) ?
		AVS_MODULE_ID_PACKETIZER_COP_V2 : AVS_MODULE_ID_PACKETIZER_COP;

	g_a2dp.loaded_mods->load_unload_info[1].module_type =
		AMDB_MODULE_TYPE_ENCODER;
	g_a2dp.loaded_mods->load_unload_info[1].id1 = format;

	ret = q6core_avcs_load_unload_modules(g_a2dp.loaded_mods, true);
	if (ret < 0) {
		pr_err("q6afe-bt-a2dp: AVCS load modules for 0x%x failed (%d)\n",
		       format, ret);
		kfree(g_a2dp.loaded_mods);
		g_a2dp.loaded_mods = NULL;
		return ret;
	}
	g_a2dp.mods_loaded = true;
	return 0;
}

int q6afe_bt_a2dp_post_cfg(struct q6afe_port *port, u16 port_id,
			   u32 slim_sample_rate, u16 slim_bit_width,
			   u16 slim_num_channels)
{
	struct afe_enc_cfg_blk_param_t *enc_blk = NULL;
	struct avs_enc_packetizer_id_param_t pkt_id;
	struct avs_enc_set_scrambler_param_t scram;
	struct afe_port_media_type_t media_type;
	u32 format, enc_blk_psize;
	int ret = 0;

	if (port_id != AFE_PORT_ID_SLIMBUS_7_RX)
		return 0;

	mutex_lock(&bt_a2dp_lock);
	format = g_a2dp.enc_cfg.format;
	if (!format) {
		mutex_unlock(&bt_a2dp_lock);
		return 0;
	}

	if (format != ASM_MEDIA_FMT_SBC && format != ASM_MEDIA_FMT_AAC_V2 &&
	    format != ASM_MEDIA_FMT_APTX && format != ASM_MEDIA_FMT_APTX_HD &&
	    format != ASM_MEDIA_FMT_CELT && format != ASM_MEDIA_FMT_LDAC &&
	    format != ASM_MEDIA_FMT_APTX_ADAPTIVE &&
	    format != ASM_MEDIA_FMT_LC3) {
		pr_warn("q6afe-bt-a2dp: unsupported format 0x%x\n", format);
		mutex_unlock(&bt_a2dp_lock);
		return 0;
	}

	ret = bt_a2dp_load_avcs_modules_locked(format);
	if (ret) {
		pr_warn("q6afe-bt-a2dp: AVCS module load returned %d, continuing\n", ret);
		ret = 0;
	}

	/* 1. Encoder format ID */
	ret = q6afe_port_set_param_v3(port, &format,
				      AFE_ENCODER_PARAM_ID_ENC_FMT_ID,
				      AFE_MODULE_ID_ENCODER, sizeof(format));
	if (ret) {
		pr_err("q6afe-bt-a2dp: ENC_FMT_ID 0x%x failed (%d)\n", format, ret);
		goto out;
	}

	/* 2. Encoder config block */
	enc_blk = kzalloc(sizeof(*enc_blk), GFP_KERNEL);
	if (!enc_blk) {
		ret = -ENOMEM;
		goto out;
	}
	enc_blk->enc_blk_config = g_a2dp.enc_cfg.data;

	if (format == ASM_MEDIA_FMT_LDAC) {
		enc_blk_psize = sizeof(*enc_blk) - sizeof(struct afe_abr_enc_cfg_t);
		enc_blk->enc_cfg_blk_size = sizeof(union afe_enc_config_data) -
					    sizeof(struct afe_abr_enc_cfg_t);
	} else if (format == ASM_MEDIA_FMT_AAC_V2) {
		enc_blk_psize = sizeof(*enc_blk) - sizeof(struct asm_aac_frame_size_control_t);
		enc_blk->enc_cfg_blk_size = sizeof(enc_blk->enc_blk_config) -
					    sizeof(struct asm_aac_frame_size_control_t);
	} else {
		enc_blk_psize = sizeof(*enc_blk);
		enc_blk->enc_cfg_blk_size = sizeof(union afe_enc_config_data);
	}

	if (format != ASM_MEDIA_FMT_LC3) {
		ret = q6afe_port_set_param_v3(port, enc_blk,
					      AFE_ENCODER_PARAM_ID_ENC_CFG_BLK,
					      AFE_MODULE_ID_ENCODER,
					      enc_blk_psize);
		if (ret && format == ASM_MEDIA_FMT_AAC_V2) {
			enc_blk->enc_cfg_blk_size = sizeof(struct asm_aac_enc_cfg_v2_t);
			enc_blk_psize = sizeof(uint32_t) + sizeof(struct asm_aac_enc_cfg_v2_t);
			ret = q6afe_port_set_param_v3(port, enc_blk,
						      AFE_ENCODER_PARAM_ID_ENC_CFG_BLK,
						      AFE_MODULE_ID_ENCODER,
						      enc_blk_psize);
		}
		if (ret) {
			pr_err("q6afe-bt-a2dp: ENC_CFG_BLK failed (%d)\n", ret);
			goto out;
		}
	}

	/* 3. Format-specific extra params */
	if (format == ASM_MEDIA_FMT_AAC_V2) {
		struct asm_aac_frame_size_control_t fc;

		if (g_a2dp.enc_cfg.data.aac_config.frame_ctl.ctl_value > 0) {
			fc = g_a2dp.enc_cfg.data.aac_config.frame_ctl;
			ret = q6afe_port_set_param_v3(port, &fc,
						      AFE_PARAM_ID_AAC_FRM_SIZE_CONTROL,
						      AFE_MODULE_ID_ENCODER,
						      sizeof(fc));
			if (ret)
				pr_warn("q6afe-bt-a2dp: AAC frame_ctl failed (%d)\n", ret);
		}
		if (g_a2dp.enc_cfg.data.aac_config.frame_ctl_v2.ctl_value > 0) {
			fc = g_a2dp.enc_cfg.data.aac_config.frame_ctl_v2;
			ret = q6afe_port_set_param_v3(port, &fc,
						      AFE_PARAM_ID_AAC_FRM_SIZE_CONTROL,
						      AFE_MODULE_ID_ENCODER,
						      sizeof(fc));
			if (ret)
				pr_warn("q6afe-bt-a2dp: AAC frame_ctl_v2 failed (%d)\n", ret);
		}
		ret = 0;
	} else if (format == ASM_MEDIA_FMT_APTX) {
		struct afe_param_id_aptx_sync_mode sm;
		struct aptx_channel_mode_param_t cm;

		sm.sync_mode = g_a2dp.enc_cfg.data.aptx_config.aptx_v2_cfg.sync_mode;
		ret = q6afe_port_set_param_v3(port, &sm,
					      AFE_PARAM_ID_APTX_SYNC_MODE,
					      AFE_MODULE_ID_ENCODER, sizeof(sm));
		if (ret)
			goto out;
		cm.channel_mode = g_a2dp.enc_cfg.mono_mode;
		q6afe_port_set_param_v3(port, &cm,
					CAPI_V2_PARAM_ID_APTX_ENC_SWITCH_TO_MONO,
					AFE_MODULE_ID_ENCODER, sizeof(cm));
	} else if (format == ASM_MEDIA_FMT_APTX_ADAPTIVE) {
		struct afe_id_aptx_adaptive_enc_init init_cfg =
			g_a2dp.enc_cfg.data.aptx_ad_config.aptx_ad_cfg;

		ret = q6afe_port_set_param_v3(port, &init_cfg,
					      AFE_ID_APTX_ADAPTIVE_ENC_INIT,
					      AFE_MODULE_ID_ENCODER,
					      sizeof(init_cfg));
		if (ret)
			goto out;
	}

	/* 4. Packetizer ID */
	pkt_id.enc_packetizer_id = (format == ASM_MEDIA_FMT_LC3) ?
				   AFE_MODULE_ID_PACKETIZER_COP_V2 :
				   AFE_MODULE_ID_PACKETIZER_COP;
	ret = q6afe_port_set_param_v3(port, &pkt_id,
				      AFE_ENCODER_PARAM_ID_PACKETIZER_ID,
				      AFE_MODULE_ID_ENCODER, sizeof(pkt_id));
	if (ret) {
		pr_err("q6afe-bt-a2dp: PACKETIZER_ID failed (%d)\n", ret);
		goto out;
	}

	/* 5. Scrambling mode */
	if (format != ASM_MEDIA_FMT_LC3) {
		scram.enable_scrambler = g_a2dp.enc_cfg.scrambler_mode;
		ret = q6afe_port_set_param_v3(port, &scram,
					      AFE_ENCODER_PARAM_ID_ENABLE_SCRAMBLING,
					      AFE_MODULE_ID_ENCODER,
					      sizeof(scram));
		if (ret) {
			pr_err("q6afe-bt-a2dp: SCRAMBLING failed (%d)\n", ret);
			goto out;
		}
	}

	/* 6. Port media type (PCM input from ADM into AFE encoder) */
	memset(&media_type, 0, sizeof(media_type));
	media_type.minor_version = AFE_API_VERSION_PORT_MEDIA_TYPE;
	media_type.sample_rate = q6afe_bt_a2dp_get_sample_rate(slim_sample_rate);
	media_type.bit_width = g_a2dp.afe_in_bit_width ?
			       g_a2dp.afe_in_bit_width : slim_bit_width;
	media_type.num_channels = g_a2dp.afe_in_channels ?
				  g_a2dp.afe_in_channels : slim_num_channels;
	media_type.data_format = AFE_PORT_DATA_FORMAT_PCM;
	media_type.reserved = 0;

	ret = q6afe_port_set_param_v3(port, &media_type,
				      AFE_PARAM_ID_PORT_MEDIA_TYPE,
				      AFE_MODULE_PORT, sizeof(media_type));
	if (ret)
		pr_err("q6afe-bt-a2dp: PORT_MEDIA_TYPE failed (%d)\n", ret);
	else
		pr_info("q6afe-bt-a2dp: configured fmt=0x%x rate=%u ch=%u bw=%u\n",
			format, media_type.sample_rate,
			media_type.num_channels, media_type.bit_width);

out:
	kfree(enc_blk);
	mutex_unlock(&bt_a2dp_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(q6afe_bt_a2dp_post_cfg);

void q6afe_bt_a2dp_post_stop(u16 port_id)
{
	if (port_id != AFE_PORT_ID_SLIMBUS_7_RX)
		return;
	mutex_lock(&bt_a2dp_lock);
	if (g_a2dp.mods_loaded && g_a2dp.loaded_mods) {
		q6core_avcs_load_unload_modules(g_a2dp.loaded_mods, false);
		kfree(g_a2dp.loaded_mods);
		g_a2dp.loaded_mods = NULL;
		g_a2dp.mods_loaded = false;
	}
	mutex_unlock(&bt_a2dp_lock);
}
EXPORT_SYMBOL_GPL(q6afe_bt_a2dp_post_stop);

/* ---- ALSA Mixer Controls ---- */

static int bt_a2dp_enc_cfg_info(struct snd_kcontrol *kcontrol,
				struct snd_ctl_elem_info *uinfo)
{
	uinfo->type = SNDRV_CTL_ELEM_TYPE_BYTES;
	uinfo->count = sizeof(struct afe_enc_config);
	return 0;
}

static int bt_a2dp_enc_cfg_get(struct snd_kcontrol *kcontrol,
			       struct snd_ctl_elem_value *ucontrol)
{
	mutex_lock(&bt_a2dp_lock);
	memcpy(ucontrol->value.bytes.data, &g_a2dp.enc_cfg.format,
	       sizeof(g_a2dp.enc_cfg.format));
	memcpy(ucontrol->value.bytes.data + sizeof(g_a2dp.enc_cfg.format),
	       &g_a2dp.enc_cfg.data, sizeof(g_a2dp.enc_cfg.data));
	mutex_unlock(&bt_a2dp_lock);
	return 0;
}

static int bt_a2dp_enc_cfg_put(struct snd_kcontrol *kcontrol,
			       struct snd_ctl_elem_value *ucontrol)
{
	const size_t fsz = sizeof(g_a2dp.enc_cfg.format);
	u32 fmt = 0;

	mutex_lock(&bt_a2dp_lock);
	memset(&g_a2dp.enc_cfg.data, 0, sizeof(g_a2dp.enc_cfg.data));
	memcpy(&fmt, ucontrol->value.bytes.data, fsz);
	g_a2dp.enc_cfg.format = fmt;

	switch (fmt) {
	case 0:
		break;
	case ASM_MEDIA_FMT_SBC:
		memcpy(&g_a2dp.enc_cfg.data, ucontrol->value.bytes.data + fsz,
		       sizeof(struct asm_sbc_enc_cfg_t));
		break;
	case ASM_MEDIA_FMT_AAC_V2:
		memcpy(&g_a2dp.enc_cfg.data, ucontrol->value.bytes.data + fsz,
		       sizeof(struct asm_aac_enc_cfg_t));
		break;
	case ASM_MEDIA_FMT_APTX:
		memcpy(&g_a2dp.enc_cfg.data, ucontrol->value.bytes.data + fsz,
		       sizeof(struct asm_aptx_enc_cfg_t));
		break;
	case ASM_MEDIA_FMT_APTX_HD:
		memcpy(&g_a2dp.enc_cfg.data, ucontrol->value.bytes.data + fsz,
		       sizeof(struct asm_custom_enc_cfg_t));
		break;
	case ASM_MEDIA_FMT_CELT:
		memcpy(&g_a2dp.enc_cfg.data, ucontrol->value.bytes.data + fsz,
		       sizeof(struct asm_celt_enc_cfg_t));
		break;
	case ASM_MEDIA_FMT_LDAC:
		memcpy(&g_a2dp.enc_cfg.data, ucontrol->value.bytes.data + fsz,
		       sizeof(struct asm_ldac_enc_cfg_t));
		break;
	case ASM_MEDIA_FMT_APTX_ADAPTIVE:
		memcpy(&g_a2dp.enc_cfg.data, ucontrol->value.bytes.data + fsz,
		       sizeof(struct asm_aptx_ad_enc_cfg_t));
		break;
	case ASM_MEDIA_FMT_APTX_AD_SPEECH:
		memcpy(&g_a2dp.enc_cfg.data, ucontrol->value.bytes.data + fsz,
		       sizeof(struct asm_aptx_ad_speech_enc_cfg_t));
		break;
	case ASM_MEDIA_FMT_LC3:
		memcpy(&g_a2dp.enc_cfg.data, ucontrol->value.bytes.data + fsz,
		       sizeof(struct asm_enc_lc3_cfg_t));
		break;
	default:
		pr_warn("q6afe-bt-a2dp: unknown enc_cfg fmt=0x%x\n", fmt);
		g_a2dp.enc_cfg.format = 0;
		mutex_unlock(&bt_a2dp_lock);
		return -EINVAL;
	}
	pr_info("q6afe-bt-a2dp: set enc_cfg fmt=0x%x\n", fmt);
	mutex_unlock(&bt_a2dp_lock);
	return 0;
}

static const char *const afe_in_chs_text[] = { "Zero", "One", "Two" };
static const struct soc_enum afe_in_chs_enum =
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(afe_in_chs_text), afe_in_chs_text);

static const char *const afe_in_fmt_text[] = { "S16_LE", "S24_LE", "S32_LE" };
static const struct soc_enum afe_in_fmt_enum =
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(afe_in_fmt_text), afe_in_fmt_text);

static const char *const tws_ch_text[] = { "Zero", "One", "Two" };
static const struct soc_enum tws_ch_enum =
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(tws_ch_text), tws_ch_text);

static const char *const adm_chs_text[] = { "Zero", "One", "Two", "Three", "Four" };
static const struct soc_enum adm_chs_enum =
	SOC_ENUM_SINGLE_EXT(ARRAY_SIZE(adm_chs_text), adm_chs_text);

static int bt_a2dp_in_ch_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = g_a2dp.afe_in_channels <= 2 ?
				      g_a2dp.afe_in_channels : 2;
	return 0;
}

static int bt_a2dp_in_ch_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u32 v = u->value.enumerated.item[0];

	if (v <= 2)
		g_a2dp.afe_in_channels = v;
	return 0;
}

static int bt_a2dp_in_fmt_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	switch (g_a2dp.afe_in_bit_width) {
	case 32:
		u->value.enumerated.item[0] = 2;
		break;
	case 24:
		u->value.enumerated.item[0] = 1;
		break;
	default:
		u->value.enumerated.item[0] = 0;
		break;
	}
	return 0;
}

static int bt_a2dp_in_fmt_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	switch (u->value.enumerated.item[0]) {
	case 2:
		g_a2dp.afe_in_bit_width = 32;
		break;
	case 1:
		g_a2dp.afe_in_bit_width = 24;
		break;
	default:
		g_a2dp.afe_in_bit_width = 16;
		break;
	}
	return 0;
}

static int bt_a2dp_scram_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.integer.value[0] = g_a2dp.enc_cfg.scrambler_mode;
	return 0;
}

static int bt_a2dp_scram_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	g_a2dp.enc_cfg.scrambler_mode = u->value.integer.value[0] ? 1 : 0;
	return 0;
}

static int bt_a2dp_tws_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = g_a2dp.enc_cfg.mono_mode <= 2 ?
				      g_a2dp.enc_cfg.mono_mode : 0;
	return 0;
}

static int bt_a2dp_tws_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u32 v = u->value.enumerated.item[0];

	if (v <= 2)
		g_a2dp.enc_cfg.mono_mode = v;
	return 0;
}

static int bt_a2dp_rx_adm_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = g_a2dp.slim7_rx_adm_ch <= 4 ?
				      g_a2dp.slim7_rx_adm_ch : 2;
	return 0;
}

static int bt_a2dp_rx_adm_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u32 v = u->value.enumerated.item[0];

	if (v <= 4)
		g_a2dp.slim7_rx_adm_ch = v;
	return 0;
}

static int bt_a2dp_tx_adm_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u->value.enumerated.item[0] = g_a2dp.slim7_tx_adm_ch <= 4 ?
				      g_a2dp.slim7_tx_adm_ch : 1;
	return 0;
}

static int bt_a2dp_tx_adm_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *u)
{
	u32 v = u->value.enumerated.item[0];

	if (v <= 4)
		g_a2dp.slim7_tx_adm_ch = v;
	return 0;
}

static const struct snd_kcontrol_new bt_a2dp_controls[] = {
	{
		.access = SNDRV_CTL_ELEM_ACCESS_READWRITE,
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "SLIM_7_RX Encoder Config",
		.info = bt_a2dp_enc_cfg_info,
		.get = bt_a2dp_enc_cfg_get,
		.put = bt_a2dp_enc_cfg_put,
	},
	{
		.access = SNDRV_CTL_ELEM_ACCESS_READWRITE,
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "SLIM_7_RX APTX_AD Enc Cfg",
		.info = bt_a2dp_enc_cfg_info,
		.get = bt_a2dp_enc_cfg_get,
		.put = bt_a2dp_enc_cfg_put,
	},
	SOC_ENUM_EXT("AFE Input Channels", afe_in_chs_enum,
		     bt_a2dp_in_ch_get, bt_a2dp_in_ch_put),
	SOC_ENUM_EXT("AFE Input Bit Format", afe_in_fmt_enum,
		     bt_a2dp_in_fmt_get, bt_a2dp_in_fmt_put),
	SOC_SINGLE_EXT("AFE Scrambler Mode", 0, 0, 1, 0,
		       bt_a2dp_scram_get, bt_a2dp_scram_put),
	SOC_ENUM_EXT("TWS Channel Mode", tws_ch_enum,
		     bt_a2dp_tws_get, bt_a2dp_tws_put),
	SOC_ENUM_EXT("LC3 Channel Mode", tws_ch_enum,
		     bt_a2dp_tws_get, bt_a2dp_tws_put),
	SOC_ENUM_EXT("SLIM7_RX ADM Channels", adm_chs_enum,
		     bt_a2dp_rx_adm_get, bt_a2dp_rx_adm_put),
	SOC_ENUM_EXT("SLIM7_TX ADM Channels", adm_chs_enum,
		     bt_a2dp_tx_adm_get, bt_a2dp_tx_adm_put),
};

int q6afe_bt_a2dp_add_controls(struct snd_soc_card *card)
{
	return snd_soc_add_card_controls(card, bt_a2dp_controls,
					 ARRAY_SIZE(bt_a2dp_controls));
}
EXPORT_SYMBOL_GPL(q6afe_bt_a2dp_add_controls);
