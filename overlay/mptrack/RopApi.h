#pragma once

#include "ModuleApi.h"

// 仅扩展初始化参数。原有拖放、菜单事件的临时上下文不参与 ROP。
#define ROP_HOST_VERSION 1u
#define ROP_OK 0
#define ROP_NO_DOCUMENT 1
#define ROP_INVALID_RANGE 2

typedef struct RopSongV1
{
	uint32_t channels, pattern_slots, orders, instruments, samples;
} RopSongV1;

typedef struct RopCellV1
{
	uint8_t note, instr, volcmd, vol, command, param;
} RopCellV1;

// 只允许在宿主界面线程、初始化成功至关闭期间使用。所有输出由调用方持有。
typedef struct RopHostV1
{
	uint32_t size, version;
	int32_t (*get_song)(RopSongV1 *song);
	int32_t (*read_pattern)(uint32_t pattern, uint32_t row, uint32_t channel,
		uint32_t count, RopCellV1 *cells, uint32_t *pattern_rows);
} RopHostV1;

typedef struct MptModInitHost
{
	MptModHostV1 base;
	const RopHostV1 *rop;
} MptModInitHost;
