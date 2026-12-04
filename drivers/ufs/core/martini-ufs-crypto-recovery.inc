/* SPDX-License-Identifier: GPL-2.0-only */
/* Private MT2110 opt-in; no hardware backend is attached yet. */

enum martini_ufs_crypto_phase {
	MARTINI_UFS_CRYPTO_CLOSED,
	MARTINI_UFS_CRYPTO_RESTORED,
	MARTINI_UFS_CRYPTO_ONLINE,
	MARTINI_UFS_CRYPTO_FAILED,
};

struct martini_ufs_crypto_recovery {
	enum martini_ufs_crypto_phase phase;
	const struct blk_crypto_profile *profile;
	bool was_online;
	spinlock_t submit_lock;
	wait_queue_head_t submit_wait;
	u64 epoch;
	unsigned int submitters;
	void (*invalidate_slots)(void *data);
	void *backend;
};

/* Call once on zeroed storage before attaching it to the HBA. */
static inline void martini_ufs_crypto_init(struct martini_ufs_crypto_recovery *recovery)
{
	spin_lock_init(&recovery->submit_lock);
	init_waitqueue_head(&recovery->submit_wait);
}

/*
 * The host serializes recovery writers and keeps the state and profile alive
 * through queue teardown. Close admission before waiting for leases. Wait
 * without UFS/PM/crypto locks or dependencies on the submitting context.
 */
static inline void martini_ufs_crypto_fence(struct martini_ufs_crypto_recovery *recovery)
{
	unsigned long flags;

	spin_lock_irqsave(&recovery->submit_lock, flags);
	if (recovery->phase != MARTINI_UFS_CRYPTO_FAILED) {
		if (recovery->epoch == U64_MAX)
			smp_store_release(&recovery->phase, MARTINI_UFS_CRYPTO_FAILED);
		else {
			recovery->epoch++;
			smp_store_release(&recovery->phase, MARTINI_UFS_CRYPTO_CLOSED);
		}
	}
	spin_unlock_irqrestore(&recovery->submit_lock, flags);
}

static inline void martini_ufs_crypto_fail(struct martini_ufs_crypto_recovery *recovery)
{
	unsigned long flags;

	spin_lock_irqsave(&recovery->submit_lock, flags);
	smp_store_release(&recovery->phase, MARTINI_UFS_CRYPTO_FAILED);
	spin_unlock_irqrestore(&recovery->submit_lock, flags);
}

static inline int martini_ufs_crypto_submit_status(enum martini_ufs_crypto_phase phase)
{
	switch (phase) {
	case MARTINI_UFS_CRYPTO_ONLINE:
		return 0;
	case MARTINI_UFS_CRYPTO_CLOSED:
	case MARTINI_UFS_CRYPTO_RESTORED:
		return -EAGAIN;
	default:
		return -EIO;
	}
}

/* Snapshot without taking a lease across ufshcd_hold(). */
static inline int martini_ufs_crypto_snapshot(struct martini_ufs_crypto_recovery *recovery,
					      const struct blk_crypto_profile *profile, u64 *epoch)
{
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&recovery->submit_lock, flags);
	ret = martini_ufs_crypto_submit_status(recovery->phase);
	if (!ret) {
		if (recovery->profile != profile)
			ret = -EIO;
		else
			*epoch = recovery->epoch;
	}
	spin_unlock_irqrestore(&recovery->submit_lock, flags);
	return ret;
}

static inline int martini_ufs_crypto_get_submit(struct martini_ufs_crypto_recovery *recovery,
						u64 epoch)
{
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&recovery->submit_lock, flags);
	ret = martini_ufs_crypto_submit_status(recovery->phase);
	if (!ret) {
		if (epoch != recovery->epoch)
			ret = -EAGAIN;
		else if (recovery->submitters == UINT_MAX)
			ret = -EOVERFLOW;
		else
			recovery->submitters++;
	}
	spin_unlock_irqrestore(&recovery->submit_lock, flags);
	return ret;
}

static inline void martini_ufs_crypto_put_submit(struct martini_ufs_crypto_recovery *recovery)
{
	unsigned long flags;

	spin_lock_irqsave(&recovery->submit_lock, flags);
	if (!WARN_ON_ONCE(!recovery->submitters) && !--recovery->submitters)
		wake_up_all(&recovery->submit_wait);
	spin_unlock_irqrestore(&recovery->submit_lock, flags);
}

static inline bool martini_ufs_crypto_submit_idle(struct martini_ufs_crypto_recovery *recovery)
{
	unsigned long flags;
	bool idle;

	spin_lock_irqsave(&recovery->submit_lock, flags);
	idle = !recovery->submitters;
	spin_unlock_irqrestore(&recovery->submit_lock, flags);
	return idle;
}

/* This is only a software dispatch barrier, not hardware or DMA idle. */
static inline int martini_ufs_crypto_wait_submitters(struct martini_ufs_crypto_recovery *recovery,
						    unsigned long timeout)
{
	enum martini_ufs_crypto_phase phase = READ_ONCE(recovery->phase);

	if (phase != MARTINI_UFS_CRYPTO_CLOSED && phase != MARTINI_UFS_CRYPTO_FAILED)
		return -EBUSY;
	if (!wait_event_timeout(recovery->submit_wait,
				martini_ufs_crypto_submit_idle(recovery), timeout)) {
		martini_ufs_crypto_fail(recovery);
		return -ETIMEDOUT;
	}
	return 0;
}

/*
 * Verify the board-specific sequence and ICE/HWKM slot readiness for this
 * generation. A normal HCE path or a cached enable flag alone is insufficient.
 * The caller must also prove old hardware I/O is drained, and hold neither
 * profile->lock nor any lock acquired by a slot callback.
 */
static inline int martini_ufs_crypto_restore(struct martini_ufs_crypto_recovery *recovery,
					     struct blk_crypto_profile *profile,
					     bool supported_sequence, bool backend_ready)
{
	unsigned long flags;
	bool replay;
	u64 epoch;
	int err;

	spin_lock_irqsave(&recovery->submit_lock, flags);
	if (recovery->phase == MARTINI_UFS_CRYPTO_FAILED) {
		err = -EIO;
		goto unlock;
	}
	if (recovery->phase != MARTINI_UFS_CRYPTO_CLOSED || recovery->submitters) {
		err = -EBUSY;
		goto unlock;
	}
	if (!supported_sequence) {
		err = -EOPNOTSUPP;
		goto failed;
	}
	if (!profile || (recovery->profile && recovery->profile != profile)) {
		err = -EINVAL;
		goto failed;
	}
	/* EAGAIN is only for readiness not yet attempted, not an ambiguous failure. */
	if (!backend_ready) {
		err = -EAGAIN;
		goto unlock;
	}
	epoch = recovery->epoch;
	replay = recovery->was_online;
	spin_unlock_irqrestore(&recovery->submit_lock, flags);

	err = replay ? blk_crypto_reprogram_all_keys_checked(profile) :
		       blk_crypto_clear_all_keyslots_checked(profile);

	spin_lock_irqsave(&recovery->submit_lock, flags);
	if (err)
		goto failed;
	if (recovery->phase != MARTINI_UFS_CRYPTO_CLOSED || recovery->epoch != epoch) {
		err = -EIO;
		goto failed;
	}
	recovery->profile = profile;
	smp_store_release(&recovery->phase, MARTINI_UFS_CRYPTO_RESTORED);
	goto unlock;

failed:
	smp_store_release(&recovery->phase, MARTINI_UFS_CRYPTO_FAILED);
unlock:
	spin_unlock_irqrestore(&recovery->submit_lock, flags);
	return err;
}

/* Require checked controller crypto readiness, not just HCE bit 0. */
static inline int martini_ufs_crypto_activate(struct martini_ufs_crypto_recovery *recovery,
					      bool controller_ready)
{
	unsigned long flags;
	int ret = 0;

	spin_lock_irqsave(&recovery->submit_lock, flags);
	if (recovery->phase == MARTINI_UFS_CRYPTO_FAILED)
		ret = -EIO;
	else if (recovery->phase != MARTINI_UFS_CRYPTO_RESTORED)
		ret = -EINVAL;
	else if (!controller_ready) {
		smp_store_release(&recovery->phase, MARTINI_UFS_CRYPTO_FAILED);
		ret = -EIO;
	} else {
		recovery->was_online = true;
		smp_store_release(&recovery->phase, MARTINI_UFS_CRYPTO_ONLINE);
	}
	spin_unlock_irqrestore(&recovery->submit_lock, flags);
	return ret;
}

/* Profile publication and encrypted request admission both require ONLINE. */
static inline bool martini_ufs_crypto_online(const struct martini_ufs_crypto_recovery *recovery)
{
	return smp_load_acquire(&recovery->phase) == MARTINI_UFS_CRYPTO_ONLINE;
}

/* Plain SCSI commands still depend on the ordinary UFS/SCSI admission checks. */
static inline bool martini_ufs_crypto_request_ok(const struct martini_ufs_crypto_recovery *recovery,
						 bool has_context, bool has_slot)
{
	if (!has_context && !has_slot)
		return true;
	return has_context && has_slot && martini_ufs_crypto_online(recovery);
}
