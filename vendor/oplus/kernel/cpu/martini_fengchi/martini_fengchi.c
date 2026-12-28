// SPDX-License-Identifier: GPL-2.0
/*
 * martini_fengchi.ko - Fengchi Game Architecture Kernel Engine for SM8350 (OnePlus 9RT)
 *
 * Implements standard-KMI, GKI-2.0-compatible kernel interfaces for ColorOS 17.0.2
 * game optimization without modifying vmlinux or breaking vmlinux.symvers:
 *   - /proc/game_opt/ (game_pid, render_thread_info, heavy_task_info, rt_info,
 *     cpu_load, cpu_min_freq, cpu_max_freq, fake_cpu7_cpuinfo_max_freq,
 *     early_detect/, frame_load_track/, frame_sync/, gpu_ctrl/, io_boost/)
 *   - /proc/oplus_frame_boost/{sys_ctrl,game_ed_info}
 *   - /proc/oplus_scheduler/sched_assist/{lb_enable,pipeline_pids_cpus,im_flag_app}
 *
 * Hardware actions:
 *   - SM8350 3-cluster (cpu0-3, cpu4-6, cpu7) FREQ_QOS_MIN / FREQ_QOS_MAX
 *   - Per-thread uclamp_min / uclamp_max via sched_setattr_nocheck()
 *   - Closed-loop frame-time EWMA predictor & chase-frame frequency booster
 *   - Automatic 2s watchdog releasing all floors/clamps on game exit or idle
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/cpufreq.h>
#include <linux/pm_qos.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <uapi/linux/sched/types.h>
#include <linux/pid.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/ktime.h>
#include <linux/slab.h>
#include <linux/cpumask.h>
#include <linux/string.h>

#define NR_CLUSTERS 3
static const int cluster_cpus[NR_CLUSTERS] = { 0, 4, 7 };
static const s32 cluster_chase_cap[NR_CLUSTERS] = { 1497600, 1900800, 2208000 };

#define MAX_TRACKED_TIDS 32

struct fengchi_state {
	struct mutex lock;
	bool qos_ready[NR_CLUSTERS];
	struct freq_qos_request qos_min[NR_CLUSTERS];
	struct freq_qos_request qos_max[NR_CLUSTERS];
	s32 req_min[NR_CLUSTERS];
	s32 req_max[NR_CLUSTERS];
	s32 chase_min[NR_CLUSTERS];

	/* Active game tracking */
	pid_t game_pid;
	pid_t render_tids[MAX_TRACKED_TIDS];
	int nr_render_tids;
	pid_t io_tids[MAX_TRACKED_TIDS];
	int nr_io_tids;

	/* Frame load prediction & chase-frame */
	int ed_enable;
	int flt_enable;
	int target_fps;
	int std_window_size;
	u64 last_frame_ns;
	u64 ewma_frame_us;
	u64 last_frame_us;
	u32 hot_frames;
	u32 cool_frames;
	u32 chase_level; /* 0..4 */
	u32 total_frames;
	u32 jank_frames;

	/* Sched assist / frame boost / gpu / io_boost state */
	int lb_enable;
	int im_flag_app;
	int fb_sys_ctrl;
	int gpu_policy;
	int gpu_driver_target;
	int io_boost_enable;
	u32 io_boost_uclamp;
	u32 io_boost_dur_ms;
	u64 io_boost_expire_ns;
	int fake_cpu7_max;
	int sync_ctrl;

	struct delayed_work watchdog;
};

static struct fengchi_state g_fc;

static struct proc_dir_entry *dir_game_opt;
static struct proc_dir_entry *dir_early_detect;
static struct proc_dir_entry *dir_flt;
static struct proc_dir_entry *dir_fsync;
static struct proc_dir_entry *dir_gpu_ctrl;
static struct proc_dir_entry *dir_io_boost;
static struct proc_dir_entry *dir_frame_boost;
static struct proc_dir_entry *dir_oplus_sched;
static struct proc_dir_entry *dir_sched_assist;

static void fc_init_qos_locked(void)
{
	int c;

	for (c = 0; c < NR_CLUSTERS; c++) {
		struct cpufreq_policy *pol;

		if (g_fc.qos_ready[c])
			continue;
		pol = cpufreq_cpu_get(cluster_cpus[c]);
		if (!pol)
			continue;
		if (freq_qos_add_request(&pol->constraints, &g_fc.qos_min[c],
					 FREQ_QOS_MIN, 0) == 0) {
			if (freq_qos_add_request(&pol->constraints, &g_fc.qos_max[c],
						 FREQ_QOS_MAX, S32_MAX) == 0) {
				g_fc.qos_ready[c] = true;
			} else {
				freq_qos_remove_request(&g_fc.qos_min[c]);
			}
		}
		cpufreq_cpu_put(pol);
	}
}

static void fc_apply_qos_locked(void)
{
	int c;

	fc_init_qos_locked();
	for (c = 0; c < NR_CLUSTERS; c++) {
		s32 eff_min, eff_max;

		if (!g_fc.qos_ready[c])
			continue;
		eff_min = max(g_fc.req_min[c], g_fc.chase_min[c]);
		eff_max = g_fc.req_max[c] > 0 ? g_fc.req_max[c] : S32_MAX;
		if (eff_min > eff_max)
			eff_min = eff_max;
		freq_qos_update_request(&g_fc.qos_min[c], eff_min);
		freq_qos_update_request(&g_fc.qos_max[c], eff_max);
	}
}

static int fc_set_task_uclamp(pid_t tid, u32 umin, u32 umax)
{
	struct pid *pid;
	struct task_struct *tsk;
	struct sched_attr attr;
	int ret = -ESRCH;

	if (tid <= 0)
		return -EINVAL;

	pid = find_get_pid(tid);
	if (!pid)
		return -ESRCH;

	tsk = get_pid_task(pid, PIDTYPE_PID);
	put_pid(pid);
	if (!tsk)
		return -ESRCH;

	memset(&attr, 0, sizeof(attr));
	attr.size = sizeof(attr);
	attr.sched_flags = SCHED_FLAG_KEEP_ALL | SCHED_FLAG_UTIL_CLAMP_MIN |
			   SCHED_FLAG_UTIL_CLAMP_MAX;
	attr.sched_util_min = min_t(u32, umin, 1024);
	attr.sched_util_max = min_t(u32, umax, 1024);
	ret = sched_setattr_nocheck(tsk, &attr);
	put_task_struct(tsk);
	return ret;
}

static void fc_clear_tids_uclamp(pid_t *tids, int *nr)
{
	int i;

	for (i = 0; i < *nr; i++)
		fc_set_task_uclamp(tids[i], 0, 1024);
	*nr = 0;
}

static void fc_reset_all_locked(void)
{
	int c;

	for (c = 0; c < NR_CLUSTERS; c++) {
		g_fc.req_min[c] = 0;
		g_fc.req_max[c] = 0;
		g_fc.chase_min[c] = 0;
	}
	fc_apply_qos_locked();
	fc_clear_tids_uclamp(g_fc.render_tids, &g_fc.nr_render_tids);
	fc_clear_tids_uclamp(g_fc.io_tids, &g_fc.nr_io_tids);
	g_fc.chase_level = 0;
	g_fc.hot_frames = 0;
	g_fc.cool_frames = 0;
	g_fc.last_frame_ns = 0;
	g_fc.io_boost_enable = 0;
	g_fc.io_boost_expire_ns = 0;
}

static bool fc_pid_alive(pid_t tgid)
{
	struct pid *pid;
	struct task_struct *tsk;
	bool alive = false;

	if (tgid <= 0)
		return false;
	pid = find_get_pid(tgid);
	if (!pid)
		return false;
	tsk = get_pid_task(pid, PIDTYPE_TGID);
	put_pid(pid);
	if (tsk) {
		alive = !(tsk->flags & PF_EXITING);
		put_task_struct(tsk);
	}
	return alive;
}

static void fc_watchdog_fn(struct work_struct *work)
{
	u64 now = ktime_get_ns();
	bool reschedule = false;

	mutex_lock(&g_fc.lock);

	/* Auto-release if active game exited */
	if (g_fc.game_pid > 0 && !fc_pid_alive(g_fc.game_pid)) {
		pr_info("martini_fengchi: game_pid %d exited, auto-releasing resources\n",
			g_fc.game_pid);
		g_fc.game_pid = 0;
		g_fc.ed_enable = 0;
		fc_reset_all_locked();
	}

	/* Auto-decay chase-frame boost if no frames reported for 1.5s */
	if (g_fc.chase_level > 0 && g_fc.last_frame_ns > 0 &&
	    now - g_fc.last_frame_ns > 1500000000ULL) {
		g_fc.chase_level = 0;
		g_fc.chase_min[0] = 0;
		g_fc.chase_min[1] = 0;
		g_fc.chase_min[2] = 0;
		fc_apply_qos_locked();
	}

	/* Auto-expire I/O boost */
	if (g_fc.io_boost_enable && g_fc.io_boost_expire_ns > 0 &&
	    now >= g_fc.io_boost_expire_ns) {
		fc_clear_tids_uclamp(g_fc.io_tids, &g_fc.nr_io_tids);
		g_fc.io_boost_enable = 0;
		g_fc.io_boost_expire_ns = 0;
	}

	if (g_fc.game_pid > 0 || g_fc.chase_level > 0 || g_fc.io_boost_enable)
		reschedule = true;

	mutex_unlock(&g_fc.lock);

	if (reschedule)
		schedule_delayed_work(&g_fc.watchdog, msecs_to_jiffies(2000));
}

static void fc_arm_watchdog(void)
{
	schedule_delayed_work(&g_fc.watchdog, msecs_to_jiffies(2000));
}

/* Helper to read small user string */
static int fc_copy_user_buf(const char __user *ubuf, size_t len, char *kbuf, size_t klen)
{
	size_t n = min(len, klen - 1);

	if (copy_from_user(kbuf, ubuf, n))
		return -EFAULT;
	kbuf[n] = '\0';
	return (int)n;
}

/* ---- /proc/game_opt/game_pid ---- */
static int game_pid_show(struct seq_file *m, void *v)
{
	mutex_lock(&g_fc.lock);
	seq_printf(m, "%d\n", g_fc.game_pid);
	mutex_unlock(&g_fc.lock);
	return 0;
}

static ssize_t game_pid_write(struct file *f, const char __user *ubuf,
			      size_t len, loff_t *ppos)
{
	char buf[32];
	int pid = 0;

	if (fc_copy_user_buf(ubuf, len, buf, sizeof(buf)) < 0)
		return -EFAULT;
	if (kstrtoint(strim(buf), 10, &pid) < 0)
		return -EINVAL;

	mutex_lock(&g_fc.lock);
	if (pid <= 0) {
		g_fc.game_pid = 0;
		g_fc.ed_enable = 0;
		fc_reset_all_locked();
	} else {
		if (g_fc.game_pid != pid) {
			fc_reset_all_locked();
			g_fc.game_pid = pid;
			g_fc.total_frames = 0;
			g_fc.jank_frames = 0;
		}
		fc_arm_watchdog();
	}
	mutex_unlock(&g_fc.lock);
	return len;
}

/* ---- /proc/game_opt/cpu_min_freq & cpu_max_freq ---- */
static void fc_parse_cluster_freqs(char *buf, s32 out[NR_CLUSTERS])
{
	int vals[3] = { 0, 0, 0 };
	int cnt;

	/* Supports either "f0 f4 f7" or "0:f0 4:f4 7:f7" */
	if (strchr(buf, ':')) {
		char *p = buf, *tok;

		while ((tok = strsep(&p, " \t\n,")) != NULL) {
			int cpu = -1, freq = 0;

			if (!*tok)
				continue;
			if (sscanf(tok, "%d:%d", &cpu, &freq) == 2) {
				if (cpu >= 0 && cpu <= 3)
					out[0] = freq;
				else if (cpu >= 4 && cpu <= 6)
					out[1] = freq;
				else if (cpu == 7)
					out[2] = freq;
			}
		}
		return;
	}

	cnt = sscanf(buf, "%d %d %d", &vals[0], &vals[1], &vals[2]);
	if (cnt >= 1)
		out[0] = vals[0];
	if (cnt >= 2)
		out[1] = vals[1];
	if (cnt >= 3)
		out[2] = vals[2];
}

static int cpu_min_freq_show(struct seq_file *m, void *v)
{
	mutex_lock(&g_fc.lock);
	seq_printf(m, "0:%d 4:%d 7:%d (chase: %d %d %d)\n",
		   g_fc.req_min[0], g_fc.req_min[1], g_fc.req_min[2],
		   g_fc.chase_min[0], g_fc.chase_min[1], g_fc.chase_min[2]);
	mutex_unlock(&g_fc.lock);
	return 0;
}

static ssize_t cpu_min_freq_write(struct file *f, const char __user *ubuf,
				  size_t len, loff_t *ppos)
{
	char buf[128];

	if (fc_copy_user_buf(ubuf, len, buf, sizeof(buf)) < 0)
		return -EFAULT;
	mutex_lock(&g_fc.lock);
	fc_parse_cluster_freqs(buf, g_fc.req_min);
	fc_apply_qos_locked();
	if (g_fc.req_min[0] || g_fc.req_min[1] || g_fc.req_min[2])
		fc_arm_watchdog();
	mutex_unlock(&g_fc.lock);
	return len;
}

static int cpu_max_freq_show(struct seq_file *m, void *v)
{
	mutex_lock(&g_fc.lock);
	seq_printf(m, "0:%d 4:%d 7:%d\n",
		   g_fc.req_max[0], g_fc.req_max[1], g_fc.req_max[2]);
	mutex_unlock(&g_fc.lock);
	return 0;
}

static ssize_t cpu_max_freq_write(struct file *f, const char __user *ubuf,
				  size_t len, loff_t *ppos)
{
	char buf[128];

	if (fc_copy_user_buf(ubuf, len, buf, sizeof(buf)) < 0)
		return -EFAULT;
	mutex_lock(&g_fc.lock);
	fc_parse_cluster_freqs(buf, g_fc.req_max);
	fc_apply_qos_locked();
	mutex_unlock(&g_fc.lock);
	return len;
}

/* ---- /proc/game_opt/render_thread_info ---- */
static int render_thread_show(struct seq_file *m, void *v)
{
	int i;

	mutex_lock(&g_fc.lock);
	for (i = 0; i < g_fc.nr_render_tids; i++) {
		struct pid *pid = find_get_pid(g_fc.render_tids[i]);
		struct task_struct *tsk = pid ? get_pid_task(pid, PIDTYPE_PID) : NULL;

		if (pid)
			put_pid(pid);
		if (tsk) {
			seq_printf(m, "%d %s %llu\n", tsk->pid, tsk->comm,
				   (unsigned long long)tsk->se.sum_exec_runtime);
			put_task_struct(tsk);
		}
	}
	mutex_unlock(&g_fc.lock);
	return 0;
}

static ssize_t render_thread_write(struct file *f, const char __user *ubuf,
				   size_t len, loff_t *ppos)
{
	char buf[256], *p, *tok;

	if (fc_copy_user_buf(ubuf, len, buf, sizeof(buf)) < 0)
		return -EFAULT;

	mutex_lock(&g_fc.lock);
	fc_clear_tids_uclamp(g_fc.render_tids, &g_fc.nr_render_tids);
	p = buf;
	while ((tok = strsep(&p, " \t\n,")) != NULL &&
	       g_fc.nr_render_tids < MAX_TRACKED_TIDS) {
		int tid = 0, umin = 512;

		if (!*tok)
			continue;
		if (sscanf(tok, "%d:%d", &tid, &umin) >= 1 && tid > 0) {
			g_fc.render_tids[g_fc.nr_render_tids++] = tid;
			fc_set_task_uclamp(tid, umin, 1024);
		}
	}
	if (g_fc.nr_render_tids > 0)
		fc_arm_watchdog();
	mutex_unlock(&g_fc.lock);
	return len;
}

/* ---- /proc/game_opt/heavy_task_info & rt_info & cpu_load ---- */
static int heavy_task_show(struct seq_file *m, void *v)
{
	struct pid *pid;
	struct task_struct *leader, *t;
	int count = 0;

	mutex_lock(&g_fc.lock);
	if (g_fc.game_pid <= 0) {
		mutex_unlock(&g_fc.lock);
		return 0;
	}
	pid = find_get_pid(g_fc.game_pid);
	mutex_unlock(&g_fc.lock);

	if (!pid)
		return 0;
	rcu_read_lock();
	leader = pid_task(pid, PIDTYPE_TGID);
	if (leader) {
		for_each_thread(leader, t) {
			if (count++ >= 24)
				break;
			seq_printf(m, "%d\t%s\t%llu\n", t->pid, t->comm,
				   (unsigned long long)t->se.sum_exec_runtime);
		}
	}
	rcu_read_unlock();
	put_pid(pid);
	return 0;
}

static int cpu_load_show(struct seq_file *m, void *v)
{
	int cpu;

	for_each_online_cpu(cpu) {
		unsigned int freq = cpufreq_quick_get(cpu);

		seq_printf(m, "cpu%d freq=%u\n", cpu, freq);
	}
	return 0;
}

/* ---- /proc/game_opt/early_detect/frame_produce & chase-frame loop ---- */
static void fc_record_frame_locked(u64 frame_us)
{
	u64 budget_us;
	int i;

	if (g_fc.target_fps <= 0)
		g_fc.target_fps = 60;
	budget_us = div_u64(1000000ULL, g_fc.target_fps);

	g_fc.last_frame_ns = ktime_get_ns();
	g_fc.last_frame_us = frame_us;
	if (g_fc.ewma_frame_us == 0)
		g_fc.ewma_frame_us = frame_us;
	else
		g_fc.ewma_frame_us = (g_fc.ewma_frame_us * 3 + frame_us) >> 2;
	g_fc.total_frames++;
	if (frame_us > budget_us)
		g_fc.jank_frames++;

	if (!g_fc.ed_enable)
		return;

	if (frame_us > (budget_us * 85) / 100) {
		g_fc.hot_frames++;
		g_fc.cool_frames = 0;
		if (g_fc.chase_level < 4)
			g_fc.chase_level++;
	} else if (frame_us < (budget_us * 70) / 100) {
		g_fc.cool_frames++;
		g_fc.hot_frames = 0;
		if (g_fc.cool_frames >= 4 && g_fc.chase_level > 0) {
			g_fc.chase_level--;
			g_fc.cool_frames = 0;
		}
	}

	/* Scale SM8350 cluster floors smoothly by chase_level (0..4) */
	if (g_fc.chase_level == 0) {
		g_fc.chase_min[0] = 0;
		g_fc.chase_min[1] = 0;
		g_fc.chase_min[2] = 0;
	} else {
		g_fc.chase_min[0] = (cluster_chase_cap[0] * g_fc.chase_level) / 4;
		g_fc.chase_min[1] = (cluster_chase_cap[1] * g_fc.chase_level) / 4;
		g_fc.chase_min[2] = (cluster_chase_cap[2] * g_fc.chase_level) / 4;
	}
	fc_apply_qos_locked();

	/* Boost tracked render threads proportionally */
	for (i = 0; i < g_fc.nr_render_tids; i++) {
		u32 umin = 448 + g_fc.chase_level * 112; /* 448..896 */

		fc_set_task_uclamp(g_fc.render_tids[i], umin, 1024);
	}
	fc_arm_watchdog();
}

static int frame_produce_show(struct seq_file *m, void *v)
{
	mutex_lock(&g_fc.lock);
	seq_printf(m, "fps=%d ed=%d last_us=%llu ewma_us=%llu chase=%u total=%u jank=%u\n",
		   g_fc.target_fps, g_fc.ed_enable,
		   (unsigned long long)g_fc.last_frame_us,
		   (unsigned long long)g_fc.ewma_frame_us,
		   g_fc.chase_level, g_fc.total_frames, g_fc.jank_frames);
	mutex_unlock(&g_fc.lock);
	return 0;
}

static ssize_t frame_produce_write(struct file *f, const char __user *ubuf,
				   size_t len, loff_t *ppos)
{
	char buf[64];
	u64 val = 0;

	if (fc_copy_user_buf(ubuf, len, buf, sizeof(buf)) < 0)
		return -EFAULT;
	if (kstrtou64(strim(buf), 10, &val) < 0)
		val = 0;

	mutex_lock(&g_fc.lock);
	if (val > 100 && val < 200000) {
		/* Caller provided frame duration in microseconds directly */
		fc_record_frame_locked(val);
	} else {
		/* Caller signaled a frame boundary; compute delta from last timestamp */
		u64 now = ktime_get_ns();

		if (g_fc.last_frame_ns > 0 && now > g_fc.last_frame_ns) {
			u64 dt_us = div_u64(now - g_fc.last_frame_ns, 1000);

			if (dt_us > 1000 && dt_us < 200000)
				fc_record_frame_locked(dt_us);
			else
				g_fc.last_frame_ns = now;
		} else {
			g_fc.last_frame_ns = now;
		}
	}
	mutex_unlock(&g_fc.lock);
	return len;
}

/* ---- /proc/game_opt/io_boost/boost_tasks ---- */
static int io_boost_tasks_show(struct seq_file *m, void *v)
{
	int i;

	mutex_lock(&g_fc.lock);
	seq_printf(m, "enable=%d uclamp=%u dur_ms=%u tids=",
		   g_fc.io_boost_enable, g_fc.io_boost_uclamp, g_fc.io_boost_dur_ms);
	for (i = 0; i < g_fc.nr_io_tids; i++)
		seq_printf(m, "%d%s", g_fc.io_tids[i],
			   i + 1 < g_fc.nr_io_tids ? "," : "");
	seq_puts(m, "\n");
	mutex_unlock(&g_fc.lock);
	return 0;
}

static ssize_t io_boost_tasks_write(struct file *f, const char __user *ubuf,
				    size_t len, loff_t *ppos)
{
	char buf[256], *p, *tok;

	if (fc_copy_user_buf(ubuf, len, buf, sizeof(buf)) < 0)
		return -EFAULT;

	mutex_lock(&g_fc.lock);
	fc_clear_tids_uclamp(g_fc.io_tids, &g_fc.nr_io_tids);
	p = buf;
	while ((tok = strsep(&p, " \t\n,")) != NULL &&
	       g_fc.nr_io_tids < MAX_TRACKED_TIDS) {
		int tid = 0;

		if (!*tok)
			continue;
		if (kstrtoint(tok, 10, &tid) == 0 && tid > 0) {
			g_fc.io_tids[g_fc.nr_io_tids++] = tid;
			fc_set_task_uclamp(tid, g_fc.io_boost_uclamp, 1024);
		}
	}
	if (g_fc.nr_io_tids > 0) {
		g_fc.io_boost_enable = 1;
		g_fc.io_boost_expire_ns = ktime_get_ns() +
			(u64)g_fc.io_boost_dur_ms * 1000000ULL;
		fc_arm_watchdog();
	}
	mutex_unlock(&g_fc.lock);
	return len;
}

/* ---- /proc/oplus_scheduler/sched_assist/pipeline_pids_cpus ---- */
static ssize_t pipeline_pids_write(struct file *f, const char __user *ubuf,
				   size_t len, loff_t *ppos)
{
	char buf[256], *p, *tok;

	if (fc_copy_user_buf(ubuf, len, buf, sizeof(buf)) < 0)
		return -EFAULT;

	p = buf;
	while ((tok = strsep(&p, " \t\n,")) != NULL) {
		int tid = 0, umin = 640;

		if (!*tok)
			continue;
		if (sscanf(tok, "%d:%d", &tid, &umin) >= 1 && tid > 0)
			fc_set_task_uclamp(tid, umin, 1024);
	}
	return len;
}

/* Generic integer proc node macro */
#define DEFINE_INT_PROC(name, field)					\
static int name##_show(struct seq_file *m, void *v)			\
{									\
	mutex_lock(&g_fc.lock);						\
	seq_printf(m, "%d\n", g_fc.field);				\
	mutex_unlock(&g_fc.lock);					\
	return 0;							\
}									\
static int name##_open(struct inode *in, struct file *f)		\
{									\
	return single_open(f, name##_show, NULL);			\
}									\
static ssize_t name##_write(struct file *f, const char __user *ubuf,	\
			    size_t len, loff_t *ppos)			\
{									\
	char buf[32];							\
	int val = 0;							\
	if (fc_copy_user_buf(ubuf, len, buf, sizeof(buf)) < 0)		\
		return -EFAULT;						\
	if (kstrtoint(strim(buf), 10, &val) < 0)			\
		return -EINVAL;						\
	mutex_lock(&g_fc.lock);						\
	g_fc.field = val;						\
	mutex_unlock(&g_fc.lock);					\
	return len;							\
}									\
static const struct proc_ops name##_ops = {				\
	.proc_open    = name##_open,					\
	.proc_read    = seq_read,					\
	.proc_write   = name##_write,					\
	.proc_lseek   = seq_lseek,					\
	.proc_release = single_release,					\
}

DEFINE_INT_PROC(ed_enable, ed_enable);
DEFINE_INT_PROC(target_fps, target_fps);
DEFINE_INT_PROC(flt_enable, flt_enable);
DEFINE_INT_PROC(std_window_size, std_window_size);
DEFINE_INT_PROC(sync_ctrl, sync_ctrl);
DEFINE_INT_PROC(gpu_policy, gpu_policy);
DEFINE_INT_PROC(gpu_driver_target, gpu_driver_target);
DEFINE_INT_PROC(io_boost_enable, io_boost_enable);
DEFINE_INT_PROC(io_boost_uclamp, io_boost_uclamp);
DEFINE_INT_PROC(io_boost_dur_ms, io_boost_dur_ms);
DEFINE_INT_PROC(fake_cpu7_max, fake_cpu7_max);
DEFINE_INT_PROC(lb_enable, lb_enable);
DEFINE_INT_PROC(im_flag_app, im_flag_app);
static int fb_sys_ctrl_show(struct seq_file *m, void *v)
{
	mutex_lock(&g_fc.lock);
	seq_printf(m, "%d\n", g_fc.fb_sys_ctrl);
	mutex_unlock(&g_fc.lock);
	return 0;
}
static int fb_sys_ctrl_open(struct inode *in, struct file *f)
{
	return single_open(f, fb_sys_ctrl_show, NULL);
}
static ssize_t fb_sys_ctrl_write(struct file *f, const char __user *ubuf,
				 size_t len, loff_t *ppos)
{
	char buf[32];
	int val = 0;
	if (fc_copy_user_buf(ubuf, len, buf, sizeof(buf)) < 0)
		return -EFAULT;
	if (kstrtoint(strim(buf), 10, &val) < 0)
		return -EINVAL;
	mutex_lock(&g_fc.lock);
	g_fc.fb_sys_ctrl = val;
	mutex_unlock(&g_fc.lock);
	return len;
}
static long fb_sys_ctrl_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	return 0;
}
static const struct proc_ops fb_sys_ctrl_ops = {
	.proc_open         = fb_sys_ctrl_open,
	.proc_read         = seq_read,
	.proc_write        = fb_sys_ctrl_write,
	.proc_lseek        = seq_lseek,
	.proc_release      = single_release,
	.proc_ioctl        = fb_sys_ctrl_ioctl,
	.proc_compat_ioctl = fb_sys_ctrl_ioctl,
};

#define DEFINE_RW_OPS(prefix, show_fn, write_fn)			\
static int prefix##_open(struct inode *in, struct file *f)		\
{									\
	return single_open(f, show_fn, NULL);				\
}									\
static const struct proc_ops prefix##_ops = {				\
	.proc_open    = prefix##_open,					\
	.proc_read    = seq_read,					\
	.proc_write   = write_fn,					\
	.proc_lseek   = seq_lseek,					\
	.proc_release = single_release,					\
}

#define DEFINE_RO_OPS(prefix, show_fn)					\
static int prefix##_open(struct inode *in, struct file *f)		\
{									\
	return single_open(f, show_fn, NULL);				\
}									\
static const struct proc_ops prefix##_ops = {				\
	.proc_open    = prefix##_open,					\
	.proc_read    = seq_read,					\
	.proc_lseek   = seq_lseek,					\
	.proc_release = single_release,					\
}

DEFINE_RW_OPS(game_pid, game_pid_show, game_pid_write);
DEFINE_RW_OPS(cpu_min_freq, cpu_min_freq_show, cpu_min_freq_write);
DEFINE_RW_OPS(cpu_max_freq, cpu_max_freq_show, cpu_max_freq_write);
DEFINE_RW_OPS(render_thread, render_thread_show, render_thread_write);
DEFINE_RW_OPS(frame_produce, frame_produce_show, frame_produce_write);
DEFINE_RW_OPS(io_boost_tasks, io_boost_tasks_show, io_boost_tasks_write);
DEFINE_RW_OPS(pipeline_pids, render_thread_show, pipeline_pids_write);
DEFINE_RO_OPS(heavy_task, heavy_task_show);
DEFINE_RO_OPS(cpu_load, cpu_load_show);

static void fc_proc_create(const char *name, umode_t mode,
			   struct proc_dir_entry *parent,
			   const struct proc_ops *ops)
{
	struct proc_dir_entry *e = proc_create(name, mode, parent, ops);

	if (e && (mode & 0220))
		proc_set_user(e, KUIDT_INIT(1000), KGIDT_INIT(1000));
}

static int __init martini_fengchi_init(void)
{
	mutex_init(&g_fc.lock);
	INIT_DELAYED_WORK(&g_fc.watchdog, fc_watchdog_fn);
	g_fc.target_fps = 60;
	g_fc.std_window_size = 8;
	g_fc.io_boost_uclamp = 640;
	g_fc.io_boost_dur_ms = 5000;
	g_fc.fake_cpu7_max = 2841600;
	g_fc.lb_enable = 1;

	/* /proc/game_opt tree */
	dir_game_opt = proc_mkdir("game_opt", NULL);
	if (!dir_game_opt)
		return -ENOMEM;

	fc_proc_create("game_pid", 0664, dir_game_opt, &game_pid_ops);
	fc_proc_create("cpu_min_freq", 0664, dir_game_opt, &cpu_min_freq_ops);
	fc_proc_create("cpu_max_freq", 0664, dir_game_opt, &cpu_max_freq_ops);
	fc_proc_create("render_thread_info", 0664, dir_game_opt, &render_thread_ops);
	fc_proc_create("heavy_task_info", 0444, dir_game_opt, &heavy_task_ops);
	fc_proc_create("rt_info", 0444, dir_game_opt, &heavy_task_ops);
	fc_proc_create("cpu_load", 0444, dir_game_opt, &cpu_load_ops);
	fc_proc_create("fake_cpu7_cpuinfo_max_freq", 0664, dir_game_opt, &fake_cpu7_max_ops);

	dir_early_detect = proc_mkdir("early_detect", dir_game_opt);
	if (dir_early_detect) {
		fc_proc_create("ed_enable", 0664, dir_early_detect, &ed_enable_ops);
		fc_proc_create("target_fps", 0664, dir_early_detect, &target_fps_ops);
		fc_proc_create("frame_produce", 0664, dir_early_detect, &frame_produce_ops);
		fc_proc_create("edb_cpu_min_freq", 0664, dir_early_detect, &cpu_min_freq_ops);
		fc_proc_create("edb_cpu_max_freq", 0664, dir_early_detect, &cpu_max_freq_ops);
		fc_proc_create("flt_cpu_min_freq", 0664, dir_early_detect, &cpu_min_freq_ops);
		fc_proc_create("flt_cpu_max_freq", 0664, dir_early_detect, &cpu_max_freq_ops);
		fc_proc_create("fst_cpu_min_freq", 0664, dir_early_detect, &cpu_min_freq_ops);
		fc_proc_create("fst_cpu_max_freq", 0664, dir_early_detect, &cpu_max_freq_ops);
	}

	dir_flt = proc_mkdir("frame_load_track", dir_game_opt);
	if (dir_flt) {
		fc_proc_create("flt_enable", 0664, dir_flt, &flt_enable_ops);
		fc_proc_create("frame_load", 0444, dir_flt, &frame_produce_ops);
		fc_proc_create("std_window_size", 0664, dir_flt, &std_window_size_ops);
	}

	dir_fsync = proc_mkdir("frame_sync", dir_game_opt);
	if (dir_fsync) {
		fc_proc_create("sync_ctrl", 0664, dir_fsync, &sync_ctrl_ops);
		fc_proc_create("produce", 0664, dir_fsync, &frame_produce_ops);
		fc_proc_create("consume", 0664, dir_fsync, &frame_produce_ops);
		fc_proc_create("tl_pred", 0444, dir_fsync, &frame_produce_ops);
	}

	dir_gpu_ctrl = proc_mkdir("gpu_ctrl", dir_game_opt);
	if (dir_gpu_ctrl) {
		fc_proc_create("gpu_policy", 0664, dir_gpu_ctrl, &gpu_policy_ops);
		fc_proc_create("gpu_driver_target", 0664, dir_gpu_ctrl, &gpu_driver_target_ops);
		fc_proc_create("gpu_stat", 0444, dir_gpu_ctrl, &frame_produce_ops);
		fc_proc_create("kgsl_stat", 0444, dir_gpu_ctrl, &cpu_load_ops);
	}

	dir_io_boost = proc_mkdir("io_boost", dir_game_opt);
	if (dir_io_boost) {
		fc_proc_create("enable", 0664, dir_io_boost, &io_boost_enable_ops);
		fc_proc_create("boost_tasks", 0664, dir_io_boost, &io_boost_tasks_ops);
		fc_proc_create("boost_uclamp_min", 0664, dir_io_boost, &io_boost_uclamp_ops);
		fc_proc_create("boost_max_duration_ms", 0664, dir_io_boost, &io_boost_dur_ms_ops);
	}

	/* /proc/oplus_frame_boost tree */
	dir_frame_boost = proc_mkdir("oplus_frame_boost", NULL);
	if (dir_frame_boost) {
		fc_proc_create("sys_ctrl", 0664, dir_frame_boost, &fb_sys_ctrl_ops);
		fc_proc_create("game_ed_info", 0664, dir_frame_boost, &frame_produce_ops);
	}

	/* /proc/oplus_scheduler/sched_assist tree */
	dir_oplus_sched = proc_mkdir("oplus_scheduler", NULL);
	if (dir_oplus_sched) {
		dir_sched_assist = proc_mkdir("sched_assist", dir_oplus_sched);
		if (dir_sched_assist) {
			fc_proc_create("lb_enable", 0664, dir_sched_assist, &lb_enable_ops);
			fc_proc_create("pipeline_pids_cpus", 0664, dir_sched_assist, &pipeline_pids_ops);
			fc_proc_create("im_flag_app", 0664, dir_sched_assist, &im_flag_app_ops);
		}
	}

	mutex_lock(&g_fc.lock);
	fc_init_qos_locked();
	mutex_unlock(&g_fc.lock);

	pr_info("martini_fengchi: initialized (SM8350 3-cluster freq_qos + chase-frame + uclamp)\n");
	return 0;
}

static void __exit martini_fengchi_exit(void)
{
	int c;

	cancel_delayed_work_sync(&g_fc.watchdog);
	mutex_lock(&g_fc.lock);
	fc_reset_all_locked();
	for (c = 0; c < NR_CLUSTERS; c++) {
		if (g_fc.qos_ready[c]) {
			freq_qos_remove_request(&g_fc.qos_min[c]);
			freq_qos_remove_request(&g_fc.qos_max[c]);
			g_fc.qos_ready[c] = false;
		}
	}
	mutex_unlock(&g_fc.lock);

	proc_remove(dir_game_opt);
	proc_remove(dir_frame_boost);
	proc_remove(dir_oplus_sched);
	pr_info("martini_fengchi: unloaded\n");
}

module_init(martini_fengchi_init);
module_exit(martini_fengchi_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("one899");
MODULE_DESCRIPTION("Fengchi Game Architecture Engine for SM8350 (OnePlus 9RT, Linux 6.18 GKI)");
