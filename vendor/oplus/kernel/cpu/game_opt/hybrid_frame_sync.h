// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2025 Oplus. All rights reserved.
 */

#ifndef __HYBRID_FRAME_SYNC_H__
#define __HYBRID_FRAME_SYNC_H__

#include <linux/types.h>

enum hybrid_frame_sync_id
{
	FRAME_HYBRID_FIRST_ID,
	FRAME_HYBRID_WR,
	FRAME_HYBRID_RD,
	FRAME_HYBRID_WAKE,
	FRAME_HYBRID_MAX_ID,
};

enum hybrid_frame_mode
{
	HYBRID_FRAME_NONE,
	HYBRID_FRAME_PRODUCE,
	HYBRID_FRAME_CONSUME,
	HYBRID_FRAME_SCHED_FRAME,
	HYBRID_FRAME_VSYNC_APP,
	HYBRID_FRAME_RENDER_PASS,
	HYBRID_FRAME_QUEUE_BUFFER,
	HYBRID_FRAME_COLORX_DEQUEUE,
	HYBRID_FRAME_COLORX_QUEUE,
	HYBRID_FRAME_COLORX_REAL_RENDER,
	HYBRID_FRAME_COLORX_FAKE_RENDER,
	HYBRID_FRAME_COLORX_IMPORTANT_THREAD,
	HYBRID_FRAME_COLORX_FRAME_SMOOTH,
	HYBRID_FRAME_INSERT_QUEUE,
	HYBRID_FRAME_INSERT_THREAD,
	HYBRID_FRAME_INSERT_ENABLE,
	HYBRID_FRAME_INSERT_INFERENCE_THREAD,
	HYBRID_FRAME_END,
};

struct hybrid_frame_data
{
	s32 mode;
	s32 end;
	union {
		s32 reserved[62];

		struct {
			s32 buffer_num;
			s64 produce_time;
		} produce_data;

		struct {
			s64 consume_time;
		} consume_data;

		struct {
			s32 buffer_num;
			s64 produce_time;
			s64 consume_time;
			s32 ds_status;
		} sched_frame_data;

		struct {
			s64 render_time;
			s64 composite_time;
		} vsync_data;

		struct {
			s32 total_rp;
			s32 current_rp;
			s64 time;
		} rp_data;

		struct {
			s64 queue_beg_time;
			s64 queue_end_time;
		} queue_buffer_data;

		struct {
			s64 dequeue_time;
		} colorx_dequeue_data;

		struct {
			s64 queue_time;
		} colorx_queue_data;

		struct {
			s32 game_pid;
			s32 tid;
		} colorx_render_data;

		struct {
			s32 tid;
			char name[16];
		} colorx_thread_data;

		struct {
			s32 enable;
		} colorx_frame_smooth_data;

		struct {
			s64 queue_time;
		} frame_insert_queue_data;

		struct {
			s32 game_pid;
			s32 tid;
		} frame_insert_thread_data;

		struct {
			s32 enable;
		} colorx_frame_insert_enable_data;

		struct {
			s32 tid;
		} frame_insert_inference_thread_data;
	};
};

#define HYBRID_FRAME_SYNC_MAGIC 0xE1
#define CMD_ID_FRAME_HYBRID_WR \
	_IOWR(HYBRID_FRAME_SYNC_MAGIC, FRAME_HYBRID_WR, struct hybrid_frame_data)
#define CMD_ID_FRAME_HYBRID_RD \
	_IOWR(HYBRID_FRAME_SYNC_MAGIC, FRAME_HYBRID_RD, struct hybrid_frame_data)
#define CMD_ID_FRAME_HYBRID_WAKE \
	_IOWR(HYBRID_FRAME_SYNC_MAGIC, FRAME_HYBRID_WAKE, struct hybrid_frame_data)

int hybrid_frame_sync_init(void);
void hybrid_frame_sync_exit(void);

#endif /* __HYBRID_FRAME_SYNC_H__ */
