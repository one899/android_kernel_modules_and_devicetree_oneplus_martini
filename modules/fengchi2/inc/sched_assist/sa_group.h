/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2025 Oplus. All rights reserved.
 */

#ifndef _OPLUS_SA_GROUP_H_
#define _OPLUS_SA_GROUP_H_

#ifdef pr_fmt
#undef pr_fmt
#endif

#define pr_fmt(fmt) "sa_group: " fmt

#include <linux/cgroup-defs.h>

#define OPLUS_SG_IDX (3)
#define NR_TG_GRP (40)
#define SHARE_DEFAULT (100)
#define BG_SHARE_DEFAULT (50)
#define MAX_OUTPUT	(1024)
#define EXTRA_SIZE (100)
#define MAX_GUARD_SIZE (MAX_OUTPUT - EXTRA_SIZE)

enum oplus_cgrp {
	ROOTGROUP,
	FOREGROUND,
	BACKGROUND,
	TOP_APP,
	SYSTEM_BG,
	FOREGROUND_WINDOW,
	CAMERA_DAEMON,
	SERVICE_FG,
	NORMAL_FG,
	MEM,
	SSTOP,
	SSFG,
	BG,
	OPLUS_CGRP_DEFAULT,
	OPLUS_CGRP_MAX,
};

struct oplus_sg_info {
	const char *tg_name;
	int id;
	bool dynamic_share;
	unsigned long calc_shares;
};

struct css_tg_map {
	struct list_head map_list;
	struct rcu_head rcu;
	struct oplus_sg_info *sg_info;
};


bool fg_task(struct task_struct *p);
bool bg_task(struct task_struct *p);
bool ta_task(struct task_struct *p);

#endif /* _OPLUS_SA_GROUP_H_ */
