/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2022 Oplus. All rights reserved.
 */

#ifndef __CPU_CYCLE_QCOM_H__
#define __CPU_CYCLE_QCOM_H__

#include <linux/types.h>

#ifdef UTIL_CYCLE_CAL
u64 game_opt_get_gclk_cycle_counter(int cpu);
int cpu_cycle_init(void);
void cpu_cycle_exit(void);
#else
static inline u64 game_opt_get_gclk_cycle_counter(int cpu)
{
	return 0;
}

static inline int cpu_cycle_init(void)
{
	return 0;
}

static inline void cpu_cycle_exit(void)
{
}
#endif

#endif /* __CPU_CYCLE_QCOM_H__ */
