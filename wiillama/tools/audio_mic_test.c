// Host tests for the pure half of wii/source/audio_mic.c: UAC1 descriptor parsing and rate conversion.
//
//   gcc -std=gnu99 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all
//       -o /tmp/audio_mic_test wiillama/tools/audio_mic_test.c -lm && /tmp/audio_mic_test
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#include "../wii/source/audio_mic.c"
#include <stdio.h>
#include <stdlib.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// ---------------------------------------------------------------- descriptor builder
typedef struct { uint8_t b[4096]; size_t n; } Buf;
static void put(Buf *o, const uint8_t *p, size_t n) { memcpy(o->b + o->n, p, n); o->n += n; }
#define PUT(o, ...) do { const uint8_t t_[] = {__VA_ARGS__}; put(o, t_, sizeof t_); } while (0)
#define LE24(v) (uint8_t)(v), (uint8_t)((v) >> 8), (uint8_t)((v) >> 16)

static void begin(Buf *o) { o->n = 0; PUT(o, 9, 2, 0, 0, 3, 1, 0, 0x80, 50); }
static void finish(Buf *o) { o->b[2] = (uint8_t)o->n; o->b[3] = (uint8_t)(o->n >> 8); }
static void iface(Buf *o, int num, int alt, int eps, int cls, int sub, int proto) {
    PUT(o, 9, 4, (uint8_t)num, (uint8_t)alt, (uint8_t)eps, (uint8_t)cls, (uint8_t)sub, (uint8_t)proto, 0);
}
// One AudioStreaming alternate setting: PCM16, nr discrete rates (nr = 0: rates[0]..rates[1] continuous).
static void as_alt(Buf *o, int num, int alt, int ch, const uint32_t *rates, int nr, int ep, int attr, int mp) {
    iface(o, num, alt, 1, 1, 2, 0);
    PUT(o, 7, 0x24, 1, 2, 1, 1, 0);
    int k = nr ? nr : 2;
    PUT(o, (uint8_t)(8 + 3 * k), 0x24, 2, 1, (uint8_t)ch, 2, 16, (uint8_t)nr);
    for (int i = 0; i < k; i++) PUT(o, LE24(rates[i]));
    PUT(o, 9, 5, (uint8_t)ep, (uint8_t)attr, (uint8_t)mp, (uint8_t)(mp >> 8), 1, 0, 0);
    PUT(o, 7, 0x25, 1, 1, 0, 0, 0);
}
// Parse from an exact-size heap copy, so ASan sees any read past the end.
static int parse(const uint8_t *b, size_t n, int want, UacFormat *f) {
    uint8_t *c = malloc(n ? n : 1);
    memcpy(c, b, n);
    memset(f, 0, sizeof *f);
    int r = uac_find_mic(c, n, want, f);
    free(c);
    return r;
}

static const uint32_t R48[] = {48000}, R44_48[] = {44100, 48000}, RALL[] = {8000, 11025, 16000, 48000},
                      RANGE[] = {8000, 96000}, RHIGH[] = {44100, 96000}, RODD[] = {12345, 96000};

// A headset: AudioControl, a stereo speaker (OUT), a mono microphone with two alternates, and a HID volume knob.
static void headset(Buf *o) {
    begin(o);
    iface(o, 0, 0, 0, 1, 1, 0);
    PUT(o, 10, 0x24, 1, 0, 1, 40, 0, 2, 1, 2);
    iface(o, 1, 0, 0, 1, 2, 0);
    as_alt(o, 1, 1, 2, R48, 1, 0x01, 0x09, 192);
    iface(o, 2, 0, 0, 1, 2, 0);
    as_alt(o, 2, 1, 1, R44_48, 2, 0x82, 0x05, 100);
    as_alt(o, 2, 2, 1, RALL, 4, 0x82, 0x05, 100);
    iface(o, 3, 0, 1, 3, 0, 0);
    PUT(o, 9, 0x21, 0x10, 1, 0, 1, 0x22, 40, 0);
    PUT(o, 7, 5, 0x87, 3, 4, 0, 10);
    finish(o);
}

static void test_valid(void) {
    Buf o;
    UacFormat f;
    headset(&o);
    CHECK(parse(o.b, o.n, -1, &f) == 1);
    CHECK(f.iface == 2 && f.alt == 2 && f.ep == 0x82 && f.rate == 16000 && f.channels == 1);
    CHECK(f.max_packet == 100 && f.freq_ctrl == 1 && !f.fixed_rate);
    CHECK(parse(o.b, o.n, 2, &f) == 1);
    CHECK(parse(o.b, o.n, 1, &f) == 0);  // speaker interface
    CHECK(parse(o.b, o.n, 3, &f) == 0);  // HID interface

    begin(&o);  // stereo and mono at the same rate: mono wins; 48 kHz beats 44.1 kHz
    as_alt(&o, 1, 1, 2, R44_48, 2, 0x81, 5, 200);
    as_alt(&o, 1, 2, 1, R44_48, 2, 0x81, 5, 100);
    finish(&o);
    CHECK(parse(o.b, o.n, 1, &f) == 1 && f.alt == 2 && f.rate == 48000 && f.channels == 1);

    begin(&o);
    as_alt(&o, 1, 1, 2, R48, 1, 0x84, 0x0d, 196);
    finish(&o);
    CHECK(parse(o.b, o.n, 1, &f) == 1 && f.channels == 2 && f.rate == 48000 && f.fixed_rate);

    begin(&o);
    as_alt(&o, 1, 1, 1, RANGE, 0, 0x81, 5, 200);
    finish(&o);
    CHECK(parse(o.b, o.n, 1, &f) == 1 && f.rate == 16000 && !f.fixed_rate);
    begin(&o);
    as_alt(&o, 1, 1, 1, RHIGH, 0, 0x81, 5, 200);
    finish(&o);
    CHECK(parse(o.b, o.n, 1, &f) == 1 && f.rate == 48000);
}

static void one(Buf *o) { begin(o); as_alt(o, 1, 1, 1, R48, 1, 0x81, 5, 100); finish(o); }

static void test_rejects(void) {
    Buf o;
    UacFormat f;
    // offsets inside one(): interface at 9, AS_GENERAL at 18, FORMAT_TYPE at 25, endpoint at 36
    const struct { int at; uint8_t v; } bad[] = {
        {12, 0},      // alternate setting 0
        {14, 3},      // HID class
        {14, 0xff},   // vendor class (the Ethernet adapter)
        {15, 1},      // AudioControl
        {16, 0x20},   // Audio Class 2
        {23, 3},      // IEEE float format tag
        {24, 0x10},   // format tag high byte (MPEG)
        {28, 2},      // format type II
        {29, 0},      // no channels
        {29, 6},      // six channels
        {30, 3},      // 24-bit samples
        {31, 8},      // 8-bit samples
        {38, 0x01},   // OUT endpoint
        {39, 0x02},   // bulk
        {39, 0x11},   // feedback endpoint
        {40, 0},      // zero packet size
        {40, 5},      // packets far too small for the rate
        {40, 16},     // 16 B < 96 B/ms at 48 kHz mono (catches 8x bit/byte scaling bugs)
        {40, 95},     // 1 byte below the 96 B/ms floor at 48 kHz mono
        {41, 0x08},   // high-bandwidth endpoint
    };
    one(&o);
    CHECK(o.b[9 + 1] == 4 && o.b[18 + 1] == 0x24 && o.b[25 + 2] == 2 && o.b[36 + 1] == 5);
    CHECK(parse(o.b, o.n, 1, &f) == 1);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        one(&o);
        o.b[bad[i].at] = bad[i].v;
        int r = parse(o.b, o.n, 1, &f);
        if (r) printf("offset %d = %02x accepted\n", bad[i].at, bad[i].v);
        CHECK(r == 0);
    }
    begin(&o);
    as_alt(&o, 1, 1, 1, RODD, 2, 0x81, 5, 200);
    finish(&o);
    CHECK(parse(o.b, o.n, 1, &f) == 0);  // no rate we can convert
}

static void test_hostile(void) {
    Buf o;
    UacFormat f;
    CHECK(parse((const uint8_t *)"", 0, -1, &f) == 0);

    headset(&o);
    for (size_t n = 0; n < o.n; n++) {  // every truncation; a result must come from complete descriptors only
        int r = parse(o.b, n, -1, &f);
        CHECK(!r || (f.ep == 0x82 && f.channels == 1 && f.max_packet == 100));
    }
    for (size_t i = 0; i < o.n; i++) {  // every single-byte corruption
        for (int v = 0; v < 256; v++) {
            uint8_t old = o.b[i];
            o.b[i] = (uint8_t)v;
            if (parse(o.b, o.n, -1, &f)) CHECK((f.ep & 0x80) && f.channels >= 1 && f.channels <= 2 && f.max_packet);
            o.b[i] = old;
        }
    }
    one(&o);
    o.b[2] = 0xff, o.b[3] = 0xff;  // wTotalLength larger than the data
    CHECK(parse(o.b, o.n, 1, &f) == 1);
    o.b[2] = 20, o.b[3] = 0;       // and shorter
    CHECK(parse(o.b, o.n, 1, &f) == 0);
    one(&o);
    o.b[25 + 7] = 255;             // claims 255 rates in an 11-byte descriptor
    CHECK(parse(o.b, o.n, 1, &f) == 0);
    one(&o);
    o.b[25 + 7] = 0;               // continuous, but too short for min and max
    CHECK(parse(o.b, o.n, 1, &f) == 0);
    one(&o);
    o.b[18] = 0;                   // bLength 0 must not loop forever
    CHECK(parse(o.b, o.n, 1, &f) == 0);

    srand(1);
    for (int t = 0; t < 200000; t++) {
        uint8_t r[96];
        size_t n = (size_t)rand() % sizeof r;
        for (size_t i = 0; i < n; i++) r[i] = (uint8_t)(rand() % 3 ? rand() % 12 : rand());
        parse(r, n, -1, &f);
    }
}

// ---------------------------------------------------------------- converter
static int16_t outb[200000];

// Convert a sine (amplitude 16000) in uneven chunks. Returns output samples.
static size_t run_sine(uint32_t rate, int ch, double hz, double secs, int right_sign) {
    static Resampler r;
    size_t frames = (size_t)(rate * secs), fb = 2u * (size_t)ch, n = 0, pos = 0, len = frames * fb;
    uint8_t *in = malloc(len);
    for (size_t i = 0; i < frames; i++) {
        int v = (int)lrint(16000 * sin(2 * 3.14159265358979 * hz * (double)i / rate));
        for (int c = 0; c < ch; c++) {
            int s = c ? v * right_sign : v;
            in[i * fb + 2 * (size_t)c] = (uint8_t)s;
            in[i * fb + 2 * (size_t)c + 1] = (uint8_t)((unsigned)s >> 8);
        }
    }
    rs_init(&r, rate, ch);
    for (size_t step = 1; pos < len; step = step * 7 % 191 + 1) {
        size_t b = step * fb, used = 0;
        if (b > len - pos) b = len - pos;
        n += rs_run(&r, in + pos, b, outb + n, sizeof outb / 2 - n, &used);
        CHECK(used == b);
        pos += b;
    }
    free(in);
    return n;
}

// Amplitude at hz, and the RMS of everything else, over the settled part of the output.
static double tone(size_t n, double hz, double *rest) {
    double s = 0, c = 0, e = 0;
    size_t a = 400, m = (n - 800) / 1600 * 1600;  // whole 0.1 s blocks
    for (size_t i = 0; i < m; i++) {
        double w = 2 * 3.14159265358979 * hz * (double)i / MIC_RATE, v = outb[a + i];
        s += v * sin(w);
        c += v * cos(w);
        e += v * v;
    }
    s *= 2.0 / (double)m;
    c *= 2.0 / (double)m;
    *rest = sqrt(fabs(e / (double)m - (s * s + c * c) / 2));
    return sqrt(s * s + c * c);
}

static void test_convert(void) {
    for (int i = 0; i < UAC_NRATES; i++) {
        for (int ch = 1; ch <= 2; ch++) {
            double rest, a;
            size_t n = run_sine(uac_rates[i], ch, 1000, 1.0, 1);
            a = tone(n, 1000, &rest);
            printf("  %5u Hz %d ch: %u samples, 1 kHz gain %.4f, residue %.1f dB\n", (unsigned)uac_rates[i], ch,
                   (unsigned)n, a / 16000, 20 * log10(rest / (a / sqrt(2)) + 1e-12));
            CHECK(n >= 15999 && n <= 16002);
            CHECK(a > 15800 && a < 16200);
            CHECK(rest < 16000 * 0.002);
        }
    }
    double rest, a;
    size_t n = run_sine(48000, 1, 10000, 1.0, 1);  // would alias to 6 kHz
    a = tone(n, 6000, &rest);
    printf("  48 kHz: 10 kHz input leaks %.1f dB into 6 kHz\n", 20 * log10(a / 16000 + 1e-12));
    CHECK(a < 16000 * 0.003);
    n = run_sine(48000, 2, 1000, 0.5, -1);  // opposite channels cancel in the mono mix
    tone(n, 1000, &rest);
    CHECK(tone(n, 1000, &rest) < 2);

    // full-scale square wave: saturates, never wraps
    static Resampler r;
    static uint8_t sq[48000 * 2];
    for (int i = 0; i < 48000; i++) {
        int v = i / 60 % 2 ? 32767 : -32768;
        sq[2 * i] = (uint8_t)v;
        sq[2 * i + 1] = (uint8_t)((unsigned)v >> 8);
    }
    size_t used;
    rs_init(&r, 48000, 1);
    n = rs_run(&r, sq, sizeof sq, outb, sizeof outb / 2, &used);
    int wraps = 0;
    for (size_t i = 1; i < n; i++) wraps += abs(outb[i] - outb[i - 1]) > 60000;
    CHECK(wraps == 0);

    // a small output buffer stops cleanly and resumes with the identical stream
    static int16_t part[200000];
    for (int i = 0; i < UAC_NRATES; i++) {
        rs_init(&r, uac_rates[i], 1);
        size_t full = rs_run(&r, sq, sizeof sq, outb, sizeof outb / 2, &used), got = 0, pos = 0;
        rs_init(&r, uac_rates[i], 1);
        while (pos < sizeof sq) {
            size_t k = rs_run(&r, sq + pos, sizeof sq - pos, part + got, 5, &used);
            CHECK(k <= 5);
            if (!used) break;
            got += k;
            pos += used;
        }
        CHECK(pos == sizeof sq && got == full && !memcmp(part, outb, full * 2));
    }
    // odd trailing bytes are left alone
    rs_init(&r, 48000, 2);
    CHECK(rs_run(&r, sq, 3, outb, 10, &used) == 0 && used == 0);
}

int main(void) {
    test_valid();
    test_rejects();
    test_hostile();
    test_convert();
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails != 0;
}
