// Needle v1 (WNL1 int4) resident next to the chat model. See deck_hw.h for the contract.
//
// Weights, tables and scratch are carved from the top of MEM1 by lowering Arena1Hi. The encoder and KV caches come
// from the caller's MEM2 allocator. nrt_load either places everything as planned or changes nothing.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#include "deck_hw.h"
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <gccore.h>
#include "needle.h"

// Keep malloc inside MEM1. libogc's _sbrk_r otherwise moves on to MEM2 once MEM1 is full and grows from the current
// Arena2Lo, which main.c rewinds on every model switch: the heap and the model would then share memory. With 0,
// malloc returns NULL at Arena1Hi instead. (Strong definition: overrides the weak one in libogc's sbrk.o.)
u32 MALLOC_MEM2 = 0;

#define MAX_ENC      256
#define MAX_DEC      48
#define READ_CHUNK   65536u
// MEM1 that must stay free for malloc after loading: tokenizer, sampler and chat buffers (about 1.46 MB measured
// in wiillama-bench) plus network and UI allocations.
#define MEM1_RESERVE (2048u * 1024u)
// The WNLT tokenizer is the only variable-size part of the file: 32 bytes, then 8 bytes + text per piece.
#define TOK_MAX      (512u * 1024u)

static NeedleModel model;
static int    ready, spills;
static size_t mem1_used, mem2_used;
static char   err[128];
static void *(*mem2_fn)(size_t);

static int fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, sizeof err, fmt, ap);
    va_end(ap);
    return -1;
}

int nrt_ready(void) { return ready; }
const char *nrt_error(void) { return err; }
size_t nrt_mem1_bytes(void) { return mem1_used; }
size_t nrt_mem2_bytes(void) { return mem2_used; }
int nrt_spillovers(void) { return spills; }

static size_t up32(size_t n) { return (n + 31u) & ~(size_t)31u; }
static int in_mem1(const void *p) { return (u32)p >= 0x80000000u && (u32)p < 0x81800000u; }
static int in_mem2(const void *p) { return (u32)p >= 0x90000000u && (u32)p < 0x94000000u; }

static size_t mem1_gap(void) {
    u32 lo = (u32)SYS_GetArena1Lo(), hi = (u32)SYS_GetArena1Hi() & ~31u;
    uintptr_t brk = (uintptr_t)sbrk(0);
    if (brk >= 0x80000000u && brk < 0x81800000u && (u32)brk > lo) lo = (u32)brk;
    return hi > lo ? hi - lo : 0;
}

static void *mem1_top(size_t n) {
    n = up32(n ? n : 1);
    if (mem1_gap() < MEM1_RESERVE || mem1_gap() - MEM1_RESERVE < n) return NULL;
    u32 p = ((u32)SYS_GetArena1Hi() & ~31u) - (u32)n;
    SYS_SetArena1Hi((void *)p);
    mem1_used += n;
    return (void *)p;
}

static void *needle_alloc(size_t n, int tier, void *ctx) {
    (void)ctx;
    void *p;
    if (tier == NEEDLE_MEM_CACHE) {
        p = mem2_fn(up32(n));
        if (p && !in_mem2(p)) spills++;
        if (p) mem2_used += up32(n);
    } else {
        p = mem1_top(n);
        if (p && !in_mem1(p)) spills++;
    }
    return p;
}

static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

// Needle v1 has exactly one geometry, so check the header field by field before allocating anything.
static int check_header(const u8 *h, size_t size) {
    static const struct { u8 off; u32 want; const char *what; } f[] = {
        {0, WNL_MAGIC, "magic"}, {4, WNL_VERSION, "version"}, {8, 4, "quantization bits"}, {12, 32, "group size"},
        {16, 512, "d_model"}, {20, 12, "encoder layers"}, {24, 8, "decoder layers"}, {28, 8, "heads"},
        {32, 4, "kv heads"}, {36, 64, "head size"}, {40, 8192, "vocabulary"},
        {56, WNL_FLAG_TIED_EMB | WNL_FLAG_HAS_TOK, "flags"},
    };
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++) {
        u32 v = be32(h + f[i].off);
        if (v != f[i].want) return fail("not a Needle v1 int4 file: bad %s (%08x)", f[i].what, (unsigned)v);
    }
    if (needle_crc32(h, 60) != be32(h + 60)) return fail("Needle header checksum mismatch");

    // Payload size: float tables, then each int4 matrix (n/2 bytes) with one float scale per 32 weights.
    const size_t d = 512, hd = 64, ne = 12, nd = 8, q = 512, kv = 256;
    size_t want = WNL_HDR_BYTES;
    want += up32(4 * ne * d) + 2 * up32(4 * ne * hd) + up32(4 * ne) + up32(4 * d);
    want += 2 * (up32(4 * nd * d) + 2 * up32(4 * nd * hd) + up32(4 * nd)) + up32(4 * d);
#define QMAT(r, c) (up32((r) * (c) / 2) + up32((r) * (c) / 32 * 4))
    want += QMAT(8192, d) + (ne + 2 * nd) * (2 * QMAT(q, d) + 2 * QMAT(kv, d));
#undef QMAT
    if (size < want + 32 + 8 * 8192 || size > want + TOK_MAX)
        return fail("Needle file is %u bytes, expected about %u (truncated copy?)", (unsigned)size,
                    (unsigned)(want + 32 + 16 * 8192));
    return 0;
}

// Tables and scratch that needle_load will ask for in MEM1.
static size_t extra_mem1(void) {
    size_t n = up32(12 * sizeof(NeedleEncLayer)) + up32(8 * sizeof(NeedleDecLayer));
    n += up32(8192 * sizeof(WnlPiece)) + up32(16384 * sizeof(int32_t));
    n += 2 * up32(MAX_ENC * 32 * 4) + 5 * up32(512 * 4) + up32(MAX_ENC * 4) + up32(8192 * 4);
    return n;
}

static int load_file(FILE *f, size_t size, NrtProgressFn progress) {
    u8 hdr[WNL_HDR_BYTES] __attribute__((aligned(32)));
    if (fread(hdr, 1, sizeof hdr, f) != sizeof hdr) return fail("cannot read the Needle header");
    if (check_header(hdr, size) != 0) return -1;

    size_t need = up32(size) + extra_mem1(), gap = mem1_gap();
    if (gap < need + MEM1_RESERVE)
        return fail("Needle needs %u bytes of MEM1 plus %u spare, only %u free", (unsigned)need,
                    (unsigned)MEM1_RESERVE, (unsigned)gap);
    u8 *w = mem1_top(size);
    if (!w) return fail("no MEM1 for the Needle weights");

    memcpy(w, hdr, sizeof hdr);
    for (size_t done = sizeof hdr; done < size;) {
        size_t n = size - done < READ_CHUNK ? size - done : READ_CHUNK;
        if (fread(w + done, 1, n, f) != n) return fail("SD read error in the Needle file at byte %u", (unsigned)done);
        done += n;
        if (progress) progress((float)done / (float)size);
    }

    const char *e = needle_load(&model, w, size, MAX_ENC, MAX_DEC, needle_alloc, NULL);
    if (e) return fail("Needle: %s", e);
    if (spills) return fail("Needle: %d buffers landed outside their memory region", spills);
    return 0;
}

int nrt_load(const char *path, void *(*mem2_alloc)(size_t), NrtProgressFn progress) {
    struct stat st;
    if (ready) return 0;
    err[0] = 0;
    if (!path || !mem2_alloc) return fail("nrt_load: missing argument");
    if (stat(path, &st) != 0) return fail("%s: %s", path, strerror(errno));
    if (!S_ISREG(st.st_mode) || st.st_size < (off_t)WNL_HDR_BYTES || st.st_size > 24 * 1024 * 1024)
        return fail("%s: not a Needle model (%ld bytes)", path, (long)st.st_size);
    FILE *f = fopen(path, "rb");
    if (!f) return fail("%s: %s", path, strerror(errno));

    void *hi1 = SYS_GetArena1Hi(), *lo2 = SYS_GetArena2Lo();
    mem2_fn = mem2_alloc;
    mem1_used = mem2_used = 0;
    spills = 0;
    int r = load_file(f, (size_t)st.st_size, progress);
    fclose(f);
    if (r != 0) {  // give everything back; spills stays readable
        SYS_SetArena1Hi(hi1);
        SYS_SetArena2Lo(lo2);
        memset(&model, 0, sizeof model);
        mem1_used = mem2_used = 0;
        return -1;
    }
    ready = 1;
    return 0;
}

// 1 once text holds a finished first tool name: "name":"...".
static int have_name(const char *text) {
    const char *p = strstr(text, "\"name\"");
    if (!p) return 0;
    p += 6;
    while (*p == ' ' || *p == ':') p++;
    return *p == '"' && strchr(p + 1, '"') != NULL;
}

// Needle was trained on "<message><tools><schema>". Marker look-alikes typed by the user are defused ('<' before a
// letter or '/' becomes '('), so a message cannot inject its own tool list. Returns 0 / -1 when it does not fit.
static int build_prompt(char *out, size_t cap, const char *msg, const char *schema) {
    size_t n = 0;
    for (; *msg; msg++) {
        if (n + 1 >= cap) return -1;
        char next = msg[1] | 0x20;
        out[n++] = *msg == '<' && ((next >= 'a' && next <= 'z') || msg[1] == '/') ? '(' : *msg;
    }
    int k = snprintf(out + n, cap - n, "<tools>%s", schema);
    return k > 0 && (size_t)k < cap - n ? 0 : -1;
}

int nrt_select(const char *msg, const char *schema_json, int (*poll)(void *ud), void *ud,
               char *text, size_t text_cap, float *confidence) {
    static char prompt[3072];
    static int ids[MAX_ENC];
    int out[MAX_DEC], n_out = 0;
    double log_sum = 0;

    if (confidence) *confidence = 0;
    if (text && text_cap) text[0] = 0;
    err[0] = 0;
    if (!ready) return fail("Needle is not loaded");
    if (!msg || !schema_json || !text || text_cap < 2) return fail("nrt_select: missing argument");
    if (build_prompt(prompt, sizeof prompt, msg, schema_json) != 0) return fail("message too long for Needle");
    int n = needle_tok_encode(&model, prompt, 1, ids, MAX_ENC);
    if (n <= 0) return fail("message too long for Needle (limit %d tokens with the tool list)", MAX_ENC);

    model.poll = poll;
    model.poll_ud = ud;
    int r = needle_encode(&model, ids, n, NULL, NULL);
    model.poll = NULL;
    if (r == NEEDLE_ABORTED) return 1;
    if (r != 0) return fail("Needle encoder failed");

    int tok = model.tok.eos_id;  // the decoder starts from the end token
    while (n_out < MAX_DEC) {
        float p = 0;
        if (poll && poll(ud)) return 1;
        tok = needle_decode_step(&model, n_out, tok, NULL, NULL, &p);
        if (tok < 0) return fail("Needle decoder failed");
        out[n_out++] = tok;
        log_sum += log(p > 1e-30f ? (double)p : 1e-30);
        needle_tok_decode(&model, out, n_out, 1, text, text_cap);
        if (tok == model.tok.eos_id || have_name(text)) break;
    }
    if (confidence) *confidence = (float)exp(log_sum / n_out);
    return 0;
}

#ifdef DECK_SELFTEST
#include "golden_prompts.h"

int nrt_parity(void) {
    // Token hashes recorded on this Wii with wii-needle int4 (not the bf16 goldens: int4 differs in 3 of 10).
    // Case 06 ran to 128 tokens there; its hash here covers the first MAX_DEC (48) of those recorded tokens.
    static const uint64_t want[10] = {
        0xa62cdf28ce2b8b43ull, 0xf44106562bee68b0ull, 0x7cfd8be896d0bbb4ull, 0x17aa7777c5a24353ull,
        0x450b646074f9bdf8ull, 0xac907a6dee19731full, 0x5b93561183ea2619ull, 0xeb10fda5452e1d1full,
        0x2ded4c46d263ded1ull, 0x2dfc6ea6e8eb6bb4ull,
    };
    static NeedleGenResult res;
    static int ids[MAX_ENC];
    int ok = 0;
    if (!ready) return 0;
    for (int i = 0; i < NUM_GOLDEN_CASES && i < 10; i++) {
        const GoldenCase *g = &GOLDEN_CASES[i];
        int n = needle_tok_encode(&model, g->prompt_text, 1, ids, MAX_ENC);
        if (n != g->n_input_ids || memcmp(ids, g->input_ids, (size_t)n * sizeof(int)) != 0) continue;
        if (needle_generate_greedy(&model, ids, n, MAX_DEC, &res) == 0 && res.tokens_fnv1a64 == want[i]) ok++;
    }
    return ok;
}
#endif
