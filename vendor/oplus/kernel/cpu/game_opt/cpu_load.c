// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2022 Oplus. All rights reserved.
 */

#include <linux/types.h>
#include <linux/cpu.h>
#include <linux/slab.h>
#include <linux/ktime.h>
#include <linux/percpu-defs.h>
#include <linux/spinlock.h>
#include <linux/cpufreq.h>
#include <linux/cpumask.h>
#include <linux/cpuidle.h>
#include <linux/seq_file.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>
#include <trace/hooks/cpuidle.h>
#include <trace/hooks/cpufreq.h>
#include <trace/hooks/sched.h>

#include "game_ctrl.h"
#include "cpu_cycle_qcom.h"

struct time_in_state {
	spinlock_t lock;
	u64 last_read;
	u64 last_update;
	unsigned int *freq_table;
	u64 *time;
	unsigned int time_array_size;
	unsigned int time_byte_size;
	unsigned int max_freq;
	unsigned int max_freq_state;
	unsigned int max_idle_state;
	/* 0=active 1=idle */
	unsigned int cur_idle_idx;
	/* 0~freq_num-1 */
	unsigned int cur_freq_idx;
	/* cycle accounting for idle exit->enter (active) */
	u64 active_start_cycle;
	u64 cycle_accum;
	bool cycle_in_idle;
};

static DEFINE_PER_CPU(struct time_in_state, stats_info);

static bool initialized = false;
#ifdef UTIL_CYCLE_CAL
static int cycle_util_enable = 1;
#else
static int cycle_util_enable = 0;
#endif

/* called with icpu->lock held */
static void inline update_cur_state(struct time_in_state *icpu, u64 now, int cpu)
{
	u64 delta_time, cur_cycle;
	unsigned int pos;

	delta_time = now - icpu->last_update;
	pos = icpu->cur_idle_idx * icpu->max_freq_state + icpu->cur_freq_idx;
	/* sanity check, almid: 5120983 */
	if (pos >= icpu->time_array_size)
		pos = icpu->time_array_size - 1;
	icpu->time[pos] += delta_time;
	icpu->last_update = now;

	/* active (non-idle): accumulate exit_idle -> enter_idle cycles */
	if (READ_ONCE(cycle_util_enable) && icpu->cur_idle_idx == 0 &&
	    !icpu->cycle_in_idle) {
		cur_cycle = game_opt_get_gclk_cycle_counter(cpu);
		if (cur_cycle >= icpu->active_start_cycle)
			icpu->cycle_accum += cur_cycle - icpu->active_start_cycle;
		icpu->active_start_cycle = cur_cycle;
	}

	if (g_debug_enable) {
		char buf[32];
		snprintf(buf, sizeof(buf), "active_start_cycle%d", cpu);
		systrace_c_printk(buf, icpu->active_start_cycle);
		snprintf(buf, sizeof(buf), "cycle_accum%d", cpu);
		systrace_c_printk(buf, icpu->cycle_accum);
	}
}

/* called with icpu->lock held */
static void inline reset_cur_state_after_read(struct time_in_state *icpu,
					     u64 now, int cpu)
{
	memset(icpu->time, 0, icpu->time_byte_size);
	icpu->last_read = icpu->last_update = now;
	icpu->cycle_accum = 0;
	if (!icpu->cycle_in_idle)
		icpu->active_start_cycle = game_opt_get_gclk_cycle_counter(cpu);
}

static void get_cpu_load(int cpu, int *util_pct, int *busy_pct)
{
	unsigned int i;
	u64 now, delta_time, delta_idle = 0, timeadjfreq_time = 0, timeadjfreq_cycle = 0;
	struct time_in_state *icpu = per_cpu_ptr(&stats_info, cpu);
	unsigned long flags;
	int freq = 0;
	int  util_pct_cycle = 0, util_pct_time = 0;
	if (!initialized)
		return;

	now = ktime_to_us(ktime_get());

	spin_lock_irqsave(&icpu->lock, flags);

	update_cur_state(icpu, now, cpu);

	delta_time = now - icpu->last_read;

	if (READ_ONCE(cycle_util_enable))
		/*
		 * cycle ≈ freq_Hz * time_s = freq_kHz * time_us / 1000
		 * original timeadjfreq = freq_kHz * time_us = cycle * 1000
		 */
		timeadjfreq_cycle = icpu->cycle_accum * 1000;
	for (i = 0; i < icpu->max_freq_state; i++)
		timeadjfreq_time += icpu->freq_table[i] * icpu->time[i];


	for (i = 0; i < icpu->max_freq_state; i++)
		delta_idle += icpu->time[icpu->max_freq_state + i];

	if (timeadjfreq_time <= 0)
		util_pct_time = 0;
	else {
		util_pct_time = div64_u64(100 * timeadjfreq_time, delta_time * icpu->max_freq);
		if (delta_time > delta_idle)
			freq = div64_u64(timeadjfreq_time, (delta_time - delta_idle));
	}

	if (timeadjfreq_cycle <= 0)
		util_pct_cycle = 0;
	else {
		util_pct_cycle = div64_u64(100 * timeadjfreq_cycle, delta_time * icpu->max_freq);
		if (delta_time > delta_idle)
			freq = div64_u64(timeadjfreq_cycle, (delta_time - delta_idle));
	}

	if (delta_time <= delta_idle)
		*busy_pct = 0;
	else
		*busy_pct = div64_u64(100 * (delta_time - delta_idle), delta_time);

	if (READ_ONCE(cycle_util_enable))
		*util_pct = util_pct_cycle;
	else
		*util_pct = util_pct_time;

	if (g_debug_enable) {
		char buf[32];

		snprintf(buf, sizeof(buf), "timeadjfreq_cycle%d", cpu);
		systrace_c_printk(buf, timeadjfreq_cycle);
		snprintf(buf, sizeof(buf), "delta_time%d", cpu);
		systrace_c_printk(buf, delta_time);
		snprintf(buf, sizeof(buf), "util_pct%d", cpu);
		systrace_c_printk(buf, *util_pct);
	}

	reset_cur_state_after_read(icpu, now, cpu);

	spin_unlock_irqrestore(&icpu->lock, flags);
}

static void time_in_state_update_idle(int cpu, unsigned int new_idle_index)
{
	struct time_in_state *icpu = NULL;
	unsigned long flags;
	u64 cur_cycle;

	if (!initialized || cpu < 0 || cpu >= nr_cpu_ids)
		return;

	icpu = per_cpu_ptr(&stats_info, cpu);
	if (new_idle_index >= icpu->max_idle_state)
		return;

	spin_lock_irqsave(&icpu->lock, flags);
	/* if currently active, update_cur_state will flush cycle_accum first */
	update_cur_state(icpu, ktime_to_us(ktime_get()), cpu);
	icpu->cur_idle_idx = new_idle_index;

	if (READ_ONCE(cycle_util_enable)) {
		cur_cycle = game_opt_get_gclk_cycle_counter(cpu);
		if (new_idle_index == 1) {
			/* idle enter: active window closed by update_cur_state */
			icpu->cycle_in_idle = true;
		} else {
			/* idle exit: start a new active window */
			icpu->active_start_cycle = cur_cycle;
			icpu->cycle_in_idle = false;
		}
	}
	if (g_debug_enable) {
		char buf[32];
		snprintf(buf, sizeof(buf), "cur_idle_idx%d", cpu);
		systrace_c_printk(buf, icpu->cur_idle_idx);
	}
	spin_unlock_irqrestore(&icpu->lock, flags);
}

static void time_in_state_update_freq(struct cpumask *cpus, int new_freq_index)
{
	int cpu;
	struct time_in_state *icpu = NULL;
	u64 now;
	unsigned long flags;

	if (!initialized || cpus == NULL || cpumask_empty(cpus))
		return;

	icpu = per_cpu_ptr(&stats_info, cpumask_first(cpus));
	if (new_freq_index >= icpu->max_freq_state)
		return;
	if (icpu->cur_freq_idx == new_freq_index)
		return;

	now = ktime_to_us(ktime_get());
	for_each_cpu(cpu, cpus) {
		icpu = per_cpu_ptr(&stats_info, cpu);
		spin_lock_irqsave(&icpu->lock, flags);
		update_cur_state(icpu, now, cpu);
		icpu->cur_freq_idx = new_freq_index;
		spin_unlock_irqrestore(&icpu->lock, flags);
	}
}

static inline bool need_stat_cpu_load(void)
{
	return (atomic_read(&have_valid_game_pid) > 0) || (atomic_read(&have_valid_render_pid) > 0);
}

static void android_vh_cpu_idle_enter(void *unused, int *state, struct cpuidle_device *dev)
{
	if (!need_stat_cpu_load() && !READ_ONCE(cycle_util_enable))
		return;

	if (*state < 0) {
		return;
	}

	time_in_state_update_idle(dev->cpu, 1);
}

static void android_vh_cpu_idle_exit(void *unused, int state, struct cpuidle_device *dev)
{
	if (!need_stat_cpu_load() && !READ_ONCE(cycle_util_enable))
		return;

	time_in_state_update_idle(dev->cpu, 0);
}

static void android_vh_cpufreq_fast_switch(void *data, struct cpufreq_policy *policy,
		unsigned int *target_freq, unsigned int old_target_freq)
{
	int new_freq_index;

	if (!need_stat_cpu_load())
		return;

	new_freq_index = cpufreq_table_find_index_l(policy, *target_freq, true);
	if (new_freq_index < 0)
		return;

	time_in_state_update_freq(policy->cpus, new_freq_index);
}

static int time_in_state_init(void)
{
	int cpu, freq_index;
	struct time_in_state *icpu = NULL;
	unsigned int alloc_size, i, count;
	struct cpufreq_frequency_table *pos = NULL;

	for_each_present_cpu(cpu) {
		icpu = per_cpu_ptr(&stats_info, cpu);

		icpu->max_idle_state = 2; /* 0 active, 1 idle */
		icpu->cur_idle_idx = 0;
		icpu->cycle_accum = 0;
		icpu->active_start_cycle = 0;
		icpu->cycle_in_idle = false;

		CLASS(policy, policy)(cpu);
		if (!policy) goto err_out;

		icpu->max_freq = policy->cpuinfo.max_freq;

		count = cpufreq_table_count_valid_entries(policy);
		if (!count)
			goto err_out;

		icpu->max_freq_state = count;
		icpu->time_array_size = icpu->max_idle_state * icpu->max_freq_state;
		icpu->time_byte_size = icpu->time_array_size * sizeof(u64);
		alloc_size = icpu->max_freq_state * sizeof(unsigned int) + icpu->time_byte_size;
		icpu->freq_table = kzalloc(alloc_size, GFP_KERNEL);
		if (icpu->freq_table == NULL) {
			pr_err("time in stats alloc fail for cpu:%d\n", cpu);
			goto err_out;
		}
		icpu->time = (u64 *)(icpu->freq_table + icpu->max_freq_state);

		i = 0;
		cpufreq_for_each_valid_entry(pos, policy->freq_table)
			icpu->freq_table[i++] = pos->frequency;

		freq_index = cpufreq_table_find_index_l(policy, policy->cur, true);
		if ((freq_index < 0) || (freq_index >= count))
			goto err_out;
		icpu->cur_freq_idx = freq_index;

		spin_lock_init(&icpu->lock);
		icpu->last_read = icpu->last_update = ktime_to_us(ktime_get());
	}

	register_trace_android_vh_cpu_idle_enter(android_vh_cpu_idle_enter, NULL);
	register_trace_android_vh_cpu_idle_exit(android_vh_cpu_idle_exit, NULL);
	register_trace_android_vh_cpufreq_fast_switch(android_vh_cpufreq_fast_switch, NULL);

	initialized = true;

err_out:
	if (!initialized) {
		for_each_present_cpu(cpu) {
			icpu = per_cpu_ptr(&stats_info, cpu);

			if (icpu->freq_table != NULL) {
				kfree(icpu->freq_table);
				icpu->freq_table = NULL;
			}
		}
	}

	return 0;
}

static DEFINE_MUTEX(cl_mutex);
static char cpu_load_buf[512];
static ssize_t clb_len;
static bool cpu_load_is_ready = false;
static u64 last_read = 0;

static void read_cpu_load_data(void)
{
	int cpu;
	int util_pct = 60, busy_pct = 90;
	u64 now = ktime_get_ns();
	u64 delta = now - last_read;
	int interval;
	bool just_init = false;

	if (!initialized) {
		time_in_state_init();
		just_init = true;
	}

	if (delta > 1000000000) /* 1s */
		delta = 1000000000;
	interval = (int)delta;
	last_read = now;

	memset(cpu_load_buf, 0, sizeof(cpu_load_buf));
	clb_len = 0;

	for_each_possible_cpu(cpu) {
		if (need_stat_cpu_load() && !just_init)
			get_cpu_load(cpu, &util_pct, &busy_pct);
		clb_len += snprintf(cpu_load_buf + clb_len, sizeof(cpu_load_buf) - clb_len,
			"CPU:%d busy_pct:%d util_pct:%d\n", cpu, busy_pct, util_pct);
	}

	snprintf(cpu_load_buf + clb_len, sizeof(cpu_load_buf) - clb_len,
		"interval:%d\n", interval);
}

void cl_notify_frame_produce(void)
{
	mutex_lock(&cl_mutex);

	read_cpu_load_data();
	cpu_load_is_ready = true;

	mutex_unlock(&cl_mutex);
}

static int cpu_load_show(struct seq_file *m, void *v)
{
	mutex_lock(&cl_mutex);

	if (!cpu_load_is_ready)
		read_cpu_load_data();
	cpu_load_is_ready = false;

	if (clb_len > 0)
		seq_puts(m, cpu_load_buf);

	mutex_unlock(&cl_mutex);

	return 0;
}

static int cpu_load_proc_open(struct inode *inode, struct file *filp)
{
	return single_open(filp, cpu_load_show, inode);
}

static const struct proc_ops cpu_load_proc_ops = {
	.proc_open		= cpu_load_proc_open,
	.proc_read		= seq_read,
	.proc_lseek		= seq_lseek,
	.proc_release	= single_release,
};

/* for tencent amt */
static char gamt_buffer[2048];
static DEFINE_MUTEX(gamt_mutex);

static int gamt_show(struct seq_file *m, void *v)
{
	mutex_lock(&gamt_mutex);
	seq_puts(m, gamt_buffer);
	mutex_unlock(&gamt_mutex);

	return 0;
}

static int gamt_proc_open(struct inode *inode, struct file *filp)
{
	return single_open(filp, gamt_show, inode);
}

static ssize_t gamt_proc_write(struct file *file, const char __user *buf,
	size_t count, loff_t *ppos)
{
	int ret;

	mutex_lock(&gamt_mutex);
	ret = simple_write_to_buffer(gamt_buffer, sizeof(gamt_buffer) - 1, ppos, buf, count);
	mutex_unlock(&gamt_mutex);

	return ret;
}

static const struct proc_ops gamt_proc_ops = {
	.proc_open		= gamt_proc_open,
	.proc_write		= gamt_proc_write,
	.proc_read		= seq_read,
	.proc_lseek		= seq_lseek,
	.proc_release	= single_release,
};

static ssize_t cycle_util_enable_proc_write(struct file *file,
	const char __user *buf, size_t count, loff_t *ppos)
{
	char page[32] = {0};
	int value, cpu;
	struct time_in_state *icpu;
	unsigned long flags;

	if (count >= sizeof(page))
		return -EINVAL;

	if (copy_from_user(page, buf, count))
		return -EFAULT;

	if (kstrtoint(page, 10, &value))
		return -EINVAL;

	WRITE_ONCE(cycle_util_enable, value > 0 ? 1 : 0);

	if (initialized) {
		for_each_possible_cpu(cpu) {
			icpu = per_cpu_ptr(&stats_info, cpu);
			spin_lock_irqsave(&icpu->lock, flags);
			icpu->cycle_accum = 0;
			icpu->cycle_in_idle = false;
			icpu->active_start_cycle = 0;
			spin_unlock_irqrestore(&icpu->lock, flags);
		}
	}

	return count;
}

static ssize_t cycle_util_enable_proc_read(struct file *file,
	char __user *buf, size_t count, loff_t *ppos)
{
	char page[32] = {0};
	int len;

	len = sprintf(page, "%d\n", READ_ONCE(cycle_util_enable));

	return simple_read_from_buffer(buf, count, ppos, page, len);
}

static const struct proc_ops cycle_util_enable_proc_ops = {
	.proc_write		= cycle_util_enable_proc_write,
	.proc_read		= cycle_util_enable_proc_read,
	.proc_lseek		= default_llseek,
};

int cpu_load_init(void)
{
	proc_create_data("cpu_load", 0444, game_opt_dir, &cpu_load_proc_ops, NULL);
	proc_create_data("gamt", 0664, game_opt_dir, &gamt_proc_ops, NULL);
	proc_create_data("cycle_util_enable", 0664, game_opt_dir,
			 &cycle_util_enable_proc_ops, NULL);

	return 0;
}
