// Dual-target WMSH Mesh Worker (wii-mesh-worker.dol on Wii, wii-mesh-worker-host on Linux).
// Supports 4-stage Linux POSIX loopback --selftest, standalone --worker daemon, and Wii netx worker.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef __wii__
#define _POSIX_C_SOURCE 200809L
#endif

#include "mesh_net.h"
#include "mesh_proto.h"
#include "mesh_worker.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __wii__
#include <fat.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiieth.h>
#include <wiiuse/wpad.h>
#else
#include <arpa/inet.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#endif

#ifdef __wii__
static void *g_xfb = NULL;
static GXRModeObj *g_rmode = NULL;
static volatile int g_stop = 0, g_poweroff = 0;

static void on_reset(u32 irq, void *ctx) { (void)irq; (void)ctx; g_stop = 1; }
static void on_power(void) { g_poweroff = 1; g_stop = 1; }
static void on_wpad_power(s32 chan) { (void)chan; g_poweroff = 1; g_stop = 1; }

static int have_loader_stub(void) {
    return *(volatile u32 *)0x80001804 == 0x53545542U && *(volatile u32 *)0x80001808 == 0x48415858U;
}

static void wii_log_line(const char *line) {
    printf("  %s\n", line);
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

int main(int argc, char **argv) {
    int allow_shutdown = 0;
    for (int i = 0; i < argc; i++) {
        if (argv && argv[i] && strcmp(argv[i], "--allow-shutdown") == 0) allow_shutdown = 1;
    }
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
    printf("\x1b[2;0H");

    printf("=== wii-mesh-worker (WMSH 0x%08X) ===\n", WMSH_MAGIC);
    int fat_ok = fatInitDefault() ? 1 : 0;
    printf("Storage: %s | IOS%d\n", fat_ok ? "sd:/ mounted" : "embedded-only", IOS_GetVersion());

    uint8_t *rx_buf = (uint8_t *)alloc_mem2_aligned32(WMSH_MAX_PAYLOAD + 64U);
    uint8_t *tx_buf = (uint8_t *)alloc_mem2_aligned32(WMSH_MAX_PAYLOAD + 64U);
    if (!rx_buf || !tx_buf) {
        printf("ERROR: MEM2 RPC buffer allocation failed\n");
        while (!g_stop) {
            WPAD_ScanPads();
            PAD_ScanPads();
            if ((WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START)) break;
            VIDEO_WaitVSync();
        }
        if (have_loader_stub()) exit(0);
        return 1;
    }

    static ShardWorker worker;

    wiieth_set_log(wii_log_line);
    wiieth_set_hostname("wii-mesh-worker");
    printf("Initializing netx (AX88772 wired first, Wi-Fi fallback)...\n");
    int nic = mesh_net_init(15000);
    if (nic < 0) {
        printf("ERROR: network init failed\n");
        while (!g_stop) {
            WPAD_ScanPads();
            PAD_ScanPads();
            if ((WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START)) break;
            VIDEO_WaitVSync();
        }
        mesh_net_shutdown();
        if (fat_ok) fatUnmount("sd");
        if (have_loader_stub()) exit(0);
        return 1;
    }

    mesh_worker_init(&worker);
    worker.allow_shutdown = allow_shutdown;

    uint32_t ip = mesh_net_local_ip();
    printf("NIC: %s | IP: %u.%u.%u.%u | MEM2 free: %u KiB\n",
           nic == WMSH_NIC_AX88772 ? "AX88772 wired" : "Wi-Fi IOS",
           (ip >> 24) & 255U, (ip >> 16) & 255U, (ip >> 8) & 255U, ip & 255U,
           (unsigned)(mesh_worker_mem2_free() / 1024U));

    int lfd = mesh_tcp_listen(WMSH_DEFAULT_PORT, 4);
    if (lfd < 0) {
        printf("ERROR: failed to listen on TCP %u\n", (unsigned)WMSH_DEFAULT_PORT);
        mesh_net_shutdown();
        if (fat_ok) fatUnmount("sd");
        if (have_loader_stub()) exit(0);
        return 1;
    }
    (void)mesh_set_nonblock(lfd, 1);
    printf("Listening on TCP %u (press HOME or START to exit)\n", (unsigned)WMSH_DEFAULT_PORT);

    while (!g_stop) {
        WPAD_ScanPads();
        PAD_ScanPads();
        if ((WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START)) {
            g_stop = 1;
            break;
        }
        uint32_t peer_ip = 0;
        int cfd = mesh_tcp_accept(lfd, &peer_ip);
        if (cfd == -2) {
            VIDEO_WaitVSync();
            continue;
        }
        if (cfd < 0) {
            usleep(5000);
            continue;
        }
        printf("Peer connected (%u.%u.%u.%u)\n",
               (peer_ip >> 24) & 255U, (peer_ip >> 16) & 255U, (peer_ip >> 8) & 255U, peer_ip & 255U);
        (void)mesh_set_nonblock(cfd, 1);
        (void)mesh_worker_serve_client_buf(&worker, cfd, &g_stop, rx_buf, tx_buf);
        (void)mesh_set_nonblock(cfd, 0);
        mesh_close(cfd);
        printf("Peer disconnected\n");
    }

    (void)mesh_set_nonblock(lfd, 0);
    mesh_close(lfd);
    if (g_stop) usleep(100000);
    mesh_worker_free(&worker);
    mesh_net_shutdown();
    if (fat_ok) fatUnmount("sd");
    if (g_poweroff) SYS_ResetSystem(SYS_POWEROFF, 0, 0);
    if (have_loader_stub()) exit(0);
    return 0;
}

#else /* ------------------------------------------------------------------ Linux Host */

static volatile int g_host_stop = 0;
static void on_sig(int sig) { (void)sig; g_host_stop = 1; }

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

/* WTK1 tokenizer adapted from wiillama/wii/source/llm.c (MIT) for host parity verification */
typedef struct { char *str; int id; } TokIdx;
typedef struct {
    char **vocab;
    float *scores;
    TokIdx *sorted;
    int vocab_size, n_sorted;
    unsigned max_token_length;
} HostTokenizer;

static int cmp_tok(const void *a, const void *b) {
    return strcmp(((const TokIdx *)a)->str, ((const TokIdx *)b)->str);
}

static void host_tok_free(HostTokenizer *t);

static int host_tok_load(HostTokenizer *t, const char *path) {
    memset(t, 0, sizeof(*t));
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 12) { fclose(f); return -1; }
    rewind(f);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    if (memcmp(buf, "WTK1", 4) != 0) { free(buf); return -1; }
    t->max_token_length = mesh_rd_be32(buf + 4);
    t->vocab_size = (int)mesh_rd_be32(buf + 8);
    if (t->vocab_size <= 0 || t->vocab_size > 500000) { free(buf); return -1; }
    t->vocab = (char **)calloc((size_t)t->vocab_size, sizeof(char *));
    t->scores = (float *)malloc(sizeof(float) * (size_t)t->vocab_size);
    t->sorted = (TokIdx *)malloc(sizeof(TokIdx) * (size_t)t->vocab_size);
    if (!t->vocab || !t->scores || !t->sorted) { free(buf); host_tok_free(t); return -1; }
    const uint8_t *p = buf + 12, *end = buf + sz;
    for (int i = 0; i < t->vocab_size; i++) {
        if (p + 8 > end) { free(buf); host_tok_free(t); return -1; }
        t->scores[i] = mesh_rd_bef32(p);
        int n = (int)mesh_rd_be32(p + 4);
        p += 8;
        if (n < 0 || n > 4096 || p + n > end) { free(buf); host_tok_free(t); return -1; }
        t->vocab[i] = (char *)malloc((size_t)n + 1U);
        if (!t->vocab[i]) { free(buf); host_tok_free(t); return -1; }
        memcpy(t->vocab[i], p, (size_t)n);
        t->vocab[i][n] = '\0';
        p += n;
        if (t->scores[i] > -1e20f) {
            t->sorted[t->n_sorted].str = t->vocab[i];
            t->sorted[t->n_sorted].id = i;
            t->n_sorted++;
        }
    }
    qsort(t->sorted, (size_t)t->n_sorted, sizeof(TokIdx), cmp_tok);
    free(buf);
    return 0;
}

static void host_tok_free(HostTokenizer *t) {
    if (t->vocab) {
        for (int i = 0; i < t->vocab_size; i++) free(t->vocab[i]);
        free(t->vocab);
    }
    free(t->scores);
    free(t->sorted);
    memset(t, 0, sizeof(*t));
}

static int str_lookup(const char *s, HostTokenizer *t) {
    TokIdx key = { (char *)s, 0 };
    TokIdx *r = (TokIdx *)bsearch(&key, t->sorted, (size_t)t->n_sorted, sizeof(TokIdx), cmp_tok);
    return r ? r->id : -1;
}

static void host_tok_encode(HostTokenizer *t, const char *text, int bos, int eos, int *tokens, int *n) {
    size_t bcap = (size_t)t->max_token_length * 2U + 3U;
    char *buf = (char *)malloc(bcap);
    if (!buf) { *n = 0; return; }
    size_t len = 0;
    *n = 0;
    if (bos) tokens[(*n)++] = 1;
    if (text[0] != '\0') {
        int sp = str_lookup(" ", t);
        if (sp >= 0) tokens[(*n)++] = sp;
    }
    for (const char *c = text; *c; c++) {
        if (((unsigned char)*c & 0xC0U) != 0x80U) len = 0;
        buf[len++] = *c;
        buf[len] = '\0';
        if (((unsigned char)*(c + 1) & 0xC0U) == 0x80U && len < 4) continue;
        int id = str_lookup(buf, t);
        if (id != -1) tokens[(*n)++] = id;
        else for (size_t i = 0; i < len; i++) tokens[(*n)++] = (unsigned char)buf[i] + 3;
        len = 0;
    }
    for (;;) {
        float best = -1e10f;
        int best_id = -1, best_idx = -1;
        for (int i = 0; i < *n - 1; i++) {
            snprintf(buf, bcap, "%s%s", t->vocab[tokens[i]], t->vocab[tokens[i + 1]]);
            int id = str_lookup(buf, t);
            if (id != -1 && t->scores[id] > best) {
                best = t->scores[id];
                best_id = id;
                best_idx = i;
            }
        }
        if (best_idx == -1) break;
        tokens[best_idx] = best_id;
        for (int i = best_idx + 1; i < *n - 1; i++) tokens[i] = tokens[i + 1];
        (*n)--;
    }
    if (eos) tokens[(*n)++] = 2;
    free(buf);
}

static uint64_t fnv1a_tokens(const int *toks, int n) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (int i = 0; i < n; i++) {
        uint32_t v = (uint32_t)toks[i];
        for (int b = 0; b < 4; b++) {
            h ^= (uint64_t)((v >> (b * 8)) & 0xFFU);
            h *= 0x100000001b3ULL;
        }
    }
    return h;
}

static int file_exists(const char *p) {
    struct stat st;
    return p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static const char *find_first_existing(const char *const *candidates, int n) {
    for (int i = 0; i < n; i++) {
        if (file_exists(candidates[i])) return candidates[i];
    }
    return NULL;
}

static int run_worker_daemon(uint16_t port) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    uint8_t *rx_buf = (uint8_t *)malloc(WMSH_MAX_PAYLOAD + 64U);
    uint8_t *tx_buf = (uint8_t *)malloc(WMSH_MAX_PAYLOAD + 64U);
    if (!rx_buf || !tx_buf) {
        free(rx_buf);
        free(tx_buf);
        return 1;
    }

    static ShardWorker worker;
    mesh_worker_init(&worker);

    int lfd = mesh_tcp_listen(port, 8);
    if (lfd < 0) {
        free(rx_buf);
        free(tx_buf);
        return 1;
    }

    while (!g_host_stop) {
        struct pollfd pfd;
        pfd.fd = lfd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 50);
        if (pr <= 0) continue;
        uint32_t pip = 0;
        int cfd = mesh_tcp_accept(lfd, &pip);
        if (cfd < 0) continue;
        (void)mesh_set_timeout(cfd, 5000, 5000);
        (void)mesh_worker_serve_client_buf(&worker, cfd, &g_host_stop, rx_buf, tx_buf);
        mesh_close(cfd);
    }

    mesh_close(lfd);
    mesh_worker_free(&worker);
    free(rx_buf);
    free(tx_buf);
    return 0;
}

static int rpc_load_shard(int fd, const char *path, int ls, int le, int has_embed, int has_head) {
    uint16_t plen = (uint16_t)strlen(path);
    uint8_t req[520];
    if (plen == 0U || plen > 511U) return -1;
    mesh_wr_be16(req + 0, (uint16_t)ls);
    mesh_wr_be16(req + 2, (uint16_t)le);
    req[4] = (uint8_t)(has_embed ? 1 : 0);
    req[5] = (uint8_t)(has_head ? 1 : 0);
    mesh_wr_be16(req + 6, plen);
    memcpy(req + 8, path, plen);

    MeshHdr h, r;
    memset(&h, 0, sizeof(h));
    h.magic = WMSH_MAGIC;
    h.op = WMSH_OP_LOAD_SHARD;
    h.payload_len = 8U + (uint32_t)plen;
    uint8_t resp[512];
    if (mesh_rpc_call(fd, &h, req, &r, resp, sizeof(resp)) < 0) return -1;
    if (r.flags & WMSH_FLAG_ERR) return -1;
    return 0;
}

static int rpc_reset_kv(int fd, uint32_t req_id, uint32_t prefix_len) {
    uint8_t body[4];
    mesh_wr_be32(body, prefix_len);
    MeshHdr h, r;
    memset(&h, 0, sizeof(h));
    h.magic = WMSH_MAGIC;
    h.op = WMSH_OP_RESET_KV;
    h.req_id = req_id;
    h.payload_len = 4U;
    uint8_t resp[64];
    if (mesh_rpc_call(fd, &h, body, &r, resp, sizeof(resp)) < 0) return -1;
    return (r.flags & WMSH_FLAG_ERR) ? -1 : 0;
}

typedef struct {
    uint64_t fnv1a64;
    int tokens[128];
    int match_vs_ref;
    uint64_t wire_bytes_total;
    double wire_bytes_per_tok;
    double total_ms;
    double p50_step_ms;
    double p95_step_ms;
} PipelineRunStats;

static int run_4stage_pipeline(const int fds[4], const char *model_path, const char *tok_path,
                               const int splits[4][2], uint16_t act_fmt,
                               const int *ref_tokens, PipelineRunStats *out) {
    memset(out, 0, sizeof(*out));
    for (int s = 0; s < 4; s++) {
        if (rpc_load_shard(fds[s], model_path, splits[s][0], splits[s][1], s == 0, s == 3) < 0) {
            fprintf(stderr, "LOAD_SHARD failed at stage %d for %s\n", s, model_path);
            return -1;
        }
        if (rpc_reset_kv(fds[s], 0U, 0U) < 0) return -1;
    }

    HostTokenizer tok;
    if (host_tok_load(&tok, tok_path) < 0) {
        fprintf(stderr, "Failed to load tokenizer %s\n", tok_path);
        return -1;
    }

    const char *prompt = "Once upon a time in a quiet green valley, a curious little fox found a shiny key near the river.";
    int ptoks[512];
    int np = 0;
    host_tok_encode(&tok, prompt, 1, 0, ptoks, &np);

    uint8_t buf_a[WMSH_MAX_PAYLOAD], buf_b[WMSH_MAX_PAYLOAD];
    uint64_t step_ns[128];
    uint64_t t_all0 = now_ns();

    /* Prefill prompt[0 .. np-2] */
    for (int pos = 0; pos < np - 1; pos++) {
        uint8_t tok_pay[4];
        mesh_wr_be32(tok_pay, (uint32_t)ptoks[pos]);
        const uint8_t *cur_in = tok_pay;
        uint32_t cur_len = 4U;
        for (int s = 0; s < 4; s++) {
            MeshHdr h, r;
            memset(&h, 0, sizeof(h));
            h.magic = WMSH_MAGIC;
            h.op = WMSH_OP_FORWARD_STEP;
            h.flags = act_fmt;
            if (s == 0) h.flags |= WMSH_FLAG_INPUT_TOKEN;
            if (s == 3) h.flags |= WMSH_FLAG_NO_LOGITS;
            h.req_id = 0U;
            h.seq_pos = (uint32_t)pos;
            h.payload_len = cur_len;
            uint8_t *dst = (s & 1) ? buf_a : buf_b;
            if (mesh_rpc_call(fds[s], &h, cur_in, &r, dst, sizeof(buf_a)) < 0 || (r.flags & WMSH_FLAG_ERR)) {
                host_tok_free(&tok);
                return -1;
            }
            cur_in = dst;
            cur_len = r.payload_len;
        }
    }

    /* Decode 128 greedy tokens */
    int cur_tok = ptoks[np - 1];
    int pos = np - 1;
    for (int step = 0; step < 128; step++, pos++) {
        uint64_t ts0 = now_ns();
        uint8_t tok_pay[4];
        mesh_wr_be32(tok_pay, (uint32_t)cur_tok);
        const uint8_t *cur_in = tok_pay;
        uint32_t cur_len = 4U;
        for (int s = 0; s < 4; s++) {
            MeshHdr h, r;
            memset(&h, 0, sizeof(h));
            h.magic = WMSH_MAGIC;
            h.op = WMSH_OP_FORWARD_STEP;
            h.flags = act_fmt;
            if (s == 0) h.flags |= WMSH_FLAG_INPUT_TOKEN;
            h.req_id = 0U;
            h.seq_pos = (uint32_t)pos;
            h.payload_len = cur_len;
            if (s > 0) out->wire_bytes_total += cur_len; /* activation bytes across stage hops */
            uint8_t *dst = (s & 1) ? buf_a : buf_b;
            if (mesh_rpc_call(fds[s], &h, cur_in, &r, dst, sizeof(buf_a)) < 0 || (r.flags & WMSH_FLAG_ERR)) {
                host_tok_free(&tok);
                return -1;
            }
            cur_in = dst;
            cur_len = r.payload_len;
        }
        if (cur_len != 8U) {
            host_tok_free(&tok);
            return -1;
        }
        int next_tok = (int)mesh_rd_be32(cur_in);
        out->tokens[step] = next_tok;
        if (ref_tokens && next_tok == ref_tokens[step]) out->match_vs_ref++;
        cur_tok = next_tok;
        step_ns[step] = now_ns() - ts0;
    }

    out->total_ms = (double)(now_ns() - t_all0) / 1e6;
    qsort(step_ns, 128, sizeof(uint64_t), cmp_u64);
    out->p50_step_ms = 0.5 * ((double)step_ns[63] + (double)step_ns[64]) / 1e6;
    out->p95_step_ms = (double)step_ns[121] / 1e6;
    out->fnv1a64 = fnv1a_tokens(out->tokens, 128);
    out->wire_bytes_per_tok = (double)out->wire_bytes_total / 128.0;

    host_tok_free(&tok);
    return 0;
}

/* Exact wire bytes + roundtrip for the 8-byte multimodal sub-headers */
static int test_multimodal_subheaders(void) {
    static const uint8_t asr_wire[8] = { 0x00, 0x00, 0xBB, 0x80, 0x00, 0x02, 0x00, 0x10 };
    static const uint8_t vlm_wire[8] = { 0x02, 0x80, 0x01, 0xE0, 0x00, 0x01, 0x00, 0x03 };
    uint8_t wire[8];

    const MeshAsrHdr asr_in = { 48000U, 2U, 16U };
    MeshAsrHdr asr_out;
    memset(&asr_out, 0xA5, sizeof(asr_out));
    mesh_asr_hdr_encode(wire, &asr_in);
    if (memcmp(wire, asr_wire, sizeof(wire)) != 0) return -1;
    mesh_asr_hdr_decode(wire, &asr_out);
    if (asr_out.sample_rate_hz != asr_in.sample_rate_hz || asr_out.channels != asr_in.channels ||
        asr_out.bits != asr_in.bits) return -1;

    const MeshVlmHdr vlm_in = { 640U, 480U, WMSH_IMG_PNG, WMSH_VLM_SKETCH };
    MeshVlmHdr vlm_out;
    memset(&vlm_out, 0xA5, sizeof(vlm_out));
    mesh_vlm_hdr_encode(wire, &vlm_in);
    if (memcmp(wire, vlm_wire, sizeof(wire)) != 0) return -1;
    mesh_vlm_hdr_decode(wire, &vlm_out);
    if (vlm_out.width != vlm_in.width || vlm_out.height != vlm_in.height ||
        vlm_out.fmt != vlm_in.fmt || vlm_out.mode != vlm_in.mode) return -1;

    /* All-ones fields must survive without sign extension */
    static const uint8_t ones[8] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    mesh_asr_hdr_decode(ones, &asr_out);
    mesh_asr_hdr_encode(wire, &asr_out);
    if (asr_out.sample_rate_hz != 0xFFFFFFFFU || memcmp(wire, ones, sizeof(wire)) != 0) return -1;
    mesh_vlm_hdr_decode(ones, &vlm_out);
    mesh_vlm_hdr_encode(wire, &vlm_out);
    if (vlm_out.mode != 0xFFFFU || memcmp(wire, ones, sizeof(wire)) != 0) return -1;
    return 0;
}

#define FUZZ_CASES 12

static int run_fuzz_suite(uint16_t port) {
    int passed = 0;

    /* 1. Truncated header (10 bytes) + EOF */
    {
        int s = mesh_tcp_connect("127.0.0.1", port, 2000);
        if (s < 0) return -1;
        uint8_t partial[10] = { 0x57, 0x4D, 0x53, 0x48, 0, 6, 0, 0, 0, 0 };
        (void)mesh_send_all(s, partial, sizeof(partial));
        mesh_close(s);
        passed++;
    }

    /* 2. Bad magic 0xDEADBEEF */
    {
        int s = mesh_tcp_connect("127.0.0.1", port, 2000);
        if (s < 0) return -1;
        MeshHdr h, r;
        memset(&h, 0, sizeof(h));
        h.magic = 0xDEADBEEFU;
        h.op = WMSH_OP_PING;
        uint8_t hbuf[20], rbuf[20];
        mesh_hdr_encode(hbuf, &h);
        (void)mesh_send_all(s, hbuf, 20);
        if (mesh_recv_exact(s, rbuf, 20) == 0) {
            mesh_hdr_decode(rbuf, &r);
            if (!(r.flags & WMSH_FLAG_ERR)) { mesh_close(s); return -1; }
        }
        mesh_close(s);
        passed++;
    }

    /* 3. Oversize payload_len = 0xFFFFFFFF */
    {
        int s = mesh_tcp_connect("127.0.0.1", port, 2000);
        if (s < 0) return -1;
        MeshHdr h, r;
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_PING;
        h.payload_len = 0xFFFFFFFFU;
        uint8_t hbuf[20], rbuf[20];
        mesh_hdr_encode(hbuf, &h);
        (void)mesh_send_all(s, hbuf, 20);
        if (mesh_recv_exact(s, rbuf, 20) == 0) {
            mesh_hdr_decode(rbuf, &r);
            if (!(r.flags & WMSH_FLAG_ERR)) { mesh_close(s); return -1; }
        }
        mesh_close(s);
        passed++;
    }

    /* 4-7. Persistent connection bounds checks: bad req_id, seq_pos, token_id, bad LOAD_SHARD */
    {
        int s = mesh_tcp_connect("127.0.0.1", port, 2000);
        if (s < 0) return -1;
        MeshHdr h, r;
        uint8_t resp[256];

        /* req_id = 999 */
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_FORWARD_STEP;
        h.flags = WMSH_FLAG_INPUT_TOKEN;
        h.req_id = 999U;
        h.payload_len = 4U;
        uint8_t tok[4] = {0, 0, 0, 1};
        if (mesh_rpc_call(s, &h, tok, &r, resp, sizeof(resp)) < 0 || !(r.flags & WMSH_FLAG_ERR)) {
            mesh_close(s);
            return -1;
        }
        passed++;

        /* seq_pos = 999999 */
        h.req_id = 0U;
        h.seq_pos = 999999U;
        if (mesh_rpc_call(s, &h, tok, &r, resp, sizeof(resp)) < 0 || !(r.flags & WMSH_FLAG_ERR)) {
            mesh_close(s);
            return -1;
        }
        passed++;

        /* out-of-range token_id = 999999 */
        h.seq_pos = 0U;
        mesh_wr_be32(tok, 999999U);
        if (mesh_rpc_call(s, &h, tok, &r, resp, sizeof(resp)) < 0 || !(r.flags & WMSH_FLAG_ERR)) {
            mesh_close(s);
            return -1;
        }
        passed++;

        /* bad LOAD_SHARD range */
        uint8_t bad_ls[16];
        mesh_wr_be16(bad_ls + 0, 4);
        mesh_wr_be16(bad_ls + 2, 2); /* l_start > l_end */
        bad_ls[4] = 1;
        bad_ls[5] = 0;
        mesh_wr_be16(bad_ls + 6, 4);
        memcpy(bad_ls + 8, "none", 4);
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_LOAD_SHARD;
        h.payload_len = 12U;
        if (mesh_rpc_call(s, &h, bad_ls, &r, resp, sizeof(resp)) < 0 || !(r.flags & WMSH_FLAG_ERR)) {
            mesh_close(s);
            return -1;
        }
        passed++;

        mesh_close(s);
    }

    /* 8. Abrupt disconnect mid-payload */
    {
        int s = mesh_tcp_connect("127.0.0.1", port, 2000);
        if (s < 0) return -1;
        MeshHdr h;
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_PING;
        h.payload_len = 4096U;
        uint8_t hbuf[20], partial[128];
        memset(partial, 0xAA, sizeof(partial));
        mesh_hdr_encode(hbuf, &h);
        (void)mesh_send_all(s, hbuf, 20);
        (void)mesh_send_all(s, partial, sizeof(partial));
        mesh_close(s);
        passed++;
    }

    /* 9-11. Bridge-only opcodes 8, 9, 10: clean empty ERR reply for empty, sub-header, and max-size bodies */
    {
        static uint8_t body[WMSH_MAX_PAYLOAD];
        static const uint32_t lens[3] = { 0U, WMSH_SUBHDR_BYTES, WMSH_MAX_PAYLOAD };
        static const uint16_t flags[3] = { 0U, WMSH_FLAG_CHUNK_END | WMSH_FLAG_PCM_BE, WMSH_FLAG_CHUNK_CONT };
        memset(body, 0xC3, sizeof(body));
        int s = mesh_tcp_connect("127.0.0.1", port, 2000);
        if (s < 0) return -1;
        for (uint16_t op = WMSH_OP_ASR_WHISTLE; op <= WMSH_OP_TOOL_NEEDLE3; op++) {
            for (int i = 0; i < 3; i++) {
                MeshHdr h, r;
                uint8_t resp[64];
                memset(&h, 0, sizeof(h));
                h.magic = WMSH_MAGIC;
                h.op = op;
                h.flags = flags[i];
                h.req_id = 3U;
                h.payload_len = lens[i];
                if (mesh_rpc_call(s, &h, body, &r, resp, sizeof(resp)) < 0 || !(r.flags & WMSH_FLAG_ERR) ||
                    r.op != op || r.req_id != 3U || r.payload_len != 0U) {
                    mesh_close(s);
                    return -1;
                }
            }
            passed++;
        }
        mesh_close(s);
    }

    /* 12. Post-fuzz health check: worker must still respond cleanly to PING */
    {
        int s = mesh_tcp_connect("127.0.0.1", port, 2000);
        if (s < 0) return -1;
        uint8_t ping_in[512], ping_out[512];
        for (int i = 0; i < 512; i++) ping_in[i] = (uint8_t)(i ^ 0x5A);
        MeshHdr h, r;
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_PING;
        h.payload_len = 512U;
        if (mesh_rpc_call(s, &h, ping_in, &r, ping_out, sizeof(ping_out)) < 0 ||
            (r.flags & WMSH_FLAG_ERR) || r.payload_len != 512U ||
            memcmp(ping_in, ping_out, 512U) != 0) {
            mesh_close(s);
            return -1;
        }
        mesh_close(s);
        passed++;
    }

    return passed;
}

static int run_selftest(const char *self_exe, const char *audit_json_path) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    static const char *const m260_cands[] = {
        "../wiillama/wii/data/model260k.bin",
        "wiillama/wii/data/model260k.bin",
        "wai/wiillama/wii/data/model260k.bin"
    };
    static const char *const t512_cands[] = {
        "../wiillama/wii/data/tok512.bin",
        "wiillama/wii/data/tok512.bin",
        "wai/wiillama/wii/data/tok512.bin"
    };
    static const char *const m15m_cands[] = {
        "../../WiiLlama/models/stories15M_wlm1.bin",
        "../WiiLlama/models/stories15M_wlm1.bin",
        "WiiLlama/models/stories15M_wlm1.bin"
    };
    static const char *const t32k_cands[] = {
        "../wiillama/wii/data/tok32k.bin",
        "wiillama/wii/data/tok32k.bin",
        "wai/wiillama/wii/data/tok32k.bin"
    };

    const char *m260_path = find_first_existing(m260_cands, 3);
    const char *t512_path = find_first_existing(t512_cands, 3);
    const char *m15m_path = find_first_existing(m15m_cands, 3);
    const char *t32k_path = find_first_existing(t32k_cands, 3);

    if (!m260_path || !t512_path) {
        fprintf(stderr, "ERROR: cannot locate model260k.bin / tok512.bin\n");
        return 1;
    }

    const uint16_t ports[4] = { 14310, 14311, 14312, 14313 };
    pid_t pids[4] = { -1, -1, -1, -1 };
    int fds[4] = { -1, -1, -1, -1 };

    printf("=== WMSH 4-Stage POSIX Loopback Selftest ===\n");
    if (test_multimodal_subheaders() < 0) {
        fprintf(stderr, "ERROR: MeshAsrHdr/MeshVlmHdr wire roundtrip failed\n");
        return 1;
    }
    printf("[unit] MeshAsrHdr + MeshVlmHdr big-endian wire roundtrip OK\n");
    for (int i = 0; i < 4; i++) {
        char pstr[16];
        snprintf(pstr, sizeof(pstr), "%u", (unsigned)ports[i]);
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            goto fail;
        }
        if (pid == 0) {
            execl(self_exe, self_exe, "--worker", pstr, (char *)NULL);
            _exit(127);
        }
        pids[i] = pid;
    }

    for (int i = 0; i < 4; i++) {
        for (int attempt = 0; attempt < 100; attempt++) {
            if (g_host_stop) goto fail;
            int wst = 0;
            pid_t wr = waitpid(pids[i], &wst, WNOHANG);
            if (wr == pids[i]) {
                pids[i] = -1;
                fprintf(stderr, "ERROR: worker %d exited prematurely\n", i);
                goto fail;
            }
            fds[i] = mesh_tcp_connect("127.0.0.1", ports[i], 1000);
            if (fds[i] >= 0) break;
            struct timespec ts = { 0, 20000000L };
            nanosleep(&ts, NULL);
        }
        if (fds[i] < 0) {
            fprintf(stderr, "ERROR: failed to connect to worker %d on port %u\n", i, (unsigned)ports[i]);
            goto fail;
        }
        MeshHdr h, r;
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_HELLO;
        uint8_t resp[64];
        if (mesh_rpc_call(fds[i], &h, NULL, &r, resp, sizeof(resp)) < 0 || r.payload_len != 32U) {
            fprintf(stderr, "ERROR: HELLO failed on worker %d\n", i);
            goto fail;
        }
    }
    printf("[1/5] Spawned & connected 4 isolated POSIX worker processes (127.0.0.1:14310..14313)\n");

    /* 1000 consecutive PING probes */
    uint64_t ping_ns[1000];
    uint8_t ping_in[512], ping_out[512];
    for (int i = 0; i < 512; i++) ping_in[i] = (uint8_t)i;
    for (int iter = 0; iter < 1000; iter++) {
        int s = fds[iter & 3];
        MeshHdr h, r;
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_PING;
        h.seq_pos = (uint32_t)iter;
        h.payload_len = 512U;
        uint64_t t0 = now_ns();
        if (mesh_rpc_call(s, &h, ping_in, &r, ping_out, sizeof(ping_out)) < 0 ||
            r.payload_len != 512U || memcmp(ping_in, ping_out, 512U) != 0) {
            fprintf(stderr, "ERROR: PING mismatch at iter %d\n", iter);
            goto fail;
        }
        ping_ns[iter] = now_ns() - t0;
    }
    qsort(ping_ns, 1000, sizeof(uint64_t), cmp_u64);
    double ping_p50_us = 0.5 * ((double)ping_ns[499] + (double)ping_ns[500]) / 1e3;
    double ping_p95_us = (double)ping_ns[950] / 1e3;
    printf("[2/5] 1000x WMSH_OP_PING (512 B): 0 errors | p50=%.1f us p95=%.1f us\n", ping_p50_us, ping_p95_us);

    /* stories260K 4-stage pipeline: L=5 -> [0..1], [2], [3], [4] */
    const int splits_260k[4][2] = { {0, 2}, {2, 3}, {3, 4}, {4, 5} };
    PipelineRunStats s260_fp32, s260_fp16, s260_int8;
    if (run_4stage_pipeline(fds, m260_path, t512_path, splits_260k, WMSH_FLAG_FP32, NULL, &s260_fp32) < 0) goto fail;
    if (s260_fp32.fnv1a64 != 0x3360c6bfb605ff89ULL) {
        fprintf(stderr, "ERROR: stories260K FP32 FNV-1a mismatch: got %016llx expected 3360c6bfb605ff89\n",
                (unsigned long long)s260_fp32.fnv1a64);
        goto fail;
    }
    if (run_4stage_pipeline(fds, m260_path, t512_path, splits_260k, WMSH_FLAG_FP16, s260_fp32.tokens, &s260_fp16) < 0) goto fail;
    if (run_4stage_pipeline(fds, m260_path, t512_path, splits_260k, WMSH_FLAG_INT8_PER_TOK, s260_fp32.tokens, &s260_int8) < 0) goto fail;

    printf("[3/5] stories260K 4-stage: FP32 FNV=%016llx (MATCH) | FP16 %d/128 | INT8 %d/128 (%.1f B/tok)\n",
           (unsigned long long)s260_fp32.fnv1a64, s260_fp16.match_vs_ref,
           s260_int8.match_vs_ref, s260_int8.wire_bytes_per_tok);

    /* stories15M 4-stage pipeline: L=6 -> [0..1], [2..3], [4], [5] */
    int has_15m = (m15m_path != NULL && t32k_path != NULL);
    PipelineRunStats s15m_fp32, s15m_fp16, s15m_int8;
    memset(&s15m_fp32, 0, sizeof(s15m_fp32));
    memset(&s15m_fp16, 0, sizeof(s15m_fp16));
    memset(&s15m_int8, 0, sizeof(s15m_int8));
    if (has_15m) {
        const int splits_15m[4][2] = { {0, 2}, {2, 4}, {4, 5}, {5, 6} };
        if (run_4stage_pipeline(fds, m15m_path, t32k_path, splits_15m, WMSH_FLAG_FP32, NULL, &s15m_fp32) < 0) goto fail;
        if (s15m_fp32.fnv1a64 != 0x57adca229b132b06ULL) {
            fprintf(stderr, "ERROR: stories15M FP32 FNV-1a mismatch: got %016llx expected 57adca229b132b06\n",
                    (unsigned long long)s15m_fp32.fnv1a64);
            goto fail;
        }
        if (run_4stage_pipeline(fds, m15m_path, t32k_path, splits_15m, WMSH_FLAG_FP16, s15m_fp32.tokens, &s15m_fp16) < 0) goto fail;
        if (run_4stage_pipeline(fds, m15m_path, t32k_path, splits_15m, WMSH_FLAG_INT8_PER_TOK, s15m_fp32.tokens, &s15m_int8) < 0) goto fail;
        printf("[4/5] stories15M 4-stage: FP32 FNV=%016llx (MATCH) | FP16 %d/128 | INT8 %d/128 (%.1f B/tok)\n",
               (unsigned long long)s15m_fp32.fnv1a64, s15m_fp16.match_vs_ref,
               s15m_int8.match_vs_ref, s15m_int8.wire_bytes_per_tok);
    } else {
        printf("[4/5] stories15M skipped (stories15M_wlm1.bin not found)\n");
    }

    /* ALLREDUCE verification on worker 0 (still loaded with dim=64 or dim=288) */
    double allreduce_max_err = 0.0;
    {
        int dim = has_15m ? 288 : 64;
        uint8_t tok_pay[4];
        mesh_wr_be32(tok_pay, 1U);
        MeshHdr h, r;
        uint8_t act_a[2048], act_b[2048], act_sum[2048];
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_FORWARD_STEP;
        h.flags = WMSH_FLAG_FP32 | WMSH_FLAG_INPUT_TOKEN;
        h.payload_len = 4U;
        if (mesh_rpc_call(fds[0], &h, tok_pay, &r, act_a, sizeof(act_a)) < 0 || r.payload_len != (uint32_t)(dim * 4)) {
            goto fail;
        }
        float delta[288];
        for (int i = 0; i < dim; i++) delta[i] = 0.125f * (float)(i % 17) - 1.0f;
        uint32_t dlen = mesh_pack_act(act_b, sizeof(act_b), delta, dim, WMSH_FLAG_FP32);
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_ALLREDUCE;
        h.flags = WMSH_FLAG_FP32;
        h.payload_len = dlen;
        if (mesh_rpc_call(fds[0], &h, act_b, &r, act_sum, sizeof(act_sum)) < 0 || r.payload_len != dlen) {
            goto fail;
        }
        float got[288], base[288];
        mesh_unpack_act(base, act_a, dlen, dim, WMSH_FLAG_FP32);
        mesh_unpack_act(got, act_sum, dlen, dim, WMSH_FLAG_FP32);
        for (int i = 0; i < dim; i++) {
            double err = fabs((double)got[i] - ((double)base[i] + (double)delta[i]));
            if (err > allreduce_max_err) allreduce_max_err = err;
        }
        if (allreduce_max_err > 1e-5) {
            fprintf(stderr, "ERROR: ALLREDUCE error %.3e\n", allreduce_max_err);
            goto fail;
        }
    }

    /* Close coordinator pipeline sockets before running negative fuzz connections */
    for (int i = 0; i < 4; i++) {
        mesh_close(fds[i]);
        fds[i] = -1;
    }

    int fuzz_cases = run_fuzz_suite(ports[0]);
    if (fuzz_cases != FUZZ_CASES) {
        fprintf(stderr, "ERROR: negative fuzz suite failed\n");
        goto fail;
    }
    printf("[5/5] ALLREDUCE (max_err=%.2e) + Negative fuzz suite (%d/%d cases passed, 0 crashes)\n",
           allreduce_max_err, fuzz_cases, FUZZ_CASES);

    int child_bad = 0;
    for (int i = 0; i < 4; i++) {
        kill(pids[i], SIGTERM);
        int st = 0;
        pid_t wr;
        while ((wr = waitpid(pids[i], &st, 0)) < 0 && errno == EINTR) {}
        pids[i] = -1;
        if (wr <= 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) child_bad++;
    }
    if (child_bad > 0) {
        fprintf(stderr, "ERROR: %d worker child process(es) exited abnormally (ASan/UBSan check)\n", child_bad);
        return 1;
    }

    if (audit_json_path) {
        FILE *jf = fopen(audit_json_path, "wb");
        if (jf) {
            fprintf(jf,
                "{\n"
                "  \"selftest\": \"pass\",\n"
                "  \"workers\": 4,\n"
                "  \"ping_1000_512b\": {\"errors\": 0, \"p50_us\": %.2f, \"p95_us\": %.2f},\n"
                "  \"allreduce_max_err\": %.6e,\n"
                "  \"fuzz_cases_passed\": %d,\n"
                "  \"stories260k\": {\n"
                "    \"splits\": [[0,2],[2,3],[3,4],[4,5]],\n"
                "    \"fp32_fnv1a64\": \"%016llx\",\n"
                "    \"fp32_expected_fnv1a64\": \"3360c6bfb605ff89\",\n"
                "    \"fp32_parity_exact\": %s,\n"
                "    \"fp32_total_ms\": %.2f,\n"
                "    \"fp32_wire_bytes_per_tok\": %.1f,\n"
                "    \"fp16_fnv1a64\": \"%016llx\",\n"
                "    \"fp16_token_matches_128\": %d,\n"
                "    \"fp16_wire_bytes_per_tok\": %.1f,\n"
                "    \"int8_per_tok_fnv1a64\": \"%016llx\",\n"
                "    \"int8_per_tok_matches_128\": %d,\n"
                "    \"int8_per_tok_wire_bytes_per_tok\": %.1f\n"
                "  },\n"
                "  \"stories15m\": {\n"
                "    \"present\": %s,\n"
                "    \"splits\": [[0,2],[2,4],[4,5],[5,6]],\n"
                "    \"fp32_fnv1a64\": \"%016llx\",\n"
                "    \"fp32_expected_fnv1a64\": \"57adca229b132b06\",\n"
                "    \"fp32_parity_exact\": %s,\n"
                "    \"fp32_total_ms\": %.2f,\n"
                "    \"fp32_wire_bytes_per_tok\": %.1f,\n"
                "    \"fp16_fnv1a64\": \"%016llx\",\n"
                "    \"fp16_token_matches_128\": %d,\n"
                "    \"fp16_wire_bytes_per_tok\": %.1f,\n"
                "    \"int8_per_tok_fnv1a64\": \"%016llx\",\n"
                "    \"int8_per_tok_matches_128\": %d,\n"
                "    \"int8_per_tok_wire_bytes_per_tok\": %.1f\n"
                "  }\n"
                "}\n",
                ping_p50_us, ping_p95_us, allreduce_max_err, fuzz_cases,
                (unsigned long long)s260_fp32.fnv1a64,
                s260_fp32.fnv1a64 == 0x3360c6bfb605ff89ULL ? "true" : "false",
                s260_fp32.total_ms, s260_fp32.wire_bytes_per_tok,
                (unsigned long long)s260_fp16.fnv1a64, s260_fp16.match_vs_ref, s260_fp16.wire_bytes_per_tok,
                (unsigned long long)s260_int8.fnv1a64, s260_int8.match_vs_ref, s260_int8.wire_bytes_per_tok,
                has_15m ? "true" : "false",
                (unsigned long long)s15m_fp32.fnv1a64,
                (has_15m && s15m_fp32.fnv1a64 == 0x57adca229b132b06ULL) ? "true" : "false",
                s15m_fp32.total_ms, s15m_fp32.wire_bytes_per_tok,
                (unsigned long long)s15m_fp16.fnv1a64, s15m_fp16.match_vs_ref, s15m_fp16.wire_bytes_per_tok,
                (unsigned long long)s15m_int8.fnv1a64, s15m_int8.match_vs_ref, s15m_int8.wire_bytes_per_tok);
            fclose(jf);
            printf("Wrote audit JSON to %s\n", audit_json_path);
        }
    }
    return 0;

fail:
    for (int i = 0; i < 4; i++) {
        if (fds[i] >= 0) mesh_close(fds[i]);
        if (pids[i] > 0) {
            kill(pids[i], SIGTERM);
            int st = 0;
            while (waitpid(pids[i], &st, 0) < 0 && errno == EINTR) {}
        }
    }
    return 1;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc >= 3 && strcmp(argv[1], "--worker") == 0) {
        return run_worker_daemon((uint16_t)atoi(argv[2]));
    }
    if (argc >= 2 && strcmp(argv[1], "--selftest") == 0) {
        const char *audit_path = "../benchmarks/.audit/mesh_part3a_loopback.json";
        if (argc >= 4 && strcmp(argv[2], "--audit-json") == 0) audit_path = argv[3];
        return run_selftest(argv[0], audit_path);
    }
    fprintf(stderr, "Usage: %s --worker <port> | --selftest [--audit-json <path>]\n", argv[0]);
    return 1;
}
#endif
