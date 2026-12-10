// SPDX-License-Identifier: GPL-2.0-only
/*
 * Ilitek ILI7807S SPI In-Cell TDDI Touchscreen Driver (Host Download / No-Flash)
 *
 * Supports OPLUS SM7325 TDDI devices:
 *   - OPPO K9s / K10 Vitality Edition (walle, 21075/22831)
 *   - realme Q3s / realme 9 5G SE (ice, 21643)
 */

#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/input/ili7807s_tddi.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/spi/spi.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>
#include <linux/workqueue.h>

#define ILI7807S_SPI_WRITE		0x82
#define ILI7807S_SPI_READ		0x83
#define ILI7807S_SPI_ACK		0xA3

#define ILI7807S_ICE_ENTER_STOP		0x25
#define ILI7807S_ICE_EXIT		0x1B
#define ILI7807S_PID_ADDR		0x04009C
#define ILI7807S_CODE_RST_ADDR		0x040040
#define ILI7807S_CODE_RST_VAL		0xAE

#define ILI7807S_DLM_START_ADDR		0x020610
#define ILI7807S_MAX_HEX_SIZE		(256 * 1024)
#define ILI7807S_SPI_UPGRADE_LEN	2048
#define ILI7807S_SPI_BUF_SIZE		4096

#define ILI7807S_BLOCK_TAG_AF		0xAF
#define ILI7807S_BLOCK_TAG_B0		0xB0

#define ILI7807S_BLK_AP			1
#define ILI7807S_BLK_DATA		2
#define ILI7807S_BLK_TUNING		3
#define ILI7807S_BLK_MAX		16

#define ILI7807S_PKT_DEMO_ID		0x5A
#define ILI7807S_PKT_DEMO_LEN		43
#define ILI7807S_PKT_DEMO_HI_ID		0x5B
#define ILI7807S_PKT_DEMO_HI_LEN	72
#define ILI7807S_PKT_DEMO_HI_INFO_LEN	3

#define ILI7807S_MAX_TOUCHES		10
#define ILI7807S_RAW_MAX_STD		2048
#define ILI7807S_RAW_MAX_HI		8192

#define ILI7807S_INFO_HEX_ST_ADDR	0x4F
#define ILI7807S_CORE_VER_1430		0x01040300

#define ILI7807S_FW_RETRY_MS		1000
#define ILI7807S_FW_MAX_RETRIES		300

struct ili7807s_fw_block {
	const char *name;
	u32 start;
	u32 end;
	u32 len;
	u32 fix_mem_start;
	u32 mem_start;
};

struct ili7807s_ts {
	struct spi_device *spi;
	struct device *dev;
	struct input_dev *input;
	struct gpio_desc *reset_gpio;
	struct mutex lock;

	const char *fw_name;
	u32 max_x;
	u32 max_y;
	u32 chip_pid;
	bool high_res;
	bool trans_xy;

	/* DMA-safe SPI scratch buffers */
	u8 *spi_tx;
	u8 *spi_rx;
	u8 *update_buf;

	/* Cached parsed firmware binary */
	u8 *fw_buf;
	struct ili7807s_fw_block blocks[ILI7807S_BLK_MAX];
	bool fw_ready;
	spinlock_t irq_lock;
	bool ice_mode;
	bool irq_enabled;
	bool panel_suspended;
	unsigned int fw_retries;
	unsigned long last_recover_jiffies;

	struct delayed_work fw_work;
	struct work_struct reload_work;
	struct notifier_block panel_nb;
};

static void ili7807s_irq_set(struct ili7807s_ts *ts, bool enable)
{
	unsigned long flags;

	spin_lock_irqsave(&ts->irq_lock, flags);
	if (enable && !ts->irq_enabled) {
		enable_irq(ts->spi->irq);
		ts->irq_enabled = true;
	} else if (!enable && ts->irq_enabled) {
		disable_irq_nosync(ts->spi->irq);
		ts->irq_enabled = false;
	}
	spin_unlock_irqrestore(&ts->irq_lock, flags);
}

static void ili7807s_release_all_touches(struct ili7807s_ts *ts)
{
	int i;

	for (i = 0; i < ILI7807S_MAX_TOUCHES; i++) {
		input_mt_slot(ts->input, i);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, false);
	}
	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
}

static void ili7807s_hw_reset(struct ili7807s_ts *ts)
{
	if (!ts->reset_gpio)
		return;

	/* GPIO_ACTIVE_LOW: 0 = HIGH (deasserted), 1 = LOW (asserted) */
	gpiod_set_value_cansleep(ts->reset_gpio, 0);
	mdelay(1);
	gpiod_set_value_cansleep(ts->reset_gpio, 1);
	mdelay(5);
	gpiod_set_value_cansleep(ts->reset_gpio, 0);
	mdelay(10);
}

static int ili7807s_spi_write(struct ili7807s_ts *ts, const u8 *buf, size_t len)
{
	struct spi_transfer xfer = { };
	struct spi_message msg;

	if (len + 1 > ILI7807S_SPI_BUF_SIZE)
		return -EINVAL;

	ts->spi_tx[0] = ILI7807S_SPI_WRITE;
	memcpy(ts->spi_tx + 1, buf, len);

	spi_message_init(&msg);
	xfer.tx_buf = ts->spi_tx;
	xfer.len = len + 1;
	spi_message_add_tail(&xfer, &msg);

	return spi_sync(ts->spi, &msg);
}

static int ili7807s_spi_write_raw(struct ili7807s_ts *ts, const u8 *buf, size_t len)
{
	struct spi_transfer xfer = { };
	struct spi_message msg;

	spi_message_init(&msg);
	xfer.tx_buf = buf;
	xfer.len = len;
	spi_message_add_tail(&xfer, &msg);

	return spi_sync(ts->spi, &msg);
}

static int ili7807s_spi_read(struct ili7807s_ts *ts, u8 *rxbuf, size_t rlen)
{
	struct spi_transfer xfer = { };
	struct spi_message msg;
	size_t offset = ts->ice_mode ? 0 : 2;
	size_t total = 1 + offset + rlen;
	int ret;

	if (total > ILI7807S_SPI_BUF_SIZE)
		return -EINVAL;

	memset(ts->spi_tx, 0, total);
	memset(ts->spi_rx, 0, total);
	ts->spi_tx[0] = ILI7807S_SPI_READ;

	spi_message_init(&msg);
	xfer.tx_buf = ts->spi_tx;
	xfer.rx_buf = ts->spi_rx;
	xfer.len = total;
	spi_message_add_tail(&xfer, &msg);

	ret = spi_sync(ts->spi, &msg);
	if (ret)
		return ret;

	if (!ts->ice_mode && ts->spi_rx[1] != ILI7807S_SPI_ACK)
		return -EAGAIN;

	memcpy(rxbuf, ts->spi_rx + 1 + offset, rlen);
	return 0;
}

static int ili7807s_ice_mode_ctrl(struct ili7807s_ts *ts, bool enable)
{
	static const u8 cmd_open[4] = { ILI7807S_ICE_ENTER_STOP, 0x62, 0x10, 0x18 };
	static const u8 cmd_close[4] = { ILI7807S_ICE_EXIT, 0x62, 0x10, 0x18 };
	int ret;

	if (enable) {
		ts->ice_mode = true;
		ret = ili7807s_spi_write(ts, cmd_open, sizeof(cmd_open));
		if (ret)
			ts->ice_mode = false;
	} else {
		ret = ili7807s_spi_write(ts, cmd_close, sizeof(cmd_close));
		if (!ret)
			ts->ice_mode = false;
	}

	return ret;
}

static int ili7807s_ice_write(struct ili7807s_ts *ts, u32 addr, u32 val, int len)
{
	u8 buf[8];
	int i;

	if (!ts->ice_mode || len < 1 || len > 4)
		return -EINVAL;

	buf[0] = ILI7807S_ICE_ENTER_STOP;
	buf[1] = addr & 0xFF;
	buf[2] = (addr >> 8) & 0xFF;
	buf[3] = (addr >> 16) & 0xFF;
	for (i = 0; i < len; i++)
		buf[4 + i] = (val >> (8 * i)) & 0xFF;

	return ili7807s_spi_write(ts, buf, 4 + len);
}

static int ili7807s_ice_read(struct ili7807s_ts *ts, u32 addr, u32 *val, int len)
{
	u8 tx[4];
	u8 rx[4] = { 0 };
	int ret;

	if (!ts->ice_mode || len < 1 || len > 4)
		return -EINVAL;

	tx[0] = ILI7807S_ICE_ENTER_STOP;
	tx[1] = addr & 0xFF;
	tx[2] = (addr >> 8) & 0xFF;
	tx[3] = (addr >> 16) & 0xFF;

	ret = ili7807s_spi_write(ts, tx, sizeof(tx));
	if (ret)
		return ret;

	ret = ili7807s_spi_read(ts, rx, len);
	if (ret)
		return ret;

	*val = (u32)rx[0] | ((u32)rx[1] << 8) |
	       ((u32)rx[2] << 16) | ((u32)rx[3] << 24);
	return 0;
}

static u32 ili7807s_calc_crc32(const u8 *buf, u32 len)
{
	u32 crc = 0xFFFFFFFF;
	u32 i;
	int j;

	for (i = 0; i < len; i++) {
		crc ^= ((u32)buf[i] << 24);
		for (j = 0; j < 8; j++) {
			if (crc & 0x80000000)
				crc = (crc << 1) ^ 0x04C11DB7;
			else
				crc <<= 1;
		}
	}
	return crc;
}

static int ili7807s_hw_dma_crc(struct ili7807s_ts *ts, u32 start_addr,
			       u32 block_size, u32 *crc_out)
{
	u32 busy = 0;
	int count = 50;
	int ret;

	ret = ili7807s_ice_write(ts, 0x072104, start_addr, 4);
	ret |= ili7807s_ice_write(ts, 0x072108, 0x80000001, 4);
	ret |= ili7807s_ice_write(ts, 0x072114, 0x0002725C, 4);
	ret |= ili7807s_ice_write(ts, 0x072118, 0x80000000, 4);
	ret |= ili7807s_ice_write(ts, 0x07211C, block_size, 4);
	ret |= ili7807s_ice_write(ts, 0x041016, 0x00, 1);
	ret |= ili7807s_ice_write(ts, 0x041017, 0x03, 1);
	ret |= ili7807s_ice_write(ts, 0x072100, 0x02000000, 4);
	ret |= ili7807s_ice_write(ts, 0x041016, 0x01, 1);
	ret |= ili7807s_ice_write(ts, 0x048006, 0x02, 1);
	ret |= ili7807s_ice_write(ts, 0x072100, 0x01000000, 4);
	if (ret)
		return -EIO;

	while (count-- > 0) {
		mdelay(1);
		if (ili7807s_ice_read(ts, 0x048006, &busy, 1) == 0 && (busy & 0x02))
			break;
	}
	if (count < 0)
		return -ETIMEDOUT;

	return ili7807s_ice_read(ts, 0x04101C, crc_out, 4);
}

static int ili7807s_iram_program_block(struct ili7807s_ts *ts, u32 mem_start,
				       const u8 *data, u32 len)
{
	u32 addr = mem_start;
	u32 offset = 0;

	while (offset < len) {
		u32 chunk = min_t(u32, len - offset, ILI7807S_SPI_UPGRADE_LEN);
		u32 padded = ALIGN(chunk, 4);
		int ret;

		ts->update_buf[0] = ILI7807S_SPI_WRITE;
		ts->update_buf[1] = ILI7807S_ICE_ENTER_STOP;
		ts->update_buf[2] = addr & 0xFF;
		ts->update_buf[3] = (addr >> 8) & 0xFF;
		ts->update_buf[4] = (addr >> 16) & 0xFF;
		memcpy(ts->update_buf + 5, data + offset, chunk);
		if (padded > chunk)
			memset(ts->update_buf + 5 + chunk, 0xFF, padded - chunk);

		ret = ili7807s_spi_write_raw(ts, ts->update_buf, padded + 5);
		if (ret)
			return ret;

		addr += chunk;
		offset += chunk;
	}

	return 0;
}

static int ili7807s_hex_val(u8 c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static int ili7807s_parse_hex_u32(const u8 *s, int digits, u32 *out)
{
	u32 val = 0;
	int i, d;

	for (i = 0; i < digits; i++) {
		d = ili7807s_hex_val(s[i]);
		if (d < 0)
			return -EINVAL;
		val = (val << 4) | (u32)d;
	}
	*out = val;
	return 0;
}

static int ili7807s_parse_fw_hex(struct ili7807s_ts *ts, const u8 *raw, size_t raw_size)
{
	const u8 *hex = raw;
	size_t hex_size = raw_size;
	size_t i = 0;
	u32 ex_addr = 0;
	bool saw_af = false;

	if (raw_size > 0x50 && memcmp(raw, "FwUp", 4) == 0) {
		u32 payload_len = get_unaligned_le32(raw + 0x0c);

		hex = raw + 0x50;
		hex_size = raw_size - 0x50;
		if (payload_len > 0 && payload_len < hex_size)
			hex_size = payload_len;
	}

	memset(ts->fw_buf, 0xFF, ILI7807S_MAX_HEX_SIZE);
	memset(ts->blocks, 0, sizeof(ts->blocks));
	for (i = 0; i < ILI7807S_BLK_MAX; i++)
		ts->blocks[i].fix_mem_start = UINT_MAX;

	i = 0;
	while (i < hex_size) {
		u32 len, addr, type, full_addr;
		size_t line_len;

		while (i < hex_size && (hex[i] == '\r' || hex[i] == '\n' || hex[i] == ' '))
			i++;
		if (i >= hex_size)
			break;
		if (hex[i] != ':')
			break;
		if (i + 11 > hex_size)
			return -EINVAL;

		if (ili7807s_parse_hex_u32(&hex[i + 1], 2, &len) ||
		    ili7807s_parse_hex_u32(&hex[i + 3], 4, &addr) ||
		    ili7807s_parse_hex_u32(&hex[i + 7], 2, &type))
			return -EINVAL;

		line_len = 1 + 2 + 4 + 2 + (size_t)len * 2 + 2;
		if (i + line_len > hex_size)
			return -EINVAL;

		if (type == 0x04 && len >= 2) {
			if (ili7807s_parse_hex_u32(&hex[i + 9], 4, &ex_addr))
				return -EINVAL;
		} else if (type == 0x02 && len >= 2) {
			if (ili7807s_parse_hex_u32(&hex[i + 9], 4, &ex_addr))
				return -EINVAL;
			ex_addr >>= 12;
		} else if (type == ILI7807S_BLOCK_TAG_AF && len >= 7) {
			u32 blk_start, blk_end, num;

			if (ili7807s_parse_hex_u32(&hex[i + 9], 6, &blk_start) ||
			    ili7807s_parse_hex_u32(&hex[i + 15], 6, &blk_end) ||
			    ili7807s_parse_hex_u32(&hex[i + 21], 2, &num))
				return -EINVAL;
			if (num >= ILI7807S_BLK_MAX || blk_end < blk_start ||
			    blk_end >= ILI7807S_MAX_HEX_SIZE)
				return -EINVAL;

			ts->blocks[num].start = blk_start;
			ts->blocks[num].end = blk_end;
			ts->blocks[num].len = blk_end - blk_start + 1;
			saw_af = true;
		} else if (type == ILI7807S_BLOCK_TAG_B0 && len >= 4) {
			u32 fix_addr, num;

			if (ili7807s_parse_hex_u32(&hex[i + 9], 6, &fix_addr) ||
			    ili7807s_parse_hex_u32(&hex[i + 15], 2, &num))
				return -EINVAL;
			if (num < ILI7807S_BLK_MAX)
				ts->blocks[num].fix_mem_start = fix_addr;
		} else if (type == 0x00) {
			u32 k;

			full_addr = (ex_addr << 16) + addr;
			if (full_addr + len > ILI7807S_MAX_HEX_SIZE)
				return -EINVAL;

			for (k = 0; k < len; k++) {
				u32 byte_val;

				if (ili7807s_parse_hex_u32(&hex[i + 9 + k * 2], 2, &byte_val))
					return -EINVAL;
				ts->fw_buf[full_addr + k] = (u8)byte_val;
			}
		} else if (type == 0x01) {
			break;
		}

		i += line_len;
	}

	if (!saw_af || ts->blocks[ILI7807S_BLK_AP].len == 0)
		return -EINVAL;

	ts->blocks[ILI7807S_BLK_AP].name = "AP";
	ts->blocks[ILI7807S_BLK_DATA].name = "DATA";
	ts->blocks[ILI7807S_BLK_TUNING].name = "TUNING";

	ts->blocks[ILI7807S_BLK_AP].mem_start =
		(ts->blocks[ILI7807S_BLK_AP].fix_mem_start != UINT_MAX) ?
		ts->blocks[ILI7807S_BLK_AP].fix_mem_start : 0x0;
	ts->blocks[ILI7807S_BLK_DATA].mem_start =
		(ts->blocks[ILI7807S_BLK_DATA].fix_mem_start != UINT_MAX) ?
		ts->blocks[ILI7807S_BLK_DATA].fix_mem_start : ILI7807S_DLM_START_ADDR;
	ts->blocks[ILI7807S_BLK_TUNING].mem_start =
		(ts->blocks[ILI7807S_BLK_TUNING].fix_mem_start != UINT_MAX) ?
		ts->blocks[ILI7807S_BLK_TUNING].fix_mem_start :
		(ts->blocks[ILI7807S_BLK_DATA].mem_start + ts->blocks[ILI7807S_BLK_DATA].len);

	if (ts->blocks[ILI7807S_BLK_AP].end >= ILI7807S_INFO_HEX_ST_ADDR) {
		const u8 *fw_info = ts->fw_buf + ts->blocks[ILI7807S_BLK_AP].end -
				    ILI7807S_INFO_HEX_ST_ADDR;
		u32 core_ver = get_unaligned_be32(fw_info + 68);
		bool report_by_pixel = !!(fw_info[0] & 0x01);

		ts->trans_xy = (core_ver >= ILI7807S_CORE_VER_1430) && report_by_pixel;
		dev_info(ts->dev, "FW core_ver=0x%08x rib0=0x%02x trans_xy=%d\n",
			 core_ver, fw_info[0], ts->trans_xy);
	}

	return 0;
}

static int ili7807s_download_iram_locked(struct ili7807s_ts *ts)
{
	static const int dl_blocks[] = {
		ILI7807S_BLK_AP,
		ILI7807S_BLK_DATA,
		ILI7807S_BLK_TUNING,
	};
	int attempt;

	if (!ts->fw_ready)
		return -ENOENT;

	for (attempt = 0; attempt < 3; attempt++) {
		u32 pid = 0;
		int b, ret;

		ili7807s_hw_reset(ts);

		ret = ili7807s_ice_mode_ctrl(ts, true);
		if (ret) {
			dev_err(ts->dev, "attempt %d: enter ICE failed (%d)\n", attempt, ret);
			continue;
		}

		ret = ili7807s_ice_read(ts, ILI7807S_PID_ADDR, &pid, 4);
		if (ret || pid == 0 || pid == 0xFFFFFFFF) {
			dev_err(ts->dev, "attempt %d: invalid PID 0x%08x (ret=%d)\n",
				attempt, pid, ret);
			ili7807s_ice_mode_ctrl(ts, false);
			msleep(20);
			continue;
		}
		ts->chip_pid = pid;
		dev_info(ts->dev, "ILI7807S ICE connected, PID=0x%08x\n", pid);

		for (b = 0; b < ARRAY_SIZE(dl_blocks); b++) {
			struct ili7807s_fw_block *blk = &ts->blocks[dl_blocks[b]];
			u32 sw_crc, hw_crc = 0;

			if (!blk->len || blk->len <= 4)
				continue;

			ret = ili7807s_iram_program_block(ts, blk->mem_start,
							  ts->fw_buf + blk->start,
							  blk->len);
			if (ret) {
				dev_err(ts->dev, "%s IRAM program failed (%d)\n",
					blk->name, ret);
				break;
			}

			sw_crc = ili7807s_calc_crc32(ts->fw_buf + blk->start, blk->len - 4);
			ret = ili7807s_hw_dma_crc(ts, blk->mem_start, blk->len - 4, &hw_crc);
			if (ret || sw_crc != hw_crc) {
				dev_err(ts->dev, "%s CRC mismatch: sw=0x%08x hw=0x%08x ret=%d\n",
					blk->name, sw_crc, hw_crc, ret);
				ret = -EIO;
				break;
			}
			dev_info(ts->dev, "loaded %s: hex=0x%x -> iram=0x%x len=0x%x crc=0x%08x\n",
				 blk->name, blk->start, blk->mem_start, blk->len, hw_crc);
		}

		if (ret) {
			ili7807s_ice_mode_ctrl(ts, false);
			msleep(20);
			continue;
		}

		ret = ili7807s_ice_write(ts, ILI7807S_CODE_RST_ADDR, ILI7807S_CODE_RST_VAL, 1);
		if (ret) {
			dev_err(ts->dev, "code reset write failed (%d)\n", ret);
			ili7807s_ice_mode_ctrl(ts, false);
			continue;
		}

		ret = ili7807s_ice_mode_ctrl(ts, false);
		if (ret) {
			dev_err(ts->dev, "exit ICE failed (%d)\n", ret);
			continue;
		}

		msleep(100);
		dev_info(ts->dev, "ILI7807S IRAM host download complete!\n");
		return 0;
	}

	return -EIO;
}

static void ili7807s_reload_work(struct work_struct *work)
{
	struct ili7807s_ts *ts = container_of(work, struct ili7807s_ts, reload_work);
	int ret;

	ili7807s_irq_set(ts, false);
	synchronize_irq(ts->spi->irq);

	mutex_lock(&ts->lock);
	if (ts->panel_suspended || !ts->fw_ready) {
		mutex_unlock(&ts->lock);
		return;
	}

	ili7807s_release_all_touches(ts);

	ret = ili7807s_download_iram_locked(ts);
	if (!ret)
		ili7807s_irq_set(ts, true);
	else
		dev_err(ts->dev, "IRAM reload failed (%d)\n", ret);

	mutex_unlock(&ts->lock);
}

static void ili7807s_fw_load_work(struct work_struct *work)
{
	struct ili7807s_ts *ts = container_of(work, struct ili7807s_ts, fw_work.work);
	const struct firmware *fw = NULL;
	int ret;

	ret = request_firmware(&fw, ts->fw_name, ts->dev);
	if (ret) {
		if (++ts->fw_retries <= ILI7807S_FW_MAX_RETRIES) {
			queue_delayed_work(system_long_wq, &ts->fw_work,
					   msecs_to_jiffies(ILI7807S_FW_RETRY_MS));
		} else {
			dev_err(ts->dev, "gave up requesting %s (%d)\n", ts->fw_name, ret);
		}
		return;
	}

	mutex_lock(&ts->lock);
	ret = ili7807s_parse_fw_hex(ts, fw->data, fw->size);
	release_firmware(fw);
	if (ret) {
		dev_err(ts->dev, "failed to parse %s (%d)\n", ts->fw_name, ret);
		mutex_unlock(&ts->lock);
		return;
	}

	ts->fw_ready = true;
	if (!ts->panel_suspended) {
		ret = ili7807s_download_iram_locked(ts);
		if (!ret)
			ili7807s_irq_set(ts, true);
		else
			dev_err(ts->dev, "initial IRAM download failed (%d)\n", ret);
	}
	mutex_unlock(&ts->lock);
}

static u8 ili7807s_packet_checksum(const u8 *pkt, int len)
{
	s32 sum = 0;
	int i;

	for (i = 0; i < len; i++)
		sum += pkt[i];

	return (u8)((-sum) & 0xFF);
}

static irqreturn_t ili7807s_irq_handler(int irq, void *dev_id)
{
	struct ili7807s_ts *ts = dev_id;
	u8 pkt[ILI7807S_PKT_DEMO_HI_LEN];
	int rlen = ts->high_res ? ILI7807S_PKT_DEMO_HI_LEN : ILI7807S_PKT_DEMO_LEN;
	int ret, i;
	u8 csum;

	mutex_lock(&ts->lock);
	if (!ts->fw_ready || ts->panel_suspended || ts->ice_mode) {
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}

	ret = ili7807s_spi_read(ts, pkt, rlen);
	if (ret == -EAGAIN) {
		/* Missing SPI_ACK (0xA3): TDDI likely reset/ESD; schedule IRAM reload */
		if (time_after(jiffies, ts->last_recover_jiffies + msecs_to_jiffies(500))) {
			ts->last_recover_jiffies = jiffies;
			dev_warn(ts->dev, "SPI_ACK missing (rx[1]=0x%02x), scheduling IRAM reload\n",
				 ts->spi_rx[1]);
			schedule_work(&ts->reload_work);
		}
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}
	if (ret) {
		dev_err_ratelimited(ts->dev, "SPI packet read failed (%d)\n", ret);
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}

	if (pkt[0] == ILI7807S_PKT_DEMO_HI_ID && !ts->high_res) {
		ts->high_res = true;
		dev_info(ts->dev, "detected high-resolution 0x5B packets\n");
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}

	if (pkt[0] != ILI7807S_PKT_DEMO_ID && pkt[0] != ILI7807S_PKT_DEMO_HI_ID) {
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}

	csum = ili7807s_packet_checksum(pkt, rlen - 1);
	if (csum != pkt[rlen - 1]) {
		dev_dbg_ratelimited(ts->dev, "checksum mismatch: calc=0x%02x pkt=0x%02x\n",
				    csum, pkt[rlen - 1]);
		mutex_unlock(&ts->lock);
		return IRQ_HANDLED;
	}

	for (i = 0; i < ILI7807S_MAX_TOUCHES; i++) {
		bool active = false;
		u32 raw_x = 0, raw_y = 0, x = 0, y = 0;
		u8 major = 0;

		if (pkt[0] == ILI7807S_PKT_DEMO_ID) {
			const u8 *p = &pkt[4 * i + 1];

			if (!(p[0] == 0xFF && p[1] == 0xFF && p[2] == 0xFF)) {
				raw_x = ((u32)(p[0] & 0xF0) << 4) | p[1];
				raw_y = ((u32)(p[0] & 0x0F) << 8) | p[2];
				x = ts->trans_xy ? raw_x : (raw_x * ts->max_x / ILI7807S_RAW_MAX_STD);
				y = ts->trans_xy ? raw_y : (raw_y * ts->max_y / ILI7807S_RAW_MAX_STD);
				major = p[3];
				active = true;
			}
		} else {
			const u8 *p = &pkt[5 * i + 1 + ILI7807S_PKT_DEMO_HI_INFO_LEN];

			if (!(p[0] == 0xFF && p[1] == 0xFF &&
			      p[2] == 0xFF && p[3] == 0xFF)) {
				raw_x = ((u32)p[0] << 8) | p[1];
				raw_y = ((u32)p[2] << 8) | p[3];
				x = ts->trans_xy ? raw_x : (raw_x * ts->max_x / ILI7807S_RAW_MAX_HI);
				y = ts->trans_xy ? raw_y : (raw_y * ts->max_y / ILI7807S_RAW_MAX_HI);
				major = p[4];
				active = true;
			}
		}

		input_mt_slot(ts->input, i);
		input_mt_report_slot_state(ts->input, MT_TOOL_FINGER, active);
		if (active) {
			if (x >= ts->max_x)
				x = ts->max_x - 1;
			if (y >= ts->max_y)
				y = ts->max_y - 1;
			input_report_abs(ts->input, ABS_MT_POSITION_X, x);
			input_report_abs(ts->input, ABS_MT_POSITION_Y, y);
			input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR, major ? major : 1);
		}
	}

	input_mt_sync_frame(ts->input);
	input_sync(ts->input);

	mutex_unlock(&ts->lock);
	return IRQ_HANDLED;
}

static int ili7807s_panel_notifier_cb(struct notifier_block *nb,
				      unsigned long event, void *data)
{
	struct ili7807s_ts *ts = container_of(nb, struct ili7807s_ts, panel_nb);

	if (event == ILI7807S_PANEL_UNPREPARE) {
		ili7807s_irq_set(ts, false);
		synchronize_irq(ts->spi->irq);
		mutex_lock(&ts->lock);
		ts->panel_suspended = true;
		ili7807s_release_all_touches(ts);
		mutex_unlock(&ts->lock);
	} else if (event == ILI7807S_PANEL_PREPARE_DONE) {
		mutex_lock(&ts->lock);
		ts->panel_suspended = false;
		mutex_unlock(&ts->lock);
		if (ts->fw_ready)
			schedule_work(&ts->reload_work);
	}

	return NOTIFY_OK;
}

static int ili7807s_spi_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct ili7807s_ts *ts;
	int ret;

	spi->mode = SPI_MODE_0;
	spi->bits_per_word = 8;
	if (!spi->max_speed_hz)
		spi->max_speed_hz = 9600000;

	ret = spi_setup(spi);
	if (ret)
		return dev_err_probe(dev, ret, "spi_setup failed\n");

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;

	ts->spi = spi;
	ts->dev = dev;
	mutex_init(&ts->lock);
	spin_lock_init(&ts->irq_lock);
	INIT_DELAYED_WORK(&ts->fw_work, ili7807s_fw_load_work);
	INIT_WORK(&ts->reload_work, ili7807s_reload_work);
	spi_set_drvdata(spi, ts);

	ts->spi_tx = devm_kzalloc(dev, ILI7807S_SPI_BUF_SIZE, GFP_KERNEL);
	ts->spi_rx = devm_kzalloc(dev, ILI7807S_SPI_BUF_SIZE, GFP_KERNEL);
	ts->update_buf = devm_kzalloc(dev, ILI7807S_SPI_BUF_SIZE, GFP_KERNEL);
	if (!ts->spi_tx || !ts->spi_rx || !ts->update_buf)
		return -ENOMEM;

	ts->fw_buf = vmalloc(ILI7807S_MAX_HEX_SIZE);
	if (!ts->fw_buf)
		return -ENOMEM;

	ts->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(ts->reset_gpio)) {
		ret = dev_err_probe(dev, PTR_ERR(ts->reset_gpio), "failed to get reset gpio\n");
		goto err_vfree;
	}

	if (device_property_read_string(dev, "firmware-name", &ts->fw_name))
		ts->fw_name = "tp/21075/FW_NF_ILI7807S_DSJM.img";

	if (device_property_read_u32(dev, "touchscreen-size-x", &ts->max_x) || !ts->max_x)
		ts->max_x = 1080;
	if (device_property_read_u32(dev, "touchscreen-size-y", &ts->max_y) || !ts->max_y)
		ts->max_y = 2412;
	ts->high_res = (ts->max_x >= 2160);

	ts->input = devm_input_allocate_device(dev);
	if (!ts->input) {
		ret = -ENOMEM;
		goto err_vfree;
	}

	ts->input->name = "ilitek-ili7807s-touchscreen";
	ts->input->id.bustype = BUS_SPI;
	ts->input->dev.parent = dev;

	input_set_abs_params(ts->input, ABS_MT_POSITION_X, 0, ts->max_x - 1, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_POSITION_Y, 0, ts->max_y - 1, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);

	ret = input_mt_init_slots(ts->input, ILI7807S_MAX_TOUCHES,
				  INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (ret) {
		dev_err(dev, "input_mt_init_slots failed (%d)\n", ret);
		goto err_vfree;
	}

	ret = input_register_device(ts->input);
	if (ret) {
		dev_err(dev, "input_register_device failed (%d)\n", ret);
		goto err_vfree;
	}

	ret = devm_request_threaded_irq(dev, spi->irq, NULL, ili7807s_irq_handler,
					IRQF_TRIGGER_FALLING | IRQF_ONESHOT | IRQF_NO_AUTOEN,
					dev_name(dev), ts);
	if (ret) {
		dev_err(dev, "request_threaded_irq(%d) failed (%d)\n", spi->irq, ret);
		goto err_vfree;
	}

	ts->panel_nb.notifier_call = ili7807s_panel_notifier_cb;
	ili7807s_tddi_register_notifier(&ts->panel_nb);

	dev_info(dev, "ILI7807S SPI TDDI probed (%ux%u, fw=%s, irq=%d)\n",
		 ts->max_x, ts->max_y, ts->fw_name, spi->irq);

	/* Defer firmware fetch until Android /odm + ueventd are up */
	queue_delayed_work(system_long_wq, &ts->fw_work, msecs_to_jiffies(3500));
	return 0;

err_vfree:
	vfree(ts->fw_buf);
	return ret;
}

static void ili7807s_spi_remove(struct spi_device *spi)
{
	struct ili7807s_ts *ts = spi_get_drvdata(spi);

	ili7807s_tddi_unregister_notifier(&ts->panel_nb);
	cancel_delayed_work_sync(&ts->fw_work);
	cancel_work_sync(&ts->reload_work);
	ili7807s_irq_set(ts, false);
	vfree(ts->fw_buf);
}

static const struct of_device_id ili7807s_of_match[] = {
	{ .compatible = "ilitek,ili7807s" },
	{ }
};
MODULE_DEVICE_TABLE(of, ili7807s_of_match);

static const struct spi_device_id ili7807s_spi_id[] = {
	{ "ili7807s", 0 },
	{ }
};
MODULE_DEVICE_TABLE(spi, ili7807s_spi_id);

static struct spi_driver ili7807s_spi_driver = {
	.driver = {
		.name = "ilitek-ili7807s-spi",
		.of_match_table = ili7807s_of_match,
	},
	.probe = ili7807s_spi_probe,
	.remove = ili7807s_spi_remove,
	.id_table = ili7807s_spi_id,
};
module_spi_driver(ili7807s_spi_driver);

MODULE_DESCRIPTION("Ilitek ILI7807S SPI TDDI Touchscreen Driver");
MODULE_LICENSE("GPL");
