#define MARTINI_KM_AUDIT 1
/* SPDX-License-Identifier: GPL-2.0-only */
/* Exact stock qseecomd observation and read-only SSD compatibility test. */
#include <crypto/sha2.h>
#include <linux/binfmts.h>
#include <linux/blkdev.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/namei.h>
#include <linux/openat2.h>
#include <linux/slab.h>
#include <linux/uprobes.h>

#define MARTINI_QSEED_BYTES	20664
#define MARTINI_KEYMASTER_BYTES	24680
#define MARTINI_KEYMASTER_PATH	"/vendor/bin/hw/android.hardware.keymaster@4.1-service-qti"

void martini_qseed_branch_install(struct linux_binprm *bprm, bool keymaster);
void martini_qseed_branch_line(unsigned int row, char *line, size_t len);
void martini_partition_seen(struct block_device *part);
bool martini_qseed_current(void);
bool martini_keymaster_current(void);
struct file *martini_qseed_ssd_retry(const char *name, const struct open_how *how,
				   struct file *original);

static const u8 martini_qseed_digest[SHA256_DIGEST_SIZE] = {
	0xfb, 0x61, 0xd2, 0x4a, 0x3f, 0x44, 0xf5, 0xa0, 0xc9, 0x4b, 0x2a, 0x18, 0x4b, 0xac, 0xc3, 0x50, 0x10, 0x89, 0xa8, 0xe7, 0xaa, 0xcc, 0xa4, 0x3f, 0xe4, 0xf7, 0xa1, 0x74, 0xcc, 0xc7, 0x4c, 0x1e
};

static const u8 martini_keymaster_digest[SHA256_DIGEST_SIZE] = {
	0x03, 0x21, 0x71, 0x93, 0x89, 0x2e, 0x3f, 0x45,
	0x8f, 0xe9, 0xc6, 0xb5, 0x41, 0x86, 0x78, 0x38,
	0xad, 0x73, 0x39, 0xf0, 0x82, 0xbc, 0x3d, 0xab,
	0xb2, 0xb0, 0xcd, 0x7c, 0xa1, 0x78, 0xbe, 0xb5,
};

enum martini_branch_state {
	MARTINI_BRANCH_IDLE,
	MARTINI_BRANCH_READY,
	MARTINI_BRANCH_REJECTED,
};

struct martini_branch_site {
	const char *name;
	loff_t offset;
	u32 insn;
	struct uprobe_consumer consumer;
	struct uprobe *handle;
	atomic_t hits;
};

static struct martini_branch_site martini_branch_sites[] = {
	{ "main", 0x2340, 0xd10143ff },
	{ "rpmb", 0x23a4, 0x9135f442 },
	{ "ssd",  0x23cc, 0x9109dc42 },
	{ "gid",  0x2408, 0x9107b842 },
	{ "uid",  0x2420, 0x91040042 },
	{ "cap",  0x24a4, 0x2a0003f3 },
	{ "lsnr", 0x24f4, 0x52800143 },
};

enum { SSD_LEGACY, SSD_BOOTDEVICE, SSD_PARTLABEL, SSD_PATHS };
static DEFINE_RAW_SPINLOCK(martini_ssd_lock);
static struct {
	struct block_device *part;
	char node[32];
	bool ambiguous;
	pid_t caller;
	unsigned int seen, next, sequence;
	int original[SSD_PATHS];
	unsigned int attempts;
	int retry;
} martini_ssd;
static atomic_t martini_named_parts = ATOMIC_INIT(0);

static int martini_branch_state = MARTINI_BRANCH_IDLE;
static int martini_branch_error;
static bool martini_branch_identity;
static DEFINE_MUTEX(martini_branch_lock);
/* Published only for the checked ELF, with a file reference for this boot. */
static struct file *martini_verified_qseed;
static struct file *martini_verified_keymaster;

static int martini_branch_hit(struct uprobe_consumer *self, struct pt_regs *regs,
			      __u64 *data)
{
	struct martini_branch_site *site =
		container_of(self, struct martini_branch_site, consumer);

	/* Count only: leave registers and user memory untouched. */
	atomic_inc(&site->hits);
	return 0;
}

#ifdef MARTINI_KM_AUDIT
#include "martini-keymaster-audit.inc"
#endif

static void martini_keymaster_verify(struct file *file)
{
	u8 digest[SHA256_DIGEST_SIZE];
	struct inode *inode = file_inode(file);
	loff_t pos = 0;
	u8 *image;

	if (!sb_rdonly(inode->i_sb) || i_size_read(inode) != MARTINI_KEYMASTER_BYTES)
		return;
	mutex_lock(&martini_branch_lock);
	if (martini_verified_keymaster)
		goto out;
	image = kmalloc(MARTINI_KEYMASTER_BYTES, GFP_KERNEL);
	if (!image)
		goto out;
	if (kernel_read(file, image, MARTINI_KEYMASTER_BYTES, &pos) == MARTINI_KEYMASTER_BYTES) {
		sha256(image, MARTINI_KEYMASTER_BYTES, digest);
		if (!memcmp(digest, martini_keymaster_digest, sizeof(digest))) {
#ifdef MARTINI_KM_AUDIT
			martini_km_audit_install(inode, image);
#endif
			smp_store_release(&martini_verified_keymaster, get_file(file));
		}
	}
	kfree(image);
out:
	mutex_unlock(&martini_branch_lock);
}

void martini_qseed_branch_install(struct linux_binprm *bprm, bool keymaster)
{
	struct martini_branch_site *site;
	struct file *file = bprm->file;
	struct inode *inode;
	u8 digest[SHA256_DIGEST_SIZE];
	loff_t pos = 0;
	u8 *image;
	ssize_t got;
	unsigned int i;
	int ret;

	if (keymaster && !strcmp(bprm->filename, MARTINI_KEYMASTER_PATH)) {
		martini_keymaster_verify(file);
		return;
	}
	if (strcmp(bprm->filename, "/vendor/bin/qseecomd"))
		return;
	mutex_lock(&martini_branch_lock);
	if (martini_branch_state == MARTINI_BRANCH_READY)
		goto unlock;
	inode = file_inode(file);
	if (!sb_rdonly(inode->i_sb) || i_size_read(inode) != MARTINI_QSEED_BYTES) {
		martini_branch_error = -EKEYREJECTED;
		goto reject;
	}

	image = kmalloc(MARTINI_QSEED_BYTES, GFP_KERNEL);
	if (!image) {
		martini_branch_error = -ENOMEM;
		goto reject;
	}
	got = kernel_read(file, image, MARTINI_QSEED_BYTES, &pos);
	if (got != MARTINI_QSEED_BYTES) {
		kfree(image);
		martini_branch_error = got < 0 ? (int)got : -EIO;
		goto reject;
	}
	sha256(image, MARTINI_QSEED_BYTES, digest);
	for (i = 0; i < SHA256_DIGEST_SIZE; i++) {
		if (digest[i] != martini_qseed_digest[i]) {
			kfree(image);
			martini_branch_error = -EKEYREJECTED;
			goto reject;
		}
	}
	for (i = 0; i < ARRAY_SIZE(martini_branch_sites); i++) {
		u32 insn;

		site = &martini_branch_sites[i];
		memcpy(&insn, image + site->offset, sizeof(insn));
		if (insn != site->insn) {
			kfree(image);
			martini_branch_error = -EBADMSG;
			goto reject;
		}
	}
	kfree(image);
	WRITE_ONCE(martini_branch_identity, true);

	for (i = 0; i < ARRAY_SIZE(martini_branch_sites); i++) {
		struct uprobe *uprobe;

		site = &martini_branch_sites[i];
		site->consumer.handler = martini_branch_hit;
		uprobe = uprobe_register(inode, site->offset, 0, &site->consumer);
		if (IS_ERR(uprobe)) {
			ret = PTR_ERR(uprobe);
			while (i--) {
				site = &martini_branch_sites[i];
				if (site->handle) {
					uprobe_unregister_nosync(site->handle,
								 &site->consumer);
					site->handle = NULL;
				}
			}
			uprobe_unregister_sync();
			martini_branch_error = ret;
			goto reject;
		}
		site->handle = uprobe;
	}
	/* Pin inode and mount for the rest of this boot. */
	smp_store_release(&martini_verified_qseed, get_file(file));
	smp_store_release(&martini_branch_state, MARTINI_BRANCH_READY);
	goto unlock;

reject:
	smp_store_release(&martini_branch_state, MARTINI_BRANCH_REJECTED);
	pr_warn("MARTINI618 branch observer unavailable (%d)\n",
		martini_branch_error);
unlock:
	mutex_unlock(&martini_branch_lock);
}

/* Called only for successfully registered GPT partitions. */
void martini_partition_seen(struct block_device *part)
{
	const struct partition_meta_info *info = part->bd_meta_info;
	unsigned long flags;

	if (!info || !info->volname[0])
		return;
	atomic_inc(&martini_named_parts);
	if (strcmp(info->volname, "ssd"))
		return;

	raw_spin_lock_irqsave(&martini_ssd_lock, flags);
	if (!martini_ssd.part) {
		if (strscpy(martini_ssd.node, dev_name(&part->bd_device),
			    sizeof(martini_ssd.node)) < 0)
			martini_ssd.ambiguous = true;
		/* Pin this unique partition object for the diagnostic boot. */
		get_device(&part->bd_device);
		martini_ssd.part = part;
	} else if (martini_ssd.part != part) {
		martini_ssd.ambiguous = true;
	}
	raw_spin_unlock_irqrestore(&martini_ssd_lock, flags);
}

static const char *const martini_ssd_names[SSD_PATHS] = {
	[SSD_LEGACY] = "/dev/block/platform/msm_sdcc.1/by-name/ssd",
	[SSD_BOOTDEVICE] = "/dev/block/bootdevice/by-name/ssd",
	[SSD_PARTLABEL] = "/dev/disk/by-partlabel/ssd",
};

static bool martini_exe_matches(const struct file *verified)
{
	struct file *exe;
	bool matched;

	if (!verified || !current->mm)
		return false;
	exe = get_mm_exe_file(current->mm);
	if (!exe)
		return false;
	matched = file_inode(exe) == file_inode(verified);
	fput(exe);
	return matched;
}

bool martini_qseed_current(void)
{
	return martini_exe_matches(smp_load_acquire(&martini_verified_qseed));
}

bool martini_keymaster_current(void)
{
	return martini_exe_matches(smp_load_acquire(&martini_verified_keymaster));
}

static struct file *martini_ssd_open_ro(const char *node, struct block_device *part)
{
	char name[sizeof("/dev/block/") + sizeof(martini_ssd.node)];
	struct path path;
	struct inode *inode;
	struct file *file;
	int ret;

	if (!part || !bdev_read_only(part) || !node[0] || strchr(node, '/'))
		return ERR_PTR(-ENODEV);
	scnprintf(name, sizeof(name), "/dev/block/%s", node);
	ret = kern_path(name, LOOKUP_NO_SYMLINKS, &path);
	if (ret)
		return ERR_PTR(ret);
	inode = d_inode(path.dentry);
	if (!inode || !S_ISBLK(inode->i_mode) || inode->i_rdev != part->bd_dev) {
		file = ERR_PTR(-ENODEV);
		goto out;
	}
	/* An empty name opens the pinned path through may_open and LSM hooks. */
	file = file_open_root(&path, "", O_RDONLY | O_SYNC | O_LARGEFILE, 0);
	if (!IS_ERR(file) &&
	    ((file->f_mode & FMODE_WRITE) || file_inode(file) != inode ||
	     file->f_op != &def_blk_fops || file_bdev(file) != part || !bdev_read_only(part))) {
		fput(file);
		file = ERR_PTR(-ENODEV);
	}
out:
	path_put(&path);
	return file;
}

static bool martini_ssd_compat_error(int ret)
{
	return ret == -ENOENT || ret == -EROFS;
}

struct file *martini_qseed_ssd_retry(const char *name, const struct open_how *how,
				   struct file *original)
{
	char node[sizeof(martini_ssd.node)];
	struct block_device *part;
	struct file *retry;
	unsigned long flags;
	unsigned int i, sequence;
	bool allowed;
	pid_t caller = task_pid_nr(current);
	int ret = PTR_ERR_OR_ZERO(original);

	if (how->mode || how->resolve ||
	    (how->flags & ~(u64)(O_CLOEXEC | O_LARGEFILE)) != (O_RDWR | O_SYNC))
		return original;
	for (i = 0; i < SSD_PATHS; i++)
		if (!strcmp(name, martini_ssd_names[i]))
			break;
	if (i == SSD_PATHS || !martini_qseed_current())
		return original;

	raw_spin_lock_irqsave(&martini_ssd_lock, flags);
	if (martini_ssd.caller != caller || i == SSD_LEGACY) {
		martini_ssd.caller = caller;
		martini_ssd.seen = 0;
		martini_ssd.attempts = 0;
		martini_ssd.next = i == SSD_LEGACY ? SSD_LEGACY : SSD_PATHS;
		martini_ssd.sequence++;
	}
	martini_ssd.seen |= BIT(i);
	martini_ssd.original[i] = ret;
	/* Require L -> B -> P, with no success or permission denial in between. */
	if (i == martini_ssd.next && martini_ssd_compat_error(ret))
		martini_ssd.next++;
	else
		martini_ssd.next = SSD_PATHS + 1;
	allowed = i == SSD_PARTLABEL && martini_ssd.next == SSD_PATHS;
	sequence = martini_ssd.sequence;
	part = martini_ssd.ambiguous ? NULL : martini_ssd.part;
	strscpy(node, martini_ssd.node, sizeof(node));
	raw_spin_unlock_irqrestore(&martini_ssd_lock, flags);

	if (!allowed)
		return original;
	retry = martini_ssd_open_ro(node, part);
	raw_spin_lock_irqsave(&martini_ssd_lock, flags);
	allowed = sequence == martini_ssd.sequence;
	if (allowed) {
		allowed = !martini_ssd.ambiguous && martini_ssd.part == part;
		martini_ssd.attempts++;
		martini_ssd.retry = allowed ? PTR_ERR_OR_ZERO(retry) : -ENODEV;
	}
	raw_spin_unlock_irqrestore(&martini_ssd_lock, flags);
	if (IS_ERR(retry))
		return original;
	if (!allowed) {
		fput(retry);
		return original;
	}
	return retry;
}

void martini_qseed_branch_line(unsigned int row, char *line, size_t len)
{
	unsigned int i, used;
	int state = smp_load_acquire(&martini_branch_state);

	if (row == 0) {
		if (state == MARTINI_BRANCH_READY)
			scnprintf(line, len, "QSB ok id:%u", martini_branch_identity);
		else if (state == MARTINI_BRANCH_REJECTED)
			scnprintf(line, len, "QSB fail %d", martini_branch_error);
		else
			scnprintf(line, len, "QSB pending");
		return;
	}
	if (row == 2 || row == 3) {
		typeof(martini_ssd) copy;
		unsigned long flags;
		char runs[SSD_PATHS][12];

		raw_spin_lock_irqsave(&martini_ssd_lock, flags);
		copy = martini_ssd;
		raw_spin_unlock_irqrestore(&martini_ssd_lock, flags);
		if (row == 2) {
			if (copy.ambiguous)
				scnprintf(line, len, "SSD GPT ambiguous");
			else if (copy.part)
				scnprintf(line, len, "SSD GPT %s %u:%u named:%d", copy.node,
					  MAJOR(copy.part->bd_dev), MINOR(copy.part->bd_dev),
					  atomic_read(&martini_named_parts));
			else
				scnprintf(line, len, "SSD GPT unobserved named:%d",
					  atomic_read(&martini_named_parts));
			return;
		}
		for (i = 0; i < SSD_PATHS; i++)
			if (copy.seen & BIT(i))
				scnprintf(runs[i], sizeof(runs[i]), "%d", copy.original[i]);
			else
				strscpy(runs[i], "-", sizeof(runs[i]));
		used = scnprintf(line, len, "SSD open L:%s B:%s P:%s",
				 runs[SSD_LEGACY], runs[SSD_BOOTDEVICE], runs[SSD_PARTLABEL]);
		if (copy.attempts)
			scnprintf(line + used, len - used, " RO:%d", copy.retry);
		else
			scnprintf(line + used, len - used, " RO:-");
		return;
	}
	used = scnprintf(line, len, "QSB");
	for (i = 0; i < ARRAY_SIZE(martini_branch_sites); i++)
		used += scnprintf(line + used, len - used, " %s:%d",
				  martini_branch_sites[i].name,
				  atomic_read(&martini_branch_sites[i].hits));
}