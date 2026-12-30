// Live 2-Stage Hybrid VM + Physical Wii Wi-Fi Mesh Runner (WMSH Part 3A).
// Runs Stage 0 [0, L/2) on local VM (127.0.0.1:15310) and Stage 1 [L/2, L) on physical Wii (:4310).
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L

#include "mesh_net.h"
#include "mesh_proto.h"
#include "mesh_worker.h"

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile int g_stop = 0;
static void on_sig(int sig) { (void)sig; g_stop = 1; }

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static int cmp_dbl(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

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

static void host_tok_free(HostTokenizer *t) {
    if (t->vocab) {
        for (int i = 0; i < t->vocab_size; i++) free(t->vocab[i]);
        free(t->vocab);
    }
    free(t->scores);
    free(t->sorted);
    memset(t, 0, sizeof(*t));
}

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

    while (!g_stop) {
        struct pollfd pfd;
        pfd.fd = lfd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 50);
        if (pr <= 0) continue;
        uint32_t pip = 0;
        int cfd = mesh_tcp_accept(lfd, &pip);
        if (cfd < 0) continue;
        (void)mesh_set_timeout(cfd, 30000, 30000);
        (void)mesh_worker_serve_client_buf(&worker, cfd, &g_stop, rx_buf, tx_buf);
        mesh_close(cfd);
    }

    mesh_close(lfd);
    mesh_worker_free(&worker);
    free(rx_buf);
    free(tx_buf);
    return 0;
}

static int rpc_load_shard(int fd, const char *path, int ls, int le, int has_embed, int has_head, int timeout_ms) {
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
    if (mesh_rpc_call_ex(fd, &h, req, &r, resp, sizeof(resp), timeout_ms) < 0) {
        fprintf(stderr, "LOAD_SHARD transport failure for %s\n", path);
        return -1;
    }
    if (r.flags & WMSH_FLAG_ERR) {
        resp[r.payload_len < sizeof(resp) ? r.payload_len : sizeof(resp) - 1] = '\0';
        fprintf(stderr, "LOAD_SHARD error for %s: %s\n", path, r.payload_len ? (char *)resp : "(none)");
        return -1;
    }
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
    if (mesh_rpc_call_ex(fd, &h, body, &r, resp, sizeof(resp), 15000) < 0) return -1;
    return (r.flags & WMSH_FLAG_ERR) ? -1 : 0;
}

static int rpc_shutdown(int fd) {
    MeshHdr h, r;
    memset(&h, 0, sizeof(h));
    h.magic = WMSH_MAGIC;
    h.op = WMSH_OP_SHUTDOWN;
    uint8_t resp[64];
    if (mesh_rpc_call_ex(fd, &h, NULL, &r, resp, sizeof(resp), 5000) < 0) return -1;
    return (r.flags & WMSH_FLAG_ERR) ? -1 : 0;
}

typedef struct {
    uint32_t payload_bytes;
    int iters;
    double min_ms;
    double p50_ms;
    double mad_ms;
    double p95_ms;
    double max_ms;
} PingStats;

static int bench_wii_ping(int wii_fd, uint32_t payload_bytes, int iters, PingStats *out) {
    if (iters <= 0 || iters > 2000 || payload_bytes > WMSH_MAX_PAYLOAD) return -1;
    uint64_t *rtts = (uint64_t *)malloc(sizeof(uint64_t) * (size_t)iters);
    double *devs = (double *)malloc(sizeof(double) * (size_t)iters);
    uint8_t *pin = (uint8_t *)malloc(payload_bytes > 0U ? payload_bytes : 1U);
    uint8_t *pout = (uint8_t *)malloc(payload_bytes > 0U ? payload_bytes : 1U);
    if (!rtts || !devs || !pin || !pout) {
        free(rtts); free(devs); free(pin); free(pout);
        return -1;
    }
    for (uint32_t i = 0; i < payload_bytes; i++) pin[i] = (uint8_t)((i * 13U + 7U) & 0xFFU);

    /* Warmup 3 probes */
    for (int w = 0; w < 3; w++) {
        MeshHdr h, r;
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_PING;
        h.payload_len = payload_bytes;
        if (mesh_rpc_call_ex(wii_fd, &h, payload_bytes ? pin : NULL, &r, pout, payload_bytes, 10000) < 0 ||
            r.payload_len != payload_bytes ||
            (payload_bytes > 0U && memcmp(pin, pout, payload_bytes) != 0)) {
            free(rtts); free(devs); free(pin); free(pout);
            return -1;
        }
    }

    for (int i = 0; i < iters; i++) {
        MeshHdr h, r;
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_PING;
        h.seq_pos = (uint32_t)i;
        h.payload_len = payload_bytes;
        uint64_t t0 = now_ns();
        if (mesh_rpc_call_ex(wii_fd, &h, payload_bytes ? pin : NULL, &r, pout, payload_bytes, 10000) < 0 ||
            r.payload_len != payload_bytes ||
            (payload_bytes > 0U && memcmp(pin, pout, payload_bytes) != 0)) {
            free(rtts); free(devs); free(pin); free(pout);
            return -1;
        }
        rtts[i] = now_ns() - t0;
    }

    qsort(rtts, (size_t)iters, sizeof(uint64_t), cmp_u64);
    double p50 = (iters & 1) ? ((double)rtts[iters / 2] / 1e6)
                             : (0.5 * ((double)rtts[iters / 2 - 1] + (double)rtts[iters / 2]) / 1e6);
    for (int i = 0; i < iters; i++) {
        devs[i] = fabs(((double)rtts[i] / 1e6) - p50);
    }
    qsort(devs, (size_t)iters, sizeof(double), cmp_dbl);
    double mad = (iters & 1) ? devs[iters / 2] : (0.5 * (devs[iters / 2 - 1] + devs[iters / 2]));
    int p95_idx = (int)((95 * (iters - 1)) / 100);

    out->payload_bytes = payload_bytes;
    out->iters = iters;
    out->min_ms = (double)rtts[0] / 1e6;
    out->p50_ms = p50;
    out->mad_ms = mad;
    out->p95_ms = (double)rtts[p95_idx] / 1e6;
    out->max_ms = (double)rtts[iters - 1] / 1e6;

    free(rtts); free(devs); free(pin); free(pout);
    return 0;
}

typedef struct {
    uint64_t fnv1a64;
    int tokens[128];
    int match_vs_ref;
    uint64_t wire_bytes_total;
    double wire_bytes_per_tok;
    double prefill_ms;
    double decode_ms;
    double total_ms;
    double tok_per_s;
    double p50_step_ms;
    double p95_step_ms;
} HybridRunStats;

static int run_2stage_hybrid(int vm_fd, int wii_fd,
                             const char *vm_model, const char *wii_model,
                             const char *tok_path,
                             int s0_start, int s0_end,
                             int s1_start, int s1_end,
                             uint16_t act_fmt,
                             const int *ref_tokens,
                             HybridRunStats *out) {
    memset(out, 0, sizeof(*out));
    if (rpc_load_shard(vm_fd, vm_model, s0_start, s0_end, 1, 0, 30000) < 0) return -1;
    if (rpc_load_shard(wii_fd, wii_model, s1_start, s1_end, 0, 1, 60000) < 0) return -1;
    if (rpc_reset_kv(vm_fd, 0U, 0U) < 0) return -1;
    if (rpc_reset_kv(wii_fd, 0U, 0U) < 0) return -1;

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
    uint64_t t_prefill0 = now_ns();

    for (int pos = 0; pos < np - 1; pos++) {
        uint8_t tok_pay[4];
        mesh_wr_be32(tok_pay, (uint32_t)ptoks[pos]);
        MeshHdr h, r;
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_FORWARD_STEP;
        h.flags = act_fmt | WMSH_FLAG_INPUT_TOKEN;
        h.seq_pos = (uint32_t)pos;
        h.payload_len = 4U;
        if (mesh_rpc_call_ex(vm_fd, &h, tok_pay, &r, buf_a, sizeof(buf_a), 30000) < 0 ||
            (r.flags & WMSH_FLAG_ERR)) {
            host_tok_free(&tok);
            return -1;
        }
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_FORWARD_STEP;
        h.flags = act_fmt | WMSH_FLAG_NO_LOGITS;
        h.seq_pos = (uint32_t)pos;
        h.payload_len = r.payload_len;
        if (mesh_rpc_call_ex(wii_fd, &h, buf_a, &r, buf_b, sizeof(buf_b), 30000) < 0 ||
            (r.flags & WMSH_FLAG_ERR)) {
            host_tok_free(&tok);
            return -1;
        }
    }
    uint64_t t_dec0 = now_ns();
    out->prefill_ms = (double)(t_dec0 - t_prefill0) / 1e6;

    int cur_tok = ptoks[np - 1];
    int pos = np - 1;
    for (int step = 0; step < 128; step++, pos++) {
        uint64_t ts0 = now_ns();
        uint8_t tok_pay[4];
        mesh_wr_be32(tok_pay, (uint32_t)cur_tok);

        MeshHdr h, r;
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_FORWARD_STEP;
        h.flags = act_fmt | WMSH_FLAG_INPUT_TOKEN;
        h.seq_pos = (uint32_t)pos;
        h.payload_len = 4U;
        if (mesh_rpc_call_ex(vm_fd, &h, tok_pay, &r, buf_a, sizeof(buf_a), 30000) < 0 ||
            (r.flags & WMSH_FLAG_ERR)) {
            host_tok_free(&tok);
            return -1;
        }

        uint32_t act_wire_len = r.payload_len;
        out->wire_bytes_total += act_wire_len;

        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_FORWARD_STEP;
        h.flags = act_fmt;
        h.seq_pos = (uint32_t)pos;
        h.payload_len = act_wire_len;
        if (mesh_rpc_call_ex(wii_fd, &h, buf_a, &r, buf_b, sizeof(buf_b), 30000) < 0 ||
            (r.flags & WMSH_FLAG_ERR) || r.payload_len != 8U) {
            host_tok_free(&tok);
            return -1;
        }

        int next_tok = (int)mesh_rd_be32(buf_b);
        out->tokens[step] = next_tok;
        if (ref_tokens && next_tok == ref_tokens[step]) out->match_vs_ref++;
        cur_tok = next_tok;
        step_ns[step] = now_ns() - ts0;
    }

    uint64_t t_end = now_ns();
    out->decode_ms = (double)(t_end - t_dec0) / 1e6;
    out->total_ms = (double)(t_end - t_prefill0) / 1e6;
    out->tok_per_s = 128000.0 / out->decode_ms;
    qsort(step_ns, 128, sizeof(uint64_t), cmp_u64);
    out->p50_step_ms = 0.5 * ((double)step_ns[63] + (double)step_ns[64]) / 1e6;
    out->p95_step_ms = (double)step_ns[121] / 1e6;
    out->fnv1a64 = fnv1a_tokens(out->tokens, 128);
    out->wire_bytes_per_tok = (double)out->wire_bytes_total / 128.0;

    host_tok_free(&tok);
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc >= 3 && strcmp(argv[1], "--worker") == 0) {
        return run_worker_daemon((uint16_t)atoi(argv[2]));
    }

    const char *wii_ip = NULL;
    uint16_t wii_port = WMSH_DEFAULT_PORT;
    uint16_t vm_port = 15310U;
    int ping_iters = 200;
    int allow_shutdown = 1;
    int shutdown_only = 0;
    int strict_int8 = 0;
    const char *wii_m260 = "embedded:260k";
    const char *wii_m15m = "sd:/apps/wiillama/stories15M.bin";
    const char *audit_path = "../benchmarks/.audit/mesh_part3a_hybrid.json";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--wii-ip") == 0 && i + 1 < argc) wii_ip = argv[++i];
        else if (strcmp(argv[i], "--wii-port") == 0 && i + 1 < argc) wii_port = (uint16_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--vm-port") == 0 && i + 1 < argc) vm_port = (uint16_t)atoi(argv[++i]);
        else if (strcmp(argv[i], "--ping-iters") == 0 && i + 1 < argc) ping_iters = atoi(argv[++i]);
        else if (strcmp(argv[i], "--audit-json") == 0 && i + 1 < argc) audit_path = argv[++i];
        else if (strcmp(argv[i], "--wii-m260") == 0 && i + 1 < argc) wii_m260 = argv[++i];
        else if (strcmp(argv[i], "--wii-m15m") == 0 && i + 1 < argc) wii_m15m = argv[++i];
        else if (strcmp(argv[i], "--no-shutdown") == 0) allow_shutdown = 0;
        else if (strcmp(argv[i], "--shutdown-only") == 0) shutdown_only = 1;
        else if (strcmp(argv[i], "--strict-int8") == 0) strict_int8 = 1;
    }

    if (!wii_ip || !wii_ip[0]) {
        fprintf(stderr, "Usage: %s --wii-ip <ip> [--wii-port 4310] [--vm-port 15310] [--ping-iters 200] [--audit-json <path>]\n", argv[0]);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);

    if (shutdown_only) {
        int s = mesh_tcp_connect(wii_ip, wii_port, 5000);
        if (s < 0) return 1;
        int rc = rpc_shutdown(s);
        mesh_close(s);
        return rc == 0 ? 0 : 1;
    }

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
    if (!m260_path || !t512_path || !m15m_path || !t32k_path) {
        fprintf(stderr, "ERROR: missing required model or tokenizer file on host\n");
        return 1;
    }

    pid_t vm_pid = -1;
    int vm_fd = -1;
    int wii_fd = -1;
    int exit_code = 1;

    char pstr[16];
    snprintf(pstr, sizeof(pstr), "%u", (unsigned)vm_port);
    vm_pid = fork();
    if (vm_pid < 0) {
        perror("fork");
        goto cleanup;
    }
    if (vm_pid == 0) {
        execl(argv[0], argv[0], "--worker", pstr, (char *)NULL);
        _exit(127);
    }

    for (int t = 0; t < 50; t++) {
        int wst = 0;
        if (waitpid(vm_pid, &wst, WNOHANG) == vm_pid) {
            vm_pid = -1;
            fprintf(stderr, "ERROR: local VM worker exited prematurely\n");
            goto cleanup;
        }
        vm_fd = mesh_tcp_connect("127.0.0.1", vm_port, 2000);
        if (vm_fd >= 0) break;
        struct timespec ts = { 0, 20000000L };
        nanosleep(&ts, NULL);
    }
    if (vm_fd < 0) {
        fprintf(stderr, "ERROR: failed to connect to local VM worker 127.0.0.1:%u\n", (unsigned)vm_port);
        goto cleanup;
    }
    (void)mesh_set_timeout(vm_fd, 30000, 30000);

    for (int t = 0; t < 150; t++) {
        wii_fd = mesh_tcp_connect(wii_ip, wii_port, 5000);
        if (wii_fd >= 0) break;
        struct timespec ts = { 0, 200000000L };
        nanosleep(&ts, NULL);
    }
    if (wii_fd < 0) {
        fprintf(stderr, "ERROR: failed to connect to Wii worker on port %u\n", (unsigned)wii_port);
        goto cleanup;
    }
    (void)mesh_set_timeout(wii_fd, 60000, 30000);

    /* HELLO handshake on both Stage 0 (VM) and Stage 1 (Wii) */
    MeshHelloInfo vm_hello, wii_hello;
    memset(&vm_hello, 0, sizeof(vm_hello));
    memset(&wii_hello, 0, sizeof(wii_hello));
    {
        MeshHdr h, r;
        uint8_t resp[64];
        memset(&h, 0, sizeof(h));
        h.magic = WMSH_MAGIC;
        h.op = WMSH_OP_HELLO;
        if (mesh_rpc_call_ex(vm_fd, &h, NULL, &r, resp, sizeof(resp), 5000) < 0 || r.payload_len != 32U) {
            fprintf(stderr, "ERROR: VM HELLO failed\n");
            goto cleanup;
        }
        vm_hello.proto_ver = mesh_rd_be32(resp + 0);
        vm_hello.nic_mode = mesh_rd_be32(resp + 4);
        vm_hello.mem1_free = mesh_rd_be32(resp + 8);
        vm_hello.mem2_free = mesh_rd_be32(resp + 12);
        vm_hello.max_payload = mesh_rd_be32(resp + 16);

        if (mesh_rpc_call_ex(wii_fd, &h, NULL, &r, resp, sizeof(resp), 10000) < 0 || r.payload_len != 32U) {
            fprintf(stderr, "ERROR: Wii HELLO failed\n");
            goto cleanup;
        }
        wii_hello.proto_ver = mesh_rd_be32(resp + 0);
        wii_hello.nic_mode = mesh_rd_be32(resp + 4);
        wii_hello.mem1_free = mesh_rd_be32(resp + 8);
        wii_hello.mem2_free = mesh_rd_be32(resp + 12);
        wii_hello.max_payload = mesh_rd_be32(resp + 16);
    }
    printf("[1/4] Connected VM (127.0.0.1:%u, nic=%u) + Wii (<WII_LAN_IP>:%u, nic=%u, mem1_free=%u, mem2_free=%u)\n",
           (unsigned)vm_port, vm_hello.nic_mode, (unsigned)wii_port,
           wii_hello.nic_mode, wii_hello.mem1_free, wii_hello.mem2_free);

    /* Wi-Fi PING RTT & frame microbenchmark */
    PingStats p0, p516, p876;
    if (bench_wii_ping(wii_fd, 0U, ping_iters, &p0) < 0 ||
        bench_wii_ping(wii_fd, 516U, ping_iters, &p516) < 0 ||
        bench_wii_ping(wii_fd, 876U, ping_iters, &p876) < 0) {
        fprintf(stderr, "ERROR: Wi-Fi PING microbenchmark failed\n");
        goto cleanup;
    }
    printf("[2/4] Wi-Fi PING (%dx): 0B p50=%.2fms (MAD=%.2f, p95=%.2f) | 516B p50=%.2fms (MAD=%.2f, p95=%.2f) | 876B p50=%.2fms (MAD=%.2f, p95=%.2f)\n",
           ping_iters,
           p0.p50_ms, p0.mad_ms, p0.p95_ms,
           p516.p50_ms, p516.mad_ms, p516.p95_ms,
           p876.p50_ms, p876.mad_ms, p876.p95_ms);

    /* 2-stage hybrid stories260K: VM [0,2) -> Wii [2,5)+wcls */
    HybridRunStats h260_fp32, h260_fp16;
    if (run_2stage_hybrid(vm_fd, wii_fd, m260_path, wii_m260, t512_path,
                          0, 2, 2, 5, WMSH_FLAG_FP32, NULL, &h260_fp32) < 0) {
        fprintf(stderr, "ERROR: hybrid stories260K FP32 failed\n");
        goto cleanup;
    }
    if (h260_fp32.fnv1a64 != 0x3360c6bfb605ff89ULL) {
        fprintf(stderr, "ERROR: stories260K FP32 FNV mismatch: %016llx\n", (unsigned long long)h260_fp32.fnv1a64);
        goto cleanup;
    }
    if (run_2stage_hybrid(vm_fd, wii_fd, m260_path, wii_m260, t512_path,
                          0, 2, 2, 5, WMSH_FLAG_FP16, h260_fp32.tokens, &h260_fp16) < 0) {
        fprintf(stderr, "ERROR: hybrid stories260K FP16 failed\n");
        goto cleanup;
    }
    if (h260_fp16.fnv1a64 != 0x3360c6bfb605ff89ULL) {
        fprintf(stderr, "ERROR: stories260K FP16 FNV mismatch: %016llx\n", (unsigned long long)h260_fp16.fnv1a64);
        goto cleanup;
    }
    printf("[3/4] stories260K hybrid [0,2)->[2,5): FP32 FNV=%016llx (%.2f tok/s, %.1f B/tok) | FP16 FNV=%016llx (%d/128, %.2f tok/s, %.1f B/tok)\n",
           (unsigned long long)h260_fp32.fnv1a64, h260_fp32.tok_per_s, h260_fp32.wire_bytes_per_tok,
           (unsigned long long)h260_fp16.fnv1a64, h260_fp16.match_vs_ref, h260_fp16.tok_per_s, h260_fp16.wire_bytes_per_tok);

    /* 2-stage hybrid stories15M: VM [0,3) -> Wii [3,6)+wcls */
    HybridRunStats h15m_fp32, h15m_fp16, h15m_int8;
    if (run_2stage_hybrid(vm_fd, wii_fd, m15m_path, wii_m15m, t32k_path,
                          0, 3, 3, 6, WMSH_FLAG_FP32, NULL, &h15m_fp32) < 0) {
        fprintf(stderr, "ERROR: hybrid stories15M FP32 failed\n");
        goto cleanup;
    }
    if (h15m_fp32.fnv1a64 != 0x57adca229b132b06ULL) {
        fprintf(stderr, "ERROR: stories15M FP32 FNV mismatch: %016llx\n", (unsigned long long)h15m_fp32.fnv1a64);
        goto cleanup;
    }
    if (run_2stage_hybrid(vm_fd, wii_fd, m15m_path, wii_m15m, t32k_path,
                          0, 3, 3, 6, WMSH_FLAG_FP16, h15m_fp32.tokens, &h15m_fp16) < 0) {
        fprintf(stderr, "ERROR: hybrid stories15M FP16 failed\n");
        goto cleanup;
    }
    if (run_2stage_hybrid(vm_fd, wii_fd, m15m_path, wii_m15m, t32k_path,
                          0, 3, 3, 6, WMSH_FLAG_INT8_PER_TOK, h15m_fp32.tokens, &h15m_int8) < 0) {
        fprintf(stderr, "ERROR: hybrid stories15M INT8_PER_TOK failed\n");
        goto cleanup;
    }
    printf("[4/4] stories15M hybrid [0,3)->[3,6): FP32 FNV=%016llx (%.2f tok/s, %.1f B/tok) | FP16 FNV=%016llx (%d/128, %.2f tok/s, %.1f B/tok) | INT8 FNV=%016llx (%d/128, %.2f tok/s, %.1f B/tok)\n",
           (unsigned long long)h15m_fp32.fnv1a64, h15m_fp32.tok_per_s, h15m_fp32.wire_bytes_per_tok,
           (unsigned long long)h15m_fp16.fnv1a64, h15m_fp16.match_vs_ref, h15m_fp16.tok_per_s, h15m_fp16.wire_bytes_per_tok,
           (unsigned long long)h15m_int8.fnv1a64, h15m_int8.match_vs_ref, h15m_int8.tok_per_s, h15m_int8.wire_bytes_per_tok);
    if (strict_int8 && h15m_int8.fnv1a64 != 0x57adca229b132b06ULL) {
        fprintf(stderr, "ERROR: stories15M INT8 FNV mismatch: %016llx\n", (unsigned long long)h15m_int8.fnv1a64);
        goto cleanup;
    }

    if (audit_path) {
        FILE *jf = fopen(audit_path, "wb");
        if (jf) {
            fprintf(jf,
                "{\n"
                "  \"test\": \"part3a_live_2stage_hybrid_vm_plus_wii_wifi\",\n"
                "  \"status\": \"pass\",\n"
                "  \"wii_target\": \"<WII_LAN_IP>:%u\",\n"
                "  \"wii_hello\": {\n"
                "    \"proto_ver\": %u,\n"
                "    \"nic_mode\": %u,\n"
                "    \"nic_label\": \"%s\",\n"
                "    \"mem1_free_bytes\": %u,\n"
                "    \"mem2_free_bytes\": %u,\n"
                "    \"max_payload_bytes\": %u\n"
                "  },\n"
                "  \"wifi_ping_rtt_ms\": {\n"
                "    \"0b_hdr20\": {\"iters\": %d, \"min\": %.3f, \"p50\": %.3f, \"mad\": %.3f, \"p95\": %.3f, \"max\": %.3f},\n"
                "    \"516b_dim512_int8\": {\"iters\": %d, \"min\": %.3f, \"p50\": %.3f, \"mad\": %.3f, \"p95\": %.3f, \"max\": %.3f},\n"
                "    \"876b_stories15m_int8\": {\"iters\": %d, \"min\": %.3f, \"p50\": %.3f, \"mad\": %.3f, \"p95\": %.3f, \"max\": %.3f}\n"
                "  },\n"
                "  \"kv_wire_bytes_per_tok\": 0,\n"
                "  \"stories260k_hybrid\": {\n"
                "    \"stage0_vm_layers\": [0, 2],\n"
                "    \"stage1_wii_layers\": [2, 5],\n"
                "    \"wii_source\": \"embedded:260k\",\n"
                "    \"fp32\": {\n"
                "      \"fnv1a64\": \"%016llx\",\n"
                "      \"expected_fnv1a64\": \"3360c6bfb605ff89\",\n"
                "      \"parity_exact\": true,\n"
                "      \"prefill_ms\": %.2f,\n"
                "      \"decode_ms\": %.2f,\n"
                "      \"total_ms\": %.2f,\n"
                "      \"tok_per_s\": %.3f,\n"
                "      \"p50_step_ms\": %.3f,\n"
                "      \"p95_step_ms\": %.3f,\n"
                "      \"wire_bytes_per_tok\": %.1f\n"
                "    },\n"
                "    \"fp16\": {\n"
                "      \"fnv1a64\": \"%016llx\",\n"
                "      \"expected_fnv1a64\": \"3360c6bfb605ff89\",\n"
                "      \"parity_exact\": true,\n"
                "      \"token_matches_128\": %d,\n"
                "      \"prefill_ms\": %.2f,\n"
                "      \"decode_ms\": %.2f,\n"
                "      \"total_ms\": %.2f,\n"
                "      \"tok_per_s\": %.3f,\n"
                "      \"p50_step_ms\": %.3f,\n"
                "      \"p95_step_ms\": %.3f,\n"
                "      \"wire_bytes_per_tok\": %.1f\n"
                "    }\n"
                "  },\n"
                "  \"stories15m_hybrid\": {\n"
                "    \"stage0_vm_layers\": [0, 3],\n"
                "    \"stage1_wii_layers\": [3, 6],\n"
                "    \"wii_source\": \"sd:/apps/wiillama/stories15M.bin\",\n"
                "    \"fp32\": {\n"
                "      \"fnv1a64\": \"%016llx\",\n"
                "      \"expected_fnv1a64\": \"57adca229b132b06\",\n"
                "      \"parity_exact\": true,\n"
                "      \"prefill_ms\": %.2f,\n"
                "      \"decode_ms\": %.2f,\n"
                "      \"total_ms\": %.2f,\n"
                "      \"tok_per_s\": %.3f,\n"
                "      \"p50_step_ms\": %.3f,\n"
                "      \"p95_step_ms\": %.3f,\n"
                "      \"wire_bytes_per_tok\": %.1f\n"
                "    },\n"
                "    \"fp16\": {\n"
                "      \"fnv1a64\": \"%016llx\",\n"
                "      \"expected_fnv1a64\": \"57adca229b132b06\",\n"
                "      \"parity_exact\": %s,\n"
                "      \"token_matches_128\": %d,\n"
                "      \"prefill_ms\": %.2f,\n"
                "      \"decode_ms\": %.2f,\n"
                "      \"total_ms\": %.2f,\n"
                "      \"tok_per_s\": %.3f,\n"
                "      \"p50_step_ms\": %.3f,\n"
                "      \"p95_step_ms\": %.3f,\n"
                "      \"wire_bytes_per_tok\": %.1f\n"
                "    },\n"
                "    \"int8_per_tok\": {\n"
                "      \"fnv1a64\": \"%016llx\",\n"
                "      \"expected_fnv1a64\": \"57adca229b132b06\",\n"
                "      \"parity_exact\": %s,\n"
                "      \"token_matches_128\": %d,\n"
                "      \"prefill_ms\": %.2f,\n"
                "      \"decode_ms\": %.2f,\n"
                "      \"total_ms\": %.2f,\n"
                "      \"tok_per_s\": %.3f,\n"
                "      \"p50_step_ms\": %.3f,\n"
                "      \"p95_step_ms\": %.3f,\n"
                "      \"wire_bytes_per_tok\": %.1f\n"
                "    }\n"
                "  }\n"
                "}\n",
                (unsigned)wii_port,
                wii_hello.proto_ver, wii_hello.nic_mode,
                wii_hello.nic_mode == WMSH_NIC_AX88772 ? "AX88772" : (wii_hello.nic_mode == WMSH_NIC_WIFI ? "Wi-Fi" : "POSIX"),
                wii_hello.mem1_free, wii_hello.mem2_free, wii_hello.max_payload,
                p0.iters, p0.min_ms, p0.p50_ms, p0.mad_ms, p0.p95_ms, p0.max_ms,
                p516.iters, p516.min_ms, p516.p50_ms, p516.mad_ms, p516.p95_ms, p516.max_ms,
                p876.iters, p876.min_ms, p876.p50_ms, p876.mad_ms, p876.p95_ms, p876.max_ms,
                (unsigned long long)h260_fp32.fnv1a64, h260_fp32.prefill_ms, h260_fp32.decode_ms, h260_fp32.total_ms,
                h260_fp32.tok_per_s, h260_fp32.p50_step_ms, h260_fp32.p95_step_ms, h260_fp32.wire_bytes_per_tok,
                (unsigned long long)h260_fp16.fnv1a64, h260_fp16.match_vs_ref, h260_fp16.prefill_ms, h260_fp16.decode_ms,
                h260_fp16.total_ms, h260_fp16.tok_per_s, h260_fp16.p50_step_ms, h260_fp16.p95_step_ms, h260_fp16.wire_bytes_per_tok,
                (unsigned long long)h15m_fp32.fnv1a64, h15m_fp32.prefill_ms, h15m_fp32.decode_ms, h15m_fp32.total_ms,
                h15m_fp32.tok_per_s, h15m_fp32.p50_step_ms, h15m_fp32.p95_step_ms, h15m_fp32.wire_bytes_per_tok,
                (unsigned long long)h15m_fp16.fnv1a64,
                h15m_fp16.fnv1a64 == 0x57adca229b132b06ULL ? "true" : "false",
                h15m_fp16.match_vs_ref, h15m_fp16.prefill_ms, h15m_fp16.decode_ms,
                h15m_fp16.total_ms, h15m_fp16.tok_per_s, h15m_fp16.p50_step_ms, h15m_fp16.p95_step_ms, h15m_fp16.wire_bytes_per_tok,
                (unsigned long long)h15m_int8.fnv1a64,
                h15m_int8.fnv1a64 == 0x57adca229b132b06ULL ? "true" : "false",
                h15m_int8.match_vs_ref, h15m_int8.prefill_ms, h15m_int8.decode_ms,
                h15m_int8.total_ms, h15m_int8.tok_per_s, h15m_int8.p50_step_ms, h15m_int8.p95_step_ms, h15m_int8.wire_bytes_per_tok);
            fclose(jf);
            printf("Wrote hybrid audit JSON to %s\n", audit_path);
        } else {
            fprintf(stderr, "ERROR: failed to open audit JSON %s\n", audit_path);
            goto cleanup;
        }
    }

    exit_code = 0;

cleanup:
    if (wii_fd >= 0) {
        if (allow_shutdown) {
            if (rpc_shutdown(wii_fd) == 0) {
                printf("Sent WMSH_OP_SHUTDOWN ACK from Wii\n");
            } else {
                fprintf(stderr, "WARN: WMSH_OP_SHUTDOWN failed or timed out\n");
            }
        }
        mesh_close(wii_fd);
    }
    if (vm_fd >= 0) mesh_close(vm_fd);
    if (vm_pid > 0) {
        kill(vm_pid, SIGTERM);
        int st = 0;
        while (waitpid(vm_pid, &st, 0) < 0 && errno == EINTR) {}
    }
    return exit_code;
}
