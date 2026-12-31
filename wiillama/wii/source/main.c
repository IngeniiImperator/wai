// WiiLlama: a language model running natively on the Nintendo Wii, with a channel-style UI.
// Loads stories15M (int8) from SD/USB if present, else runs the built-in stories260K.
#include <gccore.h>
#include <wiiuse/wpad.h>
#include <wiikeyboard/keyboard.h>
#include <fat.h>
#include <ogc/lwp_watchdog.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <time.h>
#include "llm.h"
#include "gfx.h"
#include "ui.h"
#include "skills.h"
#include "deck_app.h"
#include "deck_hw.h"
#include "model260k_bin.h"
#include "tok512_bin.h"
#include "tok32k_bin.h"
#include "tokchat_bin.h"

// ------------------------------------------------------------------ memory
// Big buffers live in MEM2 (64MB) via a bump allocator on the arena.
static uintptr_t mem2_model_base = 0;

static void *mem2_alloc(size_t n) {
    uintptr_t lo = ((uintptr_t)SYS_GetArena2Lo() + 31u) & ~(uintptr_t)31u;
    uintptr_t hi = (uintptr_t)SYS_GetArena2Hi();
    size_t na = (n + 31u) & ~(size_t)31u;
    if (na < n || lo > hi || na > (size_t)(hi - lo)) return NULL;
    SYS_SetArena2Lo((void *)(lo + na));
    return (void *)lo;
}

static void mem2_free_if_heap(void *p) {
    if (!p) return;
    uintptr_t a = (uintptr_t)p;
    if (a < 0x90000000u || a >= 0x94000000u) free(p);
}

// ------------------------------------------------------------------ video
static GXRModeObj *rmode;
static u32 *xfb;
static int xfb_w, xfb_h, yoff;
static int cur_x = -100, cur_y = -100, drawn_cx = -100, drawn_cy = -100;

static inline u32 yuyv(u32 a, u32 b) {
    int r1 = a >> 16 & 255, g1 = a >> 8 & 255, b1 = a & 255;
    int r2 = b >> 16 & 255, g2 = b >> 8 & 255, b2 = b & 255;
    int y1 = (66 * r1 + 129 * g1 + 25 * b1 + 4224) >> 8;  // +16 offset folded in
    int y2 = (66 * r2 + 129 * g2 + 25 * b2 + 4224) >> 8;
    int r = (r1 + r2) >> 1, g = (g1 + g2) >> 1, bb = (b1 + b2) >> 1;
    int u = (-38 * r - 74 * g + 112 * bb + 32896) >> 8;
    int v = (112 * r - 94 * g - 18 * bb + 32896) >> 8;
    return (u32)y1 << 24 | (u32)u << 16 | (u32)y2 << 8 | (u32)v;
}

static void convert(int x0, int y0, int x1, int y1) {
    const uint32_t *cs = ui_cursor();
    int cx0 = cur_x - CURSOR_SIZE / 2, cy0 = cur_y - CURSOR_SIZE / 2;
    for (int y = y0; y < y1; y++) {
        const u32 *src = gfx_cv + y * GW;
        u32 *dst = xfb + ((y + yoff) * xfb_w) / 2;
        int cy = y - cy0;
        int has_cur = cy >= 0 && cy < CURSOR_SIZE;
        for (int x = x0; x < x1; x += 2) {
            u32 a = src[x], b = src[x + 1];
            if (has_cur) {
                int cx = x - cx0;
                if (cx >= -1 && cx < CURSOR_SIZE) {
                    if (cx >= 0) { u32 s = cs[cy * CURSOR_SIZE + cx]; a = mix(a, s & 0xffffff, s >> 24); }
                    if (cx + 1 < CURSOR_SIZE) { u32 s = cs[cy * CURSOR_SIZE + cx + 1]; b = mix(b, s & 0xffffff, s >> 24); }
                }
            }
            dst[x >> 1] = yuyv(a, b);
        }
    }
}

static void present(void) {
    if (cur_x != drawn_cx || cur_y != drawn_cy) {
        gfx_mark(drawn_cx - CURSOR_SIZE / 2, drawn_cy - CURSOR_SIZE / 2, CURSOR_SIZE + 2, CURSOR_SIZE);
        gfx_mark(cur_x - CURSOR_SIZE / 2, cur_y - CURSOR_SIZE / 2, CURSOR_SIZE + 2, CURSOR_SIZE);
        drawn_cx = cur_x;
        drawn_cy = cur_y;
    }
    for (int i = 0; i < gfx_ndirty; i++) convert(gfx_dirty[i].x0, gfx_dirty[i].y0, gfx_dirty[i].x1, gfx_dirty[i].y1);
    gfx_ndirty = 0;
    deck_frame();
}

static void video_init(void) {
    VIDEO_Init();
    rmode = VIDEO_GetPreferredMode(NULL);
    xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    xfb_w = rmode->fbWidth;
    xfb_h = rmode->xfbHeight;
    yoff = xfb_h > GH ? (xfb_h - GH) / 2 : 0;
    for (int i = 0; i < xfb_w * xfb_h / 2; i++) xfb[i] = yuyv(0x07080F, 0x07080F);
    VIDEO_Configure(rmode);
    VIDEO_SetNextFramebuffer(xfb);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
}

// ------------------------------------------------------------------ input

// USB keyboard: printable characters and backspace queue up for text entry
static int kb_ok = 0, kb_connected = 0;
static char kb_q[64];
static int kb_head = 0, kb_tail = 0;
static int kb_pop(void) {
    if (kb_head == kb_tail) return -1;
    int c = (unsigned char)kb_q[kb_tail];
    kb_tail = (kb_tail + 1) % (int)sizeof kb_q;
    return c;
}
static void kb_clear(void) { kb_head = kb_tail = 0; }

static void kb_symbol(u16 sym, u32 *k) {
    if (sym == KS_Return || sym == KS_KP_Enter) *k |= K_ENTER;
    else if (sym == KS_Escape) *k |= K_ESC;
    else if (sym == KS_Tab) *k |= K_SWAP_NEXT;
    else if (sym == KS_Up) *k |= K_UP;
    else if (sym == KS_Down) *k |= K_DOWN;
    else if (sym == KS_Left) *k |= K_LEFT;
    else if (sym == KS_Right) *k |= K_RIGHT;
    else if ((sym >= 0x20 && sym < 0x7f) || sym == KS_BackSpace || sym == KS_Delete) {
        int nh = (kb_head + 1) % (int)sizeof kb_q;
        if (nh != kb_tail) { kb_q[kb_head] = sym == KS_Delete ? KS_BackSpace : (char)sym; kb_head = nh; }
    }
}

// Dolphin emulates the Wii's /dev/usb/kbd device ("Connect USB Keyboard"); its ioctl is non-blocking
// there. Real hardware uses libwiikeyboard instead, so this is only opened under Dolphin.
static s32 dkbd_fd = -1;
static u8 dkbd_prev[6];
static u8 dkbd_msg[32] ATTRIBUTE_ALIGN(32);

static void dkbd_init(void) {
    s32 fd = IOS_Open("/dev/dolphin", 0);
    if (fd < 0) return;
    IOS_Close(fd);
    dkbd_fd = IOS_Open("/dev/usb/kbd", 0);
}

static u16 hid_to_sym(u8 code, int shift) {
    static const char num[] = "1234567890", numS[] = "!@#$%^&*()";
    if (code >= 0x04 && code <= 0x1d) return (shift ? 'A' : 'a') + code - 0x04;
    if (code >= 0x1e && code <= 0x27) return shift ? numS[code - 0x1e] : num[code - 0x1e];
    switch (code) {
    case 0x28: case 0x58: return KS_Return;
    case 0x29: return KS_Escape;
    case 0x2a: return KS_BackSpace;
    case 0x4c: return KS_Delete;
    case 0x2c: return ' ';
    case 0x2d: return shift ? '_' : '-';
    case 0x2e: return shift ? '+' : '=';
    case 0x33: return shift ? ':' : ';';
    case 0x34: return shift ? '"' : '\'';
    case 0x36: return shift ? '<' : ',';
    case 0x37: return shift ? '>' : '.';
    case 0x38: return shift ? '?' : '/';
    case 0x4f: return KS_Right;
    case 0x50: return KS_Left;
    case 0x51: return KS_Down;
    case 0x52: return KS_Up;
    }
    return 0;
}

static void dkbd_poll(u32 *k) {
    if (dkbd_fd < 0) return;
    for (int n = 0; n < 16; n++) {
        memset(dkbd_msg, 0xff, sizeof dkbd_msg);
        if (IOS_Ioctl(dkbd_fd, 0, NULL, 0, dkbd_msg, sizeof dkbd_msg) < 0) return;
        u32 type = (u32)dkbd_msg[0] << 24 | dkbd_msg[1] << 16 | dkbd_msg[2] << 8 | dkbd_msg[3];
        if (type == 0xffffffff) return;  // queue empty
        if (type == 0) { kb_connected = 1; continue; }
        if (type == 1) { kb_connected = 0; memset(dkbd_prev, 0, 6); continue; }
        if (type != 2) continue;
        kb_connected = 1;
        int shift = (dkbd_msg[8] & 0x22) != 0;
        const u8 *keys = dkbd_msg + 10;
        for (int i = 0; i < 6; i++) {
            if (!keys[i] || memchr(dkbd_prev, keys[i], 6)) continue;  // only newly pressed keys
            u16 sym = hid_to_sym(keys[i], shift);
            if (sym) kb_symbol(sym, k);
        }
        memcpy(dkbd_prev, keys, 6);
    }
}
static volatile int want_exit = 0, want_poweroff = 0;
static void on_reset(u32 irq, void *ctx) { (void)irq; (void)ctx; want_exit = 1; }
static void on_power(void) { want_poweroff = 1; }
static void on_wpad_power(s32 chan) { (void)chan; want_poweroff = 1; }

// Exiting jumps back to the Homebrew Channel's loader stub. When there is none (e.g. a DOL booted
// directly in Dolphin) exit() would jump into nothing and crash, so HOME/Reset are ignored then.
static int have_loader(void) {
    return *(volatile u32 *)0x80001804 == 0x53545542 && *(volatile u32 *)0x80001808 == 0x48415858;  // "STUBHAXX"
}

static void check_exit(void) {
    if (want_poweroff) { deck_shutdown(); SYS_ResetSystem(SYS_POWEROFF, 0, 0); }
    if (want_exit) {
        if (have_loader()) { deck_shutdown(); exit(0); }
        want_exit = 0;
    }
}

static u32 read_input(void) {
    WPAD_ScanPads();
    PAD_ScanPads();
    u32 w = WPAD_ButtonsDown(0);
    u16 g = PAD_ButtonsDown(0);
    u32 k = 0;
    if ((w & WPAD_BUTTON_UP) || (g & PAD_BUTTON_UP)) k |= K_UP;
    if ((w & WPAD_BUTTON_DOWN) || (g & PAD_BUTTON_DOWN)) k |= K_DOWN;
    if ((w & WPAD_BUTTON_LEFT) || (g & PAD_BUTTON_LEFT)) k |= K_LEFT;
    if ((w & WPAD_BUTTON_RIGHT) || (g & PAD_BUTTON_RIGHT)) k |= K_RIGHT;
    if ((w & WPAD_BUTTON_A) || (g & PAD_BUTTON_A)) k |= K_A;
    if ((w & WPAD_BUTTON_B) || (g & PAD_BUTTON_B)) k |= K_B;
    if ((w & WPAD_BUTTON_HOME) || (g & PAD_BUTTON_START)) k |= K_HOME;
    if ((w & WPAD_BUTTON_PLUS) || (g & PAD_BUTTON_X)) k |= K_PLUS;
    if ((w & WPAD_BUTTON_MINUS) || (g & PAD_BUTTON_Y)) k |= K_MINUS;
    if ((w & WPAD_BUTTON_2) || (g & PAD_TRIGGER_Z)) k |= K_SWAP_NEXT;
    if (w & WPAD_BUTTON_1) k |= K_SWAP_PREV;
    keyboard_event ev;
    while (kb_ok && KEYBOARD_GetEvent(&ev) > 0) {
        if (ev.type == KEYBOARD_CONNECTED) kb_connected = 1;
        else if (ev.type == KEYBOARD_DISCONNECTED) kb_connected = 0;
        else if (ev.type == KEYBOARD_PRESSED) { kb_connected = 1; kb_symbol(ev.symbol, &k); }
    }
    dkbd_poll(&k);
    WPADData *d = WPAD_Data(0);
    if (d && d->ir.valid) { cur_x = (int)d->ir.x; cur_y = (int)d->ir.y; }
    else { cur_x = -100; cur_y = -100; }
#ifdef FUZZ
    {   // random input generator: drives every screen with pointer moves and button presses
        static u32 st = 12345;
        static int steps = 0, ptr_x = 320, ptr_y = 240, ptr_on = 1;
        static const u32 bits[] = {K_UP, K_DOWN, K_LEFT, K_RIGHT, K_A, K_A, K_A, K_B, K_PLUS, K_MINUS, K_ENTER, K_ESC};
        st = st * 1103515245u + 12345u;
        u32 r = st >> 8;
        k = 0;
        if (r % 5 == 0) k = bits[(r >> 4) % 12];
        if ((r >> 10) % 40 == 0) ptr_on = !ptr_on;
        if ((r >> 12) % 9 == 0) { ptr_x = (int)((r >> 3) % 760) - 60; ptr_y = (int)((r >> 7) % 600) - 60; }
        else { ptr_x += (int)((r >> 14) % 31) - 15; ptr_y += (int)((r >> 19) % 31) - 15; }
        cur_x = ptr_on ? ptr_x : -100;
        cur_y = ptr_on ? ptr_y : -100;
        if ((r >> 16) % 23 == 0 && kb_head == kb_tail) {  // fake USB keyboard typing
            const char *txt = "abc XYZ.!?'Del";
            kb_q[kb_head] = (r >> 20) % 7 == 0 ? KS_BackSpace : txt[(r >> 21) % 14];
            kb_head = (kb_head + 1) % (int)sizeof kb_q;
        }
        if (++steps % 500 == 0) printf("fuzz step %d\n", steps);
    }
#endif
    if (k & K_HOME) want_exit = 1;
    check_exit();
    return deck_tick(k);
}

// ---- services for deck_app.c
uint32_t app_input(void) { return read_input(); }
void app_present(void) { present(); }
void app_cursor(int *x, int *y) { *x = cur_x; *y = cur_y; }
int app_key(void) { return kb_pop(); }
void app_keys_clear(void) { kb_clear(); }
uint32_t app_held(void) {
    u32 w = WPAD_ButtonsHeld(0), g = PAD_ButtonsHeld(0);
    return ((w & WPAD_BUTTON_A) || (g & PAD_BUTTON_A) ? K_A : 0) | ((w & WPAD_BUTTON_B) || (g & PAD_BUTTON_B) ? K_B : 0);
}

// ------------------------------------------------------------------ app state
static UI ui;
static Model m;
static Tokenizer tok;
static Sampler sampler;
static u64 gen_t0;
static int gen_n, gen_stop;

static void update_clock(void) {
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    if (!t) return;
    if (t->tm_min != ui.min || t->tm_hour != ui.hour) {
        ui.hour = t->tm_hour; ui.min = t->tm_min; ui.wday = t->tm_wday; ui.mon = t->tm_mon + 1; ui.mday = t->tm_mday;
        ui_home_clock(&ui);
    }
}

static void emit(const char *piece, void *ud) {
    (void)ud;
    ui_story_emit(piece);
#ifdef AUTOTEST
    printf("%s", piece);
#endif
    gen_n++;
    if ((gen_n & 7) == 0) {
        u32 ms = ticks_to_millisecs(diff_ticks(gen_t0, gettime()));
        ui_story_flush();
        ui_story_status(&ui, gen_n, m.c.seq_len, ms ? gen_n * 1000.0f / ms : 0, 1);
    }
    present();
}

static int stop_cb(void *ud) {
    (void)ud;
    u32 k = read_input();
    int h = ui_hit(cur_x, cur_y);
    ui_story_set_hover(&ui, h, 1);
    if (k & (K_B | K_ESC)) gen_stop = 1;
    if ((k & K_A) && (h == H_ACTION || h == H_BACK)) gen_stop = 1;
    present();
#ifdef AUTOTEST
    return 0;  // headless test: ignore stray emulator input
#endif
    return gen_stop;
}

static uint8_t *load_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    if (n <= 0) { fclose(f); return NULL; }
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = mem2_alloc((size_t)n);
    if (!buf) { fclose(f); return NULL; }
    char sub[96];
    snprintf(sub, sizeof sub, "%s  |  %.1f MB", path, n / 1048576.0);
    const size_t CH = 256 * 1024;
    for (long done = 0; done < n;) {
        size_t r = fread(buf + done, 1, (n - done) < (long)CH ? (size_t)(n - done) : CH, f);
        if (r == 0) { fclose(f); mem2_free_if_heap(buf); return NULL; }
        done += r;
        ui_loading("Loading model...", sub, (float)done / n);
        present();
    }
    fclose(f);
    *len = n;
    return buf;
}

static void fatal(const char *msg) {
    ui_loading("Something went wrong", msg, 0);
    present();
    for (;;) { read_input(); VIDEO_WaitVSync(); }
}

// returns 1 = again, 0 = back to menu
static int run_story(int color, const char *prompt) {
#ifdef FUZZ
    printf("story start: color %d prompt '%s'\n", color, prompt);
#endif
    ui_story_begin(&ui, color, prompt);
    ui_story_status(&ui, 0, m.c.seq_len, 0, 1);
    present();
    static u64 seed = 0;
    seed = seed * 6364136223846793005ULL + gettime();
    sampler_init(&sampler, m.c.vocab_size, ui.temp, 0.9f, seed);
    gen_n = 0;
    gen_stop = 0;
    gen_t0 = gettime();
    int n = llm_generate(&m, &tok, &sampler, prompt, 0, emit, stop_cb, NULL);
    ui_story_flush();
    u32 ms = ticks_to_millisecs(diff_ticks(gen_t0, gettime()));
    float tps = ms ? n * 1000.0f / ms : 0;
#ifdef AUTOTEST
    printf("\n[%d tokens in %.1fs = %.2f tok/s]\n", n, ms / 1000.0f, tps);
#endif
    ui.hover = H_NONE;
    ui_story_status(&ui, n, m.c.seq_len, tps, 0);
    ui_story_scroll(99999);
    present();
#ifdef AUTOTEST
    ui_story_scroll(-100);
    present();
    return 0;
#endif
    for (;;) {
        VIDEO_WaitVSync();
        u32 k = read_input();
        int h = ui_hit(cur_x, cur_y);
        ui_story_set_hover(&ui, h, 0);
        if (k & K_UP) ui_story_scroll(-2);
        if (k & K_DOWN) ui_story_scroll(2);
        if (k & K_A) {
            if (h == H_BACK) return 0;
            return 1;  // A anywhere else (or on Again) = new story
        }
        if (k & K_ENTER) return 1;
        if (k & (K_B | K_ESC)) return 0;
        int c;
        while ((c = kb_pop()) >= 0)
            if (c == KS_BackSpace) return 0;
        present();
    }
}

// ------------------------------------------------------------------ prompt editor
#define MAXPROMPT 120
static char custom[MAXPROMPT + 1];

// capitalize automatically at the start and after . ! ?
static int auto_shift(const char *t) {
    int n = strlen(t);
    while (n && t[n - 1] == ' ') n--;
    return n == 0 || t[n - 1] == '.' || t[n - 1] == '!' || t[n - 1] == '?';
}

static int type_max = MAXPROMPT;
static char *type_buf = custom;
static void type_char(int c) {
    char *custom = type_buf;
    int len = strlen(custom);
    if (c == KS_BackSpace) { if (len) custom[--len] = 0; return; }
    if (len >= type_max) return;
    if (c == ' ' && (len == 0 || custom[len - 1] == ' ')) return;  // no leading/double spaces
    custom[len++] = (char)c;
    custom[len] = 0;
}

// returns 1 to submit `buf`, 0 to cancel
static int run_input(char *buf, int maxlen, int first_char, const char *title, const char *info,
                     const char *placeholder, const char *go) {
    char *custom = buf;
#undef MAXPROMPT
#define MAXPROMPT maxlen
#ifdef FUZZ
    printf("input start: first %d\n", first_char);
#endif
    ui_input_begin(&ui, title, info, placeholder, go);
    if (first_char > 0) {  // typed straight from the home screen: start fresh with that key
        custom[0] = (char)first_char;
        custom[1] = 0;
    }
    int frame = 0, caret = 1, dirty = 1;
    type_buf = buf;
    type_max = maxlen;
    int focus = 0, shift = auto_shift(custom), pointing = 0;
    ui_osk_set(focus, shift, custom[0] != 0);
    for (;;) {
        if (dirty) { ui_input_field(&ui, custom, MAXPROMPT, caret, kb_connected); dirty = 0; }
        present();
        VIDEO_WaitVSync();
        int was = kb_connected;
        u32 k = read_input();
        if (kb_connected != was) dirty = 1;
        int h = ui_hit(cur_x, cur_y);
        pointing = cur_x >= 0;
        ui_input_set_hover(&ui, h >= H_KEY ? H_NONE : h, custom[0] != 0);
        if (h >= H_KEY) focus = h - H_KEY;
        else if (pointing) focus = -1;
        // D-pad moves the key focus (no pointer needed)
        if (k & (K_UP | K_DOWN | K_LEFT | K_RIGHT)) {
            if (focus < 0) focus = 0;
            else focus = ui_osk_move(focus, (k & K_RIGHT) ? 1 : (k & K_LEFT) ? -1 : 0,
                                     (k & K_DOWN) ? 1 : (k & K_UP) ? -1 : 0);
        }
        int typed = 0, go = 0;
        // USB keyboard
        int c;
        while ((c = kb_pop()) >= 0) { type_char(c); typed = 1; }
        // A on an on-screen key
        if ((k & K_A) && focus >= 0 && (h >= H_KEY || !pointing)) {
            char kc = ui_osk_char(focus);
            if (kc == OSK_DEL) type_char(KS_BackSpace);
            else if (kc == OSK_CLEAR) custom[0] = 0;
            else if (kc == OSK_SHIFT) { shift = !shift; ui_osk_set(focus, shift, custom[0] != 0); continue; }
            else if (kc == OSK_START) go = 1;
            else if (kc) type_char(shift && kc >= 'a' && kc <= 'z' ? kc - 32 : kc);
            typed = 1;
        }
        // B deletes; on an empty prompt it cancels
        if (k & K_B) {
            if (custom[0]) { type_char(KS_BackSpace); typed = 1; }
            else return 0;
        }
        if (typed) { shift = auto_shift(custom); caret = 1; frame = 0; dirty = 1; }
        ui_osk_set(focus, shift, custom[0] != 0);
        if (++frame >= 30) { frame = 0; caret = !caret; dirty = 1; }
        if ((k & K_ENTER) || ((k & K_A) && h == H_ACTION)) go = 1;
        if (go && custom[0]) {
            int len = strlen(custom);
            while (len && custom[len - 1] == ' ') custom[--len] = 0;  // trim trailing space
            return 1;
        }
        if ((k & K_ESC) || ((k & K_A) && h == H_BACK)) return 0;
    }
}

#undef MAXPROMPT
#define MAXPROMPT 120

int app_ask(char *buf, int maxlen, int first_char, const char *title, const char *info, const char *placeholder,
            const char *go) {
    return run_input(buf, maxlen, first_char, title, info, placeholder, go);
}

// ------------------------------------------------------------------ chat mode
static Chat chat;
static char chat_msg[161];
static int chat_stop, chat_ntok;
static u64 chat_t0;
// Llami's identity: a system prompt plus short example exchanges. A 32M model copies examples far
// better than it follows instructions, so the examples carry the name, the Wii, and the short style.
static const char *SYSTEM_PROMPT = "You are Llami, a friendly AI assistant inside a Nintendo Wii. Keep answers short and simple.";
static const char *const EXAMPLES[] = {
    "Hi! What's your name?", "Hi! I'm Llami, a tiny AI assistant.",
    "What are you running on?", "I run right on a Nintendo Wii, using its little PowerPC processor!",
    "What is the sun made of?", "The sun is a huge ball of hot gas, mostly hydrogen and helium.",
    NULL};

static void prime_progress(int done, int total) {
    if (done % 8 && done != total) return;
    ui_loading("Waking up Llami...", "one-time warm-up", (float)done / total);
    present();
}

static float chat_mem(void) { return (float)chat.pos / m.c.seq_len; }

static void chat_emit(const char *piece, void *ud) {
    (void)ud;
    ui_chat_stream(piece);
#ifdef AUTOTEST
    printf("%s", piece);
#endif
    if (!chat_t0) chat_t0 = gettime();  // speed is measured from the first written token
    if ((++chat_ntok & 3) == 0) {
        u32 ms = ticks_to_millisecs(diff_ticks(chat_t0, gettime()));
        char st[48];
        snprintf(st, sizeof st, "Writing...  %.1f tok/s", ms ? (chat_ntok - 1) * 1000.0f / ms : 0);
        ui_chat_status(&ui, st, chat_mem());
    }
    present();
}

static int chat_stop_cb(void *ud) {
    (void)ud;
    u32 k = read_input();
    int h = ui_hit(cur_x, cur_y);
    ui_chat_set_hover(&ui, h, 1);
    if (k & (K_B | K_ESC)) chat_stop = 1;
    if ((k & K_A) && h == H_BACK) chat_stop = 1;
    present();
#ifdef AUTOTEST
    return 0;
#endif
    return chat_stop;
}

static void chat_reading(int done, int total) {
    char st[32];
    snprintf(st, sizeof st, "Reading...  %d%%", done * 100 / total);
    ui_chat_status(&ui, st, chat_mem());
    present();
}

// Calculations, clock and "what console" questions: exact answers from code. They are shown but not put in the
// model's memory, because a reply like "That's 84." derails the next few answers of a model this small.
static int chat_skill(const char *msg) {
    time_t now = time(NULL);
    char reply[96], st[48];
    if (!skill_answer(msg, localtime(&now), reply, sizeof reply)) return 0;
    ui_chat_stream(reply);
#ifdef AUTOTEST
    printf("%s [skill]\n", reply);
#endif
    ui_chat_set_hover(&ui, H_NONE, 0);
    snprintf(st, sizeof st, "Built-in skill  |  memory %d%%", (int)(chat_mem() * 100));
    ui_chat_status(&ui, st, chat_mem());
    present();
    return 1;
}

static void chat_send_ui(const char *msg) {
    static char spoken[512], with_picture[320];
    for (;;) {
        const char *heard = NULL;
        ui_chat_add(0, msg);
        ui_chat_begin(&ui);
        ui_chat_set_hover(&ui, H_NONE, 1);
        ui_chat_status(&ui, "Thinking...", chat_mem());
        present();
        deck_chat_mem = chat_mem();
        if (!deck_chat_tool(msg, &heard)) break;
        if (!heard) {  // tool results stay out of the model's memory, like the skills below
            char st[48];
            snprintf(st, sizeof st, "Tool  |  memory %d%%", (int)(chat_mem() * 100));
            ui_chat_set_hover(&ui, H_NONE, 0);
            ui_chat_status(&ui, st, chat_mem());
            present();
            return;
        }
        snprintf(spoken, sizeof spoken, "%s", heard);  // voice: treat the transcript as a new message
        msg = spoken;
    }
    ui_chat_add(1, "");
    ui_chat_status(&ui, "Thinking...", chat_mem());
    present();
    if (chat_skill(msg)) return;
    msg = deck_with_context(msg, with_picture, sizeof with_picture);
    // After a few exchanges the model forgets who it is; with a clean slate it reliably knows.
    if (asks_about_self(msg)) chat_reset(&chat);
    static u64 seed = 0;
    seed = seed * 6364136223846793005ULL + gettime();
    sampler_init(&sampler, m.c.vocab_size, ui.temp, 0.55f, seed);
    sampler.topk = 35;
    sampler.rep_penalty = 1.176f;
    chat_ntok = 0;
    chat_stop = 0;
    chat_t0 = 0;
    chat.progress = chat_reading;
    int n = chat_send(&chat, &m, &tok, &sampler, msg, 140, chat_emit, chat_stop_cb, NULL);
    chat.progress = NULL;
    if (n <= 0) ui_chat_stream(chat_stop ? "(stopped)" : n < 0 ? "(that message is too long for me)" : "(no reply)");
    u32 ms = chat_t0 ? ticks_to_millisecs(diff_ticks(chat_t0, gettime())) : 0;
    char st[64];
    snprintf(st, sizeof st, chat.forgotten ? "%.1f tok/s  |  forgot oldest" : "%.1f tok/s  |  memory %d%%",
             ms ? (n - 1) * 1000.0f / ms : 0, (int)(chat_mem() * 100));
#ifdef AUTOTEST
    printf("\n[%s]\n", st);
#endif
    ui.hover = H_NONE;
    ui_chat_set_hover(&ui, H_NONE, 0);
    ui_chat_status(&ui, st, chat_mem());
    present();
}

// fresh: start a new conversation; first: message to send right away; open_kb: open the keyboard
static void run_chat(int fresh, const char *first, int open_kb, int first_char) {
#ifdef FUZZ
    printf("chat start: fresh %d first %s kb %d\n", fresh, first ? first : "-", open_kb);
#endif
    if (fresh) { chat_reset(&chat); ui_chat_clear(); }
    ui.has_chat = 1;
    ui_chat_begin(&ui);
    ui_chat_status(&ui, chat.pos ? "Press A to reply" : "Ready", chat_mem());
    deck_flush_card();
    present();
    if (first && first[0]) chat_send_ui(first);
    for (;;) {
        int type = open_kb, fc = first_char;
        open_kb = 0;
        first_char = 0;
        if (!type) {
            VIDEO_WaitVSync();
            u32 k = read_input();
            int h = ui_hit(cur_x, cur_y);
            deck_chat_mem = chat_mem();
            deck_chat_idle();
            ui_chat_set_hover(&ui, h, 0);
            if (k & K_UP) ui_chat_scroll(-3);
            if (k & K_DOWN) ui_chat_scroll(3);
            int c = kb_pop();
            if (c > 0 && c != KS_BackSpace) { kb_clear(); type = 1; fc = c; }
            if ((k & K_ENTER) || ((k & K_A) && h != H_BACK)) type = 1;
            if (k & K_B) {  // hold = push to talk, short press = leave
                const char *heard;
                int r = deck_push_to_talk(&heard);
                if (r == PTT_TAP) return;
                if (r == PTT_TEXT) chat_send_ui(heard);
                continue;
            }
            if ((k & K_ESC) || ((k & K_A) && h == H_BACK)) return;
            present();
        }
        if (type) {
            chat_msg[0] = 0;
            int ok = run_input(chat_msg, 160, fc, "Message Llami", "What would you like to ask?",
                               "Ask Llami anything...", "Send");
            if (ok) chat_send_ui(chat_msg);
            else {
                ui_chat_begin(&ui);
                ui_chat_status(&ui, "Press A to reply", chat_mem());
                present();
            }
        }
    }
}

#ifdef AUTOTEST
// dump the real XFB (every other row) to the debug log so the host can rebuild a screenshot
static void dump_xfb(const char *tag) {
    printf("XFBDUMP %s %d %d\n", tag, xfb_w, GH / 2);
    static char line[8 * 320 + 2];
    for (int y = 0; y < GH; y += 2) {
        u32 *row = xfb + ((y + yoff) * xfb_w) / 2;
        for (int i = 0; i < xfb_w / 2; i++) sprintf(line + i * 8, "%08x", (unsigned)row[i]);
        printf("X %s\n", line);
    }
    printf("XFBEND\n");
}
#endif

// ------------------------------------------------------------------ offline model catalog + hot-swap
#define MAX_MODELS 16

typedef struct {
    char path[256];
    char label[48];
    char badge[16];
    long params;
    int chat_mode;
    int is_primary;
    int builtin;
} ModelSlot;

static ModelSlot g_models[MAX_MODELS];
static int g_nmodels = 0, g_cur_model = 0;
static void *active_mbuf_heap = NULL;
static char g_desc_buf[72], g_badge_buf[16];

static int32_t be32(const uint8_t *p) {
    return (int32_t)((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]);
}

static int inspect_wlm_header(const uint8_t *hdr, size_t n, const char *fname, int builtin, int primary, ModelSlot *s) {
    int v2 = n >= 52 && !memcmp(hdr, "WLM2", 4);
    if (n < 44 || (!v2 && memcmp(hdr, "WLM1", 4))) return 0;
    int c[10];
    for (int i = 0; i < 10; i++) c[i] = be32(hdr + 4 + 4 * i);
    int dim = c[0], hidden = c[1], layers = c[2], heads = c[3], kv_heads = c[4];
    int vocab = c[5], seq = c[6], gs = c[7], shared = c[8], flags = v2 ? c[9] : 0;
    if (dim <= 0 || hidden <= 0 || layers <= 0 || heads <= 0 || kv_heads <= 0 || seq <= 0 || gs <= 0) return 0;
    if (vocab != 512 && vocab != 32000 && vocab != 32002) return 0;
    memset(s, 0, sizeof(*s));
    s->params = (long)vocab * dim * (shared ? 1 : 2) +
                (long)layers * (2L * dim * dim + 2L * dim * dim * kv_heads / heads + 3L * dim * hidden);
    s->chat_mode = (flags & LLM_FLAG_CHAT) != 0;
    s->is_primary = primary;
    s->builtin = builtin;
    if (s->params >= 1000000L) snprintf(s->badge, sizeof s->badge, "%.0fM", s->params / 1e6);
    else snprintf(s->badge, sizeof s->badge, "%ldK", (s->params + 500L) / 1000L);

    if (builtin) {
        snprintf(s->label, sizeof s->label, "stories260K (built-in)");
    } else if (!strcasecmp(fname, "model.bin")) {
        snprintf(s->label, sizeof s->label,
                 s->chat_mode ? "Llami  |  Minueza-32M (int8)"
                              : (vocab >= 32000 ? "stories15M (int8)" : "Custom model (int8)"));
    } else {
        char stem[32];
        snprintf(stem, sizeof stem, "%s", fname);
        char *dot = strrchr(stem, '.');
        if (dot && !strcasecmp(dot, ".bin")) *dot = 0;
        snprintf(s->label, sizeof s->label, s->chat_mode ? "Llami  |  %s (int8)" : "%s (int8)", stem);
    }
    return 1;
}

static void try_add_model_file(const char *fullpath, const char *fname, int primary) {
    if (g_nmodels >= MAX_MODELS - 1 || !fullpath[0]) return;
    size_t flen = strlen(fname);
    if (flen < 5 || strcasecmp(fname + flen - 4, ".bin") != 0) return;
    for (int i = 0; i < g_nmodels; i++)
        if (!strcasecmp(g_models[i].path, fullpath)) return;

    uint8_t hdr[64] ATTRIBUTE_ALIGN(32);
    FILE *f = fopen(fullpath, "rb");
    if (!f) return;
    size_t n = fread(hdr, 1, 52, f);
    fclose(f);
    ModelSlot s;
    if (!inspect_wlm_header(hdr, n, fname, 0, primary, &s)) return;
    snprintf(s.path, sizeof s.path, "%s", fullpath);
    g_models[g_nmodels++] = s;
}

static void scan_model_dir(const char *dir, int is_first_dir) {
    if (!dir || !dir[0]) return;
    static const char *const known[] = {"model.bin", "stories15M.bin", "minueza32m.bin", "stories42M.bin", NULL};
    char full[520], dslash[280];
    for (int i = 0; known[i]; i++) {
        if (snprintf(full, sizeof full, "%s/%s", dir, known[i]) < (int)sizeof(g_models[0].path))
            try_add_model_file(full, known[i], is_first_dir && i == 0);
    }
    DIR *d = opendir(dir);
    if (!d) {
        if (snprintf(dslash, sizeof dslash, "%s/", dir) < (int)sizeof dslash)
            d = opendir(dslash);
    }
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_nmodels < MAX_MODELS - 1) {
        if (de->d_name[0] == '.') continue;
        if (snprintf(full, sizeof full, "%s/%s", dir, de->d_name) < (int)sizeof(g_models[0].path))
            try_add_model_file(full, de->d_name, is_first_dir && !strcasecmp(de->d_name, "model.bin"));
    }
    closedir(d);
}

static int cmp_model_slot(const void *a, const void *b) {
    const ModelSlot *x = (const ModelSlot *)a, *y = (const ModelSlot *)b;
    if (x->builtin != y->builtin) return x->builtin - y->builtin;
    if (x->is_primary != y->is_primary) return y->is_primary - x->is_primary;
    if (x->params != y->params) return x->params < y->params ? 1 : -1;
    return strcasecmp(x->path, y->path);
}

static void discover_models(int argc, char **argv, int fat_ok) {
    g_nmodels = 0;
    if (fat_ok) {
        char here_dir[256] = "";
        if (argc > 0 && argv && argv[0]) {
            snprintf(here_dir, sizeof here_dir, "%s", argv[0]);
            char *slash = strrchr(here_dir, '/');
            if (slash) *slash = 0; else here_dir[0] = 0;
        }
        const char *dirs[] = {here_dir, "sd:/apps/wiillama", "usb:/apps/wiillama", "sd:/wiillama", "usb:/wiillama"};
        int first_done = 0;
        for (int i = 0; i < 5; i++) {
            if (!dirs[i][0]) continue;
            int dup = 0;
            for (int j = 0; j < i; j++)
                if (dirs[j][0] && !strcasecmp(dirs[i], dirs[j])) dup = 1;
            if (!dup) {
                scan_model_dir(dirs[i], !first_done);
                if (g_nmodels > 0) first_done = 1;
            }
        }
        try_add_model_file("sd:/model.bin", "model.bin", g_nmodels == 0);
        if (g_nmodels > 1) qsort(g_models, g_nmodels, sizeof(ModelSlot), cmp_model_slot);
    }
    ModelSlot bi;
    if (inspect_wlm_header(model260k_bin, model260k_bin_size, "stories260K", 1, 0, &bi))
        g_models[g_nmodels++] = bi;
}

// ------------------------------------------------------------------ WKV1 primed KV snapshot cache
typedef struct {
    char magic[4];
    uint32_t ver;
    uint64_t sig;
    int32_t prefix_len;
    int32_t n_layers;
    int32_t kv_dim;
    int32_t seq_len;
} PrimeKvHdr;

static uint64_t fnv1a_bytes(uint64_t h, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

static uint64_t compute_prime_sig(const uint8_t *mbuf, size_t mlen) {
    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_bytes(h, &mlen, sizeof mlen);
    h = fnv1a_bytes(h, mbuf, mlen < 4096 ? mlen : 4096);
    if (mlen > 4096) h = fnv1a_bytes(h, mbuf + (mlen - 4096), 4096);
    h = fnv1a_bytes(h, &tokchat_bin_size, sizeof tokchat_bin_size);
    h = fnv1a_bytes(h, tokchat_bin, tokchat_bin_size < 1024 ? tokchat_bin_size : 1024);
    h = fnv1a_bytes(h, SYSTEM_PROMPT, strlen(SYSTEM_PROMPT) + 1);
    for (int i = 0; EXAMPLES[i]; i++) h = fnv1a_bytes(h, EXAMPLES[i], strlen(EXAMPLES[i]) + 1);
    return h;
}

static int try_load_prime_kv(const char *model_path, uint64_t sig) {
    if (!model_path || !model_path[0]) return 0;
    char kvpath[272];
    snprintf(kvpath, sizeof kvpath, "%s.kv", model_path);
    FILE *f = fopen(kvpath, "rb");
    if (!f) return 0;
    PrimeKvHdr hdr;
    int kv_dim = m.c.dim * m.c.n_kv_heads / m.c.n_heads;
    if (fread(&hdr, sizeof hdr, 1, f) != 1 || memcmp(hdr.magic, "WKV1", 4) != 0 || hdr.ver != 1 ||
        hdr.sig != sig || hdr.prefix_len <= 0 || hdr.prefix_len >= m.c.seq_len ||
        hdr.n_layers != m.c.n_layers || hdr.kv_dim != kv_dim || hdr.seq_len != m.c.seq_len) {
        fclose(f);
        return 0;
    }
    if (fread(chat.hist, sizeof(int), (size_t)hdr.prefix_len, f) != (size_t)hdr.prefix_len) {
        fclose(f);
        return 0;
    }
    size_t slice = (size_t)hdr.prefix_len * kv_dim;
    for (int l = 0; l < hdr.n_layers; l++) {
        ui_loading("Waking up Llami...", "restoring cached warm-up", (float)(l + 1) / hdr.n_layers);
        present();
        float *kc = m.key_cache + (size_t)l * m.c.seq_len * kv_dim;
        float *vc = m.value_cache + (size_t)l * m.c.seq_len * kv_dim;
        if (fread(kc, sizeof(float), slice, f) != slice || fread(vc, sizeof(float), slice, f) != slice) {
            fclose(f);
            memset(m.key_cache, 0, (size_t)m.c.n_layers * m.c.seq_len * kv_dim * sizeof(float));
            memset(m.value_cache, 0, (size_t)m.c.n_layers * m.c.seq_len * kv_dim * sizeof(float));
            return 0;
        }
    }
    fclose(f);
    chat.pos = hdr.prefix_len;
    chat.prefix_len = hdr.prefix_len;
    chat.nturns = 0;
    chat.forgotten = 0;
    return 1;
}

static void save_prime_kv(const char *model_path, uint64_t sig) {
    if (!model_path || !model_path[0] || chat.prefix_len <= 0) return;
    char kvpath[272], tmppath[280];
    snprintf(kvpath, sizeof kvpath, "%s.kv", model_path);
    snprintf(tmppath, sizeof tmppath, "%s.tmp", kvpath);
    FILE *f = fopen(tmppath, "wb");
    if (!f) return;
    int kv_dim = m.c.dim * m.c.n_kv_heads / m.c.n_heads;
    PrimeKvHdr hdr;
    memcpy(hdr.magic, "WKV1", 4);
    hdr.ver = 1;
    hdr.sig = sig;
    hdr.prefix_len = chat.prefix_len;
    hdr.n_layers = m.c.n_layers;
    hdr.kv_dim = kv_dim;
    hdr.seq_len = m.c.seq_len;
    int ok = fwrite(&hdr, sizeof hdr, 1, f) == 1 &&
             fwrite(chat.hist, sizeof(int), (size_t)chat.prefix_len, f) == (size_t)chat.prefix_len;
    size_t slice = (size_t)chat.prefix_len * kv_dim;
    for (int l = 0; ok && l < m.c.n_layers; l++) {
        const float *kc = m.key_cache + (size_t)l * m.c.seq_len * kv_dim;
        const float *vc = m.value_cache + (size_t)l * m.c.seq_len * kv_dim;
        if (fwrite(kc, sizeof(float), slice, f) != slice || fwrite(vc, sizeof(float), slice, f) != slice) ok = 0;
    }
    if (fflush(f) != 0) ok = 0;
    if (fclose(f) != 0) ok = 0;
    if (ok) {
        remove(kvpath);
        if (rename(tmppath, kvpath) != 0) remove(tmppath);
    } else {
        remove(tmppath);
    }
}

static void unload_active_model(void) {
    chat_free(&chat);
    sampler_free(&sampler);
    tok_free(&tok);
    llm_free(&m, mem2_free_if_heap);
    if (active_mbuf_heap) {
        mem2_free_if_heap(active_mbuf_heap);
        active_mbuf_heap = NULL;
    }
    if (mem2_model_base) SYS_SetArena2Lo((void *)mem2_model_base);
    ui_chat_clear();
    ui.has_chat = 0;
}

static const char *activate_model_slot(int idx) {
    deck_quiet();
    unload_active_model();
    ModelSlot *slot = &g_models[idx];
    uint8_t *mbuf = NULL;
    size_t mlen = 0;
    if (slot->builtin) {
        ui_loading("Switching model...", slot->label, 1.0f);
        present();
        mbuf = (uint8_t *)model260k_bin;
        mlen = model260k_bin_size;
    } else {
        mbuf = load_file(slot->path, &mlen);
        if (!mbuf) return "failed to read model file from SD / USB";
        active_mbuf_heap = mbuf;
    }
    uint64_t kv_sig = slot->chat_mode ? compute_prime_sig(mbuf, mlen) : 0;
    const char *err = llm_load(&m, mbuf, mlen, mem2_alloc);
#ifdef AUTOTEST
    if (!err) llm_selftest();
#endif
    if (!err) {
        if (m.c.vocab_size == 512) err = tok_load(&tok, (uint8_t *)tok512_bin, tok512_bin_size);
        else if (m.c.vocab_size == 32000) err = tok_load(&tok, (uint8_t *)tok32k_bin, tok32k_bin_size);
        else if (m.c.vocab_size == 32002) err = tok_load(&tok, (uint8_t *)tokchat_bin, tokchat_bin_size);
        else err = "unsupported vocab size (need 512, 32000 or 32002)";
    }
    if (err) {
        unload_active_model();
        return err;
    }

    g_cur_model = idx;
    int chat_mode = (m.c.flags & LLM_FLAG_CHAT) != 0;
    snprintf(g_badge_buf, sizeof g_badge_buf, "%s", slot->badge);
    if (g_nmodels > 1) snprintf(g_desc_buf, sizeof g_desc_buf, "%s  [%d/%d]", slot->label, idx + 1, g_nmodels);
    else snprintf(g_desc_buf, sizeof g_desc_buf, "%s", slot->label);
    ui.model_badge = g_badge_buf;
    ui.model_desc = g_desc_buf;
    ui.n_models = g_nmodels;
    ui.chat_mode = chat_mode;
    ui.temp = chat_mode ? 0.4f : 0.8f;

    if (chat_mode) {
        chat_init(&chat, &m, &tok, SYSTEM_PROMPT);
        chat.soft_max = 60;
        u64 t0 = gettime();
        if (!try_load_prime_kv(slot->path, kv_sig)) {
            chat.progress = prime_progress;
            chat_prime(&chat, &m, &tok, EXAMPLES);
            chat.progress = NULL;
            save_prime_kv(slot->path, kv_sig);
        }
#ifdef AUTOTEST
        printf("primed %d tokens in %u ms\n", chat.prefix_len, (unsigned)ticks_to_millisecs(diff_ticks(t0, gettime())));
#else
        (void)t0;
#endif
    }
    ui.sel = 0;
    ui.hover = H_NONE;
    return NULL;
}

static void switch_model_step(int delta) {
    if (g_nmodels <= 1) return;
    for (int tries = 0; tries < g_nmodels; tries++) {
        int next = (g_cur_model + delta + g_nmodels) % g_nmodels;
        const char *err = activate_model_slot(next);
        if (!err) return;
        g_cur_model = next;
        delta = delta >= 0 ? 1 : -1;
    }
    fatal("no working model available");
}

#ifdef DECK_SELFTEST
static void st_emit(const char *piece, void *ud) { (void)piece; (*(int *)ud)++; present(); }
static int st_go(void *ud) { (void)ud; read_input(); return 0; }

static void st_heap(const char *tag) {
    HwStatus h;
    hw_status(&h);
    deck_log("heap %s: used=%u mem1_free=%u mem2_free=%u spillovers=%d malloc_in_mem1=%d\n", tag, (unsigned)h.heap_used, (unsigned)h.mem1_free,
             (unsigned)h.mem2_free, nrt_spillovers(), deck_heap_ok());
}

// Every model with Needle resident, then the tools, then the same models again to look for heap drift.
static void selftest(void) {
    deck_log("\n==== NC-Deck v2.5 self-test, %d models ====\n", g_nmodels);
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < g_nmodels; i++) {
            const char *err = activate_model_slot(i);
            if (err) { deck_log("model %s: %s\n", g_models[i].label, err); continue; }
            char tag[72];
            snprintf(tag, sizeof tag, "round %d %s loaded", round, g_models[i].badge);
            st_heap(tag);
            int n = 0;
            sampler_init(&sampler, m.c.vocab_size, 0.0f, 0.9f, 1);
            u64 t0 = gettime();
            if (ui.chat_mode) {
                n = chat_send(&chat, &m, &tok, &sampler, "What is the sun made of?", 60, st_emit, st_go, &n);
            } else {
                ui_story_begin(&ui, 0, "Once upon a time");
                n = llm_generate(&m, &tok, &sampler, "Once upon a time", 100, st_emit, st_go, &n);
            }
            u32 ms = ticks_to_millisecs(diff_ticks(t0, gettime()));
            deck_log("speed %s: %d tokens in %u ms = %.2f tok/s (greedy, prompt included)\n", g_models[i].label, n, (unsigned)ms,
                     ms ? n * 1000.0f / ms : 0);
            snprintf(tag, sizeof tag, "round %d %s after text", round, g_models[i].badge);
            st_heap(tag);
            if (ui.chat_mode || i == g_nmodels - 1) {
                static int done;
                if (!done) { done = 1; deck_selftest(); }
            }
        }
    }
    deck_log("==== done ====\n");
    want_exit = 1;
    check_exit();
}
#endif

int main(int argc, char **argv) {
    video_init();
    WPAD_Init();
    PAD_Init();
    WPAD_SetDataFormat(WPAD_CHAN_ALL, WPAD_FMT_BTNS_ACC_IR);
    WPAD_SetVRes(WPAD_CHAN_ALL, rmode->fbWidth, rmode->xfbHeight);
    SYS_SetResetCallback(on_reset);
    SYS_SetPowerCallback(on_power);
    WPAD_SetPowerButtonCallback(on_wpad_power);
#if defined(AUTOTEST) || defined(FUZZ)
    SYS_STDIO_Report(true);
#endif

    ui_set_backdrop(mem2_alloc(GW * GH * 4));
    ui_init(mem2_alloc(GW * GH * 4));
    ui_loading("Starting up...", "scanning offline models on SD / USB", 0);
    present();

    // Everything permanent is allocated before mem2_model_base: switching models rewinds MEM2 to that point.
    int fat_ok = fatInitDefault() != 0;
    deck_boot(mem2_alloc, fat_ok);
    discover_models(argc, argv, fat_ok);
    dkbd_init();
    if (dkbd_fd < 0) kb_ok = KEYBOARD_Init(NULL) >= 0;
    deck_mic_boot(mem2_alloc);
    mem2_model_base = ((uintptr_t)SYS_GetArena2Lo() + 31) & ~(uintptr_t)31;
    if (g_nmodels <= 0) fatal("no models found");

    const char *boot_err = NULL;
    for (int i = 0; i < g_nmodels; i++) {
        boot_err = activate_model_slot(i);
        if (!boot_err) break;
    }
    if (boot_err) fatal(boot_err);
    deck_start(&ui);
    ui.hour = -1;
    ui.mon = 1;
    ui.mday = 1;
#ifdef DECK_SELFTEST
    selftest();
#endif

    for (;;) {
        ui.min = -1;
        update_clock();
        ui_home(&ui);
        present();
#ifdef AUTOTEST
        {
            int chat_mode = ui.chat_mode;
            u64 t0 = gettime();
            ui_home(&ui);
            present();
            printf("home redraw: %u ms\n", (unsigned)ticks_to_millisecs(diff_ticks(t0, gettime())));
            dump_xfb("home");
            printf("keyboard init: %s\n", kb_ok ? "ok" : "failed");
            if (chat_mode) {
                ui_input_begin(&ui, "Message Llami", "What would you like to ask?", "Ask Llami anything...", "Send");
                strcpy(chat_msg, "What is the sun made of?");
                ui_input_field(&ui, chat_msg, 160, 1, kb_connected);
                present();
                dump_xfb("input");
                chat_reset(&chat);
                ui_chat_clear();
                ui.has_chat = 1;
                chat_send_ui("What is 12 times 7?");
                u64 tr = gettime();
                int p0 = chat.pos;
                chat_send_ui("Hello! Who are you?");
                printf("turn: %d positions in %u ms\n", chat.pos - p0, (unsigned)ticks_to_millisecs(diff_ticks(tr, gettime())));
                chat_send_ui("What console are you on?");
                printf("chat ctx used: %d / %d\n", chat.pos, m.c.seq_len);
                dump_xfb("chat");
            } else {
                ui.temp = 0.0f;
                ui_input_begin(&ui, "Write your own story", "How should the story begin?", "Once upon a time...", "Start");
                strcpy(custom, "The tiny astronaut found a cookie on the moon");
                ui_input_field(&ui, custom, MAXPROMPT, 1, kb_connected);
                present();
                dump_xfb("input");
                run_story(NPROMPTS, custom);
                dump_xfb("story");
            }
            printf("AUTOTEST DONE\n");
            for (;;) VIDEO_WaitVSync();
        }
#endif
        int start = -1, swapped = 0;
        while (start < 0 && !swapped) {
            VIDEO_WaitVSync();
            u32 k = read_input();
            update_clock();
            int h = ui_hit(cur_x, cur_y);
            int sel = ui.sel;
            if (h >= 0 && h < NTILES) sel = h;
            if (k & (K_LEFT | K_RIGHT | K_UP | K_DOWN))
                sel = ui_home_next(&ui, sel, (k & K_RIGHT) ? 1 : (k & K_LEFT) ? -1 : 0, (k & K_DOWN) ? 1 : (k & K_UP) ? -1 : 0);
            int c = kb_pop();
            if (c > 0 && c != KS_BackSpace) { kb_clear(); start = 1000 + c; break; }
            ui_home_set(&ui, sel, h);

            int on_model = (h == H_MODEL) || (h == H_NONE && sel == H_MODEL);
            int on_temp = (h == H_TEMP) || (h == H_NONE && sel == H_TEMP);

            if (((k & K_A) && on_model) || (k & K_SWAP_NEXT)) {
                if (g_nmodels > 1) { switch_model_step(1); swapped = 1; break; }
            } else if (((k & K_B) && on_model) || (k & K_SWAP_PREV)) {
                if (g_nmodels > 1) { switch_model_step(-1); swapped = 1; break; }
            }

            float t = ui.temp;
            if (k & K_PLUS) t += 0.1f;
            if (k & K_MINUS) t -= 0.1f;
            if ((k & K_A) && on_temp) {
                static const float steps[] = {0.0f, 0.5f, 0.8f, 1.0f, 1.2f};
                int j = 0;
                while (j < 5 && steps[j] <= t + 0.01f) j++;
                t = steps[j % 5];
            } else if (((k & K_A) && !on_model && !on_temp && ((h >= 0 && h < NTILES) || (h == H_NONE && sel >= 0 && sel < NTILES))) ||
                       (k & K_ENTER)) {
                start = (sel >= 0 && sel < NTILES) ? sel : 0;
            }
            if (t < 0.05f) t = 0.0f;
            if (t > 1.5f) t = 1.5f;
            if (t != ui.temp) { ui.temp = t; ui_home_temp(&ui); }
            present();
        }
        if (swapped) continue;
        if (start == TILE_TOOLS) { deck_tools_screen(); continue; }
        if (start == TILE_NAND) { deck_nand_screen(); continue; }
        if (start == TILE_SKETCH) {  // handwriting works like typing: a message in chat, a prompt for stories
            const char *text = deck_sketch_screen();
            if (!text) continue;
            if (ui.chat_mode) run_chat(!ui.has_chat, text, 0, 0);
            else if (text[0]) {
                snprintf(custom, sizeof custom, "%s", text);
                for (char *p = custom; *p; p++) if (*p == '\n') *p = ' ';
                while (run_story(NPROMPTS, custom)) {}
            }
            continue;
        }
        if (ui.chat_mode) {
            if (start >= 1000) run_chat(!ui.has_chat, NULL, 1, start - 1000);
            else if (start == TILE_TYPE) run_chat(1, NULL, 1, 0);
            else if (start == TILE_CONT) run_chat(0, NULL, 0, 0);
            else run_chat(1, ui_prompts[start], 0, 0);
        } else if (start >= 1000 || start == TILE_TYPE) {
            if (!run_input(custom, MAXPROMPT, start >= 1000 ? start - 1000 : 0, "Write your own story",
                           "How should the story begin?", "Once upon a time, a tiny dragon...", "Start")) continue;
            while (run_story(NPROMPTS, custom)) {}
        } else {
            while (run_story(start, ui_prompts[start])) {}
        }
    }
    return 0;
}
