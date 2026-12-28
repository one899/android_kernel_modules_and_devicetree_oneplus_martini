/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MARTINI_SMCINVOKE_SHMBRIDGE_H
#define _MARTINI_SMCINVOKE_SHMBRIDGE_H

#include <linux/types.h>
#include <linux/firmware/qcom/qcom_scm.h>

#ifndef PERM_READ
#define PERM_READ QCOM_SCM_PERM_READ
#endif
#ifndef PERM_WRITE
#define PERM_WRITE QCOM_SCM_PERM_WRITE
#endif

struct qtee_shm {
	phys_addr_t paddr;
	void *vaddr;
	size_t size;
};

int smci_shmbridge_init(struct device *dev);
bool qtee_shmbridge_is_enabled(void);
int qtee_shmbridge_register(phys_addr_t paddr, size_t size,
			    const u32 *vmids, const u32 *perms, u32 nelems,
			    u32 tz_perm, u64 *handle);
int qtee_shmbridge_deregister(u64 handle);
int qtee_shmbridge_allocate_shm(size_t size, struct qtee_shm *shm);
void qtee_shmbridge_free_shm(struct qtee_shm *shm);
void qtee_shmbridge_flush_shm_buf(const struct qtee_shm *shm);
void qtee_shmbridge_inv_shm_buf(const struct qtee_shm *shm);

#endif
