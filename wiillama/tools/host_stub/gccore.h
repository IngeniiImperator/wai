// Host stub. Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
// Just enough libogc for tools/deck_app_test.c to compile deck_app.c on Linux.
#ifndef HOST_STUB_GCCORE_H
#define HOST_STUB_GCCORE_H
#include <stdint.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int32_t s32;
void VIDEO_WaitVSync(void);
#endif
