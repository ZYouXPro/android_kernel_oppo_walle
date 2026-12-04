/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MARTINI_QTEE_SHMBRIDGE_H
#define _MARTINI_QTEE_SHMBRIDGE_H

#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/types.h>

struct device;

struct qtee_shm {
	phys_addr_t paddr;
	void *vaddr;
	size_t size;
};

#define MARTINI_QTEE_INVALID_HANDLE U64_MAX

int martini_qtee_shmbridge_init(struct device *dev);
bool martini_qtee_shmbridge_contains(phys_addr_t addr, size_t size);
int qtee_shmbridge_register(phys_addr_t addr, size_t size,
			    const u32 *vmids, const u32 *perms, u32 count,
			    u32 tz_perm, u64 *handle);
int qtee_shmbridge_deregister(u64 handle);
int qtee_shmbridge_allocate_shm(size_t size, struct qtee_shm *shm);
void qtee_shmbridge_free_shm(struct qtee_shm *shm);
void qtee_shmbridge_flush_shm_buf(const struct qtee_shm *shm);

#endif
