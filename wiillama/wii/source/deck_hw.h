// Wii-only services for NC-Deck v2.5: Needle v1 resident in MEM1, memory telemetry, and USB microphone.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef WIILLAMA_DECK_HW_H
#define WIILLAMA_DECK_HW_H
#include <stddef.h>
#include <stdint.h>

// ---- Needle v1 (WNL1 int4), loaded once at boot before any chat model, never unloaded.
// Weights and scratch go to MEM1. Encoder and KV caches go to MEM2 through mem2_alloc.
typedef void (*NrtProgressFn)(float frac);
int  nrt_load(const char *path, void *(*mem2_alloc)(size_t), NrtProgressFn progress);  // 0 / -1, see nrt_error
int  nrt_ready(void);
const char *nrt_error(void);
size_t nrt_mem1_bytes(void);
size_t nrt_mem2_bytes(void);
int    nrt_spillovers(void);  // must be 0 for a valid co-resident boot
// Run tool selection for msg against schema_json. poll is called between encoder layers and tokens; nonzero
// aborts. Stops as soon as the first tool name is complete. Returns 0, 1 = aborted, -1 = error.
int nrt_select(const char *msg, const char *schema_json, int (*poll)(void *ud), void *ud,
               char *text, size_t text_cap, float *confidence);
#ifdef DECK_SELFTEST
int nrt_parity(void);  // golden prompts whose tokens match the recorded Wii int4 run, out of 10
#endif

// ---- telemetry
typedef struct {
    size_t mem1_free, mem2_free, heap_used;
    int    temp_c;  // Broadway die temperature, or -1 when this CPU has no usable sensor. Never estimated.
} HwStatus;
void hw_status(HwStatus *s);

// ---- USB Audio Class 1 microphone (IOS58). s16 big-endian mono at 16 kHz after conversion.
typedef enum { MIC_NONE = 0, MIC_READY, MIC_RECORDING, MIC_ERROR } MicState;
#define MIC_RATE 16000
#define MIC_MAX_BYTES 160000u  // 5 s
int      mic_init(void *(*mem2_alloc)(size_t));  // allocates its ring once; 0 / -1
MicState mic_poll(void);                         // hotplug scan at most once per second; call every frame
int      mic_start(void);
size_t   mic_stop(const int16_t **pcm);          // bytes captured; pcm valid until the next mic_start
size_t   mic_bytes(void);                        // progress while recording
int      mic_level(void);                        // recent peak, 0..100, for the HUD meter
const char *mic_error(void);
void     mic_shutdown(void);

#endif
