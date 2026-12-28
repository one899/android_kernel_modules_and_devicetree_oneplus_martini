/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2020-2025 Oplus. All rights reserved.
 */

/*
this file is splited from the sa_common.h to adapt the OKI,
IS_ENABLED is not allowed in here, because the macro will not work in OKI.
*/
#ifndef _OPLUS_SA_COMMON_STRUCT_H_
#define _OPLUS_SA_COMMON_STRUCT_H_
#include <linux/irq_work.h>

#ifndef CONFIG_OPLUS_FEATURE_SCHED_ASSIST
#define CONFIG_OPLUS_FEATURE_SCHED_ASSIST 1
#endif

/* For now, there is no Kconfig for secure guard, locking, binder, mm, force enabled */
#ifndef CONFIG_OPLUS_KERNEL_SECURE_GUARD
#define CONFIG_OPLUS_KERNEL_SECURE_GUARD 1
#endif

#ifndef CONFIG_OPLUS_LOCKING_STRATEGY
#define CONFIG_OPLUS_LOCKING_STRATEGY 1
#endif

#ifndef CONFIG_LOCKING_PROTECT
#define CONFIG_LOCKING_PROTECT 1
#endif

#ifndef CONFIG_OPLUS_BINDER_STRATEGY
#define CONFIG_OPLUS_BINDER_STRATEGY 1
#endif

#ifndef CONFIG_OPLUS_FEATURE_MM
#define CONFIG_OPLUS_FEATURE_MM 1
#endif

#define MAX_CLUSTER            (4)

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_CPU_JANKINFO)
/* hot-thread */
#define RECOED_WINSIZE			(1 << 8)
#define RECOED_WINIDX_MASK		(RECOED_WINSIZE - 1)

#define MAX_TASK_COMM_LEN 256
struct uid_struct {
	uid_t uid;
	u64 uid_total_cycle;
	u64 uid_total_inst;
	spinlock_t lock;
	char leader_comm[TASK_COMM_LEN];
	char cmdline[MAX_TASK_COMM_LEN];
};

struct amu_uid_entry {
	uid_t uid;
	struct uid_struct *uid_struct;
	struct hlist_node node;
};
#endif

#if IS_ENABLED(CONFIG_OPLUS_LOCKING_STRATEGY)
enum locking_info_state {
	UX_CONTRIB_BIT,
	LOCK_BOOST_TICKOUT_BIT,
	LOCK_BOOST_COUNT_BIT,
	/*
	 * Whether task is ux when it's going to be added to mutex or
	 * rwsem waiter list. It helps us check whether there is ux
	 * task on mutex or rwsem waiter list. Also, a task can't be
	 * added to both mutex and rwsem at one time, so use one common
	 * field is OK.
	 */
	IS_BLOCK_UX_BIT,
};

struct locking_info {
	u64 waittime_stamp;
	/* Used in torture acquire latency statistic.*/
	u64 acquire_stamp;
	/*
	 * mutex or rwsem optimistic spin start time. Because a task
	 * can't spin both on mutex and rwsem at one time, use one common
	 * threshold time is OK.
	 */
	u64 opt_spin_start_time;
	struct task_struct *holder;
	/* for cfs enqueue smoothly.*/
	struct list_head lock_head;
	u64 clear_seq;
	unsigned long state_flags;
	atomic_t lock_depth;
	atomic_t lazy_resched_tick_count;
	u32 waittype;
};
#endif

#if IS_ENABLED(CONFIG_HMBIRD_SCHED_BPF)
struct scx_entity {
	/* for Hmbird II scene */
	unsigned long			sched_prop;
	unsigned long			scx_hmbird_user_affinity;
	unsigned long			scx_mask_flag;
	cpumask_t			cpus_mask_back;
	/* for Camera scene */
	int				stage;
	int				pipeline;
};
#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_POWERMODEL_CPU_TASK)

#define MAX_CPU_FREQ_STATE 32
#define MAX_CPU_CNT 8

#define STATE_IN_POOL 0
#define STATE_ACTIVE 1

struct powermodel_freq_task_state {
	u8 powermodel_enqueued:1;
	u8 powermodel_index:7;
};

struct powermodel_cpu_task_state {
	struct oplus_task_struct *ots;
	struct powermodel_freq_task_state powermodel_freq_task_states[MAX_CPU_FREQ_STATE];
	u64 powermodel_last_seq;
	u64 last_seq;
	struct list_head node;
	int state;
	int pool_id;
};

#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_MM)
#define OPLUS_MM_TRACE_WINDOW (SZ_1M / PAGE_SIZE * 64)

struct oplus_task_mm_struct {
	/* used to boost memory allocation */
	unsigned long flags;
	/* track task memory allocation */
	atomic64_t pgalloc;
	/* dump internval */
	s64 next_dump_pgalloc;
};
#endif /* CONFIG_OPLUS_FEATURE_MM */

enum oplus_task_struct_common_flag {
	OTS_STATE_SET_AFFINITY,
	IS_VIP_MVP_BIT,
	LD_FLAG_BIT,
	IS_UPDATE_RUNTIME_BIT,
	FBG_RUNNING_BIT,
	CFBT_RUNNING_BIT,
	INELIGIBLE_FLAG_BIT,
	BINDER_ASYNC_UX_STS_BIT,
	UPDATE_RUNNING_START_TIME_BIT,
};

/* Please add your own members of task_struct here :) */
struct oplus_task_struct {
#if IS_ENABLED(CONFIG_OPLUS_FEATURE_SCHED_ASSIST)
	/* The write mostly fields in oplus_task_struct, aligned to one cache line (64 bytes)*/
	struct {
		struct rb_node ux_entry;
		struct rb_node exec_time_node;
		u64 total_exec;
		u64 vruntime;
	} ____cacheline_aligned;

	struct task_struct *task;
	atomic64_t inherit_ux;
	u64 enqueue_time;
	u64 inherit_ux_start;
	u64 preset_vruntime;
	unsigned long im_flag;
	unsigned long common_flags;
	/* contains ux state
	1. if static and inherited ux both exist, static ux stores in ux_state, inherited ux in sub_ux_state.
	2. if only static ux exists, static ux stores in ux_state.
	2. if only inherited ux exists, inherited ux stores in ux_state */
	int ux_state;
	int sub_ux_state;
	pid_t affinity_pid;
	pid_t affinity_tgid;
	u8 ux_depth;
	s8 ux_priority;
	s8 ux_nice;
#endif

/* for oplus secure guard (no config, default activation) */
#if IS_ENABLED(CONFIG_OPLUS_KERNEL_SECURE_GUARD)
	int sg_flag;
	int sg_scno;
	uid_t sg_uid;
	uid_t sg_euid;
	gid_t sg_gid;
	gid_t sg_egid;
#endif

#if IS_ENABLED(CONFIG_OPLUS_LOCKING_STRATEGY)
	struct locking_info lkinfo;
#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_TASK_SCHED)
	u64 wake_tid;
	u64 running_start_time;
#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_TASK_LOAD)
	u64 exec_calc_runtime;
	int target_process;
#endif

#if IS_ENABLED(CONFIG_LOCKING_PROTECT)
	struct list_head locking_entry;
	unsigned long locking_start_time;
	unsigned long last_jiffies;
	int locking_depth;
	union criticalSectionState {
		u32 cs_state;
		struct {
			u8 lk_tick_hit;
			u8 cs_state_reserved_1;
			u8 cs_state_reserved_2;
			u8 cs_state_reserved_3;
		};
	} cs_state;
#endif

/* for loadbalance */
#if IS_ENABLED(CONFIG_OPLUS_FEATURE_LOADBALANCE)
	/* rt boost task */
	struct plist_node rtb;
	/*
	* The following variables are used to calculate the time
	* a task spends in the running/runnable state.
	*/
	u64 snap_run_delay;
	unsigned long snap_pcount;
#endif

/* for powermodel */
#if IS_ENABLED(CONFIG_OPLUS_FEATURE_POWERMODEL_CPU_TASK)
	struct uid_struct *uid_struct;
	struct powermodel_cpu_task_state *powermodel_cpu_task_states[MAX_CPU_CNT];
	u64 exec_runtime;
#endif

/* for binder ux */
#if IS_ENABLED(CONFIG_OPLUS_BINDER_STRATEGY)
	struct binder_node *binder_thread_node;
	struct task_struct *client_tsk;
	struct task_struct *server_tsk;
	spinlock_t ux_inherit_lock;
	int sync_inherit_flag;
#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_MM)
	/* used for tracking allocation, boost etc. */
	struct oplus_task_mm_struct mm;
#endif

#if IS_ENABLED(CONFIG_HMBIRD_SCHED_BPF)
	struct scx_entity scx;
#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_FRAME_BOOST)
	struct list_head fbg_list;
	u64 last_wake_ts;
	raw_spinlock_t fbg_list_entry_lock;
	int fbg_cur_group;
	u16 fbg_state;
	s8 preferred_cluster_id;
	s8 fbg_depth;
#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_CPU_JANKINFO)
	u64 block_start_time;
#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_PIPELINE)
	atomic_t pipeline_cpu;
#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_ABNORMAL_FLAG)
	s16 abnormal_flag;
#endif

#if IS_ENABLED(CONFIG_OPLUS_BINDER_STRATEGY)
	s8 binder_async_ux_ctrl;
#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_SCHED_CFBT)
	s8 cfbt_cur_group;
#endif

#if IS_ENABLED(CONFIG_OPLUS_SCHED_TUNE)
	s8 stune_idx;
#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_PIPELINE)
	s8 is_immuned_thread;
#endif
} ____cacheline_aligned;

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_LOADBALANCE)
#define INVALID_PID						(-1)
struct oplus_lb {
	/* used for active_balance to record the running task. */
	pid_t pid;
};
#endif

struct oplus_rq {
#if IS_ENABLED(CONFIG_OPLUS_FEATURE_SCHED_ASSIST)
	struct rb_root_cached ux_list;
	/* a tree to track minimum exec vruntime */
	struct rb_root_cached exec_timeline;
	/* malloc this spinlock_t instead of built-in to shrank size of oplus_rq */
	spinlock_t *ux_list_lock;
	u64 min_vruntime;
	u64 load_weight;
	struct oplus_task_struct *curr;
	struct oplus_task_struct *skip_ots;
	int nr_running;
#endif

#if IS_ENABLED(CONFIG_LOCKING_PROTECT)
#ifndef CONFIG_LOCKING_LAST_ENTITY
	struct list_head locking_thread_list;
	spinlock_t *locking_list_lock;
	int rq_locking_task;
#else
	struct sched_entity *last_entity;
#endif
#endif

#if IS_ENABLED(CONFIG_OPLUS_FEATURE_LOADBALANCE)
	/* for loadbalance */
	struct oplus_lb lb;
#endif
};

#endif /* _OPLUS_SA_COMMON_STRUCT_H_ */

