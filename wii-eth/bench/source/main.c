// Hardware Gate A Microbenchmark Responder (wii-eth-bench.dol)
// Measures MEM2-to-MEM2 WMSH_OP_PING RTT and 512 B..64 KB TCP_NODELAY & seq-UDP
// throughput over AX88772/A1277 wired Ethernet (libwiieth) vs stock Wii Wi-Fi (netx).
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include <network.h>
#include <wiieth_netx.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ogc/mutex.h>

#define BENCH_TCP_PORT 4311
#define BENCH_UDP_PORT 4312
#define WMSH_MAGIC     0x574D5348U
#define WMSH_OP_HELLO  1U
#define WMSH_OP_PING   6U
#define WMSH_FLAG_ERR  0x8000U
#define WMSH_MAX_PAYLOAD 65536U
// IOS Wi-Fi sockets desync when a single send or recv asks for more than 4096 B.
#define WII_SOCK_CHUNK 1400U

static void *g_xfb = NULL;
static GXRModeObj *g_rmode = NULL;
static volatile int g_want_exit = 0, g_want_poweroff = 0;
static mutex_t g_log_lock = LWP_MUTEX_NULL;

static void bench_log(const char *fmt, ...) {
    va_list ap;
    if (g_log_lock != LWP_MUTEX_NULL) LWP_MutexLock(g_log_lock);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    if (g_log_lock != LWP_MUTEX_NULL) LWP_MutexUnlock(g_log_lock);
}

static void on_reset(u32 irq, void *ctx) { (void)irq; (void)ctx; g_want_exit = 1; }
static void on_power(void) { g_want_poweroff = 1; g_want_exit = 1; }
static void on_wpad_power(s32 chan) { (void)chan; g_want_poweroff = 1; g_want_exit = 1; }

static int have_loader_stub(void) {
    return *(volatile u32 *)0x80001804 == 0x53545542U && *(volatile u32 *)0x80001808 == 0x48415858U;
}

static int quit_pressed(void) {
    WPAD_ScanPads();
    PAD_ScanPads();
    return g_want_exit || (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START);
}

static void log_line(const char *line) {
    bench_log("  %s\n", line);
}

static uint32_t rd_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint16_t rd_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void wr_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void wr_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void *alloc_mem2_aligned32(size_t bytes) {
    uintptr_t lo = ((uintptr_t)SYS_GetArena2Lo() + 31U) & ~(uintptr_t)31U;
    uintptr_t hi = (uintptr_t)SYS_GetArena2Hi();
    size_t aligned = (bytes + 31U) & ~(size_t)31U;
    if (lo + aligned > hi) return NULL;
    SYS_SetArena2Lo((void *)(lo + aligned));
    memset((void *)lo, 0, aligned);
    return (void *)lo;
}

static int recv_exact(s32 s, uint8_t *buf, size_t len) {
    size_t got = 0;
    u64 t0 = gettime();
    while (got < len && !g_want_exit) {
        size_t chunk = (len - got) > WII_SOCK_CHUNK ? WII_SOCK_CHUNK : (len - got);
        s32 r = net_recv(s, buf + got, (s32)chunk, 0);
        if (r == -EAGAIN || r == -EWOULDBLOCK) {
            if (ticks_to_millisecs(diff_ticks(t0, gettime())) > 5000U) return -1;
            usleep(200);
            continue;
        }
        if (r <= 0) return -1;
        got += (size_t)r;
        t0 = gettime();
    }
    return (got == len) ? 0 : -1;
}

static int send_exact(s32 s, const uint8_t *buf, size_t len) {
    size_t sent = 0;
    u64 t0 = gettime();
    while (sent < len && !g_want_exit) {
        size_t chunk = (len - sent) > WII_SOCK_CHUNK ? WII_SOCK_CHUNK : (len - sent);
        s32 r = net_send(s, buf + sent, (s32)chunk, 0);
        if (r == -EAGAIN || r == -EWOULDBLOCK) {
            if (ticks_to_millisecs(diff_ticks(t0, gettime())) > 5000U) return -1;
            usleep(200);
            continue;
        }
        if (r <= 0) return -1;
        sent += (size_t)r;
        t0 = gettime();
    }
    return (sent == len) ? 0 : -1;
}

typedef struct {
    uint8_t *tcp_buf;
    uint8_t *udp_buf;
    volatile uint32_t tcp_frames;
    volatile uint32_t udp_frames;
    volatile uint64_t tcp_bytes;
    volatile uint64_t udp_bytes;
} BenchCtx;

static BenchCtx g_ctx;

static void *tcp_bench_thread(void *arg) {
    (void)arg;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(BENCH_TCP_PORT);
    sa.sin_addr.s_addr = INADDR_ANY;

    s32 ls = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (ls < 0) {
        bench_log("TCP socket error: %d\n", (int)ls);
        return NULL;
    }
    (void)netx_set_reuseaddr(ls, 1);
    if (net_bind(ls, (struct sockaddr *)&sa, sizeof(sa)) < 0 || net_listen(ls, 4) < 0) {
        bench_log("TCP bind/listen error\n");
        net_close(ls);
        return NULL;
    }
    net_fcntl(ls, F_SETFL, NETX_O_NONBLOCK);
    bench_log("TCP_NODELAY responder listening on port %d (MEM2 buf=%p)\n", BENCH_TCP_PORT, (void *)g_ctx.tcp_buf);

    while (!g_want_exit) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof(peer);
        s32 c = net_accept(ls, (struct sockaddr *)&peer, &plen);
        if (c < 0) {
            usleep(5000);
            continue;
        }
        (void)netx_set_nodelay(c, 1);
        net_fcntl(c, F_SETFL, NETX_O_NONBLOCK);
        for (;;) {
            uint8_t hdr[20];
            if (recv_exact(c, hdr, 20) < 0) break;
            uint32_t magic = rd_be32(hdr + 0);
            uint16_t op = rd_be16(hdr + 4);
            uint16_t flags = rd_be16(hdr + 6);
            uint32_t req_id = rd_be32(hdr + 8);
            uint32_t seq_pos = rd_be32(hdr + 12);
            uint32_t plen_bytes = rd_be32(hdr + 16);
            if (magic != WMSH_MAGIC || plen_bytes > WMSH_MAX_PAYLOAD) {
                wr_be16(hdr + 6, (uint16_t)(flags | WMSH_FLAG_ERR));
                wr_be32(hdr + 16, 0U);
                (void)send_exact(c, hdr, 20);
                break;
            }
            if (plen_bytes > 0U && recv_exact(c, g_ctx.tcp_buf + 20, plen_bytes) < 0) break;

            if (op == WMSH_OP_HELLO) {
                uint8_t resp[36];
                memset(resp, 0, sizeof(resp));
                wr_be32(resp + 0, WMSH_MAGIC);
                wr_be16(resp + 4, WMSH_OP_HELLO);
                wr_be16(resp + 6, 0U);
                wr_be32(resp + 8, req_id);
                wr_be32(resp + 12, seq_pos);
                wr_be32(resp + 16, 16U);
                wr_be32(resp + 20, 1U);
                wr_be32(resp + 24, netx_wired ? 2U : 1U);
                wr_be32(resp + 28, net_gethostip());
                wr_be32(resp + 32, (uint32_t)((uintptr_t)SYS_GetArena2Hi() - (uintptr_t)SYS_GetArena2Lo()));
                if (send_exact(c, resp, 36) < 0) break;
            } else if (op == WMSH_OP_PING) {
                memcpy(g_ctx.tcp_buf, hdr, 20);
                if (send_exact(c, g_ctx.tcp_buf, 20U + plen_bytes) < 0) break;
                g_ctx.tcp_frames++;
                g_ctx.tcp_bytes += 20U + plen_bytes;
            } else {
                wr_be16(hdr + 6, (uint16_t)(flags | WMSH_FLAG_ERR));
                wr_be32(hdr + 16, 0U);
                if (send_exact(c, hdr, 20) < 0) break;
            }
        }
        net_close(c);
    }
    net_close(ls);
    return NULL;
}

static void *udp_bench_thread(void *arg) {
    (void)arg;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(BENCH_UDP_PORT);
    sa.sin_addr.s_addr = INADDR_ANY;

    s32 us = net_socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (us < 0) {
        bench_log("UDP socket error: %d\n", (int)us);
        return NULL;
    }
    if (net_bind(us, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        bench_log("UDP bind error\n");
        net_close(us);
        return NULL;
    }
    net_fcntl(us, F_SETFL, NETX_O_NONBLOCK);
    bench_log("seq-UDP responder listening on port %d (MEM2 buf=%p)\n", BENCH_UDP_PORT, (void *)g_ctx.udp_buf);

    while (!g_want_exit) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof(peer);
        s32 n = net_recvfrom(us, g_ctx.udp_buf, 20 + 65536, 0, (struct sockaddr *)&peer, &plen);
        if (n == -EAGAIN || n == -EWOULDBLOCK) {
            usleep(200);
            continue;
        }
        if (n < 20) continue;
        uint32_t magic = rd_be32(g_ctx.udp_buf + 0);
        uint32_t pay = rd_be32(g_ctx.udp_buf + 16);
        uint32_t max_udp_pay = netx_wired ? 65500U : 32700U;
        if (magic != WMSH_MAGIC || pay > max_udp_pay || (uint32_t)n != 20U + pay) continue;
        s32 sr = net_sendto(us, g_ctx.udp_buf, n, 0, (struct sockaddr *)&peer, plen);
        if (sr == n) {
            g_ctx.udp_frames++;
            g_ctx.udp_bytes += (uint64_t)n;
        }
    }
    net_close(us);
    return NULL;
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    VIDEO_Init();
    WPAD_Init();
    PAD_Init();
    SYS_SetResetCallback(on_reset);
    SYS_SetPowerCallback(on_power);
    WPAD_SetPowerButtonCallback(on_wpad_power);

    g_rmode = VIDEO_GetPreferredMode(NULL);
    g_xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(g_rmode));
    console_init(g_xfb, 20, 20, g_rmode->fbWidth, g_rmode->xfbHeight, g_rmode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(g_rmode);
    VIDEO_SetNextFramebuffer(g_xfb);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (g_rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
    LWP_MutexInit(&g_log_lock, false);
    bench_log("\x1b[2;0H");

    bench_log("=== wii-eth Gate A Microbenchmark Responder ===\n");
    bench_log("IOS%d | MEM2 arena lo=%p hi=%p\n", IOS_GetVersion(), SYS_GetArena2Lo(), SYS_GetArena2Hi());

    g_ctx.tcp_buf = (uint8_t *)alloc_mem2_aligned32(20U + WMSH_MAX_PAYLOAD + 64U);
    g_ctx.udp_buf = (uint8_t *)alloc_mem2_aligned32(20U + WMSH_MAX_PAYLOAD + 64U);
    if (!g_ctx.tcp_buf || !g_ctx.udp_buf) {
        bench_log("ERROR: failed to allocate MEM2 buffers\n");
        while (!quit_pressed()) VIDEO_WaitVSync();
        if (have_loader_stub()) exit(0);
        return 1;
    }

    wiieth_set_log(log_line);
    wiieth_set_hostname("wii-eth-bench");
    bench_log("Initializing netx (AX88772/A1277 wired first, Wi-Fi fallback)...\n");
    s32 nr = netx_init(15000);
    if (nr < 0) {
        bench_log("ERROR: netx_init failed (%d)\n", (int)nr);
        while (!quit_pressed()) VIDEO_WaitVSync();
        wiieth_stop(200);
        if (have_loader_stub()) exit(0);
        return 1;
    }

    u32 ip = net_gethostip();
    bench_log("Network UP (%s): %u.%u.%u.%u\n",
           netx_wired ? "AX88772 wired" : "Wi-Fi IOS",
           (ip >> 24) & 255U, (ip >> 16) & 255U, (ip >> 8) & 255U, ip & 255U);
    if (netx_wired) {
        char st[256];
        wiieth_status(st, sizeof(st));
        bench_log("wiieth: %s\n", st);
    }

    lwp_t t_tcp = LWP_THREAD_NULL, t_udp = LWP_THREAD_NULL;
    LWP_CreateThread(&t_tcp, tcp_bench_thread, NULL, NULL, 64 * 1024, 55);
    LWP_CreateThread(&t_udp, udp_bench_thread, NULL, NULL, 64 * 1024, 55);

    bench_log("Press HOME (Wii Remote) or START (GC pad) to exit.\n");
    uint32_t ticks = 0;
    while (!quit_pressed()) {
        VIDEO_WaitVSync();
        if ((++ticks % 120U) == 0U) {
            bench_log("stats: tcp=%u (%llu B) udp=%u (%llu B)\n",
                   (unsigned)g_ctx.tcp_frames, (unsigned long long)g_ctx.tcp_bytes,
                   (unsigned)g_ctx.udp_frames, (unsigned long long)g_ctx.udp_bytes);
        }
    }

    g_want_exit = 1;
    if (t_tcp != LWP_THREAD_NULL) LWP_JoinThread(t_tcp, NULL);
    if (t_udp != LWP_THREAD_NULL) LWP_JoinThread(t_udp, NULL);
    wiieth_stop(200);
    if (!netx_wired) net_deinit();
    if (g_want_poweroff) SYS_ResetSystem(SYS_POWEROFF, 0, 0);
    if (have_loader_stub()) exit(0);
    return 0;
}
