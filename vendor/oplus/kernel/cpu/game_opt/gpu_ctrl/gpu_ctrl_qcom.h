/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _GPU_CTRL_QCOM_H_
#define _GPU_CTRL_QCOM_H_

#include <linux/proc_fs.h>

int gpu_ctrl_qcom_proc_init(struct proc_dir_entry *gpu_ctrl_dir);
void gpu_ctrl_qcom_proc_exit(struct proc_dir_entry *gpu_ctrl_dir);
int gpu_ctrl_qcom_register_hook(void);
void gpu_ctrl_qcom_unregister_hook(void);
void gpu_ctrl_qcom_set_requirement(bool enabled, bool trace_enable);

#endif /* _GPU_CTRL_QCOM_H_ */
