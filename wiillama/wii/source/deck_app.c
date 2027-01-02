// NC-Deck v2.5 application layer. See deck_app.h.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#include <gccore.h>
#include <wiiuse/wpad.h>
#include <ogc/lwp_watchdog.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include "bridge_client.h"
#include "nand_archive.h"
#include "deck_app.h"
#include "deck_hw.h"
#include "deck_media.h"
#include "gfx.h"
#include "mesh_proto.h"

#define MEDIA_BYTES ((uint32_t)(GW * GH) + WMSH_VLM_MAX_BYTES)
#define MAX_FILES   64
#define NAME_CAP    64
#define PING_EVERY_MS 15000u

float deck_chat_mem;

static UI *ui;
static DeckConfig cfg;
static DeckHud hud;
static DeckTimer timer;
static HwStatus hw;
static char root[8] = "sd:";
static char dir_notes[24], dir_images[24], dir_audio[24];
static int storage_ok, started, bridge_on;
static u64 last_ping, last_hud, alarm_t0;
static int frames, rumble;

// MEM2 blocks, allocated once
static uint8_t *bridge_mem, *sketch, *media, *work;
static uint32_t *preview;

static const char *note_text;            // set when a note is longer than DeckCall.text
static BridgeResult br;                 // the last finished job
static char last_seen[2560];            // text or description from the last picture, for follow-up questions
static char heard_buf[512];             // transcript handed to the chat
static char body[NOTE_MAX_BYTES + 256]; // tool card text
static char fnames[MAX_FILES][NAME_CAP];
static const char *fptr[MAX_FILES];

typedef enum { ON_CHAT, ON_TOOLS, ON_SKETCH, ON_VISION } Where;
static Where where;

// Copy what fits.
static void clip(char *out, size_t cap, const char *in) {
    size_t n = strlen(in);
    if (n >= cap) n = cap - 1;
    memmove(out, in, n);
    out[n] = 0;
}

static u64 now_ms(void) { return ticks_to_millisecs(gettime()); }

// ------------------------------------------------------------------ boot and exit
static void needle_progress(float f) {
    ui_loading("Loading Needle...", "local tool router, MEM1", f);
    app_present();
}

void deck_boot(void *(*mem2_alloc)(size_t), int fat_ok) {
    struct stat st;
    storage_ok = fat_ok;
    if (fat_ok && stat("sd:/", &st) != 0 && stat("usb:/", &st) == 0) strcpy(root, "usb:");
    snprintf(dir_notes, sizeof dir_notes, "%s/wai/notes", root);
    snprintf(dir_images, sizeof dir_images, "%s/wai/images", root);
    snprintf(dir_audio, sizeof dir_audio, "%s/wai/audio", root);
    deck_config_defaults(&cfg);
    if (fat_ok) {
        char p[48];
        const char *const made[] = {"", "/notes", "/images", "/audio"};
        for (int i = 0; i < 4; i++) {
            snprintf(p, sizeof p, "%s/wai%s", root, made[i]);
            mkdir(p, 0777);  // already there is fine
        }
        snprintf(p, sizeof p, "%s/wai/config.ini", root);
        deck_config_load(&cfg, p);
    }
    if (fat_ok && cfg.needle_local) {
        static const char *const at[] = {"wai/models", "apps/wiillama", "apps/wii-needle"};
        char p[64];
        for (int i = 0; i < 3; i++) {
            snprintf(p, sizeof p, "%s/%s/needle_v1_q4.wnl", root, at[i]);
            if (stat(p, &st) == 0) { nrt_load(p, mem2_alloc, needle_progress); break; }
        }
    }
    bridge_mem = mem2_alloc(BRIDGE_MEM_BYTES);
    sketch = mem2_alloc(GW * GH);
    preview = mem2_alloc(VIS_PREV_W * VIS_PREV_H * 4);
    media = mem2_alloc(MEDIA_BYTES);
    work = mem2_alloc(IMG_WORK_BYTES);
    if (sketch) memset(sketch, 0, GW * GH);
}

void deck_mic_boot(void *(*mem2_alloc)(size_t)) { mic_init(mem2_alloc); }

void deck_start(UI *u) {
    ui = u;
    hud.temp_c = -1;
    hud.rtt_ms = -1;
    hud.nic = "off";
    hud.needle_ready = nrt_ready();
    if (bridge_mem && cfg.ip[0] && bridge_init(&cfg, bridge_mem, BRIDGE_MEM_BYTES) == 0) {
        bridge_on = 1;
        bridge_ping();
        last_ping = now_ms();
    }
    started = 1;
}

void deck_shutdown(void) {
    if (!started) return;
    started = 0;
    WPAD_Rumble(0, 0);
    mic_shutdown();
    bridge_shutdown();
}

// ------------------------------------------------------------------ per-frame work
static int foreground;  // a screen owns the bridge result; deck_tick must not collect it

static const char *nic_name(void) {
    if (!cfg.ip[0]) return "off";
    switch (bridge_nic_mode()) {
    case WMSH_NIC_WIFI: return "Wi-Fi";
    case WMSH_NIC_AX88772: return "USB LAN";
    case WMSH_NIC_POSIX: return "host";
    }
    return "starting";
}

static void hud_fill(void) {
    hw_status(&hw);
    hud.mem1_free = (uint32_t)hw.mem1_free;
    hud.mem2_free = (uint32_t)hw.mem2_free;
    hud.temp_c = hw.temp_c;
    hud.nic = nic_name();
    hud.rtt_ms = bridge_on ? bridge_rtt_ms() : -1;
    hud.bridge_online = bridge_on && bridge_online();
    hud.needle_ready = nrt_ready();
}

uint32_t deck_tick(uint32_t k) {
    if (!started) return k;
    u64 now = now_ms();
    MicState ms = mic_poll();
    hud.mic_state = ms == MIC_RECORDING ? "Listening..." : ms == MIC_READY ? "USB mic ready" : "WAV from SD";
    if (timer_poll(&timer, now)) { alarm_t0 = now; hud.timer_fired = 1; }
    if (timer.fired && (k & (K_A | K_B | K_ENTER | K_ESC))) {
        timer.fired = 0;
        hud.timer_fired = 0;
        k &= ~(uint32_t)(K_A | K_B | K_ENTER | K_ESC);
    }
    int shake = timer.fired && now - alarm_t0 < 3000 && ((now - alarm_t0) / 250 & 1) == 0;
    if (shake != rumble) { rumble = shake; WPAD_Rumble(0, shake); }
    hud.timer_left = timer_left(&timer, now);
    if (now - last_hud >= 1000) {
        hud.fps = last_hud ? (int)((u64)frames * 1000 / (now - last_hud)) : 0;
        frames = 0;
        last_hud = now;
        hud_fill();
    }
    if (bridge_on && !foreground) {
        BridgeState s = bridge_poll(NULL);
        if (s == BR_DONE || s == BR_FAILED) last_ping = now;
        else if (s == BR_IDLE && now - last_ping >= PING_EVERY_MS) { last_ping = now; bridge_ping(); }
    }
    ui_hud_timer(&hud);
    return k;
}

void deck_frame(void) { frames++; }

void deck_quiet(void) {
    if (rumble) WPAD_Rumble(0, 0);
    rumble = 0;
}

// ------------------------------------------------------------------ waiting with a live screen
static void say(const char *s) {
    switch (where) {
    case ON_CHAT:   ui_chat_status(ui, s, deck_chat_mem); break;
    case ON_TOOLS:  ui_tools_result("Working", "", s); break;
    case ON_SKETCH: ui_sketch_status(s); break;
    case ON_VISION: ui_vision_result(s); break;
    }
}

static uint32_t pump(void) {
    app_present();
    VIDEO_WaitVSync();
    return app_input();
}

static int stop_pressed(uint32_t k) {
    int x, y;
    app_cursor(&x, &y);
    return (k & (K_B | K_ESC)) || ((k & K_A) && ui_hit(x, y) == H_BACK);
}

// "Reading... 3 s", updated once per second
static void say_secs(const char *what, u64 t0, int *shown) {
    int s = (int)((now_ms() - t0) / 1000);
    if (s == *shown) return;
    *shown = s;
    char t[64];
    if (s) snprintf(t, sizeof t, "%s %d s", what, s);
    else snprintf(t, sizeof t, "%s", what);
    say(t);
}

// Claim the bridge. A background ping or a cancelled job may still be running, so wait for it: only then are the
// shared buffers free. Returns 1, or 0 with the reason in br.error ("" when the user stopped it).
static int br_claim(void) {
    br.error[0] = 0;
    if (!bridge_on) {
        snprintf(br.error, sizeof br.error, "The bridge is off. Set its address in %s/wai/config.ini.", root);
        return 0;
    }
    u64 t0 = now_ms();
    int shown = 0;
    while (bridge_poll(NULL) == BR_BUSY) {
        if (now_ms() - t0 > 300) say_secs("Connecting...", t0, &shown);
        if (stop_pressed(pump())) return 0;
    }
    foreground = 1;
    return 1;
}

// Wait for the queued job. 1 = done, 0 = failed or stopped (br.error is "" when stopped).
static int br_wait(int queued, const char *what) {
    u64 t0 = now_ms();
    int shown = -1, r = 0;
    BridgeState s;
    if (queued != 0) {
        foreground = 0;
        snprintf(br.error, sizeof br.error, "The bridge is busy. Try again.");
        return 0;
    }
    while ((s = bridge_poll(&br)) == BR_BUSY) {
        say_secs(what, t0, &shown);
        if (stop_pressed(pump())) {
            bridge_cancel();  // deck_tick collects it; br_claim waits for that before touching buffers again
            br.error[0] = 0;
            foreground = 0;
            return 0;
        }
    }
    app_keys_clear();  // keys typed while waiting must not act on the next screen
    r = s == BR_DONE && br.ok;
    if (!r && !br.error[0]) snprintf(br.error, sizeof br.error, "The bridge did not answer.");
    foreground = 0;
    last_ping = now_ms();
    return r;
}

// ------------------------------------------------------------------ tools
static const char *const card_title[DECK_TOOL_COUNT] = {"", "System status", "Notes", "Calculator", "Timer", "Vision", "Voice"};
static const char *source_name(DeckSource s) {
    static const char *const n[] = {"RULE", "NEEDLE v1", "NEEDLE 3", "USER"};
    return n[s];
}

static void fmt_duration(int s, char *out, size_t cap) {
    int h = s / 3600, m = s / 60 % 60, n = 0;
    s %= 60;
    out[0] = 0;
    if (h) n += snprintf(out + n, cap - n, "%d h", h);
    if (m) n += snprintf(out + n, cap - n, "%s%d min", n ? " " : "", m);
    if (s) snprintf(out + n, cap - n, "%s%d s", n ? " " : "", s);
}

static void run_status(void) {
    char rtt[16] = "--", temp[24] = "n/a (no sensor)";
    hud_fill();
    if (hud.rtt_ms >= 0) snprintf(rtt, sizeof rtt, "%d ms", hud.rtt_ms);
    if (hud.temp_c >= 0) snprintf(temp, sizeof temp, "%d C", hud.temp_c);
    snprintf(body, sizeof body,
             "CPU temperature: %s\nMEM1 free: %.2f MB\nMEM2 free: %.2f MB\nScreen: %d fps\nNetwork: %s\n"
             "Bridge: %s, round trip %s\nNeedle v1: %s",
             temp, hw.mem1_free / 1048576.0, hw.mem2_free / 1048576.0, hud.fps, hud.nic,
             !bridge_on ? "off" : hud.bridge_online ? "online" : "offline", rtt,
             nrt_ready() ? "ready in MEM1" : cfg.needle_local ? "not loaded" : "off");
    if (!nrt_ready() && cfg.needle_local && nrt_error()[0]) {
        size_t n = strlen(body);
        snprintf(body + n, sizeof body - n, " (%s)", nrt_error());
    }
}

static void run_notes(const DeckCall *c) {
    const char *text = note_text ? note_text : c->text;
    note_text = NULL;
    static char names[48][40];
    if (!storage_ok) { snprintf(body, sizeof body, "No SD card or USB drive, so there are no notes."); return; }
    switch (c->note_action) {
    case NOTE_LIST: {
        int n = note_list(dir_notes, names, 48);
        if (n < 0) { snprintf(body, sizeof body, "I could not read the notes folder."); return; }
        if (!n) { snprintf(body, sizeof body, "No notes yet. Try: save a note: buy milk"); return; }
        size_t u = (size_t)snprintf(body, sizeof body, "%d note%s:", n, n == 1 ? "" : "s");
        if (u >= sizeof body) u = sizeof body - 1;
        for (int i = 0; i < n && u < sizeof body; i++) {
            int k = snprintf(body + u, sizeof body - u, "\n%s", names[i]);
            if (k < 0) break;
            u = (size_t)k >= sizeof body - u ? sizeof body : u + (size_t)k;
        }
        return;
    }
    case NOTE_WRITE:
    case NOTE_APPEND: {
        // note_write can pick a free name by itself, but the card should say which one, so pick it here.
        char stem[40];
        snprintf(stem, sizeof stem, "%s", c->note_name);
        for (int i = 1; !stem[0] && i <= 999; i++) {
            char p[64];
            struct stat st;
            snprintf(p, sizeof p, "%s/note-%d.md", dir_notes, i);
            if (stat(p, &st) != 0) snprintf(stem, sizeof stem, "note-%d", i);
        }
        if (!stem[0] || note_write(dir_notes, stem, text, c->note_action == NOTE_APPEND) != 0)
            snprintf(body, sizeof body, "The note was not saved. The card may be full or locked.");
        else snprintf(body, sizeof body, "Saved to %s:\n%s", stem, text);
        return;
    }
    case NOTE_READ: {
        int u = snprintf(body, sizeof body, "%s:\n", c->note_name);
        if (u < 0 || (size_t)u >= sizeof body || note_read(dir_notes, c->note_name, body + u, sizeof body - (size_t)u) < 0)
            snprintf(body, sizeof body, "There is no note called %s.", c->note_name);
        return;
    }
    case NOTE_SEARCH: {
        static char hits[2048];
        int n = note_search(dir_notes, c->text, hits, sizeof hits);
        if (n < 0) snprintf(body, sizeof body, "I could not read the notes folder.");
        else if (!n) snprintf(body, sizeof body, "No note mentions \"%s\".", c->text);
        else snprintf(body, sizeof body, "%d match%s for \"%s\":\n%s", n, n == 1 ? "" : "es", c->text, hits);
        return;
    }
    }
}

// Tools that need no screen of their own. Fills body.
static void run_simple(const DeckCall *c) {
    body[0] = 0;
    switch (c->tool) {
    case DECK_STATUS: run_status(); break;
    case DECK_NOTES:  run_notes(c); break;
    case DECK_MATH: {
        double v;
        char err[64], num[48];
        if (math_eval(c->text, &v, err, sizeof err) != 0) { snprintf(body, sizeof body, "%s: %s.", c->text, err); break; }
        math_format(v, num, sizeof num);
        snprintf(body, sizeof body, "%s = %s", c->text, num);
        break;
    }
    case DECK_TIMER: {
        char d[40];
        timer_start(&timer, now_ms(), c->seconds, c->text);
        hud.timer_fired = 0;
        fmt_duration(c->seconds, d, sizeof d);
        if (c->text[0]) snprintf(body, sizeof body, "%s timer started: %s", d, c->text);
        else snprintf(body, sizeof body, "%s timer started.", d);
        break;
    }
    default: break;
    }
}

// ------------------------------------------------------------------ routing
static int needle_poll(void *ud) {
    static u64 last;
    u64 *t0 = ud, now = now_ms();
    if (now - last < 33) return 0;  // about 800 calls per run; the screen needs far fewer
    last = now;
    static int shown;
    if (now - *t0 < 40) shown = -1;
    say_secs("Needle v1 (about 25 s)...", *t0, &shown);
    app_present();
    return stop_pressed(app_input());
}

// Let a model choose the tool. explicit_ask: the user is on the Tools screen, so they do want a tool and any
// confidence will do. Returns 1 = tool, 0 = none fits, -1 = stopped by the user.
static int route_model(const char *msg, int explicit_ask, DeckCall *c) {
    if (bridge_on && bridge_online()) {
        if (!br_claim()) return -1;
        if (br_wait(bridge_tool(msg, deck_tool_schema_n3(), explicit_ask ? 0.0f : -1.0f), "Needle 3 is choosing...")) {
            if (!br.tool[0]) return 0;
            return deck_call_from_name(br.tool, msg, DECK_SRC_NEEDLE3, br.confidence, c);
        }
        if (!br.error[0]) return -1;
        // the bridge went away: fall through to the local model
    }
    if (nrt_ready() && (explicit_ask || cfg.needle_local == 2)) {
        static char text[512];
        char name[40];
        float conf = 0;
        u64 t0 = now_ms();
        int r = nrt_select(msg, deck_tool_schema(), needle_poll, &t0, text, sizeof text, &conf);
        if (r == 1) return -1;
        if (r == 0 && deck_first_call_name(text, name, sizeof name))
            return deck_call_from_name(name, msg, DECK_SRC_NEEDLE1, conf, c);
    }
    return 0;
}

// "save this", "save it as a note": stores what the last picture said
static int wants_save_seen(const char *msg) {
    static const char *const p[] = {"save the text", "save this", "save it", "save that", "note this down", "note that down", NULL};
    if (!last_seen[0] || strlen(msg) > 40 || strchr(msg, ':')) return 0;
    while (*msg == ' ') msg++;
    static const char *const tail[] = {"", "please", "as a note", "as note", "as a new note", "to my notes", "to notes", "in my notes",
                                       "to a note", "in a note", "to a note please", "in a note please", "from this picture", "from the picture",
                                       "as a note please", "to my notes please", NULL};
    for (int i = 0; p[i]; i++) {
        size_t n = strlen(p[i]);
        if (strncasecmp(msg, p[i], n) != 0) continue;
        char rest[48];
        clip(rest, sizeof rest, msg + n + strspn(msg + n, " ,"));
        for (size_t e = strlen(rest); e && strchr(" .!?", rest[e - 1]);) rest[--e] = 0;
        // "keep that in mind" and "save it for later" are conversation
        for (int j = 0; tail[j]; j++) if (!strcasecmp(rest, tail[j])) return 1;
    }
    return 0;
}

static void save_seen(DeckCall *c, DeckSource src) {
    memset(c, 0, sizeof *c);
    c->tool = DECK_NOTES;
    c->source = src;
    c->confidence = 1.0f;
    c->note_action = NOTE_WRITE;
    clip(c->text, sizeof c->text, last_seen);
    note_text = last_seen;  // the whole text, not the first 255 characters
}

// ------------------------------------------------------------------ files
static int cmp_name(const void *a, const void *b) { return strcasecmp(a, b); }

static int list_files(const char *dir, const char *const *ext) {
    int n = 0;
    DIR *d = storage_ok ? opendir(dir) : NULL;
    if (!d) return 0;
    struct dirent *de;
    while (n < MAX_FILES && (de = readdir(d)) != NULL) {
        size_t len = strlen(de->d_name);
        const char *dot = strrchr(de->d_name, '.');
        if (de->d_name[0] == '.' || !dot || len >= NAME_CAP) continue;
        for (int i = 0; ext[i]; i++)
            if (!strcasecmp(dot + 1, ext[i])) { strcpy(fnames[n++], de->d_name); break; }
    }
    closedir(d);
    qsort(fnames, (size_t)n, NAME_CAP, cmp_name);
    for (int i = 0; i < n; i++) fptr[i] = fnames[i];
    return n;
}

// Reads a whole file into media. The caller holds the bridge, so nothing else uses the buffer.
static size_t read_media(const char *dir, const char *name, const char **err) {
    char p[24 + NAME_CAP + 2];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    if (!media) { *err = "not enough memory"; return 0; }
    FILE *f = fopen(p, "rb");
    if (!f) { *err = "the file could not be opened"; return 0; }
    size_t n = fread(media, 1, MEDIA_BYTES, f);
    int more = n == MEDIA_BYTES && fgetc(f) != EOF, bad = ferror(f);
    fclose(f);
    if (bad || !n) { *err = "the file could not be read"; return 0; }
    if (more) { *err = "the file is over 1 MB"; return 0; }
    return n;
}

// ------------------------------------------------------------------ voice
// Transcribe s16 mono/stereo. The bridge must be claimed. Fills heard_buf; 1 = got words.
static int transcribe(const void *pcm, size_t bytes, int rate, int channels, int big_endian) {
    heard_buf[0] = 0;
    if (!br_wait(bridge_asr(pcm, bytes, rate, channels, big_endian), "Whistle is listening...")) return 0;
    const char *s = br.text;
    while (*s == ' ' || *s == '\n') s++;
    clip(heard_buf, sizeof heard_buf, s);
    if (!heard_buf[0]) snprintf(br.error, sizeof br.error, "I did not hear any words.");
    return heard_buf[0] != 0;
}

static void mic_meter(int on) {
    float secs = mic_bytes() / (2.0f * MIC_RATE);
    if (where == ON_CHAT) ui_chat_mic(on ? UI_MIC_REC : UI_MIC_OFF, mic_level(), secs);
    else if (on) {
        static int shown = -1;
        int t = (int)(secs * 5);  // five updates a second are enough
        if (t == shown) return;
        shown = t;
        char bar[21], line[96];
        int l = mic_level() / 5;
        for (int i = 0; i < 20; i++) bar[i] = i < l ? '=' : '.';
        bar[20] = 0;
        snprintf(line, sizeof line, "Speak now, then press A.\n%.1f / 5.0 s\n[%s]", secs, bar);
        say(line);
    }
}

static int send_recording(void) {
    const int16_t *pcm;
    size_t n = mic_stop(&pcm);
    if (where == ON_CHAT) ui_chat_mic(UI_MIC_OFF, 0, 0);
    if (n < MIC_RATE / 5 * 2) { snprintf(br.error, sizeof br.error, "That was too short."); return 0; }
    if (!br_claim()) return 0;
    if (where == ON_CHAT) ui_chat_mic(UI_MIC_SEND, 0, 0);
    int r = transcribe(pcm, n, MIC_RATE, 1, 1);
    if (where == ON_CHAT) ui_chat_mic(UI_MIC_OFF, 0, 0);
    return r;
}

// Record until A, 5 seconds, or B (which throws the recording away).
static int record_toggle(void) {
    if (!br_claim()) return 0;  // a cancelled upload may still be reading the microphone buffer
    foreground = 0;
    if (mic_start() != 0) { snprintf(br.error, sizeof br.error, "%s", mic_error()); return 0; }
    for (;;) {
        uint32_t k = pump();
        mic_meter(1);
        if (mic_poll() != MIC_RECORDING) {
            const int16_t *p;
            mic_stop(&p);
            mic_meter(0);
            snprintf(br.error, sizeof br.error, "%s", mic_error()[0] ? mic_error() : "The microphone stopped.");
            return 0;
        }
        if (stop_pressed(k)) {
            const int16_t *p;
            mic_stop(&p);
            mic_meter(0);
            br.error[0] = 0;
            return 0;
        }
        if ((k & (K_A | K_ENTER)) || mic_bytes() >= MIC_MAX_BYTES) return send_recording();
    }
}

static int transcribe_wav(const char *name) {
    const char *err = "";
    WavInfo w;
    if (!br_claim()) return 0;
    size_t n = read_media(dir_audio, name, &err);
    if (!n || wav_parse(media, n, &w, &err) != 0) {
        foreground = 0;
        snprintf(br.error, sizeof br.error, "%s: %s.", name, err);
        return 0;
    }
    return transcribe(w.pcm, w.bytes, w.rate, w.channels, 0);
}

static void tools_open(void) {
    where = ON_TOOLS;
    ui_tools_begin(ui, &hud);
}

// WAV picker, drawn in the result pane of the Tools screen. Fills heard_buf; 1 = got words.
static int pick_wav(void) {
    static const char *const ext[] = {"wav", NULL};
    static int sel;
    int n = list_files(dir_audio, ext), dirty = 1;
    if (!n) {
        snprintf(br.error, sizeof br.error, "No USB microphone, and no WAV files in %s.", dir_audio);
        return 0;
    }
    if (sel >= n) sel = 0;
    for (;;) {
        if (dirty) {
            size_t u = (size_t)snprintf(body, sizeof body, "No USB microphone. Choose a recording, then press A:");
            int top = sel < 7 ? 0 : sel - 6;
            for (int i = top; i < n && i < top + 8; i++)
                u += (size_t)snprintf(body + u, sizeof body - u, "\n%s %s", i == sel ? ">" : "  ", fnames[i]);
            ui_tools_result("Voice", "USER", body);
            dirty = 0;
        }
        uint32_t k = pump();
        if (k & K_UP) { sel = (sel + n - 1) % n; dirty = 1; }
        if (k & K_DOWN) { sel = (sel + 1) % n; dirty = 1; }
        if (stop_pressed(k)) { br.error[0] = 0; return 0; }
        if (k & (K_A | K_ENTER)) return transcribe_wav(fnames[sel]);
    }
}

void deck_chat_idle(void) {
    ui_chat_mic(bridge_on && mic_poll() == MIC_READY ? UI_MIC_IDLE : UI_MIC_OFF, 0, 0);
}

static void back_to_chat(void) {
    where = ON_CHAT;
    ui_chat_begin(ui);
}

static void voice_failed(void) {
    if (br.error[0]) ui_chat_card("Voice", "WHISTLE", -1, br.error);
    ui_chat_status(ui, "Press A to reply", deck_chat_mem);
}

int deck_push_to_talk(const char **heard) {
    where = ON_CHAT;
    *heard = NULL;
    if (!bridge_on) return PTT_TAP;
    int busy = bridge_poll(NULL) == BR_BUSY;  // do not record over a buffer that may still be uploading
    int rec = !busy && mic_poll() == MIC_READY && mic_start() == 0;
    int mic_failed = 0;
    u64 t0 = now_ms();
    while (app_held() & K_B) {
        u64 ms = now_ms() - t0;
        if (rec && ms > 250) mic_meter(1);
        if (rec && mic_poll() != MIC_RECORDING) { mic_failed = 1; break; }
        if (rec && mic_bytes() >= MIC_MAX_BYTES) break;
        if (!rec && ms > 250) ui_chat_status(ui, busy ? "Still connecting..." : "Release for WAV files", deck_chat_mem);
        pump();
    }
    if (!mic_failed && now_ms() - t0 <= 250) {
        const int16_t *p;
        if (rec) mic_stop(&p);
        return PTT_TAP;
    }
    int ok = 0;
    br.error[0] = 0;
    if (mic_failed) {
        const int16_t *p;
        mic_stop(&p);
        ui_chat_mic(UI_MIC_OFF, 0, 0);
        snprintf(br.error, sizeof br.error, "%s", mic_error()[0] ? mic_error() : "The microphone stopped.");
    } else if (rec) {
        ok = send_recording();
    } else if (!busy) {
        tools_open();
        ok = pick_wav();
        back_to_chat();
    } else {
        snprintf(br.error, sizeof br.error, "The bridge is still busy.");
    }
    if (ok) { *heard = heard_buf; return PTT_TEXT; }
    voice_failed();
    return PTT_NONE;
}

// ------------------------------------------------------------------ pictures
static struct { char title[32], source[12], text[1024]; int ms, set; } queued;

static void queue_card(const char *title, int ms, const char *text) {
    snprintf(queued.title, sizeof queued.title, "%s", title);
    strcpy(queued.source, "MIRAGE");
    clip(queued.text, sizeof queued.text, text);
    queued.ms = ms;
    queued.set = 1;
}

void deck_flush_card(void) {
    if (!queued.set) return;
    queued.set = 0;
    ui_chat_card(queued.title, queued.source, queued.ms, queued.text);
}

// Turns the reply in br into last_seen and shown text. 1 = something was found.
static int take_vlm(char *out, size_t cap) {
    const char *s = br.text;
    while (*s == ' ' || *s == '\n') s++;
    size_t u = (size_t)snprintf(out, cap, "%s", s);
    if (u >= cap) u = cap - 1;
    while (u && (out[u - 1] == '\n' || out[u - 1] == ' ')) out[--u] = 0;
    clip(last_seen, sizeof last_seen, out);
    if (br.objects[0]) {
        if (!u) snprintf(last_seen, sizeof last_seen, "Objects: %s", br.objects);
        snprintf(out + u, cap - u, "%sObjects: %s", u ? "\n" : "", br.objects);
    }
    return out[0] != 0;
}

// Screens without a text field: typed characters work like the buttons they are printed on.
static uint32_t typed_keys(void) {
    uint32_t k = 0;
    int c;
    while ((c = app_key()) > 0) k |= c == '+' || c == '=' ? K_PLUS : c == '-' ? K_MINUS : c == '1' ? K_SWAP_PREV : c == '2' ? K_SWAP_NEXT : 0;
    return k;
}

const char *deck_sketch_screen(void) {
    static const uint8_t ink[] = {1, 2, 3, 4, 5};
    static char out[1024];
    static uint8_t send_rgb[48];
    if (!sketch || !media || !work) return NULL;
    where = ON_SKETCH;
    ui_sketch_begin(ui, sketch);
    ui_sketch_status("A draw, B erase");
    int px = -1, py = 0, color = 0, tool = -1;
    int armed = 0;  // buttons still held from the last screen or a cancelled upload must not draw
    // On screen the ink glows on black. The model reads black ink on white paper better, so only the palette changes.
    memset(send_rgb, 0, sizeof send_rgb);
    send_rgb[0] = send_rgb[1] = send_rgb[2] = 255;
    app_keys_clear();
    for (;;) {
        uint32_t k = pump(), held = app_held();
        int x, y;
        app_cursor(&x, &y);
        int h = ui_hit(x, y);
        if (!held) armed = 1;
        k |= typed_keys();
        int erase = (held & K_B) != 0, on = armed && (held & (K_A | K_B)) && x >= 0 && y >= 0 && y < SKETCH_H && h == H_NONE;
        if (erase != tool || h != ui->hover) { tool = erase; ui_sketch_set(ui, h, erase); }
        if (on) {
            if (px < 0) { px = x; py = y; }
            ui_sketch_stroke(px, py, x, y, erase ? 0 : ink[color], erase ? 12 : 3);
            px = x;
            py = y;
        } else px = -1;
        if (k & K_PLUS) { color = (color + 1) % (int)sizeof ink; ui_sketch_status("Ink changed"); }
        if ((k & K_SWAP_NEXT) || ((k & K_A) && h == H_CLEAR)) { ui_sketch_clear(); ui_sketch_status("Cleared"); }
        if ((k & (K_ESC | K_MINUS)) || ((k & K_A) && h == H_BACK)) return NULL;
        if (!((k & (K_SWAP_PREV | K_ENTER)) || ((k & K_A) && h == H_ACTION))) continue;

        int any = 0;
        for (int i = 0; i < GW * SKETCH_H && !any; i++) any = sketch[i];
        if (!any) { ui_sketch_status("Draw something first"); continue; }
        armed = 0;
        px = -1;
        if (!br_claim()) { ui_sketch_status(br.error[0] ? "Bridge is off" : "Stopped"); continue; }
        size_t n = png_encode_indexed(sketch, GW, SKETCH_H, send_rgb, 16, media, WMSH_VLM_MAX_BYTES, work, IMG_WORK_BYTES);
        if (!n) { foreground = 0; ui_sketch_status("Drawing too complex"); continue; }
        if (!br_wait(bridge_vlm(media, n, WMSH_IMG_PNG, GW, SKETCH_H, WMSH_VLM_SKETCH), "Mirage reads...")) {
            ui_sketch_status(br.error[0] ? "Bridge error, try again" : "Stopped");
            continue;
        }
        if (!take_vlm(out, sizeof out) || (!br.text[0] && !ui->chat_mode)) { ui_sketch_status("No text found"); continue; }
        if (ui->chat_mode) queue_card("Sketch", br.rtt_ms, out);
        clip(heard_buf, sizeof heard_buf, br.text[0] ? last_seen : "");  // a drawing without words is only shown
        return heard_buf;
    }
}

// Loads, checks and previews an image. Keeps the file in media, so the bridge must be claimed.
static size_t load_image(int i, ImageInfo *info) {
    const char *err = "not a PNG or BMP image";
    size_t n = read_media(dir_images, fnames[i], &err);
    if (n && image_probe(media, n, info) == 0 &&
        image_decode_fit(media, n, preview, VIS_PREV_W, VIS_PREV_H, work, IMG_WORK_BYTES, &err) == 0) {
        ui_vision_preview(preview, NULL);
        return n;
    }
    ui_vision_preview(NULL, err);
    ui_vision_result(err);
    return 0;
}

// The bridge takes PNG only. Anything else is scaled to 640 x 480 in 16 grays, using the screen canvas as scratch.
static size_t convert_image(size_t n, ImageInfo *info, int nfiles, int sel, const uint8_t **png) {
    const char *err;
    uint8_t rgb[48];
    int ok = image_decode_fit(media, n, gfx_cv, GW, GH, work, IMG_WORK_BYTES, &err) == 0;
    if (ok) image_to_gray16(gfx_cv, GW * GH, media, rgb);
    ui_vision_begin(ui, fptr, nfiles, sel);
    ui_vision_preview(preview, NULL);
    if (!ok) return 0;
    *png = media + GW * GH;
    info->width = GW;
    info->height = GH;
    return png_encode_indexed(media, GW, GH, rgb, 16, media + GW * GH, MEDIA_BYTES - GW * GH, work, IMG_WORK_BYTES);
}

const char *deck_vision_screen(int mode) {
    static const char *const ext[] = {"png", "bmp", NULL};
    static char out[2560];
    static int sel;
    if (!preview || !media || !work) return NULL;
    where = ON_VISION;
    int n = list_files(dir_images, ext), shown = -1, have = 0;
    if (sel >= n) sel = 0;
    ui_vision_begin(ui, fptr, n, sel);
    if (mode && n) ui_vision_result(mode == WMSH_VLM_OCR ? "Choose a picture, then press A to read its text."
                                                         : "Choose a picture, then press A to describe it.");
    app_keys_clear();
    for (;;) {
        uint32_t k = pump();
        k |= typed_keys();
        int x, y;
        app_cursor(&x, &y);
        int h = ui_hit(x, y);
        if (n && (k & K_UP)) sel = (sel + n - 1) % n;
        if (n && (k & K_DOWN)) sel = (sel + 1) % n;
        if ((k & K_A) && h >= H_FILE0 && h - H_FILE0 < n) sel = h - H_FILE0;
        ui_vision_set(ui, sel, h);
        if (k & K_LEFT) ui_vision_scroll(-3);
        if (k & K_RIGHT) ui_vision_scroll(3);
        if (stop_pressed(k)) return NULL;
        if (have && (k & K_PLUS)) {
            DeckCall c;
            save_seen(&c, DECK_SRC_USER);
            run_simple(&c);
            ui_vision_result(body);
        }
        if (have && (k & K_MINUS)) {
            queue_card(have == WMSH_VLM_OCR ? "Picture text" : "Picture", br.rtt_ms, out);
            return "";  // open the chat with the card and wait for a question
        }
        int want = 0;
        if ((k & K_SWAP_PREV) || ((k & K_A) && h == H_OCR)) want = WMSH_VLM_OCR;
        if ((k & K_SWAP_NEXT) || ((k & K_A) && h == H_SCENE)) want = WMSH_VLM_SCENE;
        int show = (k & K_ENTER) || ((k & K_A) && h != H_OCR && h != H_SCENE);
        if (show && mode) want = mode;
        // A again on a picture that is already shown reads it: a GameCube pad has no button 1
        else if (show && !want && shown == sel && h < H_FILE0) want = WMSH_VLM_OCR;
        if (!n || (!show && !want)) continue;

        // Previews work without the bridge, but must not touch buffers of a job that is still ending.
        ImageInfo info;
        int claimed = br_claim();
        if (!claimed && (want || bridge_on)) { ui_vision_result(br.error[0] ? br.error : "Stopped."); if (bridge_on) continue; }
        if (!claimed && shown == sel) continue;
        size_t len = load_image(sel, &info);
        shown = len ? sel : -1;
        if (!len || !want || !claimed) { foreground = 0; continue; }
        have = 0;
        const uint8_t *png = media;
        if (!info.is_png || !info.bridge_ok || len > WMSH_VLM_MAX_BYTES) {
            len = convert_image(len, &info, n, sel, &png);
            if (!len || len > WMSH_VLM_MAX_BYTES) { foreground = 0; ui_vision_result("This image could not be converted."); continue; }
        }
        if (!br_wait(bridge_vlm(png, len, WMSH_IMG_PNG, info.width, info.height, want),
                     want == WMSH_VLM_OCR ? "Mirage is reading..." : "Mirage is looking...")) {
            ui_vision_result(br.error[0] ? br.error : "Stopped.");
            continue;
        }
        if (!take_vlm(out, sizeof out)) { ui_vision_result("Nothing found in this picture."); continue; }
        have = want;
        if (mode) { queue_card(want == WMSH_VLM_OCR ? "Picture text" : "Picture", br.rtt_ms, out); return ""; }
        static char line[sizeof out + 48];
        snprintf(line, sizeof line, "%s\n[+] save to notes   [-] ask about it in chat", out);
        ui_vision_result(line);
    }
}

// ------------------------------------------------------------------ chat
static void card(const DeckCall *c, u64 t0) {
    ui_chat_card(card_title[c->tool], source_name(c->source), (int)(now_ms() - t0), body);
}

int deck_chat_tool(const char *msg, const char **heard) {
    DeckCall c;
    u64 t0 = now_ms();
    where = ON_CHAT;
    *heard = NULL;
    if (wants_save_seen(msg)) save_seen(&c, DECK_SRC_RULE);
    else if (!deck_route_rules(msg, &c)) {
        int r = route_model(msg, 0, &c);
        if (r < 0) { ui_chat_card("Tool router", "", -1, "Stopped."); return 1; }
        if (!r) return 0;
    }
    if (c.tool == DECK_VISION) {
        queued.set = 0;
        deck_vision_screen(c.vlm_mode ? c.vlm_mode : WMSH_VLM_SCENE);
        back_to_chat();
        if (queued.set) deck_flush_card();
        else ui_chat_card("Vision", source_name(c.source), -1, "No picture was read.");
        return 1;
    }
    if (c.tool == DECK_VOICE) {
        int ok;
        if (bridge_on && mic_poll() != MIC_READY) {
            tools_open();
            ok = pick_wav();
            back_to_chat();
        } else {
            ui_chat_status(ui, "Speak, then press A", deck_chat_mem);
            ok = record_toggle();
        }
        if (ok) *heard = heard_buf;
        else voice_failed();
        return 1;
    }
    run_simple(&c);
    card(&c, t0);
    return 1;
}

const char *deck_with_context(const char *msg, char *buf, size_t cap) {
    static const char *const about[] = {"picture", "image", "photo", "drawing", "sketch", "the text", "it say", "it mean",
                                        "this mean", "is this", "is that", NULL};
    if (!last_seen[0]) return msg;
    for (int i = 0; about[i]; i++) {
        size_t n = strlen(about[i]);
        for (const char *p = msg; *p; p++)
            if (!strncasecmp(p, about[i], n)) {
                snprintf(buf, cap, "The picture says: \"%.120s\". %s", last_seen, msg);
                for (char *q = buf; *q; q++) if (*q == '\n') *q = ' ';
                return buf;
            }
    }
    return msg;
}

// ------------------------------------------------------------------ Tools screen
static void show_result(const DeckCall *c, const char *before) {
    static char all[sizeof body + sizeof heard_buf + 32];
    if (before) snprintf(all, sizeof all, "You said: %s\n\n%s", before, body);
    ui_tools_result(card_title[c->tool], source_name(c->source), before ? all : body);
}

static void tools_voice(void);

// Free text on the Tools screen: rules, then Needle. from_voice stops a transcript from starting the microphone again.
static void tools_request(const char *msg, int from_voice) {
    DeckCall c;
    int r = 1;
    if (!deck_route_rules(msg, &c)) r = route_model(msg, 1, &c);
    if (r == 1 && from_voice && c.tool == DECK_VOICE) r = 0;
    if (r != 1) {
        snprintf(body, sizeof body, r < 0 ? "Stopped." : from_voice ? "You said: %s\n\nNo tool fits that." : "No tool fits: %s", msg);
        ui_tools_result("Tool router", "", body);
        return;
    }
    if (c.tool == DECK_VOICE) { tools_voice(); return; }
    if (c.tool == DECK_VISION) {
        queued.set = 0;
        deck_vision_screen(c.vlm_mode ? c.vlm_mode : WMSH_VLM_SCENE);
        tools_open();
        snprintf(body, sizeof body, "%s", queued.set ? queued.text : "No picture was read.");
        queued.set = 0;
    } else run_simple(&c);
    show_result(&c, from_voice ? msg : NULL);
}

static void tools_voice(void) {
    static char said[sizeof heard_buf];
    int ok = 0;
    if (!bridge_on) br_claim();  // only sets the reason
    else ok = mic_poll() == MIC_READY ? record_toggle() : pick_wav();
    if (!ok) { ui_tools_result("Voice", "WHISTLE", br.error[0] ? br.error : "Stopped."); return; }
    strcpy(said, heard_buf);
    tools_request(said, 1);
}

// Arguments for one chosen tool. Plain input is enough: "buy milk", "12*7", "10".
static void tools_card(DeckTool t) {
    static char in[161];
    static const struct { const char *title, *info, *hint; } ask[] = {
        [DECK_NOTES] = {"Notes", "New note, or: list, read NAME, search WORDS", "Buy milk and eggs"},
        [DECK_MATH] = {"Calculator", "What should I calculate?", "(12 + 5) * 3"},
        [DECK_TIMER] = {"Timer", "How long? A plain number means minutes.", "10 minutes"}};
    DeckCall c;
    memset(&c, 0, sizeof c);
    c.tool = t;
    c.source = DECK_SRC_USER;
    if (t == DECK_STATUS) { run_simple(&c); show_result(&c, NULL); return; }
    if (t == DECK_VOICE) { tools_voice(); return; }
    in[0] = 0;
    int ok = app_ask(in, 160, 0, ask[t].title, ask[t].info, ask[t].hint, "Run");
    tools_open();
    if (!ok) return;
    int done = deck_call_from_name(deck_tool_name(t), in, DECK_SRC_USER, 1.0f, &c);
    // "See Anna about the note" is a new note, not a request for the list
    DeckCall sure;
    if (done && c.tool == DECK_NOTES && c.note_action == NOTE_LIST && (!deck_route_rules(in, &sure) || sure.tool != DECK_NOTES)) done = 0;
    if (!done) {
        memset(&c, 0, sizeof c);
        c.tool = t;
        c.source = DECK_SRC_USER;
        const char *arg = strchr(in, ' ');
        size_t w = arg ? (size_t)(arg - in) : strlen(in);
        if (arg) arg++;
#define VERB(s) (w == sizeof(s) - 1 && !strncasecmp(in, s, w))
        if (t == DECK_NOTES) {
            c.note_action = NOTE_WRITE;
            if (!arg && VERB("list")) c.note_action = NOTE_LIST;
            else if (arg && (VERB("search") || VERB("find"))) c.note_action = NOTE_SEARCH;
            else if (arg && (VERB("read") || VERB("open")) && note_sanitize(arg, c.note_name, sizeof c.note_name) == 0)
                c.note_action = NOTE_READ;
            snprintf(c.text, sizeof c.text, "%s", c.note_action == NOTE_SEARCH ? arg : in);
            done = 1;
        } else if (t == DECK_MATH) {
            snprintf(c.text, sizeof c.text, "%s", in);  // math_eval explains what is wrong
            done = 1;
        } else if (t == DECK_TIMER) {
            char *end;
            double m = strtod(in, &end);
            if (end != in && !*end && m > 0 && m <= 1440) { c.seconds = (int)(m * 60 + 0.5); done = c.seconds > 0; }
        }
#undef VERB
    }
    if (done) run_simple(&c);
    else snprintf(body, sizeof body, "I need a length up to 24 hours, such as 10 minutes.");
    show_result(&c, NULL);
}

static unsigned long long volume_free_mib(const char *root) {
    struct statvfs vfs;
    char probe[8];
    snprintf(probe, sizeof probe, "%s/", root);
    if (statvfs(probe, &vfs) != 0) return 0;
    return ((unsigned long long)vfs.f_bavail * (unsigned long long)vfs.f_frsize) / (1024ULL * 1024ULL);
}

static void nand_status_line(char *out, size_t cap, int dest) {
    char src[8] = "";
    int sd = na_volume_mounted("sd:");
    int usb = na_volume_mounted("usb:");
    if (na_find_source("sd:", "usb:", src, sizeof src) != 0) snprintf(src, sizeof src, "none");
    snprintf(out, cap, "Source %s. SD %s (%llu MiB free, golden %s).\nUSB %s (%llu MiB free, golden %s). Saving to %s%s%s.",
             src,
             sd ? "ready" : "missing", volume_free_mib("sd:"), na_golden_ready("sd:") ? "yes" : "no",
             usb ? "ready" : "missing", volume_free_mib("usb:"), na_golden_ready("usb:") ? "yes" : "no",
             (dest & NA_DEST_SD) ? "SD" : "",
             ((dest & NA_DEST_SD) && (dest & NA_DEST_USB)) ? " and " : "",
             (dest & NA_DEST_USB) ? "USB" : (!(dest & NA_DEST_SD) ? "nothing" : ""));
}

void deck_nand_screen(void) {
    int dest = 0, sel = 2, confirm = 0;
    char status[320];
    if (na_volume_mounted("sd:")) dest |= NA_DEST_SD;
    if (na_volume_mounted("usb:")) dest |= NA_DEST_USB;
    nand_status_line(status, sizeof status, dest);
    ui_nand_begin(ui, dest, sel, status);
    app_keys_clear();
    for (;;) {
        uint32_t k = pump();
        int x, y;
        app_cursor(&x, &y);
        int h = ui_hit(x, y);
        if (k & (K_LEFT | K_RIGHT | K_UP | K_DOWN)) {
            sel = ui_nand_next(sel, k & K_RIGHT ? 1 : k & K_LEFT ? -1 : 0, k & K_DOWN ? 1 : k & K_UP ? -1 : 0);
            if (confirm) {
                confirm = 0;
                nand_status_line(status, sizeof status, dest);
            }
        } else if (h == H_NAND_SD) sel = 0;
        else if (h == H_NAND_USB) sel = 1;
        else if (h == H_ACTION) sel = 2;
        ui_nand_set(ui, dest, sel, h, status);
        if (stop_pressed(k)) {
            if (confirm) {
                confirm = 0;
                nand_status_line(status, sizeof status, dest);
                ui_nand_set(ui, dest, sel, h, status);
                continue;
            }
            return;
        }
        int activate = (k & K_ENTER) ||
                       ((k & K_A) && (x < 0 || h == H_NONE || h == H_NAND_SD || h == H_NAND_USB || h == H_ACTION));
        if (activate) {
            int target = h == H_NAND_SD ? 0 : h == H_NAND_USB ? 1 : h == H_ACTION ? 2 : sel;
            if (target == 2) {
                NaConfig cfg;
                NaResult res;
                char src[8];
                na_config_default(&cfg);
#ifdef DECK_HOST_TEST
                cfg.fixture = 1;
                cfg.min_free = 1;
#endif
                if (!dest) {
                    snprintf(status, sizeof status, "Select SD, USB, or both before archiving.");
                    confirm = 0;
                } else if (!confirm) {
                    snprintf(status, sizeof status, "Confirm: A copies nand.bin and keys.bin to the selected volumes. B cancels.");
                    confirm = 1;
                } else if (na_find_source("sd:", "usb:", src, sizeof src) != 0) {
                    snprintf(status, sizeof status, "No nand.bin and keys.bin pair on SD or USB.");
                    confirm = 0;
                } else {
                    snprintf(status, sizeof status, "Copying BootMii files. This can take several minutes.");
                    ui_nand_set(ui, dest, sel, h, status);
                    app_present();
                    if (na_archive_dests(src, "sd:", "usb:", (unsigned)dest, "4.3U", &cfg, &res) == 0) {
                        snprintf(status, sizeof status, "Archived to %.180s\nSHA-256 %.64s", res.dest, res.nand_sha256);
                    } else if (res.dest[0]) {
                        snprintf(status, sizeof status, "Saved %.108s (SHA %.16s...)\nERROR: %.150s",
                                 res.dest, res.nand_sha256, res.error);
                    } else {
                        snprintf(status, sizeof status, "ERROR: %s", res.error);
                    }
                    confirm = 0;
                }
            } else if (target == 0) {
                dest ^= NA_DEST_SD;
                confirm = 0;
                nand_status_line(status, sizeof status, dest);
            } else if (target == 1) {
                dest ^= NA_DEST_USB;
                confirm = 0;
                nand_status_line(status, sizeof status, dest);
            }
            ui_nand_set(ui, dest, sel, h, status);
        }
    }
}

void deck_tools_screen(void) {
    static int sel;
    static char in[161];
    tools_open();
    app_keys_clear();
    for (;;) {
        uint32_t k = pump();
        int x, y, c, ask = 0, first = 0;
        app_cursor(&x, &y);
        int h = ui_hit(x, y);
        ui_tools_status(&hud);
        if (k & (K_LEFT | K_RIGHT | K_UP | K_DOWN))
            sel = ui_tools_next(sel, k & K_RIGHT ? 1 : k & K_LEFT ? -1 : 0, k & K_DOWN ? 1 : k & K_UP ? -1 : 0);
        else if (h >= H_TOOL0 && h < H_TOOL0 + 7) sel = h - H_TOOL0;
        ui_tools_set(ui, sel, h);
        if (k & K_PLUS) ui_tools_scroll(3);
        if (k & K_MINUS) ui_tools_scroll(-3);
        if (stop_pressed(k)) return;
        if ((c = app_key()) > 0 && c != 8) { app_keys_clear(); ask = 1; first = c; }
        if (k & K_SWAP_PREV) ask = 1;
        if (ask) {
            in[0] = 0;
            int ok = app_ask(in, 160, first, "Ask for a tool", "Needle picks the tool for you.", "Remind me in 20 minutes", "Run");
            tools_open();
            if (ok) tools_request(in, 0);
        } else if (k & (K_A | K_ENTER)) {
            if (sel == 6) {
                deck_nand_screen();
                tools_open();
            } else if (sel + 1 == DECK_VISION) {
                queued.set = 0;
                const char *r = deck_vision_screen(0);
                tools_open();
                if (r && queued.set) {  // "ask about it" also works from here: the card waits in the chat
                    snprintf(body, sizeof body, "%s\n\nOpen the chat to ask about this picture.", queued.text);
                    ui_tools_result("Vision", "MIRAGE", body);
                }
            } else tools_card((DeckTool)(sel + 1));
        }
    }
}

#ifdef DECK_SELFTEST
// ------------------------------------------------------------------ on-console self-test
void deck_log(const char *fmt, ...) {
    char p[40];
    va_list ap;
    snprintf(p, sizeof p, "%s/wai/selftest.log", root);
    FILE *f = fopen(p, "a");
    if (!f) return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);  // closed every time, so a crash keeps everything before it
}

static void log_mem(const char *tag) {
    hw_status(&hw);
    deck_log("mem %s: mem1_free=%u mem2_free=%u heap_used=%u\n", tag, (unsigned)hw.mem1_free, (unsigned)hw.mem2_free,
             (unsigned)hw.heap_used);
}

static int no_stop(void *ud) { (void)ud; app_present(); return 0; }

int deck_heap_ok(void) {
    uint32_t brk = (uint32_t)(uintptr_t)sbrk(0);
    return brk >= 0x80000000u && brk < 0x81800000u;  // malloc must never grow into MEM2: switching models rewinds it
}

void deck_selftest(void) {
    DeckCall c;
    where = ON_TOOLS;
    ui_tools_begin(ui, &hud);
    say("Self-test running. This takes a few minutes.");
    app_present();
    log_mem("start");
    deck_log("needle ready=%d mem1=%u mem2=%u spillovers=%d err='%s'\n", nrt_ready(), (unsigned)nrt_mem1_bytes(),
             (unsigned)nrt_mem2_bytes(), nrt_spillovers(), nrt_error());
    u64 t0 = now_ms();
    int parity = nrt_parity();
    deck_log("needle parity %d/10 in %u ms\n", parity, (unsigned)(now_ms() - t0));

    static const char *const ask[] = {"Buzz me in ten minutes", "Look in my notes for the parcel", "Give me the square root of 81",
                                      "How warm are you running?", "Tell me about pictures of the moon"};
    for (int i = 0; i < 5; i++) {
        static char text[512];
        char name[40] = "";
        float conf = 0;
        t0 = now_ms();
        int r = nrt_select(ask[i], deck_tool_schema(), no_stop, NULL, text, sizeof text, &conf);
        int known = r == 0 && deck_first_call_name(text, name, sizeof name);
        int use = known && deck_call_from_name(name, ask[i], DECK_SRC_NEEDLE1, conf, &c);
        deck_log("needle1 '%s' -> r=%d %s used=%d %u ms\n", ask[i], r, known ? name : "none", use, (unsigned)(now_ms() - t0));
    }

    static const char *const cmd[] = {"what is 48 times 17", "save a note called selftest: hello from the Wii", "read my selftest note",
                                      "search my notes for hello", "show my notes", "set a timer for 2 seconds", "system status"};
    for (int i = 0; i < 7; i++) {
        int r = deck_route_rules(cmd[i], &c);
        if (r) run_simple(&c);
        deck_log("tool '%s' -> %s: %s\n", cmd[i], r ? deck_tool_name(c.tool) : "none", r ? body : "");
    }
    t0 = now_ms();
    while (!timer.fired && now_ms() - t0 < 4000) pump();
    deck_log("timer fired=%d after %u ms\n", timer.fired, (unsigned)(now_ms() - t0));
    timer.fired = hud.timer_fired = 0;

    // bridge: wait for the first ping, then one job of each kind
    t0 = now_ms();
    while (bridge_on && !bridge_online() && now_ms() - t0 < 60000) pump();
    deck_log("bridge on=%d online=%d nic=%s rtt=%d after %u ms\n", bridge_on, bridge_online(), nic_name(), bridge_rtt_ms(),
             (unsigned)(now_ms() - t0));
    if (bridge_on && bridge_online()) {
        for (int i = 0; i < 5; i++) {
            if (!br_claim()) break;
            int ok = br_wait(bridge_tool(ask[i], deck_tool_schema_n3(), 0.0f), "Needle 3");
            deck_log("needle3 '%s' -> ok=%d %s conf=%.2f engine=%d ms total=%d ms %s\n", ask[i], ok, br.tool, br.confidence,
                     br.engine_ms, br.rtt_ms, br.error);
        }
        static const char *const wav[] = {"wav", NULL}, *const img[] = {"png", "bmp", NULL};
        int n = list_files(dir_audio, wav);
        for (int i = 0; i < n && i < 4; i++) {
            int ok = transcribe_wav(fnames[i]);
            deck_log("whistle %s -> ok=%d '%s' engine=%d ms total=%d ms %s\n", fnames[i], ok, heard_buf, br.engine_ms, br.rtt_ms, br.error);
        }
        where = ON_VISION;
        n = list_files(dir_images, img);
        ui_vision_begin(ui, fptr, n, 0);
        for (int i = 0; i < n && i < 4; i++) {
            ImageInfo info;
            const uint8_t *png = media;
            if (!br_claim()) break;
            u64 t1 = now_ms();
            size_t len = load_image(i, &info);
            if (len && (!info.is_png || !info.bridge_ok)) len = convert_image(len, &info, n, i, &png);
            unsigned prep = (unsigned)(now_ms() - t1);
            if (!len) { foreground = 0; deck_log("mirage %s -> not decoded\n", fnames[i]); continue; }
            int ok = br_wait(bridge_vlm(png, len, WMSH_IMG_PNG, info.width, info.height, WMSH_VLM_OCR), "Mirage");
            deck_log("mirage %s -> ok=%d '%s' prep=%u ms engine=%d ms total=%d ms %s\n", fnames[i], ok, ok ? br.text : "", prep,
                     br.engine_ms, br.rtt_ms, br.error);
        }
        // a drawn sketch: the letters H I
        uint8_t rgb[48] = {255, 255, 255};
        where = ON_SKETCH;
        ui_sketch_begin(ui, sketch);
        ui_sketch_clear();
        ui_sketch_stroke(180, 100, 180, 320, 1, 6);
        ui_sketch_stroke(300, 100, 300, 320, 1, 6);
        ui_sketch_stroke(180, 210, 300, 210, 1, 6);
        ui_sketch_stroke(420, 100, 420, 320, 1, 6);
        app_present();
        if (br_claim()) {
            t0 = now_ms();
            size_t len = png_encode_indexed(sketch, GW, SKETCH_H, rgb, 16, media, WMSH_VLM_MAX_BYTES, work, IMG_WORK_BYTES);
            unsigned enc = (unsigned)(now_ms() - t0);
            int ok = br_wait(bridge_vlm(media, len, WMSH_IMG_PNG, GW, SKETCH_H, WMSH_VLM_SKETCH), "Mirage");
            deck_log("sketch png=%u bytes encode=%u ms -> ok=%d '%s' engine=%d ms total=%d ms %s\n", (unsigned)len, enc, ok,
                     ok ? br.text : "", br.engine_ms, br.rtt_ms, br.error);
        }
        ui_sketch_clear();
    }
    deck_log("mic state=%d bytes=%u error='%s'\n", (int)mic_poll(), (unsigned)mic_bytes(), mic_error());
    log_mem("after tools");
}
#endif
