/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __LPASS_TX_MACRO_H__
#define __LPASS_TX_MACRO_H__

#include <linux/err.h>
#include <linux/kconfig.h>
#include <linux/types.h>

struct snd_soc_component;
struct lpass_tx_capture_owner;

/* Actual held decimator inputs. source: 0 = native DMIC, 1 = SoundWire;
 * input is the hardware's one-based microphone selector. Unused entries zero.
 */
struct lpass_tx_capture_info {
	unsigned long dec;
	u8 source[8];
	u8 input[8];
	u8 mode[8];
	u8 rate_code[8];
};

/* Bolero 2.0 physical DMIC pairs live in VA. These callbacks run synchronously
 * under TX's native-DMIC mutex, with VA and TX runtime PM and TX MCLK held.
 * They must not reenter TX, CCF or runtime PM. busy includes uncertain I/O.
 * VA unregisters and drains them before its component/regmap is removed.
 */
struct lpass_dmic_ops {
	int (*set)(void *data, unsigned int owner, unsigned int dmic,
		   unsigned int divider, bool enable, bool *busy);
	int (*shutdown)(void *data, bool *busy);
};

/* Same-card synchronous DAPM clients only. TX probes first and removes last.
 * The returned component must not escape into asynchronous work. TX0..7 use
 * owners 0..7, VA0..7 use 8..15. This is not a general provider lookup API.
 */
#if IS_REACHABLE(CONFIG_SND_SOC_LPASS_TX_MACRO)
/* Adopt a healthy running Bolero2 capture path after its BE/DAPM startup.
 * Caller serializes acquisition with card removal and separately owns WCD,
 * SoundWire ports/transport, AFE and board resources. Do not call under DAPM,
 * CCF or SoundWire locks. Initial independent demand is unmuted; ADC settling
 * still completes on the existing delayed work. Stop the DSP before release.
 * Failed release retains the token and remaining resources for retry; removal
 * revokes hardware access before devres, and late release is software only.
 */
int lpass_tx_macro_capture_hold(struct snd_soc_component *component, unsigned long dec,
				struct lpass_tx_capture_owner **owner);
int lpass_tx_macro_capture_mute(struct lpass_tx_capture_owner *owner, bool mute);
int lpass_tx_macro_capture_snapshot(struct lpass_tx_capture_owner *owner,
				    struct lpass_tx_capture_info *info);
int lpass_tx_macro_capture_release(struct lpass_tx_capture_owner **owner);
struct snd_soc_component *lpass_tx_macro_bolero2_get(struct snd_soc_component *client);
int lpass_tx_macro_bolero2_mic_set(struct snd_soc_component *provider,
				   unsigned int owner, bool enable);
int lpass_tx_macro_bolero2_supply_set(struct snd_soc_component *provider, bool enable);
int lpass_tx_macro_bolero2_dmic_register(struct snd_soc_component *provider,
					 struct snd_soc_component *va,
					 const struct lpass_dmic_ops *ops, void *data);
int lpass_tx_macro_bolero2_dmic_unregister(struct snd_soc_component *provider, void *data);
int lpass_tx_macro_bolero2_dmic_set(struct snd_soc_component *provider,
				    unsigned int owner, unsigned int dmic,
				    unsigned int divider, bool enable);
#else
static inline int
lpass_tx_macro_capture_snapshot(struct lpass_tx_capture_owner *owner,
				struct lpass_tx_capture_info *info)
{
	return -ENODEV;
}

static inline int
lpass_tx_macro_capture_hold(struct snd_soc_component *component, unsigned long dec,
			    struct lpass_tx_capture_owner **owner)
{
	return -ENODEV;
}

static inline int lpass_tx_macro_capture_mute(struct lpass_tx_capture_owner *owner,
					      bool mute)
{
	return -ENODEV;
}

static inline int lpass_tx_macro_capture_release(struct lpass_tx_capture_owner **owner)
{
	return -ENODEV;
}

static inline struct snd_soc_component *
lpass_tx_macro_bolero2_get(struct snd_soc_component *client)
{
	return ERR_PTR(-ENODEV);
}

static inline int lpass_tx_macro_bolero2_mic_set(struct snd_soc_component *provider,
						 unsigned int owner, bool enable)
{
	return -ENODEV;
}

static inline int lpass_tx_macro_bolero2_supply_set(struct snd_soc_component *provider,
						    bool enable)
{
	return -ENODEV;
}

static inline int
lpass_tx_macro_bolero2_dmic_register(struct snd_soc_component *provider,
				     struct snd_soc_component *va,
				     const struct lpass_dmic_ops *ops, void *data)
{
	return -ENODEV;
}

static inline int
lpass_tx_macro_bolero2_dmic_unregister(struct snd_soc_component *provider,
				       void *data)
{
	return -ENODEV;
}

static inline int
lpass_tx_macro_bolero2_dmic_set(struct snd_soc_component *provider,
				unsigned int owner, unsigned int dmic,
				unsigned int divider, bool enable)
{
	return -ENODEV;
}
#endif
#endif
