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

enum { SCR_LOADING, SCR_HOME, SCR_STORY, SCR_INPUT, SCR_CHAT };
static int scr;

static int is_matrix_scr(void) { return scr == SCR_STORY || scr == SCR_CHAT; }

// ------------------------------------------------------------------ Cyberdeck vector HUD backdrop
static uint32_t cyber_bg[GW * GH];
static int cyber_bg_ready = 0;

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

static void build_cyber_bg(void) {
    if (cyber_bg_ready) return;
    cyber_bg_ready = 1;

    // 1. Night City obsidian gradient + subtle CRT scanlines
    for (int y = 0; y < GH; y++) {
        uint32_t base = mix(CP_BG_TOP, CP_BG_BOT, y * 255 / (GH - 1));
        if (y & 1) base = mix(base, 0x000000, 42);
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
        const uint32_t *bg = cyber_bg + y * GW;
        if (scr == SCR_LOADING) {
            memcpy(row + x0, bg + x0, (size_t)(x1 - x0) * 4);
            continue;
        }
        uint32_t deck = mix(0x0D1224, 0x060811, (int)(smooth(360, GH, (float)y) * 255));
        if (y & 1) deck = mix(deck, 0x000000, 36);
        for (int x = x0; x < x1; x++) {
            float d = (y + 0.5f) - edge_y[x];
            uint32_t c = bg[x];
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
static int wrap(const Font *f, const char *s, int maxw, char out[][64], int maxlines) {
    int n = 0;
    char line[64] = "";
    while (*s && n < maxlines) {
        const char *e = s;
        while (*e && *e != ' ') e++;
        char cand[64];
        snprintf(cand, sizeof cand, "%s%s%.*s", line, line[0] ? " " : "", (int)(e - s), s);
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
        draw_text_c(&font_small, GW / 2, 86, CP_CYAN, "NC-OS // NEURAL BREACH DECK // GEKKO-750CL");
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
    draw_text_c(&font_big, GW / 2, (int)cy + 46, CP_FG, title);
    if (sub) draw_text_c(&font_small, GW / 2, (int)cy + 72, CP_CYAN, sub);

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
#define TH 86
#define TGAP 16
#define TX0 24
#define TY0 22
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
        int lh = 15, top = y + 22 + (TH - 26 - n * lh) / 2 + 12;
        for (int k = 0; k < n; k++)
            text_glow(&font_tile, x + (TW - text_w(&font_tile, lines[k])) / 2, top + k * lh,
                      selected ? CP_YELLOW : CP_FG, acc, lines[k]);
        rrect_stroke(x, y, TW, TH, 6, selected ? 2.6f : 1.2f, selected ? CP_YELLOW : mix(CP_BORDER, acc, 110), 255);
    } else if (i == TILE_CONT && g_chat_mode && g_has_chat) {
        rrect(x, y, TW, TH, 6, selected ? 0x0B2418 : 0x06160E, 0x030B06, 255, 255);
        fill_rect(x + 2, y + 2, TW - 4, 4, MX_BRIGHT);
        float bx = x + TW * 0.5f - 28, by = y + 14;
        rrect(bx, by, 34, 19, 3, 0x041709, 0x020A04, 255, 255);
        rrect_stroke(bx, by, 34, 19, 3, 1.2f, MX_MID, 255);
        rrect(bx + 22, by + 12, 34, 19, 3, MX_BRIGHT, MX_MID, 255, 255);
        draw_text_c(&font_tile, x + TW / 2, y + TH - 12, selected ? CP_YELLOW : MX_BRIGHT, "RESUME MATRIX");
        rrect_stroke(x, y, TW, TH, 6, selected ? 2.6f : 1.4f, selected ? CP_YELLOW : MX_BRIGHT, 255);
    } else if (i == TILE_TYPE) {
        rrect(x, y, TW, TH, 6, selected ? 0x18213D : 0x0F1529, 0x080B16, 255, 255);
        fill_rect(x + 2, y + 2, TW - 4, 4, CP_YELLOW);
        float kx = x + TW * 0.5f - 34, ky = y + 14;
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
    } else {
        // Offline telemetry grille slot
        rrect(x, y, TW, TH, 6, 0x080B14, 0x05070D, 255, 255);
        rrect_stroke(x, y, TW, TH, 6, 1.0f, 0x151B2E, 255);
        for (int k = 0; k < 4; k++) fill_rect(x + 12, y + 18 + k * 15, TW - 24, 1, 0x13192B);
        fill_rect(x + 12, y + 18, 22, 2, CP_RED);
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
    else snprintf(big, sizeof big, "%s", u->model_badge);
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
    int h12 = u->hour % 12 == 0 ? 12 : u->hour % 12;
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
    seg_digit(x, y, dw, dh, t, u->min / 10, c);
    x += dw + gap;
    seg_digit(x, y, dw, dh, t, u->min % 10, c);
    x += dw + 6;
    draw_text(&font_small, (int)x, (int)(y + dh), CP_CYAN, 255, u->hour < 12 ? "AM" : "PM");
    static const char *wd[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    char date[40];
    snprintf(date, sizeof date, "%s %02d/%02d // NC-DECK", wd[u->wday % 7], u->mon, u->mday);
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
    char hint[160];
    snprintf(hint, sizeof hint,
             u->n_models > 1 ? "%s  //  [MODEL] or [2] swap  //  [+/-] temp"
                             : "%s  //  Point or D-Pad + [A]  //  [+/-] temp",
             u->model_desc);
    draw_text_c(&font_small, GW / 2, 341, CP_FG, hint);
    draw_bubble(u, 0, u->hover == H_TEMP || u->sel == H_TEMP);
    draw_bubble(u, 1, u->hover == H_MODEL || u->sel == H_MODEL);
    draw_clock(u);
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

    int infow = text_w(&font_small, info);
    int maxw = CW - 48 - infow - 20;
    char t[160];
    snprintf(t, sizeof t, "%s", title);
    if (text_w(&font_title, t) > maxw) {
        int n = (int)strlen(t);
        while (n > 0) {
            snprintf(t, sizeof t, "%.*s...", n, title);
            if (text_w(&font_title, t) <= maxw) break;
            n--;
        }
    }
    text_glow(&font_title, CX + 20, CY + 34, CP_YELLOW, CP_RED, t);
    draw_text(&font_small, CX + CW - 18 - infow, CY + 33, CP_CYAN, 255, info);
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

    int infow = text_w(&font_small, info);
    int maxw = CW - 48 - infow - 24;
    char raw_t[176], t[176];
    snprintf(raw_t, sizeof raw_t, "> %s", title);
    snprintf(t, sizeof t, "%s", raw_t);
    if (text_w(&font_title, t) > maxw) {
        int n = (int)strlen(raw_t);
        while (n > 0) {
            snprintf(t, sizeof t, "%.*s...", n, raw_t);
            if (text_w(&font_title, t) <= maxw) break;
            n--;
        }
    }
    text_glow(&font_title, CX + 16, CY + 34, MX_HEAD, MX_BRIGHT, t);
    draw_text(&font_small, CX + CW - 16 - infow, CY + 33, MX_BRIGHT, 255, info);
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
        while (end < len) {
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
typedef struct { int role; char *text; int len, cap; } Msg;
static Msg msgs[MAXMSG];
static int nmsg, chat_off, chat_total;

void ui_chat_clear(void) {
    for (int i = 0; i < nmsg; i++) free(msgs[i].text);
    nmsg = 0;
    chat_off = 0;
}
int ui_chat_count(void) { return nmsg; }

static void msg_append(Msg *m, const char *s) {
    for (; *s; s++) {
        char ch = *s;
        if (ch == '*' || ch == '#' || ch == '\r') continue;
        if ((unsigned char)ch >= 0x80) continue;
        if (ch == '\n' && (m->len == 0 || m->text[m->len - 1] == '\n')) continue;
        if (ch == ' ' && (m->len == 0 || m->text[m->len - 1] == '\n')) continue;
        if (m->len + 2 > m->cap) {
            m->cap = m->cap ? m->cap * 2 : 128;
            m->text = realloc(m->text, (size_t)m->cap);
        }
        m->text[m->len++] = ch;
        m->text[m->len] = 0;
    }
}

void ui_chat_add(int role, const char *text) {
    if (nmsg == MAXMSG) {
        free(msgs[0].text);
        memmove(msgs, msgs + 1, sizeof(Msg) * (MAXMSG - 1));
        nmsg--;
    }
    Msg *m = &msgs[nmsg++];
    memset(m, 0, sizeof *m);
    m->role = role;
    m->text = malloc(1);
    m->text[0] = 0;
    m->cap = 1;
    msg_append(m, text);
}

static int msg_lines(const Msg *m, int maxw, int *st, int *ln, int maxl) {
    int n = 0, i = 0, len = m->len;
    const char *t = m->text;
    while (i <= len && n < maxl) {
        int line_start = i, last_sp = -1, w16 = 0, j = i;
        while (j < len && t[j] != '\n') {
            unsigned char c = (unsigned char)t[j];
            w16 += font_body.g[(c < 32 || c > 126 ? '?' : c) - 32].adv16;
            if ((w16 >> 4) > maxw && j > line_start) break;
            if (t[j] == ' ') last_sp = j;
            j++;
        }
        if (j >= len || t[j] == '\n') { st[n] = line_start; ln[n] = j - line_start; n++; i = j + 1; if (j >= len) break; continue; }
        int brk = last_sp > line_start ? last_sp : j;
        st[n] = line_start;
        ln[n] = brk - line_start;
        n++;
        i = brk + (t[brk] == ' ' ? 1 : 0);
    }
    if (n == 0) { st[0] = 0; ln[0] = 0; n = 1; }
    return n;
}

static int msg_height(const Msg *m, int nl) { return m->role == 2 ? 24 : nl * CLH + 18; }

static int draw_msg(int i, int y, int draw) {
    Msg *m = &msgs[i];
    static int st[128], ln[128];
    int nl = msg_lines(m, BUBW - 26, st, ln, 128);
    int h = msg_height(m, nl);
    if (!draw) return h;
    int sy = CHAT_TOP + 8 + y - chat_off;
    if (sy > CHAT_BOT || sy + h < CHAT_TOP) return h;
    if (m->role == 2) {
        draw_text_c(&font_small, GW / 2, sy + 16, MX_MID, m->text);
        return h;
    }
    int maxw = 0;
    for (int k = 0; k < nl; k++) {
        int w = 0;
        for (int c = 0; c < ln[k]; c++) {
            unsigned char ch = (unsigned char)m->text[st[k] + c];
            w += font_body.g[(ch < 32 || ch > 126 ? '?' : ch) - 32].adv16;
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
    for (int k = 0; k < nl; k++)
        draw_textn(&font_body, bx + 13, sy + 9 + 15 + k * CLH, tc, 255, m->text + st[k], ln[k]);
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

void ui_chat_begin(UI *u) {
    scr = SCR_CHAT;
    u->hover = H_NONE;
    chat_busy = 0;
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
    paint_matrix_bar_bg(216, STORY_BAR + 4, 424, GH);
    draw_text_c(&font_small, GW / 2, 442, MX_BRIGHT, text);
    float bx = 232, by = 452, bw = 176, bh = 10;
    rrect(bx, by, bw, bh, 2, 0x020C05, 0x041609, 255, 255);
    rrect_stroke(bx, by, bw, bh, 2, 1.0f, MX_DIM, 255);
    if (mem_frac > 0) {
        float fw = 4 + (bw - 8) * (mem_frac > 1 ? 1 : mem_frac);
        rrect(bx + 2, by + 2, fw, bh - 4, 1,
              mem_frac > 0.8f ? CP_YELLOW : MX_HEAD, mem_frac > 0.8f ? CP_AMBER : MX_BRIGHT, 255, 255);
    }
    (void)u;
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

int ui_hit(int x, int y) {
    if (scr == SCR_HOME) {
        int last = (g_chat_mode && g_has_chat) ? TILE_CONT : TILE_TYPE;
        for (int i = 0; i <= last; i++) {
            int tx0, ty0;
            tile_rect(i, &tx0, &ty0);
            if (x >= tx0 && x < tx0 + TW && y >= ty0 && y < ty0 + TH) return i;
        }
        for (int b = 0; b < 2; b++) {
            float dx = x - bub_x[b], dy = y - BUB_Y;
            if (dx * dx + dy * dy < BUB_R * BUB_R) return b ? H_MODEL : H_TEMP;
        }
    } else if (scr == SCR_STORY || scr == SCR_INPUT || scr == SCR_CHAT) {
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
