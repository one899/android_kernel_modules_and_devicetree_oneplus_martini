/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2020-2025 Oplus. All rights reserved.
 */


#ifndef _OPLUS_SA_COMMON_H_
#define _OPLUS_SA_COMMON_H_

#include <linux/sched.h>
#include <linux/list.h>
#include <linux/types.h>
#include <linux/atomic.h>
#include <linux/hashtable.h>
#include <linux/cgroup-defs.h>
#if IS_ENABLED(CONFIG_SCHED_WALT)
#include <linux/sched/walt.h>
#endif
#include <linux/vmalloc.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/version.h>
#include <linux/sched/rt.h>
#include <linux/plist.h>
#include <linux/cpufreq.h>

#include "sa_common_struct.h"
#include "sa_oemdata_mgr.h"

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
#define OPLUS_UX_EEVDF_COMPATIBLE 1
#endif

#define SA_DEBUG_ON 0

#if (SA_DEBUG_ON >= 1)
#define DEBUG_BUG_ON(x) BUG_ON(x)
#define DEBUG_WARN_ON(x) WARN_ON(x)
#else
#define DEBUG_BUG_ON(x)
#define DEBUG_WARN_ON(x)
#endif

#define ux_err(fmt, ...) \
		pr_err("[sched_assist][%s]"fmt, __func__, ##__VA_ARGS__)
#define ux_warn(fmt, ...) \
		pr_warn("[sched_assist][%s]"fmt, __func__, ##__VA_ARGS__)
#define ux_debug(fmt, ...) \
		pr_info("[sched_assist][%s]"fmt, __func__, ##__VA_ARGS__)

#define UX_MSG_LEN		64
#define UX_DEPTH_MAX		5

/* define for debug */
#define DEBUG_SYSTRACE (1 << 0)
#define DEBUG_FTRACE   (1 << 1)
#define DEBUG_KMSG     (1 << 2)        /* used for frameboost */
#define DEBUG_PIPELINE (1 << 3)
#define DEBUG_DYNAMIC_HZ (1 << 4)
#define DEBUG_DYNAMIC_PREEMPT (1 << 5)
#define DEBUG_AMU_INSTRUCTION (1 << 6)
#define DEBUG_VERBOSE  (1 << 10)       /* used for frameboost */

/* define for sched assist feature */
#define FEATURE_COMMON (1 << 0)

#define UX_EXEC_SLICE (4000000U)

/* define for sched assist thread type, keep same as the define in java file */
#define SA_OPT_CLEAR				(0)
#define SA_TYPE_LIGHT				(1 << 0)
#define SA_TYPE_HEAVY				(1 << 1)
#define SA_TYPE_ANIMATOR			(1 << 2)
/* SA_TYPE_LISTPICK for camera */
#define SA_TYPE_LISTPICK			(1 << 3)
#define SA_TYPE_MQ_VIP				(1 << 4)
#define SA_OPT_SET				(1 << 7)
#define SA_OPT_RESET				(1 << 8)
#define SA_OPT_SET_PRIORITY			(1 << 9)

/* The following ux value only used in kernel */
#define SA_TYPE_SWIFT				(1 << 14)
/* clear ux type when dequeue */
#define SA_TYPE_ONCE				(1 << 15)
#define SA_TYPE_INHERIT				(1 << 16)
/* SA_TYPE_COMBINED isn't marked in ux_state, it only exists in return value of function */
#define SA_TYPE_COMBINED			(1 << 17)

#define SA_TYPE_LIGHT_APP			(1 << 10)
#define SA_TYPE_HEAVY_APP			(1 << 11)
#define SA_TYPE_ANIMATOR_APP		(1 << 12)
#define SA_TYPE_LISTPICK_APP		(1 << 13)

#define SA_TYPE_LIGHT_UNION (SA_TYPE_LIGHT_APP | SA_TYPE_LIGHT)
#define SA_TYPE_HEAVY_UNION (SA_TYPE_HEAVY_APP | SA_TYPE_HEAVY)
#define SA_TYPE_ANIMATOR_UNION (SA_TYPE_ANIMATOR_APP | SA_TYPE_ANIMATOR)
#define SA_TYPE_LISTPICK_UNION (SA_TYPE_LISTPICK_APP | SA_TYPE_LISTPICK)

#define SA_TYPE_URGENT_MASK	(SA_TYPE_LIGHT_UNION|SA_TYPE_ANIMATOR_UNION|SA_TYPE_SWIFT)
#define SCHED_ASSIST_UX_MASK	(SA_TYPE_LIGHT_UNION|SA_TYPE_HEAVY_UNION|SA_TYPE_ANIMATOR_UNION|SA_TYPE_LISTPICK_UNION|SA_TYPE_SWIFT)

/* load balance operation is performed on the following ux types */
#define SCHED_ASSIST_LB_UX			(SA_TYPE_SWIFT | SA_TYPE_ANIMATOR_UNION | SA_TYPE_LIGHT_UNION | SA_TYPE_HEAVY_UNION)
#define POSSIBLE_UX_MASK			(SA_TYPE_SWIFT | \
									SA_TYPE_LIGHT_UNION | \
									SA_TYPE_HEAVY_UNION | \
									SA_TYPE_ANIMATOR_UNION | \
									SA_TYPE_LISTPICK_UNION | \
									SA_TYPE_ONCE | \
									SA_TYPE_INHERIT)

#define SCHED_ASSIST_UX_PRIORITY_MASK	(0xFF000000)
#define SCHED_ASSIST_UX_PRIORITY_SHIFT	24

#define UX_PRIORITY_TOP_APP		0x0A000000
#define UX_PRIORITY_AUDIO		0x0A000000

#define UX_PRIORITY_PIPELINE_UI 0x06000000
#define UX_PRIORITY_PIPELINE    0x05000000

/* define for sched assist scene type, keep same as the define in java file */
#define SA_SCENE_OPT_CLEAR			(0)
#define SA_LAUNCH					(1 << 0)
#define SA_SLIDE					(1 << 1)
#define SA_CAMERA					(1 << 2)
#define SA_ANIM_START				(1 << 3) /* we care about both launcher and top app */
#define SA_ANIM						(1 << 4) /* we only care about launcher */
#define SA_INPUT					(1 << 5)
#define SA_LAUNCHER_SI				(1 << 6)
#define SA_SCENE_OPT_SET			(1 << 7)

#define ROOT_UID               0
#define SYSTEM_UID             1000
#define FIRST_APPLICATION_UID  10000
#define LAST_APPLICATION_UID   19999
#define PER_USER_RANGE         100000
/* define for clear IM_FLAG
if im_flag is 70, it should clear im_flag_audio (70 - 64 = 6)
eg: gerrit patchset "30438485"
 */
#define IM_FLAG_CLEAR			64


#ifdef CONFIG_OPLUS_SCHED_HALT_MASK_PRT
/* This must be the same as the definition of pause_type in walt_halt.c */
enum oplus_pause_type {
	OPLUS_HALT,
	OPLUS_PARTIAL_HALT,

	OPLUS_MAX_PAUSE_TYPE
};
DECLARE_PER_CPU(int[OPLUS_MAX_PAUSE_TYPE], oplus_cur_pause_client);
#endif /* CONFIG_OPLUS_SCHED_HALT_MASK_PRT */

/* define for boost threshold unit */
#define BOOST_THRESHOLD_UNIT (51)

enum UX_STATE_TYPE {
	UX_STATE_INVALID = 0,
	UX_STATE_NONE,
	UX_STATE_STATIC,
	UX_STATE_INHERIT,
	UX_STATE_COMBINED,
	MAX_UX_STATE_TYPE,
};

enum INHERIT_UX_TYPE {
	INHERIT_UX_BINDER = 0,
	INHERIT_UX_RWSEM,
	INHERIT_UX_MUTEX,
	INHERIT_UX_FUTEX,
	INHERIT_UX_PIFUTEX,
	INHERIT_UX_MAX,
};

enum {
	STATE_SYNC_INHERIT_INIT = 0,
	STATE_SYNC_INHERIT_MARK,
	STATE_SYNC_INHERIT_DOSET,
	STATE_SYNC_INHERIT_DONE,
};

/*
 * WANNING:
 * new flag should be add before MAX_IM_FLAG_TYPE, never change
 * the value of those existed flag type.
 */
enum IM_FLAG_TYPE {
	IM_FLAG_NONE = 0,
	IM_FLAG_SURFACEFLINGER,
	IM_FLAG_HWC,			/* Discarded */
	IM_FLAG_RENDERENGINE,
	IM_FLAG_WEBVIEW,
	IM_FLAG_CAMERA_HAL,
	IM_FLAG_AUDIO,
	IM_FLAG_HWBINDER,
	IM_FLAG_LAUNCHER,
	IM_FLAG_LAUNCHER_NON_UX_RENDER, /* for app to set ux directly, discarded */
	IM_FLAG_SS_LOCK_OWNER,
	IM_FLAG_FORBID_SET_CPU_AFFINITY = 11, /* forbid setting cpu affinity from app */
	IM_FLAG_SYSTEMSERVER_PID,
	IM_FLAG_MIDASD,
	IM_FLAG_AUDIO_CAMERA_HAL, /* audio mode disable camera hal ux */
	IM_FLAG_AFFINITY_THREAD,
	IM_FLAG_TPD_SET_CPU_AFFINITY = 16,
	IM_FLAG_COMPRESS_THREAD = 17, /* compress thread skips locking protect */
	IM_FLAG_RENDER_THREAD = 18,
	IM_FLAG_GC_DAEMON = 19,
	MAX_IM_FLAG_TYPE,
};

#define MAX_IM_FLAG_PRIO	MAX_IM_FLAG_TYPE

struct ux_sched_cluster {
	struct cpumask cpus;
	unsigned long capacity;
};

#define OPLUS_NR_CPUS (8)
#define OPLUS_MAX_CLS (5)
struct ux_sched_cputopo {
	int cls_nr;
	struct ux_sched_cluster sched_cls[OPLUS_NR_CPUS];

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_LOADBALANCE)
	cpumask_t oplus_cpu_array[2*OPLUS_MAX_CLS][OPLUS_MAX_CLS];
#endif
};

extern int global_debug_enabled;
extern int global_sched_assist_enabled;
extern int global_sched_assist_scene;

struct rq;

extern void (*oplus_lock_boost_android_rvh_schedule_hook)(struct task_struct *prev,
		struct task_struct *next, struct rq *rq);
extern void (*oplus_lazy_check_preempt_wakeup_hook)(struct rq *rq,
	struct task_struct *p, bool *preempt, bool *nopreempt);

#if IS_ENABLED(CONFIG_LOCKING_PROTECT)
struct sched_assist_locking_ops {
	void (*check_preempt_tick)(struct task_struct *p,
			unsigned long *ideal_runtime, bool *skip_preempt,
			unsigned long delta_exec, struct cfs_rq *cfs_rq,
			struct sched_entity *curr, unsigned int granularity);
	void (*check_preempt_wakeup)(struct rq *rq, struct task_struct *p, bool *preempt, bool *nopreempt);
	void (*state_systrace_c)(unsigned int cpu, struct task_struct *p);
	void (*locking_tick_hit)(struct task_struct *prev, struct task_struct *next);
#ifndef CONFIG_LOCKING_LAST_ENTITY
	void (*replace_next_task_fair)(struct rq *rq, struct task_struct **p, bool *repick);
	void (*enqueue_entity)(struct rq *rq, struct task_struct *p);
	void (*dequeue_entity)(struct rq *rq, struct task_struct *p);
#else
	void (*set_last_entity)(struct task_struct *prev, struct task_struct *next, struct rq *rq);
	void (*pick_last_entity)(struct rq *rq, struct task_struct **p, struct sched_entity **se, bool *repick, bool simple);
	void (*clear_last_entity)(struct rq *rq, struct task_struct *p);
#endif
	void (*opt_ss_lock_contention)(struct task_struct *p, int old_im, int new_im);
};

extern struct sched_assist_locking_ops *locking_ops;


#define LOCKING_CALL_OP(op, args...) 						\
do {														\
	if (locking_ops && locking_ops->op) {					\
		locking_ops->op(args);								\
	}														\
} while (0)

#define LOCKING_CALL_OP_RET(op, args...) 						\
({																\
	__typeof__(locking_ops->op(args)) __ret = 0;				\
	if (locking_ops && locking_ops->op) 							\
			__ret = locking_ops->op(args);						\
	__ret; 														\
})

void register_sched_assist_locking_ops(struct sched_assist_locking_ops *ops);
#endif

/* attention: before insert .ko, task's list->prev/next is init with 0 */
static inline bool oplus_list_empty(struct list_head *list)
{
	return list_empty(list) || (list->prev == 0 && list->next == 0);
}

typedef bool (*migrate_task_callback_t)(struct task_struct *tsk, int src_cpu, int dst_cpu);
typedef void (*android_rvh_schedule_handler_t)(struct task_struct *prev,
	struct task_struct *next, struct rq *rq);

#define ots_to_ts(ots)	(ots->task)

static inline bool test_task_is_fair(struct task_struct *task)
{
	DEBUG_BUG_ON(!task);

	/* valid CFS priority is MAX_RT_PRIO..MAX_PRIO-1 */
	if ((task->prio >= MAX_RT_PRIO) && (task->prio <= MAX_PRIO-1))
		return true;
	return false;
}

static inline bool test_task_is_rt(struct task_struct *task)
{
	DEBUG_BUG_ON(!task);

	/* valid RT priority is 0..MAX_RT_PRIO-1 */
	if (rt_prio(task->prio))
		return true;

	return false;
}

static inline unsigned long oplus_get_im_flag(struct task_struct *t)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(t);

	if (IS_ERR_OR_NULL(ots))
		return IM_FLAG_NONE;

	return ots->im_flag;
}

#define OPLUS_TASK_CS_FLAG_SHIFT	(8)
#define OPLUS_TASK_CS_FLAG_MASK		(0xFFFFFFU << OPLUS_TASK_CS_FLAG_SHIFT)
#define OPLUS_TASK_CS_FLAG_MMAP_LOCKED	(1U << OPLUS_TASK_CS_FLAG_SHIFT)
#define OPLUS_TASK_CS_FLAG_DIRECT_RECLAIM	(1U << (OPLUS_TASK_CS_FLAG_SHIFT + 1))
#define OPLUS_TASK_CS_FLAG_WAKE_BOOST	(1U << (OPLUS_TASK_CS_FLAG_SHIFT + 2))

static inline void oplus_task_cs_flag_update(struct task_struct *t, u32 flag, bool set)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(t);
	u32 old_state;
	u32 new_state;

	if (IS_ERR_OR_NULL(ots))
		return;

	do {
		old_state = READ_ONCE(ots->cs_state.cs_state);
		if (set)
			new_state = old_state | (flag & OPLUS_TASK_CS_FLAG_MASK);
		else
			new_state = old_state & ~(flag & OPLUS_TASK_CS_FLAG_MASK);
	} while (cmpxchg(&ots->cs_state.cs_state, old_state, new_state) != old_state);
}

static inline bool oplus_task_cs_flag_test(struct task_struct *t, u32 flag)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(t);

	if (IS_ERR_OR_NULL(ots))
		return false;

	return !!(READ_ONCE(ots->cs_state.cs_state) &
		  (flag & OPLUS_TASK_CS_FLAG_MASK));
}

static inline int get_ots_ux_state(struct oplus_task_struct *ots)
{
	int ux_state;
	int sub_ux_state;
	int ux_prio;
	int ret;

	ux_prio = ots->ux_state & SCHED_ASSIST_UX_PRIORITY_MASK;
	ux_state = ots->ux_state & (SCHED_ASSIST_UX_MASK | SA_TYPE_INHERIT);
	sub_ux_state = ots->sub_ux_state & (SCHED_ASSIST_UX_MASK | SA_TYPE_INHERIT);

	if (sub_ux_state) {
		ret = ux_state | (sub_ux_state & ~SA_TYPE_INHERIT) | SA_TYPE_COMBINED;
	} else {
		ret = ux_state;
	}

	if (ret & SCHED_ASSIST_UX_MASK) {
		return ux_prio | ret;
	}

	return 0;
}

static inline int oplus_get_ux_state(struct task_struct *t)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(t);

	if (IS_ERR_OR_NULL(ots))
		return 0;

	return get_ots_ux_state(ots);
}

void oplus_set_ux_state_lock(struct task_struct *t, int ux_state, int inherit_type, bool need_lock_rq);

static inline s64 oplus_get_inherit_ux(struct task_struct *t)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(t);

	if (IS_ERR_OR_NULL(ots))
		return 0;

	return atomic64_read(&ots->inherit_ux);
}

static inline int oplus_get_ux_depth(struct task_struct *t)
{
	struct oplus_task_struct *ots = get_oplus_task_struct(t);

	if (IS_ERR_OR_NULL(ots))
		return 0;

	return ots->ux_depth;
}

static inline bool sched_assist_scene(unsigned int scene)
{
	if (unlikely(!global_sched_assist_enabled))
		return false;

	return global_sched_assist_scene & scene;
}

struct oplus_rq *get_oplus_rq(struct rq *rq);

noinline int tracing_mark_write(const char *buf);
void set_inherit_ux(struct task_struct *task, int type, int depth, int inherit_val, bool need_inc_refs);
void reset_inherit_ux(struct task_struct *inherit_task, struct task_struct *ux_task, int reset_type);
void unset_inherit_ux(struct task_struct *task, int type);
void unset_inherit_ux_value(struct task_struct *task, int type, int value);
void inc_inherit_ux_refs(struct task_struct *task, int type);


bool test_task_ux(struct task_struct *task);
bool test_inherit_ux(struct task_struct *task, int type);
bool test_set_inherit_ux(struct task_struct *task);
int get_ux_state_type(struct task_struct *task);
void ux_state_systrace_c(unsigned int cpu, struct task_struct *p);
int set_ttwu_callback(void (*entry_func)(struct task_struct *task));
#endif /* _OPLUS_SA_COMMON_H_ */
