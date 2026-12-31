// Host test for deck_app.c: scripted controller input against the real UI, tools, codecs, bridge client, and a real
// cactus_bridge.py. Only the microphone, local Needle, and libogc are fakes. Screens go to /tmp/deck_app/*.ppm.
// From the wai directory, with a bridge on 127.0.0.1:4398, its pid in /tmp/deck_br.pid, and 16 kHz mono speech in $WAV:
//   gcc -std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -DDECK_HOST_TEST -Iwiillama/tools/host_stub
//     -Iwiillama/wii/source -Inand-archive/source -Iwii-mesh-worker/include wiillama/tools/deck_app_test.c
//     wiillama/wii/source/{ui,gfx,font_data,deck_tools,deck_media,bridge_client,json_lite}.c
//     nand-archive/source/nand_archive.c wii-mesh-worker/source/mesh_net.c -lm -lpthread -o /tmp/deck_app_test
//   rm -rf /tmp/deck_card && mkdir -p /tmp/deck_card && cd /tmp/deck_card && /tmp/deck_app_test $WAV $PNG $BMP
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#include <time.h>
#include "../wii/source/deck_app.c"

static int fails, checks;
#define T(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s | ", __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)

// ---- libogc and hardware fakes
void VIDEO_WaitVSync(void) { struct timespec t = {0, 4000000}; nanosleep(&t, NULL); }
s32 WPAD_Rumble(s32 c, int s) { (void)c; (void)s; return 0; }
u64 gettime(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000 + (u64)t.tv_nsec / 1000000; }

static const char *ndl_pick = "";
static int ndl_ms = 80, mic_here, mic_on;
static int16_t pcm[MIC_MAX_BYTES / 2];
static size_t pcm_n;
int nrt_load(const char *p, void *(*a)(size_t), NrtProgressFn f) { (void)p; (void)a; f(1); return 0; }
int nrt_ready(void) { return ndl_pick[0] != 0; }
const char *nrt_error(void) { return "no model file"; }
int nrt_select(const char *m, const char *s, int (*poll)(void *), void *ud, char *t, size_t cap, float *conf) {
    (void)m; (void)s;
    for (u64 t0 = gettime(); gettime() - t0 < (u64)ndl_ms; VIDEO_WaitVSync()) if (poll(ud)) return 1;
    *conf = 0.5f;
    snprintf(t, cap, "<tool_call> [{\"name\":\"%s\"", ndl_pick);
    return 0;
}
void hw_status(HwStatus *s) { *s = (HwStatus){2200000, 26000000, 900000, -1}; }
int mic_init(void *(*a)(size_t)) { (void)a; return 0; }
MicState mic_poll(void) { return mic_on ? MIC_RECORDING : mic_here ? MIC_READY : MIC_NONE; }
int mic_start(void) { mic_on = 1; return 0; }
size_t mic_stop(const int16_t **p) { *p = pcm; mic_on = 0; return pcm_n; }
size_t mic_bytes(void) { return mic_on ? 32000 : 0; }
int mic_level(void) { return 55; }
const char *mic_error(void) { return ""; }
void mic_shutdown(void) {}

// ---- scripted input: one step per scan. wait_br holds the script until no bridge job is running.
typedef struct { uint32_t k, held; int x, y, frames, wait_br; } Step;
static const Step *script;
static int step_i, step_f, script_n, cx = -100, cy = -100, starved;
static uint32_t held_now;
static const char *typed;
static void play(const Step *s, int n) { script = s; script_n = n; step_i = step_f = 0; }
#define PLAY(...) do { static const Step s_[] = {__VA_ARGS__}; play(s_, sizeof s_ / sizeof *s_); } while (0)
#define KEY(b) {b, 0, -100, -100, 1, 1}, {0, 0, -100, -100, 2, 0}
#define AT(px, py, b) {0, 0, px, py, 1, 1}, {b, 0, px, py, 1, 0}

uint32_t app_input(void) {
    uint32_t k = 0;
    if (step_i < script_n) {
        const Step *s = &script[step_i];
        if (!(s->wait_br && foreground)) {
            if (!step_f) k = s->k;
            held_now = s->held;
            cx = s->x;
            cy = s->y;
            if (++step_f >= s->frames) { step_f = 0; step_i++; }
        }
    } else if (!foreground && ++starved > 400) {  // never hang: leave whatever screen is waiting
        if (starved % 400 == 1) { fails++; printf("FAIL: script ran dry\n"); }
        k = K_ESC;
    }
    return deck_tick(k);
}
uint32_t app_held(void) { return held_now; }
void app_present(void) { gfx_ndirty = 0; deck_frame(); }
void app_cursor(int *x, int *y) { *x = cx; *y = cy; }
int app_key(void) { return -1; }
void app_keys_clear(void) {}
int app_ask(char *b, int m, int f, const char *t, const char *i, const char *p, const char *g) {
    (void)f; (void)t; (void)i; (void)p; (void)g;
    if (!typed) return 0;
    snprintf(b, (size_t)m, "%s", typed);
    return 1;
}

static void shot(const char *name) {
    char p[80];
    mkdir("/tmp/deck_app", 0777);
    snprintf(p, sizeof p, "/tmp/deck_app/%s.ppm", name);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "P6 %d %d 255\n", GW, GH);
    for (int i = 0; i < GW * GH; i++) { fputc(gfx_cv[i] >> 16 & 255, f); fputc(gfx_cv[i] >> 8 & 255, f); fputc(gfx_cv[i] & 255, f); }
    fclose(f);
}
static void *big(size_t n) { return aligned_alloc(32, (n + 31) & ~(size_t)31); }
static void copy(const char *from, const char *to) {
    char cmd[600];
    snprintf(cmd, sizeof cmd, "cp '%s' '%s'", from, to);
    if (system(cmd)) printf("copy failed: %s\n", from);
}
static int chat(const char *msg, const char **heard) {
    const char *h = NULL;
    starved = 0;
    ui_chat_add(0, msg);
    ui_chat_begin(ui);
    int r = deck_chat_tool(msg, &h);
    if (heard) *heard = h;
    return r;
}
static void tools_run(void) { starved = 0; deck_tools_screen(); }

int main(int argc, char **argv) {
    static UI u = {.model_badge = "32M", .model_desc = "Llami", .chat_mode = 1};
    const char *h;
    if (argc < 4) return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("sd:", 0777); mkdir("sd:/wai", 0777); mkdir("sd:/wai/images", 0777); mkdir("sd:/wai/audio", 0777);
    FILE *f = fopen("sd:/wai/config.ini", "w");
    fprintf(f, "[bridge]\nip = 127.0.0.1\nport = %s\n", getenv("PORT") ? getenv("PORT") : "4398");
    fclose(f);
    copy(argv[1], "sd:/wai/audio/a.wav"); copy(argv[2], "sd:/wai/images/a.png"); copy(argv[3], "sd:/wai/images/b.bmp");
    f = fopen("sd:/wai/images/c-broken.png", "w"); fputs("not an image", f); fclose(f);
    f = fopen(argv[1], "rb");
    static uint8_t raw[400000];
    size_t rn = fread(raw, 1, sizeof raw, f);
    fclose(f);
    WavInfo wi;
    const char *err;
    T(wav_parse(raw, rn, &wi, &err) == 0 && wi.rate == 16000 && wi.channels == 1, "test speech must be 16 kHz mono");
    for (size_t i = 0; i + 1 < wi.bytes && i < MIC_MAX_BYTES; i += 2) {  // the microphone delivers big-endian
        uint8_t *p = (uint8_t *)pcm + i;
        p[0] = wi.pcm[i + 1]; p[1] = wi.pcm[i];
        pcm_n = i + 2;
    }

    ui_set_backdrop(big(GW * GH * 4));
    ui_init(big(GW * GH * 4));
    deck_boot(big, 1);
    deck_mic_boot(big);
    deck_start(&u);
    for (u64 t0 = gettime(); !bridge_online() && gettime() - t0 < 60000;) { VIDEO_WaitVSync(); deck_tick(0); }
    T(bridge_online(), "bridge did not come online");

    // chat: rules
    T(chat("What is 48 times 17?", NULL) == 1 && strstr(body, "= 816"), "%s", body);
    T(chat("Save a note called shop: buy milk and eggs", NULL) == 1 && strstr(body, "Saved to shop"), "%s", body);
    T(chat("Save a note: call the plumber", NULL) == 1 && strstr(body, "Saved to note-1"), "%s", body);
    T(chat("Search my notes for milk", NULL) == 1 && strstr(body, "shop: buy milk"), "%s", body);
    T(chat("Read my shop note", NULL) == 1 && strstr(body, "buy milk and eggs"), "%s", body);
    T(chat("Show my notes", NULL) == 1 && strstr(body, "note-1\nshop"), "%s", body);
    T(chat("How much memory is free?", NULL) == 1 && strstr(body, "Bridge: online"), "%s", body);
    shot("chat");
    // chat: Needle 3 for wording the rules do not know, and plain conversation stays with the chat model
    T(chat("Buzz me in ten minutes", NULL) == 1 && timer.active && timer_left(&timer, now_ms()) > 595, "Needle 3 timer");
    T(chat("Why is the sky blue?", NULL) == 0, "conversation");
    T(chat("Tell me a story about a dragon", NULL) == 0, "conversation");
    // timer alert: the press that dismisses it does nothing else
    T(chat("Set a timer for 1 second", NULL) == 1, "timer");
    for (u64 t0 = gettime(); !timer.fired && gettime() - t0 < 3000;) { VIDEO_WaitVSync(); deck_tick(0); }
    T(timer.fired && deck_tick(K_A | K_UP) == K_UP && !timer.fired && deck_tick(K_A) == K_A, "alert dismissal");

    // push to talk
    mic_here = 1;
    held_now = 0;
    T(deck_push_to_talk(&h) == PTT_TAP && !mic_on, "tap");
    ui_chat_begin(&u);
    PLAY({0, K_B, -100, -100, 120, 0}, {0, 0, -100, -100, 1, 0});
    held_now = K_B;
    int r = deck_push_to_talk(&h);
    T(r == PTT_TEXT && h && strlen(h) > 5, "r=%d %s", r, br.error);
    printf("  heard: %s\n", h ? h : "-");
    PLAY({0, 0, -100, -100, 60, 0}, {K_A, 0, -100, -100, 1, 0});
    T(chat("Transcribe what I say", &h) == 1 && h && strlen(h) > 5, "voice tool: %s", br.error);
    PLAY({0, 0, -100, -100, 10, 0}, {K_B, 0, -100, -100, 1, 0});
    T(chat("Transcribe what I say", &h) == 1 && !h && !mic_on, "recording thrown away");
    mic_here = 0;
    PLAY({0, K_B, -100, -100, 120, 0}, {0, 0, -100, -100, 3, 0}, KEY(K_DOWN), KEY(K_A));
    held_now = K_B;
    T(deck_push_to_talk(&h) == PTT_TEXT && strlen(h) > 5, "WAV fallback: %s", br.error);

    // sketch: draw a tick, erase, send, and leave
    starved = 0;
    PLAY({0, 0, -100, -100, 1, 0}, KEY(K_SWAP_PREV), {0, K_A, 200, 100, 2, 0}, {0, K_A, 200, 320, 3, 0}, {0, 0, 0, 0, 1, 0},
         {0, K_A, 320, 100, 2, 0}, {0, K_A, 320, 320, 3, 0}, {0, 0, 0, 0, 1, 0},
         {0, K_A, 200, 210, 2, 0}, {0, K_A, 320, 210, 3, 0}, {0, 0, 0, 0, 1, 0},
         {0, K_A, 430, 100, 2, 0}, {0, K_A, 430, 320, 3, 0}, {0, 0, 0, 0, 1, 0},
         {0, K_B, 500, 100, 3, 0}, KEY(K_SWAP_PREV), {0, 0, -100, -100, 5, 1}, KEY(K_MINUS));
    h = deck_sketch_screen();
    shot("sketch");
    printf("  sketch says: %s (%s)\n", h ? h : "nothing", br.error);
    T(h && h[0] == 'H', "sketch text");
    int ink = 0;
    for (int i = 0; i < GW * GH; i++) ink += sketch[i] != 0;
    T(ink > 1000, "the drawing is kept: %d", ink);
    PLAY(KEY(K_SWAP_NEXT), KEY(K_MINUS));
    T(deck_sketch_screen() == NULL, "leave");
    ink = 0;
    for (int i = 0; i < GW * GH; i++) ink += sketch[i] != 0;
    T(!ink, "cleared");

    PLAY({0, K_A, 200, 200, 5, 0}, {0, 0, 200, 200, 2, 0}, KEY(K_MINUS));  // A still held from the home screen
    T(deck_sketch_screen() == NULL, "leave");
    ink = 0;
    for (int i = 0; i < GW * GH; i++) ink += sketch[i] != 0;
    T(!ink, "held button drew %d pixels", ink);

    // vision: PNG text, save, converted BMP, broken file, ask in chat
    queued.set = 0;
    PLAY(KEY(K_A), KEY(K_SWAP_PREV), KEY(K_PLUS), KEY(K_DOWN), KEY(K_SWAP_PREV), {0, 0, -100, -100, 5, 1}, KEY(K_MINUS));
    starved = 0;
    h = deck_vision_screen(0);
    shot("vision");
    T(h && queued.set && queued.text[0], "vision: %s", br.error);
    printf("  picture says: %.200s\n", queued.text);
    T(note_search("sd:/wai/notes", last_seen[0] ? "a" : "x", body, sizeof body) > 0, "saved text");
    PLAY(KEY(K_DOWN), KEY(K_A), KEY(K_SWAP_PREV), KEY(K_B));
    starved = 0;
    T(deck_vision_screen(0) == NULL, "broken file");
    shot("vision_broken");
    PLAY(KEY(K_DOWN), KEY(K_A));
    T(chat("Read the text in this picture", NULL) == 1 && !queued.set && last_seen[0], "vision from chat: %s", br.error);
    shot("chat_vision");
    char b[320];
    T(strstr(deck_with_context("What does the picture mean?", b, sizeof b), "The picture says"), "context");
    T(deck_with_context("Hello there", b, sizeof b) != b, "no context");
    T(chat("Save it as a note", NULL) == 1 && strstr(body, "Saved to note-"), "%s", body);
    T(chat("save italian recipes", NULL) == 0, "not a save command");
    T(wants_save_seen("Save this to a note") && wants_save_seen("Save the text from this picture."), "save phrases");
    T(chat("Keep that in mind", NULL) == 0 && chat("Save it for later", NULL) == 0, "conversation is not a save command");
    for (int i = 0; i < 2000; i++) last_seen[i] = i % 50 == 49 ? '\n' : 'a' + i % 26;
    last_seen[2000] = 0;
    T(chat("Save this to my notes.", NULL) == 1 && strstr(body, last_seen), "long picture text is saved whole");
    static char back[4000];
    char stem[40];
    T(sscanf(body, "Saved to %39[^:]", stem) == 1 && note_read(dir_notes, stem, back, sizeof back) == 2000 && !strcmp(back, last_seen), "read back");

    // Tools screen
    typed = "144 / 12";
    PLAY(KEY(K_A), KEY(K_RIGHT), KEY(K_RIGHT), KEY(K_A), {0, 0, -100, -100, 5, 1}, KEY(K_B));
    tools_run();
    T(strstr(body, "144 / 12 = 12"), "%s", body);
    typed = "10";
    PLAY(KEY(K_DOWN), KEY(K_LEFT), KEY(K_LEFT), KEY(K_A), KEY(K_B));
    tools_run();
    T(strstr(body, "10 min timer started"), "%s", body);
    typed = "Let me know when 3 minutes have passed";
    PLAY(KEY(K_SWAP_PREV), {0, 0, -100, -100, 5, 1}, KEY(K_B));
    tools_run();
    shot("tools");
    T(strstr(body, "3 min timer started"), "%s", body);
    typed = "See Anna about the note";
    PLAY(KEY(K_UP), KEY(K_RIGHT), KEY(K_A), KEY(K_B));
    tools_run();
    T(strstr(body, "Saved to note-"), "%s", body);
    PLAY(KEY(K_DOWN), KEY(K_LEFT), KEY(K_B));
    tools_run();
    typed = "Remind me to read the note in 10 minutes";
    PLAY(KEY(K_UP), KEY(K_RIGHT), KEY(K_A), KEY(K_B));
    tools_run();
    T(strstr(body, "Saved to note-"), "%s", body);
    PLAY(KEY(K_DOWN), KEY(K_LEFT), KEY(K_B));
    tools_run();
    typed = "list";
    PLAY(KEY(K_UP), KEY(K_RIGHT), KEY(K_A), KEY(K_B));
    tools_run();
    T(strstr(body, "shop"), "%s", body);
    PLAY(KEY(K_DOWN), KEY(K_RIGHT), KEY(K_A), KEY(K_A), {0, 0, -100, -100, 5, 1}, KEY(K_B));  // Voice, first WAV
    tools_run();
    shot("tools_voice");
    printf("  voice card: %.120s\n", body);
    T(heard_buf[0], "tools voice: %s", br.error);

    // NAND vault screen: B cancels confirmation before leaving; A+A archives to both SD and USB
    mkdir("usb:", 0777);
    f = fopen("sd:/nand.bin", "wb"); fputs("NAND-DECK-FIXTURE", f); fclose(f);
    f = fopen("sd:/keys.bin", "wb"); fputs("KEYS-DECK-FIXTURE", f); fclose(f);
    PLAY(KEY(K_A), KEY(K_B), KEY(K_A), KEY(K_A), KEY(K_B));
    starved = 0;
    deck_nand_screen();
    shot("nand");
    T(access("sd:/wai/nand-archive/golden/nand.bin", F_OK) == 0 &&
      access("usb:/wai/nand-archive/golden/nand.bin", F_OK) == 0, "nand vault dual archive");

    // the local model answers when the bridge is gone
    if (system("kill $(cat /tmp/deck_br.pid)")) {}
    for (u64 t0 = gettime(); gettime() - t0 < 1500;) { VIDEO_WaitVSync(); deck_tick(0); }
    ndl_pick = "timer_alarm";
    typed = "Let me know when 4 minutes have passed";
    PLAY(KEY(K_SWAP_PREV), {0, 0, -100, -100, 60, 1}, KEY(K_B));
    tools_run();
    T(strstr(body, "4 min timer started"), "%s | %s", body, br.error);
    ndl_ms = 5000;
    PLAY(KEY(K_SWAP_PREV), {0, 0, -100, -100, 10, 0}, {K_B, 0, -100, -100, 1, 0}, {0, 0, -100, -100, 10, 0}, KEY(K_B));
    tools_run();
    T(strstr(body, "Stopped"), "%s", body);
    T(chat("Why is the sky blue?", NULL) == 0, "chat works offline");
    PLAY(KEY(K_A));
    mic_here = 1;
    T(chat("Transcribe what I say", &h) == 1 && !h, "voice offline");
    deck_shutdown();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
