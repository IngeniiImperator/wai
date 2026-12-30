// Client for cactus/bridge/cactus_bridge.py (WMSH opcodes 6, 8, 9, 10) plus SD:/wai/config.ini.
// Runs one job at a time on a worker thread so the UI keeps drawing. Wii (LWP) and Linux (pthread).
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef WIILLAMA_BRIDGE_CLIENT_H
#define WIILLAMA_BRIDGE_CLIENT_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char  ip[40];        // [bridge] ip, "" = bridge disabled
    int   port;          // [bridge] port, default 4310
    int   layers;        // [needle] layers, 10 or 20, default 20 (10 often picks the wrong tool)
    float tau;           // [needle] tau, default 0.75
    int   needle_local;  // [needle] local = off | tools | always  -> 0 | 1 | 2, default 1
} DeckConfig;

void deck_config_defaults(DeckConfig *c);
int  deck_config_load(DeckConfig *c, const char *path);  // 0 = read, -1 = missing (defaults kept); bad values ignored

typedef enum { BR_IDLE = 0, BR_BUSY, BR_DONE, BR_FAILED } BridgeState;
typedef enum { BR_JOB_PING = 0, BR_JOB_ASR, BR_JOB_VLM, BR_JOB_TOOL } BridgeJob;

typedef struct {
    BridgeJob job;
    int   ok;
    char  error[96];      // short user-facing reason when !ok
    char  text[2048];     // transcript, or OCR text
    char  objects[512];   // VLM: comma-separated object names
    char  tool[40];       // TOOL: accepted tool name, "" when abstained
    float confidence;
    int   abstained;
    int   engine_ms;      // time reported by the bridge
    int   rtt_ms;         // whole round trip, including connect
} BridgeResult;

// mem: caller-owned block of at least BRIDGE_MEM_BYTES, 32-byte aligned (MEM2 on Wii).
#define BRIDGE_MEM_BYTES (2u * 65536u + 4096u)
int  bridge_init(const DeckConfig *cfg, void *mem, size_t mem_bytes);  // starts the worker; network comes up lazily
void bridge_shutdown(void);  // bounded: never blocks exit for more than about 3 s

// Each returns 0 when queued, -1 when busy or disabled. Buffers must stay valid until the job leaves BR_BUSY.
int bridge_ping(void);
int bridge_asr(const void *pcm, size_t bytes, int rate, int channels, int big_endian);
int bridge_vlm(const void *image, size_t bytes, int fmt, int width, int height, int mode);
int bridge_tool(const char *prompt, const char *schema_json, float tau);  // tau < 0 = the configured one

BridgeState bridge_poll(BridgeResult *out);  // DONE / FAILED are returned once, then the state is IDLE
void bridge_cancel(void);                    // drop the connection; the job then ends as BR_FAILED
int  bridge_online(void);                    // last job reached the bridge
int  bridge_rtt_ms(void);                    // last ping, or -1
int  bridge_nic_mode(void);                  // WMSH_NIC_*, or -1 before the network is up

#endif
