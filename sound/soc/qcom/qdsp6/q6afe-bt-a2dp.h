/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __Q6AFE_BT_A2DP_H__
#define __Q6AFE_BT_A2DP_H__

#include <linux/types.h>
#include <sound/soc.h>

struct q6afe_port;

/* AFE SLIMbus compressed data format */
#define AFE_SB_DATA_FORMAT_GENERIC_COMPRESSED		0x3
#define AFE_PORT_DATA_FORMAT_PCM			0x0

/* AFE encoder / packetizer / port media module & param IDs */
#define AFE_MODULE_ID_ENCODER				0x00013229
#define AFE_MODULE_ID_PACKETIZER_COP			0x0001322A
#define AFE_MODULE_ID_PACKETIZER_COP_V2			0x000132F9
#define AFE_ENCODER_PARAM_ID_ENC_FMT_ID			0x0001322B
#define AFE_ENCODER_PARAM_ID_ENC_CFG_BLK		0x0001322C
#define AFE_ENCODER_PARAM_ID_PACKETIZER_ID		0x0001322E
#define AFE_ENCODER_PARAM_ID_ENABLE_SCRAMBLING		0x0001323C
#define AFE_ENCDEC_PARAM_ID_DEC_TO_ENC_COMMUNICATION	0x0001323D
#define AFE_ENCODER_PARAM_ID_BIT_RATE_LEVEL_MAP		0x000132E1
#define AFE_PARAM_ID_AAC_FRM_SIZE_CONTROL		0x000132EA
#define AFE_PARAM_ID_APTX_SYNC_MODE			0x00013205
#define AFE_ID_APTX_ADAPTIVE_ENC_INIT			0x00013324
#define CAPI_V2_PARAM_ID_APTX_ENC_SWITCH_TO_MONO	0x0001332A
#define CAPI_V2_PARAM_LC3_ENC_INIT			0x00013381
#define AVS_COP_V2_PARAM_ID_STREAM_INFO			0x000132FD
#define AFE_MODULE_PORT					0x000102a6
#define AFE_PARAM_ID_PORT_MEDIA_TYPE			0x000102a7
#define AFE_API_VERSION_PORT_MEDIA_TYPE			0x1

/* AVCS AMDB dynamic load module types & IDs */
#define AMDB_MODULE_TYPE_ENCODER			2
#define AMDB_MODULE_TYPE_PACKETIZER			4
#define AVS_MODULE_ID_PACKETIZER_COP			0x0001322A
#define AVS_MODULE_ID_PACKETIZER_COP_V2			0x000132F9

/* A2DP encoder format IDs */
#define ASM_MEDIA_FMT_SBC				0x00010BF2
#define ASM_MEDIA_FMT_AAC_V2				0x00010DA6
#define ASM_MEDIA_FMT_APTX				0x000131ff
#define ASM_MEDIA_FMT_APTX_HD				0x00013200
#define ASM_MEDIA_FMT_APTX_ADAPTIVE			0x00013204
#define ASM_MEDIA_FMT_APTX_AD_SPEECH			0x00013208
#define ASM_MEDIA_FMT_CELT				0x00013221
#define ASM_MEDIA_FMT_LDAC				0x00013224
#define ASM_MEDIA_FMT_LC3				0x0001337E

#define MAX_ABR_LEVELS					5

struct afe_bit_rate_level_map_t {
	uint32_t link_quality_level;
	uint32_t bitrate;
} __packed;

struct afe_quality_level_to_bitrate_info {
	uint32_t num_levels;
	struct afe_bit_rate_level_map_t bit_rate_level_map[MAX_ABR_LEVELS];
} __packed;

struct afe_imc_dec_enc_info {
	uint32_t direction;
	uint32_t enable;
	uint32_t purpose;
	uint32_t comm_instance;
} __packed;

struct afe_abr_enc_cfg_t {
	struct afe_quality_level_to_bitrate_info mapping_info;
	struct afe_imc_dec_enc_info imc_info;
	bool is_abr_enabled;
} __packed;

struct afe_param_id_aptx_sync_mode {
	uint32_t sync_mode;
} __packed;

struct afe_id_aptx_adaptive_enc_init {
	uint32_t sampling_freq;
	uint32_t mtu;
	uint32_t channel_mode;
	uint32_t min_sink_modeA;
	uint32_t max_sink_modeA;
	uint32_t min_sink_modeB;
	uint32_t max_sink_modeB;
	uint32_t min_sink_modeC;
	uint32_t max_sink_modeC;
	uint32_t mode;
	uint32_t input_mode;
	uint32_t fade_duration;
	uint8_t  sink_cap[11];
} __packed;

struct asm_sbc_enc_cfg_t {
	uint32_t num_subbands;
	uint32_t blk_len;
	uint32_t channel_mode;
	uint32_t alloc_method;
	uint32_t bit_rate;
	uint32_t sample_rate;
};

struct asm_aac_enc_cfg_v2_t {
	uint32_t bit_rate;
	uint32_t enc_mode;
	uint16_t aac_fmt_flag;
	uint16_t channel_cfg;
	uint32_t sample_rate;
} __packed;

struct asm_aac_frame_size_control_t {
	uint32_t ctl_type;
	uint32_t ctl_value;
} __packed;

struct asm_aac_enc_cfg_t {
	struct asm_aac_enc_cfg_v2_t aac_cfg;
	struct asm_aac_frame_size_control_t frame_ctl;
	struct asm_aac_frame_size_control_t frame_ctl_v2;
} __packed;

struct asm_custom_enc_cfg_t {
	uint32_t sample_rate;
	uint16_t num_channels;
	uint16_t reserved;
	uint8_t  channel_mapping[8];
	uint32_t custom_size;
} __packed;

struct asm_aptx_ad_speech_mode_cfg_t {
	uint32_t speech_mode;
	uint32_t swapping;
} __packed;

struct asm_aptx_v2_enc_cfg_ext_t {
	uint32_t sync_mode;
} __packed;

struct asm_aptx_enc_cfg_t {
	struct asm_custom_enc_cfg_t custom_cfg;
	struct asm_aptx_v2_enc_cfg_ext_t aptx_v2_cfg;
} __packed;

struct asm_aptx_ad_enc_cfg_t {
	struct asm_custom_enc_cfg_t custom_cfg;
	struct afe_id_aptx_adaptive_enc_init aptx_ad_cfg;
	struct afe_abr_enc_cfg_t abr_cfg;
} __packed;

struct asm_aptx_ad_speech_enc_cfg_t {
	struct asm_custom_enc_cfg_t custom_cfg;
	struct afe_imc_dec_enc_info imc_info;
	struct asm_aptx_ad_speech_mode_cfg_t speech_mode;
} __packed;

struct afe_lc3_stream_map_t {
	uint32_t stream_id;
	uint32_t direction;
	uint32_t channel_mask_lsw;
	uint32_t channel_mask_msw;
} __packed;

struct afe_stream_map_t {
	uint32_t audio_location;
	uint8_t  stream_id;
	uint8_t  direction;
} __packed;

struct afe_lc3_cfg_t {
	uint32_t api_version;
	uint32_t sampling_freq;
	uint32_t max_octets_per_frame;
	uint32_t frame_duration;
	uint32_t bit_depth;
	uint32_t num_blocks;
	uint8_t  default_q_level;
	uint8_t  vendor_specific[16];
	uint32_t mode;
} __packed;

struct afe_lc3_enc_cfg_t {
	struct afe_lc3_cfg_t toAirConfig;
	uint32_t stream_map_size;
	struct afe_stream_map_t streamMapOut[16];
} __packed;

struct avs_cop_v2_param_id_stream_info_t {
	uint32_t stream_map_size;
	struct afe_lc3_stream_map_t streamMap[2];
} __packed;

struct afe_lc3_enc_config_t {
	struct afe_lc3_enc_cfg_t to_Air_cfg;
	struct avs_cop_v2_param_id_stream_info_t streamMapToAir;
} __packed;

struct asm_enc_lc3_cfg_t {
	struct afe_imc_dec_enc_info imc_info;
	struct afe_lc3_enc_config_t enc_codec;
} __packed;

struct asm_celt_specific_enc_cfg_t {
	uint32_t bit_rate;
	uint16_t frame_size;
	uint16_t complexity;
	uint16_t prediction_mode;
	uint16_t vbr_flag;
} __packed;

struct asm_celt_enc_cfg_t {
	struct asm_custom_enc_cfg_t custom_config;
	struct asm_celt_specific_enc_cfg_t celt_specific_config;
} __packed;

struct asm_ldac_specific_enc_cfg_t {
	uint32_t bit_rate;
	uint16_t channel_mode;
	uint16_t mtu;
} __packed;

struct asm_ldac_enc_cfg_t {
	struct asm_custom_enc_cfg_t custom_config;
	struct asm_ldac_specific_enc_cfg_t ldac_specific_config;
	struct afe_abr_enc_cfg_t abr_config;
} __packed;

union afe_enc_config_data {
	struct asm_sbc_enc_cfg_t sbc_config;
	struct asm_aac_enc_cfg_t aac_config;
	struct asm_custom_enc_cfg_t custom_config;
	struct asm_celt_enc_cfg_t celt_config;
	struct asm_aptx_enc_cfg_t aptx_config;
	struct asm_ldac_enc_cfg_t ldac_config;
	struct asm_aptx_ad_enc_cfg_t aptx_ad_config;
	struct asm_aptx_ad_speech_enc_cfg_t aptx_ad_speech_config;
	struct asm_enc_lc3_cfg_t lc3_enc_config;
};

struct afe_enc_config {
	u32 format;
	u32 scrambler_mode;
	u32 mono_mode;
	u32 lc3_mono_mode;
	union afe_enc_config_data data;
};

struct afe_enc_cfg_blk_param_t {
	uint32_t enc_cfg_blk_size;
	union afe_enc_config_data enc_blk_config;
} __packed;

struct avs_enc_packetizer_id_param_t {
	uint32_t enc_packetizer_id;
} __packed;

struct avs_enc_set_scrambler_param_t {
	uint32_t enable_scrambler;
} __packed;

struct aptx_channel_mode_param_t {
	uint32_t channel_mode;
} __packed;

struct afe_enc_level_to_bitrate_map_param_t {
	struct afe_quality_level_to_bitrate_info mapping_table;
} __packed;

struct afe_enc_dec_imc_info_param_t {
	struct afe_imc_dec_enc_info imc_info;
} __packed;

struct afe_port_media_type_t {
	uint32_t minor_version;
	uint32_t sample_rate;
	uint16_t bit_width;
	uint16_t num_channels;
	uint16_t data_format;
	uint16_t reserved;
} __packed;

int q6afe_port_set_param_v2(struct q6afe_port *port, void *data,
			    int param_id, int module_id, int psize);
int q6afe_port_set_param_v3(struct q6afe_port *port, void *data,
			    int param_id, int module_id, int psize);

int q6afe_bt_a2dp_add_controls(struct snd_soc_card *card);
bool q6afe_bt_a2dp_is_configured(void);
u32 q6afe_bt_a2dp_get_in_channels(void);
u32 q6afe_bt_a2dp_get_in_bit_width(void);
u32 q6afe_bt_a2dp_get_sample_rate(u32 fallback_rate);
void q6afe_bt_a2dp_pre_start(u16 port_id, u16 *data_format);
int q6afe_bt_a2dp_post_cfg(struct q6afe_port *port, u16 port_id,
			   u32 slim_sample_rate, u16 slim_bit_width,
			   u16 slim_num_channels);
void q6afe_bt_a2dp_post_stop(u16 port_id);

#endif /* __Q6AFE_BT_A2DP_H__ */
