#include "ui.h"
#include "gfx.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const ui_story_prompts[NPROMPTS] = {
    "Once upon a time", "", "The little robot", "Lily wanted a puppy",
    "One day, a dragon", "Tom and his mom went to the park", "The magic box", "Ben found a shiny rock",
};
const char *const ui_chat_prompts[NPROMPTS] = {
    "Hi Llami! Who are you?", "Tell me a fun fact", "How do computers work?", "Write a short poem about the sea",
    "Give me tips to sleep better", "What should I cook for dinner?", "Explain gravity simply", "How can I learn to code?",
};
const char *const *ui_prompts = ui_story_prompts;
static int g_chat_mode, g_has_chat;

// Terminator Cyberdeck palette (from terminator-cyberdeck-kit)
#define CP_VOID      0x07080F
#define CP_BG_TOP    0x0B0F22
#define CP_BG_BOT    0x06070E
#define CP_PANEL     0x0C0F1C
#define CP_PANEL_HI  0x13192E
#define CP_PANEL_DK  0x080A14
#define CP_BORDER    0x1B2238
#define CP_YELLOW    0xFCEE0A
#define CP_YELLOW2   0xF2E900
#define CP_CYAN      0x00F0FF
#define CP_CYAN_DIM  0x04707B
#define CP_RED       0xFF003C
#define CP_GREEN     0x00FF9F
#define CP_VIOLET    0xD977FF
#define CP_AMBER     0xFFB000
#define CP_COBALT    0x009DFF
#define CP_CORAL     0xFF4D6D
#define CP_FG        0xE8F1F5
#define CP_SILVER    0xD5E1EA
#define CP_MUTED     0x7A88A8

// Matrix Construct palette (for raw inference screens: SCR_STORY and SCR_CHAT)
#define MX_VOID      0x010502
#define MX_PANEL     0x020804
#define MX_HEADER    0x041508
#define MX_HEAD      0xDCFFE4
#define MX_BRIGHT    0x00FF41
#define MX_MID       0x00B82E
#define MX_DIM       0x005C18
#define MX_DARK      0x002209

static const uint32_t tile_accent[NPROMPTS + 1] = {
    CP_CYAN, CP_YELLOW, CP_GREEN, CP_RED, CP_VIOLET, CP_AMBER, CP_COBALT, CP_CORAL, CP_CYAN
};

enum { SCR_LOADING, SCR_HOME, SCR_STORY, SCR_INPUT, SCR_CHAT, SCR_TOOLS, SCR_SKETCH, SCR_VISION, SCR_NAND };
static int scr;

static int is_matrix_scr(void) { return scr == SCR_STORY || scr == SCR_CHAT || scr == SCR_SKETCH; }
static void hud_home(void);
static void set_header(const char *title, const char *info);

// ------------------------------------------------------------------ Cyberdeck vector HUD backdrop
static uint32_t *cyber_bg;  // GW * GH words owned by the caller, see ui_set_backdrop
static int cyber_bg_ready = 0;

void ui_set_backdrop(uint32_t *buf) {
    cyber_bg = buf;
    cyber_bg_ready = 0;
}

static void buf_blend(uint32_t *buf, int x, int y, uint32_t c, int a) {
    if ((unsigned)x >= GW || (unsigned)y >= GH || a <= 0) return;
    buf[y * GW + x] = a >= 255 ? c : mix(buf[y * GW + x], c, a);
}

static void buf_rect(uint32_t *buf, int x, int y, int w, int h, uint32_t c, int a) {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > GW ? GW : x + w, y1 = y + h > GH ? GH : y + h;
    for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++) buf_blend(buf, xx, yy, c, a);
}

static void buf_line(uint32_t *buf, float x0, float y0, float x1, float y1, uint32_t c, int a) {
    float dx = x1 - x0, dy = y1 - y0;
    float steps = fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy);
    int n = (int)ceilf(steps);
    if (n <= 0) { buf_blend(buf, (int)x0, (int)y0, c, a); return; }
    for (int i = 0; i <= n; i++) {
        float t = (float)i / n;
        buf_blend(buf, (int)(x0 + dx * t), (int)(y0 + dy * t), c, a);
    }
}

static void buf_glow(uint32_t *buf, float gx, float gy, float rad, uint32_t c, int max_a) {
    int x0 = (int)(gx - rad), x1 = (int)(gx + rad);
    int y0 = (int)(gy - rad), y1 = (int)(gy + rad);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > GW) x1 = GW;
    if (y1 > GH) y1 = GH;
    float inv = 1.0f / rad;
    for (int y = y0; y < y1; y++) {
        float dy = (y - gy) * inv;
        for (int x = x0; x < x1; x++) {
            float dx = (x - gx) * inv;
            float d2 = dx * dx + dy * dy;
            if (d2 < 1.0f) {
                float f = 1.0f - sqrtf(d2);
                buf_blend(buf, x, y, c, (int)(f * f * max_a));
            }
        }
    }
}

static float edge_fade(float x, float y) {
    float nx = (x - GW * 0.5f) / (GW * 0.5f);
    float ny = (y - GH * 0.5f) / (GH * 0.5f);
    float d = sqrtf(nx * nx + ny * ny);
    float t = (d - 0.44f) / (1.22f - 0.44f);
    return t < 0 ? 0 : (t > 1 ? 1 : t * t * (3 - 2 * t));
}

static uint32_t bg_row(int y) {
    uint32_t base = mix(CP_BG_TOP, CP_BG_BOT, y * 255 / (GH - 1));
    return (y & 1) ? mix(base, 0x000000, 42) : base;
}

static void build_cyber_bg(void) {
    if (cyber_bg_ready || !cyber_bg) return;
    cyber_bg_ready = 1;

    // 1. Night City obsidian gradient + subtle CRT scanlines
    for (int y = 0; y < GH; y++) {
        uint32_t base = bg_row(y);
        for (int x = 0; x < GW; x++) cyber_bg[y * GW + x] = base;
    }

    // 2. Corner atmospheric neon glows (v_edgerunners + cp_yellow_menu)
    buf_glow(cyber_bg, GW - 10, GH * 0.56f, 260, CP_GREEN, 38);
    buf_glow(cyber_bg, 0, 0, 230, CP_CYAN, 34);
    buf_glow(cyber_bg, 0, GH, 190, CP_RED, 28);
    buf_glow(cyber_bg, GW, 0, 200, CP_YELLOW, 26);

    // 3. Kiroshi hexagonal optical micro-mesh faded toward center
    const float hr = 18.0f, sx = 1.5f * hr, sy = 1.7320508f * hr;
    int col = 0;
    for (float cx = 0; cx < GW + hr; cx += sx, col++) {
        for (float cy = (col & 1) ? sy * 0.5f : 0.0f; cy < GH + hr; cy += sy) {
            float ef = edge_fade(cx, cy);
            if (ef <= 0.02f) continue;
            int a = (int)(ef * 62);
            for (int k = 0; k < 6; k++) {
                float a0 = k * 1.04719755f, a1 = (k + 1) * 1.04719755f;
                buf_line(cyber_bg, cx + hr * cosf(a0), cy + hr * sinf(a0),
                         cx + hr * cosf(a1), cy + hr * sinf(a1), CP_CYAN, a);
            }
        }
    }

    // 4. Sandevistan telemetry arc + radial degree ticks on right edge
    float acx = GW - 18.0f, acy = GH * 0.52f;
    static const int arc_r[3] = {132, 148, 164};
    static const int arc_a[3] = {95, 52, 28};
    for (int i = 0; i < 3; i++) {
        float r = (float)arc_r[i];
        for (int deg = 122; deg < 258; deg++) {
            float r0 = deg * 0.01745329f, r1 = (deg + 1) * 0.01745329f;
            uint32_t c = mix(CP_GREEN, CP_YELLOW, (deg - 122) * 255 / 136);
            buf_line(cyber_bg, acx + r * cosf(r0), acy + r * sinf(r0),
                     acx + r * cosf(r1), acy + r * sinf(r1), c, arc_a[i]);
        }
    }
    for (int deg = 126; deg <= 254; deg += 8) {
        float rad = deg * 0.01745329f;
        float r_in = 120.0f, r_out = (deg % 24 == 0) ? 130.0f : 126.0f;
        uint32_t c = mix(CP_GREEN, CP_YELLOW, (deg - 122) * 255 / 136);
        buf_line(cyber_bg, acx + r_in * cosf(rad), acy + r_in * sinf(rad),
                 acx + r_out * cosf(rad), acy + r_out * sinf(rad), c, 88);
    }

    // 5. Relic crimson/cyan glitch ticks along top & bottom margins
    unsigned s = 2077u;
    for (int i = 0; i < 14; i++) {
        s = s * 1664525u + 1013904223u;
        int top = (i & 1) == 0;
        int gx = 110 + (int)((s >> 8) % 410);
        int gy = top ? (5 + (int)((s >> 20) % 10)) : (GH - 14 + (int)((s >> 20) % 8));
        int gw = 16 + (int)((s >> 14) % 44);
        buf_rect(cyber_bg, gx, gy, gw, 2, CP_RED, 115);
        buf_rect(cyber_bg, gx + 5, gy + 2, (gw * 3) / 5, 2, CP_CYAN, 85);
    }

    // 6. Cyberpunk corner framing brackets + top-left yellow wedge
    const int ins = 6, armx = 46, army = 30;
    buf_rect(cyber_bg, ins, ins, armx, 2, CP_YELLOW, 220);
    buf_rect(cyber_bg, ins, ins, 2, army, CP_YELLOW, 220);
    buf_rect(cyber_bg, GW - ins - armx, ins, armx, 2, CP_YELLOW, 220);
    buf_rect(cyber_bg, GW - ins - 2, ins, 2, army, CP_YELLOW, 220);
    buf_rect(cyber_bg, ins, GH - ins - 2, armx, 2, CP_YELLOW, 220);
    buf_rect(cyber_bg, ins, GH - ins - army, 2, army, CP_YELLOW, 220);
    buf_rect(cyber_bg, GW - ins - armx, GH - ins - 2, armx, 2, CP_YELLOW, 220);
    buf_rect(cyber_bg, GW - ins - 2, GH - ins - army, 2, army, CP_YELLOW, 220);

    for (int d = 0; d < 12; d++)
        buf_rect(cyber_bg, ins + 3, ins + 3 + d, 12 - d, 1, CP_YELLOW, 235);

    const int i2 = 12, ax2 = 20, ay2 = 14;
    buf_rect(cyber_bg, i2, i2, ax2, 1, CP_CYAN, 150);
    buf_rect(cyber_bg, i2, i2, 1, ay2, CP_CYAN, 150);
    buf_rect(cyber_bg, GW - i2 - ax2, i2, ax2, 1, CP_CYAN, 150);
    buf_rect(cyber_bg, GW - i2 - 1, i2, 1, ay2, CP_CYAN, 150);
}

// ------------------------------------------------------------------ Cyberdeck bottom deck rail
static float edge_y[GW];

static float smooth(float a, float b, float x) {
    float t = (x - a) / (b - a);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return t * t * (3 - 2 * t);
}

static void set_edge(int stepped, float base) {
    for (int x = 0; x < GW; x++) {
        float fx = x + 0.5f;
        float bump = stepped ? smooth(156, 112, fx) + smooth(484, 528, fx) : 0;
        edge_y[x] = base - 30.0f * bump;
    }
}

static void paint_bg(int x0, int y0, int x1, int y1) {
    build_cyber_bg();
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > GW) x1 = GW;
    if (y1 > GH) y1 = GH;
    if (x0 >= x1 || y0 >= y1) return;

    for (int y = y0; y < y1; y++) {
        uint32_t *row = gfx_cv + y * GW;
        const uint32_t *bg = cyber_bg ? cyber_bg + y * GW : NULL;
        uint32_t plain = bg_row(y);  // without a backdrop buffer only the gradient is drawn
        if (scr == SCR_LOADING) {
            if (bg) memcpy(row + x0, bg + x0, (size_t)(x1 - x0) * 4);
            else for (int x = x0; x < x1; x++) row[x] = plain;
            continue;
        }
        uint32_t deck = mix(0x0D1224, 0x060811, (int)(smooth(360, GH, (float)y) * 255));
        if (y & 1) deck = mix(deck, 0x000000, 36);
        for (int x = x0; x < x1; x++) {
            float d = (y + 0.5f) - edge_y[x];
            uint32_t c = bg ? bg[x] : plain;
            if (d >= -3.0f && d < 0.0f) {
                c = mix(c, CP_CYAN, 95);
            } else if (d >= 0.0f && d < 2.2f) {
                c = CP_YELLOW;
            } else if (d >= 2.2f && d < 3.5f) {
                c = mix(deck, CP_RED, 120);
            } else if (d >= 3.5f) {
                c = deck;
            }
            row[x] = c;
        }
    }
    gfx_mark(x0, y0, x1 - x0, y1 - y0);
}

// ------------------------------------------------------------------ Matrix digital code rain engine
// 32 compact 5x7 glyphs (katakana-style geometric runes, hex digits, operators)
static const uint8_t matrix_glyphs[32][7] = {
    {0x1F,0x04,0x04,0x1F,0x04,0x04,0x1F}, {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F},
    {0x04,0x1F,0x04,0x0E,0x15,0x04,0x04}, {0x11,0x19,0x15,0x13,0x11,0x11,0x0E},
    {0x1F,0x10,0x1E,0x10,0x10,0x11,0x1F}, {0x0E,0x11,0x01,0x0E,0x10,0x11,0x1F},
    {0x1F,0x04,0x04,0x0E,0x04,0x0A,0x11}, {0x15,0x15,0x1F,0x04,0x1F,0x04,0x0E},
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
    {0x1F,0x01,0x02,0x04,0x04,0x04,0x04}, {0x1E,0x01,0x0E,0x01,0x01,0x11,0x0E},
    {0x12,0x12,0x12,0x1F,0x02,0x02,0x02}, {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
    {0x0E,0x10,0x1E,0x11,0x11,0x11,0x0E}, {0x1F,0x11,0x01,0x0E,0x01,0x11,0x0E},
    {0x04,0x0A,0x11,0x1F,0x11,0x11,0x11}, {0x1E,0x11,0x1E,0x11,0x11,0x11,0x1E},
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F},
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, {0x11,0x0A,0x04,0x04,0x0A,0x11,0x11},
    {0x04,0x04,0x1F,0x04,0x1F,0x04,0x04}, {0x02,0x04,0x08,0x1F,0x02,0x04,0x08},
    {0x1F,0x02,0x04,0x08,0x1F,0x00,0x1F}, {0x0A,0x1F,0x0A,0x0A,0x1F,0x0A,0x00},
    {0x04,0x0E,0x15,0x04,0x04,0x04,0x04}, {0x04,0x04,0x04,0x04,0x15,0x0E,0x04},
    {0x11,0x0A,0x1F,0x04,0x1F,0x0A,0x11}, {0x1F,0x11,0x11,0x1F,0x04,0x04,0x1F},
    {0x01,0x03,0x05,0x09,0x1F,0x01,0x01}, {0x1C,0x04,0x1F,0x05,0x05,0x09,0x11},
};

#define MCOLS (GW / 8)
#define MROWS (GH / 10)
static int m_tick = 0;

static void paint_matrix_region(int x0, int y0, int x1, int y1, int pane_only) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > GW) x1 = GW;
    if (y1 > GH) y1 = GH;
    if (x0 >= x1 || y0 >= y1) return;

    // 1. CRT phosphor scanline black fill
    for (int y = y0; y < y1; y++) {
        uint32_t bg = pane_only ? ((y & 1) ? 0x010502 : 0x020A04) : ((y & 1) ? 0x010402 : 0x020904);
        uint32_t *row = gfx_cv + y * GW;
        for (int x = x0; x < x1; x++) row[x] = bg;
    }

    // 2. Digital code rain columns (8x10 cells)
    int c0 = x0 / 8, c1 = (x1 + 7) / 8;
    int r0 = y0 / 10, r1 = (y1 + 9) / 10;
    for (int c = c0; c < c1; c++) {
        unsigned h = (unsigned)(c * 2654435761u + 1013904223u);
        int len = 9 + (int)((h >> 8) % 18);
        int spd = 1 + (int)((h >> 16) % 2);
        int period = MROWS + len + 6;
        int head = (int)(((h >> 20) + (unsigned)(m_tick * spd)) % (unsigned)period) - 4;
        for (int r = r0; r < r1; r++) {
            int dist = head - r;
            if (dist < 0) dist += period;
            if (dist < 0 || dist >= len) continue;

            int gx0 = c * 8 + 1, gy0 = r * 10 + 1;
            int in_pane = pane_only || (gx0 >= 20 && gx0 < 620 && gy0 >= 14 && gy0 < 398);
            uint32_t col;
            if (in_pane) {
                // Subtle ghost rain behind terminal text so foreground contrast stays > 14:1
                if (dist == 0) col = 0x0A2E14;
                else if (dist < 4) col = 0x06200D;
                else col = mix(0x05190A, 0x020904, dist * 255 / len);
            } else {
                if (dist == 0) col = MX_HEAD;
                else if (dist == 1) col = MX_BRIGHT;
                else if (dist < 5) col = MX_MID;
                else col = mix(MX_DIM, MX_DARK, (dist - 4) * 255 / (len - 3));
            }
            unsigned gh = h ^ (unsigned)(r * 374761393u + (m_tick / 3) * 668265263u);
            const uint8_t *gl = matrix_glyphs[(gh >> 11) & 31];
            for (int py = 0; py < 7; py++) {
                int yy = gy0 + py;
                if (yy < y0 || yy >= y1) continue;
                uint8_t bits = gl[py];
                for (int px = 0; px < 5; px++) {
                    if (!(bits & (0x10 >> px))) continue;
                    int xx = gx0 + px;
                    if (xx >= x0 && xx < x1) gfx_cv[yy * GW + xx] = col;
                }
            }
        }
    }
    gfx_mark(x0, y0, x1 - x0, y1 - y0);
}

static void matrix_step_gutters(void) {
    m_tick++;
    paint_matrix_region(0, 0, 19, 412, 0);
    paint_matrix_region(621, 0, GW, 412, 0);
    paint_matrix_region(0, 0, GW, 13, 0);
}

static void paint_matrix_bar_bg(int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > GW) x1 = GW;
    if (y1 > GH) y1 = GH;
    paint_matrix_region(x0, y0, x1, y1, 1);
    if (y0 <= 414 && y1 > 414) fill_rect(x0, 414, x1 - x0, 2, MX_BRIGHT);
    if (y0 <= 416 && y1 > 416) fill_rect(x0, 416, x1 - x0, 1, MX_DIM);
}

// ------------------------------------------------------------------ shared widgets
static int adv16(const Font *f, char c) {
    unsigned char ch = (unsigned char)c;
    return f->g[(ch < 32 || ch > 126 ? '?' : ch) - 32].adv16;
}

// Copy s to out, shortened with "..." so that it is at most maxw pixels wide. Returns the width.
static int fit_text(const Font *f, const char *s, int maxw, char *out, size_t cap) {
    if (!s) s = "";
    int w = 0, dots = 3 * adv16(f, '.'), keep = 0;
    int lim = maxw * 16;
    size_t i = 0;
    for (; s[i] && w <= lim && i + 1 < cap; i++) {
        if (w + dots <= lim && i + 4 < cap) keep = (int)i;
        w += adv16(f, s[i]);
    }
    if (!s[i] && w <= lim) memcpy(out, s, i + 1);
    else if (dots <= lim && cap > 4) { memcpy(out, s, (size_t)keep); strcpy(out + keep, "..."); }
    else out[0] = 0;
    return text_w(f, out);
}

// Same for file names: the middle is dropped, so the end and the extension stay visible.
static void fit_name(const Font *f, const char *s, int maxw, char *out, size_t cap) {
    size_t n = s ? strlen(s) : 0;
    const size_t tail = 9;
    if (n > tail + 4 && cap > tail + 8 && (n + 1 > cap || text_w(f, s) > maxw)) {
        const char *t = s + n - tail;
        int left = maxw - text_w(f, t);
        fit_text(f, s, left, out, cap - tail);
        if (out[0]) { strcat(out, t); return; }
    }
    fit_text(f, s, maxw, out, cap);
}

// Next wrapped line of t[pos..len): stores its length, returns the next position or -1 after the last line.
static int wrap_next(const Font *f, const char *t, int len, int pos, int maxw, int *n) {
    int last_sp = -1, w16 = 0, j = pos;
    while (j < len && t[j] != '\n') {
        w16 += adv16(f, t[j]);
        if ((w16 >> 4) > maxw && j > pos) break;
        if (t[j] == ' ') last_sp = j;
        j++;
    }
    if (j >= len) { *n = j - pos; return -1; }
    if (t[j] == '\n') { *n = j - pos; return j + 1; }
    int brk = last_sp > pos ? last_sp : j;
    *n = brk - pos;
    return brk + (t[brk] == ' ' ? 1 : 0);
}

// The fonts are ASCII only. Decode one UTF-8 character of *p into 0..3 ASCII characters (never longer than
// the input), so notes and OCR text keep their quotes, hyphens and accented letters readable.
static int ascii_next(const char **p, char out[3]) {
    const unsigned char *s = (const unsigned char *)*p;
    unsigned c = s[0];
    if (c < 0x80) {
        *p += 1;
        out[0] = c == '\t' ? ' ' : (char)c;
        return c == '\n' || c == '\t' || (c >= 32 && c < 127);
    }
    int n = c >= 0xF0 && c < 0xF5 ? 4 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xC2 && c < 0xE0 ? 2 : 1;
    unsigned cp = n == 4 ? c & 7 : n == 3 ? c & 15 : c & 31;
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) { n = 1; break; }
        cp = cp << 6 | (s[i] & 63);
    }
    *p += n;
    out[0] = '?';
    if (n == 1) return 1;
    if (cp >= 0xC0 && cp <= 0xFF) {
        out[0] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty"[cp - 0xC0];
        return 1;
    }
    if (cp == 0xA0 || cp == 0x202F) out[0] = ' ';
    else if ((cp >= 0x2010 && cp <= 0x2015) || cp == 0x2212) out[0] = '-';
    else if (cp == 0x2018 || cp == 0x2019) out[0] = '\'';
    else if (cp == 0x201C || cp == 0x201D) out[0] = '"';
    else if (cp == 0x2022 || cp == 0xB7) out[0] = '*';
    else if (cp == 0x2026) { out[0] = out[1] = out[2] = '.'; return 3; }
    else if (cp == 0xB0 || cp == 0xFEFF || cp == 0xFE0F || cp == 0x200B) return 0;
    return 1;
}

static int wrap(const Font *f, const char *s, int maxw, char out[][64], int maxlines) {
    int n = 0;
    char line[64] = "";
    while (*s && n < maxlines) {
        const char *e = s;
        while (*e && *e != ' ') e++;
        char cand[64];
        if (snprintf(cand, sizeof cand, "%s%s%.*s", line, line[0] ? " " : "", (int)(e - s), s) >= (int)sizeof cand)
            cand[sizeof cand - 1] = 0;
        if (line[0] && text_w(f, cand) > maxw) {
            strcpy(out[n++], line);
            snprintf(line, sizeof line, "%.*s", (int)(e - s), s);
        } else strcpy(line, cand);
        s = *e ? e + 1 : e;
    }
    if (line[0] && n < maxlines) strcpy(out[n++], line);
    return n;
}

static void text_glow(const Font *f, int x, int base, uint32_t fg, uint32_t glow_c, const char *s) {
    draw_text(f, x + 1, base + 1, 0x000000, 180, s);
    draw_text(f, x - 1, base, glow_c, 55, s);
    draw_text(f, x, base, fg, 255, s);
}

static void corner_ticks(int x, int y, int w, int h, int len, uint32_t c) {
    fill_rect(x, y, len, 2, c);
    fill_rect(x, y, 2, len, c);
    fill_rect(x + w - len, y, len, 2, c);
    fill_rect(x + w - 2, y, 2, len, c);
    fill_rect(x, y + h - 2, len, 2, c);
    fill_rect(x, y + h - len, 2, len, c);
    fill_rect(x + w - len, y + h - 2, len, 2, c);
    fill_rect(x + w - 2, y + h - len, 2, len, c);
}

// HUD button: Cyberdeck neon on non-inference screens, Matrix phosphor on raw inference screens
static void pill(float x, float y, float w, float h, const char *badge, const char *label, int primary, int hot) {
    if (is_matrix_scr()) {
        uint32_t bg0 = primary ? (hot ? MX_HEAD : MX_BRIGHT) : (hot ? 0x072610 : 0x031207);
        uint32_t bg1 = primary ? (hot ? MX_BRIGHT : MX_MID) : (hot ? 0x041709 : 0x020A04);
        uint32_t brd = hot ? MX_HEAD : (primary ? MX_BRIGHT : MX_MID);
        rrect(x, y, w, h, 4, bg0, bg1, 255, 255);
        rrect_stroke(x, y, w, h, 4, hot ? 2.5f : 1.5f, brd, 255);
        float bc = y + h * 0.5f;
        rrect(x + 7, y + 6, h - 12, h - 12, 3, primary ? 0x020A04 : 0x06240F, primary ? 0x010602 : 0x041709, 255, 255);
        rrect_stroke(x + 7, y + 6, h - 12, h - 12, 3, 1.0f, primary ? MX_BRIGHT : MX_MID, 255);
        draw_text_c(&font_btn, (int)(x + 7 + (h - 12) * 0.5f), (int)(bc + 5), MX_BRIGHT, badge);
        int lw = text_w(&font_btn, label);
        int lx = (int)(x + h + (w - h - 8 - lw) * 0.5f);
        draw_text(&font_btn, lx, (int)(bc + 5), primary ? 0x010802 : MX_BRIGHT, 255, label);
        return;
    }

    uint32_t bg0 = primary ? (hot ? 0xFFF45C : CP_YELLOW) : (hot ? CP_PANEL_HI : CP_PANEL);
    uint32_t bg1 = primary ? (hot ? CP_YELLOW : 0xD6C400) : (hot ? 0x0E1326 : CP_PANEL_DK);
    uint32_t brd = hot ? CP_CYAN : (primary ? CP_YELLOW : CP_RED);
    rshadow(x, y + 1, w, h, 5, 4, hot ? CP_CYAN : 0x000000, hot ? 95 : 120);
    rrect(x, y, w, h, 5, bg0, bg1, 255, 255);
    rrect_stroke(x, y, w, h, 5, hot ? 2.5f : 1.5f, brd, 255);
    // Top-left Cyberpunk wedge mark
    fill_rect((int)x + 2, (int)y + 2, 8, 2, primary ? CP_VOID : brd);
    fill_rect((int)x + 2, (int)y + 2, 2, 8, primary ? CP_VOID : brd);
    float bc = y + h * 0.5f;
    rrect(x + 8, y + 6, h - 12, h - 12, 4, primary ? CP_VOID : 0x180B14, primary ? 0x101424 : 0x10070C, 255, 255);
    rrect_stroke(x + 8, y + 6, h - 12, h - 12, 4, 1.2f, primary ? CP_VOID : CP_RED, 255);
    draw_text_c(&font_btn, (int)(x + 8 + (h - 12) * 0.5f), (int)(bc + 5), primary ? CP_YELLOW : CP_RED, badge);
    int lw = text_w(&font_btn, label);
    int lx = (int)(x + h + (w - h - 8 - lw) * 0.5f);
    draw_text(&font_btn, lx, (int)(bc + 5), primary ? CP_VOID : (hot ? CP_CYAN : CP_FG), 255, label);
}

// ------------------------------------------------------------------ cursors (Kiroshi Cyberdeck + Matrix Construct)
static uint32_t cursor_cyber[CURSOR_SIZE * CURSOR_SIZE];
static uint32_t cursor_matrix[CURSOR_SIZE * CURSOR_SIZE];
static int cursors_made = 0;

static void build_reticle_cursor(uint32_t *dst, uint32_t ring_c, uint32_t tick_c, uint32_t dot_c) {
    float c = CURSOR_SIZE * 0.5f;
    for (int j = 0; j < CURSOR_SIZE; j++) {
        for (int i = 0; i < CURSOR_SIZE; i++) {
            float dx = i + 0.5f - c, dy = j + 0.5f - c;
            float d = sqrtf(dx * dx + dy * dy);
            float adx = fabsf(dx), ady = fabsf(dy);
            float halo = (d < 15.5f) ? (1.0f - d / 15.5f) * 0.55f : 0.0f;
            float ring = fmaxf(0.0f, 1.0f - fabsf(d - 11.0f) * 0.85f);
            float tick = ((adx < 1.3f && ady >= 5.5f && ady <= 15.0f) ||
                          (ady < 1.3f && adx >= 5.5f && adx <= 15.0f)) ? 0.95f : 0.0f;
            float dot = fmaxf(0.0f, 1.0f - d / 3.2f);
            uint32_t col = 0x000000;
            float alpha = halo;
            if (ring > 0.05f) { col = ring_c; alpha = fmaxf(alpha, ring); }
            if (tick > 0.05f) { col = tick_c; alpha = fmaxf(alpha, tick); }
            if (dot > 0.05f) { col = dot_c; alpha = 1.0f; }
            int ai = (int)(fminf(alpha, 1.0f) * 255.0f);
            dst[j * CURSOR_SIZE + i] = ((uint32_t)ai << 24) | col;
        }
    }
}

const uint32_t *ui_cursor(void) {
    if (!cursors_made) {
        cursors_made = 1;
        build_reticle_cursor(cursor_cyber, CP_CYAN, CP_YELLOW, CP_RED);
        build_reticle_cursor(cursor_matrix, MX_BRIGHT, MX_MID, MX_HEAD);
    }
    return is_matrix_scr() ? cursor_matrix : cursor_cyber;
}

// ------------------------------------------------------------------ loading (Cyberdeck boot / model swap HUD)
void ui_init(uint32_t *canvas) {
    gfx_init(canvas);
    build_cyber_bg();
    ui_cursor();
}

void ui_loading(const char *title, const char *sub, float frac) {
    static int drawn = 0;
    const float cx = 110, cy = 158, cw = 420, ch = 166;
    if (scr != SCR_LOADING || !drawn) {
        scr = SCR_LOADING;
        drawn = 1;
        paint_bg(0, 0, GW, GH);
        draw_text_c(&font_small, GW / 2, 86, CP_CYAN, "NC-Deck v2.5 // NEURAL BREACH DECK // GEKKO-750CL");
        text_glow(&font_title, GW / 2 - text_w(&font_title, "WII // LLAMA") / 2, 118, CP_YELLOW, CP_RED, "WII // LLAMA");
        fill_rect(GW / 2 - 110, 128, 220, 2, CP_YELLOW);
        fill_rect(GW / 2 - 60, 132, 120, 1, CP_CYAN);

        rshadow(cx, cy + 2, cw, ch, 6, 10, 0x000000, 170);
        rrect(cx, cy, cw, ch, 6, CP_PANEL, CP_VOID, 255, 255);
        rrect_stroke(cx, cy, cw, ch, 6, 2.0f, CP_YELLOW, 255);
        for (int d = 0; d < 14; d++)
            fill_rect((int)cx + 2, (int)cy + 2 + d, 14 - d, 1, CP_YELLOW);
        fill_rect((int)(cx + cw - 96), (int)cy + 6, 84, 3, CP_RED);
        corner_ticks((int)cx + 6, (int)cy + 6, (int)cw - 12, (int)ch - 12, 12, CP_CYAN);
    }
    rrect(cx + 14, cy + 18, cw - 28, 72, 4, CP_PANEL, CP_PANEL_DK, 255, 255);
    char fit[128];
    fit_text(&font_big, title, (int)cw - 44, fit, sizeof fit);
    draw_text_c(&font_big, GW / 2, (int)cy + 46, CP_FG, fit);
    fit_name(&font_small, sub, (int)cw - 44, fit, sizeof fit);
    draw_text_c(&font_small, GW / 2, (int)cy + 72, CP_CYAN, fit);

    float tx = cx + 28, ty = cy + 108, tw = cw - 56, th = 22;
    rrect(tx, ty, tw, th, 4, 0x05070D, 0x090C18, 255, 255);
    rrect_stroke(tx, ty, tw, th, 4, 1.2f, CP_BORDER, 255);
    float cl = frac < 0 ? 0 : (frac > 1 ? 1 : frac);
    if (cl > 0) {
        float fw = cl * (tw - 6);
        if (fw > 4) {
            rrect(tx + 3, ty + 3, fw, th - 6, 2, CP_GREEN, CP_YELLOW, 255, 255);
            for (int sx = (int)tx + 15; sx < (int)(tx + 3 + fw - 4); sx += 14)
                fill_rect(sx, (int)ty + 3, 2, (int)th - 6, CP_VOID);
        }
    }
    char pct[32];
    snprintf(pct, sizeof pct, "SYNC %3d%%", (int)(cl * 100.0f + 0.5f));
    fill_rect(GW / 2 - 60, (int)cy + 136, 120, 18, CP_VOID);
    draw_text_c(&font_small, GW / 2, (int)cy + 150, cl > 0 ? CP_YELLOW : CP_MUTED, pct);
}

// ------------------------------------------------------------------ home (Cyberdeck channel shard grid)
#define TW 136
#define TH 62
#define TGAP 16
#define TX0 24
#define TY0 16
static void tile_rect(int i, int *x, int *y) {
    *x = TX0 + (i % 4) * (TW + TGAP);
    *y = TY0 + (i / 4) * (TH + TGAP);
}

static void draw_tile(int i, int selected) {
    int x, y;
    tile_rect(i, &x, &y);
    paint_bg(x - 8, y - 8, x + TW + 8, y + TH + 8);
    if (selected) rshadow(x - 2, y - 2, TW + 4, TH + 4, 7, 7, CP_YELLOW, 160);
    else rshadow(x, y + 2, TW, TH, 6, 4, 0x000000, 130);

    uint32_t acc = (i < NPROMPTS) ? tile_accent[i] : CP_CYAN;
    uint32_t bg0 = selected ? 0x161E38 : 0x0D1122;
    uint32_t bg1 = selected ? 0x0C1122 : 0x070912;

    if (i < NPROMPTS) {
        rrect(x, y, TW, TH, 6, bg0, bg1, 255, 255);
        // Subtle scanlines inside shard
        for (int sy = y + 14; sy < y + TH - 4; sy += 4)
            fill_rect(x + 3, sy, TW - 6, 1, 0x05070E);
        // Top neon header bar + corner wedge
        fill_rect(x + 2, y + 2, TW - 4, 4, acc);
        for (int d = 0; d < 8; d++) fill_rect(x + 2, y + 6 + d, 8 - d, 1, acc);
        char tag[24];
        snprintf(tag, sizeof tag, "SHARD.%02u", (unsigned)(i + 1) & 15u);
        draw_text(&font_small, x + 12, y + 17, selected ? CP_YELLOW : CP_MUTED, 210, tag);

        char lines[4][64];
        const char *label = ui_prompts[i][0] ? ui_prompts[i] : "RANDOM // BREACH";
        int n = wrap(&font_tile, label, TW - 16, lines, 4);
        int lh = n >= 3 ? 12 : 14;
        int top = n >= 3 ? y + 29 : y + 21 + (TH - 25 - n * lh) / 2 + 11;
        for (int k = 0; k < n; k++)
            text_glow(&font_tile, x + (TW - text_w(&font_tile, lines[k])) / 2, top + k * lh,
                      selected ? CP_YELLOW : CP_FG, acc, lines[k]);
        rrect_stroke(x, y, TW, TH, 6, selected ? 2.6f : 1.2f, selected ? CP_YELLOW : mix(CP_BORDER, acc, 110), 255);
    } else if (i == TILE_CONT && g_chat_mode && g_has_chat) {
        rrect(x, y, TW, TH, 6, selected ? 0x0B2418 : 0x06160E, 0x030B06, 255, 255);
        fill_rect(x + 2, y + 2, TW - 4, 4, MX_BRIGHT);
        float bx = x + TW * 0.5f - 26, by = y + 8;
        rrect(bx, by, 30, 15, 3, 0x041709, 0x020A04, 255, 255);
        rrect_stroke(bx, by, 30, 15, 3, 1.2f, MX_MID, 255);
        rrect(bx + 20, by + 9, 30, 15, 3, MX_BRIGHT, MX_MID, 255, 255);
        draw_text_c(&font_tile, x + TW / 2, y + TH - 10, selected ? CP_YELLOW : MX_BRIGHT, "RESUME MATRIX");
        rrect_stroke(x, y, TW, TH, 6, selected ? 2.6f : 1.4f, selected ? CP_YELLOW : MX_BRIGHT, 255);
    } else if (i == TILE_TYPE) {
        rrect(x, y, TW, TH, 6, selected ? 0x18213D : 0x0F1529, 0x080B16, 255, 255);
        fill_rect(x + 2, y + 2, TW - 4, 4, CP_YELLOW);
        float kx = x + TW * 0.5f - 34, ky = y + 10;
        rrect(kx, ky, 68, 30, 4, 0x070912, 0x0C1020, 255, 255);
        rrect_stroke(kx, ky, 68, 30, 4, 1.2f, CP_CYAN, 255);
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < (r == 2 ? 1 : 7); c++) {
                float kw = r == 2 ? 36 : 6.5f, kx2 = r == 2 ? kx + 16 : kx + 4 + c * 8.8f;
                rrect(kx2, ky + 4 + r * 8, kw, 5.5f, 1.0f, r == 2 ? CP_YELLOW : CP_CYAN,
                      r == 2 ? CP_AMBER : CP_CYAN_DIM, 230, 230);
            }
        draw_text_c(&font_tile, x + TW / 2, y + TH - 12, CP_YELLOW, g_chat_mode ? "JACK IN // ASK" : "CUSTOM PROMPT");
        rrect_stroke(x, y, TW, TH, 6, selected ? 2.6f : 1.5f, selected ? CP_YELLOW : CP_CYAN, 255);
    } else if (i == TILE_TOOLS || i == TILE_SKETCH) {
        uint32_t c = i == TILE_TOOLS ? CP_AMBER : CP_VIOLET;
        rrect(x, y, TW, TH, 6, selected ? 0x18213D : 0x0F1529, 0x080B16, 255, 255);
        fill_rect(x + 2, y + 2, TW - 4, 4, c);
        int ix = x + TW / 2 - 34, iy = y + 10;
        if (i == TILE_TOOLS) {  // six small cards
            for (int k = 0; k < 6; k++) {
                float bx = (float)(ix + (k % 3) * 24), by = (float)(iy + (k / 3) * 14);
                rrect(bx, by, 20, 11, 2, k == 0 ? c : 0x070912, k == 0 ? c : 0x0C1020, 255, 255);
                rrect_stroke(bx, by, 20, 11, 2, 1.2f, c, 255);
            }
        } else {  // a drawing on a framed canvas
            rrect((float)ix, (float)iy, 68, 26, 3, 0x020904, 0x020904, 255, 255);
            rrect_stroke((float)ix, (float)iy, 68, 26, 3, 1.2f, c, 255);
            for (int k = 0; k < 50; k++)
                fill_rect(ix + 8 + k, iy + 12 - (int)(7.0f * sinf(k * 0.21f)), 2, 2, CP_GREEN);
            circle((float)(ix + 58), (float)(iy + 18), 3.5f, CP_YELLOW, CP_YELLOW, 255);
        }
        draw_text_c(&font_tile, x + TW / 2, y + TH - 12, selected ? CP_YELLOW : c, i == TILE_TOOLS ? "TOOLS" : "SKETCH");
        rrect_stroke(x, y, TW, TH, 6, selected ? 2.6f : 1.5f, selected ? CP_YELLOW : c, 255);
    } else if (i == TILE_NAND) {
        uint32_t c = CP_COBALT;
        rrect(x, y, TW, TH, 6, selected ? 0x18213D : 0x0F1529, 0x080B16, 255, 255);
        fill_rect(x + 2, y + 2, TW - 4, 4, c);
        rrect_stroke((float)(x + TW / 2 - 28), (float)(y + 10), 22, 16, 2, 1.4f, c, 255);
        rrect_stroke((float)(x + TW / 2 + 6), (float)(y + 10), 22, 16, 2, 1.4f, c, 255);
        fill_rect(x + TW / 2 - 22, y + 16, 10, 2, c);
        fill_rect(x + TW / 2 + 12, y + 16, 10, 2, c);
        draw_text_c(&font_tile, x + TW / 2, y + TH - 12, selected ? CP_YELLOW : c, "NAND VAULT");
        rrect_stroke(x, y, TW, TH, 6, selected ? 2.6f : 1.5f, selected ? CP_YELLOW : c, 255);
    } else {
        // Offline telemetry grille slot (no chat to resume)
        rrect(x, y, TW, TH, 6, 0x080B14, 0x05070D, 255, 255);
        rrect_stroke(x, y, TW, TH, 6, 1.0f, 0x151B2E, 255);
        for (int k = 0; k < 4; k++) fill_rect(x + 12, y + 12 + k * 10, TW - 24, 1, 0x13192B);
        fill_rect(x + 12, y + 12, 22, 2, CP_RED);
        draw_text_c(&font_small, x + TW / 2, y + TH - 10, 0x2A3552, "ICE // STANDBY");
    }
    if (selected) corner_ticks(x - 3, y - 3, TW + 6, TH + 6, 10, CP_CYAN);
}

#define BUB_R 40
#define BUB_Y 430
static const float bub_x[2] = {66, GW - 66};

static void draw_bubble(UI *u, int which, int hot) {
    float bx = bub_x[which];
    paint_bg((int)bx - BUB_R - 10, BUB_Y - BUB_R - 10, (int)bx + BUB_R + 10, BUB_Y + BUB_R + 12);
    uint32_t ring = hot ? CP_YELLOW : (which ? CP_GREEN : CP_CYAN);
    rshadow(bx - BUB_R, BUB_Y - BUB_R + 1, 2 * BUB_R, 2 * BUB_R, BUB_R, 6, hot ? CP_YELLOW : ring, hot ? 120 : 55);
    circle(bx, BUB_Y, BUB_R, hot ? 0x18203A : 0x0B0F1E, 0x060811, 255);
    circle(bx, BUB_Y, BUB_R - 6, 0x090D1A, 0x10162B, 255);
    rrect_stroke(bx - BUB_R, BUB_Y - BUB_R, 2 * BUB_R, 2 * BUB_R, BUB_R, hot ? 3.2f : 1.8f, ring, 255);
    rrect_stroke(bx - BUB_R + 5, BUB_Y - BUB_R + 5, 2 * (BUB_R - 5), 2 * (BUB_R - 5), BUB_R - 5, 1.0f,
                 hot ? CP_RED : CP_BORDER, 220);
    // Kiroshi compass cardinal ticks
    fill_rect((int)bx - 1, BUB_Y - BUB_R - 2, 3, 6, ring);
    fill_rect((int)bx - 1, BUB_Y + BUB_R - 4, 3, 6, ring);
    fill_rect((int)bx - BUB_R - 2, BUB_Y - 1, 6, 3, ring);
    fill_rect((int)bx + BUB_R - 4, BUB_Y - 1, 6, 3, ring);

    char big[16];
    if (which == 0) snprintf(big, sizeof big, "%.1f", u->temp);
    else fit_text(&font_big, u->model_badge, 2 * BUB_R - 18, big, sizeof big);
    draw_text_c(&font_big, (int)bx, BUB_Y + 4, hot ? CP_YELLOW : (which ? CP_GREEN : CP_CYAN), big);
    draw_text_c(&font_small, (int)bx, BUB_Y + 22, hot ? CP_FG : CP_MUTED, which == 0 ? "TEMP" : "MODEL");
}

// seven-segment clock digits in Edgerunner Yellow with faint crimson off-segments
static void seg_digit(float x, float y, float w, float h, float t, int dgt, uint32_t c) {
    static const uint8_t m[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};
    float hh = h / 2;
    float sx[7][4] = {
        {x + t, y, w - 2 * t, t}, {x + w - t, y + t * 0.6f, t, hh - t * 0.6f}, {x + w - t, y + hh, t, hh - t * 0.6f},
        {x + t, y + h - t, w - 2 * t, t}, {x, y + hh, t, hh - t * 0.6f}, {x, y + t * 0.6f, t, hh - t * 0.6f},
        {x + t, y + hh - t / 2, w - 2 * t, t}};
    for (int s = 0; s < 7; s++) {
        int on = (m[dgt] >> s) & 1;
        rrect(sx[s][0], sx[s][1], sx[s][2], sx[s][3], t / 2,
              on ? c : 0x1A1324, on ? mix(c, CP_AMBER, 70) : 0x130E1C, on ? 255 : 150, on ? 255 : 150);
    }
}

static void draw_clock(UI *u) {
    paint_bg(196, 400, 444, 476);
    int hr = u->hour >= 0 && u->hour < 24 ? u->hour : 0;
    int mn = u->min >= 0 && u->min < 60 ? u->min : 0;
    int wd_idx = ((u->wday % 7) + 7) % 7;
    int mon = u->mon >= 1 && u->mon <= 12 ? u->mon : 1;
    int mday = u->mday >= 1 && u->mday <= 31 ? u->mday : 1;
    int h12 = hr % 12 == 0 ? 12 : hr % 12;
    float dw = 17, dh = 30, t = 3.4f, gap = 7, y = 407;
    float total = (h12 >= 10 ? 2 : 1) * (dw + gap) + 10 + 2 * (dw + gap) - gap;
    float x = GW / 2 - total / 2 - 14;
    uint32_t c = CP_YELLOW;
    if (h12 >= 10) { seg_digit(x, y, dw, dh, t, 1, c); x += dw + gap; }
    seg_digit(x, y, dw, dh, t, h12 % 10, c);
    x += dw + gap;
    circle(x + 1.5f, y + dh * 0.32f, 2.3f, CP_RED, CP_RED, 255);
    circle(x + 1.5f, y + dh * 0.72f, 2.3f, CP_RED, CP_RED, 255);
    x += 10;
    seg_digit(x, y, dw, dh, t, mn / 10, c);
    x += dw + gap;
    seg_digit(x, y, dw, dh, t, mn % 10, c);
    x += dw + 6;
    draw_text(&font_small, (int)x, (int)(y + dh), CP_CYAN, 255, hr < 12 ? "AM" : "PM");
    static const char *wd[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    char date[40];
    snprintf(date, sizeof date, "%s %02d/%02d // NC-DECK", wd[wd_idx], mon, mday);
    draw_text_c(&font_small, GW / 2, 463, CP_CYAN, date);
}

void ui_home(UI *u) {
    scr = SCR_HOME;
    g_chat_mode = u->chat_mode;
    g_has_chat = u->has_chat;
    ui_prompts = g_chat_mode ? ui_chat_prompts : ui_story_prompts;
    set_edge(1, 396);
    paint_bg(0, 0, GW, GH);
    for (int i = 0; i < NTILES; i++) draw_tile(i, i == u->sel);
    rrect(24, 326, GW - 48, 22, 4, 0x0A0E1C, 0x070912, 235, 235);
    rrect_stroke(24, 326, GW - 48, 22, 4, 1.0f, CP_BORDER, 255);
    fill_rect(26, 328, 4, 18, CP_YELLOW);
    fill_rect(GW - 30, 328, 4, 18, CP_CYAN);
    const char *tail = u->n_models > 1 ? "  //  [MODEL] or [2] swap  //  [+/-] temp" : "  //  Point or D-Pad + [A]  //  [+/-] temp";
    char hint[160], desc[96];
    fit_text(&font_small, u->model_desc, GW - 80 - text_w(&font_small, tail), desc, sizeof desc);
    snprintf(hint, sizeof hint, "%s%s", desc, tail);
    draw_text_c(&font_small, GW / 2, 341, CP_FG, hint);
    draw_bubble(u, 0, u->hover == H_TEMP || u->sel == H_TEMP);
    draw_bubble(u, 1, u->hover == H_MODEL || u->sel == H_MODEL);
    draw_clock(u);
    hud_home();
}

void ui_home_set(UI *u, int sel, int hover) {
    int old_sel = u->sel, old_hov = u->hover;
    if (sel == old_sel && hover == old_hov) return;
    u->sel = sel;
    u->hover = hover;
    if (sel != old_sel) {
        if (old_sel >= 0 && old_sel < NTILES) draw_tile(old_sel, 0);
        if (sel >= 0 && sel < NTILES) draw_tile(sel, 1);
    }
    if (old_hov == H_TEMP || hover == H_TEMP || old_sel == H_TEMP || sel == H_TEMP)
        draw_bubble(u, 0, hover == H_TEMP || sel == H_TEMP);
    if (old_hov == H_MODEL || hover == H_MODEL || old_sel == H_MODEL || sel == H_MODEL)
        draw_bubble(u, 1, hover == H_MODEL || sel == H_MODEL);
}

// Left and right walk every selectable tile in reading order; up and down use the grid, with the TEMP bubble
// below columns 0-1 and the MODEL bubble below columns 2-3.
int ui_home_next(const UI *u, int sel, int dx, int dy) {
    int cont = u->chat_mode && u->has_chat;
    if (sel != H_TEMP && sel != H_MODEL && (sel < 0 || sel >= NTILES || (sel == TILE_CONT && !cont))) return 0;
    if (dx) {
        if (sel == H_TEMP || sel == H_MODEL) sel = sel == H_TEMP ? H_MODEL : H_TEMP;
        else do sel = (sel + (dx > 0 ? 1 : NTILES - 1)) % NTILES; while (sel == TILE_CONT && !cont);
    }
    if (dy) {
        if (sel == H_TEMP) sel = dy < 0 ? TILE_NAND : 0;
        else if (sel == H_MODEL) sel = dy < 0 ? TILE_SKETCH : 3;
        else {
            int bubble = sel % 4 < 2 ? H_TEMP : H_MODEL;
            sel += dy > 0 ? 4 : -4;
            if (sel < 0 || sel >= NTILES) sel = bubble;
            else if (sel == TILE_CONT && !cont) sel = TILE_TYPE;
        }
    }
    return sel;
}

void ui_home_temp(UI *u) { draw_bubble(u, 0, u->hover == H_TEMP || u->sel == H_TEMP); }
void ui_home_clock(UI *u) { draw_clock(u); }

// ------------------------------------------------------------------ card headers (Cyberdeck vs Matrix)
#define CX 20
#define CY 14
#define CW 600
#define CH 384
#define BAND 52
#define TXL 42
#define TXR 596
#define TYT (CY + BAND + 8)
#define TYB (CY + CH - 10)
#define LH 22
#define STORY_BAR 414

// ---- timer badge: sits below the grid on home, and at the right end of the header on every card screen
#define HB_W 112
#define HB_H 26
#define HB_CARD_X (CX + CW - 14 - HB_W)
#define HB_CARD_Y (CY + 13)
#define HB_HOME_X (GW / 2 - HB_W / 2)
#define HB_HOME_Y 358
enum { HUD_OFF, HUD_RUN, HUD_ALERT };
static int hud_mode, hud_left, hud_flash, hud_calls;
static char hud_txt[16];
static char hd_title[128], hd_info[80];

static void hud_badge(int x, int y) {
    int mx = is_matrix_scr();
    uint32_t bg = mx ? 0x020A04 : CP_VOID, fg = mx ? MX_HEAD : CP_YELLOW, brd = mx ? MX_BRIGHT : CP_CYAN;
    if (hud_mode == HUD_ALERT) {
        bg = hud_flash ? CP_YELLOW : 0xC4002E;
        fg = hud_flash ? CP_VOID : 0xFFFFFF;
        brd = hud_flash ? CP_RED : CP_YELLOW;
    } else if (hud_left <= 10) fg = brd = CP_AMBER;
    rrect((float)x, (float)y, HB_W, HB_H, 5, bg, bg, 255, 255);
    rrect_stroke((float)x, (float)y, HB_W, HB_H, 5, hud_mode == HUD_ALERT ? 2.4f : 1.5f, brd, 255);
    int cx = x + 16, cy = y + HB_H / 2;
    rrect_stroke((float)(cx - 7), (float)(cy - 7), 15, 15, 7.5f, 1.6f, fg, 255);
    fill_rect(cx, cy - 4, 1, 5, fg);
    fill_rect(cx, cy, 4, 1, fg);
    draw_text_c(&font_btn, x + 28 + (HB_W - 34) / 2, y + 18, fg, hud_txt);
}

static void hud_home(void) {
    if (hud_mode) hud_badge(HB_HOME_X, HB_HOME_Y);
}

static int is_card_scr(void) { return scr >= SCR_STORY && scr != SCR_SKETCH; }

// Repaint only the inside of the header band: same gradient as the card, then title, info and badge.
static void draw_header(void) {
    int mx = is_matrix_scr();
    int x0 = CX + (mx ? 15 : 17), right = CX + CW - 16;
    for (int y = CY + 10; y < CY + BAND - 3; y++) {
        float t = mx ? (y + 0.5f - (CY + 1)) / (BAND - 1) : (y + 0.5f - CY) / BAND;
        fill_rect(x0, y, CX + CW - 3 - x0, 1, mx ? mix(0x06210E, 0x031107, (int)(t * 255)) : mix(0x141B34, 0x0B0F1F, (int)(t * 255)));
    }
    if (hud_mode) { hud_badge(HB_CARD_X, HB_CARD_Y); right = HB_CARD_X - 12; }
    char t[128];
    int infow = fit_text(&font_small, hd_info, hud_mode ? 230 : 330, t, sizeof t);
    draw_text(&font_small, right - infow, CY + 33, mx ? MX_BRIGHT : CP_CYAN, 255, t);
    int tx0 = CX + (mx ? 16 : 20);
    fit_text(&font_title, hd_title, right - infow - 16 - tx0, t, sizeof t);
    text_glow(&font_title, tx0, CY + 34, mx ? MX_HEAD : CP_YELLOW, mx ? MX_BRIGHT : CP_RED, t);
}

static void set_header(const char *title, const char *info) {
    snprintf(hd_title, sizeof hd_title, "%s", title);
    snprintf(hd_info, sizeof hd_info, "%s", info);
    draw_header();
}

static void fmt_clock(int s, char *out, size_t cap) {
    if (s > 359999) s = 359999;
    if (s >= 3600) snprintf(out, cap, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else snprintf(out, cap, "%02d:%02d", s / 60, s % 60);
}

void ui_hud_timer(const DeckHud *h) {
    int mode = h->timer_fired ? HUD_ALERT : h->timer_left > 0 ? HUD_RUN : HUD_OFF;
    if (mode != hud_mode) hud_calls = 0;
    int flash = mode == HUD_ALERT && (hud_calls++ / 24 & 1);
    char txt[16] = "";
    if (mode == HUD_ALERT) strcpy(txt, "TIME UP");
    else if (mode == HUD_RUN) fmt_clock(h->timer_left, txt, sizeof txt);
    if (mode == hud_mode && flash == hud_flash && !strcmp(txt, hud_txt)) return;
    int layout_changed = !mode != !hud_mode;
    hud_mode = mode;
    hud_flash = flash;
    hud_left = h->timer_left;
    strcpy(hud_txt, txt);
    if (scr == SCR_HOME) {
        paint_bg(HB_HOME_X - 2, HB_HOME_Y - 2, HB_HOME_X + HB_W + 2, HB_HOME_Y + HB_H + 2);
        hud_home();
    } else if (is_card_scr()) {
        if (layout_changed) draw_header();
        else hud_badge(HB_CARD_X, HB_CARD_Y);
    }
}

static void cyber_card(const char *title, const char *info) {
    set_edge(0, STORY_BAR);
    paint_bg(0, 0, GW, GH);
    rshadow(CX, CY + 2, CW, CH, 6, 8, 0x000000, 165);
    rrect(CX, CY, CW, CH, 6, CP_PANEL, CP_VOID, 255, 255);
    rrect(CX, CY, CW, BAND, 6, 0x141B34, 0x0B0F1F, 255, 255);
    fill_rect(CX + 2, CY + BAND - 2, CW - 4, 2, CP_YELLOW);
    fill_rect(CX + 2, CY + BAND, CW - 4, 1, CP_CYAN);
    for (int d = 0; d < 14; d++) fill_rect(CX + 2, CY + 2 + d, 14 - d, 1, CP_YELLOW);
    fill_rect(CX + CW - 78, CY + 5, 68, 3, CP_RED);
    rrect_stroke(CX, CY, CW, CH, 6, 1.6f, CP_CYAN, 255);
    corner_ticks(CX, CY, CW, CH, 14, CP_YELLOW);
    set_header(title, info);
}

static void matrix_card(const char *title, const char *info) {
    paint_matrix_region(0, 0, GW, GH, 0);
    fill_rect(0, STORY_BAR, GW, 2, MX_BRIGHT);
    fill_rect(0, STORY_BAR + 2, GW, 1, MX_DIM);

    // CRT phosphor terminal bezel
    rrect(CX, CY, CW, CH, 4, MX_HEADER, MX_PANEL, 255, 255);
    paint_matrix_region(CX + 2, CY + BAND, CX + CW - 2, CY + CH - 2, 1);
    rrect(CX + 1, CY + 1, CW - 2, BAND - 1, 3, 0x06210E, 0x031107, 255, 255);
    fill_rect(CX + 2, CY + BAND - 2, CW - 4, 2, MX_BRIGHT);
    rrect_stroke(CX, CY, CW, CH, 4, 1.8f, MX_BRIGHT, 255);
    corner_ticks(CX - 1, CY - 1, CW + 2, CH + 2, 12, MX_HEAD);
    char t[128];
    snprintf(t, sizeof t, "> %s", title);
    set_header(t, info);
}

// ------------------------------------------------------------------ story view (Matrix Raw Inference)
static int tx, tbase;
static char word[96];
static int wlen;
static int story_prompt;
static char story[6144];
static int slen, scroll_off, scroll_max;

static void story_bar_buttons(UI *u, int generating) {
    paint_matrix_bar_bg(24, STORY_BAR + 4, 216, GH);
    paint_matrix_bar_bg(424, STORY_BAR + 4, 616, GH);
    pill(34, 428, 170, 38, "B", "Exit", 0, u->hover == H_BACK);
    if (generating) pill(436, 428, 170, 38, "B", "Abort", 0, u->hover == H_ACTION);
    else pill(436, 428, 170, 38, "A", "Again", 1, u->hover == H_ACTION);
}

void ui_story_begin(UI *u, int color, const char *prompt) {
    scr = SCR_STORY;
    story_prompt = color;
    char info[64];
    snprintf(info, sizeof info, "MATRIX // TEMP %.1f", u->temp);
    matrix_card(prompt[0] ? prompt : "CONSTRUCT // STREAM", info);
    tx = TXL;
    tbase = TYT + 17;
    wlen = 0;
    slen = 0;
    story[0] = 0;
    scroll_off = scroll_max = 0;
    u->hover = H_NONE;
    story_bar_buttons(u, 1);
}

static void scroll_text(void) {
    int top = TYT, bot = TYB, dy = LH;
    for (int y = top; y < bot - dy; y++)
        memcpy(gfx_cv + y * GW + TXL - 6, gfx_cv + (y + dy) * GW + TXL - 6, (size_t)(TXR - TXL + 12) * 4);
    paint_matrix_region(TXL - 6, bot - dy, TXR + 6, bot, 1);
    gfx_mark(TXL - 6, top, TXR - TXL + 12, bot - top);
    tbase -= dy;
}

static void newline(void) {
    tx = TXL;
    tbase += LH;
    while (tbase + font_body.descent > TYB) scroll_text();
}

void ui_story_flush(void) {
    if (!wlen) return;
    word[wlen] = 0;
    int w = text_w(&font_body, word);
    if (tx > TXL && tx + w > TXR) newline();
    draw_text(&font_body, tx + 1, tbase + 1, 0x001A05, 220, word);
    tx += draw_text(&font_body, tx, tbase, MX_BRIGHT, 255, word);
    wlen = 0;
}

void ui_story_emit(const char *s) {
    int n = (int)strlen(s);
    if (slen + n < (int)sizeof(story) - 1) { memcpy(story + slen, s, (size_t)n); slen += n; story[slen] = 0; }
    for (; *s; s++) {
        if (*s == ' ' || *s == '\n') {
            ui_story_flush();
            if (*s == '\n') { newline(); tbase += 4; while (tbase + font_body.descent > TYB) scroll_text(); }
            else if (tx > TXL) tx += font_body.g[0].adv16 >> 4;
        } else {
            if (wlen >= (int)sizeof(word) - 1) ui_story_flush();
            word[wlen++] = *s;
        }
    }
}

void ui_story_status(UI *u, int ntok, int maxtok, float tps, int generating) {
    if (generating) matrix_step_gutters();
    paint_matrix_bar_bg(216, STORY_BAR + 4, 424, GH);
    char s[64];
    if (generating) snprintf(s, sizeof s, "STREAMING // %.1f tok/s", tps);
    else snprintf(s, sizeof s, "DONE // %d TOK // %.1f tok/s", ntok, tps);
    draw_text_c(&font_small, GW / 2, 442, generating ? MX_HEAD : MX_BRIGHT, s);
    float bx = 232, by = 452, bw = 176, bh = 10;
    rrect(bx, by, bw, bh, 2, 0x020C05, 0x041609, 255, 255);
    rrect_stroke(bx, by, bw, bh, 2, 1.0f, MX_DIM, 255);
    float f = maxtok ? (float)ntok / maxtok : 0;
    if (!generating) f = 1;
    if (f > 0) {
        float fw = 4 + (bw - 8) * (f > 1 ? 1 : f);
        rrect(bx + 2, by + 2, fw, bh - 4, 1, MX_HEAD, MX_BRIGHT, 255, 255);
    }
    if (!generating) story_bar_buttons(u, 0);
}

void ui_story_set_hover(UI *u, int hover, int generating) {
    if (hover == u->hover) return;
    u->hover = hover;
    story_bar_buttons(u, generating);
}

static int layout(int off, int draw) {
    int x = TXL, base = TYT + 17;
    const char *p = story;
    char w[96];
    while (*p) {
        if (*p == ' ') { if (x > TXL) x += font_body.g[0].adv16 >> 4; p++; continue; }
        if (*p == '\n') { x = TXL; base += LH + 4; p++; continue; }
        int n = 0;
        while (p[n] && p[n] != ' ' && p[n] != '\n' && n < 95) n++;
        memcpy(w, p, (size_t)n);
        w[n] = 0;
        int ww = text_w(&font_body, w);
        if (x > TXL && x + ww > TXR) { x = TXL; base += LH; }
        int sb = base - off;
        if (draw && sb - font_body.ascent >= TYT - 2 && sb + font_body.descent <= TYB) {
            draw_text(&font_body, x + 1, sb + 1, 0x001A05, 220, w);
            draw_text(&font_body, x, sb, MX_BRIGHT, 255, w);
        }
        x += ww;
        p += n;
    }
    return base + font_body.descent - (TYT + 17) + 17 + 8;
}

static void draw_scrollbar(void) {
    int view = TYB - TYT;
    paint_matrix_region(TXR + 4, TYT, CX + CW - 3, TYB, 1);
    if (scroll_max <= 0) return;
    float total = (float)(view + scroll_max), th = view * view / total;
    if (th < 24) th = 24;
    float ty = TYT + (view - th) * scroll_off / (float)scroll_max;
    rrect(TXR + 8, TYT, 6, view, 2, 0x041709, 0x041709, 255, 255);
    rrect(TXR + 8, ty, 6, th, 2, MX_HEAD, MX_BRIGHT, 255, 255);
}

int ui_story_scroll(int lines) {
    int view = TYB - TYT;
    int h = layout(0, 0);
    scroll_max = h > view ? h - view : 0;
    int prev = scroll_off;
    if (lines == 99999) scroll_off = scroll_max;
    else scroll_off += lines * LH;
    if (scroll_off < 0) scroll_off = 0;
    if (scroll_off > scroll_max) scroll_off = scroll_max;
    if (scroll_off == prev && lines != 99999) return 0;
    paint_matrix_region(TXL - 6, TYT, TXR + 4, TYB, 1);
    layout(scroll_off, 1);
    draw_scrollbar();
    return 1;
}

// ------------------------------------------------------------------ prompt entry (Cyberdeck console + OSK)
#define FX 44
#define FY 98
#define FW 552
#define FH 78
#define FLH 26
static int in_kb = -1;
static const char *in_go = "Start", *in_placeholder = "";

static void input_buttons(UI *u, int can_start) {
    paint_bg(24, STORY_BAR + 6, 216, GH);
    paint_bg(424, STORY_BAR + 6, 616, GH);
    pill(34, 428, 170, 38, "B", "Cancel", 0, u->hover == H_BACK);
    pill(436, 428, 170, 38, "A", in_go, can_start, u->hover == H_ACTION);
}

typedef struct { int8_t col, row, span; char ch; } Key;
static const Key keys[] = {
    {0,0,1,'q'},{1,0,1,'w'},{2,0,1,'e'},{3,0,1,'r'},{4,0,1,'t'},{5,0,1,'y'},{6,0,1,'u'},{7,0,1,'i'},{8,0,1,'o'},{9,0,1,'p'},{10,0,1,OSK_DEL},
    {0,1,1,'a'},{1,1,1,'s'},{2,1,1,'d'},{3,1,1,'f'},{4,1,1,'g'},{5,1,1,'h'},{6,1,1,'j'},{7,1,1,'k'},{8,1,1,'l'},{9,1,1,'\''},{10,1,1,'?'},
    {0,2,1,OSK_SHIFT},{1,2,1,'z'},{2,2,1,'x'},{3,2,1,'c'},{4,2,1,'v'},{5,2,1,'b'},{6,2,1,'n'},{7,2,1,'m'},{8,2,1,','},{9,2,1,'.'},{10,2,1,'!'},
    {0,3,2,OSK_CLEAR},{2,3,7,' '},{9,3,2,OSK_START},
};
#define NK ((int)(sizeof(keys) / sizeof(keys[0])))
#define KY0 214
#define KH 36
#define KGAP 6
static const float KW = (FW - 10 * KGAP) / 11.0f;
static int osk_focus = -1, osk_shift = 0, osk_start_ok = 0;

static void key_rect(int i, float *x, float *y, float *w) {
    *x = FX + keys[i].col * (KW + KGAP);
    *y = KY0 + keys[i].row * (KH + KGAP);
    *w = keys[i].span * KW + (keys[i].span - 1) * KGAP;
}

static void draw_key(int i) {
    float x, y, w;
    key_rect(i, &x, &y, &w);
    fill_rect((int)x - 3, (int)y - 3, (int)w + 7, KH + 7, CP_PANEL);
    char ch = keys[i].ch;
    int hot = i == osk_focus;
    int special = ch == OSK_DEL || ch == OSK_SHIFT || ch == OSK_CLEAR || ch == OSK_START;
    int active = (ch == OSK_START && osk_start_ok) || (ch == OSK_SHIFT && osk_shift);

    if (active) rrect(x, y, w, KH, 5, CP_YELLOW, 0xD6C400, 255, 255);
    else if (special) rrect(x, y, w, KH, 5, hot ? 0x221428 : 0x161B30, 0x0D101F, 255, 255);
    else rrect(x, y, w, KH, 5, hot ? 0x18223D : 0x101424, 0x090C16, 255, 255);

    uint32_t brd = hot ? CP_CYAN : (active ? CP_YELLOW : (ch == OSK_DEL || ch == OSK_CLEAR ? CP_RED : CP_BORDER));
    rrect_stroke(x, y, w, KH, 5, hot ? 2.4f : 1.2f, brd, 255);

    char lab[24] = {0};
    const Font *f = &font_btn;
    if (ch == OSK_DEL) strcpy(lab, "DEL");
    else if (ch == OSK_SHIFT) strcpy(lab, "SHF");
    else if (ch == OSK_CLEAR) strcpy(lab, "CLR");
    else if (ch == OSK_START) snprintf(lab, sizeof lab, "%s", in_go);
    else if (ch == ' ') strcpy(lab, "SPACE // MATRIX");
    else { lab[0] = (osk_shift && ch >= 'a' && ch <= 'z') ? ch - 32 : ch; f = &font_big; }
    if (ch == ' ') f = &font_small;

    uint32_t tc = active ? CP_VOID : (hot ? CP_YELLOW : (special ? CP_CYAN : CP_FG));
    if (!active && (ch == OSK_DEL || ch == OSK_CLEAR)) tc = hot ? CP_YELLOW : CP_RED;
    int tw = text_w(f, lab);
    draw_text(f, (int)(x + w * 0.5f - tw * 0.5f), (int)(y + KH * 0.5f + (f == &font_big ? 7 : 5)), tc, 255, lab);
}

void ui_osk_set(int focus, int shift, int start_ok) {
    int old = osk_focus;
    int redraw_all = shift != osk_shift;
    int start_changed = start_ok != osk_start_ok;
    osk_focus = focus;
    osk_shift = shift;
    osk_start_ok = start_ok;
    for (int i = 0; i < NK; i++)
        if (redraw_all || i == old || i == focus || (start_changed && keys[i].ch == OSK_START)) {
            if (!redraw_all && i == old && old == focus && !(start_changed && keys[i].ch == OSK_START)) continue;
            draw_key(i);
        }
}

char ui_osk_char(int idx) { return (idx >= 0 && idx < NK) ? keys[idx].ch : 0; }

int ui_osk_move(int idx, int dx, int dy) {
    if (idx < 0) return 0;
    float x, y, w;
    key_rect(idx, &x, &y, &w);
    float cx = x + w / 2, cy = y + KH / 2;
    int best = idx;
    float bd = 1e9f;
    for (int i = 0; i < NK; i++) {
        if (i == idx) continue;
        float x2, y2, w2;
        key_rect(i, &x2, &y2, &w2);
        float ex = x2 + w2 / 2 - cx, ey = y2 + KH / 2 - cy;
        if (dx && (ex * dx <= 1 || fabsf(ey) > 1)) continue;
        if (dy && (ey * dy <= 1)) continue;
        float d = dy ? fabsf(ey) * 1000 + fabsf(ex) : fabsf(ex);
        if (d < bd) { bd = d; best = i; }
    }
    if (best == idx && dx) {
        for (int i = 0; i < NK; i++)
            if (keys[i].row == keys[idx].row && (dx > 0 ? keys[i].col == 0 : keys[i].col + keys[i].span == 11)) best = i;
    }
    return best;
}

void ui_input_begin(UI *u, const char *title, const char *info, const char *placeholder, const char *go_label) {
    scr = SCR_INPUT;
    u->hover = H_NONE;
    in_go = go_label;
    in_placeholder = placeholder;
    cyber_card(title, "NC-DECK // INPUT");
    fill_rect(CX + 4, CY + BAND + 2, CW - 8, CH - BAND - 6, CP_PANEL);
    draw_text(&font_btn, FX, FY - 10, CP_CYAN, 255, info);
    in_kb = -1;
    osk_shift = 1;
    osk_start_ok = 0;
    for (int i = 0; i < NK; i++) draw_key(i);
    paint_bg(216, STORY_BAR + 6, 424, GH);
    input_buttons(u, 0);
}

static int field_lines(const char *s, int maxw, int starts[], int lens[], int maxl) {
    int n = 0, st = 0, len = (int)strlen(s);
    char tmp[256];
    while (st <= len && n < maxl) {
        int end = st, last_sp = -1;
        while (end < len && end - st + 1 < (int)sizeof tmp) {
            memcpy(tmp, s + st, (size_t)(end - st + 1));
            tmp[end - st + 1] = 0;
            if (text_w(&font_big, tmp) > maxw) break;
            if (s[end] == ' ') last_sp = end;
            end++;
        }
        if (end >= len) { starts[n] = st; lens[n] = len - st; n++; break; }
        int brk = last_sp >= st ? last_sp + 1 : (end > st ? end : st + 1);
        starts[n] = st;
        lens[n] = brk - st;
        n++;
        st = brk;
    }
    return n;
}

void ui_input_field(UI *u, const char *text, int maxlen, int caret_on, int kb_connected) {
    fill_rect(FX - 4, FY - 4, FW + 8, FH + 8, CP_PANEL);
    rrect(FX, FY, FW, FH, 5, CP_VOID, 0x05060C, 255, 255);
    rrect_stroke(FX, FY, FW, FH, 5, 2.0f, CP_CYAN, 255);
    corner_ticks(FX, FY, FW, FH, 10, CP_YELLOW);

    int starts[8], lens[8];
    int n = field_lines(text, FW - 34, starts, lens, 8);
    int first = n > 2 ? n - 2 : 0;
    int base = FY + 31, cx = FX + 16, cy = base;
    if (!text[0]) draw_text(&font_big, FX + 16, base, 0x45506B, 255, in_placeholder);
    for (int i = first; i < n; i++) {
        int b = base + (i - first) * FLH;
        int w = draw_textn(&font_big, FX + 16, b, CP_FG, 255, text + starts[i], lens[i]);
        cx = FX + 16 + w;
        cy = b;
    }
    if (caret_on) rrect((float)(cx + 2), (float)(cy - 17), 9.0f, 21.0f, 1.0f, CP_YELLOW, CP_YELLOW, 235, 235);

    int sy = FY + FH + 21;
    fill_rect(FX - 4, sy - 15, FW + 8, 20, CP_PANEL);
    circle((float)(FX + 6), (float)(sy - 4), 4.5f, kb_connected ? CP_GREEN : CP_CYAN,
           kb_connected ? 0x00A868 : CP_CYAN_DIM, 255);
    draw_text(&font_small, FX + 16, sy, kb_connected ? CP_GREEN : CP_MUTED, 255,
              kb_connected ? "USB DECK LINKED // TYPE DIRECTLY"
                           : "POINT + [A] KEY // [B] DEL // USB KB READY");
    char cnt[24];
    int len = (int)strlen(text);
    snprintf(cnt, sizeof cnt, "%d/%d", len, maxlen);
    draw_text(&font_small, FX + FW - text_w(&font_small, cnt), sy, len >= maxlen ? CP_RED : CP_YELLOW, 255, cnt);
    int can = text[0] != 0;
    if (in_kb != can) { in_kb = can; input_buttons(u, can); }
}

void ui_input_set_hover(UI *u, int hover, int can_start) {
    if (hover == u->hover) return;
    u->hover = hover;
    input_buttons(u, can_start);
}

// ------------------------------------------------------------------ chat (Matrix Construct Raw Inference)
#define MAXMSG 48
#define CHAT_TOP (CY + BAND + 4)
#define CHAT_BOT (CY + CH - 6)
#define BUBW 420
#define CLH 21
#define MAXLINES 400  // longest message that is laid out; the rest is marked as cut
typedef struct {
    int role;
    char *text;           // NULL while empty
    int len, cap;
    int laid, nl;         // layout cache: line count when the text was `laid` bytes long
    int ms;               // tool cards only
    char title[64], source[12];
} Msg;
static Msg msgs[MAXMSG];
static int nmsg, chat_off, chat_total;

void ui_chat_clear(void) {
    for (int i = 0; i < nmsg; i++) free(msgs[i].text);
    nmsg = 0;
    chat_off = 0;
}
int ui_chat_count(void) { return nmsg; }

// Returns 0 when memory runs out: the message then keeps the text it already has.
static int msg_put(Msg *m, char ch) {
    if (m->len + 2 > m->cap) {
        int cap = m->cap ? m->cap * 2 : 128;
        char *t = realloc(m->text, (size_t)cap);
        if (!t) return 0;
        m->text = t;
        m->cap = cap;
    }
    m->text[m->len++] = ch;
    m->text[m->len] = 0;
    return 1;
}

static void msg_append(Msg *m, const char *s) {
    if (m->role == 3 || m->role == 0) {  // tool cards and the user's own words stay exact: keep '*', '#', indentation and single blank lines
        char a[3];
        while (*s) {
            int n = ascii_next(&s, a);
            for (int i = 0; i < n; i++) {
                if (a[i] == '\n' && (m->len == 0 || (m->len > 1 && m->text[m->len - 1] == '\n' && m->text[m->len - 2] == '\n')))
                    continue;
                if (!msg_put(m, a[i])) return;
            }
        }
        return;
    }
    for (; *s; s++) {
        char ch = *s;
        if (ch == '*' || ch == '#' || ch == '\r') continue;
        if ((unsigned char)ch >= 0x80) continue;
        if (ch == '\n' && (m->len == 0 || m->text[m->len - 1] == '\n')) continue;
        if (ch == ' ' && (m->len == 0 || m->text[m->len - 1] == '\n')) continue;
        if (!msg_put(m, ch)) return;
    }
}

static Msg *msg_new(int role) {
    if (nmsg == MAXMSG) {
        free(msgs[0].text);
        memmove(msgs, msgs + 1, sizeof(Msg) * (MAXMSG - 1));
        nmsg--;
    }
    Msg *m = &msgs[nmsg++];
    memset(m, 0, sizeof *m);
    m->role = role;
    m->laid = -1;
    m->ms = -1;
    return m;
}

void ui_chat_add(int role, const char *text) {
    Msg *m = msg_new(role);
    if (role == 3) strcpy(m->title, "Tool");
    msg_append(m, text);
}

static int msg_lines(const Msg *m, int maxw, uint16_t *st, uint16_t *ln, int maxl) {
    int n = 0, i = 0;
    do {
        int k;
        int next = wrap_next(&font_body, m->text, m->len, i, maxw, &k);
        st[n] = (uint16_t)i;
        ln[n++] = (uint16_t)k;
        i = next;
    } while (i >= 0 && i < 65535 && n < maxl);
    return n;
}

#define CARD_HEAD 26
static int msg_height(const Msg *m, int nl) {
    if (m->role == 3) return m->len ? CARD_HEAD + nl * CLH + 14 : CARD_HEAD + 4;
    return m->role == 2 ? 24 : nl * CLH + 18;
}

static void draw_lines(const Msg *m, const uint16_t *st, const uint16_t *ln, int nl, int x, int base, uint32_t c) {
    for (int k = 0; k < nl; k++) {
        int b = base + k * CLH;
        if (b + 8 < CHAT_TOP || b - 20 > CHAT_BOT) continue;
        if (k == MAXLINES - 1) { draw_text(&font_body, x, b, c, 255, "[cut: too long to show]"); return; }
        draw_textn(&font_body, x, b, c, 255, m->text + st[k], ln[k]);
    }
}

static void draw_card(const Msg *m, const uint16_t *st, const uint16_t *ln, int nl, int sy, int h) {
    int x = CX + 16, w = CW - 36;
    rrect((float)x, (float)sy, (float)w, (float)h, 4, 0x03141A, 0x020A0E, 255, 255);
    fill_rect(x + 2, sy + 2, w - 4, CARD_HEAD - 4, 0x063640);
    fill_rect(x + 2, sy + CARD_HEAD - 2, w - 4, 1, CP_CYAN_DIM);
    rrect_stroke((float)x, (float)sy, (float)w, (float)h, 4, 1.5f, CP_CYAN, 255);
    fill_rect(x, sy + 3, 5, h - 6, CP_CYAN);
    int right = x + w - 12;
    char t[72];
    if (m->ms >= 0) {
        snprintf(t, sizeof t, "%d ms", m->ms > 999999 ? 999999 : m->ms);
        int tw = text_w(&font_small, t);
        draw_text(&font_small, right - tw, sy + 18, CP_FG, 255, t);
        right -= tw + 12;
    }
    if (m->source[0]) {
        int tw = fit_text(&font_small, m->source, 120, t, sizeof t);
        rrect((float)(right - tw - 12), (float)(sy + 5), (float)(tw + 12), 16, 3, CP_YELLOW, CP_YELLOW, 255, 255);
        draw_text(&font_small, right - tw - 6, sy + 17, CP_VOID, 255, t);
        right -= tw + 24;
    }
    fit_text(&font_btn, m->title, right - x - 14, t, sizeof t);
    draw_text(&font_btn, x + 14, sy + 18, CP_CYAN, 255, t);
    if (m->len) draw_lines(m, st, ln, nl, x + 14, sy + CARD_HEAD + 5 + 15, CP_FG);
}

static int draw_msg(int i, int y, int draw) {
    Msg *m = &msgs[i];
    static uint16_t st[MAXLINES], ln[MAXLINES];
    int maxtw = m->role == 3 ? CW - 36 - 28 : BUBW - 26;
    int fresh = m->laid != m->len;
    if (fresh) { m->nl = msg_lines(m, maxtw, st, ln, MAXLINES); m->laid = m->len; }
    int nl = m->nl;
    int h = msg_height(m, nl);
    if (!draw) return h;
    int sy = CHAT_TOP + 8 + y - chat_off;
    if (sy > CHAT_BOT || sy + h < CHAT_TOP) return h;
    if (m->role == 2) {
        char t[128];
        fit_text(&font_small, m->text, CW - 40, t, sizeof t);
        draw_text_c(&font_small, GW / 2, sy + 16, MX_MID, t);
        return h;
    }
    if (!fresh) msg_lines(m, maxtw, st, ln, MAXLINES);
    if (m->role == 3) { draw_card(m, st, ln, nl, sy, h); return h; }
    int maxw = 0;
    for (int k = 0; k < nl; k++) {
        int w = 0;
        for (int c = 0; c < ln[k]; c++) {
            w += adv16(&font_body, m->text[st[k] + c]);
        }
        if ((w >> 4) > maxw) maxw = w >> 4;
    }
    int bw = maxw + 26;
    if (m->len == 0) bw = 68;
    int bx = m->role == 0 ? CX + CW - 20 - bw : CX + 50;
    if (m->role == 1) {
        rrect((float)(CX + 16), (float)(sy + 2), 26.0f, 26.0f, 4.0f, 0x06240F, 0x031207, 255, 255);
        rrect_stroke((float)(CX + 16), (float)(sy + 2), 26.0f, 26.0f, 4.0f, 1.4f, MX_BRIGHT, 255);
        draw_text_c(&font_btn, CX + 29, sy + 20, MX_BRIGHT, "M");

        rrect((float)bx, (float)sy, (float)bw, (float)h, 4.0f, 0x031307, 0x020A04, 255, 255);
        rrect_stroke((float)bx, (float)sy, (float)bw, (float)h, 4.0f, 1.3f, MX_MID, 255);
        fill_rect(bx + 2, sy + 2, 8, 2, MX_BRIGHT);
    } else {
        rrect((float)bx, (float)sy, (float)bw, (float)h, 4.0f, 0x082B13, 0x04180A, 255, 255);
        rrect_stroke((float)bx, (float)sy, (float)bw, (float)h, 4.0f, 1.5f, MX_BRIGHT, 255);
        fill_rect(bx + bw - 10, sy + 2, 8, 2, MX_HEAD);
    }
    uint32_t tc = m->role == 0 ? MX_HEAD : MX_BRIGHT;
    if (m->len == 0) {
        for (int d = 0; d < 3; d++) {
            uint32_t dc = (d == 0) ? MX_HEAD : (d == 1 ? MX_BRIGHT : MX_MID);
            rrect((float)(bx + 16 + d * 14), (float)(sy + h / 2 - 4), 8.0f, 8.0f, 1.5f, dc, dc, 255, 255);
        }
    }
    if (m->len) draw_lines(m, st, ln, nl, bx + 13, sy + 9 + 15, tc);
    return h;
}

static int content_height(void) {
    int y = 0;
    for (int i = 0; i < nmsg; i++) y += draw_msg(i, y, 0) + 12;
    return y + 8;
}

static void chat_redraw(void) {
    paint_matrix_region(CX + 2, CHAT_TOP, CX + CW - 2, CHAT_BOT, 1);
    gfx_clip(CHAT_TOP, CHAT_BOT);
    int y = 0;
    for (int i = 0; i < nmsg; i++) y += draw_msg(i, y, 1) + 12;
    chat_total = y + 8;
    gfx_clip(0, GH);
    if (nmsg == 0) {
        draw_text_c(&font_big, GW / 2, 198, MX_BRIGHT, "Wake up, Operator... Llami online.");
        draw_text_c(&font_small, GW / 2, 226, MX_MID, "[ Press A to transmit into the Matrix ]");
    }
}

static int chat_view(void) { return CHAT_BOT - CHAT_TOP - 8; }

static void chat_follow(void) {
    int over = chat_total - chat_view();
    chat_off = over > 0 ? over : 0;
}

static int chat_busy;
static void chat_buttons(UI *u) {
    paint_matrix_bar_bg(24, STORY_BAR + 4, 216, GH);
    paint_matrix_bar_bg(424, STORY_BAR + 4, 616, GH);
    pill(34, 428, 170, 38, "B", chat_busy ? "Abort" : "Deck", 0, u->hover == H_BACK);
    pill(436, 428, 170, 38, "A", "Transmit", !chat_busy, u->hover == H_ACTION);
}

static char st_text[64];
static float st_frac;
static int mic_state, mic_bars, mic_tenths;

static void chat_status_draw(void) {
    paint_matrix_bar_bg(216, STORY_BAR + 4, 424, GH);
    char t[64];
    float bx = 232, by = 452, bw = 176, bh = 10;
    if (mic_state == UI_MIC_REC) {
        circle(226, 437, 5, CP_RED, CP_RED, 255);
        draw_text(&font_small, 237, 442, CP_FG, 255, "REC");
        snprintf(t, sizeof t, "%d.%d / 5.0 s", mic_tenths / 10, mic_tenths % 10);
        draw_text(&font_small, 420 - text_w(&font_small, t), 442, MX_HEAD, 255, t);
        for (int i = 0; i < 20; i++)  // level meter
            fill_rect(220 + i * 10, 449, 8, 9, i >= mic_bars ? 0x06240F : i < 13 ? MX_BRIGHT : i < 17 ? CP_YELLOW : CP_RED);
        fill_rect(220, 461, 198, 2, MX_DARK);
        fill_rect(220, 461, 198 * mic_tenths / 50, 2, MX_HEAD);
        return;
    }
    if (mic_state == UI_MIC_SEND) {
        draw_text_c(&font_small, GW / 2, 442, MX_HEAD, "Sending voice...");
        for (int i = 0; i < 20; i++) fill_rect(220 + i * 10, 452, 8, 6, i & 1 ? MX_MID : MX_HEAD);
        return;
    }
    if (mic_state == UI_MIC_IDLE) draw_text_c(&font_small, GW / 2, 429, MX_HEAD, "Hold [B] to talk");
    snprintf(t, sizeof t, "%s", st_text);
    if (text_w(&font_small, t) > 206) {  // tighten double spaces before cutting anything
        char *o = t;
        for (const char *p = t; *p; p++) if (p[0] != ' ' || p[1] != ' ') *o++ = *p;
        *o = 0;
    }
    char full[64];
    strcpy(full, t);
    fit_text(&font_small, full, 206, t, sizeof t);
    draw_text_c(&font_small, GW / 2, 443, MX_BRIGHT, t);
    rrect(bx, by, bw, bh, 2, 0x020C05, 0x041609, 255, 255);
    rrect_stroke(bx, by, bw, bh, 2, 1.0f, MX_DIM, 255);
    if (st_frac > 0) {
        float fw = 4 + (bw - 8) * (st_frac > 1 ? 1 : st_frac);
        rrect(bx + 2, by + 2, fw, bh - 4, 1,
              st_frac > 0.8f ? CP_YELLOW : MX_HEAD, st_frac > 0.8f ? CP_AMBER : MX_BRIGHT, 255, 255);
    }
}

void ui_chat_mic(int state, int level, float secs) {
    int bars = 0, tenths = 0;
    if (state == UI_MIC_REC) {
        bars = level <= 0 ? 0 : level >= 100 ? 20 : (level + 4) / 5;
        tenths = secs <= 0 ? 0 : secs >= 5.0f ? 50 : (int)(secs * 10.0f);
    }
    if (state == mic_state && bars == mic_bars && tenths == mic_tenths) return;
    mic_state = state;
    mic_bars = bars;
    mic_tenths = tenths;
    if (scr == SCR_CHAT) chat_status_draw();
}

void ui_chat_begin(UI *u) {
    scr = SCR_CHAT;
    u->hover = H_NONE;
    chat_busy = 0;
    if (mic_state != UI_MIC_IDLE) mic_state = UI_MIC_OFF;
    matrix_card("MATRIX // LLAMI_CONSTRUCT", u->model_desc ? u->model_desc : "Minueza-32M // WII");
    chat_total = content_height();
    chat_follow();
    chat_redraw();
    chat_buttons(u);
}

void ui_chat_stream(const char *piece) {
    if (!nmsg) return;
    matrix_step_gutters();
    Msg *m = &msgs[nmsg - 1];
    msg_append(m, piece);
    int total = content_height();
    if (total != chat_total || CHAT_TOP + 8 + total - chat_off > CHAT_BOT) {
        chat_total = total;
        int old = chat_off;
        chat_follow();
        if (chat_off != old) { chat_redraw(); return; }
    }
    int y = 0;
    for (int i = 0; i < nmsg - 1; i++) y += draw_msg(i, y, 0) + 12;
    int top = CHAT_TOP + 8 + y - chat_off - 4;
    if (top < CHAT_TOP) top = CHAT_TOP;
    paint_matrix_region(CX + 2, top, CX + CW - 2, CHAT_BOT, 1);
    gfx_clip(CHAT_TOP, CHAT_BOT);
    draw_msg(nmsg - 1, y, 1);
    gfx_clip(0, GH);
}

void ui_chat_status(UI *u, const char *text, float mem_frac) {
    (void)u;
    snprintf(st_text, sizeof st_text, "%s", text);
    st_frac = mem_frac;
    if (mic_state != UI_MIC_REC && mic_state != UI_MIC_SEND) chat_status_draw();
}

void ui_chat_card(const char *title, const char *source, int ms, const char *body) {
    Msg *m = msg_new(3);
    snprintf(m->title, sizeof m->title, "%s", title);
    snprintf(m->source, sizeof m->source, "%s", source ? source : "");
    m->ms = ms;
    msg_append(m, body ? body : "");
    while (m->len && (m->text[m->len - 1] == '\n' || m->text[m->len - 1] == ' ')) m->text[--m->len] = 0;
    if (scr != SCR_CHAT) return;
    chat_total = content_height();
    chat_follow();
    chat_redraw();
}

void ui_chat_set_hover(UI *u, int hover, int busy) {
    if (hover == u->hover && busy == chat_busy) return;
    u->hover = hover;
    chat_busy = busy;
    chat_buttons(u);
}

int ui_chat_scroll(int lines) {
    int maxo = chat_total - chat_view();
    if (maxo < 0) maxo = 0;
    int o = chat_off + lines * CLH;
    if (o < 0) o = 0;
    if (o > maxo) o = maxo;
    if (o == chat_off) return 0;
    chat_off = o;
    chat_redraw();
    return 1;
}

// ------------------------------------------------------------------ scrolling text pane (tool and vision results)
#define PLH 16
typedef struct { char *text; int len, lines, off, maxw, oom; } Pane;

static void pane_set(Pane *p, const char *text, int maxw) {
    free(p->text);
    memset(p, 0, sizeof *p);
    p->maxw = maxw;
    if (!text) text = "";
    char *o = malloc(strlen(text) + 1);
    if (!o) { p->oom = 1; return; }
    char a[3];
    while (*text) {
        int n = ascii_next(&text, a);
        for (int i = 0; i < n; i++) o[p->len++] = a[i];
    }
    while (p->len && (o[p->len - 1] == '\n' || o[p->len - 1] == ' ')) p->len--;
    o[p->len] = 0;
    p->text = o;
    if (!p->len) return;
    int pos = 0, n;
    do { pos = wrap_next(&font_small, o, p->len, pos, maxw, &n); p->lines++; } while (pos >= 0);
}

static void pane_draw(const Pane *p, int x, int y, int w, int rows, const char *empty) {
    paint_matrix_region(x, y, x + w, y + rows * PLH, 1);
    if (p->oom) empty = "Not enough memory to show this result.";
    if (!p->len) { draw_text(&font_small, x + 8, y + 13, MX_BRIGHT, 255, empty); return; }
    int pos = 0, n;
    for (int k = 0; pos >= 0 && k < p->off + rows; k++) {
        int st = pos;
        pos = wrap_next(&font_small, p->text, p->len, pos, p->maxw, &n);
        if (k >= p->off) draw_textn(&font_small, x + 8, y + 13 + (k - p->off) * PLH, MX_HEAD, 255, p->text + st, n);
    }
    if (p->lines > rows) {
        int view = rows * PLH - 4, th = view * rows / p->lines;
        if (th < 16) th = 16;
        fill_rect(x + w - 9, y + 2, 5, view, 0x06240F);
        fill_rect(x + w - 9, y + 2 + (view - th) * p->off / (p->lines - rows), 5, th, MX_BRIGHT);
    }
}

static int pane_scroll(Pane *p, int rows, int lines) {
    int maxo = p->lines > rows ? p->lines - rows : 0;
    if (lines > maxo) lines = maxo;
    if (lines < -maxo) lines = -maxo;
    int o = p->off + lines;
    o = o < 0 ? 0 : o > maxo ? maxo : o;
    if (o == p->off) return 0;
    p->off = o;
    return 1;
}

// Restore the Cyberdeck card body gradient under a widget.
static void card_fill(int x, int y, int w, int h) {
    for (int j = y; j < y + h; j++)
        fill_rect(x, j, w, 1, mix(CP_PANEL, CP_VOID, (int)((j + 0.5f - CY) / CH * 255)));
}

// ------------------------------------------------------------------ tools (Cyberdeck cards, Matrix result panel)
#define NTOOLS 7
#define TC_W 188
#define TC_H 36
#define TS_Y 72
#define TR_X 30
#define TR_Y 236
#define TR_W 580
#define TR_H 158
#define TR_ROWS 7
static int tl_sel, tl_hover = H_NONE;
static char tl_sub[NTOOLS][32], tl_nic[24];
static int tl_rtt = -1, tl_online, tl_needle;
static Pane tl_pane;
static char tl_title[64], tl_source[16];

static void tool_rect(int i, int *x, int *y) {
    *x = 30 + (i % 3) * (TC_W + 8);
    *y = 96 + (i / 3) * (TC_H + 8);
}

static void tool_icon(int i, int x, int y, uint32_t c) {  // 24 x 24
    float fx = (float)x, fy = (float)y;
    if (i == 0) {
        for (int k = 0; k < 4; k++) fill_rect(x + 1 + k * 6, y + 16 - k * 5, 4, 6 + k * 5, c);
    } else if (i == 1) {
        rrect_stroke(fx + 3, fy + 1, 18, 22, 2, 1.6f, c, 255);
        for (int k = 0; k < 4; k++) fill_rect(x + 7, y + 6 + k * 4, k == 3 ? 6 : 10, 1, c);
    } else if (i == 2) {
        rrect_stroke(fx + 3, fy + 1, 18, 22, 2, 1.6f, c, 255);
        fill_rect(x + 7, y + 5, 10, 4, c);
        for (int k = 0; k < 6; k++) fill_rect(x + 7 + (k % 3) * 4, y + 12 + (k / 3) * 4, 2, 2, c);
    } else if (i == 3) {
        rrect_stroke(fx + 2, fy + 3, 20, 20, 10, 1.8f, c, 255);
        fill_rect(x + 10, y, 4, 3, c);
        fill_rect(x + 11, y + 7, 2, 7, c);
        fill_rect(x + 11, y + 12, 6, 2, c);
    } else if (i == 4) {
        rrect_stroke(fx, fy + 4, 24, 16, 8, 1.8f, c, 255);
        circle(fx + 12, fy + 12, 4, c, c, 255);
    } else if (i == 5) {
        rrect(fx + 8, fy + 1, 8, 13, 4, c, c, 255, 255);
        fill_rect(x + 4, y + 10, 2, 6, c);
        fill_rect(x + 18, y + 10, 2, 6, c);
        fill_rect(x + 4, y + 16, 16, 2, c);
        fill_rect(x + 11, y + 18, 2, 4, c);
        fill_rect(x + 7, y + 22, 10, 2, c);
    } else {
        rrect_stroke(fx + 3, fy + 4, 18, 16, 2, 1.6f, c, 255);
        fill_rect(x + 7, y + 8, 10, 2, c);
        fill_rect(x + 7, y + 12, 10, 2, c);
        fill_rect(x + 7, y + 16, 6, 2, c);
    }
}

static void draw_tool(int i, int hover) {
    static const char *const name[NTOOLS] = {"System status", "Notes", "Calculator", "Timer", "Vision", "Voice", "NAND vault"};
    static const uint32_t acc[NTOOLS] = {CP_CYAN, CP_YELLOW, CP_GREEN, CP_AMBER, CP_VIOLET, CP_CORAL, CP_COBALT};
    int x, y, sel = i == tl_sel, hot = hover == H_TOOL0 + i;
    tool_rect(i, &x, &y);
    card_fill(x - 4, y - 4, TC_W + 8, TC_H + 8);
    rrect((float)x, (float)y, TC_W, TC_H, 5, sel || hot ? 0x1A2444 : 0x10162B, 0x080B16, 255, 255);
    rrect_stroke((float)x, (float)y, TC_W, TC_H, 5, sel ? 2.4f : 1.4f, sel ? CP_YELLOW : hot ? CP_CYAN : mix(CP_BORDER, acc[i], 130), 255);
    fill_rect(x + 3, y + 6, 3, TC_H - 12, acc[i]);
    tool_icon(i, x + 13, y + 10, acc[i]);
    draw_text(&font_btn, x + 46, y + 16, sel ? CP_YELLOW : CP_FG, 255, name[i]);
    char t[32];
    fit_text(&font_small, tl_sub[i], TC_W - 52, t, sizeof t);
    draw_text(&font_small, x + 46, y + 31, CP_SILVER, 255, t);
    if (sel) corner_ticks(x - 3, y - 3, TC_W + 6, TC_H + 6, 8, CP_CYAN);
}

static void fmt_mem(uint32_t b, char *out, size_t cap) {
    uint32_t k = b / 1024;
    if (k < 1000) snprintf(out, cap, "%uK", (unsigned)k);
    else if (k < 100u * 1024u) snprintf(out, cap, "%.1fM", k / 1024.0);
    else snprintf(out, cap, "%uM", (unsigned)(k / 1024));
}

static void draw_strip(void) {
    card_fill(30, TS_Y, 580, 21);
    rrect(30, TS_Y, 580, 20, 4, 0x05070D, 0x090C18, 255, 255);
    rrect_stroke(30, TS_Y, 580, 20, 4, 1.0f, CP_BORDER, 255);
    int b = TS_Y + 14, cy = TS_Y + 10;
    uint32_t c = tl_online ? CP_GREEN : CP_CORAL;
    circle(41, (float)cy, 4, c, c, 255);
    draw_text(&font_small, 50, b, c, 255, tl_online ? "BRIDGE ONLINE" : "BRIDGE OFFLINE");
    char t[40], raw[40];
    snprintf(raw, sizeof raw, "NIC %s", tl_nic);
    fit_text(&font_small, raw, 144, t, sizeof t);
    draw_text(&font_small, 172, b, CP_FG, 255, t);
    if (tl_rtt < 0) strcpy(t, "RTT --");
    else snprintf(t, sizeof t, "RTT %d ms", tl_rtt);
    draw_text(&font_small, 332, b, CP_FG, 255, t);
    c = tl_needle ? CP_GREEN : CP_AMBER;
    circle(446, (float)cy, 4, c, c, 255);
    draw_text(&font_small, 455, b, c, 255, tl_needle ? "Needle v1 READY" : "Needle v1 NOT READY");
}

static void draw_result(void) {
    card_fill(TR_X - 1, TR_Y - 1, TR_W + 2, 5);  // the antialiased corners must not build up over redraws
    card_fill(TR_X - 1, TR_Y + TR_H - 4, TR_W + 2, 5);
    rrect(TR_X, TR_Y, TR_W, TR_H, 4, MX_HEADER, MX_PANEL, 255, 255);
    fill_rect(TR_X + 2, TR_Y + 23, TR_W - 4, 1, MX_MID);
    rrect_stroke(TR_X, TR_Y, TR_W, TR_H, 4, 1.4f, MX_BRIGHT, 255);
    char t[64], lines[40] = "";
    int right = TR_X + TR_W - 10;
    int shown = tl_pane.lines - tl_pane.off < TR_ROWS ? tl_pane.lines - tl_pane.off : TR_ROWS;
    if (tl_pane.lines > TR_ROWS) snprintf(lines, sizeof lines, "%d-%d/%d", tl_pane.off + 1, tl_pane.off + shown, tl_pane.lines);
    right -= text_w(&font_small, lines);
    draw_text(&font_small, right, TR_Y + 16, MX_BRIGHT, 255, lines);
    if (lines[0]) right -= 14;
    right -= text_w(&font_small, tl_source);
    draw_text(&font_small, right, TR_Y + 16, CP_YELLOW, 255, tl_source);
    fit_text(&font_btn, tl_title[0] ? tl_title : "RESULT", right - 14 - (TR_X + 10), t, sizeof t);
    draw_text(&font_btn, TR_X + 10, TR_Y + 17, MX_HEAD, 255, t);
    pane_draw(&tl_pane, TR_X + 2, TR_Y + 27, TR_W - 4, TR_ROWS, "Choose a tool. Its result appears here.");
}

static void tools_button(const UI *u, int right) {
    paint_bg(right ? 430 : 28, 422, right ? 612 : 210, 472);
    if (right) pill(436, 428, 170, 38, "A", "Run", 1, u->hover == H_ACTION);
    else pill(34, 428, 170, 38, "B", "Deck", 0, u->hover == H_BACK);
}

void ui_tools_status(const DeckHud *h) {
    char sub[NTOOLS][32] = {"", "SD:/wai/notes", "Exact arithmetic", "Countdown", "Read or describe", "", "SD, USB, or both"};
    char a[12], b[12], t[80], nic[24];
    fmt_mem(h->mem1_free, a, sizeof a);
    fmt_mem(h->mem2_free, b, sizeof b);
    snprintf(sub[0], sizeof sub[0], "M1 %s M2 %s", a, b);
    if (h->timer_fired) strcpy(sub[3], "TIME UP");
    else if (h->timer_left > 0) { fmt_clock(h->timer_left, a, sizeof a); snprintf(sub[3], sizeof sub[3], "%s left", a); }
    snprintf(sub[5], sizeof sub[5], "%s", h->mic_state && h->mic_state[0] ? h->mic_state : "Push to talk");
    for (int i = 0; i < NTOOLS; i++)
        if (strcmp(sub[i], tl_sub[i])) {
            strcpy(tl_sub[i], sub[i]);
            if (scr == SCR_TOOLS) draw_tool(i, tl_hover);
        }

    snprintf(nic, sizeof nic, "%s", h->nic && h->nic[0] ? h->nic : "--");
    int rtt = h->rtt_ms < 0 ? -1 : h->rtt_ms > 99999 ? 99999 : h->rtt_ms;
    int on = h->bridge_online != 0, nd = h->needle_ready != 0;
    if (rtt != tl_rtt || on != tl_online || nd != tl_needle || strcmp(nic, tl_nic)) {
        tl_rtt = rtt;
        tl_online = on;
        tl_needle = nd;
        strcpy(tl_nic, nic);
        if (scr == SCR_TOOLS) draw_strip();
    }

    int fps = h->fps < 0 ? 0 : h->fps > 999 ? 999 : h->fps;
    if (h->temp_c < 0) snprintf(t, sizeof t, "TEMP n/a // %d FPS", fps);
    else snprintf(t, sizeof t, "TEMP %d C // %d FPS", h->temp_c > 999 ? 999 : h->temp_c, fps);
    if (scr == SCR_TOOLS && strcmp(t, hd_info)) { strcpy(hd_info, t); draw_header(); }
}

void ui_tools_begin(UI *u, const DeckHud *h) {
    ui_tools_status(h);  // the screen is not active yet: this only stores the strings
    scr = SCR_TOOLS;
    u->hover = tl_hover = H_NONE;
    cyber_card("TOOLS // NC-Deck v2.5", "");
    ui_tools_status(h);
    draw_strip();
    for (int i = 0; i < NTOOLS; i++) draw_tool(i, H_NONE);
    draw_result();
    tools_button(u, 0);
    tools_button(u, 1);
    draw_text_c(&font_small, GW / 2, 444, CP_FG, "1: ask in your words");
    draw_text_c(&font_small, GW / 2, 460, CP_FG, "+ / -: scroll result");
}

void ui_tools_set(UI *u, int sel, int hover) {
    if (sel < 0 || sel >= NTOOLS) sel = tl_sel;
    int old = tl_sel, oh = u->hover;
    if (sel == old && hover == oh) return;
    tl_sel = sel;
    u->hover = tl_hover = hover;
    for (int i = 0; i < NTOOLS; i++) {
        int id = H_TOOL0 + i;
        if ((sel != old && (i == sel || i == old)) || (hover != oh && (id == hover || id == oh))) draw_tool(i, hover);
    }
    if ((oh == H_BACK) != (hover == H_BACK)) tools_button(u, 0);
    if ((oh == H_ACTION) != (hover == H_ACTION)) tools_button(u, 1);
}

int ui_tools_next(int sel, int dx, int dy) {
    if (sel < 0 || sel >= NTOOLS) return 0;
    int row = sel / 3, col = sel % 3;
    if (dx) {
        int start = row * 3;
        int count = NTOOLS - start;
        if (count > 3) count = 3;
        col = (col + (dx > 0 ? 1 : count - 1)) % count;
        return start + col;
    }
    if (dy) {
        row = (row + (dy > 0 ? 1 : 2)) % 3;
        int next = row * 3 + col;
        if (next >= NTOOLS) next = NTOOLS - 1;
        return next;
    }
    return sel;
}

void ui_tools_result(const char *title, const char *source, const char *text) {
    snprintf(tl_title, sizeof tl_title, "%s", title ? title : "");
    snprintf(tl_source, sizeof tl_source, "%s", source ? source : "");
    pane_set(&tl_pane, text, TR_W - 4 - 8 - 14);
    if (scr == SCR_TOOLS) draw_result();
}

int ui_tools_scroll(int lines) {
    if (!pane_scroll(&tl_pane, TR_ROWS, lines)) return 0;
    if (scr == SCR_TOOLS) draw_result();
    return 1;
}

static int nand_dest, nand_sel, nand_hover = H_NONE;
static char nand_status[320];

static void nand_card(int usb, int dest, int sel, int hover) {
    int x = usb ? 330 : 40;
    int on = (dest & (usb ? 2 : 1)) != 0;
    int foc = sel == (usb ? 1 : 0);
    int hot = hover == (usb ? H_NAND_USB : H_NAND_SD);
    card_fill(x - 4, 114, 278, 88);
    rrect((float)x, 118, 270, 80, 6, on || hot || foc ? 0x1A2444 : 0x10162B, 0x080B16, 255, 255);
    rrect_stroke((float)x, 118, 270, 80, 6, hot || foc ? 2.4f : on ? 2.0f : 1.4f,
                 hot ? CP_CYAN : foc ? CP_YELLOW : on ? CP_GREEN : CP_BORDER, 255);
    fill_rect(x + 14, 136, 18, 18, on ? CP_GREEN : CP_MUTED);
    draw_text(&font_btn, x + 44, 150, on ? CP_YELLOW : CP_FG, 255, usb ? "USB backup" : "SD backup");
    draw_text(&font_small, x + 44, 174, CP_SILVER, 255, usb ? "USB:/wai/nand-archive/" : "SD:/wai/nand-archive/");
    draw_text(&font_small, x + 14, 190, on ? CP_GREEN : CP_CORAL, 255, on ? "SELECTED" : "OFF");
    if (foc) corner_ticks(x - 3, 115, 276, 86, 8, CP_CYAN);
}

static void nand_draw_status(void) {
    card_fill(38, 218, 564, 176);
    rrect(40, 220, 560, 172, 4, MX_HEADER, MX_PANEL, 255, 255);
    fill_rect(42, 243, 556, 1, MX_MID);
    rrect_stroke(40, 220, 560, 172, 4, 1.4f, MX_BRIGHT, 255);
    draw_text(&font_btn, 50, 237, MX_HEAD, 255, "ARCHIVE STATUS");
    draw_text(&font_small, 50, 262, CP_SILVER, 255, "Copies BootMii nand.bin and keys.bin. Console NAND is not written.");
    int len = (int)strlen(nand_status), pos = 0, n;
    for (int row = 0; pos >= 0 && row < 6; row++) {
        int st = pos;
        pos = wrap_next(&font_small, nand_status, len, pos, 540, &n);
        draw_textn(&font_small, 50, 284 + row * 17, MX_HEAD, 255, nand_status + st, n);
    }
}

static void nand_button(const UI *u, int right, int sel) {
    paint_bg(right ? 430 : 28, 422, right ? 612 : 210, 472);
    if (right) {
        pill(436, 428, 170, 38, "A", "Archive", 1, u->hover == H_ACTION);
        if (sel == 2) corner_ticks(433, 425, 176, 44, 8, CP_CYAN);
    } else {
        pill(34, 428, 170, 38, "B", "Back", 0, u->hover == H_BACK);
    }
}

void ui_nand_begin(UI *u, int dest, int sel, const char *status) {
    if (sel < 0 || sel > 2) sel = 2;
    scr = SCR_NAND;
    nand_dest = dest;
    nand_sel = sel;
    nand_hover = u->hover = H_NONE;
    snprintf(nand_status, sizeof nand_status, "%s", status ? status : "");
    cyber_card("NAND VAULT // TWO BACKUPS", "Pick SD, USB, or both");
    nand_card(0, dest, sel, H_NONE);
    nand_card(1, dest, sel, H_NONE);
    nand_draw_status();
    nand_button(u, 0, sel);
    nand_button(u, 1, sel);
}

void ui_nand_set(UI *u, int dest, int sel, int hover, const char *status) {
    if (sel < 0 || sel > 2) sel = nand_sel;
    int old_dest = nand_dest, old_sel = nand_sel, old_hov = nand_hover;
    nand_dest = dest;
    nand_sel = sel;
    nand_hover = hover;
    u->hover = hover;
    if (status && strcmp(status, nand_status)) {
        snprintf(nand_status, sizeof nand_status, "%s", status);
        if (scr == SCR_NAND) nand_draw_status();
    }
    if (scr != SCR_NAND) return;
    if (dest != old_dest || sel != old_sel || hover != old_hov) {
        if (dest != old_dest || sel == 0 || old_sel == 0 || hover == H_NAND_SD || old_hov == H_NAND_SD)
            nand_card(0, dest, sel, hover);
        if (dest != old_dest || sel == 1 || old_sel == 1 || hover == H_NAND_USB || old_hov == H_NAND_USB)
            nand_card(1, dest, sel, hover);
        if ((old_hov == H_BACK) != (hover == H_BACK)) nand_button(u, 0, sel);
        if ((old_hov == H_ACTION) != (hover == H_ACTION) || (old_sel == 2) != (sel == 2))
            nand_button(u, 1, sel);
    }
}

int ui_nand_next(int sel, int dx, int dy) {
    if (sel < 0 || sel > 2) sel = 0;
    if (dx) return (sel + (dx > 0 ? 1 : 2)) % 3;
    if (dy) return sel < 2 ? 2 : 0;
    return sel;
}

// ------------------------------------------------------------------ sketch (Matrix whiteboard)
#define SK_BY 435
#define SK_BH 26
enum { SK_DRAW, SK_ERASE, SK_SEND, SK_CLEAR, SK_BACK, SK_NBTN };
static const int sk_hit[SK_NBTN] = {H_NONE, H_NONE, H_ACTION, H_CLEAR, H_BACK};
static const char *const sk_label[SK_NBTN] = {"Draw", "Erase", "Send", "Clear", "Back"};
static const uint32_t sk_rgb[16] = {
    0x020904, 0xDCFFE4, MX_BRIGHT, CP_CYAN, CP_YELLOW, CP_RED, CP_VIOLET, CP_AMBER,
    CP_COBALT, CP_CORAL, 0xFFFFFF, MX_MID, CP_CYAN_DIM, CP_SILVER, CP_MUTED, 0xFF7A1A,
};
static uint8_t *sk_cv;
static int sk_tool;
static char sk_text[64];

static void sk_btn(int i, int *x, int *w) {
    int px = 20;
    for (int k = 0; k < i; k++) px += text_w(&font_btn, sk_label[k]) + 44;
    *x = px;
    *w = text_w(&font_btn, sk_label[i]) + 38;
}

// Screen color of one pixel: grid lines show only through the background and never enter the index buffer.
static inline uint32_t sk_color(int x, int y, int idx) {
    if (idx) return sk_rgb[idx & 15];
    return (x % 40 == 0 || y % 40 == 0) ? 0x0B3517 : sk_rgb[0];
}

static void sk_paint(void) {
    for (int y = 0; y < SKETCH_H; y++) {
        uint32_t *row = gfx_cv + y * GW;
        const uint8_t *src = sk_cv ? sk_cv + y * GW : NULL;
        for (int x = 0; x < GW; x++) row[x] = sk_color(x, y, src ? src[x] : 0);
    }
    gfx_mark(0, 0, GW, SKETCH_H);
}

static void sk_draw_btn(const UI *u, int i) {
    static const char *const key[SK_NBTN] = {"A", "B", "1", "2", "-"};
    int x, w;
    sk_btn(i, &x, &w);
    fill_rect(x - 2, SK_BY - 2, w + 4, SK_BH + 4, MX_PANEL);
    int active = (i == SK_DRAW && sk_tool == 0) || (i == SK_ERASE && sk_tool == 1);
    pill((float)x, SK_BY, (float)w, SK_BH, key[i], sk_label[i], active, sk_hit[i] != H_NONE && u->hover == sk_hit[i]);
}

static void sk_draw_status(void) {
    int x, w;
    sk_btn(SK_NBTN - 1, &x, &w);
    x += w + 10;
    fill_rect(x, SK_BY - 2, GW - x, SK_BH + 4, MX_PANEL);
    char t[64];
    fit_text(&font_small, sk_text, GW - 20 - x, t, sizeof t);
    draw_text(&font_small, x, SK_BY + 17, MX_HEAD, 255, t);
}

void ui_sketch_begin(UI *u, uint8_t *canvas) {
    scr = SCR_SKETCH;
    sk_cv = canvas;
    sk_tool = 0;
    u->hover = H_NONE;
    snprintf(sk_text, sizeof sk_text, "Draw, then send");
    sk_paint();
    fill_rect(0, SKETCH_H, GW, GH - SKETCH_H, MX_PANEL);
    fill_rect(0, SKETCH_H, GW, 2, MX_BRIGHT);
    for (int i = 0; i < SK_NBTN; i++) sk_draw_btn(u, i);
    sk_draw_status();
}

void ui_sketch_set(UI *u, int hover, int tool) {
    int oh = u->hover, ot = sk_tool;
    u->hover = hover;
    sk_tool = tool != 0;
    for (int i = 0; i < SK_NBTN; i++) {
        int hit = sk_hit[i];
        if (i < SK_SEND ? sk_tool != ot : (hit == oh) != (hit == hover)) sk_draw_btn(u, i);
    }
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// A thick round-ended line is convex, so every row is one span: the union of both end discs and the body.
void ui_sketch_stroke(int x0, int y0, int x1, int y1, int color, int radius) {
    x0 = clampi(x0, -2000, 4000);
    y0 = clampi(y0, -2000, 4000);
    x1 = clampi(x1, -2000, 4000);
    y1 = clampi(y1, -2000, 4000);
    radius = clampi(radius, 0, 64);
    color &= 15;
    float r = radius + 0.5f, dx = (float)(x1 - x0), dy = (float)(y1 - y0);
    float len = sqrtf(dx * dx + dy * dy), nx = 0, ny = 0;
    if (len > 0) { nx = -dy / len * r; ny = dx / len * r; }
    const float qx[4] = {x0 + nx, x1 + nx, x1 - nx, x0 - nx}, qy[4] = {y0 + ny, y1 + ny, y1 - ny, y0 - ny};
    int bx0 = clampi((x0 < x1 ? x0 : x1) - radius, 0, GW), bx1 = clampi((x0 > x1 ? x0 : x1) + radius + 1, 0, GW);
    int by0 = clampi((y0 < y1 ? y0 : y1) - radius, 0, SKETCH_H), by1 = clampi((y0 > y1 ? y0 : y1) + radius + 1, 0, SKETCH_H);
    if (bx0 >= bx1 || by0 >= by1) return;
    int show = scr == SCR_SKETCH;
    for (int y = by0; y < by1; y++) {
        float lo = 1e6f, hi = -1e6f, fy = (float)y;
        for (int k = 0; k < 2; k++) {
            float d = fy - (k ? y1 : y0), h2 = r * r - d * d;
            if (h2 < 0) continue;
            float h = sqrtf(h2), cx = (float)(k ? x1 : x0);
            if (cx - h < lo) lo = cx - h;
            if (cx + h > hi) hi = cx + h;
        }
        for (int k = 0; k < 4; k++) {
            float ax = qx[k], ay = qy[k], ex = qx[(k + 1) & 3] - ax, ey = qy[(k + 1) & 3] - ay;
            if ((fy < ay && fy < ay + ey) || (fy > ay && fy > ay + ey) || fabsf(ey) < 1e-4f) continue;
            float x = ax + ex * (fy - ay) / ey;
            if (x < lo) lo = x;
            if (x > hi) hi = x;
        }
        if (hi < lo) continue;
        int xs = clampi((int)ceilf(lo), bx0, bx1), xe = clampi((int)floorf(hi) + 1, bx0, bx1);
        for (int x = xs; x < xe; x++) {
            if (sk_cv) sk_cv[y * GW + x] = (uint8_t)color;
            if (show) gfx_cv[y * GW + x] = sk_color(x, y, color);
        }
    }
    if (show) gfx_mark(bx0, by0, bx1 - bx0, by1 - by0);
}

void ui_sketch_clear(void) {
    if (sk_cv) memset(sk_cv, 0, GW * GH);
    if (scr == SCR_SKETCH) sk_paint();
}

int ui_sketch_palette(uint8_t rgb[48]) {
    for (int i = 0; i < 16; i++) {
        rgb[i * 3] = (uint8_t)(sk_rgb[i] >> 16);
        rgb[i * 3 + 1] = (uint8_t)(sk_rgb[i] >> 8);
        rgb[i * 3 + 2] = (uint8_t)sk_rgb[i];
    }
    return 16;
}

void ui_sketch_status(const char *text) {
    if (!strncmp(text, sk_text, sizeof sk_text - 1)) return;
    snprintf(sk_text, sizeof sk_text, "%s", text);
    if (scr == SCR_SKETCH) sk_draw_status();
}

// ------------------------------------------------------------------ vision (file list, preview, result)
#define VL_X 30
#define VL_Y 72
#define VL_W 282
#define VL_RH 21
#define VL_ROWS 10
#define VP_X 322
#define VP_Y 72
#define VR_X 30
#define VR_Y 294
#define VR_W 580
#define VR_ROWS 6
#define VB_W 137
#define VB_X(i) (34 + (i) * (VB_W + 8))
static const int vis_hit[4] = {H_ACTION, H_OCR, H_SCENE, H_BACK};
static const char *const *vis_names;
static int vis_n, vis_sel, vis_top;
static Pane vis_pane;

static void vis_row(int i, int hover) {
    int y = VL_Y + 3 + (i - vis_top) * VL_RH;
    if (i < vis_top || i >= vis_top + VL_ROWS) return;
    int sel = i == vis_sel && i < vis_n, hot = i < vis_n && hover == H_FILE0 + i;
    fill_rect(VL_X + 3, y, VL_W - 15, VL_RH, sel ? CP_YELLOW : hot ? 0x1C294C : (i & 1) ? 0x0A0D18 : 0x070912);
    if (i >= vis_n) return;
    char t[64], name[260], a[3];
    int k = 0;
    for (const char *p = vis_names[i]; p && *p && k < (int)sizeof name - 4;) {
        int n = ascii_next(&p, a);
        for (int j = 0; j < n; j++) name[k++] = a[j];
    }
    name[k] = 0;
    fit_name(&font_small, name, VL_W - 15 - 18, t, sizeof t);
    draw_text(&font_small, VL_X + 13, y + 15, sel ? CP_VOID : hot ? CP_CYAN : CP_FG, 255, t);
}

static void vis_list(int hover) {
    fill_rect(VL_X + 3, VL_Y + 3, VL_W - 6, VL_ROWS * VL_RH, 0x070912);
    if (!vis_n) {
        draw_text_c(&font_small, VL_X + VL_W / 2, VL_Y + 98, CP_AMBER, "No images in SD:/wai/images");
        draw_text_c(&font_small, VL_X + VL_W / 2, VL_Y + 120, CP_SILVER, "Add PNG or BMP files");
        return;
    }
    for (int i = vis_top; i < vis_top + VL_ROWS; i++) vis_row(i, hover);
    if (vis_n > VL_ROWS) {
        int view = VL_ROWS * VL_RH - 4, th = view * VL_ROWS / vis_n;
        if (th < 16) th = 16;
        fill_rect(VL_X + VL_W - 10, VL_Y + 5, 5, view, CP_BORDER);
        fill_rect(VL_X + VL_W - 10, VL_Y + 5 + (view - th) * vis_top / (vis_n - VL_ROWS), 5, th, CP_CYAN);
    }
}

static void vis_button(const UI *u, int i) {
    static const char *const key[4] = {"A", "1", "2", "B"}, *const label[4] = {"Preview", "Read text", "Describe", "Back"};
    paint_bg(VB_X(i) - 4, 424, VB_X(i) + VB_W + 4, 471);
    pill((float)VB_X(i), 428, VB_W, 38, key[i], label[i], i == 0 && vis_n, u->hover == vis_hit[i]);
}

static void vis_show(void) {  // keep the selection inside the visible rows
    if (vis_sel < vis_top) vis_top = vis_sel;
    if (vis_sel >= vis_top + VL_ROWS) vis_top = vis_sel - VL_ROWS + 1;
}

static void vis_count(char *t, size_t cap) {
    if (vis_n) snprintf(t, cap, "IMAGE %d/%d", vis_sel + 1, vis_n);
    else snprintf(t, cap, "0 IMAGES");
}

static void vis_result(void) {
    pane_draw(&vis_pane, VR_X + 2, VR_Y + 2, VR_W - 4, VR_ROWS,
              vis_n ? "Choose an image, then read its text or describe it." : "Copy images to the SD card, then open this screen again.");
}

void ui_vision_begin(UI *u, const char *const *names, int n, int sel) {
    scr = SCR_VISION;
    u->hover = H_NONE;
    vis_names = names;
    vis_n = names && n > 0 ? n : 0;
    vis_sel = clampi(sel, 0, vis_n ? vis_n - 1 : 0);
    vis_top = 0;
    vis_show();
    char t[40];
    vis_count(t, sizeof t);
    cyber_card("VISION // SD:/wai/images", t);
    rrect(VL_X, VL_Y - 2, VL_W, VIS_PREV_H + 4, 4, 0x070912, 0x070912, 255, 255);
    rrect_stroke(VL_X, VL_Y - 2, VL_W, VIS_PREV_H + 4, 4, 1.4f, CP_CYAN_DIM, 255);
    vis_list(H_NONE);
    rrect_stroke(VP_X - 2, VP_Y - 2, VIS_PREV_W + 4, VIS_PREV_H + 4, 2, 1.4f, CP_CYAN_DIM, 255);
    ui_vision_preview(NULL, NULL);
    rrect(VR_X, VR_Y, VR_W, VR_ROWS * PLH + 4, 4, MX_PANEL, MX_PANEL, 255, 255);
    rrect_stroke(VR_X, VR_Y, VR_W, VR_ROWS * PLH + 4, 4, 1.4f, MX_BRIGHT, 255);
    pane_set(&vis_pane, "", VR_W - 4 - 8 - 14);
    vis_result();
    for (int i = 0; i < 4; i++) vis_button(u, i);
}

void ui_vision_set(UI *u, int sel, int hover) {
    int os = vis_sel, oh = u->hover, ot = vis_top;
    if (sel < 0 || sel >= vis_n) sel = vis_sel;
    if (sel == os && hover == oh) return;
    vis_sel = sel;
    u->hover = hover;
    vis_show();
    if (vis_top != ot) vis_list(hover);
    else if (sel != os || hover != oh) {
        int rows[4] = {os, sel, oh - H_FILE0, hover - H_FILE0};
        for (int k = 0; k < 4; k++) {
            int dup = rows[k] < 0 || rows[k] >= vis_n;
            for (int j = 0; j < k; j++) dup |= rows[j] == rows[k];
            if (!dup) vis_row(rows[k], hover);
        }
    }
    for (int i = 0; i < 4; i++)
        if ((oh == vis_hit[i]) != (hover == vis_hit[i])) vis_button(u, i);
    if (sel != os) { vis_count(hd_info, sizeof hd_info); draw_header(); }
}

void ui_vision_preview(const uint32_t *px, const char *note) {
    if (scr != SCR_VISION) return;
    if (px) {
        for (int y = 0; y < VIS_PREV_H; y++) {
            uint32_t *row = gfx_cv + (VP_Y + y) * GW + VP_X;
            for (int x = 0; x < VIS_PREV_W; x++) row[x] = px[y * VIS_PREV_W + x] & 0xFFFFFF;
        }
        gfx_mark(VP_X, VP_Y, VIS_PREV_W, VIS_PREV_H);
        return;
    }
    fill_rect(VP_X, VP_Y, VIS_PREV_W, VIS_PREV_H, 0x05070D);
    corner_ticks(VP_X + 10, VP_Y + 10, VIS_PREV_W - 20, VIS_PREV_H - 20, 16, CP_CYAN_DIM);
    char lines[4][64], t[64];
    int n = wrap(&font_small, note ? note : vis_n ? "Press A for a preview" : "No preview", VIS_PREV_W - 40, lines, 4);
    for (int k = 0; k < n; k++) {
        fit_text(&font_small, lines[k], VIS_PREV_W - 40, t, sizeof t);
        draw_text_c(&font_small, VP_X + VIS_PREV_W / 2, VP_Y + VIS_PREV_H / 2 + 5 + k * 18 - (n - 1) * 9, note ? CP_AMBER : CP_SILVER, t);
    }
}

void ui_vision_result(const char *text) {
    pane_set(&vis_pane, text, VR_W - 4 - 8 - 14);
    if (scr == SCR_VISION) vis_result();
}

int ui_vision_scroll(int lines) {
    if (!pane_scroll(&vis_pane, VR_ROWS, lines)) return 0;
    if (scr == SCR_VISION) vis_result();
    return 1;
}

int ui_hit(int x, int y) {
    if (scr == SCR_HOME) {
        for (int i = 0; i < NTILES; i++) {
            if (i == TILE_CONT && !(g_chat_mode && g_has_chat)) continue;
            int tx0, ty0;
            tile_rect(i, &tx0, &ty0);
            if (x >= tx0 && x < tx0 + TW && y >= ty0 && y < ty0 + TH) return i;
        }
        for (int b = 0; b < 2; b++) {
            float dx = x - bub_x[b], dy = y - BUB_Y;
            if (dx * dx + dy * dy < BUB_R * BUB_R) return b ? H_MODEL : H_TEMP;
        }
    } else if (scr == SCR_SKETCH) {
        if (y >= SK_BY && y < SK_BY + SK_BH)
            for (int i = SK_SEND; i < SK_NBTN; i++) {
                int bx, bw;
                sk_btn(i, &bx, &bw);
                if (x >= bx && x < bx + bw) return sk_hit[i];
            }
    } else if (scr == SCR_VISION) {
        if (y >= 428 && y < 466)
            for (int i = 0; i < 4; i++)
                if (x >= VB_X(i) && x < VB_X(i) + VB_W) return vis_hit[i];
        if (x >= VL_X + 3 && x < VL_X + VL_W - 12 && y >= VL_Y + 3 && y < VL_Y + 3 + VL_ROWS * VL_RH) {
            int i = vis_top + (y - VL_Y - 3) / VL_RH;
            if (i < vis_n) return H_FILE0 + i;
        }
    } else if (scr == SCR_STORY || scr == SCR_INPUT || scr == SCR_CHAT || scr == SCR_TOOLS || scr == SCR_NAND) {
        if (scr == SCR_TOOLS)
            for (int i = 0; i < NTOOLS; i++) {
                int bx, by;
                tool_rect(i, &bx, &by);
                if (x >= bx && x < bx + TC_W && y >= by && y < by + TC_H) return H_TOOL0 + i;
            }
        if (scr == SCR_NAND) {
            if (x >= 40 && x < 310 && y >= 118 && y < 198) return H_NAND_SD;
            if (x >= 330 && x < 600 && y >= 118 && y < 198) return H_NAND_USB;
        }
        if (y >= 428 && y < 468) {
            if (x >= 34 && x < 204) return H_BACK;
            if (x >= 436 && x < 606) return H_ACTION;
        }
        if (scr == SCR_INPUT)
            for (int i = 0; i < NK; i++) {
                float kx, ky, kw;
                key_rect(i, &kx, &ky, &kw);
                if (x >= kx && x < kx + kw && y >= ky && y < ky + KH) return H_KEY + i;
            }
    }
    return H_NONE;
}
