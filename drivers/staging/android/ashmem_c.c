// SPDX-License-Identifier: GPL-2.0
/*
 * C implementation of Android Ashmem (/dev/ashmem) + memfd ashmem ioctl shim
 * for Linux 6.18 builds where CONFIG_RUST is unavailable.
 */

#include <linux/capability.h>
#include <linux/compat.h>
#include <linux/dcache.h>
#include <linux/fcntl.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/memfd.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/mman.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/shmem_fs.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/uio.h>

#include "ashmem.h"

#define PROT_MASK (PROT_EXEC | PROT_READ | PROT_WRITE)

struct ashmem_area {
	char name[ASHMEM_FULL_NAME_LEN];
	struct file *file;
	size_t size;
	unsigned long prot_mask;
	struct mutex lock;
};

static inline unsigned long calc_vm_may_flags(unsigned long prot)
{
	return _calc_vm_trans(prot, PROT_READ,  VM_MAYREAD) |
	       _calc_vm_trans(prot, PROT_WRITE, VM_MAYWRITE) |
	       _calc_vm_trans(prot, PROT_EXEC,  VM_MAYEXEC);
}

static int ashmem_open(struct inode *inode, struct file *file)
{
	struct ashmem_area *asma;
	int ret;

	ret = generic_file_open(inode, file);
	if (ret)
		return ret;

	asma = kzalloc(sizeof(*asma), GFP_KERNEL);
	if (!asma)
		return -ENOMEM;

	mutex_init(&asma->lock);
	memcpy(asma->name, ASHMEM_NAME_PREFIX, ASHMEM_NAME_PREFIX_LEN);
	asma->prot_mask = PROT_MASK;
	file->private_data = asma;
	return 0;
}

static int ashmem_release(struct inode *inode, struct file *file)
{
	struct ashmem_area *asma = file->private_data;

	if (asma) {
		if (asma->file)
			fput(asma->file);
		kfree(asma);
	}
	return 0;
}

static ssize_t ashmem_read_iter(struct kiocb *iocb, struct iov_iter *iter)
{
	struct ashmem_area *asma = iocb->ki_filp->private_data;
	struct file *vmfile = NULL;
	ssize_t ret;

	mutex_lock(&asma->lock);
	if (!asma->size) {
		mutex_unlock(&asma->lock);
		return 0;
	}
	if (!asma->file) {
		mutex_unlock(&asma->lock);
		return -EBADF;
	}
	vmfile = get_file(asma->file);
	mutex_unlock(&asma->lock);

	ret = vfs_iter_read(vmfile, iter, &iocb->ki_pos, 0);
	if (ret > 0)
		vmfile->f_pos = iocb->ki_pos;
	fput(vmfile);
	return ret;
}

static loff_t ashmem_llseek(struct file *file, loff_t offset, int origin)
{
	struct ashmem_area *asma = file->private_data;
	struct file *vmfile = NULL;
	loff_t ret;

	mutex_lock(&asma->lock);
	if (!asma->size) {
		mutex_unlock(&asma->lock);
		return -EINVAL;
	}
	if (!asma->file) {
		mutex_unlock(&asma->lock);
		return -EBADF;
	}
	vmfile = get_file(asma->file);
	mutex_unlock(&asma->lock);

	ret = vfs_llseek(vmfile, offset, origin);
	if (ret >= 0)
		file->f_pos = vmfile->f_pos;
	fput(vmfile);
	return ret;
}

static int ashmem_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct ashmem_area *asma = file->private_data;
	int ret = 0;

	mutex_lock(&asma->lock);
	if (!asma->size) {
		ret = -EINVAL;
		goto out;
	}
	if ((vma->vm_flags & ~calc_vm_prot_bits(asma->prot_mask, 0)) &
	    calc_vm_prot_bits(PROT_MASK, 0)) {
		ret = -EPERM;
		goto out;
	}
	vm_flags_clear(vma, calc_vm_may_flags(~asma->prot_mask));

	if (!asma->file) {
		const char *name = ASHMEM_NAME_DEF;
		struct file *vmfile;

		if (asma->name[ASHMEM_NAME_PREFIX_LEN] != '\0')
			name = asma->name;

		vmfile = shmem_file_setup(name, asma->size, vma->vm_flags);
		if (IS_ERR(vmfile)) {
			ret = PTR_ERR(vmfile);
			goto out;
		}
		vmfile->f_mode |= FMODE_LSEEK;
		asma->file = vmfile;
	}

	if (vma->vm_flags & VM_SHARED) {
		ret = shmem_zero_setup(vma);
		if (ret)
			goto out;
	} else {
		vma_set_anonymous(vma);
	}

	vma_set_file(vma, asma->file);
out:
	mutex_unlock(&asma->lock);
	return ret;
}

static int ashmem_set_name(struct ashmem_area *asma, void __user *name)
{
	char local_name[ASHMEM_NAME_LEN];
	int len;

	len = strncpy_from_user(local_name, name, ASHMEM_NAME_LEN);
	if (len < 0)
		return len;
	local_name[ASHMEM_NAME_LEN - 1] = '\0';

	mutex_lock(&asma->lock);
	if (asma->file) {
		mutex_unlock(&asma->lock);
		return -EINVAL;
	}
	strscpy(asma->name + ASHMEM_NAME_PREFIX_LEN, local_name, ASHMEM_NAME_LEN);
	mutex_unlock(&asma->lock);
	return 0;
}

static int ashmem_get_name(struct ashmem_area *asma, void __user *name)
{
	char local_name[ASHMEM_NAME_LEN];
	size_t len;

	mutex_lock(&asma->lock);
	if (asma->name[ASHMEM_NAME_PREFIX_LEN] != '\0') {
		strscpy(local_name, asma->name + ASHMEM_NAME_PREFIX_LEN, sizeof(local_name));
		len = strlen(local_name) + 1;
	} else {
		strscpy(local_name, ASHMEM_NAME_DEF, sizeof(local_name));
		len = sizeof(ASHMEM_NAME_DEF);
	}
	mutex_unlock(&asma->lock);

	if (copy_to_user(name, local_name, len))
		return -EFAULT;
	return 0;
}

static int ashmem_set_prot_mask(struct ashmem_area *asma, unsigned long prot)
{
	int ret = 0;

	mutex_lock(&asma->lock);
	if ((asma->prot_mask & prot) != prot) {
		ret = -EINVAL;
		goto out;
	}
	if (asma->file && (prot & PROT_EXEC)) {
		ret = -EINVAL;
		goto out;
	}
	asma->prot_mask = prot;
out:
	mutex_unlock(&asma->lock);
	return ret;
}

static long ashmem_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ashmem_area *asma = file->private_data;
	long ret = -ENOTTY;

	switch (cmd) {
	case ASHMEM_SET_NAME:
		ret = ashmem_set_name(asma, (void __user *)arg);
		break;
	case ASHMEM_GET_NAME:
		ret = ashmem_get_name(asma, (void __user *)arg);
		break;
	case ASHMEM_SET_SIZE:
		mutex_lock(&asma->lock);
		if (!asma->file && arg > 0 && arg < (SIZE_MAX >> 1)) {
			asma->size = arg;
			ret = 0;
		} else {
			ret = -EINVAL;
		}
		mutex_unlock(&asma->lock);
		break;
	case ASHMEM_GET_SIZE:
		mutex_lock(&asma->lock);
		ret = asma->size;
		mutex_unlock(&asma->lock);
		break;
	case ASHMEM_SET_PROT_MASK:
		ret = ashmem_set_prot_mask(asma, arg);
		break;
	case ASHMEM_GET_PROT_MASK:
		mutex_lock(&asma->lock);
		ret = asma->prot_mask;
		mutex_unlock(&asma->lock);
		break;
	case ASHMEM_PIN:
		ret = ASHMEM_NOT_PURGED;
		break;
	case ASHMEM_UNPIN:
		ret = 0;
		break;
	case ASHMEM_GET_PIN_STATUS:
		ret = ASHMEM_IS_PINNED;
		break;
	case ASHMEM_PURGE_ALL_CACHES:
		ret = capable(CAP_SYS_ADMIN) ? 0 : -EPERM;
		break;
	case ASHMEM_GET_FILE_ID: {
		unsigned long ino = file_inode(file)->i_ino;

		if (copy_to_user((void __user *)arg, &ino, sizeof(ino)))
			ret = -EFAULT;
		else
			ret = 0;
		break;
	}
	}

	return ret;
}

#ifdef CONFIG_COMPAT
static long compat_ashmem_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	switch (cmd) {
	case COMPAT_ASHMEM_SET_SIZE:
		return ashmem_ioctl(file, ASHMEM_SET_SIZE, (unsigned long)(compat_size_t)arg);
	case COMPAT_ASHMEM_SET_PROT_MASK:
		return ashmem_ioctl(file, ASHMEM_SET_PROT_MASK, (unsigned long)(unsigned int)arg);
	case COMPAT_ASHMEM_GET_FILE_ID: {
		compat_ulong_t ino = file_inode(file)->i_ino;

		if (copy_to_user(compat_ptr(arg), &ino, sizeof(ino)))
			return -EFAULT;
		return 0;
	}
	default:
		return ashmem_ioctl(file, cmd, (unsigned long)compat_ptr(arg));
	}
}
#endif

static const struct file_operations ashmem_fops = {
	.owner = THIS_MODULE,
	.open = ashmem_open,
	.release = ashmem_release,
	.read_iter = ashmem_read_iter,
	.llseek = ashmem_llseek,
	.mmap = ashmem_mmap,
	.unlocked_ioctl = ashmem_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = compat_ashmem_ioctl,
#endif
};

static struct miscdevice ashmem_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "ashmem",
	.fops = &ashmem_fops,
};

bool is_ashmem_file(struct file *file)
{
	return file && file->f_op == &ashmem_fops;
}

int ashmem_area_name(struct file *file, char *name)
{
	struct ashmem_area *asma;

	if (!is_ashmem_file(file))
		return -EINVAL;
	asma = file->private_data;
	mutex_lock(&asma->lock);
	strscpy(name, asma->name, ASHMEM_FULL_NAME_LEN);
	mutex_unlock(&asma->lock);
	return 0;
}

long ashmem_area_size(struct file *file)
{
	struct ashmem_area *asma;
	long size;

	if (!is_ashmem_file(file))
		return -EINVAL;
	asma = file->private_data;
	mutex_lock(&asma->lock);
	size = asma->size;
	mutex_unlock(&asma->lock);
	return size;
}

struct file *ashmem_area_vmfile(struct file *file)
{
	struct ashmem_area *asma;
	struct file *vmfile;

	if (!is_ashmem_file(file))
		return NULL;
	asma = file->private_data;
	mutex_lock(&asma->lock);
	vmfile = asma->file ? get_file(asma->file) : NULL;
	mutex_unlock(&asma->lock);
	return vmfile;
}

long ashmem_memfd_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	const unsigned int write_seals_mask = F_SEAL_WRITE | F_SEAL_FUTURE_WRITE;

#ifdef CONFIG_COMPAT
	if (cmd == COMPAT_ASHMEM_SET_SIZE)
		cmd = ASHMEM_SET_SIZE;
	else if (cmd == COMPAT_ASHMEM_SET_PROT_MASK)
		cmd = ASHMEM_SET_PROT_MASK;
	else if (cmd == COMPAT_ASHMEM_GET_FILE_ID) {
		compat_ulong_t ino = file_inode(file)->i_ino;

		if (copy_to_user(compat_ptr(arg), &ino, sizeof(ino)))
			return -EFAULT;
		return 0;
	}
#endif

	switch (cmd) {
	case ASHMEM_GET_NAME: {
		struct name_snapshot snap;
		const char *s;
		char local_name[ASHMEM_NAME_LEN];
		size_t len;

		take_dentry_name_snapshot(&snap, file->f_path.dentry);
		s = snap.name.name;
		if (!strncmp(s, "memfd:", 6))
			s += 6;
		len = strscpy(local_name, s, sizeof(local_name));
		release_dentry_name_snapshot(&snap);
		if (len < 0)
			len = sizeof(local_name) - 1;
		if (copy_to_user((void __user *)arg, local_name, len + 1))
			return -EFAULT;
		return 0;
	}
	case ASHMEM_GET_SIZE:
		return i_size_read(file_inode(file));
	case ASHMEM_SET_PROT_MASK: {
		long seals = memfd_fcntl(file, F_GET_SEALS, 0);
		unsigned long prot = arg | PROT_READ | PROT_EXEC;
		bool is_writable, should_be_writable;

		if (seals < 0)
			return seals;
		is_writable = !(seals & write_seals_mask);
		should_be_writable = !!(prot & PROT_WRITE);
		if (!is_writable && should_be_writable)
			return -EINVAL;
		if (is_writable && !should_be_writable) {
			long ret = memfd_fcntl(file, F_ADD_SEALS, F_SEAL_FUTURE_WRITE);
			if (ret < 0)
				return ret;
		}
		return 0;
	}
	case ASHMEM_GET_PROT_MASK: {
		long seals = memfd_fcntl(file, F_GET_SEALS, 0);
		unsigned long prot = PROT_READ | PROT_EXEC;

		if (seals < 0)
			return seals;
		if (!(seals & write_seals_mask))
			prot |= PROT_WRITE;
		return prot;
	}
	case ASHMEM_GET_FILE_ID: {
		unsigned long ino = file_inode(file)->i_ino;

		if (copy_to_user((void __user *)arg, &ino, sizeof(ino)))
			return -EFAULT;
		return 0;
	}
	case ASHMEM_PIN:
		return ASHMEM_NOT_PURGED;
	case ASHMEM_UNPIN:
		return 0;
	case ASHMEM_GET_PIN_STATUS:
		return ASHMEM_IS_PINNED;
	case ASHMEM_PURGE_ALL_CACHES:
		return capable(CAP_SYS_ADMIN) ? 0 : -EPERM;
	case ASHMEM_SET_NAME:
	case ASHMEM_SET_SIZE:
		return -EINVAL;
	default:
		return -ENOTTY;
	}
}

static int __init ashmem_init(void)
{
	int ret = misc_register(&ashmem_misc);

	if (ret)
		pr_err("ashmem: failed to register misc device (%d)\n", ret);
	else
		pr_info("ashmem: registered C /dev/ashmem driver\n");
	return ret;
}
device_initcall(ashmem_init);
