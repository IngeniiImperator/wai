// WiiLlama UI: console-menu-inspired channel grid, story view, loading screen.
#ifndef WIILLAMA_UI_H
#define WIILLAMA_UI_H
#include <stdint.h>

#define NPROMPTS 8
#define NTILES 13
#define TILE_TYPE NPROMPTS      // the 'type your own prompt' / 'ask anything' tile
#define TILE_CONT (NPROMPTS + 1) // 'continue chat' tile (chat mode, when a conversation exists)
#define TILE_TOOLS 10
#define TILE_SKETCH 11
#define TILE_NAND 12            // NAND vault: choose SD, USB, or both backups
extern const char *const *ui_prompts;
extern const char *const ui_story_prompts[NPROMPTS], *const ui_chat_prompts[NPROMPTS];

// hit/hover targets
enum { H_NONE = -1, H_TEMP = 100, H_MODEL = 101, H_BACK = 200, H_ACTION = 201,
       H_CLEAR = 202,               // sketch: clear
       H_OCR = 203, H_SCENE = 204,  // vision: read text, describe
       H_KEY = 300,
       H_TOOL0 = 500,               // tools: H_TOOL0 + card index 0..6
       H_NAND_SD = 600, H_NAND_USB = 601,
       H_FILE0 = 1000 };            // vision: H_FILE0 + index into the names array (scrolling included)

// on-screen keyboard special keys
enum { OSK_DEL = 1, OSK_SHIFT = 2, OSK_CLEAR = 3, OSK_START = 4 };

typedef struct {
    int sel;      // selected tile (0..NPROMPTS-1)
    int hover;    // H_* or tile index
    float temp;
    const char *model_badge;  // e.g. "15M"
    const char *model_desc;   // shown under the grid
    int n_models;             // count of offline models available to swap
    int chat_mode;            // chat model loaded: chat UI instead of stories
    int has_chat;             // a conversation exists (shows 'Continue chat')
    int hour, min, wday, mon, mday;  // clock
} UI;

// Live deck state, filled by main.c. Strings are copied when drawn; NULL is allowed.
typedef struct {
    uint32_t mem1_free, mem2_free;  // bytes
    int temp_c;                     // -1 = shown as n/a
    int fps;
    const char *nic;
    int rtt_ms;                     // -1 = shown as --
    int bridge_online, needle_ready;
    int timer_left;                 // seconds, 0 = no timer running
    int timer_fired;                // 1 from expiry until the user dismisses it: shows the TIME UP alert
    const char *mic_state;          // short text on the Voice card, NULL = "Push to talk"
} DeckHud;

// Backdrop cache: GW * GH words, caller allocated (MEM2). Call before ui_init. Without it, a plain gradient is used.
void ui_set_backdrop(uint32_t *buf);
void ui_init(uint32_t *canvas);

void ui_loading(const char *title, const char *sub, float frac);

void ui_home(UI *u);                  // full redraw
void ui_home_set(UI *u, int sel, int hover);  // partial redraw of changed tiles/bubbles
// D-pad: next selection (tile index, H_TEMP or H_MODEL) from sel. Skips TILE_CONT when there is no chat.
int ui_home_next(const UI *u, int sel, int dx, int dy);
void ui_home_temp(UI *u);             // temperature bubble changed
void ui_home_clock(UI *u);            // clock changed

void ui_story_begin(UI *u, int color, const char *prompt);  // color: tile index (NPROMPTS = custom)
void ui_story_emit(const char *piece);  // stream a token piece (word-wrapped, auto-scroll)
void ui_story_flush(void);
void ui_story_status(UI *u, int ntok, int maxtok, float tps, int generating);
int ui_story_scroll(int lines);  // after generation: +down/-up; 99999 = jump to end
void ui_story_set_hover(UI *u, int hover, int generating);

void ui_input_begin(UI *u, const char *title, const char *info, const char *placeholder, const char *go_label);
void ui_input_field(UI *u, const char *text, int maxlen, int caret_on, int kb_connected);
void ui_input_set_hover(UI *u, int hover, int can_start);
void ui_osk_set(int focus, int shift, int start_ok);  // focused key (-1 none), shift state
char ui_osk_char(int idx);                           // key -> char or OSK_* code
int ui_osk_move(int idx, int dx, int dy);            // D-pad navigation

// chat screen
void ui_chat_begin(UI *u);                         // draw screen + whole transcript
void ui_chat_clear(void);                          // forget all messages
void ui_chat_add(int role, const char *text);      // role 0 = user, 1 = assistant, 2 = notice, 3 = tool card
void ui_chat_stream(const char *piece);            // append to the last (assistant) message, redraw it
void ui_chat_status(UI *u, const char *text, float mem_frac);
void ui_chat_set_hover(UI *u, int hover, int busy);
int ui_chat_scroll(int lines);
int ui_chat_count(void);
// Tool card: source is RULE, NEEDLE v1, NEEDLE 3 or USER; ms < 0 hides the time. Text is kept exactly ('*', '#').
// On the chat screen it is drawn at once and scrolled into view; elsewhere it appears at the next ui_chat_begin.
void ui_chat_card(const char *title, const char *source, int ms, const char *body);
// Push-to-talk overlay in the status bar. level 0..100 and secs 0..5 are used while recording. Redraws only on
// change, so call it every frame. ui_chat_status text set during REC or SEND appears after they end.
enum { UI_MIC_OFF = 0, UI_MIC_IDLE, UI_MIC_REC, UI_MIC_SEND };
void ui_chat_mic(int state, int level, float secs);

// timer badge on home and on every card screen (chat, tools, vision, story, input); not on sketch. Call it every
// frame: it redraws only on change, and the alert flashes every 24 calls. Full redraws keep the badge.
void ui_hud_timer(const DeckHud *h);

// tools screen: cards 0 System status, 1 Notes, 2 Calculator, 3 Timer, 4 Vision, 5 Voice, 6 NAND vault.
// H_BACK = B, H_ACTION = A (run). Selection and last result survive leaving the screen.
void ui_tools_begin(UI *u, const DeckHud *h);
void ui_tools_set(UI *u, int sel, int hover);        // sel -1 = keep; partial redraw
int ui_tools_next(int sel, int dx, int dy);          // D-pad navigation, wraps
void ui_tools_result(const char *title, const char *source, const char *text);  // text is copied
int ui_tools_scroll(int lines);                      // +down/-up, 1 = moved
void ui_tools_status(const DeckHud *h);              // redraws only fields that changed

// NAND vault: choose SD, USB, or both as archive destinations. dest bits: 1 SD, 2 USB.
void ui_nand_begin(UI *u, int dest, int sel, const char *status);
void ui_nand_set(UI *u, int dest, int sel, int hover, const char *status);
int ui_nand_next(int sel, int dx, int dy);           // 0 SD, 1 USB, 2 archive button

// sketch screen: canvas is GW * GH palette indexes owned by the caller. begin shows what it already holds, so
// zero it (or call ui_sketch_clear after begin) for a new drawing. Rows from SKETCH_H down stay 0.
// H_ACTION = send, H_CLEAR = clear, H_BACK = back. Draw only when ui_hit is H_NONE and y < SKETCH_H.
#define SKETCH_H 430
void ui_sketch_begin(UI *u, uint8_t *canvas);
void ui_sketch_set(UI *u, int hover, int tool);      // tool 0 = draw, 1 = erase (highlighted)
void ui_sketch_stroke(int x0, int y0, int x1, int y1, int color, int radius);  // color 0..15, 0 erases
void ui_sketch_clear(void);
int ui_sketch_palette(uint8_t rgb[48]);              // returns the number of colors (16); 0 is the background
void ui_sketch_status(const char *text);             // about 22 characters fit

// vision screen: H_ACTION = preview, H_OCR, H_SCENE, H_BACK, H_FILE0 + i.
// names must stay valid while the screen is open; n = 0 shows the empty-folder message.
#define VIS_PREV_W 288
#define VIS_PREV_H 216
void ui_vision_begin(UI *u, const char *const *names, int n, int sel);
void ui_vision_set(UI *u, int sel, int hover);       // sel -1 = keep; scrolls the list to the selection
void ui_vision_preview(const uint32_t *px, const char *note);  // px: VIS_PREV_W * VIS_PREV_H; NULL shows note
void ui_vision_result(const char *text);             // also for progress such as "Reading text..."; text is copied
int ui_vision_scroll(int lines);                     // result text, +down/-up, 1 = moved

int ui_hit(int x, int y);  // target under pointer on the current screen

// pointer sprite (ARGB, 0xAARRGGBB), size x size, hotspot at center
#define CURSOR_SIZE 36
const uint32_t *ui_cursor(void);
#endif
