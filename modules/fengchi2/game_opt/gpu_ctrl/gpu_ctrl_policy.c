// SPDX-License-Identifier: GPL-2.0-only

#include <linux/math64.h>
#include <linux/seq_file.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>

#include "gpu_ctrl_policy.h"

#define GPU_POLICY_BUF_SIZE 256
#define GPU_POLICY_NS_PER_SEC 1000000000ULL
#define GPU_POLICY_MAX_WORK_NS GPU_POLICY_NS_PER_SEC
#define GPU_POLICY_MIN_FPS 1
#define GPU_POLICY_MAX_FPS 165
#define GPU_POLICY_MAX_CONSECUTIVE_FRAMES 120
#define GPU_POLICY_MAX_RATIO_PERMILLE 2000
#define GPU_POLICY_MAX_BOOST_STEP 16
#define GPU_POLICY_MAX_DCVS_PERCENT 100
#define GPU_POLICY_MAX_DCVS_SAMPLES 120

struct gpu_ctrl_policy_config {
	u32 mode;
	int target_fps;
	int target_fps_margin;
	u32 pressure_permille;
	u32 critical_permille;
	u32 boost_frames;
	u32 release_permille;
	u32 release_frames;
	u32 cooldown_frames;
	int boost_margin_fps;
	u32 actuator_mask;
	u32 boost_step;
	u32 min_freq_mhz;
	u32 max_freq_mhz;
	u32 boost_min_freq_mhz;
	u32 dcvs_penalty_up;
	u32 dcvs_samples_up;
	u32 dcvs_strict_frame;
};

struct gpu_ctrl_policy_state {
	struct gpu_ctrl_policy_config config;
	u64 session_id;
	u64 frame_count;
	u64 boost_count;
	u64 release_count;
	u64 invalid_count;
	u64 actuator_success_count;
	u64 actuator_fail_count;
	u64 config_generation;
	u64 last_action_frame;
	u32 ewma_permille;
	u32 pressure_frames;
	u32 headroom_frames;
	bool pressured;
};

static DEFINE_SPINLOCK(gpu_policy_lock);
static struct gpu_ctrl_policy_state gpu_policy;
static struct proc_dir_entry *gpu_policy_proc;

static void gpu_ctrl_policy_reset_runtime_locked(u64 session_id)
{
	gpu_policy.session_id = session_id;
	gpu_policy.frame_count = 0;
	gpu_policy.last_action_frame = 0;
	gpu_policy.ewma_permille = 0;
	gpu_policy.pressure_frames = 0;
	gpu_policy.headroom_frames = 0;
	gpu_policy.pressured = false;
}

static bool gpu_ctrl_policy_thresholds_valid(
	const struct gpu_ctrl_policy_config *config)
{
	return config->pressure_permille &&
		config->pressure_permille <= GPU_POLICY_MAX_RATIO_PERMILLE &&
		config->critical_permille >= config->pressure_permille &&
		config->critical_permille <= GPU_POLICY_MAX_RATIO_PERMILLE &&
		config->release_permille < config->pressure_permille;
}

static bool gpu_ctrl_policy_timing_valid(
	const struct gpu_ctrl_policy_config *config)
{
	return config->boost_frames &&
		config->boost_frames <= GPU_POLICY_MAX_CONSECUTIVE_FRAMES &&
		config->release_frames &&
		config->release_frames <= GPU_POLICY_MAX_CONSECUTIVE_FRAMES &&
		config->cooldown_frames <= GPU_POLICY_MAX_CONSECUTIVE_FRAMES;
}

static bool gpu_ctrl_policy_actuators_valid(
	const struct gpu_ctrl_policy_config *config)
{
	return config->boost_margin_fps >= 0 &&
		config->boost_margin_fps <= GPU_POLICY_MAX_FPS &&
		config->actuator_mask <= GPU_CTRL_ACTUATOR_ALL &&
		config->boost_step <= GPU_POLICY_MAX_BOOST_STEP;
}

static bool gpu_ctrl_policy_frequency_valid(
	const struct gpu_ctrl_policy_config *config)
{
	bool min_max_valid = !config->min_freq_mhz || !config->max_freq_mhz ||
		config->min_freq_mhz <= config->max_freq_mhz;
	bool boost_max_valid = !config->boost_min_freq_mhz ||
		!config->max_freq_mhz ||
		config->boost_min_freq_mhz <= config->max_freq_mhz;
	bool boost_min_valid = !config->boost_min_freq_mhz ||
		!config->min_freq_mhz ||
		config->boost_min_freq_mhz >= config->min_freq_mhz;

	return min_max_valid && boost_min_valid && boost_max_valid;
}

static bool gpu_ctrl_policy_dcvs_valid(
	const struct gpu_ctrl_policy_config *config)
{
	return config->dcvs_penalty_up <= GPU_POLICY_MAX_DCVS_PERCENT &&
		config->dcvs_samples_up <= GPU_POLICY_MAX_DCVS_SAMPLES &&
		config->dcvs_strict_frame <= 1;
}

static bool gpu_ctrl_policy_config_valid(
	const struct gpu_ctrl_policy_config *config)
{
	if (config->mode > 2)
		return false;
	if (config->mode == 0)
		return true;
	return config->target_fps >= GPU_POLICY_MIN_FPS &&
		config->target_fps <= GPU_POLICY_MAX_FPS &&
		gpu_ctrl_policy_thresholds_valid(config) &&
		gpu_ctrl_policy_timing_valid(config) &&
		gpu_ctrl_policy_actuators_valid(config) &&
		gpu_ctrl_policy_frequency_valid(config) &&
		gpu_ctrl_policy_dcvs_valid(config);
}

static int gpu_ctrl_policy_parse(const char __user *buf, size_t count,
	struct gpu_ctrl_policy_config *config)
{
	char local_buf[GPU_POLICY_BUF_SIZE] = {0};
	int fields;

	if (!count || count >= sizeof(local_buf))
		return -EINVAL;
	if (copy_from_user(local_buf, buf, count))
		return -EFAULT;
	fields = sscanf(local_buf,
		"%u:%d:%u:%u:%u:%u:%u:%u:%d:%u:%u:%u:%u:%u:%u:%u:%u",
		&config->mode, &config->target_fps,
		&config->pressure_permille, &config->critical_permille,
		&config->boost_frames, &config->release_permille,
		&config->release_frames, &config->cooldown_frames,
		&config->boost_margin_fps, &config->actuator_mask,
		&config->boost_step, &config->min_freq_mhz,
		&config->max_freq_mhz, &config->boost_min_freq_mhz,
		&config->dcvs_penalty_up, &config->dcvs_samples_up,
		&config->dcvs_strict_frame);
	if (fields != 17)
		return -EINVAL;
	return gpu_ctrl_policy_config_valid(config) ? 0 : -EINVAL;
}

static ssize_t gpu_ctrl_policy_write(struct file *file,
	const char __user *buf, size_t count, loff_t *ppos)
{
	struct gpu_ctrl_policy_config config = {0};
	unsigned long flags;
	int ret;

	ret = gpu_ctrl_policy_parse(buf, count, &config);
	if (ret)
		return ret;

	spin_lock_irqsave(&gpu_policy_lock, flags);
	config.target_fps_margin = gpu_policy.config.target_fps_margin;
	gpu_policy.config = config;
	gpu_policy.config_generation++;
	gpu_ctrl_policy_reset_runtime_locked(0);
	spin_unlock_irqrestore(&gpu_policy_lock, flags);
	return count;
}

static void gpu_ctrl_policy_show_config(struct seq_file *m,
	const struct gpu_ctrl_policy_state *snapshot)
{
	seq_printf(m,
		"mode:               %u\n"
		"targetFps:          %d\n"
		"targetFpsMargin:    %d\n"
		"pressurePermille:   %u\n"
		"criticalPermille:   %u\n"
		"boostFrames:        %u\n"
		"releasePermille:    %u\n"
		"releaseFrames:      %u\n"
		"cooldownFrames:     %u\n"
		"boostMarginFps:     %d\n"
		"actuatorMask:       %u\n"
		"boostStep:          %u\n"
		"minFreqMhz:         %u\n"
		"maxFreqMhz:         %u\n"
		"boostMinFreqMhz:    %u\n"
		"dcvsPenaltyUp:      %u\n"
		"dcvsSamplesUp:      %u\n"
		"dcvsStrictFrame:    %u\n",
		snapshot->config.mode, snapshot->config.target_fps,
		snapshot->config.target_fps_margin,
		snapshot->config.pressure_permille,
		snapshot->config.critical_permille,
		snapshot->config.boost_frames,
		snapshot->config.release_permille,
		snapshot->config.release_frames,
		snapshot->config.cooldown_frames,
		snapshot->config.boost_margin_fps,
		snapshot->config.actuator_mask, snapshot->config.boost_step,
		snapshot->config.min_freq_mhz, snapshot->config.max_freq_mhz,
		snapshot->config.boost_min_freq_mhz,
		snapshot->config.dcvs_penalty_up,
		snapshot->config.dcvs_samples_up,
		snapshot->config.dcvs_strict_frame);
}

static int gpu_ctrl_policy_show(struct seq_file *m, void *v)
{
	struct gpu_ctrl_policy_state snapshot;
	unsigned long flags;

	spin_lock_irqsave(&gpu_policy_lock, flags);
	snapshot = gpu_policy;
	spin_unlock_irqrestore(&gpu_policy_lock, flags);
	gpu_ctrl_policy_show_config(m, &snapshot);
	seq_printf(m,
		"sessionId:          %llu\n"
		"frameCount:         %llu\n"
		"ewmaPermille:       %u\n"
		"pressured:          %u\n"
		"boostCount:         %llu\n"
		"releaseCount:       %llu\n"
		"invalidCount:       %llu\n"
		"actuatorSuccess:    %llu\n"
		"actuatorFail:       %llu\n",
		(unsigned long long)snapshot.session_id,
		(unsigned long long)snapshot.frame_count,
		snapshot.ewma_permille, snapshot.pressured ? 1 : 0,
		(unsigned long long)snapshot.boost_count,
		(unsigned long long)snapshot.release_count,
		(unsigned long long)snapshot.invalid_count,
		(unsigned long long)snapshot.actuator_success_count,
		(unsigned long long)snapshot.actuator_fail_count);
	return 0;
}

static int gpu_ctrl_policy_open(struct inode *inode, struct file *file)
{
	return single_open(file, gpu_ctrl_policy_show, NULL);
}

static const struct proc_ops gpu_ctrl_policy_proc_ops = {
	.proc_open = gpu_ctrl_policy_open,
	.proc_read = seq_read,
	.proc_write = gpu_ctrl_policy_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

int gpu_ctrl_policy_proc_init(struct proc_dir_entry *gpu_ctrl_dir)
{
	if (!gpu_ctrl_dir)
		return -ENOTDIR;
	gpu_policy_proc = proc_create_data("gpu_policy", 0664,
		gpu_ctrl_dir, &gpu_ctrl_policy_proc_ops, NULL);
	return gpu_policy_proc ? 0 : -ENOMEM;
}

void gpu_ctrl_policy_proc_exit(struct proc_dir_entry *gpu_ctrl_dir)
{
	if (!gpu_ctrl_dir || !gpu_policy_proc)
		return;
	remove_proc_entry("gpu_policy", gpu_ctrl_dir);
	gpu_policy_proc = NULL;
}

void gpu_ctrl_policy_update_target(int target_fps, int target_fps_margin)
{
	unsigned long flags;

	if (target_fps < GPU_POLICY_MIN_FPS || target_fps > GPU_POLICY_MAX_FPS)
		return;
	spin_lock_irqsave(&gpu_policy_lock, flags);
	if (gpu_policy.config.target_fps != target_fps)
		gpu_ctrl_policy_reset_runtime_locked(0);
	if (gpu_policy.config.target_fps != target_fps ||
		gpu_policy.config.target_fps_margin != target_fps_margin)
		gpu_policy.config_generation++;
	gpu_policy.config.target_fps = target_fps;
	gpu_policy.config.target_fps_margin = max(target_fps_margin, 0);
	spin_unlock_irqrestore(&gpu_policy_lock, flags);
}

void gpu_ctrl_policy_disable(void)
{
	unsigned long flags;

	spin_lock_irqsave(&gpu_policy_lock, flags);
	gpu_policy.config.mode = 0;
	gpu_policy.config_generation++;
	gpu_ctrl_policy_reset_runtime_locked(0);
	spin_unlock_irqrestore(&gpu_policy_lock, flags);
}

void gpu_ctrl_policy_record_actuator_result(bool success)
{
	unsigned long flags;

	spin_lock_irqsave(&gpu_policy_lock, flags);
	if (success)
		gpu_policy.actuator_success_count++;
	else
		gpu_policy.actuator_fail_count++;
	spin_unlock_irqrestore(&gpu_policy_lock, flags);
}

static bool gpu_ctrl_policy_frame_valid(
	const struct gpu_ctrl_policy_frame *frame)
{
	return frame && frame->session_id && frame->gpu_work_ns &&
		frame->gpu_work_ns <= GPU_POLICY_MAX_WORK_NS;
}

static bool gpu_ctrl_policy_cooldown_elapsed_locked(void)
{
	return !gpu_policy.last_action_frame ||
		gpu_policy.frame_count - gpu_policy.last_action_frame >=
		gpu_policy.config.cooldown_frames;
}

static void gpu_ctrl_policy_update_ewma_locked(u32 ratio_permille)
{
	if (!gpu_policy.ewma_permille)
		gpu_policy.ewma_permille = ratio_permille;
	else
		gpu_policy.ewma_permille =
			(gpu_policy.ewma_permille * 3 + ratio_permille) / 4;
}

static enum gpu_ctrl_policy_action gpu_ctrl_policy_update_control_locked(
	u32 ratio_permille)
{
	const struct gpu_ctrl_policy_config *config = &gpu_policy.config;
	bool critical = ratio_permille >= config->critical_permille;
	bool pressure = gpu_policy.ewma_permille >= config->pressure_permille;

	gpu_policy.pressure_frames = pressure ?
		min_t(u32, gpu_policy.pressure_frames + 1,
			GPU_POLICY_MAX_CONSECUTIVE_FRAMES) : 0;
	gpu_policy.headroom_frames =
		gpu_policy.ewma_permille <= config->release_permille ?
		min_t(u32, gpu_policy.headroom_frames + 1,
			GPU_POLICY_MAX_CONSECUTIVE_FRAMES) : 0;

	if ((critical || gpu_policy.pressure_frames >= config->boost_frames) &&
		gpu_ctrl_policy_cooldown_elapsed_locked()) {
		gpu_policy.pressured = true;
		gpu_policy.last_action_frame = gpu_policy.frame_count;
		gpu_policy.boost_count++;
		return GPU_CTRL_POLICY_ACTION_BOOST;
	}
	if (gpu_policy.pressured &&
		gpu_policy.headroom_frames >= config->release_frames) {
		gpu_policy.pressured = false;
		gpu_policy.last_action_frame = gpu_policy.frame_count;
		gpu_policy.release_count++;
		return GPU_CTRL_POLICY_ACTION_RELEASE;
	}
	return GPU_CTRL_POLICY_ACTION_NONE;
}

struct gpu_ctrl_policy_decision gpu_ctrl_policy_submit_frame(
	const struct gpu_ctrl_policy_frame *frame)
{
	struct gpu_ctrl_policy_decision decision = {0};
	u64 frame_budget_ns;
	u64 ratio;
	unsigned long flags;

	spin_lock_irqsave(&gpu_policy_lock, flags);
	decision.control_enabled = gpu_policy.config.mode == 2;
	decision.actuator_mask = gpu_policy.config.actuator_mask;
	decision.config_generation = gpu_policy.config_generation;
	if (gpu_policy.config.mode == 0)
		goto unlock;
	if (!gpu_ctrl_policy_frame_valid(frame) ||
		gpu_policy.config.target_fps < GPU_POLICY_MIN_FPS) {
		gpu_policy.invalid_count++;
		goto unlock;
	}
	if (gpu_policy.session_id != frame->session_id)
		gpu_ctrl_policy_reset_runtime_locked(frame->session_id);
	frame_budget_ns = div_u64(GPU_POLICY_NS_PER_SEC,
		gpu_policy.config.target_fps);
	ratio = div64_u64(frame->gpu_work_ns * 1000, frame_budget_ns);
	decision.ratio_permille = min_t(u64, ratio,
		GPU_POLICY_MAX_RATIO_PERMILLE);
	gpu_policy.frame_count++;
	gpu_ctrl_policy_update_ewma_locked(decision.ratio_permille);
	if (gpu_policy.config.mode == 2)
		decision.action = gpu_ctrl_policy_update_control_locked(
			decision.ratio_permille);
	decision.target_fps = gpu_policy.config.target_fps;
	decision.base_target_fps_margin =
		gpu_policy.config.target_fps_margin;
	decision.target_fps_margin = gpu_policy.config.target_fps_margin;
	decision.boost_step = gpu_policy.config.boost_step;
	decision.min_freq_mhz = gpu_policy.config.min_freq_mhz;
	decision.max_freq_mhz = gpu_policy.config.max_freq_mhz;
	decision.boost_min_freq_mhz = gpu_policy.config.boost_min_freq_mhz;
	decision.dcvs_penalty_up = gpu_policy.config.dcvs_penalty_up;
	decision.dcvs_samples_up = gpu_policy.config.dcvs_samples_up;
	decision.dcvs_strict_frame = gpu_policy.config.dcvs_strict_frame;
	if (decision.action == GPU_CTRL_POLICY_ACTION_BOOST)
		decision.target_fps_margin +=
			gpu_policy.config.boost_margin_fps;
unlock:
	spin_unlock_irqrestore(&gpu_policy_lock, flags);
	return decision;
}
