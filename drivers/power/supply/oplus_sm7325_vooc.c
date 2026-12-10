// SPDX-License-Identifier: GPL-2.0-only
/*
 * OPLUS SM7325 (OPPO K9s / realme Q3s) 30W VOOC 4.0 ASIC driver
 * Supports RT5125 (I2C 0x0e) and RK826 (I2C 0x0a) with hardware ASIC ID
 * auto-detection via PM8350C GPIO7, dual-stage USB/VOOC D+/D- mux
 * (chargerid_switch GPIO62 + switch1 GPIO2), and the stock 7-bit 2-wire
 * VOOC protocol.
 */

#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/power_supply.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/pm_wakeup.h>
#include <linux/sched/clock.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/stdarg.h>
#include <linux/workqueue.h>

#include "oplus_sm7325_vooc.h"

/* Stock VOOC 7-bit MCU -> AP command codes (oplus_vooc.c) */
#define VOOC_NOTIFY_FAST_PRESENT		0x52
#define VOOC_NOTIFY_LOW_TEMP_FULL		0x53
#define VOOC_NOTIFY_FAST_ABSENT			0x54
#define VOOC_NOTIFY_DATA_UNKNOWN		0x55
#define VOOC_NOTIFY_ALLOW_READING_IIC		0x58
#define VOOC_NOTIFY_BAD_CONNECTED		0x59
#define VOOC_NOTIFY_NORMAL_TEMP_FULL		0x5a
#define VOOC_NOTIFY_ADAPTER_FW_UPDATE		0x5b
#define VOOC_NOTIFY_TEMP_OVER			0x5c
#define VOOC_NOTIFY_BTB_TEMP_OVER		0x5d
#define VOOC_NOTIFY_ADAPTER_MODEL_FACTORY	0x5e

/* Stock CHARGER_SUBTYPE_FASTCHG_VOOC = 1 */
#define OPLUS_SUBTYPE_FASTCHG_VOOC		1

/* RK826 16-bit little-endian I2C register addresses */
#define RK826_REG_SYS0				0x52C0
#define RK826_REG_STATE				0x52C4
#define RK826_REG_HOST				0x52C8
#define RK826_REG_SLAVE				0x52CC

/* RT5125 8-bit I2C register addresses */
#define RT5125_REG_VBAT				0x00
#define RT5125_REG_IBAT				0x02
#define RT5125_REG_TEMP				0x06
#define RT5125_REG_SOC				0x08

/* Safe operating window matching K9s option_charge.dtsi */
#define VOOC_LOW_TEMP_DECIC			0	/* 0.0 C */
#define VOOC_HIGH_TEMP_DECIC			430	/* 43.0 C entry */
#define VOOC_OVER_TEMP_DECIC			440	/* 44.0 C exit */
#define VOOC_LOW_SOC				1
#define VOOC_HIGH_SOC				90
#define VOOC_MIN_VBAT_MV			3350
#define VOOC_MAX_VBAT_MV			4420

#define VOOC_HANDSHAKE_TIMEOUT_MS		15000
#define VOOC_WATCHDOG_TIMEOUT_MS		25000
#define VOOC_MAX_HANDSHAKE_ATTEMPTS		2

#define VOOC_TRACE_LINES			24
#define VOOC_TRACE_LEN				96

enum vooc_asic_type {
	VOOC_ASIC_UNKNOWN = 0,
	VOOC_ASIC_RT5125,
	VOOC_ASIC_RK826,
};

struct oplus_sm7325_vooc {
	struct device *dev;
	struct i2c_client *i2c;
	enum vooc_asic_type asic;

	struct pinctrl *pinctrl;
	struct pinctrl_state *pin_reset_active;
	struct pinctrl_state *pin_reset_sleep;
	struct pinctrl_state *pin_clock_active;
	struct pinctrl_state *pin_clock_sleep;
	struct pinctrl_state *pin_data_active;
	struct pinctrl_state *pin_data_sleep;
	struct pinctrl_state *pin_asic_id_active;
	struct pinctrl_state *pin_asic_id_sleep;

	struct gpio_desc *chargerid_switch_gpio;
	struct gpio_desc *switch1_gpio;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *clock_gpio;
	struct gpio_desc *data_gpio;
	struct gpio_desc *asic_id_gpio;
	int data_irq;
	bool irq_enabled;
	atomic_t irq_count;

	struct mutex lock;
	struct wakeup_source *ws;

	struct delayed_work detect_work;
	struct delayed_work fastchg_work;
	struct delayed_work watchdog_work;

	/* Charger state written from qcom_battmgr notification */
	spinlock_t chg_lock;
	bool chg_online;
	unsigned int chg_adapter_type;
	int handshake_attempts;

	/* Probe diagnostics */
	int asic_id_pd;
	int asic_id_pu;
	int probe_i2c_ret;
	u8 probe_i2c_buf[4];

	/* Active VOOC session state */
	bool mcu_awake;
	bool chargerid_vooc;
	bool switch_vooc;
	bool normal_chg_disabled;
	bool wait_adapter_model;
	bool fastchg_started;
	bool fastchg_ing;
	u32 fast_chg_type;
	u32 raw_adapter_id;
	int pre_ret_info;
	int overtemp_cnt;

	/* Latest telemetry read back from ASIC */
	int asic_vbat_mv;
	int asic_ibat_ua;
	struct proc_dir_entry *rk826_curr_proc;

	/* Compact trace ring buffer for sysfs diagnostics */
	spinlock_t trace_lock;
	unsigned int trace_head;
	char trace_buf[VOOC_TRACE_LINES][VOOC_TRACE_LEN];
};

static DEFINE_MUTEX(g_vooc_bridge_lock);
static struct oplus_sm7325_vooc *g_vooc;
static const struct oplus_vooc_battmgr_ops *g_battmgr_ops;
static void *g_battmgr_priv;

static void vooc_trace(struct oplus_sm7325_vooc *vooc, const char *fmt, ...)
{
	unsigned long flags;
	u64 ts_ms = local_clock() / 1000000ULL;
	char line[VOOC_TRACE_LEN];
	va_list args;
	int n;

	n = scnprintf(line, sizeof(line), "[%llu.%03llu] ",
		      ts_ms / 1000ULL, ts_ms % 1000ULL);
	va_start(args, fmt);
	vscnprintf(line + n, sizeof(line) - n, fmt, args);
	va_end(args);

	spin_lock_irqsave(&vooc->trace_lock, flags);
	strscpy(vooc->trace_buf[vooc->trace_head % VOOC_TRACE_LINES],
		line, VOOC_TRACE_LEN);
	vooc->trace_head++;
	spin_unlock_irqrestore(&vooc->trace_lock, flags);
}

static bool vooc_is_wall_adapter(unsigned int adapter_type)
{
	switch (adapter_type) {
	case POWER_SUPPLY_USB_TYPE_DCP:
	case POWER_SUPPLY_USB_TYPE_ACA:
	case POWER_SUPPLY_USB_TYPE_C:
	case 9: /* APPLE_BRICK_ID */
	case 0x80 ... 0x82: /* HVDCP / HVDCP_3 / HVDCP_3P5 */
		return true;
	default:
		/* Never switch D+/D- on PC USB SDP (1) or CDP (2) or PD */
		return false;
	}
}

static int vooc_get_batt_info(struct oplus_vooc_batt_info *info)
{
	const struct oplus_vooc_battmgr_ops *ops;
	void *priv;

	mutex_lock(&g_vooc_bridge_lock);
	ops = g_battmgr_ops;
	priv = g_battmgr_priv;
	mutex_unlock(&g_vooc_bridge_lock);

	if (!ops || !ops->get_batt_info)
		return -ENODEV;
	return ops->get_batt_info(priv, info);
}

static void vooc_set_pmic_charge_enable(bool enable)
{
	const struct oplus_vooc_battmgr_ops *ops;
	void *priv;

	mutex_lock(&g_vooc_bridge_lock);
	ops = g_battmgr_ops;
	priv = g_battmgr_priv;
	mutex_unlock(&g_vooc_bridge_lock);

	if (ops && ops->set_charge_enable)
		ops->set_charge_enable(priv, enable);
}

static void vooc_set_pmic_icl(u32 ua)
{
	const struct oplus_vooc_battmgr_ops *ops;
	void *priv;

	mutex_lock(&g_vooc_bridge_lock);
	ops = g_battmgr_ops;
	priv = g_battmgr_priv;
	mutex_unlock(&g_vooc_bridge_lock);

	if (ops && ops->set_input_current_limit)
		ops->set_input_current_limit(priv, ua);
}

static void vooc_notify_battmgr_changed(void)
{
	const struct oplus_vooc_battmgr_ops *ops;
	void *priv;

	mutex_lock(&g_vooc_bridge_lock);
	ops = g_battmgr_ops;
	priv = g_battmgr_priv;
	mutex_unlock(&g_vooc_bridge_lock);

	if (ops && ops->notify_changed)
		ops->notify_changed(priv);
}

/* ---------------- I2C helpers (RT5125 8-bit / RK826 16-bit LE) ---------------- */

static int rt5125_i2c_read(struct i2c_client *client, u8 reg, u8 *buf, int len)
{
	struct i2c_msg msgs[2] = {
		{ .addr = client->addr, .flags = 0, .len = 1, .buf = &reg },
		{ .addr = client->addr, .flags = I2C_M_RD, .len = len, .buf = buf },
	};
	int retry, ret = -EIO;

	for (retry = 0; retry < 3; retry++) {
		ret = i2c_transfer(client->adapter, msgs, 2);
		if (ret == 2)
			return 0;
		usleep_range(5000, 6000);
	}
	return ret < 0 ? ret : -EIO;
}

static int rt5125_i2c_write(struct i2c_client *client, u8 reg, const u8 *buf, int len)
{
	u8 tx[16];
	struct i2c_msg msg = {
		.addr = client->addr,
		.flags = 0,
		.len = 1 + len,
		.buf = tx,
	};
	int retry, ret = -EIO;

	if (len > (int)sizeof(tx) - 1)
		return -EINVAL;
	tx[0] = reg;
	memcpy(tx + 1, buf, len);

	for (retry = 0; retry < 3; retry++) {
		ret = i2c_transfer(client->adapter, &msg, 1);
		if (ret == 1)
			return 0;
		usleep_range(5000, 6000);
	}
	return ret < 0 ? ret : -EIO;
}

static int rk826_i2c_read(struct i2c_client *client, u16 reg, u8 *buf, int len)
{
	u8 addr[2] = { reg & 0xff, (reg >> 8) & 0xff };
	struct i2c_msg msgs[2] = {
		{ .addr = client->addr, .flags = 0, .len = 2, .buf = addr },
		{ .addr = client->addr, .flags = I2C_M_RD, .len = len, .buf = buf },
	};
	int retry, ret = -EIO;

	for (retry = 0; retry < 3; retry++) {
		ret = i2c_transfer(client->adapter, msgs, 2);
		if (ret == 2)
			return 0;
		usleep_range(5000, 6000);
	}
	return ret < 0 ? ret : -EIO;
}

static int rk826_i2c_write(struct i2c_client *client, u16 reg, const u8 *buf, int len)
{
	u8 tx[16];
	struct i2c_msg msg = {
		.addr = client->addr,
		.flags = 0,
		.len = 2 + len,
		.buf = tx,
	};
	int retry, ret = -EIO;

	if (len > (int)sizeof(tx) - 2)
		return -EINVAL;
	tx[0] = reg & 0xff;
	tx[1] = (reg >> 8) & 0xff;
	memcpy(tx + 2, buf, len);

	for (retry = 0; retry < 3; retry++) {
		ret = i2c_transfer(client->adapter, &msg, 1);
		if (ret == 1)
			return 0;
		usleep_range(5000, 6000);
	}
	return ret < 0 ? ret : -EIO;
}

static void vooc_asic_sync_telemetry(struct oplus_sm7325_vooc *vooc,
				     int temp_decic, int soc)
{
	u8 buf[4];
	int ret;

	if (!vooc->i2c || !vooc->mcu_awake)
		return;

	if (vooc->asic == VOOC_ASIC_RT5125) {
		ret = rt5125_i2c_read(vooc->i2c, RT5125_REG_VBAT, buf, 2);
		if (!ret)
			vooc->asic_vbat_mv = buf[0] | (buf[1] << 8);
		ret = rt5125_i2c_read(vooc->i2c, RT5125_REG_IBAT, buf, 4);
		if (!ret)
			vooc->asic_ibat_ua = (s32)(buf[0] | (buf[1] << 8) |
						   (buf[2] << 16) | (buf[3] << 24));

		buf[0] = temp_decic & 0xff;
		buf[1] = (temp_decic >> 8) & 0xff;
		ret = rt5125_i2c_write(vooc->i2c, RT5125_REG_TEMP, buf, 2);
		if (ret)
			dev_warn(vooc->dev, "rt5125 write temp failed: %d\n", ret);

		buf[0] = soc & 0xff;
		buf[1] = (soc >> 8) & 0xff;
		ret = rt5125_i2c_write(vooc->i2c, RT5125_REG_SOC, buf, 2);
		if (ret)
			dev_warn(vooc->dev, "rt5125 write soc failed: %d\n", ret);
	} else if (vooc->asic == VOOC_ASIC_RK826) {
		ret = rk826_i2c_read(vooc->i2c, RK826_REG_SYS0, buf, 4);
		if (!ret)
			vooc->asic_vbat_mv = buf[2] | (buf[3] << 8);
		ret = rk826_i2c_read(vooc->i2c, RK826_REG_HOST, buf, 4);
		if (!ret)
			vooc->asic_ibat_ua = (s32)(buf[0] | (buf[1] << 8) |
						   (buf[2] << 16) | (buf[3] << 24));

		buf[0] = temp_decic & 0xff;
		buf[1] = (temp_decic >> 8) & 0xff;
		buf[2] = soc & 0xff;
		buf[3] = (soc >> 8) & 0xff;
		ret = rk826_i2c_write(vooc->i2c, RK826_REG_STATE, buf, 4);
		if (ret)
			dev_warn(vooc->dev, "rk826 write state failed: %d\n", ret);
	}
}

/* ---------------- Stock GPIO & 2-wire bit-bang primitives ---------------- */

static void vooc_set_chargerid_switch(struct oplus_sm7325_vooc *vooc, bool enable)
{
	if (IS_ERR_OR_NULL(vooc->chargerid_switch_gpio))
		return;
	gpiod_direction_output(vooc->chargerid_switch_gpio, enable ? 1 : 0);
	vooc->chargerid_vooc = enable;
}

static void vooc_set_clock_active(struct oplus_sm7325_vooc *vooc)
{
	if (!IS_ERR_OR_NULL(vooc->pin_clock_sleep))
		pinctrl_select_state(vooc->pinctrl, vooc->pin_clock_sleep);
	gpiod_direction_output(vooc->clock_gpio, 0);
}

static void vooc_set_clock_sleep(struct oplus_sm7325_vooc *vooc)
{
	if (!IS_ERR_OR_NULL(vooc->pin_clock_active))
		pinctrl_select_state(vooc->pinctrl, vooc->pin_clock_active);
	gpiod_direction_output(vooc->clock_gpio, 1);
}

static void vooc_set_data_active(struct oplus_sm7325_vooc *vooc)
{
	gpiod_direction_input(vooc->data_gpio);
	if (!IS_ERR_OR_NULL(vooc->pin_data_active))
		pinctrl_select_state(vooc->pinctrl, vooc->pin_data_active);
}

static void vooc_set_data_sleep(struct oplus_sm7325_vooc *vooc)
{
	if (!IS_ERR_OR_NULL(vooc->pin_data_sleep))
		pinctrl_select_state(vooc->pinctrl, vooc->pin_data_sleep);
	gpiod_direction_output(vooc->data_gpio, 0);
}

static void vooc_set_switch_mode(struct oplus_sm7325_vooc *vooc, bool vooc_mode)
{
	if (vooc_mode) {
		int retry = 10;

		while (retry-- > 0) {
			if (gpiod_get_value_cansleep(vooc->reset_gpio) == 1) {
				gpiod_direction_output(vooc->switch1_gpio, 1);
				vooc->switch_vooc = true;
				return;
			}
			usleep_range(5000, 5500);
		}
		dev_warn(vooc->dev, "refusing VOOC switch while reset_gpio is low\n");
		vooc_trace(vooc, "warn: switch1 blocked (reset=0)");
	} else {
		gpiod_direction_output(vooc->switch1_gpio, 0);
		vooc->switch_vooc = false;
	}
}

static void vooc_reset_mcu_active(struct oplus_sm7325_vooc *vooc)
{
	/* Match stock opchg_set_reset_active_force for RT5125/RK826: active=1 */
	gpiod_direction_output(vooc->switch1_gpio, 0);
	vooc->switch_vooc = false;
	gpiod_direction_output(vooc->reset_gpio, 1);
	if (!IS_ERR_OR_NULL(vooc->pin_reset_active))
		pinctrl_select_state(vooc->pinctrl, vooc->pin_reset_active);
	gpiod_set_value_cansleep(vooc->reset_gpio, 1);
	usleep_range(10000, 10500);
	gpiod_set_value_cansleep(vooc->reset_gpio, 0);
	usleep_range(10000, 10500);
	gpiod_set_value_cansleep(vooc->reset_gpio, 1);
	usleep_range(5000, 5500);
	vooc->mcu_awake = true;
}

static void vooc_reset_mcu_sleep(struct oplus_sm7325_vooc *vooc)
{
	/* Match stock opchg_set_reset_sleep: switch1=0, pulse reset 0->1->0 */
	gpiod_direction_output(vooc->switch1_gpio, 0);
	vooc->switch_vooc = false;
	gpiod_direction_output(vooc->reset_gpio, 0);
	usleep_range(10000, 10500);
	if (!IS_ERR_OR_NULL(vooc->pin_reset_active))
		pinctrl_select_state(vooc->pinctrl, vooc->pin_reset_active);
	gpiod_set_value_cansleep(vooc->reset_gpio, 1);
	usleep_range(10000, 10500);
	gpiod_direction_output(vooc->reset_gpio, 0);
	if (!IS_ERR_OR_NULL(vooc->pin_reset_sleep))
		pinctrl_select_state(vooc->pinctrl, vooc->pin_reset_sleep);
	usleep_range(1000, 1500);
	vooc->mcu_awake = false;
}

static void vooc_irq_enable_locked(struct oplus_sm7325_vooc *vooc)
{
	vooc_set_data_active(vooc);
	if (!vooc->irq_enabled) {
		enable_irq(vooc->data_irq);
		vooc->irq_enabled = true;
	}
}

static void vooc_irq_disable_locked(struct oplus_sm7325_vooc *vooc)
{
	if (vooc->irq_enabled) {
		disable_irq_nosync(vooc->data_irq);
		vooc->irq_enabled = false;
	}
}

static int vooc_read_7bits(struct oplus_sm7325_vooc *vooc)
{
	int i, data = 0;

	for (i = 0; i < 7; i++) {
		int bit;

		vooc_set_clock_active(vooc);
		usleep_range(1000, 1100);
		vooc_set_clock_sleep(vooc);
		usleep_range(19000, 19500);
		bit = gpiod_get_value_cansleep(vooc->data_gpio) ? 1 : 0;
		data |= bit << (6 - i);
	}
	return data;
}

static void vooc_reply_7bits(struct oplus_sm7325_vooc *vooc, int ret_info)
{
	int i;

	msleep(2);
	vooc_set_data_sleep(vooc);

	/* 6 bits of ret_info (MSB first) + 1 bit device_type (0 for platform gauge) */
	for (i = 1; i < 7; i++) {
		int bit = (ret_info >> (7 - i - 1)) & 0x01;

		gpiod_set_value_cansleep(vooc->data_gpio, bit);
		vooc_set_clock_active(vooc);
		usleep_range(1000, 1100);
		vooc_set_clock_sleep(vooc);
		usleep_range(19000, 19500);
	}
	gpiod_set_value_cansleep(vooc->data_gpio, 0); /* device_type = 0 */
	vooc_set_clock_active(vooc);
	usleep_range(1000, 1100);
	vooc_set_clock_sleep(vooc);
	usleep_range(19000, 19500);
}

static void vooc_finish_bus_cycle(struct oplus_sm7325_vooc *vooc)
{
	vooc_set_data_active(vooc);
	vooc_set_clock_active(vooc);
	usleep_range(10000, 10500);
	vooc_set_clock_sleep(vooc);
	usleep_range(25000, 25500);
}

/* ---------------- Current curve & session lifecycle ---------------- */

static int vooc_select_current_code(struct oplus_sm7325_vooc *vooc,
				    const struct oplus_vooc_batt_info *info)
{
	bool is_rk826 = (vooc->asic == VOOC_ASIC_RK826);
	int normal_cur = is_rk826 ? 0x0c : 0x0b; /* 6.0A (30W) */
	int high0_cur  = is_rk826 ? 0x09 : 0x07; /* 4.0A */
	int high1_cur  = is_rk826 ? 0x07 : 0x05; /* 3.0A */
	int high2_cur  = is_rk826 ? 0x05 : 0x04; /* 2.0A */
	int cool_cur   = 0x05;                   /* 3.0A */
	int ret;

	if (info->temp_decic >= VOOC_OVER_TEMP_DECIC ||
	    info->temp_decic < VOOC_LOW_TEMP_DECIC) {
		if (++vooc->overtemp_cnt >= 2)
			return 0; /* Request exit */
		return high2_cur;
	}
	vooc->overtemp_cnt = 0;

	if (info->temp_decic > 435)
		ret = high2_cur;
	else if (info->temp_decic > (is_rk826 ? 430 : 425))
		ret = high1_cur;
	else if (info->temp_decic > (is_rk826 ? 425 : 410))
		ret = high0_cur;
	else if (info->temp_decic < 160)
		ret = cool_cur;
	else
		ret = normal_cur;

	/* SOC tapering matching stock oplus_vooc.c lines 2007-2027 */
	if (info->soc > 85)
		ret = min(ret, high1_cur);
	else if (info->soc > 75)
		ret = min(ret, high0_cur);

	/* Respect ColorOS thermal_level throttling */
	if (info->thermal_level >= 3)
		ret = min(ret, high2_cur);
	else if (info->thermal_level == 2)
		ret = min(ret, high1_cur);
	else if (info->thermal_level == 1)
		ret = min(ret, high0_cur);

	if (vooc->pre_ret_info > 0 && info->soc > 75)
		ret = min(ret, vooc->pre_ret_info);
	vooc->pre_ret_info = ret;

	return ret;
}

static void vooc_exit_session_locked(struct oplus_sm7325_vooc *vooc,
				     const char *reason)
{
	bool was_active = vooc->fastchg_started || vooc->fastchg_ing ||
			  vooc->switch_vooc || vooc->chargerid_vooc ||
			  vooc->mcu_awake;

	cancel_delayed_work(&vooc->watchdog_work);
	vooc_irq_disable_locked(vooc);
	vooc_set_switch_mode(vooc, false);
	vooc_set_chargerid_switch(vooc, false);
	if (vooc->mcu_awake)
		vooc_reset_mcu_sleep(vooc);

	WRITE_ONCE(vooc->fastchg_started, false);
	WRITE_ONCE(vooc->fastchg_ing, false);
	WRITE_ONCE(vooc->fast_chg_type, 0);
	vooc->raw_adapter_id = 0;
	vooc->wait_adapter_model = false;
	vooc->pre_ret_info = 0;
	vooc->overtemp_cnt = 0;

	if (vooc->normal_chg_disabled) {
		vooc->normal_chg_disabled = false;
		vooc_set_pmic_icl(0xFFFFFFFF);
		vooc_set_pmic_charge_enable(true);
	}

	if (vooc->ws)
		__pm_relax(vooc->ws);

	if (was_active) {
		dev_info(vooc->dev, "VOOC session exited (%s)\n", reason);
		vooc_trace(vooc, "exit: %s (irqs=%d)", reason,
			   atomic_read(&vooc->irq_count));
		vooc_notify_battmgr_changed();
	}
}

static void vooc_watchdog_worker(struct work_struct *work)
{
	struct oplus_sm7325_vooc *vooc =
		container_of(to_delayed_work(work), struct oplus_sm7325_vooc, watchdog_work);
	bool should_retry = false;
	unsigned long flags;

	mutex_lock(&vooc->lock);
	if (vooc->fastchg_started || vooc->fastchg_ing || vooc->switch_vooc) {
		bool had_started = vooc->fastchg_started || vooc->fastchg_ing;

		vooc_exit_session_locked(vooc, had_started ?
					 "watchdog timeout" : "handshake timeout");
		spin_lock_irqsave(&vooc->chg_lock, flags);
		if (!had_started && vooc->chg_online &&
		    vooc_is_wall_adapter(vooc->chg_adapter_type) &&
		    vooc->handshake_attempts < VOOC_MAX_HANDSHAKE_ATTEMPTS)
			should_retry = true;
		spin_unlock_irqrestore(&vooc->chg_lock, flags);
	}
	mutex_unlock(&vooc->lock);

	if (should_retry)
		mod_delayed_work(system_wq, &vooc->detect_work, msecs_to_jiffies(3000));
}

static irqreturn_t vooc_data_irq_handler(int irq, void *dev_id)
{
	struct oplus_sm7325_vooc *vooc = dev_id;

	atomic_inc(&vooc->irq_count);
	schedule_delayed_work(&vooc->fastchg_work, 0);
	return IRQ_HANDLED;
}

static void vooc_fastchg_worker(struct work_struct *work)
{
	struct oplus_sm7325_vooc *vooc =
		container_of(to_delayed_work(work), struct oplus_sm7325_vooc, fastchg_work);
	struct oplus_vooc_batt_info info = {};
	int data, data_head, ret_info = 0x02;
	bool exit_after_reply = false;
	const char *exit_reason = NULL;

	usleep_range(2000, 2200);

	mutex_lock(&vooc->lock);
	if (!vooc->mcu_awake || !vooc->switch_vooc) {
		mutex_unlock(&vooc->lock);
		return;
	}
	if (!gpiod_get_value_cansleep(vooc->data_gpio)) {
		vooc_trace(vooc, "irq glitch: data=0");
		mutex_unlock(&vooc->lock);
		return;
	}

	vooc_irq_disable_locked(vooc);
	data = vooc_read_7bits(vooc);
	data_head = data & 0x70;

	if (data_head == 0x70) {
		dev_warn(vooc->dev, "VOOC MCU error code: 0x%02x\n", data);
		vooc_trace(vooc, "rx=0x%02x (mcu err)", data);
		vooc_finish_bus_cycle(vooc);
		vooc_exit_session_locked(vooc, "mcu error code");
		mutex_unlock(&vooc->lock);
		return;
	}

	if (data_head != 0x50 && !vooc->wait_adapter_model) {
		dev_warn(vooc->dev, "VOOC unexpected word: 0x%02x\n", data);
		vooc_trace(vooc, "rx=0x%02x (framing err)", data);
		vooc_finish_bus_cycle(vooc);
		vooc_exit_session_locked(vooc, "protocol framing error");
		mutex_unlock(&vooc->lock);
		return;
	}

	if (vooc->wait_adapter_model) {
		vooc->wait_adapter_model = false;
		vooc->raw_adapter_id = data;
		if (data == 0x0f || data == 0x1f || data == 0x3f || data == 0x7f) {
			dev_warn(vooc->dev, "VOOC invalid adapter model 0x%02x\n", data);
			vooc_trace(vooc, "adapter=0x%02x (invalid)", data);
			exit_after_reply = true;
			exit_reason = "invalid adapter model";
		} else {
			WRITE_ONCE(vooc->fast_chg_type, OPLUS_SUBTYPE_FASTCHG_VOOC);
			dev_info(vooc->dev, "VOOC adapter model: raw=0x%02x -> subtype=%u\n",
				 data, OPLUS_SUBTYPE_FASTCHG_VOOC);
			vooc_trace(vooc, "adapter=0x%02x -> subtype=%u",
				   data, OPLUS_SUBTYPE_FASTCHG_VOOC);
			vooc_notify_battmgr_changed();
		}
		ret_info = 0x02;
	} else if (data == VOOC_NOTIFY_FAST_PRESENT) {
		if (vooc_get_batt_info(&info) == 0 &&
		    info.auth &&
		    info.temp_decic >= VOOC_LOW_TEMP_DECIC &&
		    info.temp_decic <= VOOC_HIGH_TEMP_DECIC &&
		    info.soc >= VOOC_LOW_SOC && info.soc <= VOOC_HIGH_SOC &&
		    info.vbat_mv >= VOOC_MIN_VBAT_MV && info.vbat_mv <= VOOC_MAX_VBAT_MV) {
			if (vooc->ws)
				__pm_stay_awake(vooc->ws);
			vooc->pre_ret_info = (vooc->asic == VOOC_ASIC_RK826) ? 0x0c : 0x0b;
			vooc->overtemp_cnt = 0;
			WRITE_ONCE(vooc->fastchg_started, true);
			WRITE_ONCE(vooc->fastchg_ing, false);
			WRITE_ONCE(vooc->fast_chg_type, OPLUS_SUBTYPE_FASTCHG_VOOC);
			vooc_set_pmic_icl(1200000);
			vooc_asic_sync_telemetry(vooc, info.temp_decic, info.soc);
			mod_delayed_work(system_wq, &vooc->watchdog_work,
					 msecs_to_jiffies(VOOC_WATCHDOG_TIMEOUT_MS));
			ret_info = 0x02;
			dev_info(vooc->dev,
				 "VOOC FAST_PRESENT: vbat=%dmV temp=%d soc=%d asic_vbat=%dmV\n",
				 info.vbat_mv, info.temp_decic, info.soc, vooc->asic_vbat_mv);
			vooc_trace(vooc, "rx=0x52 tx=0x02 v=%d t=%d s=%d av=%d",
				   info.vbat_mv, info.temp_decic, info.soc, vooc->asic_vbat_mv);
			vooc_notify_battmgr_changed();
		} else {
			dev_info(vooc->dev,
				 "VOOC FAST_PRESENT rejected (auth=%d vbat=%d temp=%d soc=%d)\n",
				 info.auth, info.vbat_mv, info.temp_decic, info.soc);
			vooc_trace(vooc, "rx=0x52 REJECT auth=%d v=%d t=%d s=%d",
				   info.auth, info.vbat_mv, info.temp_decic, info.soc);
			ret_info = 0x02;
			exit_after_reply = true;
			exit_reason = "entry guard rejected";
		}
	} else if (data == VOOC_NOTIFY_ADAPTER_MODEL_FACTORY) {
		vooc->wait_adapter_model = true;
		ret_info = 0x02;
		vooc_trace(vooc, "rx=0x5e tx=0x02");
	} else if (data == VOOC_NOTIFY_ALLOW_READING_IIC) {
		WRITE_ONCE(vooc->fastchg_ing, true);
		if (!vooc->normal_chg_disabled) {
			vooc_set_pmic_charge_enable(false);
			vooc->normal_chg_disabled = true;
		}

		if (vooc_get_batt_info(&info) == 0) {
			vooc_asic_sync_telemetry(vooc, info.temp_decic, info.soc);
			ret_info = vooc_select_current_code(vooc, &info);
			if (ret_info <= 0) {
				exit_after_reply = true;
				exit_reason = "battery temp out of range";
			}
		} else {
			ret_info = 0x05;
		}

		mod_delayed_work(system_wq, &vooc->watchdog_work,
				 msecs_to_jiffies(VOOC_WATCHDOG_TIMEOUT_MS));
		dev_info_ratelimited(vooc->dev,
				     "VOOC 0x58: vbat=%dmV ibat=%dmA temp=%d soc=%d asic_v=%dmV asic_i=%duA -> lvl=0x%02x\n",
				     info.vbat_mv, info.ibat_ma, info.temp_decic, info.soc,
				     vooc->asic_vbat_mv, vooc->asic_ibat_ua, ret_info);
		vooc_trace(vooc, "rx=0x58 tx=0x%02x v=%d i=%d t=%d s=%d ai=%d",
			   ret_info, info.vbat_mv, info.ibat_ma, info.temp_decic,
			   info.soc, vooc->asic_ibat_ua);
		vooc_notify_battmgr_changed();
	} else if (data == VOOC_NOTIFY_NORMAL_TEMP_FULL) {
		ret_info = 0x02;
		exit_after_reply = true;
		exit_reason = "normal temp full";
		vooc_trace(vooc, "rx=0x5a (full)");
	} else if (data == VOOC_NOTIFY_LOW_TEMP_FULL) {
		ret_info = 0x05;
		mod_delayed_work(system_wq, &vooc->watchdog_work,
				 msecs_to_jiffies(VOOC_WATCHDOG_TIMEOUT_MS));
		vooc_trace(vooc, "rx=0x53 tx=0x05");
	} else if (data == VOOC_NOTIFY_FAST_ABSENT) {
		ret_info = 0x02;
		exit_after_reply = true;
		exit_reason = "fast absent";
		vooc_trace(vooc, "rx=0x54 (absent)");
	} else if (data == VOOC_NOTIFY_BAD_CONNECTED ||
		   data == VOOC_NOTIFY_TEMP_OVER ||
		   data == VOOC_NOTIFY_BTB_TEMP_OVER ||
		   data == VOOC_NOTIFY_ADAPTER_FW_UPDATE) {
		ret_info = 0x02;
		exit_after_reply = true;
		exit_reason = "adapter/temp/connection event";
		vooc_trace(vooc, "rx=0x%02x (exit)", data);
	} else {
		dev_warn(vooc->dev, "VOOC unhandled cmd 0x%02x\n", data);
		vooc_trace(vooc, "rx=0x%02x (unhandled)", data);
		vooc_finish_bus_cycle(vooc);
		vooc_exit_session_locked(vooc, "unhandled command");
		mutex_unlock(&vooc->lock);
		return;
	}

	vooc_reply_7bits(vooc, ret_info);
	vooc_finish_bus_cycle(vooc);

	if (exit_after_reply) {
		msleep(350);
		vooc_exit_session_locked(vooc, exit_reason ? exit_reason : "done");
	} else {
		vooc_irq_enable_locked(vooc);
	}
	mutex_unlock(&vooc->lock);
}

static void vooc_detect_worker(struct work_struct *work)
{
	struct oplus_sm7325_vooc *vooc =
		container_of(to_delayed_work(work), struct oplus_sm7325_vooc, detect_work);
	struct oplus_vooc_batt_info info = {};
	bool online;
	unsigned int adapter_type;
	unsigned long flags;

	spin_lock_irqsave(&vooc->chg_lock, flags);
	online = vooc->chg_online;
	adapter_type = vooc->chg_adapter_type;
	spin_unlock_irqrestore(&vooc->chg_lock, flags);

	mutex_lock(&vooc->lock);
	if (!online) {
		vooc->handshake_attempts = 0;
		if (vooc->fastchg_started || vooc->fastchg_ing ||
		    vooc->switch_vooc || vooc->chargerid_vooc || vooc->mcu_awake)
			vooc_exit_session_locked(vooc, "charger unplugged");
		mutex_unlock(&vooc->lock);
		return;
	}

	/* Only trigger VOOC handshake on wall chargers (never PC USB SDP/CDP!) */
	if (!vooc_is_wall_adapter(adapter_type)) {
		vooc_trace(vooc, "detect ignore adapter=%u", adapter_type);
		mutex_unlock(&vooc->lock);
		return;
	}

	if (vooc->fastchg_started || vooc->fastchg_ing || vooc->switch_vooc ||
	    vooc->handshake_attempts >= VOOC_MAX_HANDSHAKE_ATTEMPTS) {
		mutex_unlock(&vooc->lock);
		return;
	}

	if (vooc_get_batt_info(&info)) {
		vooc_trace(vooc, "detect wait batt_info");
		mutex_unlock(&vooc->lock);
		mod_delayed_work(system_wq, &vooc->detect_work, msecs_to_jiffies(2000));
		return;
	}

	if (!info.auth ||
	    info.temp_decic < VOOC_LOW_TEMP_DECIC ||
	    info.temp_decic > VOOC_HIGH_TEMP_DECIC ||
	    info.soc < VOOC_LOW_SOC || info.soc > VOOC_HIGH_SOC ||
	    info.vbat_mv < VOOC_MIN_VBAT_MV || info.vbat_mv > VOOC_MAX_VBAT_MV) {
		dev_info(vooc->dev,
			 "VOOC skip handshake (auth=%d vbat=%dmV temp=%d soc=%d)\n",
			 info.auth, info.vbat_mv, info.temp_decic, info.soc);
		vooc_trace(vooc, "skip auth=%d v=%d t=%d s=%d",
			   info.auth, info.vbat_mv, info.temp_decic, info.soc);
		mutex_unlock(&vooc->lock);
		return;
	}

	vooc->handshake_attempts++;
	dev_info(vooc->dev,
		 "VOOC starting handshake #%d (asic=%s adap=%u vbat=%dmV temp=%d soc=%d)\n",
		 vooc->handshake_attempts,
		 vooc->asic == VOOC_ASIC_RK826 ? "rk826" : "rt5125",
		 adapter_type, info.vbat_mv, info.temp_decic, info.soc);
	vooc_trace(vooc, "start #%d adap=%u v=%d t=%d s=%d",
		   vooc->handshake_attempts, adapter_type,
		   info.vbat_mv, info.temp_decic, info.soc);

	/*
	 * Stock K9s/Q3s sequence:
	 * 1. Switch USB D+/D- away from AP PHY via chargerid_switch (gpio62 = 1)
	 * 2. Park clock HIGH and reset/wake VOOC ASIC (reset 1->0->1)
	 * 3. Arm data rising-edge IRQ
	 * 4. Route D+/D- to VOOC ASIC via switch1 (gpio2 = 1)
	 */
	vooc_set_chargerid_switch(vooc, true);
	usleep_range(20000, 22000);
	vooc_set_clock_sleep(vooc);
	vooc_reset_mcu_active(vooc);
	vooc_irq_enable_locked(vooc);
	vooc_set_switch_mode(vooc, true);
	mod_delayed_work(system_wq, &vooc->watchdog_work,
			 msecs_to_jiffies(VOOC_HANDSHAKE_TIMEOUT_MS));
	mutex_unlock(&vooc->lock);
}

/* ---------------- Bridge API for qcom_battmgr ---------------- */

void oplus_sm7325_vooc_register_battmgr(const struct oplus_vooc_battmgr_ops *ops,
					void *priv)
{
	mutex_lock(&g_vooc_bridge_lock);
	g_battmgr_ops = ops;
	g_battmgr_priv = priv;
	mutex_unlock(&g_vooc_bridge_lock);
}
EXPORT_SYMBOL_GPL(oplus_sm7325_vooc_register_battmgr);

void oplus_sm7325_vooc_unregister_battmgr(void *priv)
{
	mutex_lock(&g_vooc_bridge_lock);
	if (g_battmgr_priv == priv) {
		g_battmgr_ops = NULL;
		g_battmgr_priv = NULL;
	}
	mutex_unlock(&g_vooc_bridge_lock);
}
EXPORT_SYMBOL_GPL(oplus_sm7325_vooc_unregister_battmgr);

void oplus_sm7325_vooc_notify_charger(bool online, unsigned int adapter_type)
{
	struct oplus_sm7325_vooc *vooc = READ_ONCE(g_vooc);
	unsigned long flags;
	bool changed;

	if (!vooc)
		return;

	spin_lock_irqsave(&vooc->chg_lock, flags);
	changed = (vooc->chg_online != online) ||
		  (vooc->chg_adapter_type != adapter_type);
	vooc->chg_online = online;
	vooc->chg_adapter_type = online ? adapter_type : 0;
	spin_unlock_irqrestore(&vooc->chg_lock, flags);

	if (changed)
		vooc_trace(vooc, "chg online=%d adap=%u", online, adapter_type);

	if (!online)
		mod_delayed_work(system_wq, &vooc->detect_work, 0);
	else if (changed && vooc_is_wall_adapter(adapter_type))
		mod_delayed_work(system_wq, &vooc->detect_work, msecs_to_jiffies(1000));
}
EXPORT_SYMBOL_GPL(oplus_sm7325_vooc_notify_charger);

void oplus_sm7325_vooc_get_state(bool *fastchg_started, bool *fastchg_ing,
				 u32 *fast_chg_type)
{
	struct oplus_sm7325_vooc *vooc = READ_ONCE(g_vooc);

	if (!vooc) {
		if (fastchg_started)
			*fastchg_started = false;
		if (fastchg_ing)
			*fastchg_ing = false;
		if (fast_chg_type)
			*fast_chg_type = 0;
		return;
	}

	if (fastchg_started)
		*fastchg_started = READ_ONCE(vooc->fastchg_started);
	if (fastchg_ing)
		*fastchg_ing = READ_ONCE(vooc->fastchg_ing);
	if (fast_chg_type)
		*fast_chg_type = READ_ONCE(vooc->fast_chg_type);
}
EXPORT_SYMBOL_GPL(oplus_sm7325_vooc_get_state);

int oplus_sm7325_vooc_get_asic_current_ma(void)
{
	struct oplus_sm7325_vooc *vooc = READ_ONCE(g_vooc);

	if (!vooc || (!READ_ONCE(vooc->fastchg_started) && !READ_ONCE(vooc->fastchg_ing)))
		return 0;

	return -READ_ONCE(vooc->asic_ibat_ua) / 1000;
}
EXPORT_SYMBOL_GPL(oplus_sm7325_vooc_get_asic_current_ma);

static int rk826_current_proc_show(struct seq_file *m, void *v)
{
	struct oplus_sm7325_vooc *vooc = READ_ONCE(g_vooc);
	int ma = vooc ? READ_ONCE(vooc->asic_ibat_ua) / 1000 : 0;

	seq_printf(m, "%d\n", ma);
	return 0;
}

static int rk826_current_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, rk826_current_proc_show, NULL);
}

static const struct proc_ops rk826_current_proc_ops = {
	.proc_open = rk826_current_proc_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static void vooc_remove_rk826_proc(void *data)
{
	struct proc_dir_entry *entry = data;

	if (entry)
		proc_remove(entry);
}

/* ---------------- Sysfs status diagnostics ---------------- */

static ssize_t vooc_status_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct oplus_sm7325_vooc *vooc = dev_get_drvdata(dev);
	unsigned long flags;
	bool online;
	unsigned int adapter_type;
	unsigned int head, start, i;
	int cid_v = -1, sw1_v = -1, rst_v = -1, clk_v = -1, dat_v = -1;
	int len = 0;

	spin_lock_irqsave(&vooc->chg_lock, flags);
	online = vooc->chg_online;
	adapter_type = vooc->chg_adapter_type;
	spin_unlock_irqrestore(&vooc->chg_lock, flags);

	if (!IS_ERR_OR_NULL(vooc->chargerid_switch_gpio))
		cid_v = gpiod_get_value_cansleep(vooc->chargerid_switch_gpio);
	if (!IS_ERR_OR_NULL(vooc->switch1_gpio))
		sw1_v = gpiod_get_value_cansleep(vooc->switch1_gpio);
	if (!IS_ERR_OR_NULL(vooc->reset_gpio))
		rst_v = gpiod_get_value_cansleep(vooc->reset_gpio);
	if (!IS_ERR_OR_NULL(vooc->clock_gpio))
		clk_v = gpiod_get_value_cansleep(vooc->clock_gpio);
	if (!IS_ERR_OR_NULL(vooc->data_gpio))
		dat_v = gpiod_get_value_cansleep(vooc->data_gpio);

	len += sysfs_emit_at(buf, len,
		"asic=%s addr=0x%02x id_pd=%d id_pu=%d probe_i2c_ret=%d probe_buf=%02x %02x %02x %02x\n",
		vooc->asic == VOOC_ASIC_RK826 ? "rk826" :
		vooc->asic == VOOC_ASIC_RT5125 ? "rt5125" : "unknown",
		vooc->i2c ? vooc->i2c->addr : 0,
		vooc->asic_id_pd, vooc->asic_id_pu,
		vooc->probe_i2c_ret,
		vooc->probe_i2c_buf[0], vooc->probe_i2c_buf[1],
		vooc->probe_i2c_buf[2], vooc->probe_i2c_buf[3]);
	len += sysfs_emit_at(buf, len,
		"online=%d adap=%u attempts=%d started=%d ing=%d type=%u raw_id=0x%02x irqs=%d\n",
		online, adapter_type, vooc->handshake_attempts,
		READ_ONCE(vooc->fastchg_started), READ_ONCE(vooc->fastchg_ing),
		READ_ONCE(vooc->fast_chg_type), vooc->raw_adapter_id,
		atomic_read(&vooc->irq_count));
	len += sysfs_emit_at(buf, len,
		"gpios: cid_sw=%d sw1=%d rst=%d clk=%d data=%d mcu_awake=%d asic_v=%dmV asic_i=%duA\n",
		cid_v, sw1_v, rst_v, clk_v, dat_v, vooc->mcu_awake,
		vooc->asic_vbat_mv, vooc->asic_ibat_ua);

	spin_lock_irqsave(&vooc->trace_lock, flags);
	head = vooc->trace_head;
	start = head > VOOC_TRACE_LINES ? head - VOOC_TRACE_LINES : 0;
	for (i = start; i < head && len < PAGE_SIZE - VOOC_TRACE_LEN; i++)
		len += sysfs_emit_at(buf, len, "  %s\n",
				     vooc->trace_buf[i % VOOC_TRACE_LINES]);
	spin_unlock_irqrestore(&vooc->trace_lock, flags);

	return len;
}
static DEVICE_ATTR_RO(vooc_status);

/* ---------------- Hardware ASIC ID detection & probe ---------------- */

static enum vooc_asic_type vooc_detect_asic_id(struct oplus_sm7325_vooc *vooc)
{
	int val_pd, val_pu;

	vooc->asic_id_pd = -1;
	vooc->asic_id_pu = -1;

	if (IS_ERR_OR_NULL(vooc->asic_id_gpio))
		return VOOC_ASIC_RT5125;

	gpiod_direction_input(vooc->asic_id_gpio);

	if (!IS_ERR_OR_NULL(vooc->pin_asic_id_sleep))
		pinctrl_select_state(vooc->pinctrl, vooc->pin_asic_id_sleep);
	usleep_range(10000, 11000);
	val_pd = gpiod_get_value_cansleep(vooc->asic_id_gpio);
	vooc->asic_id_pd = val_pd;

	if (val_pd == 1) {
		dev_info(vooc->dev, "VOOC ASIC ID: RK826 (pd=%d)\n", val_pd);
		return VOOC_ASIC_RK826;
	}

	if (!IS_ERR_OR_NULL(vooc->pin_asic_id_active))
		pinctrl_select_state(vooc->pinctrl, vooc->pin_asic_id_active);
	usleep_range(10000, 11000);
	val_pu = gpiod_get_value_cansleep(vooc->asic_id_gpio);
	vooc->asic_id_pu = val_pu;

	if (val_pu == 1) {
		dev_info(vooc->dev, "VOOC ASIC ID: RT5125 (pd=%d pu=%d)\n",
			 val_pd, val_pu);
		return VOOC_ASIC_RT5125;
	}

	dev_warn(vooc->dev, "VOOC ASIC ID unknown (pd=%d pu=%d)\n", val_pd, val_pu);
	return VOOC_ASIC_UNKNOWN;
}

static void vooc_probe_verify_i2c(struct oplus_sm7325_vooc *vooc)
{
	u8 buf[4] = {};
	int ret = -ENODEV;

	/* Briefly wake ASIC over reset pin, check I2C ACK, then sleep again */
	vooc_set_clock_sleep(vooc);
	vooc_reset_mcu_active(vooc);
	msleep(150);

	if (vooc->asic == VOOC_ASIC_RK826) {
		ret = rk826_i2c_read(vooc->i2c, RK826_REG_SLAVE, buf, 4);
		dev_info(vooc->dev,
			 "RK826 (0x%02x) I2C check: ret=%d reg_slave=%02x %02x %02x %02x\n",
			 vooc->i2c->addr, ret, buf[0], buf[1], buf[2], buf[3]);
	} else if (vooc->asic == VOOC_ASIC_RT5125) {
		ret = rt5125_i2c_read(vooc->i2c, RT5125_REG_VBAT, buf, 2);
		dev_info(vooc->dev,
			 "RT5125 (0x%02x) I2C check: ret=%d vbat=%umV\n",
			 vooc->i2c->addr, ret, buf[0] | (buf[1] << 8));
	}

	vooc->probe_i2c_ret = ret;
	memcpy(vooc->probe_i2c_buf, buf, sizeof(buf));
	vooc_trace(vooc, "probe asic=%s i2c_ret=%d buf=%02x%02x%02x%02x",
		   vooc->asic == VOOC_ASIC_RK826 ? "rk826" : "rt5125",
		   ret, buf[0], buf[1], buf[2], buf[3]);

	vooc_reset_mcu_sleep(vooc);
}

static int oplus_sm7325_vooc_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct oplus_sm7325_vooc *vooc;
	u32 rk826_addr = 0x0a;
	int ret;

	vooc = devm_kzalloc(dev, sizeof(*vooc), GFP_KERNEL);
	if (!vooc)
		return -ENOMEM;

	vooc->dev = dev;
	vooc->i2c = client;
	mutex_init(&vooc->lock);
	spin_lock_init(&vooc->chg_lock);
	spin_lock_init(&vooc->trace_lock);
	INIT_DELAYED_WORK(&vooc->detect_work, vooc_detect_worker);
	INIT_DELAYED_WORK(&vooc->fastchg_work, vooc_fastchg_worker);
	INIT_DELAYED_WORK(&vooc->watchdog_work, vooc_watchdog_worker);
	i2c_set_clientdata(client, vooc);

	vooc->pinctrl = devm_pinctrl_get(dev);
	if (!IS_ERR(vooc->pinctrl)) {
		vooc->pin_reset_active = pinctrl_lookup_state(vooc->pinctrl, "reset_active");
		vooc->pin_reset_sleep = pinctrl_lookup_state(vooc->pinctrl, "reset_sleep");
		vooc->pin_clock_active = pinctrl_lookup_state(vooc->pinctrl, "clock_active");
		vooc->pin_clock_sleep = pinctrl_lookup_state(vooc->pinctrl, "clock_sleep");
		vooc->pin_data_active = pinctrl_lookup_state(vooc->pinctrl, "data_active");
		vooc->pin_data_sleep = pinctrl_lookup_state(vooc->pinctrl, "data_sleep");
		vooc->pin_asic_id_active = pinctrl_lookup_state(vooc->pinctrl, "asic_id_active");
		vooc->pin_asic_id_sleep = pinctrl_lookup_state(vooc->pinctrl, "asic_id_sleep");
	} else {
		vooc->pinctrl = NULL;
	}

	vooc->chargerid_switch_gpio = devm_gpiod_get_optional(dev, "chargerid-switch", GPIOD_OUT_LOW);
	if (IS_ERR(vooc->chargerid_switch_gpio))
		return dev_err_probe(dev, PTR_ERR(vooc->chargerid_switch_gpio),
				     "failed to get chargerid-switch gpio\n");

	vooc->switch1_gpio = devm_gpiod_get(dev, "switch1", GPIOD_OUT_LOW);
	if (IS_ERR(vooc->switch1_gpio))
		return dev_err_probe(dev, PTR_ERR(vooc->switch1_gpio),
				     "failed to get switch1 gpio\n");

	vooc->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(vooc->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(vooc->reset_gpio),
				     "failed to get reset gpio\n");

	vooc->clock_gpio = devm_gpiod_get(dev, "clock", GPIOD_OUT_HIGH);
	if (IS_ERR(vooc->clock_gpio))
		return dev_err_probe(dev, PTR_ERR(vooc->clock_gpio),
				     "failed to get clock gpio\n");

	vooc->data_gpio = devm_gpiod_get(dev, "data", GPIOD_IN);
	if (IS_ERR(vooc->data_gpio))
		return dev_err_probe(dev, PTR_ERR(vooc->data_gpio),
				     "failed to get data gpio\n");

	vooc->asic_id_gpio = devm_gpiod_get_optional(dev, "asic-id", GPIOD_IN);
	if (IS_ERR(vooc->asic_id_gpio))
		return dev_err_probe(dev, PTR_ERR(vooc->asic_id_gpio),
				     "failed to get asic-id gpio\n");

	vooc->asic = vooc_detect_asic_id(vooc);
	if (vooc->asic == VOOC_ASIC_UNKNOWN)
		return -ENODEV;

	of_property_read_u32(dev->of_node, "oplus,rk826-addr", &rk826_addr);
	if (vooc->asic == VOOC_ASIC_RK826 && client->addr != rk826_addr) {
		struct i2c_client *rk_client;

		rk_client = devm_i2c_new_dummy_device(dev, client->adapter, rk826_addr);
		if (IS_ERR(rk_client))
			return dev_err_probe(dev, PTR_ERR(rk_client),
					     "failed to bind RK826 at 0x%02x\n", rk826_addr);
		vooc->i2c = rk_client;
	}

	vooc->data_irq = gpiod_to_irq(vooc->data_gpio);
	if (vooc->data_irq < 0)
		return dev_err_probe(dev, vooc->data_irq, "failed to map data gpio irq\n");

	vooc->ws = wakeup_source_register(dev, "oplus_sm7325_vooc");

	ret = devm_request_irq(dev, vooc->data_irq, vooc_data_irq_handler,
			       IRQF_TRIGGER_RISING | IRQF_NO_AUTOEN,
			       "oplus_vooc_data", vooc);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request vooc data irq\n");

	vooc_probe_verify_i2c(vooc);

	if (device_create_file(dev, &dev_attr_vooc_status))
		dev_warn(dev, "failed to create vooc_status sysfs attr\n");

	vooc->rk826_curr_proc = proc_create("rk826_current", 0444, NULL,
					    &rk826_current_proc_ops);
	if (vooc->rk826_curr_proc)
		devm_add_action_or_reset(dev, vooc_remove_rk826_proc,
					 vooc->rk826_curr_proc);

	WRITE_ONCE(g_vooc, vooc);
	dev_info(dev, "OPLUS SM7325 30W VOOC driver ready (asic=%s addr=0x%02x irq=%d)\n",
		 vooc->asic == VOOC_ASIC_RK826 ? "rk826" : "rt5125",
		 vooc->i2c->addr, vooc->data_irq);
	return 0;
}

static void oplus_sm7325_vooc_shutdown(struct i2c_client *client)
{
	struct oplus_sm7325_vooc *vooc = i2c_get_clientdata(client);

	if (!vooc)
		return;
	cancel_delayed_work_sync(&vooc->detect_work);
	cancel_delayed_work_sync(&vooc->fastchg_work);
	mutex_lock(&vooc->lock);
	vooc_exit_session_locked(vooc, "shutdown");
	mutex_unlock(&vooc->lock);
}

static const struct of_device_id oplus_sm7325_vooc_of_match[] = {
	{ .compatible = "oplus,sm7325-vooc" },
	{ }
};
MODULE_DEVICE_TABLE(of, oplus_sm7325_vooc_of_match);

static const struct i2c_device_id oplus_sm7325_vooc_id[] = {
	{ "oplus-sm7325-vooc", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, oplus_sm7325_vooc_id);

static struct i2c_driver oplus_sm7325_vooc_driver = {
	.driver = {
		.name = "oplus-sm7325-vooc",
		.of_match_table = oplus_sm7325_vooc_of_match,
	},
	.probe = oplus_sm7325_vooc_probe,
	.shutdown = oplus_sm7325_vooc_shutdown,
	.id_table = oplus_sm7325_vooc_id,
};
module_i2c_driver(oplus_sm7325_vooc_driver);

MODULE_DESCRIPTION("OPLUS SM7325 30W VOOC 4.0 (RT5125/RK826) Fast Charge Driver");
MODULE_LICENSE("GPL");
