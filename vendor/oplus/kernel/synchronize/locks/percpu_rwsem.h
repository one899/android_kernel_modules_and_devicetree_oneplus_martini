// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2020-2022 Oplus. All rights reserved.
 */

#ifndef __OPLUS_PERCPU_RWSEM_H__
#define __OPLUS_PERCPU_RWSEM_H__

#include <linux/percpu-rwsem.h>

enum pcpu_rwsem_writer_state {
	PCPU_RWSEM_WRITER_NOT_OWNED = 0,
	PCPU_RWSEM_WRITER_OWNED,
	PCPU_RWSEM_WRITER_ATTEMPTING,
};

/*
 * Default timeouts are in ms. Runtime global thresholds are stored in jiffies.
 */
enum pcpu_rwsem_timeout_default_ms {
	PCPU_RWSEM_TIMEOUT_NORMAL_DEFAULT_MS = 64,
	PCPU_RWSEM_TIMEOUT_UX_DEFAULT_MS = 8,
	PCPU_RWSEM_TIMEOUT_RT_DEFAULT_MS = 0,
};

enum pcpu_rwsem_process_type {
	PCPU_RWSEM_PROCESS_NORMAL = 0,
	PCPU_RWSEM_PROCESS_UX,
	PCPU_RWSEM_PROCESS_RT,
	PCPU_RWSEM_PROCESS_MAX,
};

extern unsigned long pcpu_rwsem_timeout_thresholds[PCPU_RWSEM_PROCESS_MAX];

#define PCPU_RWSEM_WRITER_STATE_BITS		(2UL)
#define PCPU_RWSEM_WRITER_STATE_MASK		((1UL << PCPU_RWSEM_WRITER_STATE_BITS) - 1)
#define PCPU_RWSEM_TIMEOUT_JIFFIES_MASK		(~0UL >> PCPU_RWSEM_WRITER_STATE_BITS)
#define PCPU_RWSEM_RESET_JIFFIES		(0UL)

#define pcpu_rwsem_oemdata_state(data)					\
	((enum pcpu_rwsem_writer_state)((data) & PCPU_RWSEM_WRITER_STATE_MASK))

#define pcpu_rwsem_oemdata_jiffies(data)				\
	(((data) >> PCPU_RWSEM_WRITER_STATE_BITS) & PCPU_RWSEM_TIMEOUT_JIFFIES_MASK)

static inline void pcpu_rwsem_oemdata_pack(struct percpu_rw_semaphore *sem,
					   enum pcpu_rwsem_writer_state state,
					   unsigned long timeout_jiffies)
{
	WRITE_ONCE(sem->android_oem_data1,
		   ((timeout_jiffies & PCPU_RWSEM_TIMEOUT_JIFFIES_MASK)
			<< PCPU_RWSEM_WRITER_STATE_BITS) |
		   ((unsigned long)state & PCPU_RWSEM_WRITER_STATE_MASK));
}

static inline void pcpu_rwsem_oemdata_set_state(struct percpu_rw_semaphore *sem,
						enum pcpu_rwsem_writer_state state)
{
	WRITE_ONCE(sem->android_oem_data1,
		   (sem->android_oem_data1 & ~PCPU_RWSEM_WRITER_STATE_MASK) |
		   ((unsigned long)state & PCPU_RWSEM_WRITER_STATE_MASK));
}

static inline void pcpu_rwsem_oemdata_set_jiffies(struct percpu_rw_semaphore *sem,
						  unsigned long timeout_jiffies)
{
	WRITE_ONCE(sem->android_oem_data1,
		   (sem->android_oem_data1 & PCPU_RWSEM_WRITER_STATE_MASK) |
		   ((timeout_jiffies & PCPU_RWSEM_TIMEOUT_JIFFIES_MASK)
			<< PCPU_RWSEM_WRITER_STATE_BITS));
}

static inline enum pcpu_rwsem_writer_state
pcpu_rwsem_oemdata_get_state(struct percpu_rw_semaphore *sem)
{
	return pcpu_rwsem_oemdata_state(READ_ONCE(sem->android_oem_data1));
}

static inline unsigned long
pcpu_rwsem_oemdata_get_jiffies(struct percpu_rw_semaphore *sem)
{
	return pcpu_rwsem_oemdata_jiffies(READ_ONCE(sem->android_oem_data1));
}

#define per_cpu_sum(var)						\
({									\
	typeof(var) __sum = 0;						\
	int cpu;							\
	compiletime_assert_atomic_type(__sum);				\
	for_each_possible_cpu(cpu)					\
		__sum += per_cpu(var, cpu);				\
	__sum;								\
})

void register_percpu_rwsem_vendor_hooks(void);
void unregister_percpu_rwsem_vendor_hooks(void);

#endif /* __OPLUS_PERCPU_RWSEM_H__ */
