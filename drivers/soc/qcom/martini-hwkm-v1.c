// SPDX-License-Identifier: GPL-2.0-only
/* MT2110 ICE 3.2.0 backend for the stock wrappedkey_v0 format. */
#include <linux/blk-crypto.h>
#include <linux/iopoll.h>
#include <linux/mutex.h>
#include <linux/of.h>

void martini_probe_note(unsigned int row, const char *stage, const char *name, int ret);
int sm7325_rpmh_force_hwkm_clk(void);

#include "martini-hwkm-v1-packets.inc"
#include "martini-hwkm-v1.h"

#define MARTINI_ICE_VERSION	0x8
#define MARTINI_ICE_3_2_0	0x03020000
#define MARTINI_ICE_CONTROL	0x1000
#define MARTINI_ICE_BIST	0x70
#define MARTINI_ICE_BIST_BUSY	GENMASK(31, 28)
#define MARTINI_CFG_BASE	0x4040
#define MARTINI_CFG_STRIDE	0x80
#define MARTINI_CFG_ENABLE	BIT(31)
#define MARTINI_UNWRAP_SLOT	140
#define MARTINI_SECRET_SLOT	141
#define MARTINI_EMPTY_SLOT	0x1000
#define MARTINI_MAX_SLOTS	((MARTINI_UNWRAP_SLOT - 10) / 2)

struct martini_hwkm_v1 {
	struct hwkm_device hw;
	void __iomem *ice;
	void __iomem *gcc_ufs;
	struct clk *master_clk;
	struct mutex lock;
	struct task_struct *restore_task;
	bool ready;
	bool failed;
};

struct martini_hwkm_v1 *martini_hwkm_v1_create(struct device *dev,
					     void __iomem *ice,
					     void __iomem *master,
					     void __iomem *slave,
					     struct clk *master_clk)
{
	struct martini_hwkm_v1 *ctx;

	if (!ice || !master || !slave || IS_ERR_OR_NULL(master_clk))
		return ERR_PTR(-EINVAL);
	if (readl(ice + MARTINI_ICE_VERSION) != MARTINI_ICE_3_2_0)
		return ERR_PTR(-ENODEV);

	ctx = devm_kzalloc(dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return ERR_PTR(-ENOMEM);
	ctx->hw.km_base = master;
	ctx->hw.ice_base = slave;
	ctx->ice = ice;
	if (of_machine_is_compatible("qcom,sm7325"))
		ctx->gcc_ufs = devm_ioremap(dev, 0x00177000, 0x100);
	ctx->master_clk = master_clk;
	mutex_init(&ctx->lock);
	return ctx;
}

/* The UFS caller owns its active ICE clock and excludes I/O during reset. */
int martini_hwkm_v1_enable(struct martini_hwkm_v1 *ctx)
{
	struct hwkm_cmd cmd = {
		.op = SET_TPKEY,
		.set_tpkey.sks = KM_MASTER_TPKEY_SLOT,
	};
	struct hwkm_rsp rsp = {};
	u32 value;
	int ret;

	guard(mutex)(&ctx->lock);
	if (ctx->failed)
		return -EIO;
	ctx->ready = false;
	value = readl(ctx->ice + MARTINI_ICE_CONTROL);
	if (of_machine_is_compatible("qcom,sm7325"))
		writel((value | 0x0d807100) & ~0x7000U, ctx->ice + MARTINI_ICE_CONTROL);
	else
		writel(value | 0x0d807100 | 0x7000, ctx->ice + MARTINI_ICE_CONTROL);
	ret = readl_poll_timeout(ctx->ice + MARTINI_ICE_BIST, value,
				 !(value & MARTINI_ICE_BIST_BUSY), 50, 5000);
	if (ret)
		goto fail;

	ret = clk_prepare_enable(ctx->master_clk);
	if (ret)
		return ret;
	ret = qti_hwkm_ice_init_sequence(&ctx->hw);
	if (!ret) {
		qti_hwkm_enable_slave_receive_mode(&ctx->hw);
		ret = qti_handle_set_tpkey(&ctx->hw, &cmd, &rsp);
		qti_hwkm_disable_slave_receive_mode(&ctx->hw);
	}
	if (!ret && of_machine_is_compatible("qcom,sm7325")) {
		u32 ctl = readl(ctx->ice + MARTINI_ICE_CONTROL);
		u32 gdsc = ctx->gcc_ufs ? readl_relaxed(ctx->gcc_ufs + 0x04) : 0;
		u32 cbcr = ctx->gcc_ufs ? readl_relaxed(ctx->gcc_ufs + 0x64) : 0;
		u32 rcgr = ctx->gcc_ufs ? readl_relaxed(ctx->gcc_ufs + 0x6c) : 0;
		u32 cfgr = ctx->gcc_ufs ? readl_relaxed(ctx->gcc_ufs + 0x70) : 0;
		char note[56];
		pr_info("SM7325_HWKM_INIT: ctl=%#x gdsc=%#x cbcr=%#x rcgr=%#x/%#x\n",
			ctl, gdsc, cbcr, rcgr, cfgr);
		scnprintf(note, sizeof(note), "c=%x g=%x b=%x r=%x", ctl, gdsc, cbcr, cfgr);
		martini_probe_note(29, "HWKM0", note, 0);
	}
	clk_disable_unprepare(ctx->master_clk);
	if (ret)
		goto fail;
	ctx->ready = true;
	ctx->restore_task = current;
	return 0;

fail:
	WRITE_ONCE(ctx->failed, true);
	return ret < 0 ? ret : -EIO;
}

void martini_hwkm_v1_publish(struct martini_hwkm_v1 *ctx)
{
	guard(mutex)(&ctx->lock);
	ctx->restore_task = NULL;
}

void martini_hwkm_v1_disable(void *data)
{
	struct martini_hwkm_v1 *ctx = data;

	guard(mutex)(&ctx->lock);
	ctx->ready = false;
	ctx->restore_task = NULL;
}

bool martini_hwkm_v1_failed(struct martini_hwkm_v1 *ctx)
{
	return READ_ONCE(ctx->failed);
}

bool martini_hwkm_v1_slots_supported(unsigned int slots)
{
	return slots && slots <= MARTINI_MAX_SLOTS;
}

static int martini_hwkm_clear(struct martini_hwkm_v1 *ctx, u8 slot, bool double_key)
{
	struct hwkm_cmd cmd = {
		.op = KEY_SLOT_CLEAR,
		.clear = { .dks = slot, .is_double_key = double_key },
	};
	struct hwkm_rsp rsp = {};
	int ret = qti_handle_keyslot_clear(&ctx->hw, &cmd, &rsp);

	return ret == MARTINI_EMPTY_SLOT ? 0 : ret;
}

static int martini_hwkm_unwrap(struct martini_hwkm_v1 *ctx, const u8 *blob)
{
	struct hwkm_cmd cmd = {
		.op = KEY_UNWRAP_IMPORT,
		.unwrap = {
			.dks = MARTINI_UNWRAP_SLOT,
			.kwk = ICEMEM_SLAVE_TPKEY_SLOT,
			.sz = HWKM_MAX_BLOB_SIZE,
		},
	};
	struct hwkm_rsp rsp = {};
	int ret;

	memcpy(cmd.unwrap.wkb, blob, HWKM_MAX_BLOB_SIZE);
	ret = qti_handle_key_unwrap_import(&ctx->hw, &cmd, &rsp);
	memzero_explicit(&cmd, sizeof(cmd));
	return ret;
}

static int martini_hwkm_kdf(struct martini_hwkm_v1 *ctx, u8 slot, bool storage)
{
	const char *label = storage ? "inline encryption key" : "raw secret";
	struct hwkm_cmd cmd = {
		.op = SYSTEM_KDF,
		.kdf = {
			.dks = slot,
			.kdk = MARTINI_UNWRAP_SLOT,
			.policy = {
				.security_lvl = storage ? MANAGED_KEY : SW_KEY,
				.hw_destination = ICEMEM_SLAVE,
				.key_type = GENERIC_KEY,
				.enc_allowed = true,
				.dec_allowed = true,
				.alg_allowed = storage ? AES256_XTS : AES256_CBC,
				.km_by_nsec_allowed = true,
			},
			.bsve = {
				.enabled = true,
				.km_swc_en = true,
				.km_child_key_policy_en = true,
			},
		},
	};
	struct hwkm_rsp rsp = {};

	cmd.kdf.sz = round_up(strlen(label), 8);
	memcpy(cmd.kdf.ctx, label, strlen(label));
	return qti_handle_system_kdf(&ctx->hw, &cmd, &rsp);
}

static bool martini_hwkm_valid_blob_size(size_t size)
{
	return size == HWKM_MAX_BLOB_SIZE ||
	       size == BLK_CRYPTO_SW_SECRET_SIZE + HWKM_MAX_BLOB_SIZE;
}

static bool martini_hwkm_accessible(struct martini_hwkm_v1 *ctx)
{
	return ctx->ready && (!ctx->restore_task || ctx->restore_task == current);
}

static int martini_hwkm_result(struct martini_hwkm_v1 *ctx, int ret)
{
	if (ret) {
		ctx->ready = false;
		WRITE_ONCE(ctx->failed, true);
	}
	return ret <= 0 ? ret : -EIO;
}

int martini_hwkm_v1_evict(struct martini_hwkm_v1 *ctx, unsigned int slot)
{
	int ret;

	if (slot >= MARTINI_MAX_SLOTS)
		return -EINVAL;
	guard(mutex)(&ctx->lock);
	if (!martini_hwkm_accessible(ctx))
		return -EIO;
	ret = clk_prepare_enable(ctx->master_clk);
	if (ret)
		return ret;

	writel(0, ctx->ice + MARTINI_CFG_BASE + slot * MARTINI_CFG_STRIDE);
	ret = martini_hwkm_clear(ctx, slot * 2 + 10, true);
	clk_disable_unprepare(ctx->master_clk);
	return martini_hwkm_result(ctx, ret);
}

int martini_hwkm_v1_program(struct martini_hwkm_v1 *ctx, const struct blk_crypto_key *key,
			    unsigned int slot, u8 data_unit, u8 cap)
{
	u8 destination;
	const u8 *blob;
	void __iomem *config;
	int ret, cleanup;

	if (slot >= MARTINI_MAX_SLOTS ||
	    key->crypto_cfg.key_type != BLK_CRYPTO_KEY_TYPE_HW_WRAPPED ||
	    key->crypto_cfg.crypto_mode != BLK_ENCRYPTION_MODE_AES_256_XTS ||
	    !martini_hwkm_valid_blob_size(key->size))
		return -EINVAL;
	blob = key->bytes + key->size - HWKM_MAX_BLOB_SIZE;
	if (blob[HWKM_MAX_BLOB_SIZE - 1])
		return -EBADMSG;

	guard(mutex)(&ctx->lock);
	if (!martini_hwkm_accessible(ctx))
		return -EIO;
	ret = clk_prepare_enable(ctx->master_clk);
	if (ret)
		return ret;

	destination = slot * 2 + 10;
	config = ctx->ice + MARTINI_CFG_BASE + slot * MARTINI_CFG_STRIDE;
	writel(0, config);
	if (of_machine_is_compatible("qcom,sm7325")) {
		u32 ice_ctl = readl(ctx->ice + MARTINI_ICE_CONTROL);
		u32 gdsc = ctx->gcc_ufs ? readl_relaxed(ctx->gcc_ufs + 0x04) : 0;
		u32 cbcr = ctx->gcc_ufs ? readl_relaxed(ctx->gcc_ufs + 0x64) : 0;
		u32 rcgr = ctx->gcc_ufs ? readl_relaxed(ctx->gcc_ufs + 0x6c) : 0;
		u32 cfgr = ctx->gcc_ufs ? readl_relaxed(ctx->gcc_ufs + 0x70) : 0;
		int hk_ret = sm7325_rpmh_force_hwkm_clk();
		static bool logged;

		if (ctx->gcc_ufs && (cbcr & (BIT(31) | BIT(1)))) {
			u32 nc = (cbcr & ~BIT(1)) | BIT(0);
			writel_relaxed(nc, ctx->gcc_ufs + 0x64);
			mb();
			udelay(20);
		}
		if (!logged) {
			u32 cbcr2 = ctx->gcc_ufs ? readl_relaxed(ctx->gcc_ufs + 0x64) : 0;
			u32 km_ver;
			logged = true;
			pr_err("HWKM1 c=%x g=%x b=%x->%x r=%x/%x hk=%d\n",
			       ice_ctl, gdsc, cbcr, cbcr2, rcgr, cfgr, hk_ret);
			km_ver = readl_relaxed(ctx->hw.km_base + QTI_HWKM_MASTER_RG_IPCAT_VERSION);
			pr_err("HWKM2 km_ip=%x\n", km_ver);
			u32 ipcat = readl_relaxed(ctx->hw.ice_base + QTI_HWKM_ICE_RG_IPCAT_VERSION);
			u32 tzctl = readl_relaxed(ctx->hw.ice_base + QTI_HWKM_ICE_RG_TZ_KM_CTL);
			u32 tzst = readl_relaxed(ctx->hw.ice_base + QTI_HWKM_ICE_RG_TZ_KM_STATUS);
			pr_err("HWKM3 ip=%x tz=%x/%x\n", ipcat, tzctl, tzst);
			if (!(tzctl & 0x2)) {
				struct hwkm_cmd tp = { .op = SET_TPKEY, .set_tpkey.sks = KM_MASTER_TPKEY_SLOT };
				struct hwkm_rsp tr = {};
				qti_hwkm_ice_init_sequence(&ctx->hw);
				qti_hwkm_enable_slave_receive_mode(&ctx->hw);
				qti_handle_set_tpkey(&ctx->hw, &tp, &tr);
				qti_hwkm_disable_slave_receive_mode(&ctx->hw);
			}
		}
	}
	ret = martini_hwkm_clear(ctx, destination, true);
	if (!ret)
		ret = martini_hwkm_clear(ctx, MARTINI_UNWRAP_SLOT, false);
	if (ret) {
		clk_disable_unprepare(ctx->master_clk);
		return martini_hwkm_result(ctx, ret);
	}

	ret = martini_hwkm_unwrap(ctx, blob);
	if (!ret)
		ret = martini_hwkm_kdf(ctx, destination, true);
	if (ret < 0) {
		clk_disable_unprepare(ctx->master_clk);
		return martini_hwkm_result(ctx, ret);
	}
	cleanup = martini_hwkm_clear(ctx, MARTINI_UNWRAP_SLOT, false);
	clk_disable_unprepare(ctx->master_clk);
	if (ret || cleanup)
		return martini_hwkm_result(ctx, ret ?: cleanup);

	writel(MARTINI_CFG_ENABLE | (cap << 8) | data_unit, config);
	return 0;
}

int martini_hwkm_v1_derive(struct martini_hwkm_v1 *ctx, const u8 *blob, size_t size,
			   u8 secret[BLK_CRYPTO_SW_SECRET_SIZE])
{
	struct hwkm_cmd cmd = {
		.op = KEY_SLOT_RDWR,
		.rdwr.slot = MARTINI_SECRET_SLOT,
	};
	struct hwkm_rsp rsp = {};
	int ret, clear_blob, clear_secret;

	if (!martini_hwkm_valid_blob_size(size) || blob[size - 1])
		return -EBADMSG;
	guard(mutex)(&ctx->lock);
	if (!martini_hwkm_accessible(ctx))
		return -EIO;

	/* Stock Keymaster can prefix the 68-byte envelope with the software secret. */
	if (size != HWKM_MAX_BLOB_SIZE) {
		memcpy(secret, blob, BLK_CRYPTO_SW_SECRET_SIZE);
		return 0;
	}

	ret = clk_prepare_enable(ctx->master_clk);
	if (ret)
		return ret;
	ret = martini_hwkm_clear(ctx, MARTINI_UNWRAP_SLOT, false);
	if (!ret)
		ret = martini_hwkm_clear(ctx, MARTINI_SECRET_SLOT, false);
	if (ret)
		goto out_clk;
	ret = martini_hwkm_unwrap(ctx, blob);
	if (!ret)
		ret = martini_hwkm_kdf(ctx, MARTINI_SECRET_SLOT, false);
	if (!ret)
		ret = qti_handle_keyslot_rdwr(&ctx->hw, &cmd, &rsp);
	if (ret < 0)
		goto out_clk;
	if (!ret && rsp.rdwr.sz != BLK_CRYPTO_SW_SECRET_SIZE)
		ret = -EIO;

	clear_blob = martini_hwkm_clear(ctx, MARTINI_UNWRAP_SLOT, false);
	clear_secret = martini_hwkm_clear(ctx, MARTINI_SECRET_SLOT, false);
	ret = ret ?: (clear_blob ?: clear_secret);
	if (!ret)
		memcpy(secret, rsp.rdwr.key, BLK_CRYPTO_SW_SECRET_SIZE);
out_clk:
	clk_disable_unprepare(ctx->master_clk);
	memzero_explicit(&rsp, sizeof(rsp));
	return martini_hwkm_result(ctx, ret);
}
