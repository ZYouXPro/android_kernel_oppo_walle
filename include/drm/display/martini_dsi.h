/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef DRM_DISPLAY_MARTINI_DSI_H
#define DRM_DISPLAY_MARTINI_DSI_H

#include <linux/errno.h>
#include <linux/kconfig.h>

struct mipi_dsi_host;
struct mipi_dsi_msg;

#if IS_REACHABLE(CONFIG_DRM_MSM) && IS_ENABLED(CONFIG_DRM_MSM_DSI)
int msm_dsi_martini_transfer_lp_group(struct mipi_dsi_host *host,
                                      const struct mipi_dsi_msg *msgs,
                                      unsigned int count);
#else
static inline int
msm_dsi_martini_transfer_lp_group(struct mipi_dsi_host *host,
                                 const struct mipi_dsi_msg *msgs,
                                 unsigned int count)
{
    return -EOPNOTSUPP;
}
#endif

#endif
