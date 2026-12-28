#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/sysctl.h>
#include <linux/module.h>
#include <linux/math64.h>
#include <linux/atomic.h>
#include <linux/overflow.h>
#include <linux/limits.h>
#include <linux/uaccess.h>
#include <linux/compat.h>
#include <linux/string.h>
#include <linux/trace_events.h>
#ifdef CONFIG_OPLUS_SYSTEM_KERNEL_QCOM
#include "gpu_ctrl_qcom.h"
#endif

#include "gpu_ctrl.h"
#include "gpu_ctrl_policy.h"
#include "../game_ctrl.h"
#include "../frame_sync.h"

#define BQID_PKG_NAME_MAX_LEN 256
#define BQID_BUF_MAX_LEN 512

struct bqid_requirement_data {
    char package_name[BQID_PKG_NAME_MAX_LEN];
    int need_bqid;
    spinlock_t lock;
};

struct gpu_fence_requirement_data {
    char package_name[BQID_PKG_NAME_MAX_LEN];
    int monitor_enable;
    int trace_enable;
    int hook_mask;
    spinlock_t lock;
};

struct gpu_fence_requirement_config {
    char package_name[BQID_PKG_NAME_MAX_LEN];
    int monitor_enable;
    int trace_enable;
    int hook_mask;
};

struct bqid_stats {
    unsigned long read_count;
    unsigned long write_count;
    unsigned long bqid_write_count;
    unsigned long bqid_match_count;
    unsigned long bqid_mismatch_count;
    unsigned long bqid_invalid_count;
};

static struct bqid_requirement_data bqid_req_data;
static struct gpu_fence_requirement_data gpu_fence_req_data;
static struct bqid_stats bqid_stats;
static DEFINE_SPINLOCK(bqid_stats_lock);
static struct proc_dir_entry *bqid_req_proc = NULL;
static struct proc_dir_entry *bqid_proc = NULL;
static struct proc_dir_entry *bqid_stats_proc = NULL;
static struct proc_dir_entry *gpu_fence_req_proc = NULL;

static int gpu_ctrl_gpu_stat_proc_init(struct proc_dir_entry *gpu_ctrl_dir);
static void gpu_ctrl_gpu_stat_proc_exit(struct gpu_ctrl_controller *ctrl,
                                        struct proc_dir_entry *gpu_ctrl_dir);

static struct gpu_ctrl_controller *gpu_ctrl = NULL;
atomic_t gpu_ctrl_per_frame_enable = ATOMIC_INIT(0);
static DEFINE_SPINLOCK(instance_lock);

static int gpu_ctrl_bqid_proc_init(struct proc_dir_entry *gpu_ctrl_dir);
static void gpu_ctrl_bqid_proc_exit(struct proc_dir_entry *gpu_ctrl_dir);
static int gpu_ctrl_gpu_fence_req_proc_init(struct proc_dir_entry *gpu_ctrl_dir);
static void gpu_ctrl_gpu_fence_req_proc_exit(struct proc_dir_entry *gpu_ctrl_dir);

static int gpu_ctrl_register_driver_hook(void)
{
#if defined(CONFIG_OPLUS_SYSTEM_KERNEL_QCOM)
    return gpu_ctrl_qcom_register_hook();
#else
    return -ENODEV;
#endif
}

static void gpu_ctrl_unregister_driver_hook(void)
{
#if defined(CONFIG_OPLUS_SYSTEM_KERNEL_QCOM)
    gpu_ctrl_qcom_unregister_hook();
#endif
}

static void gpu_ctrl_update_driver_requirement(bool enabled, bool trace_enable)
{
	if (!enabled)
		gpu_ctrl_policy_disable();
#if defined(CONFIG_OPLUS_SYSTEM_KERNEL_QCOM)
    gpu_ctrl_qcom_set_requirement(enabled, trace_enable);
#else
    (void)enabled;
    (void)trace_enable;
#endif
}

static void gpu_ctrl_init_controller(struct gpu_ctrl_controller *ctrl)
{
    spin_lock_init(&ctrl->data_lock);
    ctrl->bqid_resolved = false;
}

struct gpu_ctrl_controller *get_instance(void) {
    struct gpu_ctrl_controller *new_ctrl = NULL;
    struct gpu_ctrl_controller *ret = NULL;

    spin_lock(&instance_lock);
    ret = gpu_ctrl;
    spin_unlock(&instance_lock);
    if (ret)
        return ret;

    new_ctrl = kzalloc(sizeof(*new_ctrl), GFP_KERNEL);
    if (!new_ctrl)
        return NULL;
    gpu_ctrl_init_controller(new_ctrl);

    spin_lock(&instance_lock);
    if (!gpu_ctrl) {
        gpu_ctrl = new_ctrl;
        new_ctrl = NULL;
    }
    ret = gpu_ctrl;
    spin_unlock(&instance_lock);

    kfree(new_ctrl);
    return ret;
}

static void gpu_ctrl_release_instance(struct gpu_ctrl_controller *ctrl)
{
    struct gpu_ctrl_controller *to_free = NULL;

    if (!ctrl)
        return;

    spin_lock(&instance_lock);
    if (gpu_ctrl == ctrl) {
        gpu_ctrl = NULL;
        to_free = ctrl;
    }
    spin_unlock(&instance_lock);

    kfree(to_free);
}

static int sync_ctrl_open(struct inode *inode, struct file *file) {
    struct gpu_ctrl_controller *gpu_ctrl = get_instance();

    if (!gpu_ctrl || !gpu_ctrl->initialized) {
        return -ENODEV;
    }

    return 0;
}

static int sync_ctrl_release(struct inode *inode, struct file *file) {
    return 0;
}

static void log_gpu_ctrl_data(const struct gpu_ctrl_data *data)
{
    pr_info("gameopt receive gpu ctrl data, bqId: %llu, targetFps: %d, targetFpsMargin: %d, earaFpsMargin: %d, cpuTime: %d, margin: %d, ctrlMode: %d\n",
            (unsigned long long)data->bqId, data->targetFps, data->targetFpsMargin,
            data->earaFpsMargin, data->cpuTime, data->margin, data->ctrlMode);
}

static bool gpu_ctrl_data_changed_except_cpu_time(const struct gpu_ctrl_data *previous,
                                                  const struct gpu_ctrl_data *current_data)
{
    return previous->bqId != current_data->bqId ||
           previous->targetFps != current_data->targetFps ||
           previous->targetFpsMargin != current_data->targetFpsMargin ||
           previous->earaFpsMargin != current_data->earaFpsMargin ||
           previous->margin != current_data->margin ||
           previous->ctrlMode != current_data->ctrlMode;
}

static int copy_gpu_ctrl_data_from_user(unsigned long arg, struct gpu_ctrl_data *data)
{
    if (copy_from_user(data, (void __user *)arg, sizeof(*data)))
        return -EFAULT;

    return 0;
}

static int store_gpu_ctrl_data(struct gpu_ctrl_controller *gpu_ctrl,
                               struct gpu_ctrl_data *data,
                               struct gpu_ctrl_data *previous_data)
{
    u64 saved_bqId;
    int previous_mode;

    spin_lock(&gpu_ctrl->data_lock);
    if (previous_data)
        *previous_data = gpu_ctrl->cur_data;
    saved_bqId = gpu_ctrl->cur_data.bqId;
    previous_mode = gpu_ctrl->cur_data.ctrlMode;
    gpu_ctrl->cur_data = *data;
    if (saved_bqId != 0)
        gpu_ctrl->cur_data.bqId = saved_bqId;
    if (previous_mode != gpu_ctrl->cur_data.ctrlMode)
        gpu_ctrl->bqid_resolved = false;
    *data = gpu_ctrl->cur_data;
    spin_unlock(&gpu_ctrl->data_lock);

    return previous_mode;
}

static void clear_gpu_ctrl_global_target(int ctrl_mode)
{
    (void)ctrl_mode;
}

static bool gpu_ctrl_resolve_bqid(struct gpu_ctrl_controller *ctrl,
                                  struct gpu_ctrl_data *data)
{
    (void)ctrl;
    (void)data;
    return true;
}

static int handle_set_target_fps_margin(struct gpu_ctrl_controller *gpu_ctrl,
                                        unsigned long arg)
{
    struct gpu_ctrl_data data;
    struct gpu_ctrl_data previous_data;
    int ret;

    ret = copy_gpu_ctrl_data_from_user(arg, &data);
    if (ret) {
        return ret;
    }

    atomic_set(&gpu_ctrl_per_frame_enable, 1);
    store_gpu_ctrl_data(gpu_ctrl, &data, &previous_data);
    if (data.cpuTime <= 0) {
        spin_lock(&gpu_ctrl->data_lock);
        gpu_ctrl->bqid_resolved = false;
        spin_unlock(&gpu_ctrl->data_lock);
    }

    if (data.targetFps <= 0) {
        pr_err("gpu_ctrl, invalid targetFps: %d\n", data.targetFps);
        return -EINVAL;
    }
    if (data.bqId == 0) {
        pr_err("gpu_ctrl, invalid bqId: 0\n");
        return -EINVAL;
    }
    (void)gpu_ctrl_resolve_bqid(gpu_ctrl, &data);

    clear_gpu_ctrl_global_target(previous_data.ctrlMode);
    if (gpu_ctrl_data_changed_except_cpu_time(&previous_data, &data))
        log_gpu_ctrl_data(&data);

    return 0;
}

static void handle_gpu_ctrl_transition(unsigned int cmd, int previous_mode,
                                       const struct gpu_ctrl_data *previous_data,
                                       const struct gpu_ctrl_data *current_data)
{
    if (cmd != GPU_CTRL_SET_TARGET_FPS_API_WITHOUT_BQID)
        clear_gpu_ctrl_global_target(previous_mode);

    if (gpu_ctrl_data_changed_except_cpu_time(previous_data, current_data))
        log_gpu_ctrl_data(current_data);
}

static int handle_set_target_fps_api(struct gpu_ctrl_controller *gpu_ctrl,
                                     unsigned int cmd,
                                     unsigned long arg)
{
    struct gpu_ctrl_data data;
    struct gpu_ctrl_data previous_data;
    int previous_mode;
    int ret;

    ret = copy_gpu_ctrl_data_from_user(arg, &data);
    if (ret) {
        return ret;
    }

    if (cmd == GPU_CTRL_SET_TARGET_FPS_API_WITHOUT_BQID)
        atomic_set(&gpu_ctrl_per_frame_enable, 0);
    previous_mode = store_gpu_ctrl_data(gpu_ctrl, &data, &previous_data);
    if (cmd == GPU_CTRL_SET_TARGET_FPS_API_WITH_BQID) {
        atomic_set(&gpu_ctrl_per_frame_enable, 1);
        spin_lock(&gpu_ctrl->data_lock);
        gpu_ctrl->bqid_resolved = false;
        spin_unlock(&gpu_ctrl->data_lock);
    }

    if (data.targetFps <= 0) {
        pr_err("gpu_ctrl, invalid targetFps: %d\n", data.targetFps);
        return -EINVAL;
    }
    if (cmd == GPU_CTRL_SET_TARGET_FPS_API_WITH_BQID && data.bqId == 0) {
        pr_err("gpu_ctrl, invalid bqId for WITH_BQID mode: 0\n");
        return -EINVAL;
    }

    handle_gpu_ctrl_transition(cmd, previous_mode, &previous_data, &data);

    set_gpu_ctrl_with_instance(gpu_ctrl);

    return 0;
}

static int handle_disable_gpu_ctrl(struct gpu_ctrl_controller *gpu_ctrl,
                                    unsigned long arg)
{
    struct gpu_ctrl_data data;
    struct gpu_ctrl_data previous_data;
    int ret;

    ret = copy_gpu_ctrl_data_from_user(arg, &data);
    if (ret) {
        return ret;
    }

    atomic_set(&gpu_ctrl_per_frame_enable, 0);
    store_gpu_ctrl_data(gpu_ctrl, &data, &previous_data);
    spin_lock(&gpu_ctrl->data_lock);
    gpu_ctrl->cur_data.bqId = 0;
    gpu_ctrl->bqid_resolved = false;
    spin_unlock(&gpu_ctrl->data_lock);
    data.bqId = 0;
    clear_gpu_ctrl_global_target(previous_data.ctrlMode);
    log_gpu_ctrl_data(&data);
    return 0;
}

static int validate_ioctl_cmd(unsigned int cmd)
{
    if ((_IOC_TYPE(cmd) != GPU_IOC_MAGIC) || (_IOC_NR(cmd) >= GPU_CTRL_MAX_ID)) {
        return -EINVAL;
    }
    return 0;
}

static long dispatch_ioctl_cmd(struct gpu_ctrl_controller *gpu_ctrl,
                                unsigned int cmd,
                                unsigned long arg)
{
    switch (cmd) {
        case GPU_CTRL_SET_TARGET_FPS_MARGIN:
            return handle_set_target_fps_margin(gpu_ctrl, arg);
        case GPU_CTRL_SET_TARGET_FPS_API_WITHOUT_BQID:
        case GPU_CTRL_SET_TARGET_FPS_API_WITH_BQID:
            return handle_set_target_fps_api(gpu_ctrl, cmd, arg);
        case GPU_CTRL_DISABLE:
            return handle_disable_gpu_ctrl(gpu_ctrl, arg);
        default:
            return -ENOTTY;
    }
}

static long sync_ctrl_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
    struct gpu_ctrl_controller *gpu_ctrl;
    int ret;

    gpu_ctrl = get_instance();
    if (!gpu_ctrl || !gpu_ctrl->initialized) {
        return -ENODEV;
    }

    ret = validate_ioctl_cmd(cmd);
    if (ret) {
        return ret;
    }

    return dispatch_ioctl_cmd(gpu_ctrl, cmd, arg);
}

#if IS_ENABLED(CONFIG_COMPAT)
static long compat_sync_ctrl_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	return sync_ctrl_ioctl(file, cmd, (unsigned long)compat_ptr(arg));
}
#endif /* CONFIG_COMPAT */

static const struct proc_ops gpu_ctrl_proc_ops = {
    .proc_open = sync_ctrl_open,
    .proc_ioctl = sync_ctrl_ioctl,
    .proc_release = sync_ctrl_release,
#if IS_ENABLED(CONFIG_COMPAT)
    .proc_compat_ioctl = compat_sync_ctrl_ioctl,
#endif /* CONFIG_COMPAT */
};

static void gpu_ctrl_init_current_data(struct gpu_ctrl_controller *ctrl)
{
    spin_lock(&ctrl->data_lock);
    ctrl->cur_data.bqId = 0;
    ctrl->cur_data.targetFps = -1;
    ctrl->cur_data.targetFpsMargin = 0;
    ctrl->cur_data.earaFpsMargin = 0;
    ctrl->cur_data.cpuTime = -1;
    ctrl->cur_data.margin = 0;
    ctrl->cur_data.ctrlMode = 0;
    spin_unlock(&ctrl->data_lock);
}

static void gpu_ctrl_init_fence_state(struct gpu_ctrl_controller *ctrl)
{
    spin_lock_init(&ctrl->gpu_stat_lock);
    memset(&ctrl->last_gpu_stat, 0, sizeof(ctrl->last_gpu_stat));
    ctrl->gpu_stat_write_count = 0;
}

static void gpu_ctrl_init_optional_proc_nodes(struct gpu_ctrl_controller *ctrl)
{
    int ret;

    ret = gpu_ctrl_bqid_proc_init(ctrl->proc_dir);
    if (ret)
        pr_err("gpu_ctrl: failed to init bqId procfs nodes: %d\n", ret);

    ret = gpu_ctrl_gpu_fence_req_proc_init(ctrl->proc_dir);
    if (ret)
        pr_err("gpu_ctrl: failed to init gpu_fence_requirement procfs node: %d\n", ret);

    ret = gpu_ctrl_gpu_stat_proc_init(ctrl->proc_dir);
    if (ret)
        pr_err("gpu_ctrl: failed to init gpu_stat procfs node: %d\n", ret);

    ret = gpu_ctrl_policy_proc_init(ctrl->proc_dir);
    if (ret)
        pr_err("gpu_ctrl: failed to init gpu_policy procfs node: %d\n", ret);

#if defined(CONFIG_OPLUS_SYSTEM_KERNEL_QCOM)
    ret = gpu_ctrl_qcom_proc_init(ctrl->proc_dir);
    if (ret)
        pr_err("gpu_ctrl: failed to init QCOM GPU procfs nodes: %d\n", ret);
#endif
}

int gpu_ctrl_init(void) {
    struct gpu_ctrl_controller *gpu_ctrl = get_instance();
    int ret;

    pr_info("gpu_ctrl, init\n");

    if (!gpu_ctrl) {
        pr_err("not found gpu_ctrl_controller\n");
        return -ENODEV;
    }

    if (unlikely(!game_opt_dir)) {
        pr_err("game_opt_dir is NULL\n");
        ret = -ENOTDIR;
        goto err_release_instance;
    }

    gpu_ctrl->proc_dir = proc_mkdir("gpu_ctrl", game_opt_dir);
    if (!gpu_ctrl->proc_dir) {
        pr_err("gpu_ctrl dir init error, failed to create /proc/game_opt/gpu_ctrl\n");
        ret = -ENOMEM;
        goto err_release_instance;
    }

    gpu_ctrl->proc_file = proc_create_data("ctrl_data", 0664, gpu_ctrl->proc_dir, &gpu_ctrl_proc_ops, NULL);
    if (!gpu_ctrl->proc_file) {
        pr_err("gpu_ctrl file init error, failed to create /proc/game_opt/gpu_ctrl/ctrl_data\n");
        ret = -ENOMEM;
        goto err_remove_proc_dir;
    }

    gpu_ctrl_init_current_data(gpu_ctrl);
    gpu_ctrl_init_fence_state(gpu_ctrl);
    atomic_set(&gpu_ctrl_per_frame_enable, 0);
    gpu_ctrl_init_optional_proc_nodes(gpu_ctrl);
    gpu_ctrl->initialized = true;

    pr_info("gpu_ctrl, init success\n");

    return 0;

err_remove_proc_dir:
    remove_proc_entry("gpu_ctrl", game_opt_dir);
    gpu_ctrl->proc_dir = NULL;
err_release_instance:
    gpu_ctrl_release_instance(gpu_ctrl);
    return ret;
}

void gpu_ctrl_exit(void) {
    struct gpu_ctrl_controller *to_free = NULL;

    gpu_ctrl_unregister_driver_hook();

    spin_lock(&instance_lock);

    if (!gpu_ctrl) {
        spin_unlock(&instance_lock);
        pr_info("gpu_ctrl, already exited\n");
        return;
    }

    spin_lock(&gpu_ctrl->data_lock);
    gpu_ctrl->initialized = false;
    spin_unlock(&gpu_ctrl->data_lock);

    if (gpu_ctrl->proc_dir) {
        gpu_ctrl_bqid_proc_exit(gpu_ctrl->proc_dir);
        gpu_ctrl_gpu_fence_req_proc_exit(gpu_ctrl->proc_dir);
        gpu_ctrl_gpu_stat_proc_exit(gpu_ctrl, gpu_ctrl->proc_dir);
        gpu_ctrl_policy_proc_exit(gpu_ctrl->proc_dir);
#if defined(CONFIG_OPLUS_SYSTEM_KERNEL_QCOM)
        gpu_ctrl_qcom_proc_exit(gpu_ctrl->proc_dir);
#endif
    }

    if (gpu_ctrl->proc_file) {
        remove_proc_entry("ctrl_data", gpu_ctrl->proc_dir);
        gpu_ctrl->proc_file = NULL;
    }
    if (gpu_ctrl->proc_dir) {
        remove_proc_entry("gpu_ctrl", game_opt_dir);
        gpu_ctrl->proc_dir = NULL;
    }

    to_free = gpu_ctrl;
    gpu_ctrl = NULL;
    atomic_set(&gpu_ctrl_per_frame_enable, 0);

    spin_unlock(&instance_lock);

    if (to_free) {
        kfree(to_free);
    }

    pr_info("gpu_ctrl, exit success\n");
}

void set_gpu_ctrl(void)
{
    struct gpu_ctrl_controller *gpu_ctrl = get_instance();
    set_gpu_ctrl_with_instance(gpu_ctrl);
}

void set_gpu_ctrl_with_instance(struct gpu_ctrl_controller *gpu_ctrl)
{
    if (!gpu_ctrl || !gpu_ctrl->initialized) {
        pr_err("gpu_ctrl, instance init error\n");
        return;
    }

    struct gpu_ctrl_data temp_data;
    spin_lock(&gpu_ctrl->data_lock);
    temp_data = gpu_ctrl->cur_data;
    spin_unlock(&gpu_ctrl->data_lock);

    if (!gpu_ctrl_resolve_bqid(gpu_ctrl, &temp_data))
        return;

    int target_fps_with_margin;
    s64 target_sum = (s64)temp_data.targetFps + (s64)temp_data.margin;
    if (target_sum > INT_MAX || target_sum <= 0) {
        pr_err("gpu_ctrl, invalid target_fps_with_margin sum: %lld (targetFps=%d, margin=%d)\n",
               target_sum, temp_data.targetFps, temp_data.margin);
        return;
    }
    target_fps_with_margin = (int)target_sum;

    gpu_ctrl_policy_update_target(temp_data.targetFps,
        temp_data.targetFpsMargin);

    if (temp_data.ctrlMode < GPU_CTRL_MODE_FPS_MARGIN ||
        temp_data.ctrlMode > GPU_CTRL_MODE_FPS_API_WITH_BQID) {
        pr_err("gpu_ctrl, invalid ctrlMode: %d\n", temp_data.ctrlMode);
        return;
    }
    if (temp_data.ctrlMode == GPU_CTRL_MODE_FPS_API_WITHOUT_BQID)
        log_gpu_ctrl_data(&temp_data);
}

void gpu_ctrl_notify_frame_data(struct gameopt_frame_data *data, struct gameopt_frame_data *pre_data)
{
    if (!data || !pre_data) {
        pr_err("gpu_ctrl, ctrl data is null\n");
        return;
    }

    if (pre_data->timeStamp1 == 0) {
        pr_debug("gpu_ctrl, first frame, skip cpuTime calculation\n");
        return;
    }

    if (data->timeStamp1 == 0) {
        pr_err("gpu_ctrl, current frame has invalid timestamp\n");
        return;
    }

    struct gpu_ctrl_controller *gpu_ctrl = get_instance();

    if (!gpu_ctrl || !gpu_ctrl->initialized) {
        pr_err("gpu_ctrl, instance init error\n");
        return;
    }

    u64 time_diff_u64;
    if (data->timeStamp1 < pre_data->timeStamp1) {
        pr_debug("gpu_ctrl, timestamp wraparound or reorder: cur=%llu, pre=%llu\n",
                 (unsigned long long)data->timeStamp1,
                 (unsigned long long)pre_data->timeStamp1);
        return;
    }

    time_diff_u64 = data->timeStamp1 - pre_data->timeStamp1;

    if (time_diff_u64 > INT_MAX) {
        pr_debug("gpu_ctrl, timestamp diff too large: %llu, clamping to %d\n",
                (unsigned long long)time_diff_u64, INT_MAX);
        time_diff_u64 = INT_MAX;
    }

    int clamped_time = (int)time_diff_u64;

    if (clamped_time <= 0) {
        pr_debug("gpu_ctrl, invalid timestamp diff: %d\n", clamped_time);
        return;
    }

    spin_lock(&gpu_ctrl->data_lock);
    gpu_ctrl->cur_data.cpuTime = clamped_time;
    spin_unlock(&gpu_ctrl->data_lock);

    set_gpu_ctrl_with_instance(gpu_ctrl);
}

static int parse_package_value(const char *buf, size_t len,
                               char *pkg_name, size_t pkg_name_len,
                               int *value)
{
    char *colon_pos;
    char local_buf[BQID_BUF_MAX_LEN];
    int ret;

    if (len >= BQID_BUF_MAX_LEN) {
        pr_err("gpu_ctrl: buffer too large: %zu\n", len);
        return -EINVAL;
    }

    memmove(local_buf, buf, len);
    local_buf[len] = '\0';

    colon_pos = strchr(local_buf, ':');
    if (!colon_pos) {
        pr_err("gpu_ctrl: invalid format, missing colon\n");
        return -EINVAL;
    }

    *colon_pos = '\0';
    if (strnlen(local_buf, pkg_name_len) >= pkg_name_len) {
        pr_err("gpu_ctrl: package name too long\n");
        return -EINVAL;
    }
    strscpy(pkg_name, local_buf, pkg_name_len);

    ret = kstrtoint(colon_pos + 1, 10, value);
    if (ret) {
        pr_err("gpu_ctrl: invalid value format\n");
        return -EINVAL;
    }

    return 0;
}

static int parse_package_bqid(const char *buf, size_t len,
                              char *pkg_name, size_t pkg_name_len,
                              u64 *bqid)
{
    char *colon_pos;
    char local_buf[BQID_BUF_MAX_LEN];
    int ret;

    if (len >= BQID_BUF_MAX_LEN) {
        pr_err("gpu_ctrl: buffer too large: %zu\n", len);
        return -EINVAL;
    }

    memmove(local_buf, buf, len);
    local_buf[len] = '\0';

    colon_pos = strchr(local_buf, ':');
    if (!colon_pos) {
        pr_err("gpu_ctrl: invalid format, missing colon\n");
        return -EINVAL;
    }

    *colon_pos = '\0';
    if (strnlen(local_buf, pkg_name_len) >= pkg_name_len) {
        pr_err("gpu_ctrl: package name too long\n");
        return -EINVAL;
    }
    strscpy(pkg_name, local_buf, pkg_name_len);

    ret = kstrtoull(colon_pos + 1, 10, bqid);
    if (ret) {
        pr_err("gpu_ctrl: invalid bqId format\n");
        return -EINVAL;
    }

    if (*bqid == 0) {
        pr_err("gpu_ctrl: bqId cannot be 0\n");
        return -EINVAL;
    }

    return 0;
}

static ssize_t bqid_requirement_read(struct file *file, char __user *buf,
                                     size_t count, loff_t *ppos)
{
    char page[BQID_BUF_MAX_LEN] = {0};
    unsigned long flags;
    int len;

    if (*ppos > 0)
        return 0;

    spin_lock_irqsave(&bqid_req_data.lock, flags);
    if (bqid_req_data.need_bqid == 1 && bqid_req_data.package_name[0] != '\0') {
        len = snprintf(page, sizeof(page), "%s:%d\n",
                       bqid_req_data.package_name, bqid_req_data.need_bqid);
    } else {
        len = snprintf(page, sizeof(page), ":%d\n", bqid_req_data.need_bqid);
    }
    spin_unlock_irqrestore(&bqid_req_data.lock, flags);

    if (len <= 0)
        return -EIO;
    if (len > count)
        len = count;
    if (copy_to_user(buf, page, len))
        return -EFAULT;

    *ppos = len;

    spin_lock(&bqid_stats_lock);
    bqid_stats.read_count++;
    spin_unlock(&bqid_stats_lock);

    return len;
}

static ssize_t bqid_requirement_write(struct file *file, const char __user *buf,
                                      size_t count, loff_t *ppos)
{
    char local_buf[BQID_BUF_MAX_LEN] = {0};
    char pkg_name[BQID_PKG_NAME_MAX_LEN] = {0};
    unsigned long flags;
    int value;
    int ret;

    if (count == 0 || count >= BQID_BUF_MAX_LEN)
        return -EINVAL;

    if (copy_from_user(local_buf, buf, count))
        return -EFAULT;

    if (local_buf[count - 1] == '\n') {
        local_buf[count - 1] = '\0';
        count--;
    }

    ret = parse_package_value(local_buf, count, pkg_name, sizeof(pkg_name), &value);
    if (ret) {
        pr_err("gpu_ctrl: failed to parse bqid_requirement: %d\n", ret);
        return ret;
    }

    if (value != 0 && value != 1) {
        pr_err("gpu_ctrl: invalid need_bqid value: %d\n", value);
        return -EINVAL;
    }

    spin_lock_irqsave(&bqid_req_data.lock, flags);
    strscpy(bqid_req_data.package_name, pkg_name, sizeof(bqid_req_data.package_name));
    bqid_req_data.need_bqid = value;
    spin_unlock_irqrestore(&bqid_req_data.lock, flags);

    spin_lock(&bqid_stats_lock);
    bqid_stats.write_count++;
    spin_unlock(&bqid_stats_lock);

    return count;
}

static inline void update_bqid_stats(bool invalid, bool mismatch, bool success)
{
    spin_lock(&bqid_stats_lock);
    if (invalid)
        bqid_stats.bqid_invalid_count++;
    if (mismatch)
        bqid_stats.bqid_mismatch_count++;
    if (success) {
        bqid_stats.bqid_write_count++;
        bqid_stats.bqid_match_count++;
    }
    spin_unlock(&bqid_stats_lock);
}

static bool bqid_package_matches(const char *pkg_name, unsigned long *flags)
{
    bool match;

    spin_lock_irqsave(&bqid_req_data.lock, *flags);
    match = (bqid_req_data.need_bqid == 1 &&
             strncmp(bqid_req_data.package_name, pkg_name, BQID_PKG_NAME_MAX_LEN) == 0);
    spin_unlock_irqrestore(&bqid_req_data.lock, *flags);

    return match;
}

static bool bqid_update_controller(u64 bqid)
{
    struct gpu_ctrl_controller *gpu_ctrl = get_instance();

    if (!gpu_ctrl || !gpu_ctrl->initialized) {
        pr_err("gpu_ctrl: gpu_ctrl not initialized\n");
        return false;
    }

    spin_lock(&gpu_ctrl->data_lock);
    gpu_ctrl->cur_data.bqId = bqid;
    gpu_ctrl->bqid_resolved = false;
    spin_unlock(&gpu_ctrl->data_lock);

    return true;
}

static ssize_t bqid_write(struct file *file, const char __user *buf,
                          size_t count, loff_t *ppos)
{
    char local_buf[BQID_BUF_MAX_LEN] = {0};
    char pkg_name[BQID_PKG_NAME_MAX_LEN] = {0};
    unsigned long flags;
    u64 bqid;
    int ret;

    if (count == 0 || count >= BQID_BUF_MAX_LEN)
        return -EINVAL;

    if (copy_from_user(local_buf, buf, count))
        return -EFAULT;

    if (local_buf[count - 1] == '\n') {
        local_buf[count - 1] = '\0';
        count--;
    }

    ret = parse_package_bqid(local_buf, count, pkg_name, sizeof(pkg_name), &bqid);
    if (ret) {
        pr_err("gpu_ctrl: failed to parse bqid: %d\n", ret);
        update_bqid_stats(true, false, false);
        return ret;
    }

    if (!bqid_package_matches(pkg_name, &flags)) {
        pr_debug("gpu_ctrl: bqId rejected - package mismatch: '%s'\n", pkg_name);
        update_bqid_stats(false, true, false);
        return count;
    }

    if (!bqid_update_controller(bqid)) {
        update_bqid_stats(false, true, false);
        return count;
    }

    update_bqid_stats(false, false, true);
    pr_debug("gpu_ctrl: accepted bqId %llu for package '%s'\n",
             (unsigned long long)bqid, pkg_name);

    return count;
}

static u64 bqid_get_current_bqid(void)
{
    struct gpu_ctrl_controller *gpu_ctrl;
    u64 current_bqid = 0;

    gpu_ctrl = get_instance();
    if (gpu_ctrl && gpu_ctrl->initialized) {
        spin_lock(&gpu_ctrl->data_lock);
        current_bqid = gpu_ctrl->cur_data.bqId;
        spin_unlock(&gpu_ctrl->data_lock);
    }

    return current_bqid;
}

static int bqid_format_stats(char *page, size_t page_size, u64 current_bqid)
{
    struct bqid_stats stats_snapshot;
    char package_name[BQID_PKG_NAME_MAX_LEN];
    int need_bqid;
    unsigned long flags;
    int len;

    spin_lock(&bqid_stats_lock);
    stats_snapshot = bqid_stats;
    spin_unlock(&bqid_stats_lock);

    spin_lock_irqsave(&bqid_req_data.lock, flags);
    strscpy(package_name, bqid_req_data.package_name, sizeof(package_name));
    need_bqid = bqid_req_data.need_bqid;
    spin_unlock_irqrestore(&bqid_req_data.lock, flags);

    len = snprintf(page, page_size,
                   "bqid_requirement_read: %lu\n"
                   "bqid_requirement_write: %lu\n"
                   "bqid_write: %lu\n"
                   "bqid_match: %lu\n"
                   "bqid_mismatch: %lu\n"
                   "bqid_invalid: %lu\n"
                   "current_package: %s\n"
                   "current_need_bqid: %d\n"
                   "current_bqid: %llu\n",
                   stats_snapshot.read_count,
                   stats_snapshot.write_count,
                   stats_snapshot.bqid_write_count,
                   stats_snapshot.bqid_match_count,
                   stats_snapshot.bqid_mismatch_count,
                   stats_snapshot.bqid_invalid_count,
                   package_name,
                   need_bqid,
                   (unsigned long long)current_bqid);

    return len;
}

static ssize_t bqid_stats_read(struct file *file, char __user *buf,
                               size_t count, loff_t *ppos)
{
    char page[BQID_BUF_MAX_LEN] = {0};
    int len;

    if (*ppos > 0)
        return 0;

    len = bqid_format_stats(page, sizeof(page), bqid_get_current_bqid());
    if (len <= 0)
        return -EIO;
    if (len > count)
        len = count;
    if (copy_to_user(buf, page, len))
        return -EFAULT;

    *ppos = len;

    return len;
}

static const struct proc_ops bqid_requirement_proc_ops = {
    .proc_read = bqid_requirement_read,
    .proc_write = bqid_requirement_write,
    .proc_lseek = default_llseek,
};

static const struct proc_ops bqid_proc_ops = {
    .proc_write = bqid_write,
    .proc_lseek = default_llseek,
};

static const struct proc_ops bqid_stats_proc_ops = {
    .proc_read = bqid_stats_read,
    .proc_lseek = default_llseek,
};

/* gpu_fence_requirement read handler */
static ssize_t gpu_fence_requirement_read(struct file *file, char __user *buf,
                                          size_t count, loff_t *ppos)
{
    char page[BQID_BUF_MAX_LEN] = {0};
    int len;
    unsigned long flags;

    if (*ppos > 0)
        return 0;

    spin_lock_irqsave(&gpu_fence_req_data.lock, flags);
    if (gpu_fence_req_data.monitor_enable == 1 &&
        gpu_fence_req_data.package_name[0] != '\0') {
        len = snprintf(page, sizeof(page), "%s:%d:%d:%d\n",
                       gpu_fence_req_data.package_name,
                       gpu_fence_req_data.monitor_enable,
                       gpu_fence_req_data.trace_enable,
                       gpu_fence_req_data.hook_mask);
    } else {
        len = snprintf(page, sizeof(page), ":%d:%d:%d\n",
                       gpu_fence_req_data.monitor_enable,
                       gpu_fence_req_data.trace_enable,
                       gpu_fence_req_data.hook_mask);
    }
    spin_unlock_irqrestore(&gpu_fence_req_data.lock, flags);

    if (len <= 0)
        return -EIO;
    if (len > count)
        len = count;
    if (copy_to_user(buf, page, len))
        return -EFAULT;

    *ppos = len;
    return len;
}

static void gpu_fence_requirement_clear_data(void)
{
    unsigned long flags;

    spin_lock_irqsave(&gpu_fence_req_data.lock, flags);
    gpu_fence_req_data.package_name[0] = '\0';
    gpu_fence_req_data.monitor_enable = 0;
    gpu_fence_req_data.trace_enable = 0;
    gpu_fence_req_data.hook_mask = 0;
    spin_unlock_irqrestore(&gpu_fence_req_data.lock, flags);
}

static int gpu_fence_requirement_validate_switches(
        struct gpu_fence_requirement_config *cfg)
{
    if (cfg->monitor_enable != 0 && cfg->monitor_enable != 1) {
        pr_err("gpu_ctrl: invalid gpu_fence monitor_enable=%d\n",
               cfg->monitor_enable);
        return -EINVAL;
    }
    if (cfg->trace_enable != 0 && cfg->trace_enable != 1) {
        pr_err("gpu_ctrl: invalid gpu_fence trace_enable=%d\n",
               cfg->trace_enable);
        return -EINVAL;
    }
    if (cfg->hook_mask < 0 || cfg->hook_mask > GPU_FENCE_HOOK_ALL) {
        pr_err("gpu_ctrl: invalid gpu_fence hook_mask=%d\n", cfg->hook_mask);
        return -EINVAL;
    }
    return 0;
}

static int gpu_fence_requirement_normalize_config(
        struct gpu_fence_requirement_config *cfg)
{
    if (cfg->monitor_enable == 1 && cfg->hook_mask == 0)
        cfg->monitor_enable = 0;
    if (cfg->monitor_enable == 1 && cfg->package_name[0] == '\0') {
        pr_err("gpu_ctrl: gpu_fence package name is required when enabled\n");
        return -EINVAL;
    }
    if (cfg->monitor_enable == 0) {
        cfg->package_name[0] = '\0';
        cfg->trace_enable = 0;
        cfg->hook_mask = 0;
    }
    return 0;
}

static int gpu_fence_requirement_validate_config(
        struct gpu_fence_requirement_config *cfg)
{
    int ret = gpu_fence_requirement_validate_switches(cfg);

    if (ret)
        return ret;
    return gpu_fence_requirement_normalize_config(cfg);
}

static int gpu_fence_requirement_parse_tokens(
        char *local_buf, struct gpu_fence_requirement_config *cfg)
{
    char *cursor = local_buf;
    char *pkg = strsep(&cursor, ":");
    char *enable_str = strsep(&cursor, ":");
    char *trace_str = strsep(&cursor, ":");
    char *hook_mask_str = strsep(&cursor, ":");
    int ret;

    if (!pkg || !enable_str || !trace_str || !hook_mask_str || cursor) {
        pr_err("gpu_ctrl: invalid gpu_fence_requirement format\n");
        return -EINVAL;
    }
    if (strnlen(pkg, BQID_PKG_NAME_MAX_LEN) >= BQID_PKG_NAME_MAX_LEN) {
        pr_err("gpu_ctrl: gpu_fence package name too long\n");
        return -EINVAL;
    }
    strscpy(cfg->package_name, pkg, sizeof(cfg->package_name));

    ret = kstrtoint(enable_str, 10, &cfg->monitor_enable);
    if (ret)
        return -EINVAL;
    ret = kstrtoint(trace_str, 10, &cfg->trace_enable);
    if (ret)
        return -EINVAL;
    ret = kstrtoint(hook_mask_str, 10, &cfg->hook_mask);
    if (ret)
        return -EINVAL;
    return gpu_fence_requirement_validate_config(cfg);
}

static int gpu_fence_requirement_parse_user(
        const char __user *buf, size_t count,
        struct gpu_fence_requirement_config *cfg)
{
    char local_buf[BQID_BUF_MAX_LEN] = {0};

    if (count == 0 || count >= BQID_BUF_MAX_LEN)
        return -EINVAL;
    if (copy_from_user(local_buf, buf, count))
        return -EFAULT;
    if (local_buf[count - 1] == '\n')
        local_buf[count - 1] = '\0';
    return gpu_fence_requirement_parse_tokens(local_buf, cfg);
}

static int gpu_fence_requirement_register_hook(
        const struct gpu_fence_requirement_config *cfg)
{
    int ret;

    if (cfg->monitor_enable != 1 || (cfg->hook_mask & GPU_FENCE_HOOK_DRIVER) == 0)
        return 0;

    ret = gpu_ctrl_register_driver_hook();
    if (!ret)
        return 0;

    gpu_fence_requirement_clear_data();
    gpu_ctrl_unregister_driver_hook();
	pr_err("gpu_ctrl: failed to register GPU driver hook: %d\n", ret);
    return ret;
}

static void gpu_fence_requirement_store_config(
        const struct gpu_fence_requirement_config *cfg)
{
    unsigned long flags;

    spin_lock_irqsave(&gpu_fence_req_data.lock, flags);
    if (cfg->monitor_enable == 0) {
        gpu_fence_req_data.package_name[0] = '\0';
    } else {
        strscpy(gpu_fence_req_data.package_name, cfg->package_name,
                sizeof(gpu_fence_req_data.package_name));
    }
    gpu_fence_req_data.monitor_enable = cfg->monitor_enable;
    gpu_fence_req_data.trace_enable = cfg->trace_enable;
    gpu_fence_req_data.hook_mask = cfg->hook_mask;
    spin_unlock_irqrestore(&gpu_fence_req_data.lock, flags);
}

/* gpu_fence_requirement write handler: "pkg:enable:traceEnable:hookMask" */
static ssize_t gpu_fence_requirement_write(struct file *file, const char __user *buf,
                                           size_t count, loff_t *ppos)
{
    struct gpu_fence_requirement_config cfg = {0};
    size_t input_len = count;
    int ret;

    ret = gpu_fence_requirement_parse_user(buf, count, &cfg);
    if (ret)
        return ret;
    ret = gpu_fence_requirement_register_hook(&cfg);
    if (ret)
        return ret;

    gpu_fence_requirement_store_config(&cfg);
    gpu_ctrl_update_driver_requirement(
        cfg.monitor_enable == 1 && (cfg.hook_mask & GPU_FENCE_HOOK_DRIVER) != 0,
        cfg.trace_enable == 1);
    if (cfg.monitor_enable == 0 || (cfg.hook_mask & GPU_FENCE_HOOK_DRIVER) == 0)
        gpu_ctrl_unregister_driver_hook();

    return input_len;
}

static const struct proc_ops gpu_fence_requirement_proc_ops = {
    .proc_read = gpu_fence_requirement_read,
    .proc_write = gpu_fence_requirement_write,
    .proc_lseek = default_llseek,
};

static int gpu_ctrl_bqid_proc_init(struct proc_dir_entry *gpu_ctrl_dir)
{
    if (!gpu_ctrl_dir) {
        pr_err("gpu_ctrl: gpu_ctrl_dir is NULL\n");
        return -ENOTDIR;
    }

    spin_lock_init(&bqid_req_data.lock);
    memset(bqid_req_data.package_name, 0, sizeof(bqid_req_data.package_name));
    bqid_req_data.need_bqid = 0;
    memset(&bqid_stats, 0, sizeof(bqid_stats));

    bqid_req_proc = proc_create_data("bqid_requirement", 0664, gpu_ctrl_dir,
                                     &bqid_requirement_proc_ops, NULL);
    if (!bqid_req_proc) {
        pr_err("gpu_ctrl: failed to create bqid_requirement proc entry\n");
        return -ENOMEM;
    }

    bqid_proc = proc_create_data("bqid", 0222, gpu_ctrl_dir,
                                 &bqid_proc_ops, NULL);
    if (!bqid_proc) {
        pr_err("gpu_ctrl: failed to create bqid proc entry\n");
        remove_proc_entry("bqid_requirement", gpu_ctrl_dir);
        bqid_req_proc = NULL;
        return -ENOMEM;
    }

    bqid_stats_proc = proc_create_data("bqid_stats", 0444, gpu_ctrl_dir,
                                       &bqid_stats_proc_ops, NULL);
    if (!bqid_stats_proc) {
        pr_err("gpu_ctrl: failed to create bqid_stats proc entry\n");
        remove_proc_entry("bqid", gpu_ctrl_dir);
        remove_proc_entry("bqid_requirement", gpu_ctrl_dir);
        bqid_proc = NULL;
        bqid_req_proc = NULL;
        return -ENOMEM;
    }

    pr_info("gpu_ctrl: bqId procfs nodes initialized successfully\n");
    pr_info("gpu_ctrl: /proc/game_opt/gpu_ctrl/bqid_requirement (rw)\n");
    pr_info("gpu_ctrl: /proc/game_opt/gpu_ctrl/bqid (w)\n");
    pr_info("gpu_ctrl: /proc/game_opt/gpu_ctrl/bqid_stats (r)\n");

    return 0;
}

static void gpu_ctrl_bqid_proc_exit(struct proc_dir_entry *gpu_ctrl_dir)
{
    if (!gpu_ctrl_dir)
        return;

    if (bqid_stats_proc) {
        remove_proc_entry("bqid_stats", gpu_ctrl_dir);
        bqid_stats_proc = NULL;
    }

    if (bqid_proc) {
        remove_proc_entry("bqid", gpu_ctrl_dir);
        bqid_proc = NULL;
    }

    if (bqid_req_proc) {
        remove_proc_entry("bqid_requirement", gpu_ctrl_dir);
        bqid_req_proc = NULL;
    }

    pr_info("gpu_ctrl: bqId procfs nodes cleaned up\n");
}

/* Initialize GPU fence requirement procfs node */
static int gpu_ctrl_gpu_fence_req_proc_init(struct proc_dir_entry *gpu_ctrl_dir)
{
    if (!gpu_ctrl_dir) {
        pr_err("gpu_ctrl: gpu_ctrl_dir is NULL for gpu_fence_requirement\n");
        return -ENOTDIR;
    }

    spin_lock_init(&gpu_fence_req_data.lock);
    memset(gpu_fence_req_data.package_name, 0, sizeof(gpu_fence_req_data.package_name));
    gpu_fence_req_data.monitor_enable = 0;
    gpu_fence_req_data.trace_enable = 0;
    gpu_fence_req_data.hook_mask = 0;

    gpu_fence_req_proc = proc_create_data("gpu_fence_requirement", 0664, gpu_ctrl_dir,
                                          &gpu_fence_requirement_proc_ops, NULL);
    if (!gpu_fence_req_proc) {
        pr_err("gpu_ctrl: failed to create gpu_fence_requirement proc entry\n");
        return -ENOMEM;
    }

    pr_info("gpu_ctrl: /proc/game_opt/gpu_ctrl/gpu_fence_requirement (rw)\n");
    return 0;
}

/* Cleanup GPU fence requirement procfs node */
static void gpu_ctrl_gpu_fence_req_proc_exit(struct proc_dir_entry *gpu_ctrl_dir)
{
    if (!gpu_ctrl_dir)
        return;

    if (gpu_fence_req_proc) {
        remove_proc_entry("gpu_fence_requirement", gpu_ctrl_dir);
        gpu_fence_req_proc = NULL;
    }
}

/* ============================================================
 * gpu_stat procfs node
 * Path: /proc/game_opt/gpu_ctrl/gpu_stat  (rw, 0666)
 * Write format (single line):
 *   pkg:gpuLatencyNs:cpuRenderNs:numPending:isHwc:cancelCount:dequeueWaitNs:event:
 *   dequeueStartNs:dequeueEndNs:queueStartNs:queueEndNs:sfHookNs:fenceSignalNs:waitEndNs\n
 * ============================================================ */

#define GPU_STAT_BUF_MAX 1024

static int gpu_stat_parse_frame(const char *rest, struct gpu_stat_data *data)
{
    return sscanf(rest,
                  "%lld:%lld:%d:%d:%d:%lld:%d:%lld:%lld:%lld:%lld:%lld:%lld:%lld",
                  (long long *)&data->gpuLatencyNs,
                  (long long *)&data->cpuRenderNs,
                  &data->numPendingBuffers,
                  &data->isHwcComposited,
                  &data->cancelCount,
                  (long long *)&data->dequeueWaitNs,
                  &data->event,
                  (long long *)&data->dequeueStartNs,
                  (long long *)&data->dequeueEndNs,
                  (long long *)&data->queueStartNs,
                  (long long *)&data->queueEndNs,
                  (long long *)&data->sfHookNs,
                  (long long *)&data->fenceSignalNs,
                  (long long *)&data->waitEndNs);
}

static int gpu_stat_copy_user_input(char *local_buf, const char __user *buf,
                                    size_t count)
{
    if (count == 0 || count >= GPU_STAT_BUF_MAX)
        return -EINVAL;
    if (copy_from_user(local_buf, buf, count))
        return -EFAULT;
    if (local_buf[count - 1] == '\n')
        local_buf[count - 1] = '\0';
    return 0;
}

static int gpu_stat_parse_package(char *local_buf, struct gpu_stat_data *data,
                                  char **rest)
{
    char *colon = strchr(local_buf, ':');
    size_t pkg_len;

    if (!colon) {
        pr_err("gpu_ctrl: gpu_stat missing package name\n");
        return -EINVAL;
    }
    *colon = '\0';
    pkg_len = strnlen(local_buf, GPU_STAT_PKG_MAX);
    if (pkg_len == 0 || pkg_len >= GPU_STAT_PKG_MAX) {
        pr_err("gpu_ctrl: gpu_stat package name length invalid: %zu\n", pkg_len);
        return -EINVAL;
    }
    strscpy(data->pkg, local_buf, sizeof(data->pkg));
    *rest = colon + 1;
    return 0;
}

static int gpu_stat_parse_payload(char *local_buf, struct gpu_stat_data *data)
{
    char *rest;
    int ret;

    ret = gpu_stat_parse_package(local_buf, data, &rest);
    if (ret)
        return ret;
    ret = gpu_stat_parse_frame(rest, data);
    if (ret != 14) {
        pr_err("gpu_ctrl: gpu_stat invalid format after pkg, parsed %d of 14 fields\n",
               ret);
        return -EINVAL;
    }
    return 0;
}

static bool gpu_stat_has_negative_timestamp(const struct gpu_stat_data *data)
{
    return data->dequeueStartNs < 0 || data->dequeueEndNs < 0 ||
           data->queueStartNs < 0 || data->queueEndNs < 0 ||
           data->sfHookNs < 0 || data->fenceSignalNs < 0 ||
           data->waitEndNs < 0;
}

static int gpu_stat_validate_data(const struct gpu_stat_data *data)
{
    if (data->event < GPU_STAT_EVENT_NORMAL || data->event > GPU_STAT_EVENT_TIMEOUT) {
        pr_err("gpu_ctrl: gpu_stat invalid event: %d\n", data->event);
        return -EINVAL;
    }
    if (data->gpuLatencyNs < 0 || data->cpuRenderNs < 0 || data->dequeueWaitNs < 0) {
        pr_err("gpu_ctrl: gpu_stat negative latency\n");
        return -EINVAL;
    }
    if (gpu_stat_has_negative_timestamp(data)) {
        pr_err("gpu_ctrl: gpu_stat negative timestamp\n");
        return -EINVAL;
    }
    return 0;
}

static int gpu_stat_store_data(const struct gpu_stat_data *data, u64 *write_count)
{
    struct gpu_ctrl_controller *ctrl = get_instance();

    if (!ctrl || !ctrl->initialized) {
        pr_err("gpu_ctrl: gpu_stat write before init\n");
        return -ENODEV;
    }

    spin_lock(&ctrl->gpu_stat_lock);
    ctrl->last_gpu_stat = *data;
    ctrl->gpu_stat_write_count++;
    *write_count = ctrl->gpu_stat_write_count;
    spin_unlock(&ctrl->gpu_stat_lock);
    return 0;
}

static void gpu_stat_log_frame(const struct gpu_stat_data *data, u64 write_count)
{
    if (READ_ONCE(g_debug_enable) != 1 || write_count % 300 != 1)
        return;

    pr_info("gpu_ctrl: gpu_stat[%llu] pkg=%s event=%d gpu=%lldns cpu=%lldns pending=%d hwc=%d cancel=%d deq=%lldns qStart=%lld qEnd=%lld fence=%lld\n",
            (unsigned long long)write_count,
            data->pkg,
            data->event,
            (long long)data->gpuLatencyNs,
            (long long)data->cpuRenderNs,
            data->numPendingBuffers,
            data->isHwcComposited,
            data->cancelCount,
            (long long)data->dequeueWaitNs,
            (long long)data->queueStartNs,
            (long long)data->queueEndNs,
            (long long)data->fenceSignalNs);
}

static ssize_t gpu_stat_write(struct file *file, const char __user *buf,
                               size_t count, loff_t *ppos)
{
    char local_buf[GPU_STAT_BUF_MAX] = {0};
    struct gpu_stat_data data = {0};
    u64 write_count;
    int ret;

    ret = gpu_stat_copy_user_input(local_buf, buf, count);
    if (ret)
        return ret;
    ret = gpu_stat_parse_payload(local_buf, &data);
    if (ret)
        return ret;
    ret = gpu_stat_validate_data(&data);
    if (ret)
        return ret;
    ret = gpu_stat_store_data(&data, &write_count);
    if (ret)
        return ret;
    gpu_stat_log_frame(&data, write_count);

    return (ssize_t)count;
}

static void gpu_stat_print_snapshot(struct seq_file *m,
                                    const struct gpu_stat_data *data,
                                    u64 count)
{
    seq_printf(m,
               "total_frames: %llu\n"
               "package:      %s\n"
               "event:        %d\n"
               "gpuLatencyNs: %lld\n"
               "cpuRenderNs:  %lld\n"
               "numPending:   %d\n"
               "isHwc:        %d\n"
               "cancelCount:  %d\n"
               "dequeueWaitNs:%lld\n"
               "dequeueStartNs:%lld\n"
               "dequeueEndNs:%lld\n"
               "queueStartNs: %lld\n"
               "queueEndNs:   %lld\n"
               "sfHookNs:     %lld\n"
               "fenceSignalNs:%lld\n"
               "waitEndNs:    %lld\n",
               count,
               data->pkg,
               data->event,
               (long long)data->gpuLatencyNs,
               (long long)data->cpuRenderNs,
               data->numPendingBuffers,
               data->isHwcComposited,
               data->cancelCount,
               (long long)data->dequeueWaitNs,
               (long long)data->dequeueStartNs,
               (long long)data->dequeueEndNs,
               (long long)data->queueStartNs,
               (long long)data->queueEndNs,
               (long long)data->sfHookNs,
               (long long)data->fenceSignalNs,
               (long long)data->waitEndNs);
}

static int gpu_stat_show(struct seq_file *m, void *v)
{
    struct gpu_ctrl_controller *ctrl = get_instance();
    struct gpu_stat_data data;
    u64 count;

    if (!ctrl || !ctrl->initialized) {
        seq_puts(m, "gpu_ctrl: not initialized\n");
        return 0;
    }

    spin_lock(&ctrl->gpu_stat_lock);
    data = ctrl->last_gpu_stat;
    count = ctrl->gpu_stat_write_count;
    spin_unlock(&ctrl->gpu_stat_lock);

    gpu_stat_print_snapshot(m, &data, count);
    return 0;
}

static int gpu_stat_open(struct inode *inode, struct file *file)
{
    return single_open(file, gpu_stat_show, NULL);
}

static const struct proc_ops gpu_stat_proc_ops = {
    .proc_open    = gpu_stat_open,
    .proc_read    = seq_read,
    .proc_write   = gpu_stat_write,
    .proc_lseek   = seq_lseek,
    .proc_release = single_release,
};

/* Read the latest frame data; callable from HAL via exported symbol or same module. */
int gpu_ctrl_get_last_gpu_stat(struct gpu_stat_data *out)
{
    struct gpu_ctrl_controller *ctrl = get_instance();

    if (!ctrl || !ctrl->initialized || !out)
        return -ENODEV;

    spin_lock(&ctrl->gpu_stat_lock);
    *out = ctrl->last_gpu_stat;
    spin_unlock(&ctrl->gpu_stat_lock);

    return 0;
}

static int gpu_ctrl_gpu_stat_proc_init(struct proc_dir_entry *gpu_ctrl_dir)
{
    if (!gpu_ctrl_dir) {
        pr_err("gpu_ctrl: gpu_ctrl_dir is NULL for gpu_stat init\n");
        return -ENOTDIR;
    }

    struct gpu_ctrl_controller *ctrl = get_instance();
    if (!ctrl) {
        pr_err("gpu_ctrl: no instance for gpu_stat init\n");
        return -ENODEV;
    }

    ctrl->gpu_stat_proc = proc_create_data("gpu_stat", 0666, gpu_ctrl_dir,
                                            &gpu_stat_proc_ops, NULL);
    if (!ctrl->gpu_stat_proc) {
        pr_err("gpu_ctrl: failed to create /proc/game_opt/gpu_ctrl/gpu_stat\n");
        return -ENOMEM;
    }

    pr_info("gpu_ctrl: /proc/game_opt/gpu_ctrl/gpu_stat (0666) created\n");
    return 0;
}

static void gpu_ctrl_gpu_stat_proc_exit(struct gpu_ctrl_controller *ctrl,
                                        struct proc_dir_entry *gpu_ctrl_dir)
{
    if (!gpu_ctrl_dir || !ctrl)
        return;

    if (ctrl->gpu_stat_proc) {
        remove_proc_entry("gpu_stat", gpu_ctrl_dir);
        ctrl->gpu_stat_proc = NULL;
    }

    pr_info("gpu_ctrl: gpu_stat procfs node cleaned up\n");
}
