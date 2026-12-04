/* SPDX-License-Identifier: GPL-2.0-only */
/* Passive checkpoints in the exact MT2110 stock Keymaster executable. */
void martini_probe_note(unsigned int row, const char *stage, const char *name, int ret);
void martini_hal_km_checkpoint(bool registration, int result);

static int martini_km_ctor_hit(struct uprobe_consumer *self, struct pt_regs *regs, __u64 *data)
{
	if (martini_keymaster_current())
		martini_hal_km_checkpoint(false, regs->regs[0] != 0);
	return 0;
}

static int martini_km_registration_hit(struct uprobe_consumer *self,
				       struct pt_regs *regs, __u64 *data)
{
	if (martini_keymaster_current())
		martini_hal_km_checkpoint(true, (s32)(u32)regs->regs[0]);
	return 0;
}

static struct {
	loff_t offset;
	u32 instruction;
	struct uprobe_consumer consumer;
	struct uprobe *handle;
} martini_km_probes[] = {
	{ .offset = 0x3984, .instruction = 0xaa0003f3,
	  .consumer.handler = martini_km_ctor_hit },
	{ .offset = 0x39d8, .instruction = 0x394003e8,
	  .consumer.handler = martini_km_registration_hit },
};

/* Called once for the verified read-only ELF, before it maps executable code. */
static void martini_km_audit_install(struct inode *inode, const u8 *image)
{
	unsigned int i;
	int ret = -EBADMSG;

	for (i = 0; i < ARRAY_SIZE(martini_km_probes); i++) {
		u32 insn;

		memcpy(&insn, image + martini_km_probes[i].offset, sizeof(insn));
		if (insn != martini_km_probes[i].instruction)
			goto report;
	}
	for (i = 0; i < ARRAY_SIZE(martini_km_probes); i++) {
		struct uprobe *uprobe;

		uprobe = uprobe_register(inode, martini_km_probes[i].offset, 0,
					 &martini_km_probes[i].consumer);
		if (IS_ERR(uprobe)) {
			ret = PTR_ERR(uprobe);
			while (i) {
				i--;
				uprobe_unregister_nosync(martini_km_probes[i].handle,
							 &martini_km_probes[i].consumer);
				martini_km_probes[i].handle = NULL;
			}
			uprobe_unregister_sync();
			goto report;
		}
		martini_km_probes[i].handle = uprobe;
	}
	ret = 0;
report:
	martini_probe_note(36, "KM hook", "stock checkpoints", ret);
}
