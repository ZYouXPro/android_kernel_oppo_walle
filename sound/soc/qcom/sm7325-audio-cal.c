// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal /dev/msm_audio_cal misc character device for QTI libacdbloader
 * on OPLUS SM7325 (ColorOS Android 17).
 */

#include <linux/compat.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/ioctl.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#define CAL_IOCTL_MAGIC 'a'

#define AUDIO_ALLOCATE_CALIBRATION	_IOWR(CAL_IOCTL_MAGIC, 200, void *)
#define AUDIO_DEALLOCATE_CALIBRATION	_IOWR(CAL_IOCTL_MAGIC, 201, void *)
#define AUDIO_PREPARE_CALIBRATION	_IOWR(CAL_IOCTL_MAGIC, 202, void *)
#define AUDIO_SET_CALIBRATION		_IOWR(CAL_IOCTL_MAGIC, 203, void *)
#define AUDIO_GET_CALIBRATION		_IOWR(CAL_IOCTL_MAGIC, 204, void *)
#define AUDIO_POST_CALIBRATION		_IOWR(CAL_IOCTL_MAGIC, 205, void *)

#ifdef CONFIG_COMPAT
#define AUDIO_ALLOCATE_CALIBRATION32	_IOWR(CAL_IOCTL_MAGIC, 200, compat_uptr_t)
#define AUDIO_DEALLOCATE_CALIBRATION32	_IOWR(CAL_IOCTL_MAGIC, 201, compat_uptr_t)
#define AUDIO_PREPARE_CALIBRATION32	_IOWR(CAL_IOCTL_MAGIC, 202, compat_uptr_t)
#define AUDIO_SET_CALIBRATION32		_IOWR(CAL_IOCTL_MAGIC, 203, compat_uptr_t)
#define AUDIO_GET_CALIBRATION32		_IOWR(CAL_IOCTL_MAGIC, 204, compat_uptr_t)
#define AUDIO_POST_CALIBRATION32	_IOWR(CAL_IOCTL_MAGIC, 205, compat_uptr_t)
#endif

#define MAX_CAL_TYPES		64
#define MAX_IOCTL_CMD_SIZE	512

struct audio_cal_header {
	s32 data_size;
	s32 version;
	s32 cal_type;
	s32 cal_type_size;
};

struct audio_cal_type_header {
	s32 version;
	s32 buffer_number;
};

struct audio_cal_basic {
	struct audio_cal_header hdr;
	struct audio_cal_type_header cal_hdr;
};

static long sm7325_audio_cal_shared_ioctl(unsigned int cmd, void __user *arg)
{
	struct audio_cal_basic *data;
	s32 size = 0;
	long ret = 0;

	switch (cmd) {
	case AUDIO_ALLOCATE_CALIBRATION:
	case AUDIO_DEALLOCATE_CALIBRATION:
	case AUDIO_PREPARE_CALIBRATION:
	case AUDIO_SET_CALIBRATION:
	case AUDIO_GET_CALIBRATION:
	case AUDIO_POST_CALIBRATION:
		break;
	default:
		return -ENOTTY;
	}

	if (copy_from_user(&size, arg, sizeof(size)))
		return -EFAULT;
	if (size < (s32)sizeof(struct audio_cal_basic) || size > MAX_IOCTL_CMD_SIZE)
		return -EINVAL;

	data = kmalloc(size, GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	if (copy_from_user(data, arg, size)) {
		ret = -EFAULT;
		goto out;
	}

	if (data->hdr.cal_type < 0 || data->hdr.cal_type >= MAX_CAL_TYPES ||
	    data->hdr.cal_type_size < (s32)sizeof(struct audio_cal_type_header) ||
	    data->cal_hdr.buffer_number < 0 ||
	    (size_t)data->hdr.cal_type_size + sizeof(data->hdr) > (size_t)size) {
		ret = -EINVAL;
		goto out;
	}

	if (cmd == AUDIO_GET_CALIBRATION && data->hdr.cal_type_size > 0) {
		if (copy_to_user(arg, data,
				 sizeof(data->hdr) + data->hdr.cal_type_size))
			ret = -EFAULT;
	}

out:
	kfree(data);
	return ret;
}

static long sm7325_audio_cal_ioctl(struct file *f, unsigned int cmd,
				   unsigned long arg)
{
	return sm7325_audio_cal_shared_ioctl(cmd, (void __user *)arg);
}

#ifdef CONFIG_COMPAT
static long sm7325_audio_cal_compat_ioctl(struct file *f, unsigned int cmd,
					  unsigned long arg)
{
	unsigned int cmd64;

	switch (cmd) {
	case AUDIO_ALLOCATE_CALIBRATION32:
		cmd64 = AUDIO_ALLOCATE_CALIBRATION;
		break;
	case AUDIO_DEALLOCATE_CALIBRATION32:
		cmd64 = AUDIO_DEALLOCATE_CALIBRATION;
		break;
	case AUDIO_PREPARE_CALIBRATION32:
		cmd64 = AUDIO_PREPARE_CALIBRATION;
		break;
	case AUDIO_SET_CALIBRATION32:
		cmd64 = AUDIO_SET_CALIBRATION;
		break;
	case AUDIO_GET_CALIBRATION32:
		cmd64 = AUDIO_GET_CALIBRATION;
		break;
	case AUDIO_POST_CALIBRATION32:
		cmd64 = AUDIO_POST_CALIBRATION;
		break;
	default:
		return -ENOTTY;
	}

	return sm7325_audio_cal_shared_ioctl(cmd64, compat_ptr(arg));
}
#endif

static const struct file_operations sm7325_audio_cal_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= sm7325_audio_cal_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl	= sm7325_audio_cal_compat_ioctl,
#endif
	.llseek		= noop_llseek,
};

static struct miscdevice sm7325_audio_cal_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "msm_audio_cal",
	.fops	= &sm7325_audio_cal_fops,
};

static int __init sm7325_audio_cal_init(void)
{
	if (!of_machine_is_compatible("qcom,sm7325"))
		return 0;

	return misc_register(&sm7325_audio_cal_misc);
}
device_initcall(sm7325_audio_cal_init);
