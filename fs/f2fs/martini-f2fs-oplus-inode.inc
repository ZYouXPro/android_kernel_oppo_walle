// SPDX-License-Identifier: GPL-2.0-only
/* ColorOS 5.4 superblock feature and inode fields used by the 9RT. */
#define F2FS_FEATURE_OPLUS_DEDUP 0x80000000U
#define F2FS_OPLUS_EXTRA_ATTR_SIZE \
	(offsetof(struct f2fs_inode, i_oplus_extra_end) - \
	 offsetof(struct f2fs_inode, i_extra_isize))
#define F2FS_OPLUS_DEDUP_ADVISORY_FLAGS (BIT(2) | BIT(8) | BIT(9))
#define F2FS_OPLUS_COMPRESS_LAYOUT_MASK GENMASK(2, 1)

static_assert(F2FS_TOTAL_EXTRA_ATTR_SIZE == 36);
static_assert(F2FS_OPLUS_EXTRA_ATTR_SIZE == 48);

static bool martini_has_oplus_dedup(struct f2fs_sb_info *sbi)
{
	return F2FS_HAS_FEATURE(sbi, F2FS_FEATURE_OPLUS_DEDUP);
}

static inline bool martini_oplus_extra_size(struct f2fs_sb_info *sbi, unsigned int size)
{
	return size == F2FS_OPLUS_EXTRA_ATTR_SIZE && martini_has_oplus_dedup(sbi);
}

static inline bool martini_oplus_has_dedup(const struct f2fs_inode *raw)
{
	return raw->i_inner_ino || raw->i_dedup_rsvd ||
	       (le32_to_cpu(raw->i_dedup_flags) & ~F2FS_OPLUS_DEDUP_ADVISORY_FLAGS);
}

static inline bool martini_oplus_has_fixed_output(const struct f2fs_inode *raw)
{
	return (le32_to_cpu(raw->i_flags) & F2FS_COMPR_FL) &&
	       (le16_to_cpu(raw->i_compress_flag) & F2FS_OPLUS_COMPRESS_LAYOUT_MASK);
}

static inline int martini_check_oplus_inode(struct f2fs_sb_info *sbi,
				     const struct f2fs_inode *raw, unsigned long ino)
{
	unsigned int size;

	if (!martini_has_oplus_dedup(sbi) || !(raw->i_inline & F2FS_EXTRA_ATTR))
		return 0;
	size = le16_to_cpu(raw->i_extra_isize);
	if (size == F2FS_OPLUS_EXTRA_ATTR_SIZE && martini_oplus_has_dedup(raw)) {
		f2fs_warn(sbi, "unsupported ColorOS dedup inode ino=%lx", ino);
		return -EOPNOTSUPP;
	}
	if (size >= F2FS_TOTAL_EXTRA_ATTR_SIZE && martini_oplus_has_fixed_output(raw)) {
		f2fs_warn(sbi, "unsupported ColorOS compression layout ino=%lx", ino);
		return -EOPNOTSUPP;
	}
	return 0;
}
