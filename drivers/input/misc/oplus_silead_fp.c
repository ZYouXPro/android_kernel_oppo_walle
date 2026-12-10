// SPDX-License-Identifier: GPL-2.0-only
/*
 * OPLUS SM7325 Fingerprint ID (/proc/fp_id) and Silead GSL6159 (/dev/silead_fp)
 * platform driver for Linux 6.18.
 */

#include <linux/atomic.h>
#include <linux/compat.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/ioctl.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netlink.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/proc_fs.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <net/sock.h>

#define FP_ID_MAX_LEN		64
#define FP_DEV_VERSION		"v0.3.5"
#define SIFP_NETLINK_ROUTE	30
#define NL_MSG_LEN		16
#define PKG_SIZE		4
#define RESET_TIME		2
#define DEVNAME_LEN		16
#define PROC_VND_ID_LEN		32

#define AVDD_MIN_UV		3000000
#define AVDD_MAX_UV		3000000
#define AVDD_LOAD_UA		200000

enum sifp_pwdn_mode {
	SIFP_PWDN_NONE = 0,
	SIFP_PWDN_POWEROFF = 1,
	SIFP_PWDN_FLASH = 2,
};

enum sifp_netlink_cmd {
	SIFP_NETLINK_START = 0,
	SIFP_NETLINK_IRQ = 1,
	SIFP_NETLINK_SCR_OFF,
	SIFP_NETLINK_SCR_ON,
	SIFP_NETLINK_CONNECT,
	SIFP_NETLINK_DISCONNECT,
	SIFP_NETLINK_UI_READY,
	SIFP_NETLINK_TP_TOUCHDOWN,
	SIFP_NETLINK_TP_TOUCHUP,
};

enum sifp_nav_key_val {
	NAV_KEY_UNKNOWN = 0,
	NAV_KEY_START = 1,
	NAV_KEY_UP = NAV_KEY_START,
	NAV_KEY_DOWN,
	NAV_KEY_RIGHT,
	NAV_KEY_LEFT,
	NAV_KEY_CLICK,
	NAV_KEY_DCLICK,
	NAV_KEY_LONGPRESS,
	NAV_KEY_CLICK_DOWN,
	NAV_KEY_CLICK_UP,
	NAV_KEY_MAX,
};

enum sifp_nav_key_flag {
	NAV_KEY_FLAG_UP = 0,
	NAV_KEY_FLAG_DOWN,
	NAV_KEY_FLAG_CLICK,
};

struct fp_dev_key_t {
	int value;
	u32 flag;
};

struct fp_dev_init_t {
	u8 mode;
	u8 bits;
	u16 delay;
	u32 speed;
	char dev[DEVNAME_LEN];
	u8 nl_id;
	u8 dev_id;
	u16 reserve;
	u32 reg;
	char ta[DEVNAME_LEN];
};

struct fp_dev_debug_t {
	u8 cmd[4];
};

struct fp_dev_kmap_t {
	u16 k[NAV_KEY_MAX - NAV_KEY_START];
};

struct fp_dev_touch_info {
	u8 touch_state;
	u8 area_rate;
	u16 x;
	u16 y;
};

#define SIFP_IOC_MAGIC		's'
#define SIFP_IOC_RESET		_IOW(SIFP_IOC_MAGIC, 10, u8)
#define SIFP_IOC_ENABLE_IRQ	_IO(SIFP_IOC_MAGIC, 11)
#define SIFP_IOC_DISABLE_IRQ	_IO(SIFP_IOC_MAGIC, 12)
#define SIFP_IOC_WAIT_IRQ	_IOR(SIFP_IOC_MAGIC, 13, u8)
#define SIFP_IOC_CLR_IRQ	_IO(SIFP_IOC_MAGIC, 14)
#define SIFP_IOC_KEY_EVENT	_IOW(SIFP_IOC_MAGIC, 15, struct fp_dev_key_t)
#define SIFP_IOC_INIT		_IOR(SIFP_IOC_MAGIC, 16, struct fp_dev_init_t)
#define SIFP_IOC_DEINIT		_IO(SIFP_IOC_MAGIC, 17)
#define SIFP_IOC_IRQ_STATUS	_IOR(SIFP_IOC_MAGIC, 18, u8)
#define SIFP_IOC_DEBUG		_IOR(SIFP_IOC_MAGIC, 19, struct fp_dev_debug_t)
#define SIFP_IOC_SCR_STATUS	_IOR(SIFP_IOC_MAGIC, 20, u8)
#define SIFP_IOC_GET_VER	_IOR(SIFP_IOC_MAGIC, 21, char[10])
#define SIFP_IOC_SET_KMAP	_IOW(SIFP_IOC_MAGIC, 22, u16[7])
#define SIFP_IOC_ACQ_SPI	_IO(SIFP_IOC_MAGIC, 23)
#define SIFP_IOC_RLS_SPI	_IO(SIFP_IOC_MAGIC, 24)
#define SIFP_IOC_PKG_SIZE	_IOR(SIFP_IOC_MAGIC, 25, u8)
#define SIFP_IOC_DBG_LEVEL	_IOWR(SIFP_IOC_MAGIC, 26, u8)
#define SIFP_IOC_WAKELOCK	_IOW(SIFP_IOC_MAGIC, 27, u8)
#define SIFP_IOC_PWDN		_IOW(SIFP_IOC_MAGIC, 28, u8)
#define SIFP_IOC_PROC_NODE	_IOW(SIFP_IOC_MAGIC, 29, char[PROC_VND_ID_LEN])
#define SIFP_IOC_SET_FEATURE	_IOW(SIFP_IOC_MAGIC, 30, u8)
#define SIFP_IOC_GET_TP_TOUCH_INFO _IOR(SIFP_IOC_MAGIC, 31, struct fp_dev_touch_info)

/* -------------------- /proc/fp_id (oplus,fp_common) -------------------- */

static char g_fp_id[FP_ID_MAX_LEN] = "unknown";
static struct proc_dir_entry *g_fp_id_entry;

static ssize_t fp_id_read(struct file *file, char __user *buf,
			  size_t count, loff_t *pos)
{
	return simple_read_from_buffer(buf, count, pos,
				       g_fp_id, strlen(g_fp_id));
}

static ssize_t fp_id_write(struct file *file, const char __user *buf,
			   size_t count, loff_t *pos)
{
	size_t n = min_t(size_t, count, sizeof(g_fp_id) - 1);

	if (!n)
		return 0;
	if (copy_from_user(g_fp_id, buf, n))
		return -EFAULT;
	g_fp_id[n] = '\0';
	return count;
}

static const struct proc_ops fp_id_proc_ops = {
	.proc_read = fp_id_read,
	.proc_write = fp_id_write,
};

static int oplus_fp_common_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *child;
	const char *chip_name = NULL;

	for_each_available_child_of_node(dev->of_node, child) {
		if (!of_property_read_string(child, "chip-name", &chip_name) &&
		    chip_name && chip_name[0]) {
			strscpy(g_fp_id, chip_name, sizeof(g_fp_id));
			of_node_put(child);
			break;
		}
	}

	if (!g_fp_id_entry) {
		g_fp_id_entry = proc_create("fp_id", 0666, NULL, &fp_id_proc_ops);
		if (!g_fp_id_entry)
			return -ENOMEM;
	}

	dev_info(dev, "registered /proc/fp_id = '%s'\n", g_fp_id);
	return 0;
}

static const struct of_device_id oplus_fp_common_of_match[] = {
	{ .compatible = "oplus,fp_common" },
	{ }
};
MODULE_DEVICE_TABLE(of, oplus_fp_common_of_match);

static struct platform_driver oplus_fp_common_driver = {
	.probe = oplus_fp_common_probe,
	.driver = {
		.name = "oplus_fp_common",
		.of_match_table = oplus_fp_common_of_match,
	},
};

/* -------------------- /dev/silead_fp (sil,silead_fp) -------------------- */

struct silead_fp_dev {
	struct device *dev;
	struct miscdevice misc;
	struct gpio_desc *rst_gpio;
	struct gpio_desc *irq_gpio;
	struct regulator *avdd;
	struct input_dev *input;
	struct sock *nl_sk;
	struct work_struct irq_work;
	struct completion irq_done;
	struct wakeup_source *ws;
	struct mutex lock;
	spinlock_t irq_lock;

	int irq;
	bool irq_disabled;
	bool irq_ignore;
	bool irq_requested;
	bool power_on;
	bool scr_off;
	u32 qup_id;
	u32 max_speed_hz;
	u32 nl_pid;
	u8 dbg_level;
	struct fp_dev_kmap_t keymap;
};

static struct silead_fp_dev *g_silfp;

static void silfp_nl_send(struct silead_fp_dev *fp, u8 cmd)
{
	struct sk_buff *skb;
	struct nlmsghdr *nlh;
	u32 pid = READ_ONCE(fp->nl_pid);

	if (!fp->nl_sk || !pid)
		return;

	skb = nlmsg_new(NL_MSG_LEN, GFP_ATOMIC);
	if (!skb)
		return;

	nlh = nlmsg_put(skb, 0, 0, 0, NL_MSG_LEN, 0);
	if (!nlh) {
		kfree_skb(skb);
		return;
	}

	NETLINK_CB(skb).portid = 0;
	NETLINK_CB(skb).dst_group = 0;
	memset(nlmsg_data(nlh), 0, NL_MSG_LEN);
	*(u8 *)nlmsg_data(nlh) = cmd;

	netlink_unicast(fp->nl_sk, skb, pid, MSG_DONTWAIT);
}

static void silfp_nl_recv(struct sk_buff *skb)
{
	struct nlmsghdr *nlh;
	const char *payload;

	if (!g_silfp || skb->len < NLMSG_SPACE(0))
		return;

	nlh = nlmsg_hdr(skb);
	if (nlmsg_len(nlh) < 2)
		return;

	payload = nlmsg_data(nlh);
	if (payload[0] == 'F' && payload[1] == 'P' &&
	    (nlmsg_len(nlh) == 2 || payload[2] == '\0')) {
		WRITE_ONCE(g_silfp->nl_pid, nlh->nlmsg_pid);
		dev_info(g_silfp->dev, "netlink registered pid=%u\n", nlh->nlmsg_pid);
	}
}

static void silfp_irq_disable(struct silead_fp_dev *fp)
{
	unsigned long flags;

	if (!fp->irq_requested)
		return;

	spin_lock_irqsave(&fp->irq_lock, flags);
	if (!fp->irq_disabled) {
		fp->irq_disabled = true;
		disable_irq_nosync(fp->irq);
	}
	spin_unlock_irqrestore(&fp->irq_lock, flags);
}

static void silfp_irq_enable(struct silead_fp_dev *fp)
{
	unsigned long flags;

	if (!fp->irq_requested)
		return;

	spin_lock_irqsave(&fp->irq_lock, flags);
	if (fp->irq_disabled) {
		fp->irq_disabled = false;
		reinit_completion(&fp->irq_done);
		enable_irq(fp->irq);
	}
	spin_unlock_irqrestore(&fp->irq_lock, flags);

	if (fp->irq_gpio && gpiod_get_value_cansleep(fp->irq_gpio) > 0) {
		__pm_wakeup_event(fp->ws, jiffies_to_msecs(2 * HZ));
		schedule_work(&fp->irq_work);
		complete(&fp->irq_done);
	}
}

static irqreturn_t silfp_irq_handler(int irq, void *dev_id)
{
	struct silead_fp_dev *fp = dev_id;

	if (READ_ONCE(fp->irq_ignore))
		return IRQ_HANDLED;

	__pm_wakeup_event(fp->ws, jiffies_to_msecs(2 * HZ));
	schedule_work(&fp->irq_work);
	complete(&fp->irq_done);
	return IRQ_HANDLED;
}

static void silfp_irq_work_fn(struct work_struct *work)
{
	struct silead_fp_dev *fp = container_of(work, struct silead_fp_dev, irq_work);

	silfp_nl_send(fp, SIFP_NETLINK_IRQ);
}

static void silfp_power_on(struct silead_fp_dev *fp)
{
	int ret;

	if (fp->power_on)
		return;

	if (fp->avdd) {
		regulator_set_voltage(fp->avdd, AVDD_MIN_UV, AVDD_MAX_UV);
		regulator_set_load(fp->avdd, AVDD_LOAD_UA);
		ret = regulator_enable(fp->avdd);
		if (ret) {
			dev_err(fp->dev, "failed to enable avdd: %d\n", ret);
			return;
		}
	}
	fp->power_on = true;
}

static void silfp_power_off(struct silead_fp_dev *fp)
{
	if (!fp->power_on)
		return;

	if (fp->avdd) {
		regulator_disable(fp->avdd);
		regulator_set_load(fp->avdd, 0);
	}
	fp->power_on = false;
}

static void silfp_hw_reset(struct silead_fp_dev *fp, u8 delay_ms)
{
	unsigned int ms = delay_ms ? delay_ms : RESET_TIME;

	if (!fp->rst_gpio)
		return;

	gpiod_set_value_cansleep(fp->rst_gpio, 0);
	msleep(ms);
	gpiod_set_value_cansleep(fp->rst_gpio, 1);
	msleep(ms);
}

static void silfp_report_key(struct silead_fp_dev *fp, struct fp_dev_key_t *k)
{
	u16 code;

	if (!fp->input || k->value <= NAV_KEY_UNKNOWN || k->value >= NAV_KEY_MAX)
		return;

	if (k->value == NAV_KEY_CLICK_DOWN) {
		k->value = NAV_KEY_CLICK;
		k->flag = NAV_KEY_FLAG_DOWN;
	} else if (k->value == NAV_KEY_CLICK_UP) {
		k->value = NAV_KEY_CLICK;
		k->flag = NAV_KEY_FLAG_UP;
	}

	code = fp->keymap.k[k->value - NAV_KEY_START];
	if (!code || code == KEY_RESERVED)
		return;

	if (k->flag == NAV_KEY_FLAG_CLICK) {
		input_report_key(fp->input, code, 1);
		input_sync(fp->input);
		input_report_key(fp->input, code, 0);
		input_sync(fp->input);
	} else {
		input_report_key(fp->input, code, !!k->flag);
		input_sync(fp->input);
	}
}

static long silfp_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct silead_fp_dev *fp = filp->private_data;
	int ret = 0;

	if (_IOC_TYPE(cmd) != SIFP_IOC_MAGIC)
		return -ENOTTY;

	mutex_lock(&fp->lock);

	switch (cmd) {
	case SIFP_IOC_INIT: {
		struct fp_dev_init_t info = {
			.mode = 0,
			.bits = 8,
			.delay = 100,
			.speed = fp->max_speed_hz ? fp->max_speed_hz : 4800000,
			.dev = "/dev/spidev0.0",
			.nl_id = SIFP_NETLINK_ROUTE,
			.dev_id = (u8)fp->qup_id,
			.reserve = PKG_SIZE << 12,
			.ta = "sileadta",
		};

		silfp_power_on(fp);
		if (fp->rst_gpio)
			gpiod_set_value_cansleep(fp->rst_gpio, 1);
		if (copy_to_user((void __user *)arg, &info, sizeof(info)))
			ret = -EFAULT;
		break;
	}

	case SIFP_IOC_DEINIT:
		silfp_irq_disable(fp);
		silfp_power_off(fp);
		silfp_nl_send(fp, SIFP_NETLINK_DISCONNECT);
		break;

	case SIFP_IOC_RESET: {
		u8 delay = RESET_TIME;

		if (arg && copy_from_user(&delay, (void __user *)arg, sizeof(delay))) {
			ret = -EFAULT;
			break;
		}
		if (!fp->power_on) {
			silfp_power_on(fp);
			msleep(5);
		}
		WRITE_ONCE(fp->irq_ignore, true);
		silfp_hw_reset(fp, delay);
		WRITE_ONCE(fp->irq_ignore, false);
		break;
	}

	case SIFP_IOC_ENABLE_IRQ:
		silfp_irq_enable(fp);
		break;

	case SIFP_IOC_DISABLE_IRQ:
		silfp_irq_disable(fp);
		break;

	case SIFP_IOC_CLR_IRQ:
		reinit_completion(&fp->irq_done);
		break;

	case SIFP_IOC_WAIT_IRQ: {
		u8 triggered;

		mutex_unlock(&fp->lock);
		triggered = wait_for_completion_interruptible(&fp->irq_done) == 0 ? 1 : 0;
		return put_user(triggered, (u8 __user *)arg);
	}

	case SIFP_IOC_IRQ_STATUS: {
		u8 st = fp->irq_gpio ? (u8)(gpiod_get_value_cansleep(fp->irq_gpio) > 0) : 0;

		ret = put_user(st, (u8 __user *)arg);
		break;
	}

	case SIFP_IOC_KEY_EVENT: {
		struct fp_dev_key_t key;

		if (copy_from_user(&key, (void __user *)arg, sizeof(key)))
			ret = -EFAULT;
		else
			silfp_report_key(fp, &key);
		break;
	}

	case SIFP_IOC_SCR_STATUS:
		if (arg)
			ret = put_user((u8)(!fp->scr_off), (u8 __user *)arg);
		else
			silfp_nl_send(fp, fp->scr_off ? SIFP_NETLINK_SCR_OFF : SIFP_NETLINK_SCR_ON);
		break;

	case SIFP_IOC_GET_VER:
		if (copy_to_user((void __user *)arg, FP_DEV_VERSION, sizeof(FP_DEV_VERSION)))
			ret = -EFAULT;
		break;

	case SIFP_IOC_SET_KMAP:
		if (!arg || copy_from_user(&fp->keymap, (void __user *)arg, sizeof(fp->keymap))) {
			ret = -EFAULT;
		} else if (fp->input) {
			int i;

			for (i = 0; i < ARRAY_SIZE(fp->keymap.k); i++)
				if (fp->keymap.k[i] && fp->keymap.k[i] != KEY_RESERVED)
					__set_bit(fp->keymap.k[i], fp->input->keybit);
		}
		break;

	case SIFP_IOC_ACQ_SPI:
	case SIFP_IOC_RLS_SPI:
		/* QSEE v4+ manages SPI clocks and TZ ownership directly */
		ret = 0;
		break;

	case SIFP_IOC_PKG_SIZE:
		if (arg)
			ret = put_user((u8)PKG_SIZE, (u8 __user *)arg);
		break;

	case SIFP_IOC_DBG_LEVEL:
		if (arg) {
			u8 lvl = 0;

			if (copy_from_user(&lvl, (void __user *)arg, sizeof(lvl))) {
				ret = -EFAULT;
			} else {
				ret = put_user(fp->dbg_level, (u8 __user *)arg);
				fp->dbg_level = lvl;
			}
		}
		break;

	case SIFP_IOC_WAKELOCK:
		if (arg) {
			u8 lock = 0;

			if (copy_from_user(&lock, (void __user *)arg, sizeof(lock)))
				ret = -EFAULT;
			else if (lock)
				__pm_wakeup_event(fp->ws, jiffies_to_msecs(10 * HZ));
			else
				__pm_relax(fp->ws);
		}
		break;

	case SIFP_IOC_PWDN: {
		u8 mode = SIFP_PWDN_NONE;

		if (arg && copy_from_user(&mode, (void __user *)arg, sizeof(mode))) {
			ret = -EFAULT;
			break;
		}
		silfp_irq_disable(fp);
		if (fp->rst_gpio)
			gpiod_set_value_cansleep(fp->rst_gpio, 0);
		if (mode == SIFP_PWDN_POWEROFF) {
			silfp_power_off(fp);
		} else if (mode == SIFP_PWDN_FLASH) {
			silfp_power_off(fp);
			msleep(200);
			silfp_power_on(fp);
		}
		break;
	}

	case SIFP_IOC_SET_FEATURE:
	case SIFP_IOC_PROC_NODE:
		ret = 0;
		break;

	case SIFP_IOC_GET_TP_TOUCH_INFO: {
		struct fp_dev_touch_info ti = { };

		if (copy_to_user((void __user *)arg, &ti, sizeof(ti)))
			ret = -EFAULT;
		break;
	}

	default:
		ret = -ENOTTY;
		break;
	}

	mutex_unlock(&fp->lock);
	return ret;
}

#ifdef CONFIG_COMPAT
static long silfp_compat_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	return silfp_ioctl(filp, cmd, (unsigned long)compat_ptr(arg));
}
#endif

static int silfp_open(struct inode *inode, struct file *filp)
{
	if (!g_silfp)
		return -ENODEV;
	filp->private_data = g_silfp;
	return nonseekable_open(inode, filp);
}

static const struct file_operations silfp_fops = {
	.owner = THIS_MODULE,
	.open = silfp_open,
	.unlocked_ioctl = silfp_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = silfp_compat_ioctl,
#endif
};

static int silead_fp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct silead_fp_dev *fp;
	struct netlink_kernel_cfg nl_cfg = {
		.input = silfp_nl_recv,
	};
	int ret;

	fp = devm_kzalloc(dev, sizeof(*fp), GFP_KERNEL);
	if (!fp)
		return -ENOMEM;

	fp->dev = dev;
	mutex_init(&fp->lock);
	spin_lock_init(&fp->irq_lock);
	init_completion(&fp->irq_done);
	INIT_WORK(&fp->irq_work, silfp_irq_work_fn);

	of_property_read_u32(dev->of_node, "qcom,qup-id", &fp->qup_id);
	of_property_read_u32(dev->of_node, "spi-max-frequency", &fp->max_speed_hz);

	fp->avdd = devm_regulator_get_optional(dev, "avdd");
	if (IS_ERR(fp->avdd)) {
		if (PTR_ERR(fp->avdd) == -EPROBE_DEFER)
			return -EPROBE_DEFER;
		fp->avdd = NULL;
	}

	fp->rst_gpio = devm_gpiod_get_optional(dev, "rst", GPIOD_OUT_HIGH);
	if (IS_ERR(fp->rst_gpio))
		return dev_err_probe(dev, PTR_ERR(fp->rst_gpio), "failed to get rst gpio\n");

	fp->irq_gpio = devm_gpiod_get_optional(dev, "irq", GPIOD_IN);
	if (IS_ERR(fp->irq_gpio))
		return dev_err_probe(dev, PTR_ERR(fp->irq_gpio), "failed to get irq gpio\n");

	fp->ws = wakeup_source_register(dev, "silead_fp_ws");
	if (!fp->ws)
		return -ENOMEM;

	fp->input = devm_input_allocate_device(dev);
	if (!fp->input) {
		wakeup_source_unregister(fp->ws);
		return -ENOMEM;
	}
	fp->input->name = "fp-keys";
	__set_bit(EV_KEY, fp->input->evbit);
	__set_bit(KEY_HOME, fp->input->keybit);
	__set_bit(KEY_HOMEPAGE, fp->input->keybit);
	__set_bit(KEY_MENU, fp->input->keybit);
	__set_bit(KEY_BACK, fp->input->keybit);
	__set_bit(KEY_CAMERA, fp->input->keybit);
	ret = input_register_device(fp->input);
	if (ret) {
		wakeup_source_unregister(fp->ws);
		return ret;
	}

	if (fp->irq_gpio) {
		fp->irq = gpiod_to_irq(fp->irq_gpio);
		if (fp->irq > 0) {
			fp->irq_disabled = true;
			ret = devm_request_irq(dev, fp->irq, silfp_irq_handler,
					       IRQF_TRIGGER_RISING | IRQF_NO_AUTOEN,
					       "silead_fp", fp);
			if (ret) {
				dev_warn(dev, "request_irq(%d) failed: %d\n", fp->irq, ret);
			} else {
				fp->irq_requested = true;
				enable_irq_wake(fp->irq);
			}
		}
	}

	fp->nl_sk = netlink_kernel_create(&init_net, SIFP_NETLINK_ROUTE, &nl_cfg);
	if (!fp->nl_sk)
		dev_warn(dev, "failed to create netlink socket %d\n", SIFP_NETLINK_ROUTE);

	fp->misc.minor = MISC_DYNAMIC_MINOR;
	fp->misc.name = "silead_fp";
	fp->misc.fops = &silfp_fops;
	fp->misc.mode = 0666;
	ret = misc_register(&fp->misc);
	if (ret) {
		if (fp->nl_sk)
			netlink_kernel_release(fp->nl_sk);
		wakeup_source_unregister(fp->ws);
		return ret;
	}

	g_silfp = fp;
	platform_set_drvdata(pdev, fp);
	dev_info(dev, "registered /dev/silead_fp (qup=%u speed=%u irq=%d)\n",
		 fp->qup_id, fp->max_speed_hz, fp->irq);
	return 0;
}

static void silead_fp_remove(struct platform_device *pdev)
{
	struct silead_fp_dev *fp = platform_get_drvdata(pdev);

	g_silfp = NULL;
	misc_deregister(&fp->misc);
	cancel_work_sync(&fp->irq_work);
	if (fp->nl_sk)
		netlink_kernel_release(fp->nl_sk);
	silfp_power_off(fp);
	wakeup_source_unregister(fp->ws);
}

static const struct of_device_id silead_fp_of_match[] = {
	{ .compatible = "sil,silead_fp" },
	{ }
};
MODULE_DEVICE_TABLE(of, silead_fp_of_match);

static struct platform_driver silead_fp_driver = {
	.probe = silead_fp_probe,
	.remove = silead_fp_remove,
	.driver = {
		.name = "silead_fp",
		.of_match_table = silead_fp_of_match,
	},
};

static int __init oplus_silead_fp_init(void)
{
	int ret;

	ret = platform_driver_register(&oplus_fp_common_driver);
	if (ret)
		return ret;

	ret = platform_driver_register(&silead_fp_driver);
	if (ret) {
		platform_driver_unregister(&oplus_fp_common_driver);
		return ret;
	}

	return 0;
}

static void __exit oplus_silead_fp_exit(void)
{
	platform_driver_unregister(&silead_fp_driver);
	platform_driver_unregister(&oplus_fp_common_driver);
	if (g_fp_id_entry) {
		proc_remove(g_fp_id_entry);
		g_fp_id_entry = NULL;
	}
}

module_init(oplus_silead_fp_init);
module_exit(oplus_silead_fp_exit);

MODULE_DESCRIPTION("OPLUS FP Common and Silead Side Fingerprint Driver");
MODULE_LICENSE("GPL");
