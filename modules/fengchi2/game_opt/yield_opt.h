#ifndef __YIELD_OPT__
#define __YIELD_OPT__

#include <linux/sched.h>
#include <linux/init.h>
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/smp.h>
#include <linux/tick.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/irq_work.h>
#include <linux/cpufreq.h>
#include <linux/kthread.h>
#include <linux/sched/clock.h>
#include <uapi/linux/sched/types.h>
#include <../../kernel/time/tick-sched.h>
#include <trace/hooks/sched.h>
#include <linux/delay.h>


#define YIELD_AVG_BURST_WINDOW 5

#define REGISTER_TRACE_VH(vender_hook, handler) \
{ \
	ret = register_trace_##vender_hook(handler, NULL); \
	if (ret) { \
		pr_err("failed to register_trace_"#vender_hook", ret=%d\n", ret); \
	} \
}

#define HMBIRD_CPUFREQ_WINDOW_ROLLOVER	BIT(31)

struct sched_yield_state {
	raw_spinlock_t	lock;
	/* Burst state for dense sched_yield calls on this CPU. */
	u64				last_yield_time;
	u64				last_update_time;
	/* Yield attempts in the current burst. */
	unsigned long	yield_cnt;
	/* Adaptive sleep duration used only after yield_cnt reaches threshold. */
	u64				sleep;
	/* Real sleeps in the current burst, used to decay repeated sleeps. */
	int sleep_times;
	/* Historical average of total real sleep per burst. */
	u64				avg_burst_sleep;
	int				avg_burst_cnt;
	int				avg_burst_idx;
	u64				avg_burst_samples[YIELD_AVG_BURST_WINDOW];
	/* Accumulated real sleep in the current burst, used as a budget guard. */
	u64				burst_sleep_sum;
};

struct yield_opt_params {
	int enable;
	int frame_per_sec;
	u64 frame_time_ns;
	u64 min_yield_sleep;
	u64 max_yield_sleep;
	u64 yield_duration;
	int yield_sleep_threshold;
	int smooth_weight;
};

DECLARE_PER_CPU(struct sched_yield_state, ystate);

int yield_opt_init(void);

#endif // __YIELD_OPT__