/* SPDX-License-Identifier: GPL-2.0-only */
/* Snapshots only: hooks do not render or inspect Binder parcels. */
static bool trace_hal;
static bool trace_qseed;
static bool trace_km_audit;
#define MARTINI_HAL_KM 1U
static const char *const hal_bins[] = {
	"qseecomd", "android.hardware.keymaster@4.1-service-qti", "keystore2",
};
static const char *const hal_names[] = { "QSEED", "KM4.1", "KS2" };
static const char *const hal_devs[] = {
	"/dev/qseecom", "/dev/ion", "/dev/binder", "/dev/hwbinder", "/dev/vndbinder",
};
struct martini_hal_state {
	pid_t pid;
	u16 execs;
	u8 opened;
	int open_ret[ARRAY_SIZE(hal_devs)];
	bool exited;
	int status;
	u32 calls[3];
	u32 first[3];
	u8 km_seen;
	int km_ctor, km_reg;
};
static struct martini_hal_state hal[ARRAY_SIZE(hal_bins)];

enum qseed_slot { QSEED_BOOT, QSEED_BSG_DIR, QSEED_BSG_NODE, QSEED_RPMB, QSEED_SSD, QSEED_SLOTS };
static struct {
	char op[QSEED_SLOTS];
	int ret[QSEED_SLOTS];
	u8 cred_seen;
	int cred_ret[2];
	u16 sg_count;
	char sg_first_stage, sg_last_stage;
	int sg_first_ret, sg_last_ret;
} qseed;

void martini_qseed_path(const char *name, char op, int ret);
void martini_qseed_user_path(const char __user *name, char op, int ret);
void martini_qseed_cred(bool uid, unsigned int id, long ret);
void martini_qseed_sg(char stage, int ret);

static bool fb_is_qseed(void)
{
	return READ_ONCE(trace_qseed) &&
	       READ_ONCE(hal[0].pid) == task_tgid_nr(current) &&
	       !READ_ONCE(hal[0].exited);
}

void martini_qseed_path(const char *name, char op, int ret)
{
	unsigned long flags;
	enum qseed_slot slot;
	const char *base;

	if (!fb_is_qseed())
		return;
	base = kbasename(name);
	if (!strcmp(name, "/dev/block/bootdevice"))
		slot = QSEED_BOOT;
	else if (!strcmp(name, "/dev/ufs-bsg"))
		slot = QSEED_BSG_DIR;
	else if (!strncmp(base, "ufs-bsg", 7) && base[7] && !strncmp(name, "/dev/", 5))
		slot = QSEED_BSG_NODE;
	else if (!strcmp(base, "0:0:0:49476") || strstr(base, "rpmb"))
		slot = QSEED_RPMB;
	else if (!strcmp(base, "ssd") && !strncmp(name, "/dev/", 5))
		slot = QSEED_SSD;
	else
		return;

	raw_spin_lock_irqsave(&probe_lock, flags);
	if (fb_is_qseed()) {
		/* Keep opens over presence checks when both were observed. */
		if (qseed.op[slot] != 'O' || op == 'O') {
			qseed.op[slot] = op;
			qseed.ret[slot] = ret;
		}
	}
	raw_spin_unlock_irqrestore(&probe_lock, flags);
}

void martini_qseed_user_path(const char __user *name, char op, int ret)
{
	char path[128];
	long len;

	if (!fb_is_qseed())
		return;
	len = strncpy_from_user(path, name, sizeof(path));
	if (len >= 0 && len < sizeof(path))
		martini_qseed_path(path, op, ret);
}

void martini_qseed_cred(bool uid, unsigned int id, long ret)
{
	unsigned long flags;

	if (id != 1000 || !fb_is_qseed())
		return;
	raw_spin_lock_irqsave(&probe_lock, flags);
	if (fb_is_qseed()) {
		qseed.cred_seen |= BIT(uid);
		qseed.cred_ret[uid] = ret;
	}
	raw_spin_unlock_irqrestore(&probe_lock, flags);
}

void martini_qseed_sg(char stage, int ret)
{
	unsigned long flags;

	if (!fb_is_qseed())
		return;
	raw_spin_lock_irqsave(&probe_lock, flags);
	if (fb_is_qseed()) {
		if (!qseed.sg_count) {
			qseed.sg_first_stage = stage;
			qseed.sg_first_ret = ret;
		}
		if (qseed.sg_count != U16_MAX)
			qseed.sg_count++;
		qseed.sg_last_stage = stage;
		qseed.sg_last_ret = ret;
	}
	raw_spin_unlock_irqrestore(&probe_lock, flags);
}

static unsigned int fb_qseed_snapshot(unsigned int row)
{
	typeof(qseed) copy;
	unsigned long flags;
	unsigned int i, len;
	char *line = text[row++];
	static const char tags[] = "BDNRS";

	raw_spin_lock_irqsave(&probe_lock, flags);
	copy = qseed;
	raw_spin_unlock_irqrestore(&probe_lock, flags);
	len = scnprintf(line, TEXT_COLS, "QSEED storage");
	for (i = 0; i < QSEED_SLOTS; i++) {
		if (copy.op[i])
			len += scnprintf(line + len, TEXT_COLS - len, " %c:%c%d", tags[i], copy.op[i], copy.ret[i]);
		else
			len += scnprintf(line + len, TEXT_COLS - len, " %c:-", tags[i]);
	}
	line = text[row++];
	len = scnprintf(line, TEXT_COLS, "QSEED cred");
	for (i = 0; i < ARRAY_SIZE(copy.cred_ret); i++) {
		if (copy.cred_seen & BIT(i))
			len += scnprintf(line + len, TEXT_COLS - len, " %s:%d", i ? "uid" : "gid", copy.cred_ret[i]);
		else
			len += scnprintf(line + len, TEXT_COLS - len, " %s:-", i ? "uid" : "gid");
	}
	if (copy.sg_count)
		scnprintf(text[row++], TEXT_COLS, "QSEED SG_IO %u first:%c%d last:%c%d",
			  copy.sg_count, copy.sg_first_stage, copy.sg_first_ret,
			  copy.sg_last_stage, copy.sg_last_ret);
	else
		strscpy(text[row++], "QSEED SG_IO not observed", TEXT_COLS);
	return row;
}

void martini_hal_open(const char *name, int ret);
void martini_hal_binder(pid_t sender, const char *context, u32 code);
void martini_hal_km_checkpoint(bool registration, int result);
bool martini_hal_is_keymaster(void);

static struct martini_hal_state *fb_hal_find(pid_t pid)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(hal); i++)
		if (hal[i].pid == pid && !hal[i].exited)
			return &hal[i];
	return NULL;
}

bool martini_hal_is_keymaster(void)
{
	const struct martini_hal_state *s = &hal[MARTINI_HAL_KM];
	unsigned long flags;
	bool match;

	if (!READ_ONCE(trace_hal))
		return false;

	raw_spin_lock_irqsave(&probe_lock, flags);
	match = s->pid == task_tgid_nr(current) && !s->exited;
	raw_spin_unlock_irqrestore(&probe_lock, flags);
	return match;
}

void martini_hal_km_checkpoint(bool registration, int result)
{
	struct martini_hal_state *s;
	unsigned long flags;
	bool matched = false;

	if (!READ_ONCE(trace_km_audit))
		return;
	raw_spin_lock_irqsave(&probe_lock, flags);
	s = &hal[MARTINI_HAL_KM];
	if (s->pid == task_tgid_nr(current) && !s->exited) {
		matched = true;
		if (registration) {
			s->km_seen |= BIT(1);
			s->km_reg = result;
		} else {
			s->km_seen |= BIT(0);
			s->km_ctor = result;
		}
	}
	raw_spin_unlock_irqrestore(&probe_lock, flags);
	if (matched)
		pr_notice("MARTINI618_KM_CHECKPOINT pid=%d %s=%d\n",
			  task_tgid_nr(current), registration ? "register" : "constructed", result);
}

void martini_hal_open(const char *name, int ret)
{
	if (ret < 0 && !strncmp(current->comm, "vendor.qti.hard", 15))
		martini_composer_open(name, ret);
	struct martini_hal_state *s;
	unsigned long flags;
	unsigned int dev;

	martini_qseed_path(name, 'O', ret);
	if (!READ_ONCE(trace_hal) || strncmp(name, "/dev/", 5))
		return;
	for (dev = 0; dev < ARRAY_SIZE(hal_devs); dev++)
		if (!strcmp(name, hal_devs[dev]))
			break;
	if (dev == ARRAY_SIZE(hal_devs))
		return;
	raw_spin_lock_irqsave(&probe_lock, flags);
	s = fb_hal_find(task_tgid_nr(current));
	if (s && !(s->opened & BIT(dev))) {
		s->opened |= BIT(dev);
		s->open_ret[dev] = ret;
	}
	raw_spin_unlock_irqrestore(&probe_lock, flags);
}

void martini_hal_binder(pid_t sender, const char *context, u32 code)
{
	struct martini_hal_state *s;
	unsigned long flags;
	unsigned int bus;

	if (!READ_ONCE(trace_hal) || sender <= 1)
		return;
	if (!strcmp(context, "binder"))
		bus = 0;
	else if (!strcmp(context, "hwbinder"))
		bus = 1;
	else if (!strcmp(context, "vndbinder"))
		bus = 2;
	else
		return;
	raw_spin_lock_irqsave(&probe_lock, flags);
	s = fb_hal_find(sender);
	if (s) {
		if (!s->calls[bus])
			s->first[bus] = code;
		if (s->calls[bus] != U32_MAX)
			s->calls[bus]++;
	}
	raw_spin_unlock_irqrestore(&probe_lock, flags);
}

static void fb_hal_exec(const char *bin, pid_t pid)
{
	unsigned long flags;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(hal_bins); i++) {
		u16 count;
		bool match = !strcmp(bin, hal_bins[i]);

		if (!match && i == MARTINI_HAL_KM)
			match = !strncmp(bin, "android.hardware.keymaster@", 27);
		if (!match)
			continue;
		raw_spin_lock_irqsave(&probe_lock, flags);
		if (!i)
			memset(&qseed, 0, sizeof(qseed));
		count = hal[i].execs;
		memset(&hal[i], 0, sizeof(hal[i]));
		hal[i].pid = pid;
		hal[i].execs = count == U16_MAX ? count : count + 1;
		raw_spin_unlock_irqrestore(&probe_lock, flags);
		pr_info("MARTINI618_HAL_EXEC %s pid=%d\n", hal_names[i], pid);
		break;
	}
}

static void fb_hal_exit(pid_t pid, int status)
{
	struct martini_hal_state *s;
	const char *name = NULL;
	unsigned long flags;

	raw_spin_lock_irqsave(&probe_lock, flags);
	s = fb_hal_find(pid);
	if (s) {
		s->exited = true;
		s->status = status;
		name = hal_names[s - hal];
	}
	raw_spin_unlock_irqrestore(&probe_lock, flags);
	if (name)
		pr_info("MARTINI618_HAL_EXIT %s pid=%d status=%#x\n", name, pid, status);
}

static unsigned int fb_hal_snapshot(unsigned int row)
{
	struct martini_hal_state copy[ARRAY_SIZE(hal)];
	unsigned long flags;
	unsigned int i, dev;

	raw_spin_lock_irqsave(&probe_lock, flags);
	memcpy(copy, hal, sizeof(copy));
	raw_spin_unlock_irqrestore(&probe_lock, flags);
	for (i = 0; i < ARRAY_SIZE(copy); i++) {
		const struct martini_hal_state *s = &copy[i];
		static const char tags[] = "QIBHV";
		char result[12];
		char *line = text[row++];
		unsigned int len;

		if (!s->pid) {
			scnprintf(line, TEXT_COLS, "%s not executed", hal_names[i]);
			continue;
		}
		if (s->exited)
			scnprintf(result, sizeof(result), "%s:%d", s->status & 0x7f ? "sig" : "exit",
				  s->status & 0x7f ? s->status & 0x7f : (s->status >> 8) & 0xff);
		else
			strscpy(result, "noexit", sizeof(result));
		len = scnprintf(line, TEXT_COLS, "%s %d #%u %s", hal_names[i], s->pid, s->execs, result);
		for (dev = 0; dev < ARRAY_SIZE(hal_devs); dev++) {
			if (s->opened & BIT(dev))
				len += scnprintf(line + len, TEXT_COLS - len, " %c:%d", tags[dev], s->open_ret[dev]);
			else
				len += scnprintf(line + len, TEXT_COLS - len, " %c:-", tags[dev]);
		}
		scnprintf(text[row++], TEXT_COLS, "  SM B:%u/%x H:%u/%x V:%u/%x",
				  s->calls[0], s->first[0], s->calls[1], s->first[1], s->calls[2], s->first[2]);
		if (i == MARTINI_HAL_KM && READ_ONCE(trace_km_audit)) {
			char ctor[12] = "-", registration[12] = "-";

			if (s->km_seen & BIT(0))
				scnprintf(ctor, sizeof(ctor), "%d", s->km_ctor);
			if (s->km_seen & BIT(1))
				scnprintf(registration, sizeof(registration), "%d", s->km_reg);
			scnprintf(text[row++], TEXT_COLS, "  KM ctor:%s reg:%s", ctor, registration);
		}
	}
	return row;
}
