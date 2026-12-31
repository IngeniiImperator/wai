// Host test for the NC-Deck UI: renders every screen to /tmp/ui_deck/*.png and checks behavior.
// Build and run from wiillama/:
//   cc -std=gnu11 -Wall -Wextra -g -O1 -fsanitize=address,undefined tools/ui_deck_test.c
//      wii/source/gfx.c wii/source/font_data.c -lm -o /tmp/ui_deck_test && /tmp/ui_deck_test
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// ui.c is included, not linked, so that allocation failures can be injected.
static int fail_alloc;
static void *t_realloc(void *p, size_t n) { return fail_alloc ? NULL : realloc(p, n); }
static void *t_malloc(size_t n) { return fail_alloc ? NULL : malloc(n); }
#define realloc t_realloc
#define malloc t_malloc
#include "../wii/source/ui.c"
#undef realloc
#undef malloc

#define OUT "/tmp/ui_deck"
static uint32_t canvas[GW * GH], shadow[GW * GH], before[GW * GH], backdrop[GW * GH];
static uint8_t sketch[GW * GH];
static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

// ---- PNG with stored deflate blocks
static uint32_t crc(uint32_t c, const uint8_t *b, size_t n) {
    c = ~c;
    while (n--) { c ^= *b++; for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
static void be(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void chunk(FILE *f, const char *type, const uint8_t *d, uint32_t n) {
    uint8_t h[8], e[4];
    be(h, n); memcpy(h + 4, type, 4);
    be(e, crc(crc(0, h + 4, 4), d, n));
    fwrite(h, 1, 8, f); fwrite(d, 1, n, f); fwrite(e, 1, 4, f);
}
static void png(const char *name) {
    static uint8_t raw[(GW * 3 + 1) * GH], z[sizeof raw + 256];
    uint8_t *q = raw;
    for (int y = 0; y < GH; y++) {
        *q++ = 0;
        for (int x = 0; x < GW; x++) { uint32_t c = canvas[y * GW + x]; *q++ = c >> 16; *q++ = c >> 8; *q++ = c; }
    }
    size_t o = 0; uint32_t a = 1, b = 0;
    z[o++] = 0x78; z[o++] = 1;
    for (size_t i = 0; i < sizeof raw;) {
        size_t n = sizeof raw - i > 65535 ? 65535 : sizeof raw - i;
        z[o++] = i + n == sizeof raw; z[o++] = n; z[o++] = n >> 8; z[o++] = ~n; z[o++] = ~n >> 8;
        memcpy(z + o, raw + i, n); o += n; i += n;
    }
    for (size_t i = 0; i < sizeof raw; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    be(z + o, b << 16 | a); o += 4;
    char path[256];
    snprintf(path, sizeof path, OUT "/%s.png", name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(2); }
    uint8_t ih[13] = {0, 0, 0, 0, 0, 0, 0, 0, 8, 2, 0, 0, 0};
    be(ih, GW); be(ih + 4, GH);
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    chunk(f, "IHDR", ih, 13); chunk(f, "IDAT", z, (uint32_t)o); chunk(f, "IEND", ih, 0);
    fclose(f);
}

// Copy only the dirty rectangles, as present() does. The result must equal the canvas. Returns dirty pixels.
static int present_px(const char *what) {
    int px = 0;
    for (int i = 0; i < gfx_ndirty; i++) {
        Rect r = gfx_dirty[i];
        px += (r.x1 - r.x0) * (r.y1 - r.y0);
        for (int y = r.y0; y < r.y1; y++)
            memcpy(shadow + y * GW + r.x0, canvas + y * GW + r.x0, (size_t)(r.x1 - r.x0) * 4);
    }
    gfx_ndirty = 0;
    CHECK(!memcmp(shadow, canvas, sizeof canvas), "%s: pixels changed outside the dirty rectangles", what);
    return px;
}
static void snap(const char *name) { present_px(name); png(name); }

// ---- hit rectangles against pixels: highlighting a target must change pixels in and right around its hit area
typedef struct { int x0, y0, x1, y1; } Box;
static Box hit_box(int id) {
    Box b = {GW, GH, 0, 0};
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++)
            if (ui_hit(x, y) == id) {
                if (x < b.x0) b.x0 = x;
                if (y < b.y0) b.y0 = y;
                if (x >= b.x1) b.x1 = x + 1;
                if (y >= b.y1) b.y1 = y + 1;
            }
    return b;
}
static void same(const char *what) {  // the canvas must equal the saved one
    for (int i = 0; i < GW * GH; i++)
        if (canvas[i] != before[i]) { CHECK(0, "%s, first at %d,%d", what, i % GW, i / GW); return; }
    checks++;
}
static void save(void) { memcpy(before, canvas, sizeof canvas); }
static void check_hit(const char *what, int id, int slack) {
    Box h = hit_box(id), d = {GW, GH, 0, 0};
    CHECK(h.x1 > h.x0, "%s: hit target %d not found", what, id);
    for (int y = 0; y < GH; y++)
        for (int x = 0; x < GW; x++)
            if (canvas[y * GW + x] != before[y * GW + x]) {
                if (x < d.x0) d.x0 = x;
                if (y < d.y0) d.y0 = y;
                if (x >= d.x1) d.x1 = x + 1;
                if (y >= d.y1) d.y1 = y + 1;
            }
    CHECK(abs(h.x0 - d.x0) <= slack && abs(h.y0 - d.y0) <= slack && abs(h.x1 - d.x1) <= slack && abs(h.y1 - d.y1) <= slack,
          "%s %d: hit %d,%d-%d,%d drawn %d,%d-%d,%d", what, id, h.x0, h.y0, h.x1, h.y1, d.x0, d.y0, d.x1, d.y1);
}

static UI mkui(void) {
    UI u = {0};
    u.temp = 0.4f; u.model_badge = "33M"; u.model_desc = "Llami  |  Minueza-32M (int8)  [1/3]"; u.n_models = 3;
    u.chat_mode = 1; u.has_chat = 1; u.hour = 19; u.min = 24; u.wday = 3; u.mon = 12; u.mday = 30; u.hover = H_NONE;
    return u;
}
static DeckHud mkhud(void) {
    DeckHud h = {9 * 1024 * 1024 + 300000, 31 * 1024 * 1024, 47, 60, "rtl8153", 12, 1, 1, 0, 0, "Mic ready"};
    return h;
}
static const char *ocr2000(void) {
    static char t[2001];
    static const char *w[] = {"Invoice", "total:", "$1,240.50", "due", "2026-12-31.", "Line", "items", "#4", "*", "tax", "8.25%\n",
                              "Shipping", "address", "unreadable", "antidisestablishmentarianism", "qty", "12", "(net", "30)\n\n"};
    int n = 0;
    for (int i = 0; n < 2000; i++) n += snprintf(t + n, sizeof t - (size_t)n, "%s ", w[(i * 7 + i / 5) % 19]);
    t[2000] = 0;
    return t;
}

// ---- home navigation
static void test_nav(void) {
    int mask[4] = {0};
    for (int cfg = 0; cfg < 4; cfg++) {
        UI u = mkui();
        u.chat_mode = cfg & 1; u.has_chat = cfg >> 1;
        int items[NTILES + 2], n = 0;
        for (int i = 0; i < NTILES; i++) if (i != TILE_CONT || cfg == 3) items[n++] = i;
        items[n++] = H_TEMP; items[n++] = H_MODEL;
        for (int from = 0; from < n; from++) {  // breadth-first search from every item
            int seen[H_MODEL + 1] = {0}, q[NTILES + 2], a = 0, b = 0;
            q[b++] = items[from]; seen[items[from]] = 1;
            while (a < b) {
                int s = q[a++], moved = 0;
                for (int d = 0; d < 4; d++) {
                    int t = ui_home_next(&u, s, d == 0 ? 1 : d == 1 ? -1 : 0, d == 2 ? 1 : d == 3 ? -1 : 0), ok = 0;
                    for (int k = 0; k < n; k++) ok |= items[k] == t;
                    CHECK(ok, "nav cfg %d: %d -> %d is not selectable", cfg, s, t);
                    if (!ok) continue;
                    if (t != s) moved++;
                    if (!seen[t]) { seen[t] = 1; q[b++] = t; }
                }
                CHECK(moved == 4, "nav cfg %d: %d has a dead direction", cfg, s);
            }
            CHECK(b == n, "nav cfg %d: from %d only %d of %d reachable", cfg, items[from], b, n);
            mask[cfg] += b == n;
        }
        for (int s = -5; s < 1100; s++)
            for (int d = 0; d < 9; d++) {
                int t = ui_home_next(&u, s, d % 3 - 1, d / 3 - 1), ok = 0;
                for (int k = 0; k < n; k++) ok |= items[k] == t;
                CHECK(ok || (d == 4 && t == s), "nav cfg %d: bad start %d gives %d", cfg, s, t);
            }
        ui_home(&u);
        for (int i = 0; i < NTILES; i++) {
            Box h = hit_box(i);
            CHECK((h.x1 > 0) == (i != TILE_CONT || cfg == 3), "cfg %d: tile %d hit state is wrong", cfg, i);
        }
    }
    printf("nav: starts that reach every item, per config: %d %d %d %d\n", mask[0], mask[1], mask[2], mask[3]);
    for (int s = 0; s < 7; s++) {
        int seen = 1 << s;
        for (int r = 0; r < 7; r++)
            for (int i = 0; i < 7; i++) if (seen >> i & 1)
                for (int d = 0; d < 4; d++) seen |= 1 << ui_tools_next(i, d == 0 ? 1 : d == 1 ? -1 : 0, d == 2 ? 1 : d == 3 ? -1 : 0);
        CHECK(seen == 127, "tools nav from %d: %x", s, seen);
    }
}

static void test_home(void) {
    UI u = mkui();
    DeckHud h = mkhud();
    // Unset RTC boot state (-1 hour/min/wday, 0 mon/mday) must render without negative-index reads.
    UI unset = u;
    unset.hour = -1; unset.min = -1; unset.wday = -1; unset.mon = 0; unset.mday = 0;
    ui_home(&unset); present_px("home_unset_clock");
    ui_home(&u); snap("home");
    for (int i = 0; i < NTILES; i++) {
        ui_home_set(&u, H_NONE, H_NONE); save();
        ui_home_set(&u, i, i); check_hit("home tile", i, 10);
        int px = present_px("home_set");
        CHECK(px < 90000, "home_set repaints %d px", px);
    }
    ui_home_set(&u, H_NONE, H_NONE); save(); ui_home_set(&u, H_TEMP, H_TEMP); check_hit("bubble", H_TEMP, 10);
    ui_home_set(&u, H_NONE, H_NONE); save(); ui_home_set(&u, H_MODEL, H_MODEL); check_hit("bubble", H_MODEL, 10);
    h.timer_left = 299;
    ui_home_set(&u, TILE_TOOLS, H_NONE); ui_hud_timer(&h); snap("home_tools_timer");
    h.timer_left = 0; h.timer_fired = 1;
    ui_home_set(&u, TILE_SKETCH, H_NONE); ui_hud_timer(&h); snap("home_sketch_alert");
    for (int i = 0; i < 24; i++) ui_hud_timer(&h);
    snap("home_alert_flash");
    h.timer_fired = 0; ui_hud_timer(&h);
    present_px("alert off");
    ui_home_set(&u, 0, H_NONE);
    save();
    ui_home(&u);
    same("home: partial updates differ from a full redraw");
    u = mkui();
    u.chat_mode = 0; u.has_chat = 0; u.sel = H_MODEL; u.model_badge = "stories260K";
    u.model_desc = "Llami  |  a-very-long-model-file-name-from-the-sd-card (int8)  [15/16]";
    h.timer_left = 86400;
    ui_hud_timer(&h); ui_home(&u); snap("home_story_worst");
    h.timer_left = 0; ui_hud_timer(&h);
}

static void test_tools(void) {
    UI u = mkui();
    DeckHud h = mkhud();
    ui_tools_begin(&u, &h); snap("tools_empty");
    for (int i = 0; i < 7; i++) {
        ui_tools_set(&u, i ? 0 : 1, H_NONE); save();
        ui_tools_set(&u, -1, H_TOOL0 + i); check_hit("tool card", H_TOOL0 + i, 4);
        present_px("tools hover");
        ui_tools_set(&u, i, H_TOOL0 + i);
        int px = present_px("tools_set");
        CHECK(px < 60000, "tools_set repaints %d px", px);
    }
    ui_tools_set(&u, 2, H_NONE); save(); ui_tools_set(&u, 2, H_BACK); check_hit("tools", H_BACK, 3);
    ui_tools_set(&u, 2, H_NONE); save(); ui_tools_set(&u, 2, H_ACTION); check_hit("tools", H_ACTION, 3);
    ui_tools_set(&u, 2, H_NONE);
    ui_tools_result("Calculator", "RULE", "12 * (7 + 3) ^ 2 = 1200"); snap("tools_calc");
    save(); ui_tools_status(&h);
    CHECK(gfx_ndirty == 0, "tools_status redraws without a change");
    ui_tools_set(&u, 1, H_NONE);
    ui_tools_result("Notes", "NEEDLE v1",
                    "# Shopping\n* milk \xE2\x80\x9C""2%\xE2\x80\x9D\n* caf\xC3\xA9 beans\n\n  - indented \xE2\x80\xA6\n9\n10\n11\n12\n13\n14\n15 last line");
    CHECK(strstr(tl_pane.text, "\"2%\"\n* cafe beans") != NULL, "UTF-8 folding: %s", tl_pane.text);
    snap("tools_notes");
    int px, moves = 0;
    while (ui_tools_scroll(1)) { moves++; px = present_px("tools_scroll"); CHECK(px < 120000, "tools_scroll repaints %d px", px); }
    CHECK(moves == tl_pane.lines - TR_ROWS, "tools scroll: %d moves for %d lines", moves, tl_pane.lines);
    DeckHud w = {0xFFFFFFFFu, 0xFFFFFFFFu, 2147483647, 2147483647, "a-very-long-adapter-name-usb-ethernet", 2147483647, 1, 0,
                 86399, 0, "Recording from a very long microphone name"};
    ui_tools_status(&w); ui_hud_timer(&w); ui_tools_set(&u, 3, H_NONE);
    ui_tools_result("A tool title that is far too long to fit inside the header of the result panel", "NEEDLE v1", ocr2000());
    ui_tools_scroll(7); snap("tools_worst");
    save();
    ui_tools_begin(&u, &w);
    same("tools: partial updates differ from a full redraw");
    ui_tools_scroll(2147483647); ui_tools_scroll(-2147483647);
    CHECK(tl_pane.off == 0, "tools scroll limits");
    DeckHud z = {0};
    z.temp_c = -1; z.rtt_ms = -1; z.timer_fired = 1;
    ui_tools_status(&z); ui_hud_timer(&z); ui_tools_result("", "", ""); snap("tools_offline_alert");
    fail_alloc = 1; ui_tools_result("Notes", "USER", "text"); fail_alloc = 0; present_px("tools oom");
    CHECK(tl_pane.oom && !tl_pane.lines, "tools out-of-memory state");
    z.timer_fired = 0; ui_hud_timer(&z);
}

static void test_chat(void) {
    UI u = mkui();
    DeckHud h = mkhud();
    ui_chat_clear(); ui_chat_begin(&u); ui_chat_mic(UI_MIC_IDLE, 0, 0); ui_chat_status(&u, "Ready", 0); snap("chat_empty_idle");
    ui_chat_add(0, "What is (12 * 7) + 3?");
    ui_chat_card("Calculator", "RULE", 0, "(12 * 7) + 3 = 87  #exact");
    CHECK(!strcmp(msgs[1].text, "(12 * 7) + 3 = 87  #exact"), "card text changed: %s", msgs[1].text);
    ui_chat_add(0, "Add milk to my shopping note");
    ui_chat_card("Notes", "NEEDLE v1", 1840, "# Shopping\n* bread\n* milk");
    ui_chat_add(1, ""); ui_chat_begin(&u); ui_chat_status(&u, "Writing...  11.4 tok/s", 0.31f); ui_chat_stream("Done, I **added** milk.");
    CHECK(!strcmp(msgs[4].text, "Done, I added milk."), "assistant text: %s", msgs[4].text);
    snap("chat_cards");
    ui_chat_set_hover(&u, H_NONE, 1); ui_chat_set_hover(&u, H_NONE, 0);  // settle the rain phase behind the buttons
    save(); ui_chat_set_hover(&u, H_BACK, 0); check_hit("chat", H_BACK, 3); ui_chat_set_hover(&u, H_NONE, 0);
    save(); ui_chat_set_hover(&u, H_ACTION, 0); check_hit("chat", H_ACTION, 3); ui_chat_set_hover(&u, H_NONE, 0);
    present_px("chat hover");
    ui_chat_mic(UI_MIC_REC, 72, 2.34f);
    int px = present_px("mic");
    CHECK(px < 20000, "mic repaints %d px", px);
    ui_chat_mic(UI_MIC_REC, 72, 2.34f);
    CHECK(gfx_ndirty == 0, "mic redraws without a change");
    h.timer_left = 3725; ui_hud_timer(&h); snap("chat_rec_timer");
    ui_chat_mic(UI_MIC_REC, 1000, 99.0f); present_px("mic max");
    ui_chat_status(&u, "Built-in skill  |  memory 100%", 1.0f);
    CHECK(gfx_ndirty == 0, "status paints over a recording");
    ui_chat_mic(UI_MIC_SEND, 0, 0); h.timer_left = 0; h.timer_fired = 1; ui_hud_timer(&h); snap("chat_send_alert");
    ui_chat_mic(UI_MIC_IDLE, 0, 0); h.timer_fired = 0; ui_hud_timer(&h); snap("chat_status_full");

    ui_chat_clear();
    ui_chat_card("Vision", "NEEDLE 3", 2147483647, ocr2000());
    ui_chat_begin(&u); ui_chat_status(&u, "Ready", 0);
    CHECK(chat_off > 0, "long card does not scroll");
    snap("chat_ocr_end");
    while (ui_chat_scroll(-3)) {}
    CHECK(chat_off == 0, "card top not reachable");
    snap("chat_ocr_top");
    ui_chat_clear();
    for (int i = 0; i < 48; i++) {
        char t[200];
        snprintf(t, sizeof t, "Message %d: how many moons does the planet Jupiter have, and which one is the largest of them?", i + 1);
        if (i % 4 == 3) ui_chat_card("System status", "USER", i * 7, "MEM1 9.3 MB free, MEM2 31.0 MB free");
        else ui_chat_add(i % 4, i % 4 == 2 ? "Llami forgot the oldest exchange" : t);
    }
    CHECK(ui_chat_count() == 48, "count %d", ui_chat_count());
    ui_chat_begin(&u); ui_chat_status(&u, "38.2 tok/s  |  forgot oldest", 0.93f);
    CHECK(chat_off == chat_total - chat_view(), "48 messages: not at the end");
    snap("chat_48");
    ui_chat_card("A tool title that is much too long for the card header line", "NEEDLE v1", 999999, "");
    CHECK(ui_chat_count() == 48 && chat_off == chat_total - chat_view(), "new card is not followed");
    snap("chat_48_card");
    // the layout cache must agree with a fresh layout
    int cached = content_height();
    for (int i = 0; i < nmsg; i++) msgs[i].laid = -1;
    CHECK(cached == content_height(), "layout cache is stale");

    fail_alloc = 1;
    ui_chat_add(0, "no memory"); ui_chat_card("Notes", "RULE", 3, "no memory"); ui_chat_add(2, "x"); ui_chat_begin(&u); ui_chat_stream("more");
    fail_alloc = 0;
    CHECK(msgs[nmsg - 1].len == 0, "failed allocation stored text");
    ui_chat_add(1, "");
    char piece[2] = "a";
    for (int i = 0; i < 127; i++) ui_chat_stream(piece);
    fail_alloc = 1; ui_chat_stream("bbbb"); fail_alloc = 0;
    CHECK(msgs[nmsg - 1].len == 127 && msgs[nmsg - 1].text[127] == 0, "growth failure loses text: %d", msgs[nmsg - 1].len);
    char *big = malloc(20001);
    for (int i = 0; i < 20000; i++) big[i] = i & 1 ? '\n' : 'x';
    big[20000] = 0;
    ui_chat_card("Notes", "USER", 1, big);
    ui_chat_status(&u, "Ready", 0); snap("chat_cut");
    free(big);
    ui_chat_clear();
    CHECK(ui_chat_count() == 0, "clear");
}

static void test_sketch(void) {
    UI u = mkui();
    ui_sketch_begin(&u, sketch); ui_sketch_clear(); snap("sketch_empty");
    // strokes against exact distance, on screen and in the buffer, including off-canvas ends and dots
    static const int cs[][5] = {{100, 100, 300, 160, 6}, {50, 300, 50, 300, 9}, {-40, 200, 90, 460, 12}, {600, 20, 700, -30, 5},
                                {320, 0, 320, 479, 3}, {0, 429, 639, 429, 2}, {10, 10, 11, 200, 0}, {639, 429, 0, 0, 1}};
    for (int k = 0; k < 8; k++) {
        const int *c = cs[k];
        memset(sketch, 0, sizeof sketch); ui_sketch_begin(&u, sketch); present_px("sketch begin");
        ui_sketch_stroke(c[0], c[1], c[2], c[3], 3, c[4]);
        int px = present_px("stroke"), box = (abs(c[2] - c[0]) + 2 * c[4] + 4) * (abs(c[3] - c[1]) + 2 * c[4] + 4), bad = 0;
        CHECK(px <= box, "stroke %d: dirty %d px, box %d", k, px, box);
        double dx = c[2] - c[0], dy = c[3] - c[1], l2 = dx * dx + dy * dy;
        for (int y = 0; y < GH; y++)
            for (int x = 0; x < GW; x++) {
                double t = l2 > 0 ? ((x - c[0]) * dx + (y - c[1]) * dy) / l2 : 0;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                double d = hypot(x - c[0] - t * dx, y - c[1] - t * dy) - (c[4] + 0.5);
                int on = sketch[y * GW + x] == 3;
                if (y >= SKETCH_H ? on : (d < -0.01 && !on) || (d > 0.01 && on)) bad++;
                if (y < SKETCH_H && on != (canvas[y * GW + x] == sk_rgb[3])) bad++;
            }
        CHECK(!bad, "stroke %d: %d wrong pixels", k, bad);
    }
    memset(sketch, 0, sizeof sketch); ui_sketch_begin(&u, sketch); save();
    ui_sketch_stroke(30, 30, 500, 400, 5, 8); ui_sketch_stroke(30, 30, 500, 400, 0, 9);
    same("erasing does not restore the grid");
    int used = 0;
    for (int i = 0; i < GW * GH; i++) used |= sketch[i];
    CHECK(!used, "erase leaves indexes");
    ui_sketch_stroke(-2147483647 - 1, 2147483647, 2147483647, -2147483647 - 1, 255, 2147483647);
    CHECK(!memchr(sketch + SKETCH_H * GW, 15, GW * (GH - SKETCH_H)), "stroke entered the toolbar");
    ui_sketch_clear();
    int lx = 60, ly = 215;
    for (int x = 60; x < 580; x += 6) { int y = 215 - (int)(130 * sinf((x - 60) * 0.024f)); ui_sketch_stroke(lx, ly, x, y, 1, 3); lx = x; ly = y; }
    for (int c = 1; c < 16; c++) ui_sketch_stroke(40 * c, 395, 40 * c, 395, c, 12);
    ui_sketch_stroke(2, 2, 637, 2, 4, 1); ui_sketch_stroke(2, 427, 637, 427, 4, 1);
    present_px("drawing"); save();
    ui_sketch_status("Sending 24 KB to the bridge now"); ui_sketch_set(&u, H_NONE, 1); ui_sketch_set(&u, H_ACTION, 1);
    snap("sketch_drawing");
    int ids[3] = {H_ACTION, H_CLEAR, H_BACK};
    for (int i = 0; i < 3; i++) { ui_sketch_set(&u, H_NONE, 0); save(); ui_sketch_set(&u, ids[i], 0); check_hit("sketch", ids[i], 2); }
    for (int x = 0; x < GW; x += 7) CHECK(ui_hit(x, SKETCH_H - 1) == H_NONE, "hit inside the drawing area");
    uint8_t rgb[48];
    CHECK(ui_sketch_palette(rgb) == 16 && rgb[0] < 16 && rgb[1] < 16 && rgb[2] < 16, "palette");
    ui_sketch_begin(&u, NULL); ui_sketch_stroke(0, 0, 50, 50, 1, 2); ui_sketch_clear(); present_px("null canvas");
}

static void test_vision(void) {
    UI u = mkui();
    DeckHud h = mkhud();
    ui_vision_begin(&u, NULL, 0, 0); snap("vision_empty");
    CHECK(ui_hit(100, 100) == H_NONE, "empty list has hits");
    static char lng[256];
    for (int i = 0; i < 251; i++) lng[i] = "holiday-photo_"[i % 14];
    strcpy(lng + 251, ".png");
    const char *nm[48];
    static char b[48][32];
    for (int i = 0; i < 48; i++) { snprintf(b[i], sizeof b[i], "scan_%03d.%s", i, i % 3 ? "png" : "bmp"); nm[i] = b[i]; }
    nm[2] = lng; nm[3] = "Screenshot from 2026-12-30 11-59-08.png"; nm[4] = "r\xC3\xA9sum\xC3\xA9.png"; nm[5] = "a";
    static uint32_t prev[VIS_PREV_W * VIS_PREV_H];
    for (int y = 0; y < VIS_PREV_H; y++)
        for (int x = 0; x < VIS_PREV_W; x++)
            prev[y * VIS_PREV_W + x] = 0xAA000000u | (uint32_t)(x * 255 / VIS_PREV_W) << 16 | (uint32_t)(y * 255 / VIS_PREV_H) << 8 | (((x ^ y) & 32) ? 160 : 40);
    ui_vision_begin(&u, nm, 48, 2); present_px("vision begin");
    for (int i = 0; i < VL_ROWS; i++) {
        ui_vision_set(&u, i ? 0 : 1, H_NONE); save();
        ui_vision_set(&u, -1, H_FILE0 + i); check_hit("file row", H_FILE0 + i, 2);
    }
    int ids[4] = {H_ACTION, H_OCR, H_SCENE, H_BACK};
    for (int i = 0; i < 4; i++) { ui_vision_set(&u, 2, H_NONE); save(); ui_vision_set(&u, 2, ids[i]); check_hit("vision", ids[i], 3); }
    ui_vision_set(&u, 2, H_OCR); ui_vision_preview(prev, NULL); ui_vision_result(ocr2000()); snap("vision_ocr");
    int n = 0;
    while (ui_vision_scroll(1)) n++;
    CHECK(n == vis_pane.lines - VR_ROWS, "vision scroll %d of %d", n, vis_pane.lines);
    for (int i = 0; i < 48; i++) {
        ui_vision_set(&u, i, H_NONE);
        int px = present_px("vision_set");
        CHECK(px < 100000, "vision_set repaints %d px", px);
        int y = VL_Y + 3 + (i - vis_top) * VL_RH + 5;
        CHECK(ui_hit(VL_X + 20, y) == H_FILE0 + i && canvas[y * GW + VL_X + 5] == CP_YELLOW, "row %d not shown as selected", i);
    }
    h.timer_left = 4210; ui_hud_timer(&h);
    ui_vision_preview(NULL, "PNG is interlaced: not supported by the preview decoder");
    ui_vision_result("person, bicycle, traffic light, potted plant"); snap("vision_error_timer");
    save();
    ui_vision_set(&u, 0, H_NONE); ui_vision_set(&u, 47, H_NONE);
    same("vision: scrolling away and back changes pixels");
    h.timer_left = 0; ui_hud_timer(&h);
}

static void test_old(void) {  // screens that existed before still work, with and without the backdrop
    UI u = mkui();
    ui_loading("Loading model...", "sd:/apps/wiillama/a-very-long-model-file-name-that-never-ends-int8.bin  |  34.4 MB", 0.62f); snap("loading");
    ui_input_begin(&u, "Message Llami", "What would you like to ask?", "Ask Llami anything...", "Send");
    ui_input_field(&u, "What is 12 * 7?", 160, 1, 0); snap("input");
    for (int i = 0; i < NK; i++) {
        ui_osk_set(-1, 0, 0); save(); ui_osk_set(i, 0, 0); check_hit("key", H_KEY + i, 2);
    }
    ui_story_begin(&u, 0, "Once upon a time"); ui_story_emit("Once upon a time there was a tiny robot. "); ui_story_flush();
    ui_story_status(&u, 40, 256, 22.4f, 0); snap("story");
    ui_set_backdrop(NULL); ui_init(canvas); ui_home(&u); gfx_mark_all(); snap("home_no_backdrop");
    ui_set_backdrop(backdrop); ui_init(canvas);
}

int main(void) {
    mkdir(OUT, 0755);
    ui_set_backdrop(backdrop);
    ui_init(canvas);
    test_old();
    test_nav();
    gfx_mark_all(); present_px("sync");
    test_home();
    test_tools();
    {
        UI u = mkui();
        const char *s0 = "Source sd:. SD ready (14820 MiB free, golden yes).\nUSB ready (29400 MiB free, golden no). Saving to SD and USB.";
        const char *s_long = "Archived to sd:/wai/nand-archive/2026-12-31-4.3U | usb:/wai/nand-archive/2026-12-31-4.3U\n"
                             "SHA-256 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        ui_nand_begin(&u, 3, 2, s0);
        snap("nand_both");
        save(); ui_nand_set(&u, 3, 2, H_NAND_SD, s0); check_hit("nand sd", H_NAND_SD, 4); present_px("nand sd");
        ui_nand_set(&u, 3, 2, H_NONE, s0); present_px("nand none");
        save(); ui_nand_set(&u, 3, 2, H_NAND_USB, s0); check_hit("nand usb", H_NAND_USB, 4); present_px("nand usb");
        ui_nand_set(&u, 3, 2, H_NONE, s0); present_px("nand none2");
        save(); ui_nand_set(&u, 3, 2, H_BACK, s0); check_hit("nand back", H_BACK, 3); present_px("nand back");
        ui_nand_set(&u, 3, 2, H_NONE, s0); present_px("nand none3");
        save(); ui_nand_set(&u, 3, 2, H_ACTION, s0); check_hit("nand action", H_ACTION, 3); present_px("nand action");
        ui_nand_set(&u, 1, 0, H_NONE, s_long);
        snap("nand_archived");
        save();
        ui_nand_begin(&u, 1, 0, s_long);
        same("nand: partial updates differ from a full redraw");
        present_px("nand full");
        CHECK(ui_nand_next(0, 1, 0) == 1 && ui_nand_next(2, 1, 0) == 0, "nand dx wraps");
        CHECK(ui_nand_next(0, 0, 1) == 2 && ui_nand_next(2, 0, -1) == 0, "nand dy toggles row");
    }
    test_chat();
    test_sketch();
    test_vision();
    ui_tools_result("", "", ""); ui_vision_result("");
    free(tl_pane.text); free(vis_pane.text);
    printf("%d checks, %d failed. Images in " OUT "\n", checks, fails);
    return fails != 0;
}
