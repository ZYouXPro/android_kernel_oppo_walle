// SPDX-License-Identifier: GPL-2.0-only
/*
 * Android Qualcomm Wi-Fi HAL compatibility shim for SM7325 ath11k.
 *
 * Qualcomm's android.hardware.wifi@1.0-service / libwifi-hal opens:
 *   - /dev/wlan                        (writes "ON" / "OFF")
 *   - /sys/module/wlan/parameters/fwpath (writes "sta" / "ap" / "p2p")
 * before configuring wlan0 over standard nl80211.
 */

#include <linux/fs.h>
#include <linux/init.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/uaccess.h>

static char wlan_fwpath[32] = "sta";
module_param_string(fwpath, wlan_fwpath, sizeof(wlan_fwpath), 0664);

static char wlan_state[16] = "ON\n";

static ssize_t wlan_dev_read(struct file *filp, char __user *buf,
			     size_t count, loff_t *ppos)
{
	return simple_read_from_buffer(buf, count, ppos,
				       wlan_state, strlen(wlan_state));
}

static ssize_t wlan_dev_write(struct file *filp, const char __user *buf,
			      size_t count, loff_t *ppos)
{
	char tmp[16];
	size_t n = min(count, sizeof(tmp) - 1);

	if (copy_from_user(tmp, buf, n))
		return -EFAULT;
	tmp[n] = '\0';
	strscpy(wlan_state, tmp, sizeof(wlan_state));
	pr_info("sm7325_wlan: /dev/wlan state <- '%s' (fwpath='%s')\n",
		strim(tmp), wlan_fwpath);
	return count;
}

static const struct file_operations wlan_dev_fops = {
	.owner = THIS_MODULE,
	.read = wlan_dev_read,
	.write = wlan_dev_write,
	.llseek = noop_llseek,
};

static struct miscdevice wlan_misc_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "wlan",
	.fops = &wlan_dev_fops,
};

static int __init sm7325_wlan_compat_init(void)
{
	int ret;

	if (!of_machine_is_compatible("qcom,sm7325"))
		return 0;

	ret = misc_register(&wlan_misc_dev);
	if (ret) {
		pr_err("sm7325_wlan: failed to register /dev/wlan: %d\n", ret);
		return ret;
	}

	pr_info("sm7325_wlan: registered /dev/wlan and /sys/module/wlan/parameters/fwpath\n");
	return 0;
}
late_initcall(sm7325_wlan_compat_init);

MODULE_DESCRIPTION("Android Qualcomm Wi-Fi HAL /dev/wlan compat shim for SM7325");
MODULE_LICENSE("GPL");
