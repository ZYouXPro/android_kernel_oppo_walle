/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _OPLUS_SM7325_VOOC_H
#define _OPLUS_SM7325_VOOC_H

#include <linux/types.h>

struct oplus_vooc_batt_info {
	int vbat_mv;
	int ibat_ma;
	int temp_decic;
	int soc;
	bool auth;
	unsigned int thermal_level;
};

struct oplus_vooc_battmgr_ops {
	int (*get_batt_info)(void *priv, struct oplus_vooc_batt_info *info);
	int (*set_charge_enable)(void *priv, bool enable);
	int (*set_input_current_limit)(void *priv, u32 ua);
	void (*notify_changed)(void *priv);
};

#if IS_ENABLED(CONFIG_OPLUS_SM7325_VOOC)
void oplus_sm7325_vooc_register_battmgr(const struct oplus_vooc_battmgr_ops *ops,
					void *priv);
void oplus_sm7325_vooc_unregister_battmgr(void *priv);
void oplus_sm7325_vooc_notify_charger(bool online, unsigned int adapter_type);
void oplus_sm7325_vooc_get_state(bool *fastchg_started, bool *fastchg_ing,
				 u32 *fast_chg_type);
int oplus_sm7325_vooc_get_asic_current_ma(void);
#else
static inline void oplus_sm7325_vooc_register_battmgr(const struct oplus_vooc_battmgr_ops *ops,
						      void *priv) {}
static inline void oplus_sm7325_vooc_unregister_battmgr(void *priv) {}
static inline void oplus_sm7325_vooc_notify_charger(bool online,
						     unsigned int adapter_type) {}
static inline void oplus_sm7325_vooc_get_state(bool *fastchg_started,
					       bool *fastchg_ing,
					       u32 *fast_chg_type)
{
	if (fastchg_started)
		*fastchg_started = false;
	if (fastchg_ing)
		*fastchg_ing = false;
	if (fast_chg_type)
		*fast_chg_type = 0;
}

static inline int oplus_sm7325_vooc_get_asic_current_ma(void)
{
	return 0;
}
#endif

#endif /* _OPLUS_SM7325_VOOC_H */
