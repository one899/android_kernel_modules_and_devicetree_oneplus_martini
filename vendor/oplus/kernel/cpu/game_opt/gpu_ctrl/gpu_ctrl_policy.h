/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _GPU_CTRL_POLICY_H_
#define _GPU_CTRL_POLICY_H_

#include <linux/proc_fs.h>
#include <linux/types.h>

enum gpu_ctrl_policy_action {
	GPU_CTRL_POLICY_ACTION_NONE = 0,
	GPU_CTRL_POLICY_ACTION_BOOST,
	GPU_CTRL_POLICY_ACTION_RELEASE,
};

#define GPU_CTRL_ACTUATOR_FAST_HINT (1U << 0)
#define GPU_CTRL_ACTUATOR_DYNAMIC_DVFS (1U << 1)
#define GPU_CTRL_ACTUATOR_ALL (GPU_CTRL_ACTUATOR_FAST_HINT | \
	GPU_CTRL_ACTUATOR_DYNAMIC_DVFS)

struct gpu_ctrl_policy_frame {
	u64 session_id;
	u64 frame_id;
	u64 gpu_work_ns;
	u64 queue_ns;
	u32 context_id;
};

struct gpu_ctrl_policy_decision {
	enum gpu_ctrl_policy_action action;
	bool control_enabled;
	int target_fps;
	int base_target_fps_margin;
	int target_fps_margin;
	u32 ratio_permille;
	u32 actuator_mask;
	u32 boost_step;
	u32 min_freq_mhz;
	u32 max_freq_mhz;
	u32 boost_min_freq_mhz;
	u32 dcvs_penalty_up;
	u32 dcvs_samples_up;
	u32 dcvs_strict_frame;
	u64 config_generation;
};

int gpu_ctrl_policy_proc_init(struct proc_dir_entry *gpu_ctrl_dir);
void gpu_ctrl_policy_proc_exit(struct proc_dir_entry *gpu_ctrl_dir);
void gpu_ctrl_policy_update_target(int target_fps, int target_fps_margin);
void gpu_ctrl_policy_disable(void);
void gpu_ctrl_policy_record_actuator_result(bool success);
struct gpu_ctrl_policy_decision gpu_ctrl_policy_submit_frame(
	const struct gpu_ctrl_policy_frame *frame);

#endif /* _GPU_CTRL_POLICY_H_ */
