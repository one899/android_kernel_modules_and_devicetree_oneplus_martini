#ifndef __GPU_CTRL_H__
#define __GPU_CTRL_H__

#include "../frame_sync.h"
#include <linux/atomic.h>
#include <linux/types.h>

#define GPU_CTRL_MODE_DISABLE 0
#define GPU_CTRL_MODE_FPS_MARGIN 1
#define GPU_CTRL_MODE_FPS_API_WITHOUT_BQID 2
#define GPU_CTRL_MODE_FPS_API_WITH_BQID 3

struct gpu_ctrl_data {
    u64 bqId;
    int targetFps;
    int targetFpsMargin;
    int earaFpsMargin;
    int cpuTime;
    int margin;
    int ctrlMode;
};

/*
 * gpu_stat_data - per-frame GPU Fence Hook data written by libgui GameOptNotifier.
 *
 * Wire format (single text line):
 *   packageName:gpuLatencyNs:cpuRenderNs:numPending:isHwc:cancelCount:dequeueWaitNs:event:
 *   dequeueStartNs:dequeueEndNs:queueStartNs:queueEndNs:sfHookNs:fenceSignalNs:waitEndNs\n
 *
 * event values:
 *   0 = normal frame, 1 = Surface created, 2 = Surface destroyed,
 *   3 = cancelBuffer, 4 = fence wait timeout
 *
 * gpuLatencyNs = t_fence_signal - t_queueBuffer (GPU actual render duration).
 * On CREATE/DESTROY/CANCEL events, latency fields are 0.
 */
#define GPU_STAT_EVENT_NORMAL     0
#define GPU_STAT_EVENT_CREATE     1
#define GPU_STAT_EVENT_DESTROY    2
#define GPU_STAT_EVENT_CANCEL     3
#define GPU_STAT_EVENT_TIMEOUT    4

#define GPU_STAT_PKG_MAX 128
#define GPU_FENCE_HOOK_SF  (1U << 0)
#define GPU_FENCE_HOOK_DRIVER (1U << 1)
#define GPU_FENCE_HOOK_ALL (GPU_FENCE_HOOK_SF | GPU_FENCE_HOOK_DRIVER)

struct gpu_stat_data {
    char pkg[GPU_STAT_PKG_MAX]; /* package name of the reporting Surface's process */
    s64  gpuLatencyNs;          /* GPU fence completion latency (ns); 0 for lifecycle events */
    s64  cpuRenderNs;           /* CPU render duration = queueStartNs - mLastDequeueStartTime (ns) */
    s32  numPendingBuffers;     /* BufferQueue backlog depth */
    s32  isHwcComposited;       /* 1 = HWC composition path, 0 = GPU composition */
    s32  cancelCount;           /* cancelBuffer count since Surface create */
    s64  dequeueWaitNs;         /* last dequeueBuffer IPC wait duration (ns) */
    s32  event;                 /* GPU_STAT_EVENT_* */
    s64  dequeueStartNs;        /* MONOTONIC timestamp before dequeueBuffer; 0 if unavailable */
    s64  dequeueEndNs;          /* MONOTONIC timestamp after dequeueBuffer; 0 if unavailable */
    s64  queueStartNs;          /* MONOTONIC timestamp before queueBuffer; 0 if unavailable */
    s64  queueEndNs;            /* MONOTONIC timestamp after queueBuffer; 0 if unavailable */
    s64  sfHookNs;              /* MONOTONIC timestamp at Surface GPU fence hook */
    s64  fenceSignalNs;         /* MONOTONIC fence signal timestamp; 0 on timeout/unavailable */
    s64  waitEndNs;             /* MONOTONIC timestamp when monitor wait returned/timed out */
};

struct gpu_ctrl_controller {
    struct gpu_ctrl_data cur_data;
    spinlock_t data_lock;
    bool bqid_resolved;
    struct proc_dir_entry *proc_dir;
    struct proc_dir_entry *proc_file;
    bool initialized;

    /* gpu_stat node: receives per-frame GPU Fence Hook data */
    struct proc_dir_entry *gpu_stat_proc;
    struct gpu_stat_data   last_gpu_stat;      /* latest frame data, protected by gpu_stat_lock */
    spinlock_t             gpu_stat_lock;
    u64                    gpu_stat_write_count; /* total frames written, for debug logging */

};

enum gpu_ctrl_cmd_id {
    GPU_CTRL_DISABLE,
    GPU_CTRL_SET_TARGET_FPS_MARGIN,
    GPU_CTRL_SET_TARGET_FPS_API_WITHOUT_BQID,
    GPU_CTRL_SET_TARGET_FPS_API_WITH_BQID,
    GPU_CTRL_MAX_ID
};

#define GPU_IOC_MAGIC 0xDF
#define GPU_CTRL_DISABLE \
    _IOWR(GPU_IOC_MAGIC, GPU_CTRL_DISABLE, struct gpu_ctrl_data)
#define GPU_CTRL_SET_TARGET_FPS_MARGIN \
    _IOWR(GPU_IOC_MAGIC, GPU_CTRL_SET_TARGET_FPS_MARGIN, struct gpu_ctrl_data)
#define GPU_CTRL_SET_TARGET_FPS_API_WITHOUT_BQID \
    _IOWR(GPU_IOC_MAGIC, GPU_CTRL_SET_TARGET_FPS_API_WITHOUT_BQID, struct gpu_ctrl_data)
#define GPU_CTRL_SET_TARGET_FPS_API_WITH_BQID \
    _IOWR(GPU_IOC_MAGIC, GPU_CTRL_SET_TARGET_FPS_API_WITH_BQID, struct gpu_ctrl_data)


extern atomic_t gpu_ctrl_per_frame_enable;
struct gpu_ctrl_controller *get_instance(void);
int gpu_ctrl_init(void);
void gpu_ctrl_exit(void);
void set_gpu_ctrl(void);
void set_gpu_ctrl_with_instance(struct gpu_ctrl_controller *gpu_ctrl);
void gpu_ctrl_notify_frame_data(struct gameopt_frame_data *data, struct gameopt_frame_data *pre_data);

/* GPU Fence Hook: read the latest gpu_stat frame (called from HAL onGpuFenceData) */
int gpu_ctrl_get_last_gpu_stat(struct gpu_stat_data *out);

#endif  /*__GPU_CTRL_H__*/
