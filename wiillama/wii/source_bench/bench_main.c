// WiiLlama Raw Hardware Telemetry & Host Parity Runner (wiillama-bench).
// Single-file deterministic benchmark compiling for both physical Wii (__wii__)
// and Linux x86_64 host parity. Fixed 128-token decode buffers and raw 256 KiB SD
// reads avoid UI redraw and dynamic allocation noise inside timed regions.

#ifndef __wii__
#define _POSIX_C_SOURCE 200809L
#endif

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef __wii__
#include <fat.h>
#include <gccore.h>
#include <malloc.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include "model260k_bin.h"
#include "tok32k_bin.h"
#include "tok512_bin.h"
#include "tokchat_bin.h"
#else
#include <malloc.h>
#include <time.h>
#endif

#include "llm.h"

#if !defined(__wii__) && defined(HOST_BENCH_FP32)
// Exact scalar float32 reference matching Broadway paired-single matmul_ps.S (W_int8 * x_fp32).
void matmul_q8_ps_g4(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d, int gs) {
    int ng = n / gs;
    for (int r = 0; r < d; r++) {
        const int8_t *wr = w + (size_t)r * n;
        const float *sr = ws + (size_t)r * ng;
        float row_sum = 0.0f;
        for (int g = 0; g < ng; g++) {
            float gsum = 0.0f;
            const int8_t *wg = wr + g * gs;
            const float *xg = x + g * gs;
            for (int k = 0; k < gs; k++) gsum += (float)wg[k] * xg[k];
            row_sum += gsum * sr[g];
        }
        xout[r] = row_sum;
    }
}

void matmul_q8_ps(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d) {
    matmul_q8_ps_g4(xout, x, w, ws, n, d, 32);
}

void matmul_q8_ps_x4(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d, int gs) {
    matmul_q8_ps_g4(xout, x, w, ws, n, d, gs);
}

void att_dot_ps(float *out, const float *q, const float *k, int stride_bytes, int hs, int count) {
    int stride = stride_bytes / 4;
    for (int t = 0; t < count; t++) {
        const float *kt = k + (size_t)t * stride;
        float s = 0.0f;
        for (int i = 0; i < hs; i++) s += q[i] * kt[i];
        out[t] = s;
    }
}

void att_mix_ps(float *out, const float *a, const float *v, int stride_bytes, int hs, int count) {
    int stride = stride_bytes / 4;
    for (int t = 0; t < count; t++) {
        const float *vt = v + (size_t)t * stride;
        float at = a[t];
        for (int i = 0; i < hs; i++) out[i] += at * vt[i];
    }
}
#endif

// External paired-single symbols when building on Wii or HOST_BENCH_FP32.
#if defined(GEKKO)
void matmul_q8_ps(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d);
void matmul_q8_ps_g4(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d, int gs);
void matmul_q8_ps_x4(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d, int gs);
void att_dot_ps(float *out, const float *q, const float *k, int stride_bytes, int hs, int count);
void att_mix_ps(float *out, const float *a, const float *v, int stride_bytes, int hs, int count);
#endif

// ------------------------------------------------------------------ timing & memory
#ifdef __wii__
typedef u64 bench_tick_t;
static bench_tick_t tick_now(void) { return gettime(); }
static uint64_t tick_diff_us(bench_tick_t t0, bench_tick_t t1) {
    return (uint64_t)ticks_to_microsecs(diff_ticks(t0, t1));
}
#else
typedef uint64_t bench_tick_t;
static bench_tick_t tick_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
static uint64_t tick_diff_us(bench_tick_t t0, bench_tick_t t1) {
    return (t1 - t0 + 500ULL) / 1000ULL;
}
#endif

static size_t g_mem2_used = 0;
static size_t g_mem2_spill_bytes = 0;
static int g_mem2_spill_count = 0;

#ifndef __wii__
static void *g_host_ptrs[64];
static int g_nhost_ptrs = 0;
#endif

static void *bench_mem2_alloc(size_t n) {
    size_t aligned = (n + 31U) & ~(size_t)31U;
#ifdef __wii__
    uintptr_t lo = ((uintptr_t)SYS_GetArena2Lo() + 31U) & ~(uintptr_t)31U;
    uintptr_t hi = (uintptr_t)SYS_GetArena2Hi();
    if (lo + aligned > hi) {
        g_mem2_spill_count++;
        g_mem2_spill_bytes += n;
        return malloc(n);
    }
    SYS_SetArena2Lo((void *)(lo + aligned));
    g_mem2_used += aligned;
    return (void *)lo;
#else
    void *p = aligned_alloc(32U, aligned ? aligned : 32U);
    if (p && g_nhost_ptrs < 64) g_host_ptrs[g_nhost_ptrs++] = p;
    g_mem2_used += aligned;
    return p;
#endif
}

static size_t heap_used_bytes(void) {
#if defined(__wii__)
    struct mallinfo mi = mallinfo();
    return (size_t)(unsigned int)mi.uordblks;
#elif defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
    struct mallinfo2 mi = mallinfo2();
    return (size_t)mi.uordblks;
#else
    struct mallinfo mi = mallinfo();
    return (size_t)(unsigned int)mi.uordblks;
#endif
}

// ------------------------------------------------------------------ Wii console & exit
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

// ------------------------------------------------------------------ helpers
static int cmp_u64(const void *a, const void *b) {
    uint64_t ua = *(const uint64_t *)a, ub = *(const uint64_t *)b;
    return ua < ub ? -1 : (ua > ub ? 1 : 0);
}

// Endian-invariant 64-bit FNV-1a over canonical little-endian bytes of each int32 token ID.
static uint64_t fnv1a_tokens(const int *toks, int n) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (int i = 0; i < n; i++) {
        uint32_t v = (uint32_t)toks[i];
        for (int b = 0; b < 4; b++) {
            h ^= (uint64_t)((v >> (b * 8)) & 0xffU);
            h *= 0x100000001b3ULL;
        }
    }
    return h;
}

static void json_escape(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 7 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') { dst[j++] = '\\'; dst[j++] = (char)c; }
        else if (c == '\n') { dst[j++] = '\\'; dst[j++] = 'n'; }
        else if (c == '\r') { dst[j++] = '\\'; dst[j++] = 'r'; }
        else if (c == '\t') { dst[j++] = '\\'; dst[j++] = 't'; }
        else if (c >= 0x20 && c < 0x7f) { dst[j++] = (char)c; }
        else { dst[j++] = '?'; }
    }
    dst[j] = '\0';
}

static uint8_t *load_file_raw(const char *path, size_t *out_len, uint64_t *out_read_us, int use_mem2) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *buf = use_mem2 ? (uint8_t *)bench_mem2_alloc((size_t)sz) : (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    const size_t CHUNK = 262144U;
    size_t done = 0;
    bench_tick_t t0 = tick_now();
    while (done < (size_t)sz) {
        size_t want = ((size_t)sz - done) < CHUNK ? ((size_t)sz - done) : CHUNK;
        size_t got = fread(buf + done, 1, want, f);
        if (got == 0) { fclose(f); return NULL; }
        done += got;
    }
    *out_read_us = tick_diff_us(t0, tick_now());
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

static void noop_emit(const char *piece, void *ud) { (void)piece; (void)ud; }

// Numeric paired-single / reference kernel verification matching llm_selftest().
static void measure_kernel_selftest(int *out_bad, float *out_worst_rel) {
#if defined(GEKKO)
    enum { N = 416, R = 11 };
    static float x[N] __attribute__((aligned(32)));
    static float ws[N * R / 4], out[R + 1], kv[R * 104 + 8], mix[64];
    static int8_t w[N * R] __attribute__((aligned(32)));
    unsigned r = 1;
    float worst = 0.0f;
    int bad = 0;
    for (int i = 0; i < N; i++) { r = r * 1103515245U + 12345U; x[i] = ((int)((r >> 16) & 1023U) - 512) / 100.0f; }
    for (int i = 0; i < N * R; i++) { r = r * 1103515245U + 12345U; w[i] = (int8_t)(r >> 16); }
    for (int i = 0; i < N * R / 4; i++) { r = r * 1103515245U + 12345U; ws[i] = ((r >> 16) & 1023U) / 5000.0f; }
    for (int i = 0; i < R * 104 + 8; i++) { r = r * 1103515245U + 12345U; kv[i] = ((int)((r >> 16) & 1023U) - 512) / 300.0f; }

    static const int gss[4] = {32, 52, 8, 4};
    for (int g = 0; g < 4; g++) {
        int gs = gss[g];
        for (int d = 1; d <= R; d++) {
            out[d] = 1234.5f;
            int d4 = d & ~3;
            matmul_q8_ps_x4(out, x, w, ws, N, d4, gs);
            if (d4 < d) {
                const int8_t *wq = w + (size_t)d4 * N;
                const float *wsc = ws + (size_t)d4 * (N / gs);
                if (gs == 32) matmul_q8_ps(out + d4, x, wq, wsc, N, d - d4);
                else matmul_q8_ps_g4(out + d4, x, wq, wsc, N, d - d4, gs);
            }
            if (out[d] != 1234.5f) bad++;
            for (int i = 0; i < d; i++) {
                float v = 0.0f, mag = 1.0f;
                for (int j = 0; j < N; j++) {
                    float p = (float)w[i * N + j] * x[j] * ws[(i * N + j) / gs];
                    v += p;
                    mag += fabsf(p);
                }
                float e = fabsf(out[i] - v) / mag;
                if (e > worst) worst = e;
                if (!(e < 1e-4f)) bad++;
            }
        }
    }
    for (int hs = 2; hs <= 48; hs += 2) {
        for (int n = 1; n <= R; n++) {
            out[n] = 1234.5f;
            att_dot_ps(out, x, kv, 104 * 4, hs, n);
            if (out[n] != 1234.5f) bad++;
            for (int i = 0; i < 64; i++) mix[i] = (float)i;
            att_mix_ps(mix, x, kv, 104 * 4, hs, n);
            for (int t = 0; t < n; t++) {
                float v = 0.0f;
                for (int i = 0; i < hs; i++) v += x[i] * kv[t * 104 + i];
                float e = fabsf(out[t] - v) / 50.0f;
                if (e > worst) worst = e;
                if (!(e < 1e-4f)) bad++;
            }
            for (int i = 0; i < 64; i++) {
                float v = (float)i;
                if (i < hs) {
                    for (int t = 0; t < n; t++) v += x[t] * kv[t * 104 + i];
                }
                float e = fabsf(mix[i] - v) / 50.0f;
                if (e > worst) worst = e;
                if (!(e < 1e-4f)) bad++;
            }
        }
    }
    *out_bad = bad;
    *out_worst_rel = worst;
#else
    *out_bad = 0;
    *out_worst_rel = 0.0f;
#endif
}

typedef struct {
    int steps;
    int prompt_tokens;
    int first_eos_step;
    double ttft_warm_ms;
    double ttft_cold_ms;
    double total_decode_ms;
    double tok_per_s;
    double mean_ms;
    double min_ms;
    double p50_ms;
    double p95_ms;
    double max_ms;
    uint64_t fnv1a64;
    int first16[16];
    char preview[240];
} DecodeStats;

static const char *STOCK_SYS_PROMPT =
    "You are Llami, a friendly AI assistant inside a Nintendo Wii. Keep answers short and simple.";
static const char *const STOCK_EXAMPLES[] = {
    "Hi! What's your name?", "Hi! I'm Llami, a tiny AI assistant.",
    "What are you running on?", "I run right on a Nintendo Wii, using its little PowerPC processor!",
    "What is the sun made of?", "The sun is a huge ball of hot gas, mostly hydrogen and helium.",
    NULL};

static const char *BENCH_CHAT_PROMPT =
    "Explain in simple words how rainbows form in the sky after rain.";
static const char *BENCH_STORY_PROMPT =
    "Once upon a time in a quiet green valley, a curious little fox found a shiny key near the river.";

#define DEC_STEPS 128

static void clear_kv(Model *m) {
    int kv_dim = m->c.dim * m->c.n_kv_heads / m->c.n_heads;
    size_t bytes = (size_t)m->c.n_layers * (size_t)m->c.seq_len * (size_t)kv_dim * sizeof(float);
    memset(m->key_cache, 0, bytes);
    memset(m->value_cache, 0, bytes);
}

static int build_chat_turn_tokens(Chat *c, Tokenizer *t, const char *user_msg, int *out_toks) {
    int n = 0, tmp[512], nt = 0;
    char buf[512];
    snprintf(buf, sizeof(buf), "user\n%s", user_msg);
    out_toks[n++] = c->im_start;
    tok_encode(t, buf, 0, 0, tmp, &nt);
    for (int i = 0; i < nt; i++) out_toks[n++] = tmp[i];
    out_toks[n++] = c->im_end;
    tok_encode(t, "\n", 0, 0, tmp, &nt);
    for (int i = 0; i < nt; i++) out_toks[n++] = tmp[i];
    out_toks[n++] = c->im_start;
    tok_encode(t, "assistant\n", 0, 0, tmp, &nt);
    for (int i = 0; i < nt; i++) out_toks[n++] = tmp[i];
    return n;
}

static void run_decode_pass(Model *m, Tokenizer *tok, Sampler *s, Chat *chat_opt,
                            int chat_mode, double chat_prime_ms,
                            float temp, int topk, float topp, float rep_pen, uint64_t seed,
                            int steps, LlmProf *prof_opt, DecodeStats *st) {
    static uint64_t step_us[DEC_STEPS];
    static uint64_t sorted_us[DEC_STEPS];
    static int gen_ids[DEC_STEPS];
    static int hist_buf[2048];
    int prompt_toks[512];
    int np = 0;
    int pos = 0;
    int prefix_len = 0;

    if (steps <= 0 || steps > DEC_STEPS) steps = DEC_STEPS;

    memset(st, 0, sizeof(*st));
    st->first_eos_step = -1;
    clear_kv(m);
    llm_set_prof(m, NULL);

    if (chat_mode && chat_opt) {
        chat_prime(chat_opt, m, tok, STOCK_EXAMPLES);
        pos = chat_opt->prefix_len;
        prefix_len = chat_opt->prefix_len;
    }

    sampler_init(s, m->c.vocab_size, temp, topp, seed);
    s->topk = topk;
    s->rep_penalty = rep_pen;

    bench_tick_t t_ttft0 = tick_now();
    if (chat_mode && chat_opt) {
        np = build_chat_turn_tokens(chat_opt, tok, BENCH_CHAT_PROMPT, prompt_toks);
    } else {
        tok_encode(tok, BENCH_STORY_PROMPT, 1, 0, prompt_toks, &np);
    }
    st->prompt_tokens = np;

    int nhist = 0;
    for (int i = 0; i < np - 1; i++) {
        hist_buf[nhist++] = prompt_toks[i];
        llm_feed(m, prompt_toks[i], pos++);
    }

    int cur_tok = prompt_toks[np - 1];
    size_t prev_len = 0;
    int prev_for_decode = -1;

    if (prof_opt) {
        memset(prof_opt, 0, sizeof(*prof_opt));
        llm_set_prof(m, prof_opt);
    }

    for (int step = 0; step < steps; step++) {
        bench_tick_t ts0 = tick_now();
        hist_buf[nhist++] = cur_tok;
        float *logits = llm_forward(m, cur_tok, pos++);
        if (rep_pen != 1.0f) {
            s->hist = hist_buf;
            s->nhist = nhist;
        } else {
            s->hist = NULL;
            s->nhist = 0;
        }
        uint64_t t_samp = prof_opt ? llm_tick_now() : 0;
        int next = sample(s, logits);
        if (prof_opt) {
            prof_opt->ticks[LLM_OP_SAMPLE] += (llm_tick_now() - t_samp);
            prof_opt->calls[LLM_OP_SAMPLE]++;
        }
        uint64_t dt = tick_diff_us(ts0, tick_now());
        step_us[step] = dt;
        if (step == 0) {
            uint64_t ttft_us = tick_diff_us(t_ttft0, tick_now());
            st->ttft_warm_ms = (double)ttft_us / 1000.0;
            st->ttft_cold_ms = (chat_mode ? chat_prime_ms : 0.0) + st->ttft_warm_ms;
        }
        gen_ids[step] = next;
        if (step < 16) st->first16[step] = next;

        int is_eos = (next == 1 || next == 2 ||
                      (chat_mode && chat_opt && (next == chat_opt->im_end || next == chat_opt->im_start)));
        if (is_eos && st->first_eos_step < 0) st->first_eos_step = step;

        if (st->first_eos_step < 0 && prev_len + 16 < sizeof(st->preview)) {
            const char *piece = tok_decode(tok, prev_for_decode < 0 ? 1 : prev_for_decode, next);
            size_t plen = strlen(piece);
            if (prev_len + plen < sizeof(st->preview) - 1) {
                memcpy(st->preview + prev_len, piece, plen);
                prev_len += plen;
                st->preview[prev_len] = '\0';
            }
        }
        prev_for_decode = next;
        cur_tok = next;
        (void)prefix_len;
    }

    llm_set_prof(m, NULL);

    uint64_t total_us = 0;
    for (int i = 0; i < steps; i++) {
        total_us += step_us[i];
        sorted_us[i] = step_us[i];
    }
    qsort(sorted_us, (size_t)steps, sizeof(uint64_t), cmp_u64);

    st->steps = steps;
    st->total_decode_ms = (double)total_us / 1000.0;
    st->tok_per_s = total_us > 0 ? ((double)steps * 1000000.0 / (double)total_us) : 0.0;
    st->mean_ms = st->total_decode_ms / (double)steps;
    st->min_ms = (double)sorted_us[0] / 1000.0;
    if ((steps & 1) != 0) {
        st->p50_ms = (double)sorted_us[steps / 2] / 1000.0;
    } else {
        st->p50_ms = 0.5 * ((double)sorted_us[steps / 2 - 1] + (double)sorted_us[steps / 2]) / 1000.0;
    }
    int idx95 = (steps * 95) / 100;
    if (idx95 >= steps) idx95 = steps - 1;
    st->p95_ms = (double)sorted_us[idx95] / 1000.0;
    st->max_ms = (double)sorted_us[steps - 1] / 1000.0;
    st->fnv1a64 = fnv1a_tokens(gen_ids, steps);
}

#ifndef __wii__
static uint8_t *load_host_data_file(const char *fname, size_t *out_len) {
    const char *env_dir = getenv("WII_DATA_DIR");
    const char *dirs[4] = { env_dir, "wii/data", "data", "wiillama/wii/data" };
    char path[512];
    uint64_t dummy_us = 0;
    for (int i = 0; i < 4; i++) {
        if (!dirs[i] || !dirs[i][0]) continue;
        snprintf(path, sizeof(path), "%s/%s", dirs[i], fname);
        uint8_t *buf = load_file_raw(path, out_len, &dummy_us, 0);
        if (buf) return buf;
    }
    return NULL;
}
#endif

int main(int argc, char **argv) {
    uintptr_t mem1_lo_boot = 0, mem1_hi_boot = 0;
    uintptr_t mem1_lo_post_xfb = 0;
    uintptr_t mem2_lo_boot = 0, mem2_hi_boot = 0;
    size_t mem2_usable_boot = 0;

#ifdef __wii__
    mem1_lo_boot = (uintptr_t)SYS_GetArena1Lo();
    mem1_hi_boot = (uintptr_t)SYS_GetArena1Hi();
    mem2_lo_boot = (uintptr_t)SYS_GetArena2Lo();
    mem2_hi_boot = (uintptr_t)SYS_GetArena2Hi();
    mem2_usable_boot = (size_t)(mem2_hi_boot - mem2_lo_boot);

    VIDEO_Init();
    WPAD_Init();
    PAD_Init();
    SYS_SetResetCallback(on_reset);
    SYS_SetPowerCallback(on_power);
    WPAD_SetPowerButtonCallback(on_wpad_power);

    g_rmode = VIDEO_GetPreferredMode(NULL);
    g_xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(g_rmode));
    mem1_lo_post_xfb = (uintptr_t)SYS_GetArena1Lo();
    console_init(g_xfb, 20, 20, g_rmode->fbWidth, g_rmode->xfbHeight,
                 g_rmode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(g_rmode);
    VIDEO_SetNextFramebuffer(g_xfb);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (g_rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
    printf("\x1b[2;0H");
#endif

#ifdef __wii__
    int arg_base = (argc >= 1 && argv[0] &&
                    (strstr(argv[0], ".dol") != NULL || strstr(argv[0], ".elf") != NULL)) ? 1 : 0;
#else
    int arg_base = 1;
#endif
    const char *model_arg = "auto";
    const char *run_tag = "run1";
#ifdef __wii__
    const char *mode_arg = "wait";
    const char *platform_name = "wii-broadway-729mhz-gekko-ps";
    const char *timer_name = "mftb_60.75MHz";
#elif defined(HOST_BENCH_FP32)
    const char *mode_arg = ".";
    const char *platform_name = "host-x86_64-w_q8-x_fp32";
    const char *timer_name = "clock_gettime_monotonic_ns";
#else
    const char *mode_arg = ".";
    const char *platform_name = "host-x86_64-w_q8-x_q8";
    const char *timer_name = "clock_gettime_monotonic_ns";
#endif
    int cli_pass_c_steps = 0;
    int ops_only = 0;
    int pos_idx = 0;
    for (int i = arg_base; i < argc; i++) {
        const char *a = argv[i];
        if (!a || !a[0]) continue;
        if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            printf("Usage: %s [model|auto|260k] [run_tag] [out_dir|wait|exit]\n"
                   "  or flags: --model <path> --tag <tag> --out <dir> --pass-c-steps <N> --ops-only\n",
                   argc > 0 && argv[0] ? argv[0] : "bench_host");
            return 0;
        } else if (strcmp(a, "--model") == 0 && i + 1 < argc) {
            model_arg = argv[++i];
        } else if (strcmp(a, "--tag") == 0 && i + 1 < argc) {
            run_tag = argv[++i];
        } else if ((strcmp(a, "--out") == 0 || strcmp(a, "--mode") == 0) && i + 1 < argc) {
            mode_arg = argv[++i];
        } else if (strcmp(a, "--pass-c-steps") == 0 && i + 1 < argc) {
            cli_pass_c_steps = atoi(argv[++i]);
        } else if (strcmp(a, "--ops-only") == 0) {
            ops_only = 1;
        } else {
            if (pos_idx == 0) model_arg = a;
            else if (pos_idx == 1) run_tag = a;
            else if (pos_idx == 2) mode_arg = a;
            pos_idx++;
        }
    }

    printf("=== WiiLlama Raw Hardware Telemetry (%s) ===\n", platform_name);
    printf("Model spec: %s | Tag: %s\n", model_arg, run_tag);

    size_t heap_boot = heap_used_bytes();

    // [1/7] Storage init & model read
    int fat_ok = 0;
    uint64_t fat_init_us = 0;
#ifdef __wii__
    {
        bench_tick_t tf0 = tick_now();
        fat_ok = fatInitDefault() ? 1 : 0;
        fat_init_us = tick_diff_us(tf0, tick_now());
    }
#else
    fat_ok = 1;
#endif
    printf("[1/7] Storage init: %s (%.2f ms)\n", fat_ok ? "ok" : "unavailable", (double)fat_init_us / 1000.0);

    uint8_t *mbuf = NULL;
    size_t mlen = 0;
    uint64_t sd_read_us = 0;
    int from_sd = 0;
    char resolved_source[256];
    snprintf(resolved_source, sizeof(resolved_source), "embedded:model260k_bin");

    size_t mem2_before_model = g_mem2_used;
    if (strcmp(model_arg, "builtin") != 0 && strcmp(model_arg, "260k") != 0) {
        const char *try_path = (strcmp(model_arg, "auto") == 0) ? "sd:/apps/wiillama/model.bin" : model_arg;
        if (fat_ok) {
            mbuf = load_file_raw(try_path, &mlen, &sd_read_us, 1);
            if (mbuf) {
                from_sd = 1;
                snprintf(resolved_source, sizeof(resolved_source), "%s", try_path);
            } else if (strcmp(model_arg, "auto") != 0) {
                printf("ERROR: failed to open %s\n", try_path);
                return 1;
            }
        }
    }

    if (!mbuf) {
#ifdef __wii__
        mbuf = (uint8_t *)model260k_bin;
        mlen = model260k_bin_size;
#else
        mbuf = load_host_data_file("model260k.bin", &mlen);
        if (!mbuf) { printf("ERROR: missing host model260k.bin\n"); return 1; }
#endif
    }
    size_t mem2_model_bytes = g_mem2_used - mem2_before_model;
    double sd_read_ms = (double)sd_read_us / 1000.0;
    double sd_read_mbs = (from_sd && sd_read_us > 0)
                             ? (((double)mlen / 1048576.0) / ((double)sd_read_us / 1000000.0))
                             : 0.0;
    if (from_sd) {
        printf("      Read %lu bytes in %.2f ms (%.2f MiB/s)\n",
               (unsigned long)mlen, sd_read_ms, sd_read_mbs);
    } else {
        printf("      Using %s (%lu bytes)\n", resolved_source, (unsigned long)mlen);
    }

    static Model m;
    static Tokenizer tok;
    static Sampler sampler;
    static Chat chat;

    size_t mem2_before_state = g_mem2_used;
    bench_tick_t tl0 = tick_now();
    const char *err = llm_load(&m, mbuf, mlen, bench_mem2_alloc);
    uint64_t llm_load_us = tick_diff_us(tl0, tick_now());
    size_t mem2_state_bytes = g_mem2_used - mem2_before_state;
    if (err) {
        printf("ERROR llm_load: %s\n", err);
        return 1;
    }

    uint8_t *tbuf = NULL;
    size_t tlen = 0;
#ifdef __wii__
    if (m.c.vocab_size == 512) { tbuf = (uint8_t *)tok512_bin; tlen = tok512_bin_size; }
    else if (m.c.vocab_size == 32000) { tbuf = (uint8_t *)tok32k_bin; tlen = tok32k_bin_size; }
    else if (m.c.vocab_size == 32002) { tbuf = (uint8_t *)tokchat_bin; tlen = tokchat_bin_size; }
#else
    if (m.c.vocab_size == 512) tbuf = load_host_data_file("tok512.bin", &tlen);
    else if (m.c.vocab_size == 32000) tbuf = load_host_data_file("tok32k.bin", &tlen);
    else if (m.c.vocab_size == 32002) tbuf = load_host_data_file("tokchat.bin", &tlen);
#endif
    if (!tbuf) {
        printf("ERROR unsupported vocab_size=%d\n", m.c.vocab_size);
        return 1;
    }

    bench_tick_t tt0 = tick_now();
    err = tok_load(&tok, tbuf, tlen);
    uint64_t tok_load_us = tick_diff_us(tt0, tick_now());
    if (err) {
        printf("ERROR tok_load: %s\n", err);
        return 1;
    }

    size_t heap_after_load = heap_used_bytes();
    size_t mem2_free_after_load = 0;
#ifdef __wii__
    {
        uintptr_t mem2_lo_after_load = (uintptr_t)SYS_GetArena2Lo();
        uintptr_t mem2_hi_after_load = (uintptr_t)SYS_GetArena2Hi();
        mem2_free_after_load = (size_t)(mem2_hi_after_load - mem2_lo_after_load);
    }
#endif

    printf("      Config: dim=%d hid=%d L=%d nh=%d/%d vocab=%d seq=%d gs=%d chat=%d\n",
           m.c.dim, m.c.hidden_dim, m.c.n_layers, m.c.n_heads, m.c.n_kv_heads,
           m.c.vocab_size, m.c.seq_len, m.c.gs, (m.c.flags & LLM_FLAG_CHAT) != 0);
    printf("      MEM2 used=%.2f MiB free=%.2f MiB spill=%d | heap=%lu B\n",
           (double)g_mem2_used / 1048576.0, (double)mem2_free_after_load / 1048576.0,
           g_mem2_spill_count, (unsigned long)heap_after_load);

    // [2/7] Kernel selftest
    int selftest_bad = 0;
    float selftest_worst = 0.0f;
    bench_tick_t ts0 = tick_now();
#if defined(AUTOTEST) && defined(GEKKO)
    llm_selftest();
#endif
    measure_kernel_selftest(&selftest_bad, &selftest_worst);
    uint64_t selftest_us = tick_diff_us(ts0, tick_now());
    printf("[2/7] Selftest: bad=%d max_rel_err=%.3e (%.2f ms)\n",
           selftest_bad, (double)selftest_worst, (double)selftest_us / 1000.0);

    // [3/7] Cold chat_prime() if chat model
    int chat_mode = (m.c.flags & LLM_FLAG_CHAT) != 0;
    int chat_prime_tokens = 0;
    double chat_prime_ms = 0.0, chat_prime_tps = 0.0;
    if (chat_mode) {
        clear_kv(&m);
        chat_init(&chat, &m, &tok, STOCK_SYS_PROMPT);
        chat.soft_max = 0;
        bench_tick_t tp0 = tick_now();
        chat_prime(&chat, &m, &tok, STOCK_EXAMPLES);
        uint64_t prime_us = tick_diff_us(tp0, tick_now());
        chat_prime_tokens = chat.prefix_len;
        chat_prime_ms = (double)prime_us / 1000.0;
        chat_prime_tps = prime_us > 0 ? ((double)chat_prime_tokens * 1000000.0 / (double)prime_us) : 0.0;
        printf("[3/7] chat_prime: %d tok in %.2f ms (%.2f tok/s)\n",
               chat_prime_tokens, chat_prime_ms, chat_prime_tps);
    } else {
        printf("[3/7] chat_prime: skipped (completion model)\n");
    }

    // [4/7] Prompt prefill scaling at 16, 128, 512 tokens (clamped to seq_len)
    int prefill_targets[3] = {16, 128, 512};
    int prefill_counts[3];
    double prefill_ms[3], prefill_tps[3];
    static int prefill_seq[1024];
    int vmax = m.c.vocab_size > 260 ? 250 : (m.c.vocab_size - 8);
    for (int i = 0; i < 1024; i++) prefill_seq[i] = 6 + ((i * 73) % vmax);

    clear_kv(&m);
    int pf_done = 0;
    bench_tick_t tpf0 = tick_now();
    for (int k = 0; k < 3; k++) {
        int n = prefill_targets[k];
        if (n > m.c.seq_len) n = m.c.seq_len;
        prefill_counts[k] = n;
        while (pf_done < n) {
            llm_feed(&m, prefill_seq[pf_done], pf_done);
            pf_done++;
        }
        uint64_t us = tick_diff_us(tpf0, tick_now());
        prefill_ms[k] = (double)us / 1000.0;
        prefill_tps[k] = us > 0 ? ((double)n * 1000000.0 / (double)us) : 0.0;
    }
    printf("[4/7] Prefill: %d->%.1f tok/s | %d->%.1f tok/s | %d->%.1f tok/s\n",
           prefill_counts[0], prefill_tps[0],
           prefill_counts[1], prefill_tps[1],
           prefill_counts[2], prefill_tps[2]);

    // [5/7] Pass A (PS, prof=NULL, 128 tok), Pass B (PS, prof=ON, 128 tok), Pass C (Scalar, prof=ON)
    llm_set_ps_enabled(&m, 1);
    llm_set_prof(&m, NULL);
    DecodeStats greedy_st;
    run_decode_pass(&m, &tok, &sampler, chat_mode ? &chat : NULL,
                    chat_mode, chat_prime_ms, 0.0f, 0, 1.0f, 1.0f, 42ULL,
                    DEC_STEPS, NULL, &greedy_st);
    printf("[5/7] Pass A (PS, prof=NULL, %d): %.2f tok/s | TTFT=%.1f ms | p50=%.2f p95=%.2f ms | FNV=%016llx\n",
           greedy_st.steps, greedy_st.tok_per_s, greedy_st.ttft_warm_ms, greedy_st.p50_ms, greedy_st.p95_ms,
           (unsigned long long)greedy_st.fnv1a64);

    static LlmProf prof_ps;
    DecodeStats pass_b_st;
    llm_set_ps_enabled(&m, 1);
    run_decode_pass(&m, &tok, &sampler, chat_mode ? &chat : NULL,
                    chat_mode, chat_prime_ms, 0.0f, 0, 1.0f, 1.0f, 42ULL,
                    DEC_STEPS, &prof_ps, &pass_b_st);
    int parity_ab = (pass_b_st.fnv1a64 == greedy_st.fnv1a64);
    double pass_b_overhead_pct = (greedy_st.total_decode_ms > 0.0)
        ? ((pass_b_st.total_decode_ms - greedy_st.total_decode_ms) / greedy_st.total_decode_ms * 100.0)
        : 0.0;
    printf("[5b/7] Pass B (PS, prof=ON, %d): %.2f tok/s | ovh=%.2f%% | FNV=%016llx (%s)\n",
           pass_b_st.steps, pass_b_st.tok_per_s, pass_b_overhead_pct,
           (unsigned long long)pass_b_st.fnv1a64, parity_ab ? "PARITY_OK" : "PARITY_MISMATCH");

    int pass_c_steps = (cli_pass_c_steps > 0)
        ? cli_pass_c_steps
        : ((m.c.vocab_size <= 1024 && m.c.dim <= 128) ? DEC_STEPS : 32);
    if (pass_c_steps > DEC_STEPS) pass_c_steps = DEC_STEPS;
    static LlmProf prof_scalar;
    DecodeStats pass_c_st;
    llm_set_ps_enabled(&m, 0);
    run_decode_pass(&m, &tok, &sampler, chat_mode ? &chat : NULL,
                    chat_mode, chat_prime_ms, 0.0f, 0, 1.0f, 1.0f, 42ULL,
                    pass_c_steps, &prof_scalar, &pass_c_st);
    llm_set_ps_enabled(&m, 1);
    llm_set_prof(&m, NULL);

    double overall_ps_speedup = (pass_b_st.mean_ms > 0.0) ? (pass_c_st.mean_ms / pass_b_st.mean_ms) : 0.0;
    printf("[5c/7] Pass C (Scalar, prof=ON, %d): %.2f tok/s | mean=%.2f ms | speedup=%.2fx | FNV=%016llx\n",
           pass_c_st.steps, pass_c_st.tok_per_s, pass_c_st.mean_ms, overall_ps_speedup,
           (unsigned long long)pass_c_st.fnv1a64);

    uint64_t ps_total_ticks = 0, sc_total_ticks = 0;
    for (int op = 0; op < LLM_OP_COUNT; op++) {
        ps_total_ticks += prof_ps.ticks[op];
        sc_total_ticks += prof_scalar.ticks[op];
    }
    double ps_sum_ops_ms = (double)llm_ticks_to_us(ps_total_ticks) / 1000.0;
    double sc_sum_ops_ms = (double)llm_ticks_to_us(sc_total_ticks) / 1000.0;

    printf("      Op breakdown (PS us/tok | share | Scalar us/tok | speedup):\n");
    for (int op = 0; op < LLM_OP_COUNT; op++) {
        double ps_us = (double)llm_ticks_to_us(prof_ps.ticks[op]) / (double)pass_b_st.steps;
        double ps_pct = ps_total_ticks > 0 ? (double)prof_ps.ticks[op] * 100.0 / (double)ps_total_ticks : 0.0;
        double sc_us = (double)llm_ticks_to_us(prof_scalar.ticks[op]) / (double)pass_c_st.steps;
        double spd = ps_us > 0.0 ? (sc_us / ps_us) : 0.0;
        printf("        %-12s %8.1f us (%5.1f%%) | %9.1f us | %5.2fx\n",
               llm_op_name(op), ps_us, ps_pct, sc_us, spd);
    }

    // [6/7] Sampled decode (temp=0.4, top_k=35, top_p=0.55, rep_penalty=1.176, 128 tok)
    DecodeStats sampled_st;
    memset(&sampled_st, 0, sizeof(sampled_st));
    sampled_st.first_eos_step = -1;
    int depth_pts[4] = {0, 0, 0, 0};
    double depth_ms[4] = {0, 0, 0, 0}, depth_tps[4] = {0, 0, 0, 0};
    int forget_from = 0, forget_to = 0, forget_end = 0, forget_shifted = 0;
    double llm_forget_ms = 0.0, endurance_ms = 0.0;
    int endurance_total_gen = 0, endurance_evictions = 0;
    size_t heap_before_turns = heap_used_bytes(), heap_after_turn1 = heap_before_turns, heap_after_turn10 = heap_before_turns;
    long heap_drift_bytes = 0, heap_delta_vs_pre = 0;

    if (!ops_only) {
    run_decode_pass(&m, &tok, &sampler, chat_mode ? &chat : NULL,
                    chat_mode, chat_prime_ms, 0.4f, 35, 0.55f, 1.176f, 0x5749494C4C414D41ULL,
                    DEC_STEPS, NULL, &sampled_st);
    printf("[6/7] Sampled 128: %.2f tok/s | p50=%.2f p95=%.2f max=%.2f ms\n",
           sampled_st.tok_per_s, sampled_st.p50_ms, sampled_st.p95_ms, sampled_st.max_ms);

    // [7/7] Context-depth scaling + llm_forget() RoPE shift + 10-turn zero-heap-drift endurance
    if (m.c.seq_len >= 1024) { depth_pts[0] = 64; depth_pts[1] = 256; depth_pts[2] = 512; depth_pts[3] = 896; }
    else if (m.c.seq_len >= 512) { depth_pts[0] = 64; depth_pts[1] = 192; depth_pts[2] = 384; depth_pts[3] = 496; }
    else { depth_pts[0] = 32; depth_pts[1] = 96; depth_pts[2] = 160; depth_pts[3] = m.c.seq_len - 16; }

    clear_kv(&m);
    int cur_pos = 0;
    for (int d = 0; d < 4; d++) {
        int target = depth_pts[d];
        while (cur_pos < target) {
            llm_feed(&m, prefill_seq[cur_pos & 1023], cur_pos);
            cur_pos++;
        }
        const int AVG_N = 4;
        bench_tick_t td0 = tick_now();
        for (int s = 0; s < AVG_N; s++) {
            (void)llm_forward(&m, prefill_seq[(cur_pos + s) & 1023], cur_pos + s);
        }
        uint64_t us = tick_diff_us(td0, tick_now());
        cur_pos += AVG_N;
        depth_ms[d] = (double)us / (1000.0 * (double)AVG_N);
        depth_tps[d] = us > 0 ? ((double)AVG_N * 1000000.0 / (double)us) : 0.0;
    }

    // Fill remaining positions up to forget_end and time llm_forget()
    forget_from = (m.c.seq_len >= 1024) ? 128 : 64;
    forget_to = (m.c.seq_len >= 1024) ? 256 : 128;
    forget_end = m.c.seq_len;
    while (cur_pos < forget_end) {
        llm_feed(&m, prefill_seq[cur_pos & 1023], cur_pos);
        cur_pos++;
    }
    bench_tick_t tfg = tick_now();
    llm_forget(&m, forget_from, forget_to, forget_end);
    uint64_t forget_us = tick_diff_us(tfg, tick_now());
    llm_forget_ms = (double)forget_us / 1000.0;
    forget_shifted = forget_end - forget_to;

    // 10-turn endurance check (steady-state heap after Turn 1 vs after Turn 10)
    static const char *const ENDURANCE_MSGS[10] = {
        "Tell me one fun fact about comets.",
        "How do penguins stay warm on ice?",
        "Why do leaves change color in autumn?",
        "What makes thunder loud during a storm?",
        "How do submarines dive underwater?",
        "Why does the moon have craters?",
        "How do bees make honey in a hive?",
        "Why is ocean water salty?",
        "How do compasses point north?",
        "Why do stars twinkle at night?"
    };
    sampler_init(&sampler, m.c.vocab_size, 0.4f, 0.55f, 12345ULL);
    sampler.topk = 35;
    sampler.rep_penalty = 1.176f;

    if (chat_mode) {
        chat_reset(&chat);
    }
    heap_before_turns = heap_used_bytes();
    heap_after_turn1 = 0;
    endurance_total_gen = 0;
    endurance_evictions = 0;
    bench_tick_t tend0 = tick_now();
    for (int turn = 0; turn < 10; turn++) {
        if (chat_mode) {
            int g = chat_send(&chat, &m, &tok, &sampler, ENDURANCE_MSGS[turn], 16, noop_emit, NULL, NULL);
            if (g > 0) endurance_total_gen += g;
            endurance_evictions += chat.forgotten;
        } else {
            int g = llm_generate(&m, &tok, &sampler, ENDURANCE_MSGS[turn], 16, noop_emit, NULL, NULL);
            if (g > 0) endurance_total_gen += g;
        }
        if (turn == 0) heap_after_turn1 = heap_used_bytes();
    }
    uint64_t endurance_us = tick_diff_us(tend0, tick_now());
    endurance_ms = (double)endurance_us / 1000.0;
    heap_after_turn10 = heap_used_bytes();
    heap_drift_bytes = (long)heap_after_turn10 - (long)heap_after_turn1;
    heap_delta_vs_pre = (long)heap_after_turn10 - (long)heap_before_turns;

    printf("[7/7] Depth tok/s: @%d=%.1f @%d=%.1f @%d=%.1f @%d=%.1f\n",
           depth_pts[0], depth_tps[0], depth_pts[1], depth_tps[1],
           depth_pts[2], depth_tps[2], depth_pts[3], depth_tps[3]);
    printf("      llm_forget(%d->%d, %d shifted): %.2f ms | 10-turn drift=%ld B (evict=%d)\n",
           forget_to, forget_from, forget_shifted, llm_forget_ms, heap_drift_bytes, endurance_evictions);
    } else {
        printf("[6/7] Skipped (--ops-only)\n[7/7] Skipped (--ops-only)\n");
    }

    // Format JSON and CSV outputs
    char esc_src[300], esc_greedy[512], esc_sampled[512];
    json_escape(resolved_source, esc_src, sizeof(esc_src));
    json_escape(greedy_st.preview, esc_greedy, sizeof(esc_greedy));
    json_escape(sampled_st.preview, esc_sampled, sizeof(esc_sampled));

    static char json_buf[8192];
    int jlen = snprintf(
        json_buf, sizeof(json_buf),
        "{\n"
        "  \"platform\": \"%s\",\n"
        "  \"run_tag\": \"%s\",\n"
        "  \"model_source\": \"%s\",\n"
        "  \"model_bytes\": %lu,\n"
        "  \"config\": {\n"
        "    \"dim\": %d, \"hidden_dim\": %d, \"n_layers\": %d,\n"
        "    \"n_heads\": %d, \"n_kv_heads\": %d, \"vocab_size\": %d,\n"
        "    \"seq_len\": %d, \"group_size\": %d, \"shared\": %d,\n"
        "    \"chat_mode\": %d, \"rope_theta\": %.1f, \"norm_eps\": %.8g\n"
        "  },\n"
        "  \"memory\": {\n"
        "    \"mem1_arena_lo_boot\": \"0x%08lx\",\n"
        "    \"mem1_arena_hi_boot\": \"0x%08lx\",\n"
        "    \"mem1_arena_lo_post_xfb\": \"0x%08lx\",\n"
        "    \"mem1_free_boot_bytes\": %lu,\n"
        "    \"mem2_arena_lo_boot\": \"0x%08lx\",\n"
        "    \"mem2_arena_hi_boot\": \"0x%08lx\",\n"
        "    \"mem2_usable_boot_bytes\": %lu,\n"
        "    \"mem2_model_bytes\": %lu,\n"
        "    \"mem2_runstate_bytes\": %lu,\n"
        "    \"mem2_used_total_bytes\": %lu,\n"
        "    \"mem2_free_after_load_bytes\": %lu,\n"
        "    \"mem2_spillover_count\": %d,\n"
        "    \"mem2_spillover_bytes\": %lu,\n"
        "    \"heap_boot_bytes\": %lu,\n"
        "    \"heap_after_load_bytes\": %lu,\n"
        "    \"heap_after_turn1_bytes\": %lu,\n"
        "    \"heap_after_turn10_bytes\": %lu,\n"
        "    \"heap_turn1_to_turn10_drift_bytes\": %ld,\n"
        "    \"heap_pre_to_post_endurance_delta_bytes\": %ld\n"
        "  },\n"
        "  \"storage_and_init\": {\n"
        "    \"fat_ok\": %d,\n"
        "    \"fat_init_ms\": %.3f,\n"
        "    \"from_sd\": %d,\n"
        "    \"sd_read_ms\": %.3f,\n"
        "    \"sd_read_mib_s\": %.3f,\n"
        "    \"llm_load_ms\": %.3f,\n"
        "    \"tok_load_ms\": %.3f,\n"
        "    \"selftest_bad_count\": %d,\n"
        "    \"selftest_max_rel_err\": %.6e,\n"
        "    \"selftest_ms\": %.3f\n"
        "  },\n"
        "  \"chat_prime\": {\n"
        "    \"enabled\": %d,\n"
        "    \"prefix_tokens\": %d,\n"
        "    \"ms\": %.3f,\n"
        "    \"tok_per_s\": %.3f\n"
        "  },\n"
        "  \"prefill\": [\n"
        "    {\"tokens\": %d, \"ms\": %.3f, \"tok_per_s\": %.3f},\n"
        "    {\"tokens\": %d, \"ms\": %.3f, \"tok_per_s\": %.3f},\n"
        "    {\"tokens\": %d, \"ms\": %.3f, \"tok_per_s\": %.3f}\n"
        "  ],\n"
        "  \"decode_greedy_128\": {\n"
        "    \"prompt_tokens\": %d,\n"
        "    \"steps\": %d,\n"
        "    \"first_eos_step\": %d,\n"
        "    \"ttft_warm_ms\": %.3f,\n"
        "    \"ttft_cold_ms\": %.3f,\n"
        "    \"total_ms\": %.3f,\n"
        "    \"tok_per_s\": %.3f,\n"
        "    \"mean_ms\": %.3f,\n"
        "    \"min_ms\": %.3f,\n"
        "    \"p50_ms\": %.3f,\n"
        "    \"p95_ms\": %.3f,\n"
        "    \"max_ms\": %.3f,\n"
        "    \"fnv1a64_hex\": \"%016llx\",\n"
        "    \"first8_tokens\": [%d, %d, %d, %d, %d, %d, %d, %d],\n"
        "    \"preview\": \"%s\"\n"
        "  },\n"
        "  \"decode_sampled_128\": {\n"
        "    \"temp\": 0.4, \"top_k\": 35, \"top_p\": 0.55, \"rep_penalty\": 1.176,\n"
        "    \"steps\": %d,\n"
        "    \"first_eos_step\": %d,\n"
        "    \"ttft_warm_ms\": %.3f,\n"
        "    \"total_ms\": %.3f,\n"
        "    \"tok_per_s\": %.3f,\n"
        "    \"mean_ms\": %.3f,\n"
        "    \"min_ms\": %.3f,\n"
        "    \"p50_ms\": %.3f,\n"
        "    \"p95_ms\": %.3f,\n"
        "    \"max_ms\": %.3f,\n"
        "    \"fnv1a64_hex\": \"%016llx\",\n"
        "    \"preview\": \"%s\"\n"
        "  },\n"
        "  \"context_depth_scaling\": [\n"
        "    {\"pos\": %d, \"ms_per_tok\": %.3f, \"tok_per_s\": %.3f},\n"
        "    {\"pos\": %d, \"ms_per_tok\": %.3f, \"tok_per_s\": %.3f},\n"
        "    {\"pos\": %d, \"ms_per_tok\": %.3f, \"tok_per_s\": %.3f},\n"
        "    {\"pos\": %d, \"ms_per_tok\": %.3f, \"tok_per_s\": %.3f}\n"
        "  ],\n"
        "  \"kv_forget_and_endurance\": {\n"
        "    \"forget_from\": %d,\n"
        "    \"forget_to\": %d,\n"
        "    \"forget_end\": %d,\n"
        "    \"shifted_positions\": %d,\n"
        "    \"llm_forget_ms\": %.3f,\n"
        "    \"endurance_turns\": 10,\n"
        "    \"endurance_generated_tokens\": %d,\n"
        "    \"endurance_kv_evictions\": %d,\n"
        "    \"endurance_total_ms\": %.3f,\n"
        "    \"heap_drift_turn1_to_turn10_bytes\": %ld\n"
        "  }\n"
        "}\n",
        platform_name, run_tag, esc_src, (unsigned long)mlen,
        m.c.dim, m.c.hidden_dim, m.c.n_layers, m.c.n_heads, m.c.n_kv_heads, m.c.vocab_size,
        m.c.seq_len, m.c.gs, m.c.shared, chat_mode, (double)m.c.rope_theta, (double)m.c.norm_eps,
        (unsigned long)mem1_lo_boot, (unsigned long)mem1_hi_boot, (unsigned long)mem1_lo_post_xfb,
        (unsigned long)(mem1_hi_boot - mem1_lo_boot),
        (unsigned long)mem2_lo_boot, (unsigned long)mem2_hi_boot, (unsigned long)mem2_usable_boot,
        (unsigned long)mem2_model_bytes, (unsigned long)mem2_state_bytes,
        (unsigned long)g_mem2_used, (unsigned long)mem2_free_after_load,
        g_mem2_spill_count, (unsigned long)g_mem2_spill_bytes,
        (unsigned long)heap_boot, (unsigned long)heap_after_load,
        (unsigned long)heap_after_turn1, (unsigned long)heap_after_turn10,
        heap_drift_bytes, heap_delta_vs_pre,
        fat_ok, (double)fat_init_us / 1000.0, from_sd, sd_read_ms, sd_read_mbs,
        (double)llm_load_us / 1000.0, (double)tok_load_us / 1000.0,
        selftest_bad, (double)selftest_worst, (double)selftest_us / 1000.0,
        chat_mode, chat_prime_tokens, chat_prime_ms, chat_prime_tps,
        prefill_counts[0], prefill_ms[0], prefill_tps[0],
        prefill_counts[1], prefill_ms[1], prefill_tps[1],
        prefill_counts[2], prefill_ms[2], prefill_tps[2],
        greedy_st.prompt_tokens, greedy_st.steps, greedy_st.first_eos_step,
        greedy_st.ttft_warm_ms, greedy_st.ttft_cold_ms, greedy_st.total_decode_ms,
        greedy_st.tok_per_s, greedy_st.mean_ms, greedy_st.min_ms, greedy_st.p50_ms,
        greedy_st.p95_ms, greedy_st.max_ms, (unsigned long long)greedy_st.fnv1a64,
        greedy_st.first16[0], greedy_st.first16[1], greedy_st.first16[2], greedy_st.first16[3],
        greedy_st.first16[4], greedy_st.first16[5], greedy_st.first16[6], greedy_st.first16[7],
        esc_greedy,
        sampled_st.steps, sampled_st.first_eos_step, sampled_st.ttft_warm_ms,
        sampled_st.total_decode_ms, sampled_st.tok_per_s, sampled_st.mean_ms,
        sampled_st.min_ms, sampled_st.p50_ms, sampled_st.p95_ms, sampled_st.max_ms,
        (unsigned long long)sampled_st.fnv1a64, esc_sampled,
        depth_pts[0], depth_ms[0], depth_tps[0],
        depth_pts[1], depth_ms[1], depth_tps[1],
        depth_pts[2], depth_ms[2], depth_tps[2],
        depth_pts[3], depth_ms[3], depth_tps[3],
        forget_from, forget_to, forget_end, forget_shifted, llm_forget_ms,
        endurance_total_gen, endurance_evictions, endurance_ms, heap_drift_bytes);

    static char csv_buf[2048];
    int clen = snprintf(
        csv_buf, sizeof(csv_buf),
        "platform,run_tag,model_bytes,dim,n_layers,vocab_size,seq_len,group_size,"
        "mem2_usable_boot_bytes,mem2_used_total_bytes,mem2_free_after_load_bytes,mem2_spillover_count,"
        "sd_read_ms,sd_read_mib_s,llm_load_ms,selftest_bad,selftest_max_rel_err,"
        "chat_prime_tokens,chat_prime_ms,chat_prime_tok_s,"
        "prefill1_tok,prefill1_tok_s,prefill2_tok,prefill2_tok_s,prefill3_tok,prefill3_tok_s,"
        "ttft_warm_ms,ttft_cold_ms,greedy_tok_s,greedy_p50_ms,greedy_p95_ms,greedy_fnv1a64,"
        "sampled_tok_s,sampled_p50_ms,sampled_p95_ms,"
        "depth0_pos,depth0_tok_s,depth1_pos,depth1_tok_s,depth2_pos,depth2_tok_s,depth3_pos,depth3_tok_s,"
        "llm_forget_ms,heap_drift_bytes\n"
        "%s,%s,%lu,%d,%d,%d,%d,%d,"
        "%lu,%lu,%lu,%d,"
        "%.3f,%.3f,%.3f,%d,%.6e,"
        "%d,%.3f,%.3f,"
        "%d,%.3f,%d,%.3f,%d,%.3f,"
        "%.3f,%.3f,%.3f,%.3f,%.3f,%016llx,"
        "%.3f,%.3f,%.3f,"
        "%d,%.3f,%d,%.3f,%d,%.3f,%d,%.3f,"
        "%.3f,%ld\n",
        platform_name, run_tag, (unsigned long)mlen, m.c.dim, m.c.n_layers, m.c.vocab_size, m.c.seq_len, m.c.gs,
        (unsigned long)mem2_usable_boot, (unsigned long)g_mem2_used, (unsigned long)mem2_free_after_load, g_mem2_spill_count,
        sd_read_ms, sd_read_mbs, (double)llm_load_us / 1000.0, selftest_bad, (double)selftest_worst,
        chat_prime_tokens, chat_prime_ms, chat_prime_tps,
        prefill_counts[0], prefill_tps[0], prefill_counts[1], prefill_tps[1], prefill_counts[2], prefill_tps[2],
        greedy_st.ttft_warm_ms, greedy_st.ttft_cold_ms, greedy_st.tok_per_s, greedy_st.p50_ms, greedy_st.p95_ms,
        (unsigned long long)greedy_st.fnv1a64,
        sampled_st.tok_per_s, sampled_st.p50_ms, sampled_st.p95_ms,
        depth_pts[0], depth_tps[0], depth_pts[1], depth_tps[1], depth_pts[2], depth_tps[2], depth_pts[3], depth_tps[3],
        llm_forget_ms, heap_drift_bytes);

    // Format per-operator profile JSON & CSV (bench_op_profile.json / bench_op_profile.csv)
#ifdef GEKKO
    const int ps_kernel_active = 1;
#else
    const int ps_kernel_active = 0;
#endif
    static char op_json_buf[8192];
    int oj = snprintf(
        op_json_buf, sizeof(op_json_buf),
        "{\n"
        "  \"platform\": \"%s\",\n"
        "  \"run_tag\": \"%s\",\n"
        "  \"model_source\": \"%s\",\n"
        "  \"model_bytes\": %lu,\n"
        "  \"timer\": \"%s\",\n"
        "  \"ps_kernel_active\": %d,\n"
        "  \"config\": {\n"
        "    \"dim\": %d, \"hidden_dim\": %d, \"n_layers\": %d,\n"
        "    \"n_heads\": %d, \"n_kv_heads\": %d, \"vocab_size\": %d,\n"
        "    \"seq_len\": %d, \"group_size\": %d, \"shared\": %d, \"chat_mode\": %d\n"
        "  },\n"
        "  \"pass_a_baseline\": {\n"
        "    \"use_ps\": 1, \"prof_enabled\": 0, \"steps\": %d,\n"
        "    \"total_ms\": %.3f, \"tok_per_s\": %.3f, \"mean_ms\": %.3f, \"p50_ms\": %.3f, \"p95_ms\": %.3f,\n"
        "    \"fnv1a64_hex\": \"%016llx\"\n"
        "  },\n"
        "  \"pass_b_ps_profiled\": {\n"
        "    \"use_ps\": 1, \"prof_enabled\": 1, \"steps\": %d,\n"
        "    \"total_ms\": %.3f, \"tok_per_s\": %.3f, \"mean_ms\": %.3f, \"p50_ms\": %.3f, \"p95_ms\": %.3f,\n"
        "    \"sum_ops_ms\": %.3f, \"overhead_vs_pass_a_pct\": %.3f, \"parity_vs_pass_a\": %d,\n"
        "    \"tokens_prefill\": %u, \"tokens_decode\": %u,\n"
        "    \"fnv1a64_hex\": \"%016llx\"\n"
        "  },\n"
        "  \"pass_c_scalar_profiled\": {\n"
        "    \"use_ps\": 0, \"prof_enabled\": 1, \"steps\": %d,\n"
        "    \"total_ms\": %.3f, \"tok_per_s\": %.3f, \"mean_ms\": %.3f, \"p50_ms\": %.3f, \"p95_ms\": %.3f,\n"
        "    \"sum_ops_ms\": %.3f, \"tokens_prefill\": %u, \"tokens_decode\": %u,\n"
        "    \"fnv1a64_hex\": \"%016llx\"\n"
        "  },\n"
        "  \"overall_ps_speedup\": %.4f,\n"
        "  \"operators\": [\n",
        platform_name, run_tag, esc_src, (unsigned long)mlen, timer_name, ps_kernel_active,
        m.c.dim, m.c.hidden_dim, m.c.n_layers, m.c.n_heads, m.c.n_kv_heads, m.c.vocab_size,
        m.c.seq_len, m.c.gs, m.c.shared, chat_mode,
        greedy_st.steps, greedy_st.total_decode_ms, greedy_st.tok_per_s, greedy_st.mean_ms,
        greedy_st.p50_ms, greedy_st.p95_ms, (unsigned long long)greedy_st.fnv1a64,
        pass_b_st.steps, pass_b_st.total_decode_ms, pass_b_st.tok_per_s, pass_b_st.mean_ms,
        pass_b_st.p50_ms, pass_b_st.p95_ms, ps_sum_ops_ms, pass_b_overhead_pct, parity_ab,
        (unsigned)prof_ps.tokens_prefill, (unsigned)prof_ps.tokens_decode,
        (unsigned long long)pass_b_st.fnv1a64,
        pass_c_st.steps, pass_c_st.total_decode_ms, pass_c_st.tok_per_s, pass_c_st.mean_ms,
        pass_c_st.p50_ms, pass_c_st.p95_ms, sc_sum_ops_ms,
        (unsigned)prof_scalar.tokens_prefill, (unsigned)prof_scalar.tokens_decode,
        (unsigned long long)pass_c_st.fnv1a64,
        overall_ps_speedup);

    static char op_csv_buf[4096];
    int oc = snprintf(
        op_csv_buf, sizeof(op_csv_buf),
        "platform,run_tag,op,ps_steps,ps_calls,ps_total_us,ps_us_per_tok,ps_pct,"
        "scalar_steps,scalar_calls,scalar_total_us,scalar_us_per_tok,scalar_pct,speedup_ps_vs_scalar\n");

    for (int op = 0; op < LLM_OP_COUNT; op++) {
        uint64_t ps_tot_us = llm_ticks_to_us(prof_ps.ticks[op]);
        double ps_us = (double)ps_tot_us / (double)pass_b_st.steps;
        double ps_pct = ps_total_ticks > 0 ? (double)prof_ps.ticks[op] * 100.0 / (double)ps_total_ticks : 0.0;
        uint64_t sc_tot_us = llm_ticks_to_us(prof_scalar.ticks[op]);
        double sc_us = (double)sc_tot_us / (double)pass_c_st.steps;
        double sc_pct = sc_total_ticks > 0 ? (double)prof_scalar.ticks[op] * 100.0 / (double)sc_total_ticks : 0.0;
        double spd = ps_us > 0.0 ? (sc_us / ps_us) : 0.0;

        if (oj > 0 && oj < (int)sizeof(op_json_buf)) {
            oj += snprintf(
                op_json_buf + oj, sizeof(op_json_buf) - (size_t)oj,
                "    {\"op\": \"%s\", \"ps_calls\": %u, \"ps_total_us\": %llu, \"ps_us_per_tok\": %.3f, \"ps_pct\": %.3f, "
                "\"scalar_calls\": %u, \"scalar_total_us\": %llu, \"scalar_us_per_tok\": %.3f, \"scalar_pct\": %.3f, \"speedup_ps_vs_scalar\": %.4f}%s\n",
                llm_op_name(op),
                (unsigned)prof_ps.calls[op], (unsigned long long)ps_tot_us, ps_us, ps_pct,
                (unsigned)prof_scalar.calls[op], (unsigned long long)sc_tot_us, sc_us, sc_pct,
                spd, (op + 1 < LLM_OP_COUNT) ? "," : "");
        }
        if (oc > 0 && oc < (int)sizeof(op_csv_buf)) {
            oc += snprintf(
                op_csv_buf + oc, sizeof(op_csv_buf) - (size_t)oc,
                "%s,%s,%s,%d,%u,%llu,%.3f,%.3f,%d,%u,%llu,%.3f,%.3f,%.4f\n",
                platform_name, run_tag, llm_op_name(op),
                pass_b_st.steps, (unsigned)prof_ps.calls[op], (unsigned long long)ps_tot_us, ps_us, ps_pct,
                pass_c_st.steps, (unsigned)prof_scalar.calls[op], (unsigned long long)sc_tot_us, sc_us, sc_pct,
                spd);
        }
    }
    if (oj > 0 && oj < (int)sizeof(op_json_buf)) {
        oj += snprintf(op_json_buf + oj, sizeof(op_json_buf) - (size_t)oj, "  ]\n}\n");
    }

#ifdef __wii__
    if (fat_ok && jlen > 0 && clen > 0) {
        mkdir("sd:/apps", 0777);
        mkdir("sd:/apps/wiillama", 0777);
        char jpath[256], cpath[256], ojpath[256], ocpath[256];
        snprintf(jpath, sizeof(jpath), "sd:/apps/wiillama/bench_%s.json", run_tag);
        snprintf(cpath, sizeof(cpath), "sd:/apps/wiillama/bench_%s.csv", run_tag);
        snprintf(ojpath, sizeof(ojpath), "sd:/apps/wiillama/bench_op_%s.json", run_tag);
        snprintf(ocpath, sizeof(ocpath), "sd:/apps/wiillama/bench_op_%s.csv", run_tag);

        const char *jtargets[2] = {jpath, "sd:/apps/wiillama/bench_results.json"};
        const char *ctargets[2] = {cpath, "sd:/apps/wiillama/bench_results.csv"};
        const char *ojtargets[2] = {ojpath, "sd:/apps/wiillama/bench_op_profile.json"};
        const char *octargets[2] = {ocpath, "sd:/apps/wiillama/bench_op_profile.csv"};
        int wrote_ok = 1;
        for (int i = 0; i < 2; i++) {
            FILE *fj = fopen(jtargets[i], "wb");
            if (fj) { fwrite(json_buf, 1, (size_t)jlen, fj); fflush(fj); fclose(fj); }
            else wrote_ok = 0;
            FILE *fc = fopen(ctargets[i], "wb");
            if (fc) { fwrite(csv_buf, 1, (size_t)clen, fc); fflush(fc); fclose(fc); }
            else wrote_ok = 0;
            FILE *foj = fopen(ojtargets[i], "wb");
            if (foj) { fwrite(op_json_buf, 1, (size_t)oj, foj); fflush(foj); fclose(foj); }
            else wrote_ok = 0;
            FILE *foc = fopen(octargets[i], "wb");
            if (foc) { fwrite(op_csv_buf, 1, (size_t)oc, foc); fflush(foc); fclose(foc); }
            else wrote_ok = 0;
        }
        fatUnmount("sd");
        printf("Saved telemetry to %s, %s & bench_op_profile.{json,csv} (%s)\n",
               jpath, ojpath, wrote_ok ? "ok" : "partial");
    } else {
        printf("SD card not mounted; results shown on screen only.\n");
    }

    int auto_exit = (strcmp(mode_arg, "exit") == 0 || strcmp(mode_arg, "autoexit") == 0);
    if (auto_exit && have_loader_stub()) {
        printf("Auto-returning to Homebrew Channel in 4s...\n");
        for (int f = 0; f < 240; f++) {
            WPAD_ScanPads();
            PAD_ScanPads();
            if (g_want_poweroff) SYS_ResetSystem(SYS_POWEROFF, 0, 0);
            if (g_want_exit || (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START)) break;
            VIDEO_WaitVSync();
        }
        exit(0);
    }

    printf("Benchmark complete. Press HOME (or START) to return to HBC.\n");
    while (SYS_MainLoop()) {
        WPAD_ScanPads();
        PAD_ScanPads();
        if (g_want_poweroff) SYS_ResetSystem(SYS_POWEROFF, 0, 0);
        u32 w = WPAD_ButtonsDown(0);
        u16 g = PAD_ButtonsDown(0);
        if (g_want_exit || (w & WPAD_BUTTON_HOME) || (g & PAD_BUTTON_START)) {
            if (have_loader_stub()) exit(0);
            break;
        }
        VIDEO_WaitVSync();
    }
#else
    if (jlen > 0 && clen > 0) {
        char jpath[512], cpath[512], ojpath[512], ocpath[512], odefj[512], odefc[512];
        snprintf(jpath, sizeof(jpath), "%s/bench_%s.json", mode_arg, run_tag);
        snprintf(cpath, sizeof(cpath), "%s/bench_%s.csv", mode_arg, run_tag);
        snprintf(ojpath, sizeof(ojpath), "%s/bench_op_%s.json", mode_arg, run_tag);
        snprintf(ocpath, sizeof(ocpath), "%s/bench_op_%s.csv", mode_arg, run_tag);
        snprintf(odefj, sizeof(odefj), "%s/bench_op_profile.json", mode_arg);
        snprintf(odefc, sizeof(odefc), "%s/bench_op_profile.csv", mode_arg);
        FILE *fj = fopen(jpath, "wb");
        if (fj) { fwrite(json_buf, 1, (size_t)jlen, fj); fclose(fj); }
        FILE *fc = fopen(cpath, "wb");
        if (fc) { fwrite(csv_buf, 1, (size_t)clen, fc); fclose(fc); }
        FILE *foj = fopen(ojpath, "wb");
        if (foj) { fwrite(op_json_buf, 1, (size_t)oj, foj); fclose(foj); }
        FILE *foc = fopen(ocpath, "wb");
        if (foc) { fwrite(op_csv_buf, 1, (size_t)oc, foc); fclose(foc); }
        FILE *fodj = fopen(odefj, "wb");
        if (fodj) { fwrite(op_json_buf, 1, (size_t)oj, fodj); fclose(fodj); }
        FILE *fodc = fopen(odefc, "wb");
        if (fodc) { fwrite(op_csv_buf, 1, (size_t)oc, fodc); fclose(fodc); }
        printf("Saved host reference to %s, %s & %s\n", jpath, ojpath, odefj);
    }
    if (chat_mode) chat_free(&chat);
    sampler_free(&sampler);
    tok_free(&tok);
    llm_free(&m, NULL);
    free(tbuf);
    if (!from_sd) free(mbuf);
    for (int i = 0; i < g_nhost_ptrs; i++) free(g_host_ptrs[i]);
#endif
    return 0;
}
