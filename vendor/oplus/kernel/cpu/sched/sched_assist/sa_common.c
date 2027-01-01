// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2020-2025 Oplus. All rights reserved.
 */

#include <linux/sched.h>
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

#include "sa_group.h"
#include "sa_common.h"
#include "sa_hmbird.h"
#include "osi_healthinfo.h"


static DEFINE_PER_CPU(struct oplus_rq, sa_orq) __maybe_unused;
int global_debug_enabled;
EXPORT_SYMBOL(global_debug_enabled);
int global_sched_assist_enabled;
EXPORT_SYMBOL(global_sched_assist_enabled);
int global_sched_assist_scene;
EXPORT_SYMBOL(global_sched_assist_scene);
struct sched_assist_locking_ops *locking_ops;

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
	return NULL;
}
EXPORT_SYMBOL_GPL(get_oplus_rq);

void oplus_set_ux_state_lock(struct task_struct *t, int ux_state, int inherit_type, bool need_lock_rq)
{
}
EXPORT_SYMBOL(oplus_set_ux_state_lock);

noinline int tracing_mark_write(const char *buf)
{
	trace_printk(buf);
	return 0;
}

void ux_state_systrace_c(unsigned int cpu, struct task_struct *p)
{
}
EXPORT_SYMBOL_GPL(ux_state_systrace_c);

bool test_task_ux(struct task_struct *task)
{
	return false;
}
EXPORT_SYMBOL_GPL(test_task_ux);

int get_ux_state_type(struct task_struct *task)
{
	return 0;
}
EXPORT_SYMBOL_GPL(get_ux_state_type);

bool test_inherit_ux(struct task_struct *task, int type)
{
	return false;
}
EXPORT_SYMBOL_GPL(test_inherit_ux);

void inc_inherit_ux_refs(struct task_struct *task, int type)
{
}
EXPORT_SYMBOL_GPL(inc_inherit_ux_refs);

bool test_set_inherit_ux(struct task_struct *task)
{
	return false;
}
EXPORT_SYMBOL_GPL(test_set_inherit_ux);

void set_inherit_ux(struct task_struct *task, int type, int depth, int inherit_val, bool need_inc_refs)
{
}
EXPORT_SYMBOL_GPL(set_inherit_ux);

void reset_inherit_ux(struct task_struct *inherit_task, struct task_struct *ux_task, int reset_type)
{
}
EXPORT_SYMBOL_GPL(reset_inherit_ux);

void unset_inherit_ux_value(struct task_struct *task, int type, int value)
{
}
EXPORT_SYMBOL_GPL(unset_inherit_ux_value);

void unset_inherit_ux(struct task_struct *task, int type)
{
}
EXPORT_SYMBOL_GPL(unset_inherit_ux);

void ohm_action_trig_with_msg(int type, char *msg)
{
}
EXPORT_SYMBOL_GPL(ohm_action_trig_with_msg);

bool fg_task(struct task_struct *p)
{
	return false;
}
EXPORT_SYMBOL_GPL(fg_task);

bool bg_task(struct task_struct *p)
{
	return false;
}
EXPORT_SYMBOL_GPL(bg_task);

bool ta_task(struct task_struct *p)
{
	return false;
}
EXPORT_SYMBOL_GPL(ta_task);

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

MODULE_DESCRIPTION("Oplus Sched Assist Vender Hooks Driver");
MODULE_LICENSE("GPL v2");
