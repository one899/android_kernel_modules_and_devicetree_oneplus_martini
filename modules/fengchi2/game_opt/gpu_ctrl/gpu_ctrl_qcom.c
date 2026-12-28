// SPDX-License-Identifier: GPL-2.0-only

#ifdef CONFIG_OPLUS_SYSTEM_KERNEL_QCOM

#include <linux/fs.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/oplus_kgsl_gameopt.h>
#include <linux/seq_file.h>
#include <linux/spinlock.h>
#include <linux/threads.h>
#include <linux/trace_events.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

#include "../game_ctrl.h"
#include "gpu_ctrl_qcom.h"
#include "gpu_ctrl_policy.h"

#define GPU_DRIVER_TARGET_BUF_SIZE 64
#define GPU_KGSL_TRACE_MSG_MAX 192

/* Writable function pointers avoid unsupported weak-function GOT relocations. */
extern int oplus_kgsl_gameopt_register_event_cb(
	oplus_kgsl_gameopt_event_cb cb, void *priv) __weak;
extern void oplus_kgsl_gameopt_unregister_event_cb(
	oplus_kgsl_gameopt_event_cb cb, void *priv) __weak;
extern void oplus_kgsl_gameopt_set_config(u32 tgid, u64 session_id,
	bool trace_enable, u32 delivery_mode, u32 type_mask,
	s32 frame_period) __weak;
extern void oplus_kgsl_gameopt_get_stats(
	struct oplus_kgsl_gameopt_stats *stats) __weak;
extern int oplus_kgsl_gameopt_request_deadline_boost(u32 tgid,
	u64 session_id, u32 context_id) __weak;
extern int oplus_kgsl_gameopt_apply_dcvs_profile(u32 tgid, u64 session_id,
	const struct oplus_kgsl_gameopt_dcvs_config *config) __weak;
extern int oplus_kgsl_gameopt_clear_dcvs_profile(u32 tgid,
	u64 session_id) __weak;

typedef int (*gpu_kgsl_register_fn)(oplus_kgsl_gameopt_event_cb cb,
	void *priv);
typedef void (*gpu_kgsl_unregister_fn)(oplus_kgsl_gameopt_event_cb cb,
	void *priv);
typedef void (*gpu_kgsl_set_config_fn)(u32 tgid, u64 session_id,
	bool trace_enable, u32 delivery_mode, u32 type_mask,
	s32 frame_period);
typedef void (*gpu_kgsl_get_stats_fn)(
	struct oplus_kgsl_gameopt_stats *stats);
typedef int (*gpu_kgsl_deadline_boost_fn)(u32 tgid, u64 session_id,
	u32 context_id);
typedef int (*gpu_kgsl_apply_dcvs_fn)(u32 tgid, u64 session_id,
	const struct oplus_kgsl_gameopt_dcvs_config *config);
typedef int (*gpu_kgsl_clear_dcvs_fn)(u32 tgid, u64 session_id);

static gpu_kgsl_register_fn gpu_kgsl_register =
	oplus_kgsl_gameopt_register_event_cb;
static gpu_kgsl_unregister_fn gpu_kgsl_unregister =
	oplus_kgsl_gameopt_unregister_event_cb;
static gpu_kgsl_set_config_fn gpu_kgsl_set_config =
	oplus_kgsl_gameopt_set_config;
static gpu_kgsl_get_stats_fn gpu_kgsl_get_stats =
	oplus_kgsl_gameopt_get_stats;
static gpu_kgsl_deadline_boost_fn gpu_kgsl_deadline_boost =
	oplus_kgsl_gameopt_request_deadline_boost;
static gpu_kgsl_apply_dcvs_fn gpu_kgsl_apply_dcvs =
	oplus_kgsl_gameopt_apply_dcvs_profile;
static gpu_kgsl_clear_dcvs_fn gpu_kgsl_clear_dcvs =
	oplus_kgsl_gameopt_clear_dcvs_profile;

struct gpu_driver_target_config {
	u32 tgid;
	u64 session_id;
	u32 delivery_mode;
	u32 type_mask;
	s32 frame_period;
};

struct gpu_kgsl_snapshot {
	struct oplus_kgsl_gameopt_frame frame;
	u64 service_ns;
	u64 driver_queue_ns;
	u64 submit_retire_ns;
	u64 total_finish_events;
};

static DEFINE_MUTEX(gpu_kgsl_register_lock);
static DEFINE_SPINLOCK(gpu_kgsl_state_lock);
static struct proc_dir_entry *gpu_driver_target_proc;
static struct proc_dir_entry *gpu_kgsl_stat_proc;
static struct gpu_kgsl_snapshot gpu_kgsl_snapshot;
static u32 gpu_kgsl_target_tgid;
static u64 gpu_kgsl_session_id;
static u32 gpu_kgsl_delivery_mode;
static u32 gpu_kgsl_type_mask;
static s32 gpu_kgsl_frame_period;
static bool gpu_kgsl_requirement_enabled;
static bool gpu_kgsl_trace_enabled;
static bool gpu_kgsl_registered;
static u32 gpu_kgsl_boost_tgid;
static u32 gpu_kgsl_boost_context_id;
static u64 gpu_kgsl_boost_session_id;
static struct gpu_ctrl_policy_decision gpu_kgsl_pending_decision;
static bool gpu_kgsl_profile_active;
static bool gpu_kgsl_profile_boosted;
static u64 gpu_kgsl_profile_generation;
static u64 gpu_kgsl_profile_attempt_generation;
static bool gpu_kgsl_profile_attempt_boosted;

static void gpu_kgsl_control_work_fn(struct work_struct *work);
static DECLARE_DELAYED_WORK(gpu_kgsl_control_work,
	gpu_kgsl_control_work_fn);

static bool gpu_kgsl_api_available(void)
{
	return READ_ONCE(gpu_kgsl_register) &&
		READ_ONCE(gpu_kgsl_unregister) &&
		READ_ONCE(gpu_kgsl_set_config) &&
		READ_ONCE(gpu_kgsl_get_stats);
}

static void gpu_kgsl_reset_snapshots_locked(void)
{
	memset(&gpu_kgsl_snapshot, 0, sizeof(gpu_kgsl_snapshot));
}

static bool gpu_kgsl_frame_valid(
	const struct oplus_kgsl_gameopt_frame *frame)
{
	return frame && frame->version == OPLUS_KGSL_GAMEOPT_FRAME_VERSION &&
		frame->tgid && frame->session_id && frame->queued_ns &&
		frame->ready_ns >= frame->queued_ns &&
		frame->submitted_ns >= frame->ready_ns &&
		frame->retired_ns >= frame->submitted_ns &&
		frame->prev_retired_ns <= frame->retired_ns;
}

static void gpu_kgsl_trace_finish(const struct gpu_kgsl_snapshot *snapshot)
{
#ifdef CONFIG_TRACING
	char buf[GPU_KGSL_TRACE_MSG_MAX];
	int len;

	if (!READ_ONCE(gpu_kgsl_trace_enabled))
		return;

	len = scnprintf(buf, sizeof(buf),
		"I|%u|gameopt_kgsl_finish ctx=%u ts=%u service=%llu queue=%llu submit=%llu session=%llu\n",
		snapshot->frame.tgid, snapshot->frame.context_id,
		snapshot->frame.timestamp,
		(unsigned long long)snapshot->service_ns,
		(unsigned long long)snapshot->driver_queue_ns,
		(unsigned long long)snapshot->submit_retire_ns,
		(unsigned long long)snapshot->frame.session_id);
	if (len > 0 && len < sizeof(buf))
		trace_puts(buf);
#endif
}

static bool gpu_kgsl_is_complete_event(
	const struct oplus_kgsl_gameopt_event *event)
{
	return event &&
		(event->type == OPLUS_KGSL_GAMEOPT_EVENT_FINISH ||
		 event->type == OPLUS_KGSL_GAMEOPT_EVENT_RETIRED);
}

static void gpu_kgsl_build_dcvs_config(
	struct oplus_kgsl_gameopt_dcvs_config *config,
	const struct gpu_ctrl_policy_decision *decision)
{
	config->target_fps = decision->target_fps;
	config->min_gpu_freq_mhz = decision->min_freq_mhz;
	config->max_gpu_freq_mhz = decision->max_freq_mhz;
	if (decision->action != GPU_CTRL_POLICY_ACTION_BOOST)
		return;
	if (decision->boost_min_freq_mhz)
		config->min_gpu_freq_mhz = decision->boost_min_freq_mhz;
	config->penalty_up = decision->dcvs_penalty_up;
	config->num_samples_up = decision->dcvs_samples_up;
	config->strict_frame = decision->dcvs_strict_frame;
}

static bool gpu_kgsl_execute_control(u32 tgid, u64 session_id,
	u32 context_id, const struct gpu_ctrl_policy_decision *decision,
	bool update_dcvs)
{
	gpu_kgsl_deadline_boost_fn boost = READ_ONCE(gpu_kgsl_deadline_boost);
	gpu_kgsl_apply_dcvs_fn apply_dcvs = READ_ONCE(gpu_kgsl_apply_dcvs);
	struct oplus_kgsl_gameopt_dcvs_config config = {0};
	bool attempted = false;
	bool success = true;

	if (update_dcvs) {
		gpu_kgsl_build_dcvs_config(&config, decision);
		attempted = true;
		success &= apply_dcvs &&
			apply_dcvs(tgid, session_id, &config) == 0;
	}
	if (decision->action == GPU_CTRL_POLICY_ACTION_BOOST &&
		(decision->actuator_mask & GPU_CTRL_ACTUATOR_FAST_HINT)) {
		attempted = true;
		success &= boost && boost(tgid, session_id, context_id) == 0;
	}
	if (attempted)
		gpu_ctrl_policy_record_actuator_result(success);
	return success;
}

static bool gpu_kgsl_dynamic_control_enabled(
	const struct gpu_ctrl_policy_decision *decision)
{
	return decision->control_enabled &&
		(decision->actuator_mask & GPU_CTRL_ACTUATOR_DYNAMIC_DVFS);
}

static bool gpu_kgsl_clear_profile_request(u32 tgid, u64 session_id)
{
	gpu_kgsl_clear_dcvs_fn clear_dcvs = READ_ONCE(gpu_kgsl_clear_dcvs);

	return clear_dcvs && tgid && session_id &&
		clear_dcvs(tgid, session_id) == 0;
}

static void gpu_kgsl_record_control_result(
	const struct gpu_ctrl_policy_decision *decision,
	bool dynamic_enabled, bool update_dcvs, bool requested_boost,
	bool success)
{
	if (!dynamic_enabled) {
		gpu_kgsl_profile_active = false;
		gpu_kgsl_profile_boosted = false;
		gpu_kgsl_profile_generation = 0;
		gpu_kgsl_profile_attempt_generation = 0;
	} else if (update_dcvs && success) {
		gpu_kgsl_profile_active = true;
		gpu_kgsl_profile_boosted = requested_boost;
		gpu_kgsl_profile_generation = decision->config_generation;
	}
	if (update_dcvs) {
		gpu_kgsl_profile_attempt_generation = decision->config_generation;
		gpu_kgsl_profile_attempt_boosted = requested_boost;
	}
}

static void gpu_kgsl_control_work_fn(struct work_struct *work)
{
	struct gpu_ctrl_policy_decision decision;
	unsigned long flags;
	u64 session_id;
	u32 context_id;
	u32 tgid;
	bool dynamic_enabled;
	bool update_dcvs;
	bool requested_boost;
	bool profile_active;
	bool success;

	(void)work;
	spin_lock_irqsave(&gpu_kgsl_state_lock, flags);
	tgid = gpu_kgsl_boost_tgid;
	context_id = gpu_kgsl_boost_context_id;
	session_id = gpu_kgsl_boost_session_id;
	decision = gpu_kgsl_pending_decision;
	profile_active = gpu_kgsl_profile_active;
	requested_boost = decision.action == GPU_CTRL_POLICY_ACTION_BOOST;
	update_dcvs = gpu_kgsl_dynamic_control_enabled(&decision) &&
		(gpu_kgsl_profile_attempt_generation !=
		 decision.config_generation ||
		 gpu_kgsl_profile_attempt_boosted != requested_boost);
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
	dynamic_enabled = gpu_kgsl_dynamic_control_enabled(&decision);
	if (profile_active && !dynamic_enabled) {
		success = gpu_kgsl_clear_profile_request(tgid, session_id);
		gpu_ctrl_policy_record_actuator_result(success);
	} else {
		success = tgid && session_id && gpu_kgsl_execute_control(tgid,
			session_id, context_id, &decision, update_dcvs);
	}
	spin_lock_irqsave(&gpu_kgsl_state_lock, flags);
	gpu_kgsl_record_control_result(&decision, dynamic_enabled, update_dcvs,
		requested_boost, success);
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
}

static void gpu_kgsl_apply_policy(
	const struct gpu_kgsl_snapshot *snapshot)
{
	struct gpu_ctrl_policy_frame frame = {
		.session_id = snapshot->frame.session_id,
		.frame_id = snapshot->frame.timestamp,
		.gpu_work_ns = snapshot->service_ns,
		.queue_ns = snapshot->driver_queue_ns,
		.context_id = snapshot->frame.context_id,
	};
	struct gpu_ctrl_policy_decision decision;
	unsigned long flags;
	bool configure_baseline;
	bool remove_profile;

	decision = gpu_ctrl_policy_submit_frame(&frame);
	spin_lock_irqsave(&gpu_kgsl_state_lock, flags);
	configure_baseline = gpu_kgsl_dynamic_control_enabled(&decision) &&
		((gpu_kgsl_profile_active &&
		  gpu_kgsl_profile_generation != decision.config_generation) ||
		 (!gpu_kgsl_profile_active && gpu_kgsl_profile_attempt_generation !=
		  decision.config_generation));
	remove_profile = gpu_kgsl_profile_active &&
		!gpu_kgsl_dynamic_control_enabled(&decision);
	if (decision.action == GPU_CTRL_POLICY_ACTION_NONE &&
		!configure_baseline && !remove_profile) {
		spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
		return;
	}
	gpu_kgsl_boost_tgid = snapshot->frame.tgid;
	gpu_kgsl_boost_context_id = snapshot->frame.context_id;
	gpu_kgsl_boost_session_id = snapshot->frame.session_id;
	gpu_kgsl_pending_decision = decision;
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
	mod_delayed_work(system_wq, &gpu_kgsl_control_work, 0);
}

static void gpu_kgsl_clear_control_profile(void)
{
	gpu_kgsl_clear_dcvs_fn clear_dcvs = READ_ONCE(gpu_kgsl_clear_dcvs);
	unsigned long flags;
	u64 session_id;
	u32 tgid;
	bool active;

	cancel_delayed_work_sync(&gpu_kgsl_control_work);
	spin_lock_irqsave(&gpu_kgsl_state_lock, flags);
	active = gpu_kgsl_profile_active;
	tgid = gpu_kgsl_boost_tgid;
	session_id = gpu_kgsl_boost_session_id;
	gpu_kgsl_profile_active = false;
	gpu_kgsl_profile_boosted = false;
	gpu_kgsl_profile_generation = 0;
	gpu_kgsl_profile_attempt_generation = 0;
	gpu_kgsl_profile_attempt_boosted = false;
	gpu_kgsl_boost_tgid = 0;
	gpu_kgsl_boost_context_id = 0;
	gpu_kgsl_boost_session_id = 0;
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
	if (active && clear_dcvs && tgid && session_id)
		clear_dcvs(tgid, session_id);
}

static void gpu_kgsl_on_event(
	const struct oplus_kgsl_gameopt_event *event, void *priv)
{
	struct gpu_kgsl_snapshot snapshot;
	const struct oplus_kgsl_gameopt_frame *frame;
	unsigned long flags;
	u64 start_ns;

	(void)priv;
	if (!gpu_kgsl_is_complete_event(event))
		return;
	frame = &event->frame;
	if (!gpu_kgsl_frame_valid(frame))
		return;

	spin_lock_irqsave(&gpu_kgsl_state_lock, flags);
	if (!gpu_kgsl_requirement_enabled ||
		frame->tgid != gpu_kgsl_target_tgid ||
		frame->session_id != gpu_kgsl_session_id)
		goto unlock;

	start_ns = max(frame->ready_ns, frame->prev_retired_ns);
	snapshot.frame = *frame;
	snapshot.service_ns = frame->retired_ns - start_ns;
	snapshot.driver_queue_ns = frame->submitted_ns - frame->ready_ns;
	snapshot.submit_retire_ns = frame->retired_ns - frame->submitted_ns;
	snapshot.total_finish_events = gpu_kgsl_snapshot.total_finish_events + 1;
	gpu_kgsl_snapshot = snapshot;
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
	gpu_kgsl_trace_finish(&snapshot);
	gpu_kgsl_apply_policy(&snapshot);
	return;

unlock:
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
}

static void gpu_kgsl_apply_target_locked(void)
{
	gpu_kgsl_set_config_fn set_config = READ_ONCE(gpu_kgsl_set_config);
	u32 tgid;
	u64 session_id;
	u32 delivery_mode;
	u32 type_mask;
	s32 frame_period;
	bool trace_enable;
	unsigned long flags;

	spin_lock_irqsave(&gpu_kgsl_state_lock, flags);
	if (gpu_kgsl_requirement_enabled) {
		tgid = gpu_kgsl_target_tgid;
		session_id = gpu_kgsl_session_id;
		delivery_mode = gpu_kgsl_delivery_mode;
		type_mask = gpu_kgsl_type_mask;
		frame_period = gpu_kgsl_frame_period;
		trace_enable = gpu_kgsl_trace_enabled;
	} else {
		tgid = 0;
		session_id = 0;
		delivery_mode = OPLUS_KGSL_GAMEOPT_DELIVERY_FINISH;
		type_mask = 0;
		frame_period = 0;
		trace_enable = false;
	}
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
	if (set_config)
		set_config(tgid, session_id, trace_enable, delivery_mode,
			type_mask, frame_period);
}

static void gpu_kgsl_apply_target(void)
{
	mutex_lock(&gpu_kgsl_register_lock);
	gpu_kgsl_apply_target_locked();
	mutex_unlock(&gpu_kgsl_register_lock);
}

int gpu_ctrl_qcom_register_hook(void)
{
	gpu_kgsl_register_fn register_hook;
	int ret = 0;

	mutex_lock(&gpu_kgsl_register_lock);
	if (gpu_kgsl_registered)
		goto unlock;
	if (!gpu_kgsl_api_available()) {
		ret = -ENODEV;
		goto unlock;
	}

	register_hook = READ_ONCE(gpu_kgsl_register);
	ret = register_hook(gpu_kgsl_on_event, NULL);
	if (ret)
		goto unlock;
	gpu_kgsl_registered = true;
	gpu_kgsl_apply_target_locked();
unlock:
	mutex_unlock(&gpu_kgsl_register_lock);
	return ret;
}

void gpu_ctrl_qcom_unregister_hook(void)
{
	gpu_kgsl_set_config_fn set_config;
	gpu_kgsl_unregister_fn unregister_hook;

	mutex_lock(&gpu_kgsl_register_lock);
	if (!gpu_kgsl_registered)
		goto unlock;

	set_config = READ_ONCE(gpu_kgsl_set_config);
	unregister_hook = READ_ONCE(gpu_kgsl_unregister);
	set_config(0, 0, false,
		OPLUS_KGSL_GAMEOPT_DELIVERY_FINISH, 0, 0);
	unregister_hook(gpu_kgsl_on_event, NULL);
	gpu_kgsl_registered = false;
unlock:
	mutex_unlock(&gpu_kgsl_register_lock);
	gpu_kgsl_clear_control_profile();
}

void gpu_ctrl_qcom_set_requirement(bool enabled, bool trace_enable)
{
	unsigned long flags;

	spin_lock_irqsave(&gpu_kgsl_state_lock, flags);
	gpu_kgsl_requirement_enabled = enabled;
	gpu_kgsl_trace_enabled = enabled && trace_enable;
	if (!enabled)
		gpu_kgsl_reset_snapshots_locked();
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
	if (!enabled)
		gpu_kgsl_clear_control_profile();
	gpu_kgsl_apply_target();
}

static bool gpu_driver_target_disabled(
	const struct gpu_driver_target_config *config)
{
	return !config->session_id && !config->delivery_mode &&
		!config->type_mask && !config->frame_period;
}

static bool gpu_driver_delivery_valid(
	const struct gpu_driver_target_config *config)
{
	if (!config->tgid)
		return gpu_driver_target_disabled(config);
	if (!config->session_id)
		return false;
	if (config->tgid >= PID_MAX_LIMIT)
		return false;
	if (config->frame_period <= 0)
		return false;
	switch (config->delivery_mode) {
	case OPLUS_KGSL_GAMEOPT_DELIVERY_FINISH:
		return config->type_mask == 0;
	case OPLUS_KGSL_GAMEOPT_DELIVERY_TYPE:
		return config->type_mask == OPLUS_KGSL_GAMEOPT_TYPE_REQUIRED &&
			config->frame_period == 1;
	default:
		return false;
	}
}

static int gpu_driver_target_parse(const char __user *buf, size_t count,
	struct gpu_driver_target_config *config)
{
	char local_buf[GPU_DRIVER_TARGET_BUF_SIZE] = {0};
	unsigned long long session_id;
	int fields;

	if (!count || count >= sizeof(local_buf))
		return -EINVAL;
	if (copy_from_user(local_buf, buf, count))
		return -EFAULT;
	fields = sscanf(local_buf, "%u:%llu:%u:%u:%d", &config->tgid,
		&session_id, &config->delivery_mode, &config->type_mask,
		&config->frame_period);
	if (fields != 2 && fields != 5)
		return -EINVAL;
	config->session_id = session_id;
	if (fields == 2)
		config->frame_period = config->tgid ? 1 : 0;
	if (!gpu_driver_delivery_valid(config))
		return -EINVAL;
	return 0;
}

static ssize_t gpu_driver_target_write(struct file *file,
	const char __user *buf, size_t count, loff_t *ppos)
{
	struct gpu_driver_target_config config = {0};
	unsigned long flags;
	bool target_changed;
	int ret;

	ret = gpu_driver_target_parse(buf, count, &config);
	if (ret)
		return ret;

	spin_lock_irqsave(&gpu_kgsl_state_lock, flags);
	target_changed = gpu_kgsl_target_tgid != config.tgid ||
		gpu_kgsl_session_id != config.session_id;
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
	if (target_changed)
		gpu_kgsl_clear_control_profile();
	spin_lock_irqsave(&gpu_kgsl_state_lock, flags);
	gpu_kgsl_target_tgid = config.tgid;
	gpu_kgsl_session_id = config.session_id;
	gpu_kgsl_delivery_mode = config.delivery_mode;
	gpu_kgsl_type_mask = config.type_mask;
	gpu_kgsl_frame_period = config.frame_period;
	gpu_kgsl_reset_snapshots_locked();
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
	gpu_kgsl_apply_target();
	return count;
}

static int gpu_driver_target_show(struct seq_file *m, void *v)
{
	unsigned long flags;
	u32 tgid;
	u64 session_id;
	u32 delivery_mode;
	u32 type_mask;
	s32 frame_period;

	spin_lock_irqsave(&gpu_kgsl_state_lock, flags);
	tgid = gpu_kgsl_target_tgid;
	session_id = gpu_kgsl_session_id;
	delivery_mode = gpu_kgsl_delivery_mode;
	type_mask = gpu_kgsl_type_mask;
	frame_period = gpu_kgsl_frame_period;
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
	seq_printf(m, "%u:%llu:%u:%u:%d\n", tgid,
		(unsigned long long)session_id, delivery_mode, type_mask,
		frame_period);
	return 0;
}

static int gpu_driver_target_open(struct inode *inode, struct file *file)
{
	return single_open(file, gpu_driver_target_show, NULL);
}

static const struct proc_ops gpu_driver_target_proc_ops = {
	.proc_open = gpu_driver_target_open,
	.proc_read = seq_read,
	.proc_write = gpu_driver_target_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static void gpu_kgsl_print_frame(struct seq_file *m,
	const struct gpu_kgsl_snapshot *snapshot)
{
	seq_printf(m,
		"total_finish_events: %llu\n"
		"pid:                 %u\n"
		"contextId:           %u\n"
		"timestamp:           %u\n"
		"sessionId:           %llu\n"
		"queuedNs:            %llu\n"
		"readyNs:             %llu\n"
		"submittedNs:         %llu\n"
		"retiredNs:           %llu\n"
		"prevRetiredNs:       %llu\n"
		"serviceNs:           %llu\n"
		"driverQueueNs:       %llu\n"
		"submitRetireNs:      %llu\n"
		"submittedToRbTicks:  %llu\n"
		"sopTicks:            %llu\n"
		"eopTicks:            %llu\n"
		"activeTicks:         %llu\n"
		"retiredOnGmuTicks:   %llu\n",
		(unsigned long long)snapshot->total_finish_events,
		snapshot->frame.tgid, snapshot->frame.context_id,
		snapshot->frame.timestamp,
		(unsigned long long)snapshot->frame.session_id,
		(unsigned long long)snapshot->frame.queued_ns,
		(unsigned long long)snapshot->frame.ready_ns,
		(unsigned long long)snapshot->frame.submitted_ns,
		(unsigned long long)snapshot->frame.retired_ns,
		(unsigned long long)snapshot->frame.prev_retired_ns,
		(unsigned long long)snapshot->service_ns,
		(unsigned long long)snapshot->driver_queue_ns,
		(unsigned long long)snapshot->submit_retire_ns,
		(unsigned long long)snapshot->frame.submitted_to_rb_ticks,
		(unsigned long long)snapshot->frame.sop_ticks,
		(unsigned long long)snapshot->frame.eop_ticks,
		(unsigned long long)snapshot->frame.active_ticks,
		(unsigned long long)snapshot->frame.retired_on_gmu_ticks);
}

static void gpu_kgsl_print_stats(struct seq_file *m,
	const struct oplus_kgsl_gameopt_stats *stats)
{
	seq_printf(m,
		"allocDropCount:      %llu\n"
		"readyMissCount:      %llu\n"
		"submittedMissCount:  %llu\n"
		"retiredMissCount:    %llu\n"
		"timeoutReclaimCount: %llu\n",
		(unsigned long long)stats->alloc_drop_count,
		(unsigned long long)stats->ready_miss_count,
		(unsigned long long)stats->submitted_miss_count,
		(unsigned long long)stats->retired_miss_count,
		(unsigned long long)stats->timeout_reclaim_count);
}

static int gpu_kgsl_stat_show(struct seq_file *m, void *v)
{
	struct gpu_kgsl_snapshot snapshot;
	struct oplus_kgsl_gameopt_stats stats = {0};
	gpu_kgsl_get_stats_fn get_stats = READ_ONCE(gpu_kgsl_get_stats);
	unsigned long flags;

	spin_lock_irqsave(&gpu_kgsl_state_lock, flags);
	snapshot = gpu_kgsl_snapshot;
	spin_unlock_irqrestore(&gpu_kgsl_state_lock, flags);
	if (get_stats)
		get_stats(&stats);
	gpu_kgsl_print_frame(m, &snapshot);
	gpu_kgsl_print_stats(m, &stats);
	return 0;
}

static int gpu_kgsl_stat_open(struct inode *inode, struct file *file)
{
	return single_open(file, gpu_kgsl_stat_show, NULL);
}

static const struct proc_ops gpu_kgsl_stat_proc_ops = {
	.proc_open = gpu_kgsl_stat_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

int gpu_ctrl_qcom_proc_init(struct proc_dir_entry *gpu_ctrl_dir)
{
	if (!gpu_ctrl_dir)
		return -ENOTDIR;

	gpu_driver_target_proc = proc_create_data("gpu_driver_target", 0664,
		gpu_ctrl_dir, &gpu_driver_target_proc_ops, NULL);
	if (!gpu_driver_target_proc)
		return -ENOMEM;

	gpu_kgsl_stat_proc = proc_create_data("kgsl_stat", 0444,
		gpu_ctrl_dir, &gpu_kgsl_stat_proc_ops, NULL);
	if (gpu_kgsl_stat_proc)
		return 0;

	remove_proc_entry("gpu_driver_target", gpu_ctrl_dir);
	gpu_driver_target_proc = NULL;
	return -ENOMEM;
}

void gpu_ctrl_qcom_proc_exit(struct proc_dir_entry *gpu_ctrl_dir)
{
	if (!gpu_ctrl_dir)
		return;
	if (gpu_kgsl_stat_proc) {
		remove_proc_entry("kgsl_stat", gpu_ctrl_dir);
		gpu_kgsl_stat_proc = NULL;
	}
	if (gpu_driver_target_proc) {
		remove_proc_entry("gpu_driver_target", gpu_ctrl_dir);
		gpu_driver_target_proc = NULL;
	}
}

#endif /* CONFIG_OPLUS_SYSTEM_KERNEL_QCOM */
