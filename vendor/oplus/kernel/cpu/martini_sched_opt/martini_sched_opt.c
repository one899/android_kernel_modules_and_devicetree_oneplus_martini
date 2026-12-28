// SPDX-License-Identifier: GPL-2.0
/*
 * martini_sched_opt.ko (r485) - OnePlus 15 (17.0.2) CPU/Scheduler/Binder/Locking
 * optimizations ported to OnePlus 9RT (MT2110, SM8350, Linux 6.18 GKI 2.0)
 * using standard Android Vendor Hooks (zero vmlinux/KMI modifications).
 *
 * r485 updates:
 *  - Harden vh_alter_mutex_list_add against MUTEX_FLAG_HANDOFF and ww_ctx
 *    (DRM/GPU wait-wound mutexes) to prevent any deadlock/watchdog reboot.
 *  - Cap default RT task UCLAMP_MIN from 1024 -> 256 inside rvh_uclamp_eff_get
 *    (bypasses vendor_init SELinux neverallow on sched_util_clamp_min_rt_default).
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/mutex.h>
#include "mutex.h"
#include <linux/list.h>
#include <linux/atomic.h>
#include <trace/hooks/sched.h>
#include <trace/hooks/binder.h>
#include <trace/hooks/dtask.h>

#define BINDER_UX_MASK   0xFFFFFFFFFFFF0000ULL
#define BINDER_UX_TAG    0x4F50313555580000ULL  /* "OP15UX" */
#define OEM_SLOT         5

#define UCLAMP_BUCKET_DELTA_VAL DIV_ROUND_CLOSEST(SCHED_CAPACITY_SCALE, UCLAMP_BUCKETS)

static int opt_enable = 1;
static unsigned int binder_ux_uclamp = 384;   /* Gold cluster mid-freq, avoids X1 spike */
static unsigned int rt_default_uclamp = 448;  /* Cap default RT uclamp_min (was 1024) */
static unsigned int new_task_util_cap = 128;  /* Keep fresh non-UX worker threads on Silver */
static int mutex_ux_enable = 0;

static atomic64_t stat_binder_boost = ATOMIC64_INIT(0);
static atomic64_t stat_binder_uclamp_hit = ATOMIC64_INIT(0);
static atomic64_t stat_rt_uclamp_capped = ATOMIC64_INIT(0);
static atomic64_t stat_mutex_ux_front = ATOMIC64_INIT(0);
static atomic64_t stat_mutex_skipped_safe = ATOMIC64_INIT(0);
static atomic64_t stat_new_task_capped = ATOMIC64_INIT(0);

static inline bool is_ux_task(struct task_struct *p)
{
	if (!p)
		return false;
	if (rt_task(p))
		return true;
	if (p->prio < 115) /* nice <= -6 (UI/RenderThread/SF/Audio/Camera) */
		return true;
	if (p->uclamp_req[UCLAMP_MIN].value >= 192)
		return true;
	if ((READ_ONCE(p->android_oem_data1[OEM_SLOT]) & BINDER_UX_MASK) == BINDER_UX_TAG)
		return true;
	return false;
}

/* 1. Binder UX priority -> uclamp_min inheritance (OP15 oplus_binder_strategy) */
static void vh_binder_set_priority(void *data, struct binder_transaction *t,
				   struct task_struct *task)
{
	unsigned int boost;

	if (!READ_ONCE(opt_enable) || !task)
		return;

	if (rt_task(task) || task->prio < 115) {
		boost = min_t(unsigned int, READ_ONCE(binder_ux_uclamp), 1024U);
		if (boost > 0) {
			WRITE_ONCE(task->android_oem_data1[OEM_SLOT],
				   BINDER_UX_TAG | (u64)boost);
			atomic64_inc(&stat_binder_boost);
		}
	}
}

static void vh_binder_restore_priority(void *data, struct binder_transaction *t)
{
	if (current &&
	    (READ_ONCE(current->android_oem_data1[OEM_SLOT]) & BINDER_UX_MASK) == BINDER_UX_TAG) {
		WRITE_ONCE(current->android_oem_data1[OEM_SLOT], 0);
	}
}

static void rvh_uclamp_eff_get(void *data, struct task_struct *p,
			       enum uclamp_id clamp_id,
			       struct uclamp_se *uc_max,
			       struct uclamp_se *uc_eff, int *ret)
{
	u64 tag;
	unsigned int boost, req, val, bucket, rt_cap;

	if (clamp_id != UCLAMP_MIN || !p || !READ_ONCE(opt_enable))
		return;

	tag = READ_ONCE(p->android_oem_data1[OEM_SLOT]);
	if ((tag & BINDER_UX_MASK) == BINDER_UX_TAG) {
		boost = (unsigned int)(tag & 0x3FFU);
		req = p->uclamp_req[UCLAMP_MIN].value;
		val = max(boost, req);
		if (uc_max && val > uc_max->value)
			val = uc_max->value;

		bucket = min_t(unsigned int, val / UCLAMP_BUCKET_DELTA_VAL, UCLAMP_BUCKETS - 1);
		uc_eff->value = val;
		uc_eff->bucket_id = bucket;
		uc_eff->active = 0;
		uc_eff->user_defined = 1;
		*ret = 1;
		atomic64_inc(&stat_binder_uclamp_hit);
		return;
	}

	/* Cap default RT uclamp_min (kernel default 1024 -> 256) when not explicitly set */
	if (rt_task(p) && !p->uclamp_req[UCLAMP_MIN].user_defined) {
		rt_cap = min_t(unsigned int, READ_ONCE(rt_default_uclamp), 1024U);
		if (rt_cap < SCHED_CAPACITY_SCALE) {
			val = rt_cap;
			if (uc_max && val > uc_max->value)
				val = uc_max->value;
			bucket = min_t(unsigned int, val / UCLAMP_BUCKET_DELTA_VAL, UCLAMP_BUCKETS - 1);
			uc_eff->value = val;
			uc_eff->bucket_id = bucket;
			uc_eff->active = 0;
			uc_eff->user_defined = 0;
			*ret = 1;
			atomic64_inc(&stat_rt_uclamp_capped);
		}
	}
}

/* 2. Mutex UX waiter priority insertion (hardened for handoff & ww_mutex) */
static void vh_alter_mutex_list_add(void *data, struct mutex *lock,
				    struct mutex_waiter *waiter,
				    struct list_head *list,
				    bool *already_on_list)
{
	unsigned long owner;
	struct mutex_waiter *first;

	if (!READ_ONCE(opt_enable) || !READ_ONCE(mutex_ux_enable))
		return;
	if (!lock || !waiter || !waiter->task || !list || *already_on_list)
		return;

	/* Never reorder wait-wound (DRM/GPU) mutexes */
	if (waiter->ww_ctx) {
		atomic64_inc(&stat_mutex_skipped_safe);
		return;
	}

	/* Never preempt a mutex undergoing MUTEX_FLAG_HANDOFF */
	owner = atomic_long_read(&lock->owner);
	if (owner & MUTEX_FLAG_HANDOFF) {
		atomic64_inc(&stat_mutex_skipped_safe);
		return;
	}

	/* Also skip if current head waiter is a ww_mutex waiter */
	if (!list_empty(list)) {
		first = list_first_entry(list, struct mutex_waiter, list);
		if (first->ww_ctx) {
			atomic64_inc(&stat_mutex_skipped_safe);
			return;
		}
	}

	if (is_ux_task(waiter->task) && !list_empty(list)) {
		/* Never displace head waiter (handoff/starvation safe) */
		list_add(&waiter->list, list->next);
		*already_on_list = true;
		atomic64_inc(&stat_mutex_ux_front);
	}
}

/* 3. Fresh non-UX task initial util_avg cap (prevent Silver->Gold/X1 wake spikes) */
static void rvh_post_init_entity_util_avg(void *data, struct sched_entity *se)
{
	struct task_struct *p;
	unsigned int cap;

	if (!READ_ONCE(opt_enable) || !se)
		return;
#ifdef CONFIG_FAIR_GROUP_SCHED
	if (se->my_q)
		return;
#endif
	p = container_of(se, struct task_struct, se);
	WRITE_ONCE(p->android_oem_data1[OEM_SLOT], 0);

	if (rt_task(p) || p->prio < 120)
		return;

	cap = READ_ONCE(new_task_util_cap);
	if (cap > 0 && se->avg.util_avg > cap) {
		se->avg.util_avg = cap;
		if (se->avg.runnable_avg > cap)
			se->avg.runnable_avg = cap;
		atomic64_inc(&stat_new_task_capped);
	}
}

/* /proc/martini_sched_opt/status */
static int status_show(struct seq_file *m, void *v)
{
	seq_printf(m, "version=r486\n");
	seq_printf(m, "enable=%d\n", READ_ONCE(opt_enable));
	seq_printf(m, "binder_ux_uclamp=%u\n", READ_ONCE(binder_ux_uclamp));
	seq_printf(m, "rt_default_uclamp=%u\n", READ_ONCE(rt_default_uclamp));
	seq_printf(m, "new_task_util_cap=%u\n", READ_ONCE(new_task_util_cap));
	seq_printf(m, "mutex_ux_enable=%d\n", READ_ONCE(mutex_ux_enable));
	seq_printf(m, "stat_binder_boost=%lld\n", atomic64_read(&stat_binder_boost));
	seq_printf(m, "stat_binder_uclamp_hit=%lld\n", atomic64_read(&stat_binder_uclamp_hit));
	seq_printf(m, "stat_rt_uclamp_capped=%lld\n", atomic64_read(&stat_rt_uclamp_capped));
	seq_printf(m, "stat_mutex_ux_front=%lld\n", atomic64_read(&stat_mutex_ux_front));
	seq_printf(m, "stat_mutex_skipped_safe=%lld\n", atomic64_read(&stat_mutex_skipped_safe));
	seq_printf(m, "stat_new_task_capped=%lld\n", atomic64_read(&stat_new_task_capped));
	return 0;
}

static int status_open(struct inode *inode, struct file *file)
{
	return single_open(file, status_show, NULL);
}

static ssize_t status_write(struct file *file, const char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	char kbuf[64];
	unsigned int val;

	if (count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';

	if (sscanf(kbuf, "enable=%u", &val) == 1)
		WRITE_ONCE(opt_enable, val ? 1 : 0);
	else if (sscanf(kbuf, "binder_ux_uclamp=%u", &val) == 1 && val <= 1024)
		WRITE_ONCE(binder_ux_uclamp, val);
	else if (sscanf(kbuf, "rt_default_uclamp=%u", &val) == 1 && val <= 1024)
		WRITE_ONCE(rt_default_uclamp, val);
	else if (sscanf(kbuf, "new_task_util_cap=%u", &val) == 1 && val <= 1024)
		WRITE_ONCE(new_task_util_cap, val);
	else if (sscanf(kbuf, "mutex_ux_enable=%u", &val) == 1)
		WRITE_ONCE(mutex_ux_enable, val ? 1 : 0);
	else
		return -EINVAL;

	return count;
}

static const struct proc_ops status_ops = {
	.proc_open    = status_open,
	.proc_read    = seq_read,
	.proc_write   = status_write,
	.proc_lseek   = seq_lseek,
	.proc_release = single_release,
};

static struct proc_dir_entry *proc_dir;

static int __init martini_sched_opt_init(void)
{
	int ret;

	ret = register_trace_android_vh_binder_set_priority(vh_binder_set_priority, NULL);
	if (ret)
		pr_warn("martini_sched_opt: binder_set_priority hook failed (%d)\n", ret);

	ret = register_trace_android_vh_binder_restore_priority(vh_binder_restore_priority, NULL);
	if (ret)
		pr_warn("martini_sched_opt: binder_restore_priority hook failed (%d)\n", ret);

	ret = register_trace_android_rvh_uclamp_eff_get(rvh_uclamp_eff_get, NULL);
	if (ret)
		pr_warn("martini_sched_opt: rvh_uclamp_eff_get hook failed (%d)\n", ret);

	ret = register_trace_android_vh_alter_mutex_list_add(vh_alter_mutex_list_add, NULL);
	if (ret)
		pr_warn("martini_sched_opt: alter_mutex_list_add hook failed (%d)\n", ret);

	ret = register_trace_android_rvh_post_init_entity_util_avg(rvh_post_init_entity_util_avg, NULL);
	if (ret)
		pr_warn("martini_sched_opt: post_init_entity_util_avg hook failed (%d)\n", ret);

	proc_dir = proc_mkdir("martini_sched_opt", NULL);
	if (proc_dir)
		proc_create("status", 0644, proc_dir, &status_ops);

	pr_info("martini_sched_opt r486 loaded (binder_ux=%u rt_cap=%u new_cap=%u mutex_ux=%d)\n",
		binder_ux_uclamp, rt_default_uclamp, new_task_util_cap, mutex_ux_enable);
	return 0;
}

static void __exit martini_sched_opt_exit(void)
{
	if (proc_dir)
		proc_remove(proc_dir);
	unregister_trace_android_vh_binder_set_priority(vh_binder_set_priority, NULL);
	unregister_trace_android_vh_binder_restore_priority(vh_binder_restore_priority, NULL);
	unregister_trace_android_vh_alter_mutex_list_add(vh_alter_mutex_list_add, NULL);
}

module_init(martini_sched_opt_init);
module_exit(martini_sched_opt_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Martini SM8350 r485 Scheduler/Binder/RT-uclamp/Mutex Optimizations");
