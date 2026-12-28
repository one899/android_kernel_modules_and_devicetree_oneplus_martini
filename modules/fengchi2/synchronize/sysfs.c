// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2022 Oplus. All rights reserved.
 */

#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <asm/div64.h>

#include "locking_main.h"
#include "debug.h"

/* Default off */
int thread_info_ctrl = 0;

#ifdef CONFIG_OPLUS_LOCKING_DEBUG
DEFINE_PER_CPU(struct lk_debug_event_state, lk_debug_event_states) = {{0}};
#endif

static ssize_t thread_ctrl_write(struct file *file, const char __user *buf,
			       size_t count, loff_t *ppos)
{
	char kbuf[5] = {0};
	int err, onoff;

	if (count >= 5)
		return -EFAULT;

	if (copy_from_user(kbuf, buf, count)) {
		pr_err("ERROR : Failed to copy_from_user to set thread_ctrl flag \n");
		return -EFAULT;
	}
	err = kstrtoint(strstrip(kbuf), 0, &onoff);
	if (err < 0) {
		pr_err("ERROR : Failed to kstrtoint to set thread_ctrl flag \n");
		return -EFAULT;
	}

	thread_info_ctrl = !!onoff;
	return count;
}

static int thread_ctrl_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", thread_info_ctrl);
	return 0;
}

static int thread_ctrl_open(struct inode *inode, struct file *file)
{
	return single_open(file, thread_ctrl_show, inode);
}

static const struct proc_ops thread_ctrl_ops = {
	.proc_open		= thread_ctrl_open,
	.proc_write		= thread_ctrl_write,
	.proc_read		= seq_read,
	.proc_lseek		= seq_lseek,
	.proc_release	= single_release,
};

static int stats_show(struct seq_file *m, void *v)
{
#ifdef CONFIG_OPLUS_LOCKING_DEBUG
	unsigned long lk_hit_mmap_locked_direct_reclaim = 0;
	int cpu;
	for_each_online_cpu(cpu)
		lk_hit_mmap_locked_direct_reclaim += per_cpu(lk_debug_event_states, cpu)
					      .event[LK_HIT_MMAP_LOCKED_DIRECT_RECLAIM];
	seq_printf(m, "lk_hit_mmap_locked_direct_reclaim %lu\n", lk_hit_mmap_locked_direct_reclaim);
#else
	seq_puts(m, "lk_debug_disabled 1\n");
#endif
	return 0;
}

static int stats_open(struct inode *inode, struct file *file)
{
	return single_open(file, stats_show, inode);
}

static const struct proc_ops stats_ops = {
	.proc_open		= stats_open,
	.proc_read		= seq_read,
	.proc_lseek		= seq_lseek,
	.proc_release	= single_release,
};

#define OPLUS_LOCKING_PROC_DIR		"oplus_locking"
struct proc_dir_entry *d_oplus_locking;
EXPORT_SYMBOL(d_oplus_locking);

void lk_sysfs_init(void)
{
	d_oplus_locking = proc_mkdir(OPLUS_LOCKING_PROC_DIR, NULL);

	if (d_oplus_locking) {
		proc_create("thread_info_ctrl", S_IRUGO | S_IWUGO, d_oplus_locking,
			&thread_ctrl_ops);
		proc_create("stats", S_IRUGO, d_oplus_locking, &stats_ops);

		pr_info("sysfs init success!!\n");
	}
}

void lk_sysfs_exit(void)
{
	if (d_oplus_locking) {
		remove_proc_entry("stats", d_oplus_locking);
		remove_proc_entry("thread_info_ctrl", d_oplus_locking);
		remove_proc_entry(OPLUS_LOCKING_PROC_DIR, NULL);
	}
}
