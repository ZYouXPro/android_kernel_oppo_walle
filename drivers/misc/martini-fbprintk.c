// SPDX-License-Identifier: GPL-2.0-only
/* Martini RAM diagnostic, adapted from the op66 splash framebuffer console. */
#define pr_fmt(fmt) "martini-fb: " fmt

#include <linux/atomic.h>
#include <linux/binfmts.h>
#include <linux/cma.h>
#include <linux/font.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/kmsg_dump.h>
#include <linux/memblock.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/delay.h>
#include <linux/printk.h>
#include <linux/reboot.h>
#include <linux/sched/debug.h>
#include <linux/sched/signal.h>
#include <linux/sizes.h>
#include <linux/spinlock.h>
#include <linux/timekeeping.h>
#include <linux/utsname.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <trace/events/initcall.h>
#include <trace/events/sched.h>
#include <asm/cacheflush.h>

/* Experimental linear 32-bit layout within the verified splash carveout. */
#define FB_WIDTH	1080U
#define FB_HEIGHT	2400U
#define FB_STRIDE	(FB_WIDTH * sizeof(u32))
#define FB_BYTES	(FB_STRIDE * FB_HEIGHT)
#define SPLASH_SIZE	0x02300000U
#define GLYPH_W		8U
#define GLYPH_H		16U
#define SCALE		2U
#define TEXT_COLS	64U
#define HEADER_ROWS	40U
#define HAL_TRACE_ROWS	10U
#define BOOT_LOG_ROWS	14U
#define F2FS_ERROR_ROWS	2U
#define BOOT_LOG_SCAN	4096U
#define TEXT_X		24U
#define TEXT_Y		112U
#define BOTTOM_MARGIN	16U
#define TEXT_ROWS	((FB_HEIGHT - TEXT_Y - BOTTOM_MARGIN) / (GLYPH_H * SCALE))
#define TEXT_END	(TEXT_Y + TEXT_ROWS * GLYPH_H * SCALE)
#define BLACK		0xff000000U

void martini_qseed_branch_line(unsigned int row, char *line, size_t len);
#define FIRST_DELAY_MS	250U
#define REPEAT_MS	500U

static const struct font_desc *splash_font;
static u8 *splash_ram;
static u8 __iomem *splash_wc;
static u8 *fbdev_ram;
static u32 fbdev_stride;
static u32 fbdev_height;
static bool drm_owned;
static DEFINE_RAW_SPINLOCK(comp_lock);
static u32 comp_ioctl_cnt;
static u32 comp_ioctl_nr[8];
static int comp_ioctl_ret[8];
static u8 comp_ioctl_idx;
static char comp_open_fail[6][56];
static int comp_open_ret[6];
static u8 comp_open_idx;
static u32 comp_open_cnt;
static pid_t comp_tgid;
#define COMP_LOG_LINES 22U
static char comp_logs[COMP_LOG_LINES][TEXT_COLS];
static u32 comp_log_cnt;

void martini_fb_bind_fbdev(void *vaddr, u32 stride, u32 height);
void martini_fb_stop_for_drm(void);
void martini_composer_ioctl(unsigned int nr, int ret);
void martini_composer_log(const u8 *data, size_t len);
static void martini_composer_open(const char *name, int ret);

void martini_fb_bind_fbdev(void *vaddr, u32 stride, u32 height)
{
	if (!vaddr || stride < FB_STRIDE || height < 1200)
		return;
	fbdev_stride = stride;
	fbdev_height = height;
	smp_wmb();
	WRITE_ONCE(fbdev_ram, vaddr);
}

void martini_fb_stop_for_drm(void)
{
	WRITE_ONCE(drm_owned, true);
}

void martini_composer_ioctl(unsigned int nr, int ret)
{
	unsigned long flags;
	u8 slot;
	pid_t tgid = READ_ONCE(comp_tgid);

	if (!tgid || task_tgid_nr(current) != tgid)
		return;
	raw_spin_lock_irqsave(&comp_lock, flags);
	slot = comp_ioctl_idx & 7;
	comp_ioctl_nr[slot] = nr;
	comp_ioctl_ret[slot] = ret;
	comp_ioctl_idx++;
	comp_ioctl_cnt++;
	raw_spin_unlock_irqrestore(&comp_lock, flags);
}

void martini_composer_log(const u8 *data, size_t len)
{
	unsigned long flags;
	pid_t tgid = READ_ONCE(comp_tgid);
	char line[TEXT_COLS];
	size_t pos = 0, i;
	u8 prio;
	const char *pchar = "??VDIWEF";

	if (!tgid || task_tgid_nr(current) != tgid || len <= 13)
		return;
	/* android_log_header_t is 11 bytes: id(1), tid(2), sec(4), nsec(4) */
	if (data[0] > 7)
		return;
	prio = data[11];
	if (prio < 2 || prio > 7)
		return;
	line[pos++] = pchar[prio];
	line[pos++] = ' ';
	for (i = 12; i < len && pos < TEXT_COLS - 1; i++) {
		unsigned char c = data[i];
		if (c == 0) {
			if (i + 1 < len && data[i + 1] != 0 && pos < TEXT_COLS - 2) {
				line[pos++] = ':';
				line[pos++] = ' ';
			}
			continue;
		}
		if (c == '\n' || c == '\r')
			c = ' ';
		if (c >= ' ' && c <= '~')
			line[pos++] = c;
	}
	line[pos] = '\0';
	if (pos <= 2)
		return;
	raw_spin_lock_irqsave(&comp_lock, flags);
	memcpy(comp_logs[comp_log_cnt % COMP_LOG_LINES], line, sizeof(line));
	comp_log_cnt++;
	raw_spin_unlock_irqrestore(&comp_lock, flags);
}

static void martini_composer_open(const char *name, int ret)
{
	unsigned long flags;
	u8 slot;
	pid_t tgid = READ_ONCE(comp_tgid);

	if (!tgid || task_tgid_nr(current) != tgid || ret >= 0 || !name)
		return;
	if (!strncmp(name, "/odm/lib", 8) || !strncmp(name, "/vendor/lib", 11) ||
	    !strncmp(name, "/system/lib", 11) || !strncmp(name, "/apex/", 6))
		return;
	raw_spin_lock_irqsave(&comp_lock, flags);
	slot = comp_open_idx % 6;
	strscpy(comp_open_fail[slot], name, sizeof(comp_open_fail[slot]));
	comp_open_ret[slot] = ret;
	comp_open_idx++;
	comp_open_cnt++;
	raw_spin_unlock_irqrestore(&comp_lock, flags);
}
static u32 scanline[FB_WIDTH];
static char logbuf[SZ_8K];
static char text[TEXT_ROWS][TEXT_COLS];
static atomic_t drawing = ATOMIC_INIT(0);
static bool panicked;
static initcall_t active_initcall;
static bool pid1_exec;
static bool trace_on_screen;
static DEFINE_RAW_SPINLOCK(probe_lock);
static char probe_phase[TEXT_COLS], probe_device[TEXT_COLS], clock_warning[TEXT_COLS];
static char tlmm_stage[TEXT_COLS];
static char peripheral_stage[HEADER_ROWS - 7][TEXT_COLS];
static bool compact_keep[HEADER_ROWS];
/* Accessed only while holding drawing. Keep these across refreshes. */
static u64 boot_log_seq;
static char boot_log[BOOT_LOG_ROWS][TEXT_COLS + 1];
static char first_f2fs_error[F2FS_ERROR_ROWS * TEXT_COLS + 1];
static bool boot_log_usb_ready;
static bool boot_log_has_cause;

#include "martini-hal-trace.inc"

static bool trace_branch;

void martini_probe_note(unsigned int row, const char *stage, const char *name, int ret);
static void draw_checkpoint(const char *phase, initcall_t fn, int ret);

static void fb_initcall_start(void *data, initcall_t fn)
{
	if (task_pid_nr(current) == 1) {
		WRITE_ONCE(active_initcall, fn);
		if (trace_on_screen)
			draw_checkpoint("CALL", fn, 0);
	}
}

static void fb_initcall_finish(void *data, initcall_t fn, int ret)
{
	if (task_pid_nr(current) == 1 && READ_ONCE(active_initcall) == fn) {
		WRITE_ONCE(active_initcall, NULL);
		if (trace_on_screen)
			draw_checkpoint("RET", fn, ret);
	}
}

static void fb_process_exec(void *data, struct task_struct *task,
			    pid_t old_pid, struct linux_binprm *bprm)
{
	if (!strcmp(kbasename(bprm->filename), "vendor.qti.hardware.display.composer-service"))
		WRITE_ONCE(comp_tgid, task_tgid_nr(task));
	if (task_pid_nr(task) == 1) {
		WRITE_ONCE(pid1_exec, true);
		if (trace_on_screen)
			draw_checkpoint("EXEC", NULL, 0);
	} else if (!strcmp(task->comm, "adbd")) {
		martini_probe_note(12, "ADB exec", "adbd", task_pid_nr(task));
	} else if (READ_ONCE(trace_hal)) {
		fb_hal_exec(kbasename(bprm->filename), task_tgid_nr(task));
	} else if (trace_on_screen && of_property_present(of_root, "oneplus,martini-qsee-query")) {
		const char *bin = kbasename(bprm->filename);

		if (!strcmp(bin, "qseecomd"))
			martini_probe_note(35, "HAL exec", "qseecomd", task_pid_nr(task));
		else if (!strcmp(bin, "android.hardware.keymaster@4.1-service-qti"))
			martini_probe_note(12, "HAL exec", "keymaster-4.1", task_pid_nr(task));
		else if (!strcmp(bin, "keystore2"))
			martini_probe_note(13, "HAL exec", "keystore2", task_pid_nr(task));
	}
}

static void fb_ion_worker_exit(void *data, struct task_struct *task, bool group_dead)
{
	int status;

	if (!group_dead)
		return;
	status = READ_ONCE(task->exit_code);
	if (trace_on_screen && !strcmp(task->comm, "fsck.f2fs"))
		pr_notice("fsck.f2fs exit=%u signal=%u\n",
			  (status >> 8) & 0xff, status & 0x7f);
	if (READ_ONCE(trace_hal))
		fb_hal_exit(task_tgid_nr(task), status);
	if (task_ppid_nr(task) != 1 || strcmp(task->comm, "martini-ion-fd"))
		return;
	if (status & 0x7f)
		martini_probe_note(20, "ION fd", "signal", status & 0x7f);
	else
		martini_probe_note(20, "ION fd", "exit", (status >> 8) & 0xff);
}

static void __init track_boot_stage(void)
{
	bool ion_fd_trace = trace_on_screen &&
			    of_property_present(of_root, "oneplus,martini-ion-fd-check");
	int ret;

	ret = register_trace_initcall_finish(fb_initcall_finish, NULL);
	if (!ret) {
		ret = register_trace_initcall_start(fb_initcall_start, NULL);
		if (ret)
			unregister_trace_initcall_finish(fb_initcall_finish, NULL);
	}
	if (ret)
		pr_warn("initcall trace unavailable (%d)\n", ret);
	ret = register_trace_sched_process_exec(fb_process_exec, NULL);
	if (ret)
		pr_warn("PID 1 exec trace unavailable (%d)\n", ret);
	if (trace_hal || ion_fd_trace) {
		ret = register_trace_sched_process_exit(fb_ion_worker_exit, NULL);
		if (ret)
			pr_warn("process exit trace unavailable (%d)\n", ret);
		if (ion_fd_trace)
			martini_probe_note(20, "ION fd", ret ? "trace error" : "pending", ret);
	}
}

static void blit_scanline(unsigned int y, unsigned int repeat)
{
	u8 *fb = READ_ONCE(fbdev_ram);

	if (fb && READ_ONCE(drm_owned))
		return;
	for (; repeat; repeat--, y++) {
		if (fb) {
			if (y < 1200)
				memcpy(fb + (size_t)y * fbdev_stride, scanline, sizeof(scanline));
		} else if (splash_ram) {
			memcpy(splash_ram + (size_t)y * FB_STRIDE, scanline, sizeof(scanline));
		} else {
			memcpy_toio(splash_wc + (size_t)y * FB_STRIDE, scanline, sizeof(scanline));
		}
	}
}

static void render_row(unsigned int row, const char *line)
{
	const u8 *font = splash_font->data;
	unsigned int gy, col, gx;
	size_t len = strnlen(line, TEXT_COLS);

	memset32(scanline, BLACK, ARRAY_SIZE(scanline));
	for (gy = 0; gy < GLYPH_H; gy++) {
		for (col = 0; col < TEXT_COLS; col++) {
			unsigned char c = col < len ? line[col] : ' ';
			u8 glyph = font[c * GLYPH_H + gy];

			for (gx = 0; gx < GLYPH_W; gx++) {
				u32 pixel = glyph & BIT(7 - gx) ? U32_MAX : BLACK;
				unsigned int x = TEXT_X + (col * GLYPH_W + gx) * SCALE;

				scanline[x] = pixel;
				scanline[x + 1] = pixel;
			}
		}
		blit_scanline(TEXT_Y + (row * GLYPH_H + gy) * SCALE, SCALE);
	}
}

static void draw_status_row(unsigned int row, const char *line)
{
	render_row(row, line);
	if (splash_ram) {
		unsigned long start = (unsigned long)splash_ram +
				      (TEXT_Y + row * GLYPH_H * SCALE) * FB_STRIDE;

		dcache_clean_poc(start, start + GLYPH_H * SCALE * FB_STRIDE);
	}
	/* Publish the complete row before the driver runs. */
	wmb();
}

void martini_probe_note(unsigned int row, const char *stage, const char *name, int ret)
{
	char line[TEXT_COLS];
	char *record;
	unsigned long flags;

	if (!READ_ONCE(trace_on_screen) || row < 3 || row >= HEADER_ROWS)
		return;
	switch (row) {
	case 3:
		record = probe_phase;
		break;
	case 4:
		record = probe_device;
		break;
	case 5:
		record = clock_warning;
		break;
	case 6:
		record = tlmm_stage;
		break;
	default:
		record = peripheral_stage[row - 7];
		break;
	}
	if (!strcmp(stage, "DWC3 ID") || !strcmp(stage, "ICE version") ||
	    !strcmp(stage, "QSEE version"))
		scnprintf(line, sizeof(line), "%s %08x %s", stage, (u32)ret, name);
	else
		scnprintf(line, sizeof(line), "%s %s %d", stage, name, ret);
	raw_spin_lock_irqsave(&probe_lock, flags);
	strscpy(record, line, TEXT_COLS);
	if (READ_ONCE(trace_hal)) {
		/* Keep new activity and failures, not passed board checks. */
		compact_keep[row] = row == 14 || row == 15 || row == 26 || row == 27 ||
			(row == 28 && strcmp(name, "misc register")) ||
			(row >= 29 && row <= 34) ||
			(row >= 36 && row <= 39 && READ_ONCE(trace_km_audit)) ||
			(row != 5 && row != 11 && ret < 0 &&
			 strcmp(stage, "ICE version") && strcmp(stage, "QSEE version") &&
			 strcmp(stage, "DWC3 ID")) ||
			(row == 20 && ret != 0) ||
			(row == 16 && strcmp(name, "v3.2.0")) ||
			(row == 21 && !strcmp(stage, "QSEE version") && (u32)ret != 0x01402000);
	}
	raw_spin_unlock_irqrestore(&probe_lock, flags);
	/* Clock warnings can run with the clock enable lock held. */
	if (row == 5 || READ_ONCE(trace_hal) || READ_ONCE(panicked) ||
	    atomic_cmpxchg(&drawing, 0, 1))
		return;
	draw_status_row(row, line);
	atomic_set_release(&drawing, 0);
}

static void draw_checkpoint(const char *phase, initcall_t fn, int ret)
{
	char line[TEXT_COLS];

	if (READ_ONCE(panicked) || atomic_cmpxchg(&drawing, 0, 1))
		return;
	if (fn)
		scnprintf(line, sizeof(line), "%s %ps (%d)", phase, fn, ret);
	else
		scnprintf(line, sizeof(line), "%s PID 1", phase);
	draw_status_row(2, line);
	atomic_set_release(&drawing, 0);
}

static void render_text(unsigned int header_rows, unsigned int first_log_row)
{
	unsigned int row;

	memset32(scanline, BLACK, ARRAY_SIZE(scanline));
	blit_scanline(0, TEXT_Y);
	blit_scanline(TEXT_END, FB_HEIGHT - TEXT_END);
	for (row = 0; row < TEXT_ROWS; row++) {
		unsigned int source = row < header_rows ? row : first_log_row + row - header_rows;

		render_row(row, source < TEXT_ROWS ? text[source] : "");
	}
	if (splash_ram)
		dcache_clean_poc((unsigned long)splash_ram, (unsigned long)splash_ram + FB_BYTES);
	/* Order the framebuffer stores before returning from the snapshot. */
	wmb();
}

static unsigned int boot_log_snapshot(unsigned int row, struct kmsg_dump_iter end)
{
	struct kmsg_dump_iter reader = end;
	char record[384];
	unsigned int scanned, i;
	size_t len;

	reader.cur_seq = max(reader.cur_seq, boot_log_seq);
	for (scanned = 0; scanned < BOOT_LOG_SCAN && reader.cur_seq < end.next_seq; scanned++) {
		const char *msg, *status;

		if (!kmsg_dump_get_line(&reader, false, record, sizeof(record) - 1, &len))
			break;
		record[len] = '\0';
		if (!boot_log[4][0]) {
			msg = strstr(record, "device-mapper: default-key:");
			if (msg)
				strscpy(boot_log[4], msg, sizeof(boot_log[4]));
		}
		msg = strstr(record, "F2FS-fs");
		if (!msg)
			msg = strstr(record, "f2fs: Unknown parameter");
		if (!first_f2fs_error[0] && msg &&
		    (strstr(msg, "corrupt") || strstr(msg, "fsck") ||
		     strstr(msg, "failed") || strstr(msg, "Failed") ||
		     strstr(msg, "error") || strstr(msg, "invalid") ||
		     strstr(msg, "Invalid") || strstr(msg, "unsupported ColorOS") ||
		     strstr(msg, "Unknown parameter"))) {
			strscpy(first_f2fs_error, msg, sizeof(first_f2fs_error));
			first_f2fs_error[strcspn(first_f2fs_error, "\n")] = '\0';
		}
		msg = strstr(record, "MARTINI618 data mount result ");
		if (msg && !boot_log[5][0] && !strstr(msg, "ret=0\n"))
			strscpy(boot_log[5], msg + sizeof("MARTINI618 ") - 1, sizeof(boot_log[5]));
		msg = strstr(record, "MARTINI618 data mount ");
		if (msg)
			strscpy(boot_log[6], msg + sizeof("MARTINI618 ") - 1, sizeof(boot_log[6]));
		msg = strstr(record, "MARTINI618 F2FS get_tree ");
		if (msg && !boot_log[7][0])
			strscpy(boot_log[7], msg + sizeof("MARTINI618 ") - 1, sizeof(boot_log[7]));
		msg = strstr(record, "fsck.f2fs exit=");
		if (msg)
			strscpy(boot_log[8], msg, sizeof(boot_log[8]));
		msg = strstr(record, "MARTINI618 userdata write blocked");
		if (msg)
			strscpy(boot_log[9], msg + sizeof("MARTINI618 ") - 1, sizeof(boot_log[9]));
		msg = strstr(record, "MARTINI618 F2FS ColorOS 48-byte inode accepted");
		if (msg && !boot_log[10][0])
			strscpy(boot_log[10], msg + sizeof("MARTINI618 ") - 1, sizeof(boot_log[10]));
		msg = strstr(record, "MARTINI618 F2FS disk audit ");
		if (msg)
			strscpy(boot_log[10], msg + sizeof("MARTINI618 ") - 1, sizeof(boot_log[10]));
		msg = strstr(record, "MARTINI618 F2FS disk layouts ");
		if (msg)
			strscpy(boot_log[13], msg + sizeof("MARTINI618 ") - 1, sizeof(boot_log[13]));
		msg = strstr(record, "MARTINI618 F2FS add-key ");
		if (msg && (!boot_log[11][0] || !strstr(msg, "ret=0\n")))
			strscpy(boot_log[11], msg + sizeof("MARTINI618 ") - 1, sizeof(boot_log[11]));
		msg = strstr(record, "MARTINI618 USB ");
		if (msg)
			strscpy(boot_log[12], msg + sizeof("MARTINI618 ") - 1, sizeof(boot_log[12]));
		msg = strstr(record, "USB CDC printk-ring gadget ready");
		if (msg) {
			boot_log_usb_ready = true;
			strscpy(boot_log[0], msg, sizeof(boot_log[0]));
		} else if (!boot_log_usb_ready) {
			msg = strstr(record, "UDC core: g_serial:");
			if (msg)
				strscpy(boot_log[0], msg, sizeof(boot_log[0]));
		}

		msg = strstr(record, "init: ");
		if (!msg)
			continue;
		msg += sizeof("init: ") - 1;
		if (strstarts(msg, "Service '")) {
			status = strstr(msg, "exited with status ");
			if (!boot_log_has_cause && !strstr(msg, "received SIGTERM") &&
			    (strstr(msg, "received signal") || strstr(msg, "received SIG") ||
			     (status && status[sizeof("exited with status ") - 1] != '0'))) {
				if (strstarts(msg, "Service 'keystore2'")) {
					if (!boot_log[1][0])
						strscpy(boot_log[1], msg, sizeof(boot_log[1]));
				} else {
					strscpy(boot_log[2], msg, sizeof(boot_log[2]));
				}
			}
		}
		if (strstarts(msg, "Received sys.powerctl=") &&
		    !strstarts(boot_log[3], "Received sys.powerctl=")) {
			strscpy(boot_log[3], msg, sizeof(boot_log[3]));
			boot_log_has_cause = true;
		} else if (strstr(msg, "critical process") || strstr(msg, "critical service") ||
		    strstr(msg, "reboot_on_failure") || strstarts(msg, "Rebooting into")) {
			if (!boot_log_has_cause)
				strscpy(boot_log[3], msg, sizeof(boot_log[3]));
			boot_log_has_cause = true;
		} else if (!boot_log_has_cause &&
			   (strstarts(msg, "Reboot requested") || strstarts(msg, "Reboot start"))) {
			strscpy(boot_log[3], msg, sizeof(boot_log[3]));
		}
	}
	boot_log_seq = reader.cur_seq;

	for (i = 0; i < ARRAY_SIZE(boot_log); i++) {
		char *newline = strchr(boot_log[i], '\n');

		if (newline)
			*newline = '\0';
		if (boot_log[i][0] && (i != 6 || strcmp(boot_log[5], boot_log[6])))
			memcpy(text[row++], boot_log[i], TEXT_COLS);
	}
	for (i = 0, len = strlen(first_f2fs_error); i < len; i += TEXT_COLS)
		memcpy(text[row++], first_f2fs_error + i, min_t(size_t, TEXT_COLS, len - i));
	return row;
}

/* Print the youngest rows in chronological order, wrapping long messages. */
static void snapshot(const char *stage)
{
	struct kmsg_dump_iter iter;
	initcall_t fn;
	size_t len = 0, end, start, line_len;
	unsigned int row, header_rows = 3;
	unsigned long flags;

	if (atomic_cmpxchg(&drawing, 0, 1))
		return;

	memset(text, 0, sizeof(text));
	scnprintf(text[0], sizeof(text[0]), "MARTINI618 FB  %s  %llums", stage,
		  (unsigned long long)(ktime_get_boot_fast_ns() / NSEC_PER_MSEC));
	strscpy(text[1], init_utsname()->release, sizeof(text[1]));
	fn = READ_ONCE(active_initcall);
	if (READ_ONCE(pid1_exec))
		strscpy(text[2], "PID 1: exec reached", sizeof(text[2]));
	else if (fn)
		scnprintf(text[2], sizeof(text[2]), "initcall active: %ps", fn);
	else
		strscpy(text[2], "PID 1: in kernel, no active initcall", sizeof(text[2]));

	kmsg_dump_rewind(&iter);
	if (READ_ONCE(trace_on_screen)) {
		raw_spin_lock_irqsave(&probe_lock, flags);
		strscpy(text[3], probe_phase, TEXT_COLS);
		strscpy(text[4], probe_device, TEXT_COLS);
		strscpy(text[5], clock_warning, TEXT_COLS);
		strscpy(text[6], tlmm_stage, TEXT_COLS);
		for (row = 7; row < HEADER_ROWS; row++)
			strscpy(text[row], peripheral_stage[row - 7], TEXT_COLS);
		for (row = 3; row < HEADER_ROWS; row++)
			if (text[row][0] && (!READ_ONCE(trace_hal) || compact_keep[row])) {
				if (header_rows != row)
					memcpy(text[header_rows], text[row], TEXT_COLS);
				header_rows++;
			}
		raw_spin_unlock_irqrestore(&probe_lock, flags);
		header_rows = boot_log_snapshot(header_rows, iter);
	}
	if (READ_ONCE(trace_hal) && !READ_ONCE(panicked))
		header_rows = fb_hal_snapshot(header_rows);
	if (READ_ONCE(trace_qseed) && !READ_ONCE(panicked))
		header_rows = fb_qseed_snapshot(header_rows);
	if (READ_ONCE(trace_branch)) {
		martini_qseed_branch_line(0, text[header_rows++], TEXT_COLS);
		martini_qseed_branch_line(1, text[header_rows++], TEXT_COLS);
		martini_qseed_branch_line(2, text[header_rows++], TEXT_COLS);
		martini_qseed_branch_line(3, text[header_rows++], TEXT_COLS);
	}

	if (READ_ONCE(fbdev_ram) && !READ_ONCE(panicked)) {
		unsigned long cflags;
		struct task_struct *t;
		unsigned long wchan = 0;
		pid_t cpid = 0;
		u32 icnt, ocnt;
		u8 iidx, oidx, k;
		u32 inr[8];
		int iret[8], oret[6];
		char ofail[6][56];

		u32 lcnt, lstart, li;
		static char lcopy[COMP_LOG_LINES][TEXT_COLS];

		cpid = READ_ONCE(comp_tgid);
		if (cpid) {
			rcu_read_lock();
			t = find_task_by_vpid(cpid);
			if (t)
				wchan = get_wchan(t);
			rcu_read_unlock();
		}

		raw_spin_lock_irqsave(&comp_lock, cflags);
		icnt = comp_ioctl_cnt; iidx = comp_ioctl_idx;
		memcpy(inr, comp_ioctl_nr, sizeof(inr));
		memcpy(iret, comp_ioctl_ret, sizeof(iret));
		ocnt = comp_open_cnt; oidx = comp_open_idx;
		memcpy(ofail, comp_open_fail, sizeof(ofail));
		memcpy(oret, comp_open_ret, sizeof(oret));
		lcnt = comp_log_cnt;
		memcpy(lcopy, comp_logs, sizeof(lcopy));
		raw_spin_unlock_irqrestore(&comp_lock, cflags);

		header_rows = 3;
		scnprintf(text[header_rows++], TEXT_COLS, "COMP pid=%d wchan=%ps logs=%u", cpid, (void *)wchan, lcnt);
		scnprintf(text[header_rows++], TEXT_COLS, "DRM io=%u opf=%u last:%x:%d %x:%d %x:%d",
			  icnt, ocnt,
			  inr[(iidx + 5) & 7], iret[(iidx + 5) & 7],
			  inr[(iidx + 6) & 7], iret[(iidx + 6) & 7],
			  inr[(iidx + 7) & 7], iret[(iidx + 7) & 7]);
		for (k = 0; k < 4 && k < ocnt; k++) {
			u8 idx = (oidx - 1 - k + 60) % 6;
			scnprintf(text[header_rows++], TEXT_COLS, "OP(%d) %s", oret[idx], ofail[idx]);
		}
		lstart = lcnt > COMP_LOG_LINES ? lcnt - COMP_LOG_LINES : 0;
		for (li = lstart; li < lcnt && header_rows < 33; li++)
			strscpy(text[header_rows++], lcopy[li % COMP_LOG_LINES], TEXT_COLS);
	}

	kmsg_dump_get_buffer(&iter, false, logbuf, sizeof(logbuf), &len);
	end = len;
	row = READ_ONCE(fbdev_ram) ? 33U : TEXT_ROWS;
	while (end && row > header_rows) {
		while (end && logbuf[end - 1] == '\n')
			end--;
		start = end;
		while (start && logbuf[start - 1] != '\n')
			start--;
		while (end > start && row > header_rows) {
			line_len = (end - start - 1) % TEXT_COLS + 1;
			row--;
			for (size_t i = 0; i < line_len; i++) {
				unsigned char c = logbuf[end - line_len + i];

				text[row][i] = c >= ' ' && c <= '~' ? c : ' ';
			}
			if (line_len < TEXT_COLS)
				text[row][line_len] = '\0';
			end -= line_len;
		}
	}
	render_text(header_rows, row);
	atomic_set_release(&drawing, 0);
}

static void martini_fb_refresh(struct work_struct *work);
static DECLARE_DELAYED_WORK(martini_fb_work, martini_fb_refresh);

static void martini_fb_refresh(struct work_struct *work)
{
	if (READ_ONCE(panicked) || READ_ONCE(drm_owned))
		return;
	snapshot("TIMER");
	schedule_delayed_work(&martini_fb_work, msecs_to_jiffies(REPEAT_MS));
}

static void martini_fb_panic(struct kmsg_dumper *dumper,
			     struct kmsg_dump_detail *detail)
{
	WRITE_ONCE(panicked, true);
	snapshot("PANIC");
	mdelay(15000);
}

static struct kmsg_dumper panic_dumper = {
	.dump = martini_fb_panic,
	.max_reason = KMSG_DUMP_EMERG,
};

static int martini_fb_reboot(struct notifier_block *nb,
			     unsigned long action, void *data)
{
	WRITE_ONCE(panicked, true);
	return NOTIFY_DONE;
}

static struct notifier_block reboot_nb = {
	.notifier_call = martini_fb_reboot,
	.priority = 255,
};

static const struct reserved_mem *__init find_splash(void)
{
	struct device_node *root;
	const struct reserved_mem *rmem = NULL;

	root = of_find_node_by_path("/reserved-memory");
	if (!root)
		return NULL;

	for_each_available_child_of_node_scoped(root, child) {
		if (of_property_read_bool(child, "reusable"))
			continue;
		if (of_node_name_eq(child, "splash_region") ||
		    of_property_match_string(child, "label", "cont_splash_region") >= 0)
			rmem = of_reserved_mem_lookup(child);
		if (rmem)
			break;
	}
	of_node_put(root);
	return rmem;
}

static int __init martini_fb_probe_init(void)
{
	const struct reserved_mem *rmem;
	struct memblock_region *region;
	phys_addr_t base, end;
	u32 project;
	int ret;

	pr_notice("MARTINI618_FB_CORE reached\n");
	bool is_sm7325 = of_machine_is_compatible("qcom,yupik") ||
			 of_machine_is_compatible("qcom,sm7325");

	if (of_property_read_u32(of_root, "oplus,dtsi_no", &project)) {
		pr_warn("MARTINI618_FB_SKIP: missing oplus,dtsi_no\n");
		return 0;
	}
	if (is_sm7325) {
		if (project != 21075 && project != 22831 && project != 21643 &&
		    project != 22813 && project != 22867) {
			pr_warn("MARTINI618_FB_SKIP: unexpected SM7325 project %u\n", project);
			return 0;
		}
	} else if (!(of_machine_is_compatible("qcom,lahaina") ||
		     (of_machine_is_compatible("oneplus,martini") &&
		      of_machine_is_compatible("qcom,sm8350"))) ||
		   project != 20820) {
		pr_warn("MARTINI618_FB_SKIP: expected Martini project 20820\n");
		return 0;
	}

	BUILD_BUG_ON(TEXT_X + TEXT_COLS * GLYPH_W * SCALE > FB_WIDTH);
	BUILD_BUG_ON(TEXT_ROWS <= HEADER_ROWS + HAL_TRACE_ROWS + BOOT_LOG_ROWS + F2FS_ERROR_ROWS + 4 ||
		     TEXT_END > FB_HEIGHT);
	BUILD_BUG_ON(SCALE != 2);
	BUILD_BUG_ON(FB_BYTES > SPLASH_SIZE);

	rmem = find_splash();
	if (!rmem ||
	    (is_sm7325 ? (rmem->base != 0xe1000000 || rmem->size < FB_BYTES) :
			 (rmem->base != 0xe4d00000 || rmem->size != SPLASH_SIZE))) {
		pr_warn("MARTINI618_FB_SKIP: unrecognized splash reservation\n");
		return 0;
	}
	base = rmem->base;
	end = base + FB_BYTES;

	splash_font = find_font("VGA8x16");
	if (!splash_font || splash_font->width != GLYPH_W ||
	    splash_font->height != GLYPH_H || splash_font->charcount < 128)
		return 0;

	if (!memblock_is_region_memory(base, FB_BYTES))
		goto skip;
	if (memblock_is_map_memory(base)) {
		/* Check the whole span, not just overlap with reserved RAM. */
		for_each_reserved_mem_region(region) {
			if (region->base <= base && region->base + region->size >= end) {
				splash_ram = phys_to_virt(base);
				break;
			}
		}
	} else {
		/* ARM64 permits WC remapping only for non-linearly mapped memory. */
		splash_wc = ioremap_wc(base, FB_BYTES);
	}
	if (!splash_ram && !splash_wc)
		goto skip;

	pr_notice("MARTINI618_FB_MAPPED %pa, %s, assumed %ux%u stride=%zu\n",
		  &base, splash_ram ? "reserved RAM" : "no-map WC",
		  FB_WIDTH, FB_HEIGHT, FB_STRIDE);
	ret = kmsg_dump_register(&panic_dumper);
	if (ret)
		pr_warn("panic snapshot unavailable (%d)\n", ret);
	register_reboot_notifier(&reboot_nb);
	trace_on_screen = of_property_present(of_root, "oneplus,martini-ram-probe") &&
			  (of_machine_is_compatible("oneplus,martini") || is_sm7325);
	WRITE_ONCE(trace_hal, trace_on_screen &&
		   of_property_present(of_root, "oneplus,martini-hal-trace"));
	WRITE_ONCE(trace_qseed, trace_hal &&
		   of_property_present(of_root, "oneplus,martini-qseed-trace"));
	WRITE_ONCE(trace_branch, trace_qseed &&
		   of_property_present(of_root, "oneplus,martini-qseed-branch"));
	WRITE_ONCE(trace_km_audit, trace_hal &&
		   of_property_present(of_root, "oneplus,martini-km-audit"));
	track_boot_stage();
	snapshot(trace_on_screen ? "EARLY NATIVE" : "EARLY STOCK");
	schedule_delayed_work(&martini_fb_work, msecs_to_jiffies(FIRST_DELAY_MS));
	return 0;
skip:
	pr_warn("MARTINI618_FB_SKIP: no safe mapping for %pa\n", &base);
	return 0;
}
core_initcall(martini_fb_probe_init);

#ifdef CONFIG_CMA
static int __init martini_cma_area(struct cma *cma, void *data)
{
	static const struct {
		const char *name;
		unsigned long size;
	} pools[] = {
		{ "qseecom_ta_region", SZ_16M },
		{ "user_contig_region", SZ_16M },
		{ "qseecom_region", SZ_16M + SZ_4M },
	};
	unsigned int *mask = data;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(pools); i++) {
		unsigned long size;
		phys_addr_t base;

		if (strcmp(cma_get_name(cma), pools[i].name))
			continue;
		size = cma_get_size(cma);
		base = cma_get_base(cma);
		if (size == pools[i].size && base && IS_ALIGNED(base, SZ_4M) &&
		    base <= 0xffffffffULL - size)
			*mask |= BIT(i);
		pr_info("CMA %s: %pa %lu MiB\n", pools[i].name, &base, size / SZ_1M);
		break;
	}
	return 0;
}

static int __init martini_cma_probe_init(void)
{
	unsigned int mask = 0;
	char name[40];

	if ((!of_machine_is_compatible("oneplus,martini") && !of_machine_is_compatible("qcom,sm7325")) ||
	    !of_property_present(of_root, "oneplus,martini-qsee-cma-probe"))
		return 0;

	/* CMA activation has finished by late_initcall; no buffer allocation. */
	cma_for_each_area(martini_cma_area, &mask);
	scnprintf(name, sizeof(name), "TA:%u user:%u QSEE:%u", !!(mask & BIT(0)),
		  !!(mask & BIT(1)), !!(mask & BIT(2)));
	martini_probe_note(17, "CMA", name, mask == 7 ? 0 : -ENODEV);
	return 0;
}
late_initcall(martini_cma_probe_init);
#endif
