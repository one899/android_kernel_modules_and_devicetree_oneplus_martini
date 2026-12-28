/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2026 Oplus. All rights reserved.
 */

#ifndef _OPLUS_LOCKING_DEBUG_H_
#define _OPLUS_LOCKING_DEBUG_H_

#include <linux/types.h>
#include <linux/percpu.h>

enum lk_debug_event_item {
	LK_HIT_MMAP_LOCKED_DIRECT_RECLAIM = 0,
	NR_MAX_LK_DEBUG_EVENT_ITEM,
};

#ifdef CONFIG_OPLUS_LOCKING_DEBUG
struct lk_debug_event_state {
	unsigned long event[NR_MAX_LK_DEBUG_EVENT_ITEM];
};

DECLARE_PER_CPU(struct lk_debug_event_state, lk_debug_event_states);

static inline void count_lk_debug_event(enum lk_debug_event_item item)
{
	if (item >= NR_MAX_LK_DEBUG_EVENT_ITEM)
		return;

	this_cpu_inc(lk_debug_event_states.event[item]);
}
#else
static inline void count_lk_debug_event(enum lk_debug_event_item item) {}
#endif

#endif /* _OPLUS_LOCKING_DEBUG_H_ */
