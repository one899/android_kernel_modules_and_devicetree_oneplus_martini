// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2020-2022 Oplus. All rights reserved.
 */

#include <linux/sched/cputime.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/list.h>
#include <linux/of.h>
#include <linux/rwsem.h>
#include <../kernel/sched/sched.h>
#include <trace/hooks/rwsem.h>
#include <trace/hooks/dtask.h>
#include <sched_assist/sa_common.h>

#include "../locking_main.h"
#ifdef CONFIG_OPLUS_LOCKING_OSQ
#include "rwsem.h"
#endif
#ifdef CONFIG_OPLUS_LOCKING_MONITOR
#include "../kern_lock_stat.h"
#endif

#define RWSEM_READER_OWNED	(1UL << 0)
#define RWSEM_RD_NONSPINNABLE	(1UL << 1)
#define RWSEM_WR_NONSPINNABLE	(1UL << 2)
#define RWSEM_NONSPINNABLE	(RWSEM_RD_NONSPINNABLE | RWSEM_WR_NONSPINNABLE)
#define RWSEM_OWNER_FLAGS_MASK	(RWSEM_READER_OWNED | RWSEM_NONSPINNABLE)

#define RWSEM_WRITER_LOCKED	(1UL << 0)
#define RWSEM_WRITER_MASK	RWSEM_WRITER_LOCKED

/*
 * Note:
 * The following macros must be the same as in kernel/locking/rwsem.c
 */
#define RWSEM_READER_SHIFT	8
#define RWSEM_READER_BIAS	(1UL << RWSEM_READER_SHIFT)
#define RWSEM_READER_MASK	(~(RWSEM_READER_BIAS - 1))
#define RWSEM_FLAG_WAITERS	(1UL << 1)
#define RWSEM_FLAG_HANDOFF	(1UL << 2)

#define rwsem_first_waiter(sem) \
	list_first_entry(&sem->wait_list, struct rwsem_waiter, list)

unsigned long long notrace sched_clock(void);

struct task_struct *rwsem_owner(struct rw_semaphore *sem)
{
	return (struct task_struct *)
		(atomic_long_read(&sem->owner) & ~RWSEM_OWNER_FLAGS_MASK);
}

static inline bool rwsem_test_oflags(struct rw_semaphore *sem, long flags)
{
	return atomic_long_read(&sem->owner) & flags;
}

bool is_rwsem_reader_owned(struct rw_semaphore *sem)
{
#if IS_ENABLED(CONFIG_DEBUG_RWSEMS)
	/*
	 * Check the count to see if it is write-locked.
	 */
	long count = atomic_long_read(&sem->count);

	if (count & RWSEM_WRITER_MASK)
		return false;
#endif
	return rwsem_test_oflags(sem, RWSEM_READER_OWNED);
}

/*
 * Return the real task structure pointer of the owner and the embedded
 * flags in the owner. pflags must be non-NULL.
 */
static inline struct task_struct *
rwsem_owner_flags(struct rw_semaphore *sem, unsigned long *pflags)
{
	unsigned long owner = atomic_long_read(&sem->owner);

	*pflags = owner & RWSEM_OWNER_FLAGS_MASK;
	return (struct task_struct *)(owner & ~RWSEM_OWNER_FLAGS_MASK);
}

static bool rwsem_list_add_ux(struct list_head *entry, struct list_head *head)
{
	struct list_head *pos = NULL;
	struct list_head *n = NULL;
	struct rwsem_waiter *waiter = NULL;
	struct rwsem_waiter *ux_waiter = NULL;
	struct task_struct *task;

	if (!entry || !head)
		return false;

	ux_waiter = (struct rwsem_waiter *)list_entry(entry, struct rwsem_waiter, list);

	list_for_each_safe(pos, n, head) {
		waiter = (struct rwsem_waiter *)list_entry(pos, struct rwsem_waiter, list);

		task = waiter->task;
		if (!task)
			continue;

		if (waiter->task->prio > MAX_RT_PRIO && !test_task_ux(waiter->task)) {
			list_add(entry, waiter->list.prev);
			ux_waiter->timeout = waiter->timeout;
			return true;
		}
	}

	list_add_tail(entry, head);
	return true;
}

static bool owner_covers_inherit_val(struct task_struct *owner, int inherit_val)
{
	int owner_ux = oplus_get_ux_state(owner) & SCHED_ASSIST_UX_MASK;
	int inherit_ux = inherit_val & SCHED_ASSIST_UX_MASK;

	if (!inherit_ux)
		return false;

	return (owner_ux & inherit_ux) == inherit_ux;
}

static int calc_inherit_val(bool is_ux, bool is_rt, struct task_struct* task)
{
	if (is_rt)
		return SA_TYPE_LIGHT;

	if (is_ux)
		return oplus_get_ux_state(task);

	return 0;
}

static void rwsem_set_inherit_ux(struct rw_semaphore *sem)
{
	bool is_ux = test_set_inherit_ux(current);
	bool is_rt = rt_prio(current->prio);
	int inherit_type;
	unsigned long flags = 0;
	struct task_struct *owner = NULL;
	bool need_inc_refs = true;

	if (is_rwsem_reader_owned(sem))
		return;
	owner = rwsem_owner_flags(sem, &flags);

	inherit_type = calc_inherit_val(is_ux, is_rt, current);

	if (!inherit_type)
		return;

	if (!owner_covers_inherit_val(owner, inherit_type)) {
		/* If ux is different, we need to inherit all kind of ux states*/
		if (test_inherit_ux(owner, INHERIT_UX_RWSEM))
			/* If the owner is inherited ux from rwsem, we don't need to increment the reference count */
			need_inc_refs = false;
		set_inherit_ux(owner, INHERIT_UX_RWSEM, oplus_get_ux_depth(current), inherit_type, need_inc_refs);
	} else if (!test_inherit_ux(owner, INHERIT_UX_RWSEM)) {
		/* If ux is the same, and the owner is not inherited ux from rwsem, we need to increment the reference count */
		inc_inherit_ux_refs(owner, INHERIT_UX_RWSEM);
	}
}

static void rwsem_unset_inherit_ux(struct rw_semaphore *sem)
{
	if (test_inherit_ux(current, INHERIT_UX_RWSEM))
		unset_inherit_ux(current, INHERIT_UX_RWSEM);
}

#ifdef RWSEM_DEBUG
static unsigned long list_count(struct list_head *list)
{
	struct list_head *pos;
	unsigned long count = 0;

	list_for_each(pos, list)
		count++;

	return count;
}

void pre_dump_waitlist(struct rwsem_waiter *curr, struct rw_semaphore *sem)
{
	struct rwsem_waiter *waiter, *tmp;
	struct task_struct *task;
	int id = 0;

	if (!curr || !sem)
		return;

	if (!test_task_ux(curr->task))
		return;

	task = curr->task;
	lk_err("DBG_RWSEM [%s$%d]: [X] [%s] [%s]: task=%s, pid=%d, tgid=%d, prio=%d, timeout=%lu, handoff=%d, empty=%d, count=%lu\n",
		__func__, __LINE__,
		(curr->type == RWSEM_WAITING_FOR_READ) ? "R" : "W",
		test_task_ux(task) ? "Y" : "N",
		task->comm, task->pid, task->tgid, task->prio, curr->timeout,
		atomic_long_read(&sem->count) & RWSEM_FLAG_HANDOFF,
		list_empty(&sem->wait_list), list_count(&sem->wait_list));

	list_for_each_entry_safe(waiter, tmp, &sem->wait_list, list) {
		task = waiter->task;
		if (!task)
			continue;

		lk_err("DBG_RWSEM [%s$%d]: [%d] [%s] [%s]: task=%s, pid=%d, tgid=%d, prio=%d, timeout=%lu\n",
			__func__, __LINE__, id++,
			(waiter->type == RWSEM_WAITING_FOR_READ) ? "R" : "W",
			test_task_ux(task) ? "Y" : "N",
			task->comm, task->pid, task->tgid, task->prio, waiter->timeout);
	}
}

void post_dump_waitlist(struct rwsem_waiter *curr, struct rw_semaphore *sem)
{
	struct rwsem_waiter *waiter, *tmp;
	struct task_struct *task;
	int id = 0;

	if (!curr || !sem)
		return;

	if (!test_task_ux(curr->task))
		return;

	list_for_each_entry_safe(waiter, tmp, &sem->wait_list, list) {
		task = waiter->task;
		if (!task)
			continue;

		lk_err("DBG_RWSEM [%s$%d]: [%d] [%s] [%s]: task=%s, pid=%d, tgid=%d, prio=%d, timeout=%lu\n",
			__func__, __LINE__, id++,
			(waiter->type == RWSEM_WAITING_FOR_READ) ? "R" : "W",
			test_task_ux(task) ? "Y" : "N",
			task->comm, task->pid, task->tgid, task->prio, waiter->timeout);
	}
}
#endif

/* timeout is 5s */
#define WAIT_TIMEOUT		5000

inline bool test_wait_timeout(struct rw_semaphore *sem)
{
	struct rwsem_waiter *waiter;
	unsigned long timeout;
	struct task_struct *task;
	long count;
	bool ret = false;

	if (!sem)
		return false;

	count = atomic_long_read(&sem->count);
	if (!(count & RWSEM_FLAG_WAITERS))
		return false;

	waiter = rwsem_first_waiter(sem);
	if (!waiter)
		return false;

	timeout = waiter->timeout;
	task = waiter->task;
	if (!task)
		return false;

	ret = time_is_before_jiffies(timeout + msecs_to_jiffies(WAIT_TIMEOUT));
#ifdef RWSEM_DEBUG
	if (ret) {
		lk_err("DBG_RWSEM [%s$%d]: task=%s, pid=%d, tgid=%d, prio=%d, ux=%d, timeout=%lu(0x%x), t_m=%lu(0x%x), jiffies=%lu(0x%x)\n",
			__func__, __LINE__,
			task->comm, task->pid, task->tgid, task->prio, test_task_ux(task),
			timeout, timeout,
			timeout + msecs_to_jiffies(WAIT_TIMEOUT), timeout + msecs_to_jiffies(WAIT_TIMEOUT),
			jiffies, jiffies);
	}
#endif

	return ret;
}

/* implement vender hook in kernel/locking/rwsem.c */
static void __android_vh_alter_rwsem_list_add_handler(struct rwsem_waiter *waiter,
			struct rw_semaphore *sem, bool *already_on_list)
{
	bool ret = false;
	bool handoff_set = false;

	if (unlikely(!locking_opt_enable(LK_RWSEM_ENABLE)))
		return;

	if (!waiter || !sem)
		return;

	/*
	 * Avoid putting a read-waiter into the head of wait list,
	 * this will waking lots of read-waiters through rwsem_mark_wake().
	 */
	if (waiter->type == RWSEM_WAITING_FOR_READ)
		return;

	if (!test_task_ux(waiter->task))
		return;

	if (test_wait_timeout(sem))
		return;

#ifdef RWSEM_DEBUG
	pre_dump_waitlist(waiter, sem);
#endif

	/* See if the semaphore set a handoff bit. */
	if (atomic_long_read(&sem->count) & RWSEM_FLAG_HANDOFF)
		handoff_set = true;

	/* See if the first_waiter set a handoff bit. */
	if (!handoff_set && !list_empty(&sem->wait_list)) {
		struct rwsem_waiter *first_waiter;

		first_waiter = rwsem_first_waiter(sem);
		handoff_set = first_waiter->handoff_set;
	}

	if (handoff_set) {
		ret = rwsem_list_add_ux(&waiter->list, sem->wait_list.next);
	} else {
		ret = rwsem_list_add_ux(&waiter->list, &sem->wait_list);
	}

#ifdef RWSEM_DEBUG
	post_dump_waitlist(waiter, sem);
#endif

	if (ret)
		*already_on_list = true;
}

#ifndef CONFIG_OPLUS_SYSTEM_KERNEL_QCOM
void oplus_android_vh_alter_rwsem_list_add(void *unused, struct rwsem_waiter *waiter,
		struct rw_semaphore *sem, bool *already_on_list)
{
	__android_vh_alter_rwsem_list_add_handler(waiter, sem, already_on_list);
}
EXPORT_SYMBOL(oplus_android_vh_alter_rwsem_list_add);
#endif

#ifdef CONFIG_OPLUS_LOCKING_OSQ
static void rwsem_update_ux_cnt_when_add(struct rw_semaphore *sem)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(current);
	struct oplus_rw_semaphore *osem = get_oplus_rw_semaphore(sem);

	if (unlikely(!ots))
		return;

	/* Record the ux flag when task is added to wait list */
	if ((ots->ux_state & SCHED_ASSIST_UX_MASK) || (current->prio < MAX_RT_PRIO)) {
		set_bit(IS_BLOCK_UX_BIT, &ots->lkinfo.state_flags);
		atomic_long_inc(&osem->count);
	} else {
		clear_bit(IS_BLOCK_UX_BIT, &ots->lkinfo.state_flags);
	}
}

static void rwsem_update_ux_cnt_when_remove(struct rw_semaphore *sem)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(current);
	struct oplus_rw_semaphore *osem = get_oplus_rw_semaphore(sem);

	if (unlikely(!ots))
		return;

	/*
	 * Update the ux tasks when tasks exit the waiter list.
	 * We only care about the recorded ux flag, but don't
	 * care about the current ux flag. This avoids the corruption
	 * of the number caused by ux change when in waiter list.
	 */
	if (test_and_clear_bit(IS_BLOCK_UX_BIT, &ots->lkinfo.state_flags)) {
		/* Count == 0! Something is wrong! */
		WARN_ON_ONCE(!atomic_long_read(&osem->count));
		atomic_long_add(-1, &osem->count);
	}
}
#endif

static void android_vh_alter_rwsem_list_add_handler(void *unused, struct rwsem_waiter *waiter,
			struct rw_semaphore *sem, bool *already_on_list)
{
#ifdef CONFIG_OPLUS_SYSTEM_KERNEL_QCOM
	if (likely(locking_opt_enable(LK_RWSEM_ENABLE)))
		__android_vh_alter_rwsem_list_add_handler(waiter, sem, already_on_list);
#endif

#ifdef CONFIG_OPLUS_LOCKING_OSQ
	if (likely(locking_opt_enable(LK_OSQ_ENABLE)))
		rwsem_update_ux_cnt_when_add(sem);
#endif
}

static void android_vh_rwsem_wake_handler(void *unused, struct rw_semaphore *sem)
{
	if (unlikely(!locking_opt_enable(LK_RWSEM_ENABLE)))
		return;

	rwsem_set_inherit_ux(sem);
}

static void android_vh_rwsem_wake_finish_handler(void *unused, struct rw_semaphore *sem)
{
	rwsem_unset_inherit_ux(sem);
}

#ifdef CONFIG_OPLUS_LOCKING_OSQ
static int rwsem_opt_spin_time_threshold = NSEC_PER_USEC * 15;
static int rwsem_ux_opt_spin_time_threshold = NSEC_PER_USEC * 40;
static int rwsem_opt_spin_total_cnt = 0;
static int rwsem_opt_spin_timeout_exit_cnt = 0;
module_param(rwsem_opt_spin_time_threshold, int, 0644);
module_param(rwsem_ux_opt_spin_time_threshold, int, 0644);
module_param(rwsem_opt_spin_total_cnt, int, 0444);
module_param(rwsem_opt_spin_timeout_exit_cnt, int, 0444);

static void android_vh_rwsem_opt_spin_start_handler(void *unused,
		struct rw_semaphore *sem, bool *time_out, int *cnt, bool chk_only)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(current);
	u64 delta;

	if (unlikely(!locking_opt_enable(LK_OSQ_ENABLE)))
		return;

	if (unlikely(IS_ERR_OR_NULL(ots)))
		return;

	if (!ots->lkinfo.opt_spin_start_time) {
		if (chk_only)
			return;

		rwsem_opt_spin_total_cnt++;
		ots->lkinfo.opt_spin_start_time = sched_clock();
		return;
	}

	++(*cnt);
	/* Check whether time is out every 16 times in order to reduce the cost of calling sched_clock() */
	if ((*cnt) & 0xf)
		return;

	delta = sched_clock() - ots->lkinfo.opt_spin_start_time;
	if (((ots->ux_state & SCHED_ASSIST_UX_MASK) && delta > rwsem_ux_opt_spin_time_threshold) ||
	    (!(ots->ux_state & SCHED_ASSIST_UX_MASK) && delta > rwsem_opt_spin_time_threshold)) {
		rwsem_opt_spin_timeout_exit_cnt++;
		*time_out = true;
	}
}

static void android_vh_rwsem_opt_spin_finish_handler(void *unused,
		struct rw_semaphore *sem, bool taken)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(current);
#ifdef CONFIG_OPLUS_INTERNAL_VERSION
	u64 delta;
#endif

	if (unlikely(IS_ERR_OR_NULL(ots)))
		return;

	if (likely(ots->lkinfo.opt_spin_start_time)) {
#ifdef CONFIG_OPLUS_INTERNAL_VERSION
		delta = sched_clock() - ots->lkinfo.opt_spin_start_time;
		handle_wait_stats(OSQ_RWSEM_WRITE, delta);
#endif
		ots->lkinfo.opt_spin_start_time = 0;
	}
}

#define MAX_VALID_COUNT (1000)
static void android_vh_rwsem_can_spin_on_owner_handler(void *unused,
		struct rw_semaphore *sem, bool *ret)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(current);
	struct oplus_rw_semaphore *osem = get_oplus_rw_semaphore(sem);
	long block_ux_cnt;

	if (unlikely(!locking_opt_enable(LK_OSQ_ENABLE) || !ots))
		return;

	/* NOTE:kernel-5.15, this will always be writer, should just go? */
	/* ux or rt task just go */
	if ((ots->ux_state & SCHED_ASSIST_UX_MASK) || (current->prio < MAX_RT_PRIO))
		return;

	block_ux_cnt = atomic_long_read(&osem->count);
	/* If some ux task is in the waiter list, non-ux can't optimistic spin. */
	if (block_ux_cnt > 0 && block_ux_cnt < MAX_VALID_COUNT)
		*ret = false;
}
#endif

/* RWSEM Priority Optimization Implementation */

static unsigned long rwsem_priority_wait_thresholds[RWSEM_PROCESS_MAX];

static unsigned int rwsem_priority_normal_threshold = 64;
static unsigned int rwsem_priority_ux_threshold = 8;

#define RWSEM_BYPASS_CONFIG_NORMAL_MASK		0xffffUL
#define RWSEM_BYPASS_CONFIG_UX_SHIFT		16
#define RWSEM_BYPASS_CONFIG_UX_MASK		(0xffffUL << RWSEM_BYPASS_CONFIG_UX_SHIFT)

static void parse_rwsem_bypass_dts(void)
{
	struct device_node *np;
	u64 config;
	int ret;

	np = of_find_node_by_name(NULL, "oplus_rwsem_bypass");
	if (np) {
		ret = of_property_read_u64(np, "config", &config);
		if (ret) {
			pr_err("no oplus_rwsem_bypass config!");
			of_node_put(np);
		} else {
			rwsem_priority_normal_threshold =
				config & RWSEM_BYPASS_CONFIG_NORMAL_MASK;
			rwsem_priority_ux_threshold =
				(config & RWSEM_BYPASS_CONFIG_UX_MASK) >>
				RWSEM_BYPASS_CONFIG_UX_SHIFT;
			pr_info("oplus_rwsem_bypass config: 0x%llx, normal: %u ms, ux: %u ms\n",
				config, rwsem_priority_normal_threshold,
				rwsem_priority_ux_threshold);
			of_node_put(np);
			return;
		}
	} else {
		pr_err("no oplus_rwsem_bypass node!");
	}
}

static atomic64_t rwsem_priority_bypass_count = ATOMIC64_INIT(0);
static atomic64_t rwsem_priority_blocked_count = ATOMIC64_INIT(0);
static atomic64_t rwsem_priority_attempt_count = ATOMIC64_INIT(0);

static enum rwsem_process_type rwsem_get_process_type(struct task_struct *task)
{
	if (!task)
		return RWSEM_PROCESS_NORMAL;

	if (rt_prio(task->prio))
		return RWSEM_PROCESS_RT;

	if (test_set_inherit_ux(task))
		return RWSEM_PROCESS_UX;

	return RWSEM_PROCESS_NORMAL;
}

static void rwsem_init_wait_thresholds(void)
{
	rwsem_priority_wait_thresholds[RWSEM_PROCESS_NORMAL] = msecs_to_jiffies(rwsem_priority_normal_threshold);
	rwsem_priority_wait_thresholds[RWSEM_PROCESS_UX] = msecs_to_jiffies(rwsem_priority_ux_threshold);
	rwsem_priority_wait_thresholds[RWSEM_PROCESS_RT] = 0;  /* RT: no bypass */
}

static unsigned long rwsem_get_wait_threshold(enum rwsem_process_type type)
{
	if (type >= RWSEM_PROCESS_MAX)
		return 0;
	return rwsem_priority_wait_thresholds[type];
}

static bool rwsem_priority_check_allowed(struct rw_semaphore *sem, struct task_struct *reader)
{
	struct rwsem_waiter *first_waiter;
	struct task_struct *writer;
	enum rwsem_process_type reader_type, writer_type;
	unsigned long wait_time;
	unsigned long flags;

	raw_spin_lock_irqsave(&sem->wait_lock, flags);
	if (list_empty(&sem->wait_list))
		goto out_false;

	first_waiter = rwsem_first_waiter(sem);
	if (!first_waiter)
		goto out_false;

	if (first_waiter->type != RWSEM_WAITING_FOR_WRITE)
		goto out_false;

	writer = first_waiter->task;
	if (!writer)
		goto out_false;

	reader_type = rwsem_get_process_type(reader);
	writer_type = rwsem_get_process_type(writer);

	if (reader_type <= writer_type)
		goto out_false;

	/* Writer waited long enough: deny bypass (fairness) */
	wait_time = jiffies - first_waiter->timeout;
	if (wait_time > rwsem_get_wait_threshold(writer_type))
		goto out_false;

	raw_spin_unlock_irqrestore(&sem->wait_lock, flags);
	return true;
out_false:
	raw_spin_unlock_irqrestore(&sem->wait_lock, flags);
	return false;
}

static void android_vh_rwsem_read_trylock_failed_handler(void *unused,
	struct rw_semaphore *sem, long *cntp, int *ret)
{
	long count, tmp;
	bool is_rwsem_read_trylock_path;

	if (unlikely(!locking_opt_enable(LK_RWSEM_PRIORITY_ENABLE)))
		return;

	if (!ret)
		return;

	/*
	 * cntp is non-NULL only on rwsem_read_trylock path; __down_read_trylock passes NULL.
	 * Count semantics differ: RWSEM_READER_BIAS is already folded in for the former.
	 */
	is_rwsem_read_trylock_path = (cntp != NULL);

	if (is_rwsem_read_trylock_path) {
		count = *cntp;
	} else {
		count = atomic_long_read(&sem->count);
	}

	if (count & RWSEM_WRITER_MASK)
		return;

	if (!(count & RWSEM_READER_MASK))
		return;

	if (!(count & RWSEM_FLAG_WAITERS))
		return;

	atomic64_inc(&rwsem_priority_attempt_count);

	if (rwsem_priority_check_allowed(sem, current)) {
		if (is_rwsem_read_trylock_path) {
			*ret = 1;
		} else {
			tmp = count;
			if (atomic_long_try_cmpxchg_acquire(&sem->count, &tmp, tmp + RWSEM_READER_BIAS)) {
				*ret = 1;
			} else {
				*ret = 0;
			}
		}
		if (*ret == 1) {
			atomic64_inc(&rwsem_priority_bypass_count);
			pr_info("rwsem addr 0x%p bypassed by pid:%d\n", sem, current->pid);
		} else {
			enum rwsem_process_type reader_type = rwsem_get_process_type(current);
			if (reader_type == RWSEM_PROCESS_RT || reader_type == RWSEM_PROCESS_UX) {
				atomic64_inc(&rwsem_priority_blocked_count);
			}
		}
	}
}

extern struct proc_dir_entry *d_oplus_locking;

static int rwsem_priority_stats_show(struct seq_file *m, void *v)
{
	u64 bypass_count = atomic64_read(&rwsem_priority_bypass_count);
	u64 blocked_count = atomic64_read(&rwsem_priority_blocked_count);
	u64 attempt_count = atomic64_read(&rwsem_priority_attempt_count);
	int bypass_rate = attempt_count ? (bypass_count * 100) / attempt_count : 0;
	int blocked_rate = attempt_count ? (blocked_count * 100) / attempt_count : 0;

	seq_printf(m, "RWSEM Priority Reader Statistics\n");
	seq_printf(m, "================================\n");
	seq_printf(m, "Feature Status: %s\n",
		   locking_opt_enable(LK_RWSEM_PRIORITY_ENABLE) ? "Enabled" : "Disabled");
	seq_printf(m, "\n");

	seq_printf(m, "Priority Reader Bypass Count:  %llu\n", bypass_count);
	seq_printf(m, "Priority Reader Blocked Count: %llu\n", blocked_count);
	seq_printf(m, "Total Priority Attempts:       %llu\n", attempt_count);
	seq_printf(m, "Bypass Success Rate:           %d%%\n", bypass_rate);
	seq_printf(m, "Blocked Priority Rate:         %d%%\n", blocked_rate);
	seq_printf(m, "\n");

	if (attempt_count > 0) {
		seq_printf(m, "Performance Analysis:\n");
		seq_printf(m, "  - Priority tasks attempted lock: %llu times\n", attempt_count);
		seq_printf(m, "  - Successful bypasses: %llu times (reduced latency)\n", bypass_count);
		seq_printf(m, "  - Blocked priority tasks: %llu times (normal behavior)\n", blocked_count);
		seq_printf(m, "  - Overall effectiveness: %d%% of priority tasks benefited\n", bypass_rate);
		seq_printf(m, "  - Blocked priority rate: %d%% of priority attempts\n", blocked_rate);
	}

	seq_printf(m, "\nConfiguration:\n");
	seq_printf(m, "  - Normal process wait threshold: %u ms\n", rwsem_priority_normal_threshold);
	seq_printf(m, "  - UX process wait threshold: %u ms\n", rwsem_priority_ux_threshold);
	seq_printf(m, "  - RT process wait threshold: 0 ms (no optimization)\n");

	seq_printf(m, "\nLast Updated: %lu jiffies\n", jiffies);

	return 0;
}

static int rwsem_priority_stats_open(struct inode *inode, struct file *file)
{
	return single_open(file, rwsem_priority_stats_show, NULL);
}

static const struct proc_ops rwsem_priority_stats_proc_ops = {
	.proc_open = rwsem_priority_stats_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int create_rwsem_priority_proc_entry(void)
{
	struct proc_dir_entry *entry;

	if (!d_oplus_locking) {
		pr_err("d_oplus_locking directory not created yet\n");
		return -ENOENT;
	}

	entry = proc_create("rwsem_priority_stats", 0444, d_oplus_locking, &rwsem_priority_stats_proc_ops);
	if (!entry) {
		pr_err("Failed to create rwsem_priority_stats proc entry\n");
		return -ENOMEM;
	}

	pr_info("RWSEM priority stats proc entry created: /proc/oplus_locking/rwsem_priority_stats\n");
	return 0;
}

static void remove_rwsem_priority_proc_entry(void)
{
	if (d_oplus_locking) {
		remove_proc_entry("rwsem_priority_stats", d_oplus_locking);
		pr_info("RWSEM priority stats proc entry removed\n");
	}
}

static void android_vh_rwsem_read_wait_finish_handler(void *unused, struct rw_semaphore *sem)
{
#ifdef CONFIG_OPLUS_LOCKING_OSQ
	rwsem_update_ux_cnt_when_remove(sem);
#endif
}

static void android_vh_rwsem_write_wait_finish_handler(void *unused, struct rw_semaphore *sem)
{
#ifdef CONFIG_OPLUS_LOCKING_OSQ
	rwsem_update_ux_cnt_when_remove(sem);
#endif
}

void register_rwsem_vendor_hooks(void)
{
#ifdef CONFIG_OPLUS_LOCKING_OSQ
	BUILD_BUG_ON(sizeof(struct oplus_rw_semaphore) > sizeof(((struct rw_semaphore *)0)->android_oem_data1));
#endif
	parse_rwsem_bypass_dts();
	rwsem_init_wait_thresholds();

	register_trace_android_vh_alter_rwsem_list_add(android_vh_alter_rwsem_list_add_handler, NULL);
	register_trace_android_vh_rwsem_wake(android_vh_rwsem_wake_handler, NULL);
	register_trace_android_vh_rwsem_wake_finish(android_vh_rwsem_wake_finish_handler, NULL);
#ifdef CONFIG_OPLUS_LOCKING_OSQ
	register_trace_android_vh_rwsem_opt_spin_start(android_vh_rwsem_opt_spin_start_handler, NULL);
	register_trace_android_vh_rwsem_opt_spin_finish(android_vh_rwsem_opt_spin_finish_handler, NULL);
	register_trace_android_vh_rwsem_can_spin_on_owner(android_vh_rwsem_can_spin_on_owner_handler, NULL);
#endif
	register_trace_android_vh_rwsem_read_wait_finish(android_vh_rwsem_read_wait_finish_handler, NULL);
	register_trace_android_vh_rwsem_write_wait_finish(android_vh_rwsem_write_wait_finish_handler, NULL);
	register_trace_android_vh_rwsem_read_trylock_failed(android_vh_rwsem_read_trylock_failed_handler, NULL);

	if (create_rwsem_priority_proc_entry())
		pr_err("Failed to create rwsem_priority proc entry, but hooks registered\n");
}

void unregister_rwsem_vendor_hooks(void)
{
	unregister_trace_android_vh_alter_rwsem_list_add(android_vh_alter_rwsem_list_add_handler, NULL);
	unregister_trace_android_vh_rwsem_wake(android_vh_rwsem_wake_handler, NULL);
	unregister_trace_android_vh_rwsem_wake_finish(android_vh_rwsem_wake_finish_handler, NULL);
#ifdef CONFIG_OPLUS_LOCKING_OSQ
	unregister_trace_android_vh_rwsem_opt_spin_start(android_vh_rwsem_opt_spin_start_handler, NULL);
	unregister_trace_android_vh_rwsem_opt_spin_finish(android_vh_rwsem_opt_spin_finish_handler, NULL);
	unregister_trace_android_vh_rwsem_can_spin_on_owner(android_vh_rwsem_can_spin_on_owner_handler, NULL);
#endif
	unregister_trace_android_vh_rwsem_read_wait_finish(android_vh_rwsem_read_wait_finish_handler, NULL);
	unregister_trace_android_vh_rwsem_write_wait_finish(android_vh_rwsem_write_wait_finish_handler, NULL);
	unregister_trace_android_vh_rwsem_read_trylock_failed(android_vh_rwsem_read_trylock_failed_handler, NULL);

	remove_rwsem_priority_proc_entry();
}
