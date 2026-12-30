// Layer-sharded WLM1/WLM2 worker state, MEM2 shard arena, inference kernels, and WMSH RPC dispatcher.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef __wii__
#define _POSIX_C_SOURCE 200809L
#endif

#include "mesh_worker.h"
#include "mesh_net.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __wii__
#include <gccore.h>
#include <malloc.h>
#include <network.h>
#include <wiieth_netx.h>
#include <unistd.h>
#include "model260k_bin.h"
#else
#include <poll.h>
#endif

#ifdef GEKKO
void matmul_q8_ps(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d);
void matmul_q8_ps_g4(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d, int gs);
void matmul_q8_ps_x4(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d, int gs);
void att_dot_ps(float *out, const float *q, const float *k, int stride_bytes, int hs, int count);
void att_mix_ps(float *out, const float *a, const float *v, int stride_bytes, int hs, int count);
#endif

/* ------------------------------------------------------------------ overflow-safe math */
static int safe_mul_sz(size_t a, size_t b, size_t *out) {
    if (a != 0U && b > SIZE_MAX / a) return -1;
    *out = a * b;
    return 0;
}

static int safe_add_sz(size_t a, size_t b, size_t *out) {
    if (b > SIZE_MAX - a) return -1;
    *out = a + b;
    return 0;
}

static int safe_align32_sz(size_t a, size_t *out) {
    if (a > SIZE_MAX - 31U) return -1;
    *out = (a + 31U) & ~(size_t)31U;
    return 0;
}

/* ------------------------------------------------------------------ MEM2 / aligned arena */
#ifdef __wii__
static uint8_t *g_wii_pool_base = NULL;
static size_t   g_wii_pool_cap = 0;

static void ensure_wii_mem2_pool(void) {
    if (g_wii_pool_base) return;
    uintptr_t lo = ((uintptr_t)SYS_GetArena2Lo() + 31U) & ~(uintptr_t)31U;
    uintptr_t hi = (uintptr_t)SYS_GetArena2Hi();
    const uintptr_t headroom = 262144U; /* leave 256 KiB for newlib/IOS */
    if (lo < 0x90000000U || hi <= lo + headroom) return;
    uintptr_t pool_end = (hi - headroom) & ~(uintptr_t)31U;
    if (pool_end <= lo) return;
    SYS_SetArena2Lo((void *)pool_end);
    g_wii_pool_base = (uint8_t *)lo;
    g_wii_pool_cap = (size_t)(pool_end - lo);
}
#endif

static uint8_t *arena_alloc(ShardWorker *w, size_t bytes, size_t align) {
    if (bytes == 0U) return NULL;
    if (align < 4U) align = 4U;
    size_t mask = align - 1U;
    if (w->arena_used > SIZE_MAX - mask) return NULL;
    size_t off = (w->arena_used + mask) & ~mask;
    if (bytes > w->arena_cap || off > w->arena_cap - bytes) return NULL;
    uint8_t *p = w->arena_base + off;
    memset(p, 0, bytes);
    w->arena_used = off + bytes;
    return p;
}

static int host_is_le(void) {
    uint32_t x = 1U;
    return *(const uint8_t *)&x == 1U;
}

static uint32_t bswap32(uint32_t v) {
    return (v >> 24) | ((v >> 8) & 0xFF00U) | ((v << 8) & 0xFF0000U) | (v << 24);
}

static void fix_be_floats(float *f, size_t n) {
    if (!host_is_le()) return;
    for (size_t i = 0; i < n; i++) {
        uint32_t u;
        memcpy(&u, &f[i], sizeof u);
        u = bswap32(u);
        memcpy(&f[i], &u, sizeof u);
    }
}

static int qtensor_disk_bytes(size_t n, int gs, size_t *out) {
    size_t pad = (4U - (n % 4U)) % 4U;
    size_t sn = 0, t = 0;
    if (safe_mul_sz(n / (size_t)gs, 4U, &sn) < 0) return -1;
    if (safe_add_sz(n, pad, &t) < 0) return -1;
    if (safe_add_sz(t, sn, out) < 0) return -1;
    return 0;
}

static int qtensor_mem_bytes(size_t n, int gs, size_t *out) {
    size_t q_al = 0, s_raw = 0, s_al = 0;
    if (safe_align32_sz(n, &q_al) < 0) return -1;
    if (safe_mul_sz(n / (size_t)gs, 4U, &s_raw) < 0) return -1;
    if (safe_align32_sz(s_raw, &s_al) < 0) return -1;
    if (safe_add_sz(q_al, s_al, out) < 0) return -1;
    return 0;
}

/* ------------------------------------------------------------------ source reader (FILE or embedded buffer) */
typedef struct {
    FILE *fp;
    const uint8_t *mem;
    size_t mem_len;
    size_t pos;
} ShardSrc;

static int src_open(ShardSrc *s, const char *path) {
    memset(s, 0, sizeof(*s));
#ifdef __wii__
    if (strcmp(path, "embedded:260k") == 0) {
        s->mem = model260k_bin;
        s->mem_len = model260k_bin_size;
        return 0;
    }
#endif
    s->fp = fopen(path, "rb");
    if (!s->fp) return -1;
    return 0;
}

static void src_close(ShardSrc *s) {
    if (s->fp) fclose(s->fp);
    memset(s, 0, sizeof(*s));
}

static int src_read(ShardSrc *s, void *dst, size_t n) {
    if (n == 0U) return 0;
    if (s->mem) {
        if (s->pos > s->mem_len || n > s->mem_len - s->pos) return -1;
        memcpy(dst, s->mem + s->pos, n);
        s->pos += n;
        return 0;
    }
    size_t got = 0;
    uint8_t *p = (uint8_t *)dst;
    while (got < n) {
        size_t chunk = (n - got) > 262144U ? 262144U : (n - got);
        size_t r = fread(p + got, 1, chunk, s->fp);
        if (r == 0U) return -1;
        got += r;
    }
    s->pos += n;
    return 0;
}

static int src_skip(ShardSrc *s, size_t n) {
    if (n == 0U) return 0;
    if (s->mem) {
        if (s->pos > s->mem_len || n > s->mem_len - s->pos) return -1;
        s->pos += n;
        return 0;
    }
    if (n > (size_t)LONG_MAX) return -1;
    if (fseek(s->fp, (long)n, SEEK_CUR) != 0) return -1;
    s->pos += n;
    return 0;
}

static int load_floats_slice(ShardSrc *s, ShardWorker *w, float **out_ptr,
                             int skip_elems, int take_elems, int skip_tail_elems, int dim) {
    size_t stride = 0, b = 0;
    if (safe_mul_sz((size_t)dim, 4U, &stride) < 0) return -1;
    if (skip_elems > 0) {
        if (safe_mul_sz((size_t)skip_elems, stride, &b) < 0 || src_skip(s, b) < 0) return -1;
    }
    if (take_elems > 0) {
        size_t cnt = 0, bytes = 0;
        if (safe_mul_sz((size_t)take_elems, (size_t)dim, &cnt) < 0 ||
            safe_mul_sz(cnt, 4U, &bytes) < 0) return -1;
        float *p = (float *)arena_alloc(w, bytes, 32U);
        if (!p) return -1;
        if (src_read(s, p, bytes) < 0) return -1;
        fix_be_floats(p, cnt);
        *out_ptr = p;
    }
    if (skip_tail_elems > 0) {
        if (safe_mul_sz((size_t)skip_tail_elems, stride, &b) < 0 || src_skip(s, b) < 0) return -1;
    }
    return 0;
}

static int load_qtensor(ShardSrc *s, ShardWorker *w, ShardQTensor *qt, size_t n, int gs) {
    size_t pad = (4U - (n % 4U)) % 4U;
    size_t ns = n / (size_t)gs;
    size_t ns_bytes = 0;
    if (safe_mul_sz(ns, 4U, &ns_bytes) < 0) return -1;
    qt->q = (int8_t *)arena_alloc(w, n, 32U);
    qt->s = (float *)arena_alloc(w, ns_bytes, 32U);
    if (!qt->q || !qt->s) return -1;
    if (src_read(s, qt->q, n) < 0) return -1;
    if (pad > 0U && src_skip(s, pad) < 0) return -1;
    if (src_read(s, qt->s, ns_bytes) < 0) return -1;
    fix_be_floats(qt->s, ns);
    return 0;
}

static int load_layer_qslice(ShardSrc *s, ShardWorker *w, ShardQTensor *arr,
                             int l_start, int l_end, int n_layers, size_t n, int gs) {
    size_t one_disk = 0, skip_b = 0;
    if (qtensor_disk_bytes(n, gs, &one_disk) < 0) return -1;
    if (l_start > 0) {
        if (safe_mul_sz((size_t)l_start, one_disk, &skip_b) < 0 || src_skip(s, skip_b) < 0) return -1;
    }
    for (int l = l_start; l < l_end; l++) {
        if (load_qtensor(s, w, &arr[l - l_start], n, gs) < 0) return -1;
    }
    int tail = n_layers - l_end;
    if (tail > 0) {
        if (safe_mul_sz((size_t)tail, one_disk, &skip_b) < 0 || src_skip(s, skip_b) < 0) return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ lifecycle */
void mesh_worker_init(ShardWorker *w) {
    if (!w) return;
    memset(w, 0, sizeof(*w));
#ifdef __wii__
    ensure_wii_mem2_pool();
    w->arena_base = g_wii_pool_base;
    w->arena_cap = g_wii_pool_cap;
#endif
}

void mesh_worker_free(ShardWorker *w) {
    if (!w) return;
#ifndef __wii__
    free(w->arena_base);
#endif
    free(w->wq);
    free(w->wk);
    free(w->wv);
    free(w->wo);
    free(w->w1);
    free(w->w2);
    free(w->w3);
    memset(w, 0, sizeof(*w));
#ifdef __wii__
    w->arena_base = g_wii_pool_base;
    w->arena_cap = g_wii_pool_cap;
#endif
}

const char *mesh_worker_load_shard(ShardWorker *w, const char *path,
                                   int l_start, int l_end,
                                   int has_embed, int has_head) {
    if (!w || !path || !path[0]) return "invalid arguments";
    int allow_shutdown = w->allow_shutdown;
    mesh_worker_free(w);
    mesh_worker_init(w);
    w->allow_shutdown = allow_shutdown;

    ShardSrc src;
    if (src_open(&src, path) < 0) return "failed to open shard model";

    uint8_t hdr[52];
    if (src_read(&src, hdr, 44) < 0) {
        src_close(&src);
        return "truncated model header";
    }
    int v2 = (memcmp(hdr, "WLM2", 4) == 0);
    int v1 = (memcmp(hdr, "WLM1", 4) == 0);
    if (!v1 && !v2) {
        src_close(&src);
        return "bad model magic (expected WLM1/WLM2)";
    }
    if (v2) {
        if (src_read(&src, hdr + 44, 8) < 0) {
            src_close(&src);
            return "truncated WLM2 header";
        }
    }

    ShardConfig c;
    memset(&c, 0, sizeof(c));
    c.dim        = (int32_t)mesh_rd_be32(hdr + 4);
    c.hidden_dim = (int32_t)mesh_rd_be32(hdr + 8);
    c.n_layers   = (int32_t)mesh_rd_be32(hdr + 12);
    c.n_heads    = (int32_t)mesh_rd_be32(hdr + 16);
    c.n_kv_heads = (int32_t)mesh_rd_be32(hdr + 20);
    c.vocab_size = (int32_t)mesh_rd_be32(hdr + 24);
    c.seq_len    = (int32_t)mesh_rd_be32(hdr + 28);
    c.gs         = (int32_t)mesh_rd_be32(hdr + 32);
    c.shared     = (int32_t)mesh_rd_be32(hdr + 36);
    c.flags      = (int32_t)mesh_rd_be32(hdr + 40);
    c.rope_theta = 10000.0f;
    c.norm_eps   = 1e-5f;
    if (v2) {
        c.rope_theta = mesh_rd_bef32(hdr + 44);
        c.norm_eps   = mesh_rd_bef32(hdr + 48);
    } else {
        c.flags = 0;
    }

    if (c.dim <= 0 || c.hidden_dim <= 0 || c.n_layers <= 0 || c.n_heads <= 0 ||
        c.n_kv_heads <= 0 || c.vocab_size <= 0 || c.seq_len <= 0 || c.gs <= 0) {
        src_close(&src);
        return "invalid model config dimensions";
    }
    if ((c.dim % c.n_heads) != 0 || (c.n_heads % c.n_kv_heads) != 0 ||
        (c.dim % c.gs) != 0 || (c.hidden_dim % c.gs) != 0) {
        src_close(&src);
        return "unaligned head/group dimensions";
    }
    int hs = c.dim / c.n_heads;
    if (hs > 256 || (hs & 1) != 0) {
        src_close(&src);
        return "unsupported head size";
    }
    int64_t kv_dim64 = ((int64_t)c.dim * (int64_t)c.n_kv_heads) / (int64_t)c.n_heads;
    if (kv_dim64 <= 0 || kv_dim64 > (int64_t)INT_MAX) {
        src_close(&src);
        return "invalid kv_dim";
    }
    int kv_dim = (int)kv_dim64;
    if ((kv_dim % c.gs) != 0) {
        src_close(&src);
        return "invalid kv_dim alignment";
    }
    if (l_start < 0 || l_start >= l_end || l_end > c.n_layers) {
        src_close(&src);
        return "invalid shard layer range [l_start, l_end)";
    }

    int n_local = l_end - l_start;
    int need_tok = has_embed || (has_head && c.shared);
    int need_wcls = has_head && !c.shared;

    size_t dd = 0, dk = 0, dh = 0, dv = 0;
    size_t m_dd = 0, m_dk = 0, m_dh = 0, m_dv = 0;
    if (safe_mul_sz((size_t)c.dim, (size_t)c.dim, &dd) < 0 ||
        safe_mul_sz((size_t)c.dim, (size_t)kv_dim, &dk) < 0 ||
        safe_mul_sz((size_t)c.dim, (size_t)c.hidden_dim, &dh) < 0 ||
        safe_mul_sz((size_t)c.vocab_size, (size_t)c.dim, &dv) < 0 ||
        qtensor_mem_bytes(dd, c.gs, &m_dd) < 0 ||
        qtensor_mem_bytes(dk, c.gs, &m_dk) < 0 ||
        qtensor_mem_bytes(dh, c.gs, &m_dh) < 0 ||
        qtensor_mem_bytes(dv, c.gs, &m_dv) < 0) {
        src_close(&src);
        return "model dimensions overflow addressable memory";
    }

    size_t need_bytes = 0, t1 = 0, t2 = 0, t3 = 0;
    if (safe_mul_sz((size_t)n_local, (size_t)c.dim, &t1) < 0 ||
        safe_mul_sz(t1, 4U, &t1) < 0 ||
        safe_add_sz(t1, 32U, &t1) < 0 ||
        safe_mul_sz(t1, 2U, &t1) < 0 ||
        safe_add_sz(need_bytes, t1, &need_bytes) < 0) {
        src_close(&src);
        return "overflow calculating rmsnorm bytes";
    }
    if (has_head) {
        if (safe_mul_sz((size_t)c.dim, 4U, &t1) < 0 ||
            safe_add_sz(t1, 32U, &t1) < 0 ||
            safe_add_sz(need_bytes, t1, &need_bytes) < 0) {
            src_close(&src);
            return "overflow calculating rms_final bytes";
        }
    }
    if (need_tok) {
        if (safe_add_sz(m_dv, 64U, &t1) < 0 || safe_add_sz(need_bytes, t1, &need_bytes) < 0) {
            src_close(&src);
            return "overflow calculating tok bytes";
        }
    }
    if (need_wcls) {
        if (safe_add_sz(m_dv, 64U, &t1) < 0 || safe_add_sz(need_bytes, t1, &need_bytes) < 0) {
            src_close(&src);
            return "overflow calculating wcls bytes";
        }
    }
    if (safe_mul_sz(2U, m_dd, &t1) < 0 ||
        safe_mul_sz(2U, m_dk, &t2) < 0 ||
        safe_mul_sz(3U, m_dh, &t3) < 0 ||
        safe_add_sz(t1, t2, &t1) < 0 ||
        safe_add_sz(t1, t3, &t1) < 0 ||
        safe_add_sz(t1, 1024U, &t1) < 0 ||
        safe_mul_sz((size_t)n_local, t1, &t1) < 0 ||
        safe_add_sz(need_bytes, t1, &need_bytes) < 0) {
        src_close(&src);
        return "overflow calculating layer weight bytes";
    }

    size_t run_dim = 0, run_hid = 0, run_att = 0, run_log = 0;
    if (safe_mul_sz((size_t)c.dim, 4U, &run_dim) < 0 ||
        safe_add_sz(run_dim, 32U, &run_dim) < 0 ||
        safe_mul_sz(run_dim, 4U, &run_dim) < 0 ||
        safe_mul_sz((size_t)c.hidden_dim, 4U, &run_hid) < 0 ||
        safe_add_sz(run_hid, 32U, &run_hid) < 0 ||
        safe_mul_sz(run_hid, 2U, &run_hid) < 0 ||
        safe_mul_sz((size_t)c.n_heads, (size_t)c.seq_len, &run_att) < 0 ||
        safe_mul_sz(run_att, 4U, &run_att) < 0 ||
        safe_add_sz(run_att, 32U, &run_att) < 0 ||
        safe_add_sz(need_bytes, run_dim, &need_bytes) < 0 ||
        safe_add_sz(need_bytes, run_hid, &need_bytes) < 0 ||
        safe_add_sz(need_bytes, run_att, &need_bytes) < 0) {
        src_close(&src);
        return "overflow calculating run state bytes";
    }
    if (has_head) {
        if (safe_mul_sz((size_t)c.vocab_size, 4U, &run_log) < 0 ||
            safe_add_sz(run_log, 32U, &run_log) < 0 ||
            safe_add_sz(need_bytes, run_log, &need_bytes) < 0) {
            src_close(&src);
            return "overflow calculating logits bytes";
        }
    }

    size_t kv_bytes = 0, kv_one = 0, kv_total = 0;
    if (safe_mul_sz((size_t)n_local, (size_t)c.seq_len, &kv_bytes) < 0 ||
        safe_mul_sz(kv_bytes, (size_t)kv_dim, &kv_bytes) < 0 ||
        safe_mul_sz(kv_bytes, 4U, &kv_bytes) < 0 ||
        safe_add_sz(kv_bytes, 64U, &kv_one) < 0 ||
        safe_mul_sz(kv_one, 2U * WMSH_MAX_REQS, &kv_total) < 0 ||
        safe_add_sz(need_bytes, kv_total, &need_bytes) < 0 ||
        safe_add_sz(need_bytes, 4096U, &need_bytes) < 0) {
        src_close(&src);
        return "overflow calculating KV cache bytes";
    }

    size_t cap_al = 0;
    if (safe_align32_sz(need_bytes, &cap_al) < 0) {
        src_close(&src);
        return "arena size overflow";
    }

#ifdef __wii__
    if (!w->arena_base || cap_al > w->arena_cap) {
        src_close(&src);
        return "insufficient MEM2 for shard weights and KV cache";
    }
    w->arena_used = 0U;
#else
    w->arena_base = (uint8_t *)aligned_alloc(32U, cap_al);
    if (!w->arena_base) {
        src_close(&src);
        return "out of memory for shard arena";
    }
    w->arena_cap = cap_al;
    w->arena_used = 0U;
#endif

    w->c = c;
    w->l_start = l_start;
    w->l_end = l_end;
    w->n_local = n_local;
    w->has_embed = has_embed ? 1 : 0;
    w->has_head = has_head ? 1 : 0;
    snprintf(w->source_path, sizeof(w->source_path), "%s", path);

    w->wq = (ShardQTensor *)calloc((size_t)n_local, sizeof(ShardQTensor));
    w->wk = (ShardQTensor *)calloc((size_t)n_local, sizeof(ShardQTensor));
    w->wv = (ShardQTensor *)calloc((size_t)n_local, sizeof(ShardQTensor));
    w->wo = (ShardQTensor *)calloc((size_t)n_local, sizeof(ShardQTensor));
    w->w1 = (ShardQTensor *)calloc((size_t)n_local, sizeof(ShardQTensor));
    w->w2 = (ShardQTensor *)calloc((size_t)n_local, sizeof(ShardQTensor));
    w->w3 = (ShardQTensor *)calloc((size_t)n_local, sizeof(ShardQTensor));
    if (!w->wq || !w->wk || !w->wv || !w->wo || !w->w1 || !w->w2 || !w->w3) {
        src_close(&src);
        mesh_worker_free(w);
        return "out of memory for layer tables";
    }

    int tail = c.n_layers - l_end;
    if (load_floats_slice(&src, w, &w->rms_att, l_start, n_local, tail, c.dim) < 0 ||
        load_floats_slice(&src, w, &w->rms_ffn, l_start, n_local, tail, c.dim) < 0 ||
        load_floats_slice(&src, w, &w->rms_final, has_head ? 0 : 1, has_head ? 1 : 0, 0, c.dim) < 0) {
        src_close(&src);
        mesh_worker_free(w);
        return "truncated rmsnorm weights";
    }

    if (need_tok) {
        if (load_qtensor(&src, w, &w->tok, dv, c.gs) < 0) {
            src_close(&src);
            mesh_worker_free(w);
            return "truncated token embedding";
        }
    } else {
        size_t tok_disk = 0;
        if (qtensor_disk_bytes(dv, c.gs, &tok_disk) < 0 || src_skip(&src, tok_disk) < 0) {
            src_close(&src);
            mesh_worker_free(w);
            return "truncated token embedding";
        }
    }

    if (load_layer_qslice(&src, w, w->wq, l_start, l_end, c.n_layers, dd, c.gs) < 0 ||
        load_layer_qslice(&src, w, w->wk, l_start, l_end, c.n_layers, dk, c.gs) < 0 ||
        load_layer_qslice(&src, w, w->wv, l_start, l_end, c.n_layers, dk, c.gs) < 0 ||
        load_layer_qslice(&src, w, w->wo, l_start, l_end, c.n_layers, dd, c.gs) < 0 ||
        load_layer_qslice(&src, w, w->w1, l_start, l_end, c.n_layers, dh, c.gs) < 0 ||
        load_layer_qslice(&src, w, w->w2, l_start, l_end, c.n_layers, dh, c.gs) < 0 ||
        load_layer_qslice(&src, w, w->w3, l_start, l_end, c.n_layers, dh, c.gs) < 0) {
        src_close(&src);
        mesh_worker_free(w);
        return "truncated layer weights";
    }

    if (has_head) {
        if (c.shared) {
            w->wcls = w->tok;
        } else if (load_qtensor(&src, w, &w->wcls, dv, c.gs) < 0) {
            src_close(&src);
            mesh_worker_free(w);
            return "truncated wcls weights";
        }
    }
    src_close(&src);

    w->x   = (float *)arena_alloc(w, (size_t)c.dim * 4U, 32U);
    w->xb  = (float *)arena_alloc(w, (size_t)c.dim * 4U, 32U);
    w->xb2 = (float *)arena_alloc(w, (size_t)c.dim * 4U, 32U);
    w->q   = (float *)arena_alloc(w, (size_t)c.dim * 4U, 32U);
    w->hb  = (float *)arena_alloc(w, (size_t)c.hidden_dim * 4U, 32U);
    w->hb2 = (float *)arena_alloc(w, (size_t)c.hidden_dim * 4U, 32U);
    w->att = (float *)arena_alloc(w, (size_t)c.n_heads * (size_t)c.seq_len * 4U, 32U);
    if (has_head) {
        w->logits = (float *)arena_alloc(w, (size_t)c.vocab_size * 4U, 32U);
    }
    if (!w->x || !w->xb || !w->xb2 || !w->q || !w->hb || !w->hb2 || !w->att || (has_head && !w->logits)) {
        mesh_worker_free(w);
        return "out of memory for run state";
    }

    for (uint32_t r = 0; r < WMSH_MAX_REQS; r++) {
        w->key_cache[r]   = (float *)arena_alloc(w, kv_bytes, 32U);
        w->value_cache[r] = (float *)arena_alloc(w, kv_bytes, 32U);
        if (!w->key_cache[r] || !w->value_cache[r]) {
            mesh_worker_free(w);
            return "out of memory for local KV cache";
        }
    }

    w->loaded = 1;
    return NULL;
}

void mesh_worker_reset_kv(ShardWorker *w, uint32_t req_id, uint32_t prefix_len) {
    if (!w || !w->loaded || req_id >= WMSH_MAX_REQS) return;
    int kv_dim = (int)((int64_t)w->c.dim * w->c.n_kv_heads / w->c.n_heads);
    if (prefix_len >= (uint32_t)w->c.seq_len) return;
    size_t layer_stride = (size_t)w->c.seq_len * (size_t)kv_dim;
    size_t clear_elems = (size_t)((uint32_t)w->c.seq_len - prefix_len) * (size_t)kv_dim;
    size_t start_off = (size_t)prefix_len * (size_t)kv_dim;
    for (int l = 0; l < w->n_local; l++) {
        memset(w->key_cache[req_id] + (size_t)l * layer_stride + start_off, 0, clear_elems * sizeof(float));
        memset(w->value_cache[req_id] + (size_t)l * layer_stride + start_off, 0, clear_elems * sizeof(float));
    }
}

/* ------------------------------------------------------------------ inference math */
static void rmsnorm(float *o, const float *x, const float *w, int n, float eps) {
    float ss = 0.0f;
    for (int j = 0; j < n; j++) ss += x[j] * x[j];
    ss = 1.0f / sqrtf(ss / (float)n + eps);
    for (int j = 0; j < n; j++) o[j] = w[j] * (ss * x[j]);
}

static void softmax(float *x, int n) {
    float mx = x[0];
    for (int i = 1; i < n; i++) if (x[i] > mx) mx = x[i];
    float sum = 0.0f;
    for (int i = 0; i < n; i++) {
        x[i] = expf(x[i] - mx);
        sum += x[i];
    }
    for (int i = 0; i < n; i++) x[i] /= sum;
}

static void matmul_q8_xfp32(float *xout, const float *xf, const ShardQTensor *w, int n, int d, int gs) {
#ifdef GEKKO
    if ((gs & 3) == 0) {
        int d4 = d & ~3;
        matmul_q8_ps_x4(xout, xf, w->q, w->s, n, d4, gs);
        if (d4 < d) {
            const int8_t *wq = w->q + (size_t)d4 * (size_t)n;
            const float *ws = w->s + (size_t)d4 * (size_t)(n / gs);
            if (gs == 32) matmul_q8_ps(xout + d4, xf, wq, ws, n, d - d4);
            else matmul_q8_ps_g4(xout + d4, xf, wq, ws, n, d - d4, gs);
        }
        return;
    }
#endif
    int ng = n / gs;
    for (int r = 0; r < d; r++) {
        const int8_t *wr = w->q + (size_t)r * (size_t)n;
        const float *sr = w->s + (size_t)r * (size_t)ng;
        float row_sum = 0.0f;
        for (int g = 0; g < ng; g++) {
            float gsum = 0.0f;
            const int8_t *wg = wr + (size_t)g * (size_t)gs;
            const float *xg = xf + (size_t)g * (size_t)gs;
            for (int k = 0; k < gs; k++) gsum += (float)wg[k] * xg[k];
            row_sum += gsum * sr[g];
        }
        xout[r] = row_sum;
    }
}

static void att_dot(float *out, const float *q, const float *k, int stride, int hs, int count) {
#ifdef GEKKO
    att_dot_ps(out, q, k, stride * 4, hs, count);
#else
    for (int t = 0; t < count; t++, k += stride) {
        float score = 0.0f;
        for (int i = 0; i < hs; i++) score += q[i] * k[i];
        out[t] = score;
    }
#endif
}

static void att_mix(float *out, const float *a, const float *v, int stride, int hs, int count) {
#ifdef GEKKO
    att_mix_ps(out, a, v, stride * 4, hs, count);
#else
    for (int t = 0; t < count; t++, v += stride) {
        for (int i = 0; i < hs; i++) out[i] += a[t] * v[i];
    }
#endif
}

#define MAX_HEAD_PAIRS 128
static void rope_table(const ShardConfig *c, int pos, float *cs, float *sn) {
    int hs = c->dim / c->n_heads;
    for (int j = 0; j < hs / 2; j++) {
        float a = (float)pos * (1.0f / powf(c->rope_theta, (float)(2 * j) / (float)hs));
        cs[j] = cosf(a);
        sn[j] = sinf(a);
    }
}

static void rope_apply(float *vec, int n, int hs, const float *cs, const float *sn) {
    for (int h = 0; h < n; h += hs) {
        for (int j = 0; j < hs / 2; j++) {
            float *p = vec + h + 2 * j;
            float v0 = p[0], v1 = p[1];
            p[0] = v0 * cs[j] - v1 * sn[j];
            p[1] = v0 * sn[j] + v1 * cs[j];
        }
    }
}

int mesh_worker_forward_step(ShardWorker *w, uint32_t req_id, uint32_t seq_pos,
                             uint16_t flags, const uint8_t *in_buf, uint32_t in_len,
                             uint8_t *out_buf, uint32_t *out_len) {
    if (!w || !w->loaded || !out_buf || !out_len || req_id >= WMSH_MAX_REQS) return -1;
    const ShardConfig *c = &w->c;
    if (seq_pos >= (uint32_t)c->seq_len) return -1;

    int D = c->dim, H = c->hidden_dim, gs = c->gs;
    int kv_dim = (int)((int64_t)D * c->n_kv_heads / c->n_heads);
    int kv_mul = c->n_heads / c->n_kv_heads;
    int hs = D / c->n_heads;
    int pos = (int)seq_pos;
    float *x = w->x;

    if (flags & WMSH_FLAG_INPUT_TOKEN) {
        if (!w->has_embed || in_len != 4U || !in_buf) return -1;
        int32_t tok_id = (int32_t)mesh_rd_be32(in_buf);
        if (tok_id < 0 || tok_id >= c->vocab_size) return -1;
        for (int i = 0; i < D; i++) {
            size_t k = (size_t)tok_id * (size_t)D + (size_t)i;
            x[i] = (float)w->tok.q[k] * w->tok.s[k / (size_t)gs];
        }
    } else {
        if (!in_buf || mesh_unpack_act(x, in_buf, in_len, D, flags) < 0) return -1;
    }

    float rcos[MAX_HEAD_PAIRS], rsin[MAX_HEAD_PAIRS];
    rope_table(c, pos, rcos, rsin);

    for (int l = 0; l < w->n_local; l++) {
        rmsnorm(w->xb, x, w->rms_att + (size_t)l * (size_t)D, D, c->norm_eps);
        size_t loff = (size_t)l * (size_t)c->seq_len * (size_t)kv_dim;
        float *k = w->key_cache[req_id] + loff + (size_t)pos * (size_t)kv_dim;
        float *v = w->value_cache[req_id] + loff + (size_t)pos * (size_t)kv_dim;
        matmul_q8_xfp32(w->q, w->xb, &w->wq[l], D, D, gs);
        matmul_q8_xfp32(k, w->xb, &w->wk[l], D, kv_dim, gs);
        matmul_q8_xfp32(v, w->xb, &w->wv[l], D, kv_dim, gs);

        rope_apply(w->q, D, hs, rcos, rsin);
        rope_apply(k, kv_dim, hs, rcos, rsin);

        float isq = 1.0f / sqrtf((float)hs);
        for (int h = 0; h < c->n_heads; h++) {
            float *q = w->q + (size_t)h * (size_t)hs;
            float *att = w->att + (size_t)h * (size_t)c->seq_len;
            size_t hoff = loff + (size_t)(h / kv_mul) * (size_t)hs;
            att_dot(att, q, w->key_cache[req_id] + hoff, kv_dim, hs, pos + 1);
            for (int t = 0; t <= pos; t++) att[t] *= isq;
            softmax(att, pos + 1);
            float *xb = w->xb + (size_t)h * (size_t)hs;
            memset(xb, 0, (size_t)hs * sizeof(float));
            att_mix(xb, att, w->value_cache[req_id] + hoff, kv_dim, hs, pos + 1);
        }
        matmul_q8_xfp32(w->xb2, w->xb, &w->wo[l], D, D, gs);
        for (int i = 0; i < D; i++) x[i] += w->xb2[i];

        rmsnorm(w->xb, x, w->rms_ffn + (size_t)l * (size_t)D, D, c->norm_eps);
        matmul_q8_xfp32(w->hb, w->xb, &w->w1[l], D, H, gs);
        matmul_q8_xfp32(w->hb2, w->xb, &w->w3[l], D, H, gs);
        for (int i = 0; i < H; i++) {
            float a = w->hb[i];
            w->hb[i] = a * (1.0f / (1.0f + expf(-a))) * w->hb2[i];
        }
        matmul_q8_xfp32(w->xb, w->hb, &w->w2[l], H, D, gs);
        for (int i = 0; i < D; i++) x[i] += w->xb[i];
    }

    if (w->has_head && !(flags & WMSH_FLAG_RETURN_ACT)) {
        if (flags & WMSH_FLAG_NO_LOGITS) {
            mesh_wr_be32(out_buf, seq_pos);
            *out_len = 4U;
            return 0;
        }
        rmsnorm(x, x, w->rms_final, D, c->norm_eps);
        matmul_q8_xfp32(w->logits, x, &w->wcls, D, c->vocab_size, gs);
        int best = 0;
        float best_val = w->logits[0];
        for (int i = 1; i < c->vocab_size; i++) {
            if (w->logits[i] > best_val) {
                best_val = w->logits[i];
                best = i;
            }
        }
        mesh_wr_be32(out_buf + 0, (uint32_t)best);
        mesh_wr_bef32(out_buf + 4, best_val);
        *out_len = 8U;
        return 0;
    }

    uint32_t packed = mesh_pack_act(out_buf, WMSH_MAX_PAYLOAD, x, D, flags);
    if (packed == 0U) return -1;
    *out_len = packed;
    return 0;
}

/* ------------------------------------------------------------------ RPC dispatch */
uint32_t mesh_worker_mem1_free(void) {
#ifdef __wii__
    return (uint32_t)((uintptr_t)SYS_GetArena1Hi() - (uintptr_t)SYS_GetArena1Lo());
#else
    return 0U;
#endif
}

uint32_t mesh_worker_mem2_free(void) {
#ifdef __wii__
    return (uint32_t)((uintptr_t)SYS_GetArena2Hi() - (uintptr_t)SYS_GetArena2Lo());
#else
    return 0U;
#endif
}

int mesh_worker_handle_rpc(ShardWorker *w, const MeshHdr *req_hdr, const uint8_t *req_body,
                           MeshHdr *resp_hdr, uint8_t *resp_body, size_t resp_cap) {
    if (!w || !req_hdr || !resp_hdr) return -1;
    memset(resp_hdr, 0, sizeof(*resp_hdr));
    resp_hdr->magic = WMSH_MAGIC;
    resp_hdr->op = req_hdr->op;
    resp_hdr->flags = req_hdr->flags & (uint16_t)(~WMSH_FLAG_ERR);
    resp_hdr->req_id = req_hdr->req_id;
    resp_hdr->seq_pos = req_hdr->seq_pos;
    resp_hdr->payload_len = 0U;

    if (req_hdr->magic != WMSH_MAGIC || req_hdr->payload_len > WMSH_MAX_PAYLOAD) {
        resp_hdr->flags |= WMSH_FLAG_ERR;
        return -1;
    }

    switch (req_hdr->op) {
        case WMSH_OP_HELLO: {
            if (!resp_body || resp_cap < 32U) { resp_hdr->flags |= WMSH_FLAG_ERR; return -1; }
            mesh_wr_be32(resp_body + 0, WMSH_PROTO_VER);
            mesh_wr_be32(resp_body + 4, (uint32_t)mesh_net_nic_mode());
            mesh_wr_be32(resp_body + 8, mesh_worker_mem1_free());
            mesh_wr_be32(resp_body + 12, mesh_worker_mem2_free());
            mesh_wr_be32(resp_body + 16, WMSH_MAX_PAYLOAD);
            mesh_wr_be16(resp_body + 20, w->loaded ? (uint16_t)w->l_start : 0U);
            mesh_wr_be16(resp_body + 22, w->loaded ? (uint16_t)w->l_end : 0U);
            mesh_wr_be32(resp_body + 24, w->loaded ? (uint32_t)w->c.dim : 0U);
            mesh_wr_be32(resp_body + 28, w->loaded ? (uint32_t)w->c.seq_len : 0U);
            resp_hdr->payload_len = 32U;
            return 0;
        }
        case WMSH_OP_PING: {
            if (req_hdr->payload_len > resp_cap) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            if (req_hdr->payload_len > 0U) {
                if (!req_body || !resp_body) { resp_hdr->flags |= WMSH_FLAG_ERR; return -1; }
                memcpy(resp_body, req_body, req_hdr->payload_len);
            }
            resp_hdr->payload_len = req_hdr->payload_len;
            return 0;
        }
        case WMSH_OP_LOAD_SHARD: {
            if (req_hdr->payload_len < 8U || !req_body) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            uint16_t ls = mesh_rd_be16(req_body + 0);
            uint16_t le = mesh_rd_be16(req_body + 2);
            uint8_t has_embed = req_body[4];
            uint8_t has_head = req_body[5];
            uint16_t plen = mesh_rd_be16(req_body + 6);
            if (plen == 0U || plen > 511U || (uint32_t)(8U + plen) != req_hdr->payload_len) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            char path[512];
            memcpy(path, req_body + 8, plen);
            path[plen] = '\0';
            if (memchr(path, '\0', plen) != NULL) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            const char *err = mesh_worker_load_shard(w, path, (int)ls, (int)le, (int)has_embed, (int)has_head);
            if (err != NULL) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                size_t elen = strlen(err);
                if (elen > resp_cap) elen = resp_cap;
                if (elen > 0U && resp_body) memcpy(resp_body, err, elen);
                resp_hdr->payload_len = (uint32_t)elen;
                return -1;
            }
            if (resp_body && resp_cap >= 8U) {
                mesh_wr_be32(resp_body + 0, (uint32_t)w->c.dim);
                mesh_wr_be32(resp_body + 4, (uint32_t)w->c.seq_len);
                resp_hdr->payload_len = 8U;
            }
            return 0;
        }
        case WMSH_OP_RESET_KV: {
            if (!w->loaded || req_hdr->req_id >= WMSH_MAX_REQS || req_hdr->payload_len != 4U || !req_body) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            uint32_t prefix_len = mesh_rd_be32(req_body);
            if (prefix_len > (uint32_t)w->c.seq_len) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            mesh_worker_reset_kv(w, req_hdr->req_id, prefix_len);
            return 0;
        }
        case WMSH_OP_FORWARD_STEP: {
            if (!w->loaded || req_hdr->req_id >= WMSH_MAX_REQS ||
                req_hdr->seq_pos >= (uint32_t)w->c.seq_len ||
                !resp_body || resp_cap < WMSH_MAX_PAYLOAD) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            uint32_t out_len = 0U;
            if (mesh_worker_forward_step(w, req_hdr->req_id, req_hdr->seq_pos, req_hdr->flags,
                                         req_body, req_hdr->payload_len,
                                         resp_body, &out_len) < 0) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            resp_hdr->payload_len = out_len;
            return 0;
        }
        case WMSH_OP_ALLREDUCE: {
            if (!w->loaded || req_hdr->req_id >= WMSH_MAX_REQS || !req_body ||
                !resp_body || resp_cap < WMSH_MAX_PAYLOAD) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            int D = w->c.dim;
            if (mesh_unpack_act(w->xb, req_body, req_hdr->payload_len, D, req_hdr->flags) < 0) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            for (int i = 0; i < D; i++) w->x[i] += w->xb[i];
            uint32_t out_len = mesh_pack_act(resp_body, resp_cap, w->x, D, req_hdr->flags);
            if (out_len == 0U) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            resp_hdr->payload_len = out_len;
            return 0;
        }
        case WMSH_OP_SHUTDOWN: {
            if (!w->allow_shutdown || req_hdr->payload_len != 0U) {
                resp_hdr->flags |= WMSH_FLAG_ERR;
                return -1;
            }
            return 1;
        }
        case WMSH_OP_ASR_WHISTLE: /* host bridge only: no Whistle/Mirage/Needle 3 engine on a mesh worker */
        case WMSH_OP_VLM_MIRAGE:
        case WMSH_OP_TOOL_NEEDLE3:
        default:
            resp_hdr->flags |= WMSH_FLAG_ERR;
            return -1;
    }
}

int mesh_worker_serve_client_buf(ShardWorker *w, int client_fd, volatile int *stop_flag,
                                 uint8_t *rx_buf, uint8_t *tx_buf) {
    if (!w || !rx_buf || !tx_buf) return -1;
    int rc = 0;
    while (!stop_flag || !(*stop_flag)) {
        uint8_t hraw[20];
#ifdef __wii__
        /* Wait for first byte of header without timing out idle persistent connections */
        for (;;) {
            if (stop_flag && *stop_flag) return rc;
            s32 n1 = net_recv((s32)client_fd, hraw, 1, 0);
            if (n1 == 1) break;
            if (n1 == -EAGAIN || n1 == -EWOULDBLOCK) {
                usleep(2000);
                continue;
            }
            return rc;
        }
        if (mesh_recv_exact_ex(client_fd, hraw + 1, 19, stop_flag, 5000) < 0) break;
#else
        struct pollfd pfd;
        pfd.fd = client_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 50);
        if (pr == 0) continue;
        if (pr < 0) {
            if (stop_flag && *stop_flag) break;
            if (errno == EINTR) continue;
            break;
        }
        if (mesh_recv_exact_ex(client_fd, hraw, 20, stop_flag, 5000) < 0) break;
#endif

        MeshHdr req_hdr, resp_hdr;
        mesh_hdr_decode(hraw, &req_hdr);

        if (req_hdr.magic != WMSH_MAGIC || req_hdr.payload_len > WMSH_MAX_PAYLOAD) {
            memset(&resp_hdr, 0, sizeof(resp_hdr));
            resp_hdr.magic = WMSH_MAGIC;
            resp_hdr.op = req_hdr.op;
            resp_hdr.flags = (uint16_t)(req_hdr.flags | WMSH_FLAG_ERR);
            resp_hdr.req_id = req_hdr.req_id;
            resp_hdr.seq_pos = req_hdr.seq_pos;
            resp_hdr.payload_len = 0U;
            mesh_hdr_encode(hraw, &resp_hdr);
            (void)mesh_send_all_ex(client_fd, hraw, 20, stop_flag, 2000);
            rc = -1;
            break;
        }

        if (req_hdr.payload_len > 0U) {
            if (mesh_recv_exact_ex(client_fd, rx_buf, req_hdr.payload_len, stop_flag, 10000) < 0) {
                rc = -1;
                break;
            }
        }

        int hrc = mesh_worker_handle_rpc(w, &req_hdr, rx_buf, &resp_hdr, tx_buf + 20, WMSH_MAX_PAYLOAD);
        mesh_hdr_encode(tx_buf, &resp_hdr);
        if (mesh_send_all_ex(client_fd, tx_buf, 20U + resp_hdr.payload_len, stop_flag, 5000) < 0) {
            rc = -1;
            break;
        }
        if (hrc == 1) {
            if (stop_flag) *stop_flag = 1;
            break;
        }
    }
    return rc;
}

int mesh_worker_serve_client(ShardWorker *w, int client_fd, volatile int *stop_flag) {
    uint8_t *rx_buf = (uint8_t *)malloc(WMSH_MAX_PAYLOAD + 64U);
    uint8_t *tx_buf = (uint8_t *)malloc(WMSH_MAX_PAYLOAD + 64U);
    if (!rx_buf || !tx_buf) {
        free(rx_buf);
        free(tx_buf);
        return -1;
    }
    int rc = mesh_worker_serve_client_buf(w, client_fd, stop_flag, rx_buf, tx_buf);
    free(rx_buf);
    free(tx_buf);
    return rc;
}
