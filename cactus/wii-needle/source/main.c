#ifndef __wii__
#define _POSIX_C_SOURCE 200809L
#endif

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __wii__
#include <errno.h>
#include <fat.h>
#include <gccore.h>
#include <malloc.h>
#include <ogc/lwp_watchdog.h>
#include <sys/stat.h>
#include <wiiuse/wpad.h>
#else
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <errno.h>
#include <sys/stat.h>
#include <time.h>
#endif

static FILE *g_log_file = NULL;

static void wnl_logf(const char *fmt, ...) {
    va_list ap1;
    va_start(ap1, fmt);
    vprintf(fmt, ap1);
    va_end(ap1);
    if (g_log_file) {
        va_list ap2;
        va_start(ap2, fmt);
        vfprintf(g_log_file, fmt, ap2);
        va_end(ap2);
        fflush(g_log_file);
    }
}

#include "cact_header.h"
#include "golden_prompts.h"
#include "needle.h"

/* Keep >= 2.5 MiB (2621440 B) MEM1 headroom untouched for libogc, stack, and libc heap. */
#define MIN_MEM1_HEADROOM_BYTES (2621440U)

/* ------------------------------------------------------------------ timing */
#ifdef __wii__
typedef u64 wnl_tick_t;
static wnl_tick_t wnl_now(void) { return gettime(); }
static uint64_t wnl_diff_us(wnl_tick_t t0, wnl_tick_t t1) {
    return (uint64_t)ticks_to_microsecs(diff_ticks(t0, t1));
}
#else
typedef uint64_t wnl_tick_t;
static wnl_tick_t wnl_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
static uint64_t wnl_diff_us(wnl_tick_t t0, wnl_tick_t t1) {
    return (t1 - t0 + 500ULL) / 1000ULL;
}
#endif

/* ------------------------------------------------------------------ split MEM1 / MEM2 arena */
typedef struct {
    uintptr_t mem1_lo_boot;
    uintptr_t mem1_hi_boot;
    uintptr_t mem2_lo_boot;
    uintptr_t mem2_hi_boot;
    size_t    mem1_used;
    size_t    mem2_used;
    int       spillovers;
    size_t    spill_bytes;
#ifndef __wii__
    void    **host_ptrs;
    int       n_host_ptrs;
    int       cap_host_ptrs;
#endif
} ArenaCtx;

static void arena_init(ArenaCtx *a) {
    memset(a, 0, sizeof(*a));
#ifdef __wii__
    a->mem1_lo_boot = (uintptr_t)SYS_GetArena1Lo();
    a->mem1_hi_boot = (uintptr_t)SYS_GetArena1Hi();
    a->mem2_lo_boot = (uintptr_t)SYS_GetArena2Lo();
    a->mem2_hi_boot = (uintptr_t)SYS_GetArena2Hi();
#endif
}

static void arena_rewind(ArenaCtx *a) {
#ifdef __wii__
    SYS_SetArena1Hi((void *)a->mem1_hi_boot);
    SYS_SetArena2Hi((void *)a->mem2_hi_boot);
#else
    for (int i = 0; i < a->n_host_ptrs; i++) {
        free(a->host_ptrs[i]);
    }
    free(a->host_ptrs);
    a->host_ptrs = NULL;
    a->n_host_ptrs = 0;
    a->cap_host_ptrs = 0;
#endif
    a->mem1_used = 0;
    a->mem2_used = 0;
    a->spillovers = 0;
    a->spill_bytes = 0;
}

#ifdef __wii__
static void *arena_alloc_mem1_down(ArenaCtx *a, size_t n) {
    if (n > SIZE_MAX - 31U) return NULL;
    size_t aligned = (n == 0U) ? 32U : ((n + 31U) & ~(size_t)31U);
    uintptr_t lo = (uintptr_t)SYS_GetArena1Lo();
    uintptr_t hi = (uintptr_t)SYS_GetArena1Hi();
    uintptr_t top = hi & ~(uintptr_t)31U;
    if (top <= lo || (size_t)(top - lo) < MIN_MEM1_HEADROOM_BYTES) return NULL;
    if ((size_t)(top - lo) - MIN_MEM1_HEADROOM_BYTES < aligned) return NULL;
    uintptr_t p = top - aligned;
    SYS_SetArena1Hi((void *)p);
    a->mem1_used += (size_t)(hi - p);
    return (void *)p;
}
#endif

static void *arena_alloc_mem2_down(ArenaCtx *a, size_t n) {
    if (n > SIZE_MAX - 31U) return NULL;
    size_t aligned = (n == 0U) ? 32U : ((n + 31U) & ~(size_t)31U);
#ifdef __wii__
    uintptr_t lo = (uintptr_t)SYS_GetArena2Lo();
    uintptr_t hi = (uintptr_t)SYS_GetArena2Hi();
    uintptr_t top = hi & ~(uintptr_t)31U;
    if (top <= lo || (size_t)(top - lo) < aligned) return NULL;
    uintptr_t p = top - aligned;
    SYS_SetArena2Hi((void *)p);
    a->mem2_used += (size_t)(hi - p);
    return (void *)p;
#else
    void *p = NULL;
    if (posix_memalign(&p, 32U, aligned) != 0) p = NULL;
    if (!p) return NULL;
    if (a->n_host_ptrs >= a->cap_host_ptrs) {
        int new_cap = a->cap_host_ptrs ? a->cap_host_ptrs * 2 : 512;
        void **np = (void **)realloc(a->host_ptrs, (size_t)new_cap * sizeof(void *));
        if (!np) { free(p); return NULL; }
        a->host_ptrs = np;
        a->cap_host_ptrs = new_cap;
    }
    a->host_ptrs[a->n_host_ptrs++] = p;
    a->mem2_used += aligned;
    return p;
#endif
}

static void *arena_alloc_cb(size_t bytes, int tier, void *ctx) {
    ArenaCtx *a = (ArenaCtx *)ctx;
#ifdef __wii__
    if (tier == NEEDLE_MEM_SCRATCH || tier == NEEDLE_MEM_META) {
        void *p = arena_alloc_mem1_down(a, bytes);
        if (p) return p;
        void *p2 = arena_alloc_mem2_down(a, bytes);
        if (p2) {
            size_t ab = (bytes == 0U) ? 32U : ((bytes <= SIZE_MAX - 31U) ? ((bytes + 31U) & ~(size_t)31U) : bytes);
            a->spillovers++;
            a->spill_bytes += ab;
        }
        return p2;
    }
    return arena_alloc_mem2_down(a, bytes);
#else
    (void)tier;
    return arena_alloc_mem2_down(a, bytes);
#endif
}

static size_t heap_used_bytes(void) {
#if defined(__wii__)
    struct mallinfo mi = mallinfo();
    return (size_t)(unsigned int)mi.uordblks;
#elif defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
    struct mallinfo2 mi = mallinfo2();
    return (size_t)mi.uordblks;
#elif defined(__GLIBC__)
    struct mallinfo mi = mallinfo();
    return (size_t)(unsigned int)mi.uordblks;
#else
    return 0U;
#endif
}

/* ------------------------------------------------------------------ Wii console & exit */
#ifdef __wii__
static void *g_xfb = NULL;
static GXRModeObj *g_rmode = NULL;
static volatile int g_want_exit = 0, g_want_poweroff = 0;

static void on_reset(u32 irq, void *ctx) { (void)irq; (void)ctx; g_want_exit = 1; }
static void on_power(void) { g_want_poweroff = 1; }
static void on_wpad_power(s32 chan) { (void)chan; g_want_poweroff = 1; }

static int have_loader_stub(void) {
    return *(volatile u32 *)0x80001804 == 0x53545542U && *(volatile u32 *)0x80001808 == 0x48415858U;
}
#endif

/* ------------------------------------------------------------------ file + json helpers */
static uint8_t *load_file_arena(const char *path, ArenaCtx *a, int try_mem1_first,
                                size_t *out_len, uint64_t *out_read_us, int *out_in_mem1) {
    struct stat st;
    if (stat(path, &st) != 0) {
        wnl_logf("ERROR load_file_arena(%s): stat failed errno=%d\n", path, errno);
        return NULL;
    }
    if (!S_ISREG(st.st_mode)) {
        wnl_logf("ERROR load_file_arena(%s): not regular file mode=0x%x\n", path, (unsigned)st.st_mode);
        return NULL;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        wnl_logf("ERROR load_file_arena(%s): fopen failed errno=%d\n", path, errno);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) { wnl_logf("ERROR fseek(%s)\n", path); fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 512L * 1024L * 1024L) { wnl_logf("ERROR ftell(%s)=%ld\n", path, sz); fclose(f); return NULL; }
    rewind(f);

    uint8_t *buf = NULL;
    int in_mem1 = 0;
#ifdef __wii__
    if (try_mem1_first && (size_t)sz <= SIZE_MAX - 31U) {
        /* Leave space for hot decode scratch (~512 KiB) + MIN_MEM1_HEADROOM_BYTES in MEM1 */
        uintptr_t lo = (uintptr_t)SYS_GetArena1Lo();
        uintptr_t hi = (uintptr_t)SYS_GetArena1Hi();
        uintptr_t top = hi & ~(uintptr_t)31U;
        size_t need = ((size_t)sz + 31U) & ~(size_t)31U;
        size_t reserve = (size_t)MIN_MEM1_HEADROOM_BYTES + 524288U;
        if (top > lo && (size_t)(top - lo) >= reserve && (size_t)(top - lo) - reserve >= need) {
            buf = (uint8_t *)arena_alloc_mem1_down(a, (size_t)sz);
            if (buf) in_mem1 = 1;
        }
    }
    if (!buf) {
        buf = (uint8_t *)arena_alloc_mem2_down(a, (size_t)sz);
    }
#else
    (void)try_mem1_first;
    buf = (uint8_t *)arena_alloc_mem2_down(a, (size_t)sz);
#endif
    if (!buf) { wnl_logf("ERROR OOM arena(%s, %ld B)\n", path, sz); fclose(f); return NULL; }

    const size_t CHUNK = 262144U;
    size_t done = 0;
    wnl_tick_t t0 = wnl_now();
    while (done < (size_t)sz) {
        size_t want = ((size_t)sz - done) < CHUNK ? ((size_t)sz - done) : CHUNK;
        size_t got = fread(buf + done, 1, want, f);
        if (got == 0) { wnl_logf("ERROR fread(%s) at %lu/%ld\n", path, (unsigned long)done, sz); fclose(f); return NULL; }
        done += got;
    }
    if (out_read_us) *out_read_us = wnl_diff_us(t0, wnl_now());
    fclose(f);
    *out_len = (size_t)sz;
    if (out_in_mem1) *out_in_mem1 = in_mem1;
    return buf;
}

static void json_escape(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0U) return;
    size_t j = 0U;
    for (size_t i = 0U; src && src[i] != '\0'; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            if (j + 2U >= cap) break;
            dst[j++] = '\\';
            dst[j++] = (char)c;
        } else if (c == '\n') {
            if (j + 2U >= cap) break;
            dst[j++] = '\\';
            dst[j++] = 'n';
        } else if (c == '\r') {
            if (j + 2U >= cap) break;
            dst[j++] = '\\';
            dst[j++] = 'r';
        } else if (c == '\t') {
            if (j + 2U >= cap) break;
            dst[j++] = '\\';
            dst[j++] = 't';
        } else if (c < 0x20U || c == 0x7FU) {
            if (j + 6U >= cap) break;
            snprintf(dst + j, cap - j, "\\u%04x", (unsigned)c);
            j += 6U;
        } else {
            if (j + 1U >= cap) break;
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static int extract_tool_name(const char *txt, char *out_name, size_t cap) {
    const char *p = strstr(txt, "\"name\":\"");
    if (!p) { out_name[0] = '\0'; return -1; }
    p += 8;
    size_t j = 0;
    while (*p && *p != '"' && j + 1 < cap) {
        out_name[j++] = *p++;
    }
    out_name[j] = '\0';
    return (*p == '"') ? 0 : -1;
}

/* ------------------------------------------------------------------ checkpoint dump (host parity) */
typedef struct {
    FILE *f;
    int   first;
} CkptDumpCtx;

static void ckpt_dump_cb(int stage, int layer_idx, const float *data, int rows, int cols, void *ctx) {
    CkptDumpCtx *c = (CkptDumpCtx *)ctx;
    if (!c || !c->f) return;

    const char *sname = NULL;
    if (stage == 0 && (layer_idx == 0 || layer_idx == 5 || layer_idx == 11)) sname = "enc_layer";
    else if (stage == 1) sname = "enc_final_norm";
    else if (stage == 2 && (layer_idx == 0 || layer_idx == 3 || layer_idx == 7)) sname = "dec_layer";
    else if (stage == 3) sname = "dec_final_norm";
    else return;

    int total = rows * cols;
    double ss = 0.0, ma = 0.0;
    for (int i = 0; i < total; i++) {
        double v = (double)data[i];
        ss += v * v;
        ma += fabs(v);
    }
    double l2 = sqrt(ss);
    double mean_abs = ma / (double)total;
    uint64_t h = needle_fnv1a64_f32_le(data, total);

    fprintf(c->f, "%s\n    {\"stage\": \"%s\", \"layer\": %d, \"rows\": %d, \"cols\": %d, "
            "\"l2_norm\": %.6f, \"mean_abs\": %.6f, \"f32_fnv1a64\": \"0x%016llx\", \"first8_row0\": [",
            c->first ? "" : ",", sname, layer_idx, rows, cols, l2, mean_abs, (unsigned long long)h);
    c->first = 0;
    int k8 = cols < 8 ? cols : 8;
    for (int i = 0; i < k8; i++) {
        fprintf(c->f, "%s%.6f", i ? ", " : "", (double)data[i]);
    }
    fprintf(c->f, "]}");
}

/* ------------------------------------------------------------------ .cact inspector CLI */
static int run_cact_inspect(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        printf("ERROR: not a regular file: %s\n", path);
        return 1;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("ERROR: cannot open %s\n", path);
        return 1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        printf("ERROR: cannot seek %s\n", path);
        return 1;
    }
    long sz = ftell(f);
    rewind(f);
    if (sz <= 0 || sz > 256L * 1024L * 1024L) {
        fclose(f);
        printf("ERROR: invalid size (%ld) for %s\n", sz, path);
        return 1;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return 1; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return 1; }
    fclose(f);

    CactHeader hdr;
    CactSummary sum;
    char err[128];
    if (cact_parse_header(buf, (size_t)sz, &hdr, err, sizeof(err)) != 0) {
        printf("ERROR cact_parse_header: %s\n", err);
        free(buf);
        return 1;
    }
    if (cact_validate_directory(buf, (size_t)sz, &hdr, NULL, 0U, &sum, err, sizeof(err)) != 0) {
        printf("ERROR cact_validate_directory: %s\n", err);
        free(buf);
        return 1;
    }
    printf("CACT_INSPECT OK: %s (%ld B)\n", path, sz);
    printf("  tag=0x%08x num_tensors=%u codebook_len=%u er040_runtime_allowed=%d\n",
           (unsigned)hdr.tag, (unsigned)hdr.num_tensors, (unsigned)hdr.codebook_len,
           cact_er040_runtime_allowed());
    printf("  d_model=%u layers=%u heads=%u/%u qk_hd=%u v_hd=%u vocab=%u max_seq=%u rope_theta=%.1f\n",
           (unsigned)hdr.d_model, (unsigned)hdr.num_layers, (unsigned)hdr.num_heads,
           (unsigned)hdr.num_kv_heads, (unsigned)hdr.qk_head_dim, (unsigned)hdr.v_head_dim,
           (unsigned)hdr.vocab_size, (unsigned)hdr.max_seq_len, (double)hdr.rope_theta);
    printf("  tensors: FP16=%u FP32=%u CQ_2b=%u CQ_4b=%u CQ_other=%u RAW=%u (gs=%u has_tok=%d tok_bytes=%llu)\n",
           (unsigned)sum.count_fp16, (unsigned)sum.count_fp32, (unsigned)sum.count_cq_2b,
           (unsigned)sum.count_cq_4b, (unsigned)sum.count_cq_other, (unsigned)sum.count_raw,
           (unsigned)sum.cq_group_size_first, sum.has_tokenizer,
           (unsigned long long)sum.tokenizer_bytes);
    free(buf);
    return 0;
}

/* ------------------------------------------------------------------ suite runner */
typedef struct {
    char     tag[32];
    char     path[256];
    uint32_t bits;
    uint32_t group_size;
    size_t   model_bytes;
    int      model_in_mem1;
    double   sd_read_ms;
    double   sd_read_mib_s;
    double   load_ms;

    uintptr_t mem1_lo_post_init;
    uintptr_t mem1_hi_boot;
    uintptr_t mem1_hi_after;
    size_t    mem1_used_bytes;
    size_t    mem1_headroom_bytes;
    uintptr_t mem2_lo_boot;
    uintptr_t mem2_hi_boot;
    uintptr_t mem2_hi_after;
    size_t    mem2_used_bytes;
    size_t    mem2_free_after_bytes;
    int       spillovers;
    size_t    spill_bytes;
    size_t    heap_boot;
    size_t    heap_after_load;
    size_t    heap_after_suite;
    long      heap_drift_bytes;

    int       tok_exact_count;
    int       exact_bf16_count;
    int       tool_name_match_count;
    int       ps_scalar_parity_case0;
    double    total_encode_ms;
    double    total_decode_ms;
    int       total_gen_tokens;
    double    mean_encode_ms;
    double    mean_decode_tok_s;

    int       case_enc_len[NUM_GOLDEN_CASES];
    int       case_tok_exact[NUM_GOLDEN_CASES];
    double    case_enc_ms[NUM_GOLDEN_CASES];
    double    case_dec_ms[NUM_GOLDEN_CASES];
    double    case_dec_tok_s[NUM_GOLDEN_CASES];
    int       case_exact_bf16[NUM_GOLDEN_CASES];
    int       case_tool_match[NUM_GOLDEN_CASES];
    NeedleGenResult case_res[NUM_GOLDEN_CASES];
} ModelSuiteReport;

static int run_golden_suite(const char *path, const char *tag, ArenaCtx *arena,
                            int max_enc_cap, int max_dec_cap,
                            const char *ckpt_json_path,
                            ModelSuiteReport *rep) {
    memset(rep, 0, sizeof(*rep));
    snprintf(rep->tag, sizeof(rep->tag), "%s", tag);
    snprintf(rep->path, sizeof(rep->path), "%s", path);

    arena_rewind(arena);
    rep->heap_boot = heap_used_bytes();
#ifdef __wii__
    rep->mem1_lo_post_init = (uintptr_t)SYS_GetArena1Lo();
    rep->mem1_hi_boot      = (uintptr_t)SYS_GetArena1Hi();
    rep->mem2_lo_boot      = (uintptr_t)SYS_GetArena2Lo();
    rep->mem2_hi_boot      = (uintptr_t)SYS_GetArena2Hi();
#endif

    size_t mlen = 0;
    uint64_t read_us = 0;
    int in_mem1 = 0;
    uint8_t *mbuf = load_file_arena(path, arena, 1, &mlen, &read_us, &in_mem1);
    if (!mbuf) {
        wnl_logf("ERROR: failed to read %s\n", path);
        return -1;
    }
    rep->model_bytes   = mlen;
    rep->model_in_mem1 = in_mem1;
    rep->sd_read_ms    = (double)read_us / 1000.0;
    rep->sd_read_mib_s = (read_us > 0ULL) ? (((double)mlen / 1048576.0) / ((double)read_us / 1000000.0)) : 0.0;

    static NeedleModel model;
    wnl_tick_t tl0 = wnl_now();
    const char *err = needle_load(&model, mbuf, mlen, max_enc_cap, max_dec_cap, arena_alloc_cb, arena);
    rep->load_ms = (double)wnl_diff_us(tl0, wnl_now()) / 1000.0;
    if (err) {
        wnl_logf("ERROR needle_load(%s): %s\n", path, err);
        return -1;
    }

    rep->bits       = model.cfg.bits;
    rep->group_size = model.cfg.group_size;
    rep->heap_after_load = heap_used_bytes();
#ifdef __wii__
    rep->mem1_hi_after         = (uintptr_t)SYS_GetArena1Hi();
    rep->mem2_hi_after         = (uintptr_t)SYS_GetArena2Hi();
    rep->mem1_used_bytes       = arena->mem1_used;
    rep->mem1_headroom_bytes   = (size_t)(rep->mem1_hi_after - (uintptr_t)SYS_GetArena1Lo());
    rep->mem2_used_bytes       = arena->mem2_used;
    rep->mem2_free_after_bytes = (size_t)(rep->mem2_hi_after - (uintptr_t)SYS_GetArena2Lo());
#else
    rep->mem1_used_bytes       = arena->mem1_used;
    rep->mem2_used_bytes       = arena->mem2_used;
#endif
    rep->spillovers  = arena->spillovers;
    rep->spill_bytes = arena->spill_bytes;

    wnl_logf("  Loaded [%s] bits=%u gs=%u (%lu B, %s) in %.1f ms | read=%.1f ms (%.2f MiB/s)\n",
             tag, (unsigned)rep->bits, (unsigned)rep->group_size, (unsigned long)mlen,
             in_mem1 ? "MEM1" : "MEM2", rep->load_ms, rep->sd_read_ms, rep->sd_read_mib_s);
#ifdef __wii__
    wnl_logf("  MEM1 used=%.2f MiB headroom=%.2f MiB | MEM2 used=%.2f MiB free=%.2f MiB | spill=%d\n",
             (double)rep->mem1_used_bytes / 1048576.0,
             (double)rep->mem1_headroom_bytes / 1048576.0,
             (double)rep->mem2_used_bytes / 1048576.0,
             (double)rep->mem2_free_after_bytes / 1048576.0,
             rep->spillovers);
#endif

    FILE *f_ckpt = NULL;
    if (ckpt_json_path) {
        f_ckpt = fopen(ckpt_json_path, "wb");
        if (f_ckpt) fprintf(f_ckpt, "{\n  \"bits\": %u,\n  \"cases\": [\n", (unsigned)rep->bits);
    }

    int tok_ids[256];
    for (int ci = 0; ci < NUM_GOLDEN_CASES; ci++) {
        const GoldenCase *gc = &GOLDEN_CASES[ci];
        int nid = needle_tok_encode(&model, gc->prompt_text, 1, tok_ids, 256);
        int tok_ok = (nid == gc->n_input_ids);
        if (tok_ok) {
            for (int k = 0; k < nid; k++) {
                if (tok_ids[k] != gc->input_ids[k]) { tok_ok = 0; break; }
            }
        }
        rep->case_enc_len[ci]   = nid;
        rep->case_tok_exact[ci] = tok_ok;
        if (tok_ok) rep->tok_exact_count++;

        CkptDumpCtx cctx = {f_ckpt, 1};
        if (f_ckpt) {
            fprintf(f_ckpt, "%s  {\"id\": \"%s\", \"checkpoints\": [", ci ? ",\n" : "", gc->id);
        }

        model.use_ps = 1;
        wnl_tick_t te0 = wnl_now();
        if (needle_encode(&model, tok_ids, nid, f_ckpt ? ckpt_dump_cb : NULL, f_ckpt ? &cctx : NULL) != 0) {
            if (f_ckpt) fclose(f_ckpt);
            return -1;
        }
        uint64_t enc_us = wnl_diff_us(te0, wnl_now());

        NeedleGenResult *res = &rep->case_res[ci];
        memset(res, 0, sizeof(*res));
        int cur_tok = model.tok.loaded ? model.tok.eos_id : 1;
        int eos_id  = cur_tok;
        double log_sum = 0.0, prob_sum = 0.0, prob_min = 1.0;

        wnl_tick_t td0 = wnl_now();
        for (int step = 0; step < 128 && step < model.max_dec_len; step++) {
            float prob = 0.0f;
            int nxt = needle_decode_step(&model, step, cur_tok,
                                         (f_ckpt && step == 0) ? ckpt_dump_cb : NULL,
                                         (f_ckpt && step == 0) ? &cctx : NULL,
                                         &prob);
            if (nxt < 0) {
                if (f_ckpt) fclose(f_ckpt);
                return -1;
            }
            res->token_ids[res->n_tokens++] = nxt;
            double pd = (double)prob;
            if (pd < 1e-30) pd = 1e-30;
            log_sum += log(pd);
            prob_sum += (double)prob;
            if (step == 0 || (double)prob < prob_min) prob_min = (double)prob;
            cur_tok = nxt;
            if (nxt == eos_id) break;
        }
        uint64_t dec_us = wnl_diff_us(td0, wnl_now());

        if (f_ckpt) fprintf(f_ckpt, "\n  ]}");

        if (res->n_tokens > 0) {
            res->token_prob_geom_mean = exp(log_sum / (double)res->n_tokens);
            res->token_prob_mean      = prob_sum / (double)res->n_tokens;
            res->token_prob_min       = prob_min;
        }
        res->tokens_fnv1a64 = needle_fnv1a64_i32_le(res->token_ids, res->n_tokens);
        needle_tok_decode(&model, res->token_ids, res->n_tokens, 1, res->text, sizeof(res->text));
        res->text_fnv1a64 = needle_fnv1a64_bytes((const uint8_t *)res->text, strlen(res->text));

        double enc_ms = (double)enc_us / 1000.0;
        double dec_ms = (double)dec_us / 1000.0;
        double dec_tps = (dec_us > 0ULL) ? ((double)res->n_tokens * 1000000.0 / (double)dec_us) : 0.0;
        rep->case_enc_ms[ci]    = enc_ms;
        rep->case_dec_ms[ci]    = dec_ms;
        rep->case_dec_tok_s[ci] = dec_tps;
        rep->total_encode_ms   += enc_ms;
        rep->total_decode_ms   += dec_ms;
        rep->total_gen_tokens  += res->n_tokens;

        int exact_bf16 = (res->tokens_fnv1a64 == gc->golden_tokens_fnv1a64);
        char got_tool[64], exp_tool[64];
        int tool_ok = (extract_tool_name(res->text, got_tool, sizeof(got_tool)) == 0 &&
                       extract_tool_name(gc->golden_text, exp_tool, sizeof(exp_tool)) == 0 &&
                       strcmp(got_tool, exp_tool) == 0);
        rep->case_exact_bf16[ci] = exact_bf16;
        rep->case_tool_match[ci] = tool_ok;
        if (exact_bf16) rep->exact_bf16_count++;
        if (tool_ok) rep->tool_name_match_count++;

        wnl_logf("  [%02d/10] %-23s enc=%6.1fms dec=%2dtok %5.2f tok/s conf=%.3f tok=%s tool=%s FNV=%016llx\n",
                 ci + 1, gc->id, enc_ms, res->n_tokens, dec_tps, res->token_prob_geom_mean,
                 tok_ok ? "OK" : "DIFF", tool_ok ? "OK" : "FAIL",
                 (unsigned long long)res->tokens_fnv1a64);
    }

    if (f_ckpt) {
        fprintf(f_ckpt, "\n  ]\n}\n");
        fclose(f_ckpt);
    }

    /* Verify PS vs Scalar parity on case 0 using identical encoded tokens */
    {
        const GoldenCase *gc0 = &GOLDEN_CASES[0];
        int c0_ids[256];
        int c0_nid = needle_tok_encode(&model, gc0->prompt_text, 1, c0_ids, 256);
        NeedleGenResult r_sc;
        model.use_ps = 0;
        if (c0_nid > 0 &&
            needle_generate_greedy(&model, c0_ids, c0_nid, 128, &r_sc) == 0 &&
            r_sc.tokens_fnv1a64 == rep->case_res[0].tokens_fnv1a64) {
            rep->ps_scalar_parity_case0 = 1;
        }
        model.use_ps = 1;
    }

    rep->heap_after_suite = heap_used_bytes();
    rep->heap_drift_bytes = (long)rep->heap_after_suite - (long)rep->heap_after_load;
    rep->mean_encode_ms   = rep->total_encode_ms / (double)NUM_GOLDEN_CASES;
    rep->mean_decode_tok_s = (rep->total_decode_ms > 0.0)
        ? ((double)rep->total_gen_tokens * 1000.0 / rep->total_decode_ms)
        : 0.0;

    wnl_logf("  Summary [%s]: enc_mean=%.1fms dec=%.2f tok/s tool=%d/10 bf16_exact=%d/10 tok_parity=%d/10 ps_vs_sc=%d heap_drift=%ld B\n",
             tag, rep->mean_encode_ms, rep->mean_decode_tok_s,
             rep->tool_name_match_count, rep->exact_bf16_count, rep->tok_exact_count,
             rep->ps_scalar_parity_case0, rep->heap_drift_bytes);
    return 0;
}

static int append_fmt(char *buf, size_t cap, int pos, const char *fmt, ...) {
    if (pos < 0 || (size_t)pos >= cap) return (int)cap - 1;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + pos, cap - (size_t)pos, fmt, ap);
    va_end(ap);
    if (n <= 0) return pos;
    size_t next = (size_t)pos + (size_t)n;
    return (next < cap) ? (int)next : (int)(cap - 1U);
}

static int append_report_json(char *buf, size_t cap, int pos, const ModelSuiteReport *rep, int is_last) {
    char esc_tag[128], esc_path[512];
    json_escape(rep->tag, esc_tag, sizeof(esc_tag));
    json_escape(rep->path, esc_path, sizeof(esc_path));
    pos = append_fmt(
        buf, cap, pos,
        "    \"%s\": {\n"
        "      \"model_path\": \"%s\",\n"
        "      \"bits\": %u, \"group_size\": %u, \"model_bytes\": %lu, \"model_in_mem1\": %d,\n"
        "      \"sd_read_ms\": %.3f, \"sd_read_mib_s\": %.3f, \"load_ms\": %.3f,\n"
        "      \"memory\": {\n"
        "        \"mem1_lo_post_init\": \"0x%08lx\", \"mem1_hi_boot\": \"0x%08lx\", \"mem1_hi_after\": \"0x%08lx\",\n"
        "        \"mem1_used_bytes\": %lu, \"mem1_headroom_bytes\": %lu,\n"
        "        \"mem2_lo_boot\": \"0x%08lx\", \"mem2_hi_boot\": \"0x%08lx\", \"mem2_hi_after\": \"0x%08lx\",\n"
        "        \"mem2_used_bytes\": %lu, \"mem2_free_after_bytes\": %lu,\n"
        "        \"spillover_count\": %d, \"spillover_bytes\": %lu,\n"
        "        \"heap_boot_bytes\": %lu, \"heap_after_load_bytes\": %lu, \"heap_after_suite_bytes\": %lu, \"heap_drift_bytes\": %ld\n"
        "      },\n"
        "      \"summary\": {\n"
        "        \"tok_parity_exact\": %d, \"tool_name_match\": %d, \"bf16_exact_match\": %d, \"num_cases\": %d,\n"
        "        \"ps_vs_scalar_case0_parity\": %d, \"mean_encode_ms\": %.3f, \"total_encode_ms\": %.3f,\n"
        "        \"total_decode_ms\": %.3f, \"total_gen_tokens\": %d, \"decode_tok_per_s\": %.3f\n"
        "      },\n"
        "      \"cases\": [\n",
        esc_tag, esc_path, (unsigned)rep->bits, (unsigned)rep->group_size,
        (unsigned long)rep->model_bytes, rep->model_in_mem1,
        rep->sd_read_ms, rep->sd_read_mib_s, rep->load_ms,
        (unsigned long)rep->mem1_lo_post_init, (unsigned long)rep->mem1_hi_boot, (unsigned long)rep->mem1_hi_after,
        (unsigned long)rep->mem1_used_bytes, (unsigned long)rep->mem1_headroom_bytes,
        (unsigned long)rep->mem2_lo_boot, (unsigned long)rep->mem2_hi_boot, (unsigned long)rep->mem2_hi_after,
        (unsigned long)rep->mem2_used_bytes, (unsigned long)rep->mem2_free_after_bytes,
        rep->spillovers, (unsigned long)rep->spill_bytes,
        (unsigned long)rep->heap_boot, (unsigned long)rep->heap_after_load,
        (unsigned long)rep->heap_after_suite, rep->heap_drift_bytes,
        rep->tok_exact_count, rep->tool_name_match_count, rep->exact_bf16_count, NUM_GOLDEN_CASES,
        rep->ps_scalar_parity_case0, rep->mean_encode_ms, rep->total_encode_ms,
        rep->total_decode_ms, rep->total_gen_tokens, rep->mean_decode_tok_s);

    for (int ci = 0; ci < NUM_GOLDEN_CASES; ci++) {
        if ((size_t)pos + 2048U >= cap) return -1;
        const GoldenCase *gc = &GOLDEN_CASES[ci];
        const NeedleGenResult *r = &rep->case_res[ci];
        char esc_id[128], esc_txt[1024];
        json_escape(gc->id, esc_id, sizeof(esc_id));
        json_escape(r->text, esc_txt, sizeof(esc_txt));
        pos = append_fmt(
            buf, cap, pos,
            "        {\"id\": \"%s\", \"enc_tokens\": %d, \"tok_parity_exact\": %d, "
            "\"encode_ms\": %.3f, \"decode_ms\": %.3f, \"gen_tokens\": %d, \"decode_tok_per_s\": %.3f, "
            "\"token_prob_geom_mean\": %.6f, \"token_prob_min\": %.6f, \"token_prob_mean\": %.6f, "
            "\"exact_bf16\": %d, \"tool_match\": %d, "
            "\"output_tokens_fnv1a64\": \"0x%016llx\", \"output_text_fnv1a64\": \"0x%016llx\", "
            "\"token_ids\": [",
            esc_id, rep->case_enc_len[ci], rep->case_tok_exact[ci],
            rep->case_enc_ms[ci], rep->case_dec_ms[ci], r->n_tokens, rep->case_dec_tok_s[ci],
            r->token_prob_geom_mean, r->token_prob_min, r->token_prob_mean,
            rep->case_exact_bf16[ci], rep->case_tool_match[ci],
            (unsigned long long)r->tokens_fnv1a64, (unsigned long long)r->text_fnv1a64);
        for (int k = 0; k < r->n_tokens; k++) {
            if ((size_t)pos + 256U >= cap) return -1;
            pos = append_fmt(buf, cap, pos, "%s%d", k ? "," : "", r->token_ids[k]);
        }
        pos = append_fmt(buf, cap, pos,
                         "], \"greedy_output_text\": \"%s\"}%s\n",
                         esc_txt, (ci + 1 < NUM_GOLDEN_CASES) ? "," : "");
    }
    if ((size_t)pos + 32U >= cap) return -1;
    pos = append_fmt(buf, cap, pos, "      ]\n    }%s\n", is_last ? "" : ",");
    return pos;
}

/* ------------------------------------------------------------------ main */
int main(int argc, char **argv) {
#ifdef __wii__
    VIDEO_Init();
    WPAD_Init();
    PAD_Init();
    SYS_SetResetCallback(on_reset);
    SYS_SetPowerCallback(on_power);
    WPAD_SetPowerButtonCallback(on_wpad_power);

    g_rmode = VIDEO_GetPreferredMode(NULL);
    g_xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(g_rmode));
    console_init(g_xfb, 20, 20, g_rmode->fbWidth, g_rmode->xfbHeight,
                 g_rmode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(g_rmode);
    VIDEO_SetNextFramebuffer(g_xfb);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (g_rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
    printf("\x1b[2;0H");

    int arg_base = (argc >= 1 && argv[0] &&
                    (strstr(argv[0], ".dol") != NULL || strstr(argv[0], ".elf") != NULL)) ? 1 : 0;
    const char *platform_name = "wii-broadway-729mhz-gekko-ps";
    const char *mode_arg = "wait";
    int fat_ok = fatInitDefault() ? 1 : 0;
    if (fat_ok) {
        mkdir("sd:/apps", 0777);
        mkdir("sd:/apps/wii-needle", 0777);
        g_log_file = fopen("sd:/apps/wii-needle/wii_needle.log", "wb");
    }
    wnl_logf("BOOT argc=%d arg_base=%d\n", argc, arg_base);
    for (int i = 0; i < argc; i++) {
        wnl_logf("  argv[%d]=%s\n", i, argv[i] ? argv[i] : "(null)");
    }
#else
    int arg_base = 1;
    const char *platform_name = "host-x86_64-c99";
    const char *mode_arg = "done";
#endif

    int rc = 0;
    int do_selftest = 0;
    int do_suite_golden = 0;
    int do_suite_both = 0;
    const char *wnl_path = NULL;
    const char *cact_path = NULL;
    const char *prompt_text = NULL;
    const char *out_json = NULL;
    const char *ckpt_json = NULL;
    const char *tag = "run";

    for (int i = arg_base; i < argc; i++) {
        const char *a = argv[i];
        if (!a || !a[0]) continue;
        if (strcmp(a, "--selftest") == 0) do_selftest = 1;
        else if (strcmp(a, "--suite-golden") == 0) do_suite_golden = 1;
        else if (strcmp(a, "--suite-both") == 0) do_suite_both = 1;
        else if (strcmp(a, "--wnl") == 0) {
            if (i + 1 >= argc) { wnl_logf("ERROR: missing value for --wnl\n"); rc = 1; goto cleanup_exit; }
            wnl_path = argv[++i];
        } else if (strcmp(a, "--cact-inspect") == 0) {
            if (i + 1 >= argc) { wnl_logf("ERROR: missing value for --cact-inspect\n"); rc = 1; goto cleanup_exit; }
            cact_path = argv[++i];
        } else if (strcmp(a, "--prompt") == 0) {
            if (i + 1 >= argc) { wnl_logf("ERROR: missing value for --prompt\n"); rc = 1; goto cleanup_exit; }
            prompt_text = argv[++i];
        } else if (strcmp(a, "--out") == 0) {
            if (i + 1 >= argc) { wnl_logf("ERROR: missing value for --out\n"); rc = 1; goto cleanup_exit; }
            out_json = argv[++i];
        } else if (strcmp(a, "--dump-ckpts") == 0) {
            if (i + 1 >= argc) { wnl_logf("ERROR: missing value for --dump-ckpts\n"); rc = 1; goto cleanup_exit; }
            ckpt_json = argv[++i];
        } else if (strcmp(a, "--tag") == 0) {
            if (i + 1 >= argc) { wnl_logf("ERROR: missing value for --tag\n"); rc = 1; goto cleanup_exit; }
            tag = argv[++i];
        } else if (strcmp(a, "--mode") == 0) {
            if (i + 1 >= argc) { wnl_logf("ERROR: missing value for --mode\n"); rc = 1; goto cleanup_exit; }
            mode_arg = argv[++i];
        } else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            printf("Usage: wii-needle [--selftest] [--cact-inspect <file.cact>] "
                   "[--wnl <file.wnl> (--suite-golden | --prompt <text>)] "
                   "[--suite-both] [--out <file.json>] [--dump-ckpts <file.json>] [--mode wait|exit]\n");
            goto cleanup_exit;
        } else {
            wnl_logf("ERROR: unknown argument '%s'\n", a);
            rc = 1;
            goto cleanup_exit;
        }
    }

#ifdef __wii__
    if (!do_selftest && !cact_path && !wnl_path && !do_suite_golden && !do_suite_both) {
        do_suite_both = 1;
    }
    if (!out_json) out_json = "sd:/apps/wii-needle/wii_needle_bench.json";
#endif

    if ((do_suite_golden || prompt_text) && !wnl_path) {
        wnl_logf("ERROR: --suite-golden and --prompt require --wnl <file.wnl>\n");
        rc = 1;
        goto cleanup_exit;
    }

    wnl_logf("=== Wii-Needle C99 Runtime (%s) ===\n", platform_name);

    if (do_selftest) {
        int cr = cact_header_selftest();
        if (cr != 0) {
            wnl_logf("FAIL: cact_header_selftest rc=%d\n", cr);
            rc = 1;
            goto cleanup_exit;
        }
        int nr = needle_selftest(1);
        if (nr != 0) {
            wnl_logf("FAIL: needle_selftest rc=%d\n", nr);
            rc = 1;
            goto cleanup_exit;
        }
        wnl_logf("SELFTEST PASS: cact_header_v3 (ER-040 gated) + WNL1 q8/q4 + WNLT tokenizer + PS kernels OK\n");
        if (!cact_path && !wnl_path && !do_suite_both && !do_suite_golden) goto cleanup_exit;
    }

    if (cact_path) {
        rc = run_cact_inspect(cact_path);
        goto cleanup_exit;
    }

    static ArenaCtx arena;
    arena_init(&arena);

#ifdef __wii__
    if (fat_ok) {
        /* Always verify selftest on physical Wii before running inference benchmarks */
        int cr = cact_header_selftest();
        int nr = (cr == 0) ? needle_selftest(1) : 0;
        if (cr != 0 || nr != 0) {
            wnl_logf("ERROR: hardware kernel selftest failed! cr=%d nr=%d\n", cr, nr);
            rc = 1;
            goto cleanup_exit;
        }
        wnl_logf("Wii selftest PASS (cact_v3 + WNL1 q8/q4 + PS matmul_q4/q8 + att_ps)\n");
    } else {
        wnl_logf("ERROR: SD card fatInitDefault() failed\n");
        rc = 1;
        goto cleanup_exit;
    }
    const int max_enc_cap = 512;
    const int max_dec_cap = 256;
#else
    const int max_enc_cap = 1024;
    const int max_dec_cap = 256;
#endif

    if (prompt_text && wnl_path) {
        size_t mlen = 0;
        uint64_t rus = 0;
        int in_m1 = 0;
        uint8_t *mbuf = load_file_arena(wnl_path, &arena, 1, &mlen, &rus, &in_m1);
        if (!mbuf) { printf("ERROR: cannot open %s\n", wnl_path); rc = 1; goto cleanup_exit; }
        static NeedleModel model;
        const char *err = needle_load(&model, mbuf, mlen, max_enc_cap, max_dec_cap, arena_alloc_cb, &arena);
        if (err) { printf("ERROR needle_load: %s\n", err); arena_rewind(&arena); rc = 1; goto cleanup_exit; }
        int ids[256];
        int nid = needle_tok_encode(&model, prompt_text, 1, ids, 256);
        if (nid <= 0 || nid > max_enc_cap) {
            printf("ERROR: invalid/overlong encoded prompt (%d tokens)\n", nid);
            arena_rewind(&arena);
            rc = 1;
            goto cleanup_exit;
        }
        NeedleGenResult res;
        memset(&res, 0, sizeof(res));
        wnl_tick_t t0 = wnl_now();
        if (needle_generate_greedy(&model, ids, nid, 128, &res) != 0) {
            printf("ERROR: needle_generate_greedy failed\n");
            arena_rewind(&arena);
            rc = 1;
            goto cleanup_exit;
        }
        double ms = (double)wnl_diff_us(t0, wnl_now()) / 1000.0;
        printf("PROMPT (%d tok) -> %d gen tok in %.1f ms | conf_geom=%.4f | fnv1a=0x%016llx\n%s\n",
               nid, res.n_tokens, ms, res.token_prob_geom_mean,
               (unsigned long long)res.tokens_fnv1a64, res.text);
        arena_rewind(&arena);
        goto cleanup_exit;
    }

    static ModelSuiteReport reports[2];
    int n_reports = 0;

    if (do_suite_both) {
        const char *p_q8 = "sd:/apps/wii-needle/needle_v1_q8.wnl";
        const char *p_q4 = "sd:/apps/wii-needle/needle_v1_q4.wnl";
#ifndef __wii__
        p_q8 = "build/needle_v1_q8.wnl";
        p_q4 = "build/needle_v1_q4.wnl";
#endif
        if (run_golden_suite(p_q8, "int8", &arena, max_enc_cap, max_dec_cap, NULL, &reports[n_reports]) == 0) {
            n_reports++;
        } else {
            rc = 1;
        }
        if (run_golden_suite(p_q4, "int4", &arena, max_enc_cap, max_dec_cap, NULL, &reports[n_reports]) == 0) {
            n_reports++;
        } else {
            rc = 1;
        }
        arena_rewind(&arena);
    } else if (do_suite_golden && wnl_path) {
        if (run_golden_suite(wnl_path, tag, &arena, max_enc_cap, max_dec_cap, ckpt_json, &reports[0]) == 0) {
            n_reports = 1;
        } else {
            rc = 1;
        }
        arena_rewind(&arena);
    }

    if (n_reports > 0 && out_json) {
        const size_t json_cap = 131072U;
        char *json_buf = (char *)malloc(json_cap);
        if (!json_buf) {
            printf("ERROR: OOM allocating json_buf\n");
            rc = 1;
            goto cleanup_exit;
        }
        char esc_plat[128];
        json_escape(platform_name, esc_plat, sizeof(esc_plat));
        int jpos = append_fmt(json_buf, json_cap, 0,
                              "{\n  \"schema_version\": 1,\n  \"platform\": \"%s\",\n"
                              "  \"er040_runtime_allowed\": %d,\n  \"runs\": {\n",
                              esc_plat, cact_er040_runtime_allowed());
        int json_ok = 1;
        for (int i = 0; i < n_reports; i++) {
            jpos = append_report_json(json_buf, json_cap, jpos, &reports[i], i + 1 == n_reports);
            if (jpos < 0) { json_ok = 0; break; }
        }
        if (json_ok && (size_t)jpos + 16U < json_cap) {
            jpos = append_fmt(json_buf, json_cap, jpos, "  }\n}\n");
        } else {
            json_ok = 0;
        }

        if (!json_ok) {
            printf("ERROR: benchmark JSON exceeded %lu B capacity\n", (unsigned long)json_cap);
            rc = 1;
        } else {
#ifdef __wii__
            if (fat_ok) {
                mkdir("sd:/apps", 0777);
                mkdir("sd:/apps/wii-needle", 0777);
            }
#endif
            FILE *fj = fopen(out_json, "wb");
            if (fj) {
                size_t wrote = fwrite(json_buf, 1, (size_t)jpos, fj);
                int f_err = ferror(fj) || fflush(fj) != 0;
                if (fclose(fj) != 0 || wrote != (size_t)jpos || f_err) {
                    wnl_logf("ERROR: incomplete write to %s\n", out_json);
                    rc = 1;
                } else {
                    wnl_logf("Wrote benchmark JSON -> %s (%d B)\n", out_json, jpos);
                }
            } else {
                wnl_logf("ERROR: failed to write %s (errno=%d)\n", out_json, errno);
                rc = 1;
            }
        }
        free(json_buf);
    }

cleanup_exit:
#ifdef __wii__
    wnl_logf("cleanup_exit rc=%d mode=%s stub=%d\n", rc, mode_arg, have_loader_stub());
    if (g_log_file) { fclose(g_log_file); g_log_file = NULL; }
    if (fat_ok) fatUnmount("sd");
    int auto_exit = (strcmp(mode_arg, "exit") == 0 || strcmp(mode_arg, "autoexit") == 0);
    if (auto_exit && have_loader_stub()) {
        printf("Auto-returning to Homebrew Channel in 3s...\n");
        for (int f = 0; f < 180; f++) {
            WPAD_ScanPads();
            PAD_ScanPads();
            if (g_want_poweroff) SYS_ResetSystem(SYS_POWEROFF, 0, 0);
            if (g_want_exit || (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START)) break;
            VIDEO_WaitVSync();
        }
        exit(rc);
    }

    printf("Done (rc=%d). Press HOME (or START) to return to HBC.\n", rc);
    while (SYS_MainLoop()) {
        WPAD_ScanPads();
        PAD_ScanPads();
        if (g_want_poweroff) SYS_ResetSystem(SYS_POWEROFF, 0, 0);
        if (g_want_exit || (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START)) {
            if (have_loader_stub()) exit(rc);
            break;
        }
        VIDEO_WaitVSync();
    }
#else
    (void)mode_arg;
#endif
    return rc;
}
