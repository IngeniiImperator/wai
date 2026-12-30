// Memory telemetry from the real arenas and heap. See deck_hw.h for the contract.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#include "deck_hw.h"
#include <malloc.h>
#include <unistd.h>
#include <gccore.h>

void hw_status(HwStatus *s) {
    struct mallinfo mi = mallinfo();
    u32 lo1 = (u32)SYS_GetArena1Lo(), hi1 = (u32)SYS_GetArena1Hi();
    u32 lo2 = (u32)SYS_GetArena2Lo(), hi2 = (u32)SYS_GetArena2Hi();
    uintptr_t brk = (uintptr_t)sbrk(0);
    if (brk >= 0x80000000u && brk < 0x81800000u && (u32)brk > lo1) lo1 = (u32)brk;

    // needle_rt.c keeps malloc in MEM1, so freed heap blocks are free MEM1 as well.
    s->mem1_free = (hi1 > lo1 ? hi1 - lo1 : 0) + (size_t)mi.fordblks;
    s->mem2_free = hi2 > lo2 ? hi2 - lo2 : 0;
    s->heap_used = (size_t)mi.uordblks;

    // No reading exists that we can stand behind. The 750 family's thermal unit (THRM1..3) needs per-chip
    // calibration, libogc has no API for it on Wii, and libogc2's SYS_GetCoreTemperature is GameCube-only and
    // rejects Broadway's processor version (0x00087102) outright. Raw THRM values would be a made-up number.
    s->temp_c = -1;
}
