// Bounded media codecs: DEFLATE both ways, indexed PNG writer, PNG/BMP preview reader, WAV parser.
// Every multi-byte field is read and written by bytes, so host and Wii behave the same.
// PNG acceptance mirrors decode_png() in cactus/bridge/cactus_bridge.py; keep the two in step.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#include "deck_media.h"
#include <string.h>

#define BRIDGE_MAX_BYTES 524288u
#define ASR_MAX_BYTES 320000u
#define MAX_PREVIEW_DIM 8192  // keeps the scaler's products inside 32 bits

static const uint8_t PNG_SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]; }
static unsigned le16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static size_t min_sz(size_t a, size_t b) { return a < b ? a : b; }

// Start of the first `align`ed byte in work, or NULL when `need` bytes do not fit after it.
static void *work_align(void *work, size_t have, size_t need) {
    size_t skip = (size_t)(-(uintptr_t)work & 31u);
    return work && have >= skip && have - skip >= need ? (uint8_t *)work + skip : NULL;
}

static uint32_t crc32_png(const uint8_t *p, size_t n) {
    static const uint32_t T[16] = {
        0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
        0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        c = c >> 4 ^ T[c & 15];
        c = c >> 4 ^ T[c & 15];
    }
    return ~c;
}

static uint32_t adler32(uint32_t adler, const uint8_t *p, size_t n) {
    uint32_t a = adler & 0xFFFF, b = adler >> 16;
    while (n) {
        size_t k = min_sz(n, 5552);  // most bytes that cannot overflow b
        n -= k;
        while (k--) b += a += *p++;
        a %= 65521;
        b %= 65521;
    }
    return b << 16 | a;
}

static unsigned rev_bits(unsigned v, int n) {
    unsigned r = 0;
    while (n--) r = r << 1 | (v & 1), v >>= 1;
    return r;
}

// ---------------------------------------------------------------- PNG encoder
// Input is packed on the fly into history + one block. Greedy hash-chain LZ77 with a fixed probe limit, so the
// cost per input byte is bounded whatever the drawing looks like.
#define ENC_WIN 8192    // history, about 25 rows of a 640-pixel canvas
#define ENC_BLK 16384   // must be a multiple of ENC_WIN, so prev[] slots survive the slide
#define ENC_HASH_BITS 13
#define ENC_PROBES 16
#define ENC_NICE 128

typedef struct { uint8_t *p; size_t len, cap; uint32_t bb; int nb, over; } Out;
typedef struct {
    uint8_t buf[ENC_WIN + ENC_BLK];
    uint16_t head[1 << ENC_HASH_BITS], prev[ENC_WIN];  // buf position + 1, 0 = none
} EncWork;
_Static_assert(sizeof(EncWork) + 31 <= PNG_WORK_BYTES, "encoder work area");

static void put8(Out *o, unsigned v) {
    if (o->len < o->cap) o->p[o->len++] = (uint8_t)v;
    else o->over = 1;
}
static void put32(Out *o, uint32_t v) { put8(o, v >> 24); put8(o, v >> 16 & 255); put8(o, v >> 8 & 255); put8(o, v & 255); }
static void put_bits(Out *o, uint32_t v, int n) {  // n <= 16
    o->bb |= v << o->nb;
    for (o->nb += n; o->nb >= 8; o->nb -= 8, o->bb >>= 8) put8(o, o->bb & 255);
}
static void put_align(Out *o) { if (o->nb) put_bits(o, 0, 8 - o->nb); }

static size_t chunk_begin(Out *o, const char *tag) {
    size_t at = o->len;
    put32(o, 0);
    for (int i = 0; i < 4; i++) put8(o, (uint8_t)tag[i]);
    return at;
}
static void chunk_end(Out *o, size_t at) {
    if (o->over) return;
    uint32_t n = (uint32_t)(o->len - at - 8);
    for (int i = 0; i < 4; i++) o->p[at + i] = (uint8_t)(n >> (24 - 8 * i));
    put32(o, crc32_png(o->p + at + 4, n + 4));
}

static void put_sym(Out *o, unsigned s) {  // fixed literal/length code
    if (s < 144) put_bits(o, rev_bits(0x30 + s, 8), 8);
    else if (s < 256) put_bits(o, rev_bits(0x190 + s - 144, 9), 9);
    else if (s < 280) put_bits(o, rev_bits(s - 256, 7), 7);
    else put_bits(o, rev_bits(0xC0 + s - 280, 8), 8);
}
static int log2_u(unsigned v) { int n = 0; while (v >>= 1) n++; return n; }
static void put_match(Out *o, unsigned len, unsigned dist) {
    unsigned l = len - 3, d = dist - 1;
    if (len == 258) put_sym(o, 285);
    else if (l < 8) put_sym(o, 257 + l);
    else {
        int e = log2_u(l) - 2;
        put_sym(o, 257 + 4 * (unsigned)(e + 1) + (l >> e & 3));
        put_bits(o, l & ((1u << e) - 1), e);
    }
    if (d < 4) put_bits(o, rev_bits(d, 5), 5);
    else {
        int e = log2_u(d) - 1;
        put_bits(o, rev_bits(2 * (unsigned)(e + 1) + (d >> e & 1), 5), 5);
        put_bits(o, d & ((1u << e) - 1), e);
    }
}

static unsigned enc_hash(const uint8_t *p) {
    return (((uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]) * 2654435761u) >> (32 - ENC_HASH_BITS);
}
static void enc_insert(EncWork *w, unsigned pos) {
    unsigned h = enc_hash(w->buf + pos);
    w->prev[pos & (ENC_WIN - 1)] = w->head[h];
    w->head[h] = (uint16_t)(pos + 1);
}

static void enc_block(EncWork *w, Out *o, unsigned pos, unsigned end, int final) {
    Out start = *o;
    unsigned from = pos;
    put_bits(o, (unsigned)final | 1u << 1, 3);
    while (pos < end && !o->over) {
        const uint8_t *s = w->buf + pos;
        unsigned room = end - pos, best = 2, dist = 0;
        if (room > 258) room = 258;
        if (room >= 3) {
            unsigned c = w->head[enc_hash(s)];
            for (int probe = ENC_PROBES; c && pos - (c - 1) <= ENC_WIN && probe; probe--) {
                const uint8_t *m = w->buf + (c - 1);
                if (m[best] == s[best] && m[0] == s[0]) {
                    unsigned n = 0;
                    while (n < room && m[n] == s[n]) n++;
                    if (n > best) {
                        best = n;
                        dist = pos - (c - 1);
                        if (n >= ENC_NICE || n == room) break;
                    }
                }
                unsigned next = w->prev[(c - 1) & (ENC_WIN - 1)];
                if (next >= c) break;  // slot already reused by a newer position
                c = next;
            }
        }
        unsigned step = dist ? best : 1;
        if (dist) put_match(o, best, dist);
        else put_sym(o, *s);
        for (; step; step--, pos++)
            if (end - pos >= 3) enc_insert(w, pos);
    }
    put_sym(o, 256);
    size_t n = end - from, bits = (o->len - start.len) * 8 + (size_t)o->nb - (size_t)start.nb;
    if (!o->over && bits <= 8 * n + 42) return;
    *o = start;  // incompressible: store it
    put_bits(o, (unsigned)final, 3);
    put_align(o);
    put8(o, n & 255); put8(o, n >> 8 & 255);
    put8(o, ~n & 255); put8(o, ~n >> 8 & 255);
    if (o->cap - o->len < n) { o->over = 1; return; }
    memcpy(o->p + o->len, w->buf + from, n);
    o->len += n;
}

static void enc_slide(EncWork *w) {
    memmove(w->buf, w->buf + ENC_BLK, ENC_WIN);
    for (int i = 0; i < 1 << ENC_HASH_BITS; i++) w->head[i] = w->head[i] > ENC_BLK ? (uint16_t)(w->head[i] - ENC_BLK) : 0;
    for (int i = 0; i < ENC_WIN; i++) w->prev[i] = w->prev[i] > ENC_BLK ? (uint16_t)(w->prev[i] - ENC_BLK) : 0;
}

size_t png_encode_indexed(const uint8_t *px, int w, int h, const uint8_t *rgb, int ncolors,
                          uint8_t *out, size_t cap, void *work, size_t work_bytes) {
    EncWork *e = work_align(work, work_bytes, sizeof *e);
    if (!e || !px || !rgb || !out || w < 1 || h < 1 || w > IMG_MAX_DIM || h > IMG_MAX_DIM || ncolors < 1 || ncolors > 16)
        return 0;
    memset(e->head, 0, sizeof e->head);
    memset(e->prev, 0, sizeof e->prev);

    Out o = {.p = out, .cap = cap};
    for (int i = 0; i < 8; i++) put8(&o, PNG_SIG[i]);
    size_t at = chunk_begin(&o, "IHDR");
    put32(&o, (uint32_t)w); put32(&o, (uint32_t)h);
    put8(&o, 4); put8(&o, 3); put8(&o, 0); put8(&o, 0); put8(&o, 0);
    chunk_end(&o, at);
    at = chunk_begin(&o, "PLTE");
    for (int i = 0; i < ncolors * 3; i++) put8(&o, rgb[i]);
    chunk_end(&o, at);
    at = chunk_begin(&o, "IDAT");
    put8(&o, 0x78); put8(&o, 0x01);

    uint32_t adler = 1, row = ((uint32_t)w + 1) / 2 + 1, col = 0, left = row * (uint32_t)h;  // row: filter byte + pixels
    unsigned base = 0;
    while (left && !o.over) {
        unsigned n = min_u32(left, (base ? 0 : ENC_WIN) + ENC_BLK), bad = 0;
        uint8_t *d = e->buf + base, *stop = d + n;
        while (d < stop) {
            if (col == 0) *d++ = 0, col = 1;  // filter None: LZ77 already finds the row above
            for (; col < row && d < stop; col++) {
                unsigned hi = *px++, lo = 2 * col <= (uint32_t)w ? *px++ : 0;
                bad |= hi >= (unsigned)ncolors || lo >= (unsigned)ncolors;
                *d++ = (uint8_t)(hi << 4 | (lo & 15));
            }
            if (col == row) col = 0;
        }
        if (bad) return 0;  // the bridge rejects an index past the palette
        adler = adler32(adler, e->buf + base, n);
        left -= n;
        enc_block(e, &o, base, base + n, left == 0);
        if (left) enc_slide(e), base = ENC_WIN;
    }
    put_align(&o);
    put32(&o, adler);
    chunk_end(&o, at);
    chunk_end(&o, chunk_begin(&o, "IEND"));
    return o.over ? 0 : o.len;
}

// ---------------------------------------------------------------- PNG container
typedef struct {
    uint32_t w, h;
    int depth, color, chans, have_ihdr, supported;
    const uint8_t *plte, *trns;
    size_t nplte, ntrns, idat;  // colors, bytes, offset of the first IDAT (0 = none)
} Png;

// Walk and checksum every chunk through IEND. NULL when the container is sound; p->supported covers the format.
static const char *png_scan(const uint8_t *d, size_t len, Png *p) {
    memset(p, 0, sizeof *p);
    if (len < 8 || memcmp(d, PNG_SIG, 8)) return "not a PNG";
    for (size_t pos = 8; len - pos >= 12;) {
        size_t n = be32(d + pos);
        const uint8_t *tag = d + pos + 4, *body = tag + 4;
        if (n > len - pos - 12) return "truncated PNG";
        if (be32(body + n) != crc32_png(tag, n + 4)) return "PNG checksum mismatch";
        if (!p->have_ihdr) {
            if (memcmp(tag, "IHDR", 4) || n != 13) return "PNG header missing";
            p->w = be32(body);
            p->h = be32(body + 4);
            if (!p->w || !p->h || (p->w | p->h) >> 31) return "bad PNG dimensions";
            p->have_ihdr = 1;
            p->depth = body[8];
            p->color = body[9];
            p->chans = p->color == 0 || p->color == 3 ? 1 : p->color == 2 ? 3 : p->color == 4 ? 2 : p->color == 6 ? 4 : 0;
            p->supported = p->chans && !body[10] && !body[11] && !body[12] &&
                (p->depth == 8 || (p->chans == 1 && (p->depth == 1 || p->depth == 2 || p->depth == 4)));
        } else if (!memcmp(tag, "PLTE", 4)) {
            if (!n || n % 3 || n > 768) return "bad PNG palette";
            p->plte = body;
            p->nplte = n / 3;
        } else if (!memcmp(tag, "tRNS", 4)) {
            p->trns = body;
            p->ntrns = n;
        } else if (!memcmp(tag, "IDAT", 4)) {
            if (!p->idat) p->idat = pos;
        } else if (!memcmp(tag, "IEND", 4)) {
            if (p->color == 3 && !p->plte) return "PNG palette missing";
            return p->idat ? NULL : "PNG has no pixels";
        }
        pos += 12 + n;
    }
    return "truncated PNG";
}

// ---------------------------------------------------------------- streaming inflate over the IDAT chunks
#define INF_WIN 32768u
#define FAST_BITS 9
typedef struct { uint16_t fast[1 << FAST_BITS], count[16], symbol[288]; } Huff;  // fast: symbol << 4 | length
typedef struct {
    const uint8_t *file, *in, *end;  // unread part of the current IDAT body
    uint32_t bb;
    int nb;
    enum { INF_HEADER, INF_STORED, INF_CODES, INF_DONE } state;
    int final;
    uint32_t stored, mlen, mdist, wpos, have, adler;
    Huff lit, dist;
    uint8_t lens[320], win[INF_WIN];
} Inflate;

static int inf_next_idat(Inflate *z) {  // png_scan() already proved this walk stays in bounds and meets IEND
    for (;;) {
        const uint8_t *c = z->end + 4;  // skip the CRC
        if (!memcmp(c + 4, "IEND", 4)) return 0;
        uint32_t n = be32(c);
        z->end = c + 8 + n;
        z->in = memcmp(c + 4, "IDAT", 4) ? z->end : c + 8;
        if (z->in != z->end) return 1;
    }
}
static void inf_refill(Inflate *z) {
    while (z->nb <= 24) {
        if (z->in == z->end && !inf_next_idat(z)) return;
        z->bb |= (uint32_t)*z->in++ << z->nb;
        z->nb += 8;
    }
}
static int inf_bits(Inflate *z, int n) {  // n <= 16, -1 at end of input
    if (z->nb < n) inf_refill(z);
    if (z->nb < n) return -1;
    int v = (int)(z->bb & ((1u << n) - 1));
    z->bb >>= n;
    z->nb -= n;
    return v;
}

// Returns unused code space: 0 complete, > 0 incomplete, < 0 over-subscribed.
static int huff_build(Huff *h, const uint8_t *lens, int n) {
    unsigned offs[16], code[16];
    int left = 1;
    memset(h, 0, sizeof *h);
    for (int i = 0; i < n; i++) h->count[lens[i]]++;
    h->count[0] = 0;
    offs[0] = code[0] = 0;
    for (int l = 1; l < 16; l++) {
        left = left * 2 - h->count[l];
        if (left < 0) return left;
        offs[l] = offs[l - 1] + h->count[l - 1];
        code[l] = (code[l - 1] + h->count[l - 1]) << 1;
    }
    for (int i = 0; i < n; i++) {
        int l = lens[i];
        if (!l) continue;
        h->symbol[offs[l]++] = (uint16_t)i;
        unsigned c = code[l]++;
        if (l <= FAST_BITS)
            for (unsigned k = rev_bits(c, l); k < 1u << FAST_BITS; k += 1u << l) h->fast[k] = (uint16_t)(i << 4 | l);
    }
    return left;
}
static int huff_usable(const Huff *h, int left) { return left == 0 || (left == 1 << 14 && h->count[1] == 1); }

static int huff_decode(Inflate *z, const Huff *h) {
    if (z->nb < 15) inf_refill(z);
    int e = h->fast[z->bb & ((1u << FAST_BITS) - 1)], len = e & 15, sym = e >> 4;
    if (!e) {
        int code = 0, first = 0, index = 0;
        for (len = 1; len < 16; len++) {
            code |= (int)(z->bb >> (len - 1) & 1);
            int count = h->count[len];
            if (code - first < count) break;
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        if (len == 16) return -1;
        sym = h->symbol[index + code - first];
    }
    if (len > z->nb) return -1;
    z->bb >>= len;
    z->nb -= len;
    return sym;
}

static int inf_dynamic(Inflate *z) {
    static const uint8_t ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    int nlen = inf_bits(z, 5), ndist = inf_bits(z, 5), ncode = inf_bits(z, 4);
    if (nlen < 0 || ndist < 0 || ncode < 0 || nlen > 29 || ndist > 29) return -1;
    nlen += 257;
    ndist += 1;
    memset(z->lens, 0, 19);
    for (int i = 0; i < ncode + 4; i++) {
        int v = inf_bits(z, 3);
        if (v < 0) return -1;
        z->lens[ORDER[i]] = (uint8_t)v;
    }
    if (huff_build(&z->lit, z->lens, 19)) return -1;
    for (int i = 0; i < nlen + ndist;) {
        int s = huff_decode(z, &z->lit), rep = 1, v = s;
        if (s < 0) return -1;
        if (s >= 16) {
            int extra = inf_bits(z, s == 16 ? 2 : s == 17 ? 3 : 7);
            if (extra < 0 || (s == 16 && !i)) return -1;
            rep = extra + (s == 18 ? 11 : 3);
            v = s == 16 ? z->lens[i - 1] : 0;
        }
        if (rep > nlen + ndist - i) return -1;
        while (rep--) z->lens[i++] = (uint8_t)v;
    }
    if (!z->lens[256]) return -1;  // no end-of-block code
    if (!huff_usable(&z->lit, huff_build(&z->lit, z->lens, nlen))) return -1;
    int left = huff_build(&z->dist, z->lens + nlen, ndist);
    return left == 1 << 15 || huff_usable(&z->dist, left) ? 0 : -1;  // 1 << 15: literals only
}

static int inf_header(Inflate *z) {
    if (z->final) {
        inf_bits(z, z->nb & 7);
        uint32_t want = 0;
        for (int i = 0; i < 4; i++) {
            int b = inf_bits(z, 8);
            if (b < 0) return -1;
            want = want << 8 | (uint32_t)b;
        }
        z->state = INF_DONE;
        return want == z->adler ? 0 : -1;
    }
    int v = inf_bits(z, 3);
    if (v < 0) return -1;
    z->final = v & 1;
    switch (v >> 1) {
    case 0: {
        inf_bits(z, z->nb & 7);
        int n = inf_bits(z, 16), inv = inf_bits(z, 16);
        if (n < 0 || inv < 0 || (n ^ inv) != 0xFFFF) return -1;
        z->stored = (uint32_t)n;
        z->state = INF_STORED;
        return 0;
    }
    case 1:
        memset(z->lens, 8, 144);
        memset(z->lens + 144, 9, 112);
        memset(z->lens + 256, 7, 24);
        memset(z->lens + 280, 8, 8);
        huff_build(&z->lit, z->lens, 288);
        memset(z->lens, 5, 32);
        huff_build(&z->dist, z->lens, 32);
        z->state = INF_CODES;
        return 0;
    case 2:
        z->state = INF_CODES;
        return inf_dynamic(z);
    default:
        return -1;
    }
}

// Decode one symbol: writes a literal to *lit and returns 1, sets up a match or a state change and returns 0, or -1.
static int inf_symbol(Inflate *z, uint8_t *lit) {
    int s = huff_decode(z, &z->lit);
    if (s < 0 || s > 285) return -1;
    if (s < 256) { *lit = (uint8_t)s; return 1; }
    if (s == 256) { z->state = INF_HEADER; return 0; }
    uint32_t len = (uint32_t)s - 254;  // 257..264 are 3..10
    if (s == 285) len = 258;
    else if (s >= 265) {
        int e = (s - 261) >> 2, x = inf_bits(z, e);
        if (x < 0) return -1;
        len = 3 + ((4u + ((uint32_t)(s - 261) & 3)) << e) + (uint32_t)x;
    }
    int d = huff_decode(z, &z->dist);
    if (d < 0 || d > 29) return -1;
    uint32_t dist = (uint32_t)d + 1;
    if (d >= 4) {
        int e = (d >> 1) - 1, x = inf_bits(z, e);
        if (x < 0) return -1;
        dist = 1 + ((2u + ((uint32_t)d & 1)) << e) + (uint32_t)x;
    }
    if (dist > z->have) return -1;
    z->mlen = len;
    z->mdist = dist;
    return 0;
}

// Produce up to n bytes. Returns the count (short only at the verified end of the stream), or -1 when corrupt.
static int inf_read(Inflate *z, uint8_t *dst, int n) {
    int got = 0, folded = 0;
    while (got < n && z->state != INF_DONE) {
        int k = n - got;
        uint32_t w = z->wpos;
        if (z->mlen) {
            k = (int)min_u32((uint32_t)k, z->mlen);
            uint32_t from = w - z->mdist;
            for (int i = 0; i < k; i++) dst[got++] = z->win[w++ % INF_WIN] = z->win[from++ % INF_WIN];
            z->mlen -= (uint32_t)k;
            z->have = min_u32(INF_WIN, z->have + (uint32_t)k);
        } else if (z->state == INF_CODES) {
            int r = 0;
            while (got < n && (r = inf_symbol(z, dst + got)) > 0) {
                z->win[w++ % INF_WIN] = dst[got++];
                z->have += z->have < INF_WIN;
            }
            if (r < 0) return -1;
        } else if (z->state == INF_STORED && z->stored) {
            k = (int)min_u32((uint32_t)k, z->stored);
            for (int i = 0; i < k; i++) {
                int b = inf_bits(z, 8);
                if (b < 0) return -1;
                dst[got++] = z->win[w++ % INF_WIN] = (uint8_t)b;
            }
            z->stored -= (uint32_t)k;
            z->have = min_u32(INF_WIN, z->have + (uint32_t)k);
        } else if (z->state == INF_STORED) {
            z->state = INF_HEADER;
        } else {
            z->adler = adler32(z->adler, dst + folded, (size_t)(got - folded));
            folded = got;
            if (inf_header(z)) return -1;
        }
        z->wpos = w;
    }
    z->adler = adler32(z->adler, dst + folded, (size_t)(got - folded));
    return got;
}

static int inf_init(Inflate *z, const uint8_t *file, size_t idat) {
    memset(z, 0, offsetof(Inflate, lit));
    z->end = file + idat - 4;  // inf_next_idat() steps over a CRC to reach the first IDAT
    z->in = z->end;
    z->adler = 1;
    int cmf = inf_bits(z, 8), flg = inf_bits(z, 8);
    return cmf < 0 || flg < 0 || (cmf & 15) != 8 || cmf >> 4 > 7 || flg & 0x20 || (cmf << 8 | flg) % 31 ? -1 : 0;
}

// ---------------------------------------------------------------- row scaler
// Area averaging uses exact integer weights: a source pixel is tw units wide and a target pixel sw units, so the
// weights of one target pixel sum to sw * sh, and 255 * 2048 * 2048 still fits 32 bits.
typedef struct {
    Inflate z;
    uint8_t rows[2][IMG_MAX_DIM * 4];
    uint32_t line[IMG_MAX_DIM], pal[256];                    // source row as 0x00RRGGBB
    uint32_t hsum[IMG_MAX_DIM * 3], vsum[IMG_MAX_DIM * 3];   // R, G, B per target column
} ImgWork;
_Static_assert(sizeof(ImgWork) + 31 <= IMG_WORK_BYTES, "decoder work area");

typedef struct {
    uint32_t *dst;
    size_t at;  // index of the next target row
    uint32_t dw, sw, sh, tw, th, y, ty, vpos;
    int shrink;
} Scaler;

static void scale_init(Scaler *s, ImgWork *k, uint32_t *dst, uint32_t dw, uint32_t dh, uint32_t sw, uint32_t sh) {
    memset(s, 0, sizeof *s);
    s->dw = dw; s->sw = sw; s->sh = sh;
    if (dw * sh <= dh * sw) s->tw = dw, s->th = (sh * dw + sw / 2) / sw;
    else s->th = dh, s->tw = (sw * dh + sh / 2) / sh;
    if (!s->tw) s->tw = 1;
    if (!s->th) s->th = 1;
    s->shrink = s->tw <= sw && s->th <= sh && (s->tw < sw || s->th < sh);
    s->dst = dst;
    s->at = (size_t)((dh - s->th) / 2) * dw + (dw - s->tw) / 2;
    memset(k->vsum, 0, sizeof k->vsum);
}

static void scale_row(Scaler *s, ImgWork *k) {
    uint32_t sw = s->sw, sh = s->sh, tw = s->tw, th = s->th;
    if (!s->shrink) {  // nearest, or a plain copy at 1:1
        const uint32_t *first = NULL;
        for (; s->ty < th && (2 * s->ty + 1) * sh / (2 * th) == s->y; s->ty++, s->at += s->dw) {
            uint32_t *row = s->dst + s->at;
            if (first) { memcpy(row, first, tw * sizeof *first); continue; }
            uint32_t acc = sw, sx = 0;
            for (uint32_t x = 0; x < tw; x++, acc += 2 * sw) {
                while (acc >= 2 * tw) acc -= 2 * tw, sx++;
                row[x] = k->line[sx];
            }
            first = row;
        }
        s->y++;
        return;
    }
    uint32_t *h = k->hsum, pos = 0;
    memset(h, 0, tw * 3 * sizeof *h);
    for (uint32_t x = 0; x < sw; x++) {
        uint32_t c = k->line[x], r = c >> 16, g = c >> 8 & 255, b = c & 255;
        for (uint32_t avail = tw; avail;) {
            uint32_t t = min_u32(avail, sw - pos);
            h[0] += r * t; h[1] += g * t; h[2] += b * t;
            avail -= t;
            if ((pos += t) == sw) pos = 0, h += 3;
        }
    }
    uint32_t area = sw * sh, *v = k->vsum;
    for (uint32_t avail = th; avail;) {
        uint32_t t = min_u32(avail, sh - s->vpos);
        for (uint32_t i = 0; i < tw * 3; i++) v[i] += k->hsum[i] * t;
        avail -= t;
        if ((s->vpos += t) < sh) continue;
        s->vpos = 0;
        uint32_t *row = s->dst + s->at;
        for (uint32_t x = 0; x < tw; x++)
            row[x] = (v[3 * x] + area / 2) / area << 16 | (v[3 * x + 1] + area / 2) / area << 8 |
                     (v[3 * x + 2] + area / 2) / area;
        memset(v, 0, tw * 3 * sizeof *v);
        s->at += s->dw;
    }
}

// ---------------------------------------------------------------- PNG pixels
static uint32_t over_white(const uint8_t *rgb, uint32_t a) {
    uint32_t w = 255 * (255 - a) + 127;
    return (rgb[0] * a + w) / 255 << 16 | (rgb[1] * a + w) / 255 << 8 | (rgb[2] * a + w) / 255;
}

static int unfilter(int type, uint8_t *cur, const uint8_t *up, int n, int bpp) {
    switch (type) {
    case 0: return 0;
    case 1: for (int i = bpp; i < n; i++) cur[i] = (uint8_t)(cur[i] + cur[i - bpp]); return 0;
    case 2: for (int i = 0; i < n; i++) cur[i] = (uint8_t)(cur[i] + up[i]); return 0;
    case 3:
        for (int i = 0; i < n; i++) cur[i] = (uint8_t)(cur[i] + (((i < bpp ? 0 : cur[i - bpp]) + up[i]) >> 1));
        return 0;
    case 4:
        for (int i = 0; i < n; i++) {
            int a = i < bpp ? 0 : cur[i - bpp], b = up[i], c = i < bpp ? 0 : up[i - bpp];
            int pa = b - c, pb = a - c, pc = pa + pb;
            if (pa < 0) pa = -pa;
            if (pb < 0) pb = -pb;
            if (pc < 0) pc = -pc;
            cur[i] = (uint8_t)(cur[i] + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c));
        }
        return 0;
    default: return -1;
    }
}

static const char *png_decode(const uint8_t *data, size_t len, uint32_t *dst, int dw, int dh, ImgWork *k) {
    Png p;
    const char *err = png_scan(data, len, &p);
    if (err) return err;
    if (!p.supported) return "unsupported PNG (16-bit or interlaced)";
    if (p.w > IMG_MAX_DIM || p.h > IMG_MAX_DIM) return "image is larger than 2048x2048";
    if (inf_init(&k->z, data, p.idat)) return "corrupt PNG data";

    unsigned ncol = p.color == 3 ? (unsigned)p.nplte : 1u << p.depth, mask = (1u << p.depth) - 1;
    if (p.chans == 1)
        for (unsigned i = 0; i < ncol; i++)
            k->pal[i] = p.color == 3 ? over_white(p.plte + 3 * i, i < p.ntrns ? p.trns[i] : 255) : i * (255 / mask) * 0x010101u;
    int stride = (int)(p.w * (unsigned)(p.chans * p.depth) + 7) / 8;
    uint8_t *cur = k->rows[0], *up = k->rows[1], extra;
    memset(up, 0, (size_t)stride);
    Scaler s;
    scale_init(&s, k, dst, (uint32_t)dw, (uint32_t)dh, p.w, p.h);
    for (uint32_t y = 0; y < p.h; y++) {
        uint8_t type;
        if (inf_read(&k->z, &type, 1) != 1 || inf_read(&k->z, cur, stride) != stride) return "corrupt PNG data";
        if (unfilter(type, cur, up, stride, p.chans)) return "bad PNG filter";
        const uint8_t *q = cur;
        for (uint32_t x = 0; x < p.w; x++, q += p.chans) {
            if (p.chans == 1) {
                unsigned bit = x * (unsigned)p.depth;
                unsigned v = p.depth == 8 ? *q : cur[bit >> 3] >> (8 - (unsigned)p.depth - (bit & 7)) & mask;
                if (v >= ncol) return "PNG palette index out of range";
                k->line[x] = k->pal[v];
            } else if (p.chans == 2) {
                const uint8_t g[3] = {q[0], q[0], q[0]};
                k->line[x] = over_white(g, q[1]);
            } else {
                k->line[x] = p.chans == 4 ? over_white(q, q[3]) : (uint32_t)q[0] << 16 | (uint32_t)q[1] << 8 | q[2];
            }
        }
        scale_row(&s, k);
        uint8_t *t = cur; cur = up; up = t;
    }
    return inf_read(&k->z, &extra, 1) ? "corrupt PNG data" : NULL;  // must end here, checksum verified
}

// ---------------------------------------------------------------- BMP
static int bmp_size(const uint8_t *d, size_t len, uint32_t *w, uint32_t *h, int *top_down) {
    if (len < 54 || d[0] != 'B' || d[1] != 'M') return -1;
    uint32_t hdr = le32(d + 14), rh = le32(d + 22);
    *w = le32(d + 18);
    *top_down = (int)(rh >> 31);
    *h = *top_down ? 0u - rh : rh;
    return hdr < 40 || hdr > 124 || hdr > len - 14 || !*w || *w >> 31 || !*h || *h >> 31 ? -1 : 0;
}

static const char *bmp_decode(const uint8_t *d, size_t len, uint32_t *dst, int dw, int dh, ImgWork *k) {
    uint32_t w, h;
    int top_down;
    if (bmp_size(d, len, &w, &h, &top_down)) return "bad BMP header";
    if (w > IMG_MAX_DIM || h > IMG_MAX_DIM) return "image is larger than 2048x2048";
    unsigned bpp = le16(d + 28);
    if (le16(d + 26) != 1 || le32(d + 30) || (bpp != 8 && bpp != 24 && bpp != 32)) return "unsupported BMP (need 8, 24 or 32-bit, uncompressed)";
    size_t table = 14 + (size_t)le32(d + 14), off = le32(d + 10), stride = (w * bpp + 31) / 32 * 4;
    uint32_t ncol = 0;
    if (bpp == 8) {
        ncol = le32(d + 46);
        if (!ncol) ncol = 256;
        if (ncol > 256 || len - table < ncol * 4) return "bad BMP palette";
        for (uint32_t i = 0; i < ncol; i++) k->pal[i] = le32(d + table + 4 * i) & 0xFFFFFF;
    }
    if (off < table + ncol * 4 || off > len || len - off < stride * h) return "truncated BMP";
    Scaler s;
    scale_init(&s, k, dst, (uint32_t)dw, (uint32_t)dh, w, h);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *q = d + off + stride * (top_down ? y : h - 1 - y);
        for (uint32_t x = 0; x < w; x++, q += bpp / 8) {
            if (bpp == 8 && *q >= ncol) return "BMP palette index out of range";
            k->line[x] = bpp == 8 ? k->pal[*q] : (uint32_t)q[2] << 16 | (uint32_t)q[1] << 8 | q[0];
        }
        scale_row(&s, k);
    }
    return NULL;
}

// ---------------------------------------------------------------- public image API
// Succeeds whenever the size is readable, so the caller can show it; image_decode_fit() explains a damaged body.
// Without a work area the compressed pixels cannot be checked here: bridge_ok covers container, checksums and limits.
int image_probe(const uint8_t *data, size_t len, ImageInfo *info) {
    if (!info) return -1;
    memset(info, 0, sizeof *info);
    if (!data) return -1;
    Png p;
    uint32_t w, h;
    int top_down;
    const char *err = png_scan(data, len, &p);
    if (p.have_ihdr) {
        w = p.w;
        h = p.h;
        info->is_png = 1;
        info->bridge_ok = !err && p.supported && w <= IMG_MAX_DIM && h <= IMG_MAX_DIM && len <= BRIDGE_MAX_BYTES;
    } else if (bmp_size(data, len, &w, &h, &top_down)) return -1;
    info->width = (int)w;
    info->height = (int)h;
    return 0;
}

int image_decode_fit(const uint8_t *data, size_t len, uint32_t *dst, int dw, int dh,
                     void *work, size_t work_bytes, const char **err) {
    ImgWork *k = work_align(work, work_bytes, sizeof *k);
    const char *e = NULL;
    if (!data || !dst || !k || dw < 1 || dh < 1 || dw > MAX_PREVIEW_DIM || dh > MAX_PREVIEW_DIM) e = "bad preview arguments";
    else {
        size_t bytes = (size_t)dw * (size_t)dh * sizeof *dst;
        memset(dst, 0, bytes);
        if (len >= 8 && !memcmp(data, PNG_SIG, 8)) e = png_decode(data, len, dst, dw, dh, k);
        else if (len >= 2 && data[0] == 'B' && data[1] == 'M') e = bmp_decode(data, len, dst, dw, dh, k);
        else e = "not a PNG or BMP";
        if (e) memset(dst, 0, bytes);  // never leave half a picture behind
    }
    if (err) *err = e;
    return e ? -1 : 0;
}

void image_to_gray16(const uint32_t *src, int n, uint8_t *px, uint8_t rgb[48]) {
    for (int i = 0; i < 48; i++) rgb[i] = (uint8_t)(i / 3 * 17);
    for (int i = 0; i < n; i++) {
        uint32_t c = src[i], luma = (77 * (c >> 16 & 255) + 150 * (c >> 8 & 255) + 29 * (c & 255) + 128) >> 8;
        px[i] = (uint8_t)((luma * 15 + 127) / 255);
    }
}

// ---------------------------------------------------------------- WAV
static const char *wav_scan(const uint8_t *d, size_t len, WavInfo *out) {
    static const uint8_t PCM_GUID[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
    if (!d || len < 12 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) return "not a WAV file";
    uint32_t rate = 0;
    unsigned ch = 0;
    for (size_t pos = 12; len - pos >= 8;) {
        const uint8_t *body = d + pos + 8;
        size_t left = len - pos - 8, n = le32(d + pos + 4);
        if (!memcmp(d + pos, "data", 4)) {
            if (!ch) return "WAV format missing";
            size_t frames = min_sz(min_sz(n, left), ASR_MAX_BYTES) / (2 * ch);  // a cut-off recording is still usable
            frames = min_sz(frames, (size_t)ASR_MAX_SECONDS * rate);
            if (!frames) return "WAV has no audio";
            out->rate = (int)rate;
            out->channels = (int)ch;
            out->pcm = body;
            out->bytes = frames * 2 * ch;
            return NULL;
        }
        if (n > left) return "truncated WAV";
        if (!memcmp(d + pos, "fmt ", 4)) {
            if (n < 16) return "bad WAV format";
            unsigned tag = le16(body);
            if (tag == 0xFFFE && n >= 40 && le16(body + 16) >= 22 && le16(body + 18) == 16 && !memcmp(body + 24, PCM_GUID, 16)) tag = 1;
            ch = le16(body + 2);
            rate = le32(body + 4);
            if (tag != 1 || le16(body + 14) != 16) return "WAV must be 16-bit PCM";
            if (ch < 1 || ch > 2 || le16(body + 12) != 2 * ch) return "WAV must be mono or stereo";
            if (rate < 8000 || rate > 48000) return "WAV rate must be 8 to 48 kHz";
        }
        pos += 8 + n;
        if (n & 1 && pos < len) pos++;
    }
    return "WAV has no audio";
}

int wav_parse(const uint8_t *data, size_t len, WavInfo *out, const char **err) {
    const char *e = "bad WAV arguments";
    if (out) {
        memset(out, 0, sizeof *out);
        e = wav_scan(data, len, out);
    }
    if (err) *err = e;
    return e ? -1 : 0;
}
