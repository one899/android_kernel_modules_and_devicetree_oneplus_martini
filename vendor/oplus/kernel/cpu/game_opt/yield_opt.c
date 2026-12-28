#include "yield_opt.h"
#include "game_ctrl.h"

#define YIELD_DECAY_SCALE 1024
#define YIELD_SINGLE_SLEEP_DECAY_PCT 80

int game_pid_yield = 0;

struct yield_opt_params yield_opt_params = {
	.enable = 0,
	.frame_per_sec = 120,
	.frame_time_ns = NSEC_PER_SEC / 120,
	.min_yield_sleep = 20000ULL,
	.max_yield_sleep = 80000ULL,
	.yield_duration = 5000ULL,
	.yield_sleep_threshold = 3,
	.smooth_weight = 70,
};

DEFINE_PER_CPU(struct sched_yield_state, ystate);

enum yield_opt_tunable_type {
	YIELD_OPT_ENABLE,
	YIELD_OPT_FRAME_PER_SEC,
	YIELD_OPT_MIN_SLEEP,
	YIELD_OPT_MAX_SLEEP,
	YIELD_OPT_DURATION,
	YIELD_OPT_SLEEP_THRESHOLD,
	YIELD_OPT_SMOOTH_WEIGHT,
	YIELD_OPT_PID,
};

struct yield_opt_tunable {
	const char *name;
	enum yield_opt_tunable_type type;
};

static const struct yield_opt_tunable yield_opt_tunables[] = {
	{"enable", YIELD_OPT_ENABLE},
	{"fps", YIELD_OPT_FRAME_PER_SEC},
	{"min_yield_sleep", YIELD_OPT_MIN_SLEEP},
	{"max_yield_sleep", YIELD_OPT_MAX_SLEEP},
	{"duration", YIELD_OPT_DURATION},
	{"sleep_threshold", YIELD_OPT_SLEEP_THRESHOLD},
	{"smooth_weight", YIELD_OPT_SMOOTH_WEIGHT},
	{"yield_pid", YIELD_OPT_PID},
};

static void reset_yield_state(void)
{
	int cpu;
	unsigned long flags;

	for_each_possible_cpu(cpu) {
		struct sched_yield_state *ys = &per_cpu(ystate, cpu);

		raw_spin_lock_irqsave(&ys->lock, flags);
		ys->last_yield_time = 0;
		ys->last_update_time = 0;
		ys->yield_cnt = 0;
		ys->sleep = 0;
		ys->sleep_times = 0;
		ys->avg_burst_sleep = 0;
		ys->avg_burst_cnt = 0;
		ys->avg_burst_idx = 0;
		memset(ys->avg_burst_samples, 0, sizeof(ys->avg_burst_samples));
		ys->burst_sleep_sum = 0;
		raw_spin_unlock_irqrestore(&ys->lock, flags);
	}
}

static void reset_yield_opt_params(void)
{
	yield_opt_params.enable = 0;
	yield_opt_params.frame_per_sec = 120;
	yield_opt_params.min_yield_sleep = 20000ULL;
	yield_opt_params.max_yield_sleep = 80000ULL;
	yield_opt_params.yield_duration = 5000ULL;
	yield_opt_params.yield_sleep_threshold = 3;
	yield_opt_params.smooth_weight = 70;
}

static int yield_opt_param_show(struct seq_file *m, void *v)
{
	seq_printf(m,
		"yield_opt:{\"enable\":%d; \"frame_per_sec\":%d; \"min_yield_sleep\":%llu; \"max_yield_sleep\":%llu; \"yield_duration\":%llu; \"yield_sleep_threshold\":%d; \"smooth_weight\":%d}\n",
		yield_opt_params.enable, yield_opt_params.frame_per_sec,
		(unsigned long long)yield_opt_params.min_yield_sleep,
		(unsigned long long)yield_opt_params.max_yield_sleep,
		(unsigned long long)yield_opt_params.yield_duration,
		yield_opt_params.yield_sleep_threshold,
		yield_opt_params.smooth_weight);
	return 0;
}

static int yield_opt_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, yield_opt_param_show, pde_data(inode));
}

static const struct proc_ops yield_opt_proc_ops = {
	.proc_open      = yield_opt_proc_open,
	.proc_read      = seq_read,
	.proc_lseek		= seq_lseek,
	.proc_release	= single_release,
};

static int yield_opt_tunable_show(struct seq_file *m, void *v)
{
	const struct yield_opt_tunable *tunable = m->private;

	switch (tunable->type) {
	case YIELD_OPT_ENABLE:
		seq_printf(m, "%d\n", yield_opt_params.enable);
		break;
	case YIELD_OPT_FRAME_PER_SEC:
		seq_printf(m, "%d\n", yield_opt_params.frame_per_sec);
		break;
	case YIELD_OPT_MIN_SLEEP:
		seq_printf(m, "%llu\n",
			(unsigned long long)yield_opt_params.min_yield_sleep);
		break;
	case YIELD_OPT_MAX_SLEEP:
		seq_printf(m, "%llu\n",
			(unsigned long long)yield_opt_params.max_yield_sleep);
		break;
	case YIELD_OPT_DURATION:
		seq_printf(m, "%llu\n",
			(unsigned long long)yield_opt_params.yield_duration);
		break;
	case YIELD_OPT_SLEEP_THRESHOLD:
		seq_printf(m, "%d\n", yield_opt_params.yield_sleep_threshold);
		break;
	case YIELD_OPT_SMOOTH_WEIGHT:
		seq_printf(m, "%d\n", yield_opt_params.smooth_weight);
		break;
	case YIELD_OPT_PID:
		seq_printf(m, "%d\n", game_pid_yield);
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static int yield_opt_tunable_open(struct inode *inode, struct file *file)
{
	return single_open(file, yield_opt_tunable_show, pde_data(inode));
}

static ssize_t yield_opt_tunable_write(struct file *file, const char __user *buf,
		size_t count, loff_t *ppos)
{
	const struct yield_opt_tunable *tunable = pde_data(file_inode(file));
	char *data;
	u64 value;
	int ret;

	data = kmalloc(count + 1, GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	if (copy_from_user(data, buf, count)) {
		kfree(data);
		return -EFAULT;
	}

	data[count] = '\0';
	ret = kstrtou64(strstrip(data), 10, &value);
	if (ret) {
		kfree(data);
		return ret;
	}

	switch (tunable->type) {
	case YIELD_OPT_ENABLE:
		if (value > 2) {
			kfree(data);
			return -EINVAL;
		}
		yield_opt_params.enable = value;
		if (value == 0) {
			reset_yield_opt_params();
		}
		break;
	case YIELD_OPT_FRAME_PER_SEC:
		if (!value || value > INT_MAX) {
			kfree(data);
			return -EINVAL;
		}
		yield_opt_params.frame_time_ns = div64_u64(NSEC_PER_SEC, value);
		yield_opt_params.frame_per_sec = value;
		break;
	case YIELD_OPT_MIN_SLEEP:
		if (!value || value > yield_opt_params.max_yield_sleep) {
			kfree(data);
			return -EINVAL;
		}
		yield_opt_params.min_yield_sleep = value;
		break;
	case YIELD_OPT_MAX_SLEEP:
		if (value < yield_opt_params.min_yield_sleep) {
			kfree(data);
			return -EINVAL;
		}
		yield_opt_params.max_yield_sleep = value;
		break;
	case YIELD_OPT_DURATION:
		if (!value) {
			kfree(data);
			return -EINVAL;
		}
		yield_opt_params.yield_duration = value;
		break;
	case YIELD_OPT_SLEEP_THRESHOLD:
		if (value > INT_MAX) {
			kfree(data);
			return -EINVAL;
		}
		yield_opt_params.yield_sleep_threshold = value;
		break;
	case YIELD_OPT_SMOOTH_WEIGHT:
		if (value > 100) {
			kfree(data);
			return -EINVAL;
		}
		yield_opt_params.smooth_weight = value;
		break;
	case YIELD_OPT_PID:
		if (value > INT_MAX) {
			kfree(data);
			return -EINVAL;
		}
		game_pid_yield = value;
		break;
	default:
		kfree(data);
		return -EINVAL;
	}

	reset_yield_state();
	kfree(data);
	return count;
}

static const struct proc_ops yield_opt_tunable_proc_ops = {
	.proc_write		= yield_opt_tunable_write,
	.proc_open		= yield_opt_tunable_open,
	.proc_read		= seq_read,
	.proc_lseek		= seq_lseek,
	.proc_release	= single_release,
};

static inline void yield_update_sleep_base(struct sched_yield_state *ys)
{
	u64 min_yield_sleep = yield_opt_params.min_yield_sleep;
	u64 max_yield_sleep = yield_opt_params.max_yield_sleep;
	u64 burst_sleep_sum = min_t(u64, ys->burst_sleep_sum, max_yield_sleep);
	u64 avg_burst_sum = 0;
	u64 scale;
	u64 coeff;
	u64 target_sleep;
	int i;

	if (!ys->sleep_times) {
		ys->sleep = 0;
		return;
	}

	ys->avg_burst_samples[ys->avg_burst_idx] = burst_sleep_sum;
	ys->avg_burst_idx = (ys->avg_burst_idx + 1) % YIELD_AVG_BURST_WINDOW;
	if (ys->avg_burst_cnt < YIELD_AVG_BURST_WINDOW)
		ys->avg_burst_cnt++;

	for (i = 0; i < ys->avg_burst_cnt; i++)
		avg_burst_sum += ys->avg_burst_samples[i];
	ys->avg_burst_sleep = div64_u64(avg_burst_sum, ys->avg_burst_cnt);

	if (ys->sleep_times == 1) {
		target_sleep = div64_u64(burst_sleep_sum * YIELD_SINGLE_SLEEP_DECAY_PCT, 100);
	} else {
		scale = YIELD_DECAY_SCALE;
		coeff = 0;
		for (i = 0; i < ys->sleep_times - 1 && scale; i++) {
			coeff += scale;
			scale >>= 1;
		}
		coeff += scale >> 1;
		target_sleep = div64_u64(burst_sleep_sum * YIELD_DECAY_SCALE, coeff);
	}

	target_sleep = max_t(u64, target_sleep, min_yield_sleep);
	ys->sleep = min_t(u64, target_sleep, max_yield_sleep);
}

static inline void yield_reset_burst(struct sched_yield_state *ys)
{
	ys->yield_cnt = 0;
	ys->sleep_times = 0;
	ys->burst_sleep_sum = 0;
}

static inline u64 yield_calc_sleep_now(struct sched_yield_state *ys,
			u64 burst_expire_ns)
{
	int yield_sleep_threshold = yield_opt_params.yield_sleep_threshold;
	unsigned long yield_over_threshold = ys->yield_cnt - yield_sleep_threshold;
	u64 min_yield_sleep = yield_opt_params.min_yield_sleep;
	u64 max_yield_sleep = yield_opt_params.max_yield_sleep;
	u64 yield_sleep_step = yield_opt_params.yield_duration;
	int smooth_weight = yield_opt_params.smooth_weight;
	u64 default_sleep = max_t(u64, burst_expire_ns >> 5, min_yield_sleep);
	u64 target_sleep;
	u64 sleep;

	if (!ys->sleep_times) {
		target_sleep = ys->sleep ? ys->sleep : default_sleep;
		if (ys->avg_burst_cnt)
			sleep = div64_u64(ys->avg_burst_sleep * smooth_weight +
				target_sleep * (100 - smooth_weight), 100);
		else
			sleep = target_sleep;
		sleep += yield_over_threshold * yield_sleep_step;
		ys->sleep = min_t(u64, sleep, max_yield_sleep);
	}

	if (!ys->sleep_times)
		return ys->sleep;

	return max_t(u64, ys->sleep >> ys->sleep_times, min_yield_sleep);
}

static void android_rvh_before_do_sched_yield_handler(void *unused, long *skip)
{
	unsigned long flags;
	struct sched_yield_state *ys;
	int cpu = raw_smp_processor_id(), burst_expired;
	u64 frame_time_ns = yield_opt_params.frame_time_ns;
	u64 min_yield_sleep = yield_opt_params.min_yield_sleep;
	u64 sleep_now = 0;
	u64 sleep_us = 0;
	u64 yield_delta = 0;
	u64 burst_expire_ns = frame_time_ns >> 1;
	u64 sleep_once_cap = burst_expire_ns >> 2;
	u64 burst_sleep_cap = burst_expire_ns + (burst_expire_ns >> 1);
	u64 burst_sleep_left = 0;
	unsigned long trace_yield_cnt;
	int trace_sleep_times;
	int yield_sleep_threshold = yield_opt_params.yield_sleep_threshold;
	u64 wc;

	if (!yield_opt_params.enable || current->pid != game_pid_yield || *skip)
		return;

	if (yield_opt_params.enable == 2) {
		/*simple yield opt mode*/
		*skip = 1;
		sleep_now = div64_u64(min_yield_sleep, 1000);
		usleep_range_state(sleep_now, sleep_now, TASK_IDLE);
		return;
	}

	wc = sched_clock();
	ys = &per_cpu(ystate, cpu);
	raw_spin_lock_irqsave(&ys->lock, flags);

	if (ys->last_yield_time)
		yield_delta = wc - ys->last_yield_time;
	burst_expired = !ys->last_yield_time || yield_delta >= burst_expire_ns;
	if (burst_expired) {
		yield_update_sleep_base(ys);
		yield_reset_burst(ys);
		ys->last_update_time = wc;
	}

	ys->yield_cnt++;
	trace_yield_cnt = ys->yield_cnt;

	if (ys->yield_cnt >= yield_sleep_threshold) {
		sleep_now = yield_calc_sleep_now(ys, burst_expire_ns);
		if (sleep_now > sleep_once_cap)
			sleep_now = sleep_once_cap;
		if (ys->burst_sleep_sum < burst_sleep_cap) {
			burst_sleep_left = burst_sleep_cap - ys->burst_sleep_sum;
			if (sleep_now > burst_sleep_left)
				sleep_now = burst_sleep_left;
		} else {
			sleep_now = 0;
		}
		if (sleep_now) {
			*skip = 1;
			ys->sleep_times++;
		}
	}

	ys->last_yield_time = wc;
	trace_sleep_times = ys->sleep_times;

	systrace_c_printk("sleep_ns", ys->sleep);
	systrace_c_printk("avg_burst_sleep", ys->avg_burst_sleep);
	if (sleep_now)
		sleep_us = div64_u64(sleep_now + 999, 1000);
	systrace_c_printk("real_sleep_us", sleep_us);

	if (sleep_now) {
		ys->burst_sleep_sum += sleep_now;
		raw_spin_unlock_irqrestore(&ys->lock, flags);
		usleep_range_state(sleep_us, sleep_us, TASK_IDLE);
		return;
	}

	raw_spin_unlock_irqrestore(&ys->lock, flags);
}

static void register_yield_vendor_hook(void)
{
	int ret;

	REGISTER_TRACE_VH(android_rvh_before_do_sched_yield,
				android_rvh_before_do_sched_yield_handler);
}

static void init_yield_state(void)
{
	int cpu;
	struct sched_yield_state *ys;

	for_each_possible_cpu(cpu) {
		ys = &per_cpu(ystate, cpu);
		raw_spin_lock_init(&ys->lock);
	}

	reset_yield_state();
	reset_yield_opt_params();
}

int yield_opt_init(void)
{
	int i;
	struct proc_dir_entry *yield_param_dir;

	init_yield_state();
	register_yield_vendor_hook();

	yield_param_dir = proc_mkdir("yield_param", game_opt_dir);
	if (!yield_param_dir)
		return -ENOMEM;

	proc_create_data("yield_opt", 0444, yield_param_dir, &yield_opt_proc_ops, NULL);
	for (i = 0; i < ARRAY_SIZE(yield_opt_tunables); i++) {
		proc_create_data(yield_opt_tunables[i].name, 0664, yield_param_dir,
				&yield_opt_tunable_proc_ops, (void *)&yield_opt_tunables[i]);
	}
	return 0;
}
