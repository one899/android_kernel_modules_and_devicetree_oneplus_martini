// SPDX-License-Identifier: GPL-2.0-only
/*
 * Oplus Sched Assist Real OTS/ORQ Bridge for SM8350 6.18 (OP16 sm8975 ABI).
 * Provides:
 *   1. Real per-task struct oplus_task_struct (ots) slab allocation & lifecycle
 *      via android_vh_dup_task_struct / android_vh_free_task (android_oem_data1[0]).
 *   2. Real per-CPU struct oplus_rq (orq) initialization with ux_list_lock &
 *      locking_list_lock / locking_thread_list (rq->android_oem_data1[0]).
 *   3. Live cgroup (top-app/foreground/background) + RT + martini_sched_opt UX
 *      classification synced on fork & cgroup_attach.
 *   4. Real inherit_ux refcounting (BINDER/RWSEM/MUTEX/FUTEX/PIFUTEX) so
 *      oplus_locking_strategy and oplus_binder_strategy operate fully.
 */
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/list.h>
#include <linux/jiffies.h>
#include <linux/fs.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/cpumask.h>
#include <linux/sched/topology.h>
#include <linux/sched/task.h>
#include <linux/sched/cputime.h>
#include <kernel/sched/sched.h>
#include <fs/proc/internal.h>
#include <linux/signal.h>
#include <linux/cpufeature.h>
#include <linux/sched/clock.h>
#include <linux/thread_info.h>
#include <linux/threads.h>
#include <linux/profile.h>
#include <linux/kprobes.h>
#include <linux/cgroup.h>
#include <linux/sched/rt.h>
#include <linux/trace.h>
#include <linux/percpu.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <trace/hooks/sched.h>
#include <trace/hooks/cgroup.h>

#include "sa_group.h"
#include "sa_common.h"
#include "sa_hmbird.h"
#include "osi_healthinfo.h"

static struct kmem_cache *ots_cachep;
static atomic64_t ots_alloc_cnt = ATOMIC64_INIT(0);
static atomic64_t ots_free_cnt = ATOMIC64_INIT(0);
static atomic64_t ux_inherit_set_cnt = ATOMIC64_INIT(0);

static DEFINE_PER_CPU(struct oplus_rq, sa_orq);
static DEFINE_PER_CPU(spinlock_t, sa_orq_ux_lock);
static DEFINE_PER_CPU(spinlock_t, sa_orq_locking_lock);

int global_debug_enabled;
EXPORT_SYMBOL(global_debug_enabled);
int global_sched_assist_enabled = 1;
EXPORT_SYMBOL(global_sched_assist_enabled);
int global_sched_assist_scene;
EXPORT_SYMBOL(global_sched_assist_scene);
struct sched_assist_locking_ops *locking_ops;

/* Helper: classify task cgroup name (top-app / foreground / background) */
static inline int martini_cgrp_class(struct task_struct *p)
{
	struct cgroup_subsys_state *css;
	const char *name;
	int cls = 0;

	if (!p)
		return 0;
	rcu_read_lock();
	css = task_css(p, cpu_cgrp_id);
	if (css && css->cgroup && css->cgroup->kn) {
		name = css->cgroup->kn->name;
		if (name) {
			if (strcmp(name, "top-app") == 0)
				cls = 1;
			else if (strcmp(name, "foreground") == 0)
				cls = 2;
			else if (strcmp(name, "background") == 0 ||
				 strcmp(name, "system-background") == 0)
				cls = 3;
		}
	}
	rcu_read_unlock();
	return cls;
}

static inline int sa_compute_static_ux(struct task_struct *p)
{
	if (!p || !global_sched_assist_enabled)
		return 0;
	if (rt_task(p))
		return SA_TYPE_LIGHT;
	if (p->prio <= DEFAULT_PRIO - 4 && martini_cgrp_class(p) == 1)
		return SA_TYPE_LIGHT;
	if ((READ_ONCE(p->android_oem_data1[5]) & 0xFFFFFFFF00000000ULL) == 0xB1D0000000000000ULL)
		return SA_TYPE_LIGHT;
	return 0;
}

static void sa_init_ots(struct oplus_task_struct *ots, struct task_struct *p)
{
	memset(ots, 0, sizeof(*ots));
#if IS_ENABLED(CONFIG_OPLUS_FEATURE_SCHED_ASSIST)
	RB_CLEAR_NODE(&ots->ux_entry);
	RB_CLEAR_NODE(&ots->exec_time_node);
	ots->task = p;
	atomic64_set(&ots->inherit_ux, 0);
	ots->ux_state = sa_compute_static_ux(p);
#endif
#if IS_ENABLED(CONFIG_OPLUS_LOCKING_STRATEGY)
	INIT_LIST_HEAD(&ots->lkinfo.lock_head);
	atomic_set(&ots->lkinfo.lock_depth, 0);
	atomic_set(&ots->lkinfo.lazy_resched_tick_count, 0);
#endif
#if IS_ENABLED(CONFIG_LOCKING_PROTECT)
	INIT_LIST_HEAD(&ots->locking_entry);
#endif
#if IS_ENABLED(CONFIG_OPLUS_BINDER_STRATEGY)
	spin_lock_init(&ots->ux_inherit_lock);
#endif
#if IS_ENABLED(CONFIG_OPLUS_FEATURE_FRAME_BOOST)
	INIT_LIST_HEAD(&ots->fbg_list);
	raw_spin_lock_init(&ots->fbg_list_entry_lock);
#endif
#if IS_ENABLED(CONFIG_OPLUS_FEATURE_PIPELINE)
	atomic_set(&ots->pipeline_cpu, -1);
#endif
}

static struct oplus_task_struct *sa_alloc_attach_ots(struct task_struct *p, gfp_t gfp)
{
	struct oplus_task_struct *ots;
	u64 prev;

	if (!p || !ots_cachep)
		return NULL;

	ots = (struct oplus_task_struct *)READ_ONCE(p->android_oem_data1[OTS_IDX]);
	if (!IS_ERR_OR_NULL(ots))
		return ots;

	ots = kmem_cache_alloc(ots_cachep, gfp);
	if (!ots)
		return NULL;

	sa_init_ots(ots, p);
	smp_wmb();
	prev = cmpxchg(&p->android_oem_data1[OTS_IDX], 0ULL, (u64)ots);
	if (prev != 0ULL) {
		kmem_cache_free(ots_cachep, ots);
		return (struct oplus_task_struct *)prev;
	}
	atomic64_inc(&ots_alloc_cnt);
	return ots;
}

static void sa_vh_dup_task_struct(void *unused, struct task_struct *tsk, struct task_struct *orig)
{
	/* Critical: clear copied pointer from orig before allocating fresh ots */
	WRITE_ONCE(tsk->android_oem_data1[OTS_IDX], 0ULL);
	sa_alloc_attach_ots(tsk, GFP_ATOMIC);
}

static void sa_vh_free_task(void *unused, struct task_struct *p)
{
	struct oplus_task_struct *ots;

	if (!p || !ots_cachep)
		return;
	ots = (struct oplus_task_struct *)xchg(&p->android_oem_data1[OTS_IDX], 0ULL);
	if (!IS_ERR_OR_NULL(ots)) {
		kmem_cache_free(ots_cachep, ots);
		atomic64_inc(&ots_free_cnt);
	}
}

static void sa_vh_cgroup_attach(void *unused, struct cgroup_subsys *ss, struct cgroup_taskset *tset)
{
	struct task_struct *p;
	struct cgroup_subsys_state *dst_css;

	if (!ss || ss->id != cpu_cgrp_id || !tset)
		return;

	cgroup_taskset_for_each(p, dst_css, tset) {
		struct oplus_task_struct *ots = get_oplus_task_struct(p);
		if (!ots)
			continue;
		if (!(READ_ONCE(ots->ux_state) & SA_TYPE_INHERIT)) {
			int ux = sa_compute_static_ux(p);
			WRITE_ONCE(ots->ux_state, ux);
		}
	}
}

void register_sched_assist_locking_ops(struct sched_assist_locking_ops *ops)
{
	if (!ops)
		return;
	if (cmpxchg(&locking_ops, NULL, ops))
		pr_warn("sched_assist_locking_ops has already been registered!\n");
}
EXPORT_SYMBOL_GPL(register_sched_assist_locking_ops);

void (*oplus_lock_boost_android_rvh_schedule_hook)(struct task_struct *prev,
		struct task_struct *next, struct rq *rq);
EXPORT_SYMBOL_GPL(oplus_lock_boost_android_rvh_schedule_hook);
void (*oplus_lazy_check_preempt_wakeup_hook)(struct rq *rq,
	struct task_struct *p, bool *preempt, bool *nopreempt);
EXPORT_SYMBOL_GPL(oplus_lazy_check_preempt_wakeup_hook);

struct oplus_rq *get_oplus_rq(struct rq *rq)
{
	if (!rq)
		return NULL;
	return (struct oplus_rq *)READ_ONCE(rq->android_oem_data1[ORQ_IDX]);
}
EXPORT_SYMBOL_GPL(get_oplus_rq);

void oplus_set_ux_state_lock(struct task_struct *t, int ux_state, int inherit_type, bool need_lock_rq)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(t);

	if (IS_ERR_OR_NULL(ots))
		return;
	WRITE_ONCE(ots->ux_state, ux_state);
}
EXPORT_SYMBOL(oplus_set_ux_state_lock);

noinline int tracing_mark_write(const char *buf)
{
	trace_printk("%s", buf);
	return 0;
}

void ux_state_systrace_c(unsigned int cpu, struct task_struct *p)
{
}
EXPORT_SYMBOL_GPL(ux_state_systrace_c);

bool ta_task(struct task_struct *p)
{
	return martini_cgrp_class(p) == 1;
}
EXPORT_SYMBOL_GPL(ta_task);

bool fg_task(struct task_struct *p)
{
	int c = martini_cgrp_class(p);
	return c == 1 || c == 2;
}
EXPORT_SYMBOL_GPL(fg_task);

bool bg_task(struct task_struct *p)
{
	return martini_cgrp_class(p) == 3;
}
EXPORT_SYMBOL_GPL(bg_task);

bool test_task_ux(struct task_struct *task)
{
	struct oplus_task_struct *ots;

	if (!task || !global_sched_assist_enabled)
		return false;
	ots = get_oplus_task_struct(task);
	if (ots && (READ_ONCE(ots->ux_state) & (SCHED_ASSIST_UX_MASK | SA_TYPE_INHERIT)))
		return true;
	return sa_compute_static_ux(task) != 0;
}
EXPORT_SYMBOL_GPL(test_task_ux);

int get_ux_state_type(struct task_struct *task)
{
	struct oplus_task_struct *ots;
	int st;

	if (!task || !global_sched_assist_enabled)
		return UX_STATE_NONE;
	ots = get_oplus_task_struct(task);
	if (ots) {
		st = READ_ONCE(ots->ux_state);
		if (st & SA_TYPE_INHERIT)
			return UX_STATE_INHERIT;
		if (st & SCHED_ASSIST_UX_MASK)
			return UX_STATE_STATIC;
	}
	if (sa_compute_static_ux(task))
		return UX_STATE_STATIC;
	return UX_STATE_NONE;
}
EXPORT_SYMBOL_GPL(get_ux_state_type);

/* 8-bit refcount per INHERIT_UX_TYPE (0..4) packed into atomic64_t inherit_ux */
static inline u64 sa_inherit_bit_shift(int type)
{
	return (u64)(type & 0x7) * 8ULL;
}

static inline u64 sa_inherit_get_cnt(struct oplus_task_struct *ots, int type)
{
	if (type < 0 || type >= INHERIT_UX_MAX)
		return 0;
	return ((u64)atomic64_read(&ots->inherit_ux) >> sa_inherit_bit_shift(type)) & 0xFFULL;
}

bool test_inherit_ux(struct task_struct *task, int type)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(task);

	if (IS_ERR_OR_NULL(ots) || type < 0 || type >= INHERIT_UX_MAX)
		return false;
	return sa_inherit_get_cnt(ots, type) > 0;
}
EXPORT_SYMBOL_GPL(test_inherit_ux);

void inc_inherit_ux_refs(struct task_struct *task, int type)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(task);
	u64 shift, cur, cnt;

	if (IS_ERR_OR_NULL(ots) || type < 0 || type >= INHERIT_UX_MAX)
		return;
	shift = sa_inherit_bit_shift(type);
	cur = (u64)atomic64_read(&ots->inherit_ux);
	cnt = (cur >> shift) & 0xFFULL;
	if (cnt < 0xFEULL)
		atomic64_add((s64)(1ULL << shift), &ots->inherit_ux);
}
EXPORT_SYMBOL_GPL(inc_inherit_ux_refs);

bool test_set_inherit_ux(struct task_struct *task)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(task);

	if (IS_ERR_OR_NULL(ots))
		return false;
	return atomic64_read(&ots->inherit_ux) != 0 ||
	       (READ_ONCE(ots->ux_state) & SA_TYPE_INHERIT) != 0;
}
EXPORT_SYMBOL_GPL(test_set_inherit_ux);

void set_inherit_ux(struct task_struct *task, int type, int depth, int inherit_val, bool need_inc_refs)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(task);
	int state;

	if (IS_ERR_OR_NULL(ots) || type < 0 || type >= INHERIT_UX_MAX)
		return;
	if (need_inc_refs)
		inc_inherit_ux_refs(task, type);
	state = READ_ONCE(ots->ux_state);
	WRITE_ONCE(ots->ux_state, state | SA_TYPE_INHERIT | (inherit_val & SCHED_ASSIST_UX_MASK));
	ots->ux_depth = (u8)depth;
	ots->inherit_ux_start = jiffies_to_nsecs(jiffies);
	atomic64_inc(&ux_inherit_set_cnt);
}
EXPORT_SYMBOL_GPL(set_inherit_ux);

void reset_inherit_ux(struct task_struct *inherit_task, struct task_struct *ux_task, int reset_type)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(inherit_task);
	struct oplus_task_struct *ux_ots = get_oplus_task_struct(ux_task);

	if (IS_ERR_OR_NULL(ots) || reset_type < 0 || reset_type >= INHERIT_UX_MAX)
		return;
	if (ux_ots) {
		int ux_val = READ_ONCE(ux_ots->ux_state) & SCHED_ASSIST_UX_MASK;
		WRITE_ONCE(ots->ux_state, (READ_ONCE(ots->ux_state) | SA_TYPE_INHERIT | ux_val));
	}
	ots->inherit_ux_start = jiffies_to_nsecs(jiffies);
}
EXPORT_SYMBOL_GPL(reset_inherit_ux);

void unset_inherit_ux_value(struct task_struct *task, int type, int value)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(task);
	u64 shift, cur, cnt, dec;

	if (IS_ERR_OR_NULL(ots) || type < 0 || type >= INHERIT_UX_MAX || value <= 0)
		return;
	shift = sa_inherit_bit_shift(type);
	cur = (u64)atomic64_read(&ots->inherit_ux);
	cnt = (cur >> shift) & 0xFFULL;
	dec = ((u64)value > cnt) ? cnt : (u64)value;
	if (dec > 0)
		atomic64_sub((s64)(dec << shift), &ots->inherit_ux);
	if (atomic64_read(&ots->inherit_ux) == 0) {
		WRITE_ONCE(ots->ux_state, sa_compute_static_ux(task));
		ots->ux_depth = 0;
	}
}
EXPORT_SYMBOL_GPL(unset_inherit_ux_value);

void unset_inherit_ux(struct task_struct *task, int type)
{
	unset_inherit_ux_value(task, type, 1);
}
EXPORT_SYMBOL_GPL(unset_inherit_ux);

void ohm_action_trig_with_msg(int type, char *msg)
{
}
EXPORT_SYMBOL_GPL(ohm_action_trig_with_msg);

int set_ttwu_callback(void (*entry_func)(struct task_struct *task))
{
	return 0;
}
EXPORT_SYMBOL_GPL(set_ttwu_callback);

static int (*hmbird_update_ux_state_cb)(struct task_struct *p, int ux_state);

void hmbird_update_ux_state_cb_init(
			int (*func)(struct task_struct *p, int ux_state))
{
	hmbird_update_ux_state_cb = func;
}
EXPORT_SYMBOL_GPL(hmbird_update_ux_state_cb_init);

static int sa_ots_stats_show(struct seq_file *m, void *v)
{
	seq_printf(m, "ots_sizeof: %zu\n", sizeof(struct oplus_task_struct));
	seq_printf(m, "orq_sizeof: %zu\n", sizeof(struct oplus_rq));
	seq_printf(m, "ots_alloc: %lld\n", atomic64_read(&ots_alloc_cnt));
	seq_printf(m, "ots_free: %lld\n", atomic64_read(&ots_free_cnt));
	seq_printf(m, "ots_active: %lld\n",
		   atomic64_read(&ots_alloc_cnt) - atomic64_read(&ots_free_cnt));
	seq_printf(m, "ux_inherit_set: %lld\n", atomic64_read(&ux_inherit_set_cnt));
	return 0;
}

static int sa_ots_stats_open(struct inode *inode, struct file *file)
{
	return single_open(file, sa_ots_stats_show, NULL);
}

static const struct proc_ops sa_ots_stats_ops = {
	.proc_open = sa_ots_stats_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init oplus_sched_assist_bridge_init(void)
{
	struct task_struct *g, *p;
	int cpu, ret;

	ots_cachep = kmem_cache_create("oplus_task_struct",
				       sizeof(struct oplus_task_struct),
				       0, SLAB_HWCACHE_ALIGN, NULL);
	if (!ots_cachep) {
		pr_err("oplus_bsp_sched_assist: failed to create ots_cachep\n");
		return -ENOMEM;
	}

	/* Initialize per-CPU oplus_rq and attach to rq->android_oem_data1[ORQ_IDX] */
	for_each_possible_cpu(cpu) {
		struct oplus_rq *orq = per_cpu_ptr(&sa_orq, cpu);
		spinlock_t *ux_lk = per_cpu_ptr(&sa_orq_ux_lock, cpu);
		spinlock_t *lk_lk = per_cpu_ptr(&sa_orq_locking_lock, cpu);

		memset(orq, 0, sizeof(*orq));
		spin_lock_init(ux_lk);
		spin_lock_init(lk_lk);
#if IS_ENABLED(CONFIG_OPLUS_FEATURE_SCHED_ASSIST)
		orq->ux_list = RB_ROOT_CACHED;
		orq->exec_timeline = RB_ROOT_CACHED;
		orq->ux_list_lock = ux_lk;
#endif
#if IS_ENABLED(CONFIG_LOCKING_PROTECT)
#ifndef CONFIG_LOCKING_LAST_ENTITY
		INIT_LIST_HEAD(&orq->locking_thread_list);
		orq->locking_list_lock = lk_lk;
		orq->rq_locking_task = 0;
#endif
#endif
		set_oplus_rq(cpu_rq(cpu), orq);
	}

	/* Register fork/free/cgroup hooks BEFORE scanning existing tasks */
	ret = register_trace_android_vh_dup_task_struct(sa_vh_dup_task_struct, NULL);
	if (ret)
		pr_warn("oplus_bsp_sched_assist: dup_task_struct hook failed (%d)\n", ret);

	ret = register_trace_android_vh_free_task(sa_vh_free_task, NULL);
	if (ret)
		pr_warn("oplus_bsp_sched_assist: free_task hook failed (%d)\n", ret);

	ret = register_trace_android_vh_cgroup_attach(sa_vh_cgroup_attach, NULL);
	if (ret)
		pr_warn("oplus_bsp_sched_assist: cgroup_attach hook failed (%d)\n", ret);

	/* Attach ots to all idle tasks and already-running tasks */
	for_each_possible_cpu(cpu) {
		struct rq *rq = cpu_rq(cpu);
		if (rq && rq->idle)
			sa_alloc_attach_ots(rq->idle, GFP_KERNEL);
	}
	rcu_read_lock();
	for_each_process_thread(g, p) {
		sa_alloc_attach_ots(p, GFP_ATOMIC);
	}
	rcu_read_unlock();

	/* Expose read-only diagnostics under /proc/oplus_ots_stats */
	proc_create("oplus_ots_stats", 0444, NULL, &sa_ots_stats_ops);

	pr_info("oplus_bsp_sched_assist: initialized (ots=%zuB orq=%zuB initial_ots=%lld)\n",
		sizeof(struct oplus_task_struct), sizeof(struct oplus_rq),
		atomic64_read(&ots_alloc_cnt));
	return 0;
}

/* Permanently resident (no module_exit): ots pointers live on active task_structs */
module_init(oplus_sched_assist_bridge_init);

MODULE_DESCRIPTION("Oplus Sched Assist OTS/ORQ Bridge Driver (OP16 6.18 -> SM8350)");
MODULE_LICENSE("GPL v2");
