// Tests for deck_media.c: cross-checks against the bridge's own PNG code and numpy, then fuzzing.
// Run from the wai directory:
//   gcc -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
//     -Iwiillama/wii/source wiillama/tools/deck_media_test.c wiillama/wii/source/deck_media.c -lm
//     -o /tmp/deck_media_test && /tmp/deck_media_test
// Optional arguments: python binary, bridge directory, mutation count.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include "deck_media.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// Writes cases.bin for the C side and checks the PNGs the C side encoded. Record: u32le kind, dw, dh, want,
// w, h, bridge_ok, file bytes; then the file, then dw * dh * 3 expected bytes when want is 1.
static const char *const PY[] = {
"import sys, struct, zlib, glob\n",
"sys.dont_write_bytecode = True\n",
"sys.path.insert(0, sys.argv[1])\n",
"import numpy as np\n",
"import cactus_bridge as B\n",
"d = sys.argv[2]\n",
"n = 0\n",
"for f in sorted(glob.glob(d + '/enc_*.png')):\n",
"    raw = open(f[:-3] + 'raw', 'rb').read()\n",
"    w, h, nc = struct.unpack('<III', raw[:12])\n",
"    pal = np.frombuffer(raw, np.uint8, nc * 3, 12).reshape(-1, 3)\n",
"    idx = np.frombuffer(raw, np.uint8, w * h, 12 + nc * 3).reshape(h, w)\n",
"    png = open(f, 'rb').read()\n",
"    assert np.array_equal(B.decode_image(png, w, h, B.IMG_PNG), pal[idx]), f\n",
"    assert png[24:29] == bytes((4, 3, 0, 0, 0)), f\n",
"    at, z = 8, b''\n",
"    while at < len(png):\n",
"        k = struct.unpack('>I', png[at:at + 4])[0]\n",
"        z += png[at + 8:at + 8 + k] if png[at + 4:at + 8] == b'IDAT' else b''\n",
"        at += 12 + k\n",
"    o = zlib.decompressobj()\n",
"    assert len(o.decompress(z)) == h * ((w + 1) // 2 + 1) and o.eof and not o.unused_data, f\n",
"    n += 1\n",
"print(f'python: {n} encoded PNGs pixel-exact in the bridge, zlib stream complete with valid Adler-32')\n",
"rng = np.random.default_rng(5)\n",
"out = open(d + '/cases.bin', 'wb')\n",
"count = {}\n",
"def fit(img, dw, dh):\n",
"    h, w = img.shape[:2]\n",
"    if dw * h <= dh * w: tw, th = dw, max(1, (2 * h * dw + w) // (2 * w))\n",
"    else: tw, th = max(1, (2 * w * dh + h) // (2 * h)), dh\n",
"    if tw <= w and th <= h:\n",
"        def weights(s, t):\n",
"            m = np.zeros((t, s), np.int64)\n",
"            for i in range(t):\n",
"                for j in range(i * s // t, min(s, -(-(i + 1) * s // t))):\n",
"                    m[i, j] = min((j + 1) * t, (i + 1) * s) - max(j * t, i * s)\n",
"            return m\n",
"        r = np.einsum('ij,jkc->ikc', weights(h, th), img.astype(np.int64))\n",
"        r = np.einsum('ij,kjc->kic', weights(w, tw), r)\n",
"        r = (r + w * h // 2) // (w * h)\n",
"    else:\n",
"        r = img[(2 * np.arange(th) + 1) * h // (2 * th)][:, (2 * np.arange(tw) + 1) * w // (2 * tw)]\n",
"    o = np.zeros((dh, dw, 3), np.uint8)\n",
"    y, x = (dh - th) // 2, (dw - tw) // 2\n",
"    o[y:y + th, x:x + tw] = r\n",
"    return o\n",
"def emit(kind, name, data, img, w, h, ok, dw=0, dh=0):\n",
"    dw, dh = dw or min(w, 64), dh or min(h, 64)\n",
"    out.write(struct.pack('<8I', kind, dw, dh, img is not None, w, h, ok, len(data)) + data)\n",
"    if img is not None: out.write(fit(img, dw, dh).tobytes())\n",
"    count[name] = count.get(name, 0) + 1\n",
"def chunk(t, b): return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b))\n",
"def parts(png):\n",
"    at, r = 8, []\n",
"    while at < len(png):\n",
"        k = struct.unpack('>I', png[at:at + 4])[0]\n",
"        r.append((png[at + 4:at + 8], png[at + 8:at + 8 + k]))\n",
"        at += 12 + k\n",
"    return r\n",
"def join(ps): return png_sig + b''.join(chunk(t, b) for t, b in ps)\n",
"png_sig = b'\\x89PNG\\r\\n\\x1a\\n'\n",
"def repack(png, how, trns=None):\n",
"    r = []\n",
"    for t, b in parts(png):\n",
"        if t != b'IDAT':\n",
"            r.append((t, b))\n",
"            if t == b'PLTE' and trns is not None: r.append((b'tRNS', trns))\n",
"            continue\n",
"        raw = zlib.decompress(b)\n",
"        c = zlib.compressobj(*how)\n",
"        z = c.compress(raw[:len(raw) // 2]) + c.flush(zlib.Z_FULL_FLUSH) + c.compress(raw[len(raw) // 2:]) + c.flush()\n",
"        cut = sorted(int(v) for v in rng.integers(0, len(z) + 1, 5))\n",
"        for a, e in zip([0] + cut, cut + [len(z)]): r.append((b'IDAT', z[a:e]))\n",
"    return join(r)\n",
"HOW = [(0, 8, 15), (1, 8, 15), (9, 8, 15), (6, 8, 9), (9, 8, 15, 9, zlib.Z_FIXED), (6, 8, 15, 8, zlib.Z_HUFFMAN_ONLY), (6, 8, 15, 8, zlib.Z_RLE)]\n",
"small = []\n",
"for w, h in ((1, 1), (2, 3), (7, 5), (37, 23), (64, 64)):\n",
"    for flt in ((0,), (1,), (2,), (3,), (4,), (4, 3, 2, 1, 0), (0, 1, 2, 3, 4)):\n",
"        for color, depth in ((0, 1), (0, 2), (0, 4), (0, 8), (3, 1), (3, 2), (3, 4), (3, 8), (2, 8), (4, 8), (6, 8)):\n",
"            ch = {0: 1, 3: 1, 2: 3, 4: 2, 6: 4}[color]\n",
"            noise = rng.integers(0, 1 << depth, (h, w, ch), dtype=np.uint8)\n",
"            ramp = ((np.add.outer(np.arange(h), np.arange(w))[..., None] * (1 + np.arange(ch))) % (1 << depth)).astype(np.uint8)\n",
"            for px in (noise, ramp):\n",
"                pal = rng.integers(0, 256, (1 << depth, 3), dtype=np.uint8) if color == 3 else None\n",
"                a = B.encode_png(px[..., 0] if ch == 1 else px, color, depth, pal, flt)\n",
"                emit(0, 'PNG 1:1', a, B.decode_png(a), w, h, 1)\n",
"                t = rng.integers(0, 256, int(rng.integers(1, (1 << depth) + 1)), dtype=np.uint8).tobytes() if color == 3 else None\n",
"                b = repack(a, HOW[int(rng.integers(len(HOW)))], t)\n",
"                emit(0, 'PNG 1:1 recompressed, split IDAT, tRNS', b, B.decode_png(b), w, h, 1)\n",
"                if (w, h) == (7, 5): small += [a, b]\n",
"yy, xx = np.mgrid[0:300, 0:400]\n",
"photo = np.stack([(xx * 3 + yy) % 256, (yy * 2) % 256, (xx ^ yy) % 256], 2).astype(np.uint8)\n",
"photo = (photo.astype(int) + rng.integers(0, 9, photo.shape)).clip(0, 255).astype(np.uint8)\n",
"for how in HOW:\n",
"    p = repack(B.encode_png(photo, 2, filters=(4, 1, 2, 3)), how)\n",
"    emit(0, 'PNG scaled', p, photo, 400, 300, len(p) <= 524288, 400, 300)\n",
"for dw, dh in ((1, 1), (320, 240), (200, 150), (399, 299), (400, 299), (133, 77), (17, 400), (640, 480), (401, 301), (900, 100)):\n",
"    p = B.encode_png(photo, 2, filters=(4,))\n",
"    emit(0, 'PNG scaled', p, photo, 400, 300, 1, dw, dh)\n",
"for w, h in ((2048, 2048), (2048, 1), (1, 2048), (2047, 1025)):\n",
"    for color, ch in ((6, 4), (0, 1)):\n",
"        px = (np.add.outer(np.arange(h) * 7, np.arange(w))[..., None] * (1 + np.arange(ch)) // 9 % 256).astype(np.uint8)\n",
"        p = B.encode_png(px if ch > 1 else px[..., 0], color, filters=(1, 2, 3, 4))\n",
"        emit(0, 'PNG large', p, B.decode_png(p), w, h, len(p) <= 524288, 320, 240)\n",
"def bmp(img, bpp, top, pal=None, hdr=40, pad=0):\n",
"    h, w = img.shape[:2]\n",
"    body = img if bpp == 8 else img[..., ::-1]\n",
"    if bpp == 32: body = np.concatenate([body, rng.integers(0, 256, (h, w, 1), dtype=np.uint8)], 2)\n",
"    rows = body.reshape(h, -1)\n",
"    rows = np.concatenate([rows, np.full((h, -rows.shape[1] % 4), 0xEE, np.uint8)], 1)\n",
"    px = (rows if top else rows[::-1]).tobytes()\n",
"    tab = b'' if pal is None else np.concatenate([pal[:, ::-1], np.zeros((len(pal), 1), np.uint8)], 1).tobytes()\n",
"    off = 14 + hdr + len(tab) + pad\n",
"    nc = 0 if pal is None or len(pal) == 256 else len(pal)\n",
"    return (b'BM' + struct.pack('<IHHI', off + len(px), 0, 0, off) + struct.pack('<IiiHHIIiiII', hdr, w, -h if top else h, 1, bpp, 0, 0, 0, 0, nc, 0)\n",
"            + bytes(hdr - 40) + tab + bytes(pad) + px)\n",
"for w, h in ((1, 1), (2, 3), (7, 5), (37, 23), (64, 64)):\n",
"    for top in (0, 1):\n",
"        for hdr in (40, 108, 124):\n",
"            for bpp, nc in ((24, 0), (32, 0), (8, 256), (8, 11)):\n",
"                if nc:\n",
"                    pal = rng.integers(0, 256, (nc, 3), dtype=np.uint8)\n",
"                    ix = rng.integers(0, nc, (h, w), dtype=np.uint8)\n",
"                    emit(1, 'BMP 1:1', bmp(ix, 8, top, pal, hdr, 6), pal[ix], w, h, 0)\n",
"                else:\n",
"                    im = rng.integers(0, 256, (h, w, 3), dtype=np.uint8)\n",
"                    emit(1, 'BMP 1:1', bmp(im, bpp, top, None, hdr), im, w, h, 0)\n",
"emit(1, 'BMP scaled', bmp(photo, 24, 0), photo, 400, 300, 0, 320, 200)\n",
"g = np.zeros((8, 8), np.uint8)\n",
"def ihdr(w, h, *r): return struct.pack('>IIBBBBB', w, h, *r)\n",
"ok = B.encode_png(g, 0)\n",
"def swap(png, tag, body): return join([(t, body if t == tag else b) for t, b in parts(png)])\n",
"def bad(name, data, w, h, brok=0, img=None):\n",
"    if data[:4] == b'\\x89PNG':\n",
"        try: B.decode_png(data); sure = True\n",
"        except B.BridgeError: sure = False\n",
"        assert sure == (img is not None), name\n",
"    emit(0, 'malformed', data, img, w, h, brok, 8, 8)\n",
"bad('interlaced', swap(ok, b'IHDR', ihdr(8, 8, 8, 0, 0, 0, 1)), 8, 8)\n",
"bad('16-bit', swap(ok, b'IHDR', ihdr(8, 8, 16, 0, 0, 0, 0)), 8, 8)\n",
"bad('4-bit RGB', swap(ok, b'IHDR', ihdr(8, 8, 4, 2, 0, 0, 0)), 8, 8)\n",
"bad('too wide', swap(ok, b'IHDR', ihdr(2049, 8, 8, 0, 0, 0, 0)), 2049, 8)\n",
"bad('lying size', swap(ok, b'IHDR', ihdr(8, 9, 8, 0, 0, 0, 0)), 8, 9, 1)\n",
"bad('bomb', swap(B.encode_png(np.zeros((2000, 2000), np.uint8), 0), b'IHDR', ihdr(8, 8, 8, 0, 0, 0, 0)), 8, 8, 1)\n",
"bad('filter 5', swap(ok, b'IDAT', zlib.compress(b'\\5' + bytes(8) + bytes(63))), 8, 8, 1)\n",
"bad('palette index', B.encode_png(g + 3, 3, 8, np.zeros((3, 3), np.uint8)), 8, 8, 1)\n",
"bad('no palette', B.encode_png(g, 3, 8), 8, 8)\n",
"bad('palette size', B.encode_png(g, 3, 8, np.zeros(4, np.uint8)), 8, 8)\n",
"bad('crc', ok[:-5] + bytes([ok[-5] ^ 1]) + ok[-4:], 8, 8)\n",
"bad('no IEND', ok[:-12], 8, 8)\n",
"bad('no IDAT', join([x for x in parts(ok) if x[0] != b'IDAT']), 8, 8)\n",
"z = zlib.compress(bytes(72))\n",
"bad('adler', swap(ok, b'IDAT', z[:-1] + bytes([z[-1] ^ 1])), 8, 8, 1)\n",
"bad('short deflate', swap(ok, b'IDAT', z[:-6]), 8, 8, 1)\n",
"bad('preset dictionary', swap(ok, b'IDAT', b'\\x78\\x20' + z[2:]), 8, 8, 1)\n",
"bad('trailing bytes are fine', ok + b'junk' * 9, 8, 8, 1, np.zeros((8, 8, 3), np.uint8))\n",
"bad('unknown chunk is fine', join(parts(ok)[:1] + [(b'teXt', b'hello')] + parts(ok)[1:]), 8, 8, 1, np.zeros((8, 8, 3), np.uint8))\n",
"noise = rng.integers(0, 256, (420, 420, 3), dtype=np.uint8)\n",
"p = B.encode_png(noise, 2)\n",
"assert len(p) > 524288\n",
"emit(0, 'PNG over the bridge byte cap', p, noise, 420, 420, 0, 420, 420)\n",
"same = adler = 0\n",
"for i in range(20000):  # damaged deflate data behind valid chunk checksums: accept exactly what zlib accepts\n",
"    src = parts(small[int(rng.integers(len(small)))])\n",
"    z = bytearray(b''.join(b for t, b in src if t == b'IDAT'))\n",
"    for _ in range(int(rng.integers(1, 4))): z[int(rng.integers(len(z)))] ^= 1 << int(rng.integers(8))\n",
"    if i % 8 == 0: z = z[:int(rng.integers(len(z)))]\n",
"    elif i % 8 > 2:  # repair the Adler-32 when the damaged stream still ends, so the pixels get compared\n",
"        o = zlib.decompressobj(-15)\n",
"        try: raw = o.decompress(bytes(z[2:]), 65536)\n",
"        except zlib.error: raw = b''\n",
"        if o.eof: z = z[:len(z) - len(o.unused_data)] + struct.pack('>I', zlib.adler32(raw))\n",
"    q = join([x for x in src if x[0] not in (b'IDAT', b'IEND')] + [(b'IDAT', bytes(z)), (b'IEND', b'')])\n",
"    try: img = B.decode_png(q)\n",
"    except B.BridgeError: img = None\n",
"    if img is not None:\n",
"        o = zlib.decompressobj()\n",
"        o.decompress(bytes(z))\n",
"        if not o.eof: img, adler = None, adler + 1  # bridge tolerates a cut Adler-32, we call it truncated\n",
"        else: same += 1\n",
"    emit(0, 'damaged deflate vs zlib', q, img, 7, 5, 1)\n",
"out.close()\n",
"for k, v in count.items(): print(f'python: {v} cases of {k}')\n",
"print(f'python: damaged deflate: {same} still valid, {adler} with only the checksum cut off')\n",
};

static int checks, fails;
static uint32_t work_img[IMG_WORK_BYTES / 4], work_png[PNG_WORK_BYTES / 4];
static uint64_t rng_state = 88172645463325252ull;
static uint32_t rnd(void) { rng_state ^= rng_state << 13; rng_state ^= rng_state >> 7; rng_state ^= rng_state << 17; return (uint32_t)(rng_state >> 16); }
static void check(int ok, const char *what) {
    checks++;
    if (!ok && ++fails <= 20) printf("FAIL: %s\n", what);
}
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static void *exact(const void *p, size_t n) { void *q = malloc(n ? n : 1); if (!q) abort(); if (n) memcpy(q, p, n); return n ? q : (free(q), malloc(0)); }
static void w32le(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }
static uint32_t r32le(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t r32be(const uint8_t *p) { return p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24; }
static uint32_t crc_slow(const uint8_t *p, size_t n) {
    uint32_t c = ~0u;
    while (n--) { c ^= *p++; for (int i = 0; i < 8; i++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
static int decode(const uint8_t *d, size_t n, uint32_t *dst, int dw, int dh, const char **err) {
    return image_decode_fit(d, n, dst, dw, dh, work_img, sizeof work_img, err);
}

// ---------------------------------------------------------------- encoder
static void dab(uint8_t *px, int w, int h, int cx, int cy, int r, int ink) {
    for (int y = -r; y <= r; y++) for (int x = -r; x <= r; x++)
        if (x * x + y * y <= r * r && cx + x >= 0 && cx + x < w && cy + y >= 0 && cy + y < h) px[(cy + y) * w + cx + x] = (uint8_t)ink;
}
static void sketch(uint8_t *px, int w, int h, int strokes) {  // wandering brush strokes, like an IR pointer
    memset(px, 0, (size_t)w * (size_t)h);
    for (int s = 0; s < strokes; s++) {
        int x = (int)(rnd() % (unsigned)w) * 256, y = (int)(rnd() % (unsigned)h) * 256, vx = 0, vy = 0, r = 1 + (int)(rnd() % 3), ink = 1 + (int)(rnd() % 6);
        for (int i = 0; i < 400; i++) {
            vx += (int)(rnd() % 129) - 64; vy += (int)(rnd() % 129) - 64;
            if (vx > 256) vx = 256;
            if (vx < -256) vx = -256;
            if (vy > 256) vy = 256;
            if (vy < -256) vy = -256;
            x += vx; y += vy;
            dab(px, w, h, x / 256, y / 256, r, ink);
        }
    }
}

static int enc_files;
static size_t encode_case(const char *dir, const char *label, const uint8_t *px, int w, int h, int nc) {
    uint8_t rgb[48];
    for (int i = 0; i < nc * 3; i++) rgb[i] = (uint8_t)rnd();
    uint8_t *ex = exact(px, (size_t)w * (size_t)h);
    size_t cap = (size_t)w * (size_t)h + 4096;
    uint8_t *out = malloc(cap);
    double best = 1e9;
    size_t n = 0;
    for (int i = 0; i < (label ? 20 : 1); i++) {
        double t = now_ms();
        n = png_encode_indexed(ex, w, h, rgb, nc, out, cap, work_png, sizeof work_png);
        t = now_ms() - t;
        if (t < best) best = t;
    }
    check(n > 0, "encode fits");
    if (label) printf("encode %-34s %4dx%-4d %7zu bytes  %.3f ms on this host\n", label, w, h, n, best);
    // Exact capacity works, one byte less (and every tiny capacity) returns 0 without writing past the buffer.
    size_t caps[] = {n, n - 1, n - 12, n / 2, 100, 41, 8, 1, 0};
    for (size_t i = 0; i < sizeof caps / sizeof *caps; i++) {
        if (caps[i] > n) continue;
        uint8_t *tight = malloc(caps[i]);
        size_t r = png_encode_indexed(ex, w, h, rgb, nc, tight ? tight : out, caps[i], work_png, sizeof work_png);
        check(r == (caps[i] == n ? n : 0), "encoder capacity");
        if (r) check(!memcmp(tight, out, n), "encoder is deterministic");
        free(tight);
    }
    ImageInfo info;
    check(!image_probe(out, n, &info) && info.width == w && info.height == h && info.is_png, "probe own PNG");
    check(info.bridge_ok == (n <= 524288), "own PNG is bridge_ok");
    if ((size_t)w * (size_t)h <= 640 * 480) {
        uint32_t *dst = malloc((size_t)w * (size_t)h * 4);
        const char *err;
        int bad = decode(out, n, dst, w, h, &err) != 0;
        for (int i = 0; !bad && i < w * h; i++) {
            const uint8_t *c = rgb + 3 * px[i];
            bad = dst[i] != ((uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2]);
        }
        check(!bad, "own round trip");
        free(dst);
    }
    char name[512];
    uint8_t head[12];
    w32le(head, (uint32_t)w); w32le(head + 4, (uint32_t)h); w32le(head + 8, (uint32_t)nc);
    snprintf(name, sizeof name, "%s/enc_%04d.png", dir, enc_files);
    FILE *f = fopen(name, "wb");
    if (!f || fwrite(out, 1, n, f) != n || fclose(f)) { perror(name); exit(1); }
    snprintf(name, sizeof name, "%s/enc_%04d.raw", dir, enc_files++);
    f = fopen(name, "wb");
    if (!f || fwrite(head, 1, 12, f) != 12 || fwrite(rgb, 1, (size_t)nc * 3, f) != (size_t)nc * 3 ||
        fwrite(px, 1, (size_t)w * (size_t)h, f) != (size_t)w * (size_t)h || fclose(f)) { perror(name); exit(1); }
    free(out);
    free(ex);
    return n;
}

static void test_encoder(const char *dir) {
    uint8_t *px = calloc(2048 * 2048, 1);
    const int W = 640, H = 480;
    size_t n;
    n = encode_case(dir, "empty canvas", px, W, H, 16);
    check(n < 25000, "empty canvas size");
    sketch(px, W, H, 12);
    n = encode_case(dir, "sketch, 12 strokes", px, W, H, 16);
    check(n < 25000, "sketch size");
    sketch(px, W, H, 60);
    encode_case(dir, "very busy sketch, 60 strokes", px, W, H, 16);
    for (int i = 0; i < W * H; i++) px[i] = rnd() & 15;
    n = encode_case(dir, "random pixels", px, W, H, 16);
    check(n < 154080 + 256, "random falls back to stored blocks");
    for (int i = 0; i < W * H; i++) px[i] = (uint8_t)((i / W * 7 + i % W * (1 + i / W % 5)) & 15);
    encode_case(dir, "diagonal gradient", px, W, H, 16);
    for (int i = 0; i < W * H; i++) px[i] = rnd() % 40 == 0;
    encode_case(dir, "sparse noise (chain stress)", px, W, H, 2);
    for (int i = 0; i < W * H; i++) px[i] = i % 97 == 0 || rnd() % 200 == 0;
    encode_case(dir, "near-periodic (match stress)", px, W, H, 2);
    for (int i = 0; i < 2048 * 2048; i++) px[i] = (uint8_t)((i >> 5 ^ i >> 14) & 15);
    encode_case(dir, "largest canvas", px, 2048, 2048, 16);
    for (int k = 0; k < 400; k++) {
        int w = 1 + (int)(rnd() % (k % 10 ? 70 : 700)), h = 1 + (int)(rnd() % (k % 10 ? 70 : 300)), nc = 1 + (int)(rnd() % 16), style = (int)(rnd() % 3);
        for (int i = 0; i < w * h; i++) px[i] = (uint8_t)(style == 0 ? (int)(rnd() % (unsigned)nc) : style == 1 ? (i / 9) % nc : (rnd() % 30 ? 0 : nc - 1));
        encode_case(dir, NULL, px, w, h, nc);
    }
    uint8_t out[256], rgb[48] = {0};
    memset(px, 0, 64);
    check(!png_encode_indexed(px, 0, 4, rgb, 16, out, sizeof out, work_png, sizeof work_png), "zero width");
    check(!png_encode_indexed(px, 4, 2049, rgb, 16, out, sizeof out, work_png, sizeof work_png), "too tall");
    check(!png_encode_indexed(px, 4, 4, rgb, 17, out, sizeof out, work_png, sizeof work_png), "too many colors");
    check(!png_encode_indexed(px, 4, 4, rgb, 16, out, sizeof out, work_png, 1000), "small work area");
    check(!png_encode_indexed(px, 4, 4, rgb, 16, out, sizeof out, NULL, sizeof work_png), "no work area");
    px[5] = 2;
    check(!png_encode_indexed(px, 4, 4, rgb, 2, out, sizeof out, work_png, sizeof work_png), "index past palette");
    uint8_t *odd = malloc(PNG_WORK_BYTES);
    check(png_encode_indexed(px, 4, 4, rgb, 3, out, sizeof out, odd + 1, PNG_WORK_BYTES - 1) > 0, "misaligned work area");
    free(odd);
    free(px);
}

// ---------------------------------------------------------------- cases made by Python
static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    rewind(f);
    uint8_t *b = malloc(*n + 1);
    if (!b || fread(b, 1, *n, f) != *n) exit(1);
    fclose(f);
    return b;
}

#define MAX_SEEDS 4096
static struct { uint8_t *d; size_t n; int kind; } seeds[MAX_SEEDS];
static int nseeds;
static void add_seed(const uint8_t *d, size_t n, int kind) {
    if (nseeds == MAX_SEEDS) return;
    seeds[nseeds].d = exact(d, n);
    seeds[nseeds].n = n;
    seeds[nseeds++].kind = kind;
}

static void test_cases(const char *dir) {
    char path[512];
    size_t total, at = 0;
    int n = 0, good = 0;
    double slowest = 0;
    snprintf(path, sizeof path, "%s/cases.bin", dir);
    uint8_t *all = slurp(path, &total);
    while (at + 32 <= total) {
        uint32_t v[8];
        for (int i = 0; i < 8; i++) v[i] = r32le(all + at + 4 * (size_t)i);
        at += 32;
        uint8_t *d = exact(all + at, v[7]);
        at += v[7];
        size_t pixels = (size_t)v[1] * v[2];
        uint32_t *dst = malloc(pixels * 4);
        const char *err = "unset";
        ImageInfo info;
        int probed = image_probe(d, v[7], &info);
        double t = now_ms();
        int r = decode(d, v[7], dst, (int)v[1], (int)v[2], &err);
        t = now_ms() - t;
        if (t > slowest) slowest = t;
        int bad = r != (v[3] ? 0 : -1) || !err != !r || probed || info.width != (int)v[4] || info.height != (int)v[5] ||
            info.is_png != !v[0] || info.bridge_ok != (int)v[6];
        for (size_t i = 0; i < pixels && !bad; i++) {
            const uint8_t *c = all + at + 3 * i;
            bad = dst[i] != (v[3] ? (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2] : 0);
        }
        if (bad) printf("case %d: want %u got %d (%s) probe %d %dx%d png %d ok %d\n", n, v[3], r, err ? err : "ok", probed, info.width, info.height, info.is_png, info.bridge_ok);
        check(!bad, "python case");
        if (v[3]) at += pixels * 3, good++;
        if (v[3] && v[7] < 1500 && v[4] > 2 && nseeds < MAX_SEEDS - 8) add_seed(d, v[7], (int)v[0]);
        free(dst);
        free(d);
        n++;
    }
    check(at == total && n > 0, "all cases read");
    printf("decode: %d python cases, %d pixel-exact, %d rejected as expected, slowest %.1f ms\n", n, good, n - good, slowest);
    free(all);
}

// ---------------------------------------------------------------- WAV and grays
static size_t make_wav(uint8_t *b, int rate, int ch, uint32_t data, int ext, int junk) {
    static const uint8_t GUID[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
    size_t n = 12;
    memcpy(b, "RIFF....WAVE", 12);
    if (junk) { memcpy(b + n, "LIST", 4); w32le(b + n + 4, (uint32_t)junk); memset(b + n + 8, 'x', (size_t)junk + 1); n += 8 + (size_t)junk + (junk & 1); }
    memcpy(b + n, "fmt ", 4);
    w32le(b + n + 4, ext ? 40 : 16);
    uint8_t *f = b + n + 8;
    memset(f, 0, 40);
    f[0] = ext ? 0xFE : 1; f[1] = ext ? 0xFF : 0; f[2] = (uint8_t)ch;
    w32le(f + 4, (uint32_t)rate);
    w32le(f + 8, (uint32_t)(rate * ch * 2));
    f[12] = (uint8_t)(ch * 2); f[14] = 16;
    if (ext) { f[16] = 22; f[18] = 16; memcpy(f + 24, GUID, 16); }
    n += 8 + (ext ? 40 : 16);
    memcpy(b + n, "data", 4);
    w32le(b + n + 4, data);
    n += 8;
    for (uint32_t i = 0; i < data; i++) b[n + i] = (uint8_t)(i * 7);
    n += data;
    w32le(b + 4, (uint32_t)n - 8);
    return n;
}

static void test_wav(void) {
    static const int RATE[] = {8000, 16000, 22050, 44100, 48000};
    uint8_t *b = malloc(2100000);
    const char *err;
    WavInfo i;
    int n = 0;
    for (int r = 0; r < 5; r++) for (int ch = 1; ch <= 2; ch++) for (int ext = 0; ext < 2; ext++) for (int junk = 0; junk < 8; junk += 7) {
        uint32_t secs[] = {(uint32_t)(ch * 2), (uint32_t)(RATE[r] * ch * 2), (uint32_t)(RATE[r] * ch * 2 * 6)};
        for (int s = 0; s < 3; s++, n++) {
            size_t len = make_wav(b, RATE[r], ch, secs[s], ext, junk);
            uint8_t *d = exact(b, len);
            size_t want = secs[s], five = (size_t)RATE[r] * (size_t)ch * 10;
            if (want > five) want = five;
            if (want > 320000) want = 320000;
            check(!wav_parse(d, len, &i, &err) && !err && i.rate == RATE[r] && i.channels == ch && i.bytes == want &&
                  i.pcm == d + len - secs[s], "valid WAV");
            free(d);
        }
    }
    size_t len = make_wav(b, 16000, 2, 1003, 0, 0);
    check(!wav_parse(b, len, &i, &err) && i.bytes == 1000, "partial frame is dropped");
    w32le(b + 40, 0xFFFFFFFFu);
    check(!wav_parse(b, len, &i, &err) && i.bytes == 1000, "oversized data length is clipped to the file");
    add_seed(b, 200, 2);
    struct { int at, val; const char *what; } bad[] = {
        {0, 'X', "RIFF tag"}, {8, 'X', "WAVE tag"}, {20, 3, "float"}, {22, 3, "3 channels"}, {22, 0, "0 channels"}, {34, 8, "8-bit"},
        {25, 0x10, "low rate"}, {26, 1, "high rate"}, {32, 3, "block align"}, {16, 14, "short fmt"}, {19, 0xFF, "huge fmt"}, {36, 'X', "no data"}};
    for (size_t k = 0; k < sizeof bad / sizeof *bad; k++, n++) {
        len = make_wav(b, 16000, 1, 64, 0, 0);
        b[bad[k].at] = (uint8_t)bad[k].val;
        check(wav_parse(b, len, &i, &err) == -1 && err && !i.pcm, bad[k].what);
    }
    len = make_wav(b, 16000, 1, 64, 1, 0);
    b[44] = 3;
    check(wav_parse(b, len, &i, &err) == -1, "extensible float");
    len = make_wav(b, 16000, 1, 0, 0, 0);
    check(wav_parse(b, len, &i, &err) == -1, "empty data");
    check(wav_parse(NULL, 0, &i, NULL) == -1, "null WAV");
    add_seed(b, make_wav(b, 16000, 1, 64, 0, 0), 2);
    add_seed(b, make_wav(b, 44100, 2, 64, 1, 7), 2);
    add_seed(b, make_wav(b, 48000, 1, 61, 0, 3), 2);
    printf("wav: %d files checked\n", n);
    free(b);
}

static void test_gray(void) {
    uint32_t src[256];
    uint8_t px[256], rgb[48];
    for (uint32_t i = 0; i < 256; i++) src[i] = i * 0x010101u;
    image_to_gray16(src, 256, px, rgb);
    int bad = 0;
    for (int i = 0; i < 48; i++) bad |= rgb[i] != i / 3 * 17;
    for (int i = 0; i < 256; i++) { int e = px[i] * 17 - i; bad |= e > 8 || e < -8; }
    uint32_t c[4] = {0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFFFF};
    image_to_gray16(c, 4, px, rgb);
    check(!bad && px[0] == 5 && px[1] == 9 && px[2] == 2 && px[3] == 15, "gray16");
}

// ---------------------------------------------------------------- fuzzing
static int accepted[3], tried[3];
static void feed(const uint8_t *p, size_t n, int kind) {
    uint8_t *d = exact(p, n);
    const char *err = NULL;
    tried[kind]++;
    if (kind == 2) {
        WavInfo i;
        int r = wav_parse(d, n, &i, &err);
        check(!r == !err, "WAV err set");
        if (!r) {
            volatile unsigned sum = 0;
            for (size_t k = 0; k < i.bytes; k++) sum += i.pcm[k];
            check(i.bytes && i.bytes <= 320000 && i.bytes % (2 * (size_t)i.channels) == 0 && i.bytes <= (size_t)i.rate * (size_t)i.channels * 10, "WAV bounds");
            accepted[kind]++;
        }
    } else {
        ImageInfo info;
        int p0 = image_probe(d, n, &info), dw = 1 + (int)(rnd() % 40), dh = 1 + (int)(rnd() % 40);
        uint32_t *dst = malloc((size_t)dw * (size_t)dh * 4);
        int r = decode(d, n, dst, dw, dh, &err);
        check(!r == !err, "image err set");
        if (!r) {
            uint32_t high = 0;
            for (int i = 0; i < dw * dh; i++) high |= dst[i] >> 24;
            check(!high && !p0 && info.bridge_ok == info.is_png, "accepted image is consistent");
            accepted[kind]++;
        }
        free(dst);
    }
    free(d);
}

static void fix_crcs(uint8_t *d, size_t n) {
    for (size_t at = 8; n >= at + 12;) {
        uint32_t k = r32be(d + at);
        if (k > n - at - 12) return;
        uint32_t c = crc_slow(d + at + 4, k + 4);
        for (int i = 0; i < 4; i++) d[at + 8 + k + (size_t)i] = (uint8_t)(c >> (24 - 8 * i));
        at += 12 + k;
    }
}

static void test_fuzz(int rounds) {
    static const uint8_t EDGE[] = {0, 1, 2, 3, 4, 7, 8, 15, 16, 0x1F, 0x7F, 0x80, 0xFE, 0xFF};
    int by_kind[3][MAX_SEEDS], nk[3] = {0};
    int cuts = 0, unfixed = 0;
    for (int i = 0; i < nseeds; i++) by_kind[seeds[i].kind][nk[seeds[i].kind]++] = i;
    check(nk[0] && nk[1] && nk[2], "seeds of every kind");
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < nk[k]; i += k == 0 ? 1 + nk[k] / 150 : 1) {
            int s = by_kind[k][i];
            if (seeds[s].n > 700) continue;
            int before = accepted[k];
            for (size_t n = 0; n < seeds[s].n; n++, cuts++) feed(seeds[s].d, n, k);
            if (k < 2) check(accepted[k] == before, "truncated image rejected");
        }
    printf("truncation: %d prefixes, no truncated image accepted\n", cuts);
    memset(accepted, 0, sizeof accepted);
    memset(tried, 0, sizeof tried);
    double t = now_ms();
    for (int r = 0; r < rounds; r++) {
        int k = r % 4 == 3 ? 2 : r % 4 == 2 ? 1 : 0, s = by_kind[k][rnd() % (unsigned)nk[k]];
        size_t n = seeds[s].n;
        uint8_t *d = exact(seeds[s].d, n);
        for (int m = 1 + (int)(rnd() % 4); m; m--) {
            size_t at = rnd() % (rnd() % 3 ? n : n < 64 ? n : 64);
            switch (rnd() % 4) {
            case 0: d[at] ^= (uint8_t)(1u << (rnd() & 7)); break;
            case 1: d[at] = (uint8_t)rnd(); break;
            case 2: d[at] = EDGE[rnd() % sizeof EDGE]; break;
            default: for (int i = 0; i < 4 && at + (size_t)i < n; i++) d[at + (size_t)i] = rnd() & 1 ? 0xFF : 0;
            }
        }
        if (rnd() % 16 == 0) n = rnd() % (n + 1);
        if (k == 0 && rnd() % 8) fix_crcs(d, n);  // mostly get past the checksums, into the decoder proper
        else unfixed += k == 0;
        feed(d, n, k);
        free(d);
    }
    printf("mutation: %d inputs in %.1f s: PNG %d (%d without CRC repair, %d accepted), BMP %d (%d accepted), WAV %d (%d accepted)\n",
           rounds, (now_ms() - t) / 1e3, tried[0], unfixed, accepted[0], tried[1], accepted[1], tried[2], accepted[2]);
}

int main(int argc, char **argv) {
    const char *py = argc > 1 ? argv[1] : "cactus/host_bench/.venv/bin/python", *bridge = argc > 2 ? argv[2] : "cactus/bridge";
    int rounds = argc > 3 ? atoi(argv[3]) : 400000;
    char dir[] = "/tmp/deck_media_XXXXXX", path[512], cmd[2048];
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    test_encoder(dir);
    snprintf(path, sizeof path, "%s/check.py", dir);
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); return 1; }
    for (size_t i = 0; i < sizeof PY / sizeof *PY; i++) fputs(PY[i], f);
    fclose(f);
    // Sanitizer runtimes must not leak into Python, hence env -u.
    snprintf(cmd, sizeof cmd, "env -u LD_PRELOAD '%s' '%s' '%s' '%s'", py, path, bridge, dir);
    check(system(cmd) == 0, "python cross-check");
    if (!fails) test_cases(dir);
    test_wav();
    test_gray();
    if (!fails) test_fuzz(rounds);
    for (int i = 0; i < nseeds; i++) free(seeds[i].d);
    if (fails) printf("kept %s for inspection\n", dir);
    else {
        snprintf(cmd, sizeof cmd, "rm -r '%s'", dir);
        if (system(cmd)) printf("could not remove %s\n", dir);
    }
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails != 0;
}
