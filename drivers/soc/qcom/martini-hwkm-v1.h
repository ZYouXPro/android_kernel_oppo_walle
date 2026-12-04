/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MARTINI_HWKM_V1_H
#define _MARTINI_HWKM_V1_H

#include <linux/blk-crypto.h>
#include <linux/types.h>

struct clk;
struct device;
struct martini_hwkm_v1;

struct martini_hwkm_v1 *martini_hwkm_v1_create(struct device *dev,
					     void __iomem *ice, void __iomem *master,
					     void __iomem *slave, struct clk *master_clk);
int martini_hwkm_v1_enable(struct martini_hwkm_v1 *ctx);
void martini_hwkm_v1_publish(struct martini_hwkm_v1 *ctx);
void martini_hwkm_v1_disable(void *data);
bool martini_hwkm_v1_failed(struct martini_hwkm_v1 *ctx);
bool martini_hwkm_v1_slots_supported(unsigned int slots);
int martini_hwkm_v1_evict(struct martini_hwkm_v1 *ctx, unsigned int slot);
int martini_hwkm_v1_program(struct martini_hwkm_v1 *ctx, const struct blk_crypto_key *key,
			    unsigned int slot, u8 data_unit, u8 cap);
int martini_hwkm_v1_derive(struct martini_hwkm_v1 *ctx, const u8 *blob, size_t size,
			   u8 secret[BLK_CRYPTO_SW_SECRET_SIZE]);

#endif
