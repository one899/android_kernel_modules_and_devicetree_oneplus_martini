/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2018-2021 Oplus. All rights reserved.
 */
#ifndef _OSVELTE_MEMSTAT_H
#define _OSVELTE_MEMSTAT_H

#define PAGES(size) ((size) >> PAGE_SHIFT)
#define K(x) ((x) << (PAGE_SHIFT - 10))

extern inline int is_dma_buf_file(struct file *file);
struct task_struct *find_lock_task_mm_dup(struct task_struct *p);

#endif /* _OSVELTE_MEMSTAT_H */
