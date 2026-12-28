/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2025 Oplus. All rights reserved.
 */

#ifndef _SA_HMBIRD_H_
#define _SA_HMBIRD_H_
#include <kernel/sched/sched.h>
#include "sa_common.h"

#if IS_ENABLED(CONFIG_HMBIRD_SCHED_BPF)
#define SCX_PREFER_PRI_MASK (BIT(50) | BIT(51))
static inline bool is_key_task_scx(struct task_struct *task)
{
	struct oplus_task_struct *ots;

	ots = get_oplus_task_struct(task);
	if (IS_ERR_OR_NULL(ots))
		return false;

	return !!(READ_ONCE(ots->scx.sched_prop) & SCX_PREFER_PRI_MASK);
}
#else
static inline bool is_key_task_scx(struct task_struct *task)
{
	return false;
}
#endif

#endif /* _SA_HMBIRD_H_ */
