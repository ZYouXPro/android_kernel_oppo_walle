/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_INPUT_ILI7807S_TDDI_H
#define _LINUX_INPUT_ILI7807S_TDDI_H

#include <linux/notifier.h>

#define ILI7807S_PANEL_UNPREPARE	0
#define ILI7807S_PANEL_PREPARE_DONE	1

#if IS_ENABLED(CONFIG_DRM_PANEL_ILITEK_ILI7807S)
int ili7807s_tddi_register_notifier(struct notifier_block *nb);
int ili7807s_tddi_unregister_notifier(struct notifier_block *nb);
#else
static inline int ili7807s_tddi_register_notifier(struct notifier_block *nb)
{
	return 0;
}

static inline int ili7807s_tddi_unregister_notifier(struct notifier_block *nb)
{
	return 0;
}
#endif

#endif /* _LINUX_INPUT_ILI7807S_TDDI_H */
