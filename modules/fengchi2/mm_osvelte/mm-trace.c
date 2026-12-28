// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2018-2026 Oplus. All rights reserved.
 */
#include <linux/types.h>
#include <linux/swap.h>
#include <trace/hooks/vmscan.h>
#include <trace/hooks/sched.h>
#include <trace/hooks/mm.h>
#include <trace/events/task.h>

#include "linux/sa_common.h"
#include "sys-memstat.h"
#include "common.h"
#define SA_TRACING_MARK_WRITE
#include "mm-trace.h"
#include "memstat.h"
#include "mm-utils.h"

static struct osvelte_reclaim_stat kwapd_reclaim_stat;

static unsigned long kswapd_dump_meminfo_jiffies;
static struct tracepoint *tracepoint_mm_vmscan_lru_shrink_inactive_dup;
static struct tracepoint *tracepoint_mm_vmscan_wakeup_kswap_dup;

noinline int tracing_mark_write(const char *buf)
{
	trace_puts(buf);
	return 0;
}

static void osvelte_vh_vmscan_wakeup_kswapd(void *data, int nid, int zid, int order, gfp_t gfp_flags)
{
	if (order < 2)
		return;
	mm_trace_fmt_instant_body("%d:%d@%d", OMTE_KWAPD_WAKEUP_HIGH_ORDER, nid, zid, order);
}

static void osvelte_vh_vmscan_lru_shrink_inactive(void *data, int nid,
						  unsigned long nr_scanned,
						  unsigned long nr_reclaimed,
						  struct reclaim_stat *stat,
						  int priority, int file)
{
	struct osvelte_reclaim_stat *rc;
	int index;

	if (!current_is_kswapd() || current->comm[2] != 'w')
		return;

	rc = &kwapd_reclaim_stat;
	index = file ? 1 : 0;
	rc->pgscan[index] += nr_scanned;
	rc->pgsteal[index] += nr_reclaimed;
}

static void dump_kwapd_reclaim_stat(void)
{
	struct osvelte_reclaim_stat *rc = &kwapd_reclaim_stat;

	mm_trace_fmt_int64(rc->pgscan[0], "%d:A1_pgscan_anon", OMTE_KWAPD_RECLAIM);
	mm_trace_fmt_int64(rc->pgsteal[0], "%d:A2_pgsteal_anon", OMTE_KWAPD_RECLAIM);
	mm_trace_fmt_int64(rc->pgscan[1], "%d:B1_pgscan_file", OMTE_KWAPD_RECLAIM);
	mm_trace_fmt_int64(rc->pgsteal[1], "%d:B2_pgsteal_file", OMTE_KWAPD_RECLAIM);
}

static void osvelte_vh_vmscan_kswapd_done(void *data, int node_id, unsigned int highest_zoneidx, unsigned int alloc_order, unsigned int reclaim_order)
{
	mm_trace_fmt_instant_body("%d:%d@%d", OMTE_KWAPD_RECLAIM, highest_zoneidx, alloc_order);
	dump_kwapd_reclaim_stat();
}

static void osvelte_vh_tune_swappiness(void *data, int *swappiness)
{
	struct sysinfo si;

	si_swapinfo(&si);
	mm_trace_int64(OMTE_COMMON_STRING"AA_available", K(si_mem_available()));
	mm_trace_int64(OMTE_COMMON_STRING"AB_free", K(sys_freeram()));
	mm_trace_int64(OMTE_COMMON_STRING"AC_active_file", K(sys_active_file()));
	mm_trace_int64(OMTE_COMMON_STRING"AC_inactive_file", K(sys_inactive_file()));
	mm_trace_int64(OMTE_COMMON_STRING"AD_active_anon", K(sys_active_anon()));
	mm_trace_int64(OMTE_COMMON_STRING"AD_inactive_anon", K(sys_inactive_anon()));
	mm_trace_int64(OMTE_COMMON_STRING"AD_swap_used", K(si.totalswap - si.freeswap));
	mm_trace_int64(OMTE_COMMON_STRING"AE1_dmabuf_pool", K(read_mtrack_mem_usage(MTRACK_DMABUF, MTRACK_DMABUF_POOL)));
	mm_trace_int64(OMTE_COMMON_STRING"AE2_dmabuf_boost_pool", K(read_mtrack_mem_usage(MTRACK_DMABUF, MTRACK_DMABUF_BOOST_POOL)));
	mm_trace_int64(OMTE_COMMON_STRING"AE3_dmabuf", K(read_mtrack_mem_usage(MTRACK_DMABUF, MTRACK_DMABUF_SYSTEM_HEAP)));
	mm_trace_int64(OMTE_COMMON_STRING"AF1_ezr_free", K(read_mtrack_mem_usage(MTRACK_ERM, MTRACK_ERM_FREE)));
	mm_trace_int64(OMTE_COMMON_STRING"AF2_ezr", K(read_mtrack_mem_usage(MTRACK_ERM, MTRACK_ERM_LRU)));
	mm_trace_int64(OMTE_COMMON_STRING"AG_gpu_total", K(read_mtrack_mem_usage(MTRACK_GPU, MTRACK_GPU_TOTAL)));
	mm_trace_int64(OMTE_COMMON_STRING"AH_uxpool", K(read_mtrack_mem_usage(MTRACK_UXMEM_POOL, MTRACK_UXMEM_POOL_TOTAL)));
	dump_kwapd_reclaim_stat();

	kswapd_dump_meminfo_jiffies = jiffies;
}

int mm_trace_init(struct proc_dir_entry *unused)
{
	/* if failed, not fatal error */
	tracepoint_mm_vmscan_lru_shrink_inactive_dup = osvelte_kallsyms_lookup_name("__tracepoint_mm_vmscan_lru_shrink_inactive");
	if (tracepoint_mm_vmscan_lru_shrink_inactive_dup)
		tracepoint_probe_register(tracepoint_mm_vmscan_lru_shrink_inactive_dup, osvelte_vh_vmscan_lru_shrink_inactive, NULL);
	tracepoint_mm_vmscan_wakeup_kswap_dup = osvelte_kallsyms_lookup_name("__tracepoint_mm_vmscan_wakeup_kswapd");
	if (tracepoint_mm_vmscan_wakeup_kswap_dup)
		tracepoint_probe_register(tracepoint_mm_vmscan_wakeup_kswap_dup, osvelte_vh_vmscan_wakeup_kswapd, NULL);

	register_trace_android_vh_vmscan_kswapd_done(osvelte_vh_vmscan_kswapd_done, NULL);
	register_trace_android_vh_tune_swappiness(osvelte_vh_tune_swappiness, NULL);
	return 0;
}

int mm_trace_exit(void)
{
	return 0;
}
