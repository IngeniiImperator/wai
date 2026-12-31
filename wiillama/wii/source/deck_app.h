// NC-Deck v2.5 application layer: tool execution, voice, sketch, vision, and the Tools screen.
// Runs on the main thread. main.c owns the pads, the framebuffer, and the chat model.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef WIILLAMA_DECK_APP_H
#define WIILLAMA_DECK_APP_H
#include <stddef.h>
#include <stdint.h>
#include "ui.h"
#include "deck_tools.h"

enum { K_UP = 1, K_DOWN = 2, K_LEFT = 4, K_RIGHT = 8, K_A = 16, K_B = 32, K_HOME = 64, K_PLUS = 128, K_MINUS = 256,
       K_ENTER = 512, K_ESC = 1024, K_SWAP_NEXT = 2048, K_SWAP_PREV = 4096 };

// ---- provided by main.c
uint32_t app_input(void);           // scan pads and keyboards once; also calls deck_tick
uint32_t app_held(void);            // K_A | K_B while held
void     app_present(void);
void     app_cursor(int *x, int *y);  // -100 when not pointing
int      app_key(void);             // next typed character, or -1
void     app_keys_clear(void);
int      app_ask(char *buf, int maxlen, int first_char, const char *title, const char *info,
                 const char *placeholder, const char *go);  // 1 = submitted

// ---- boot and exit, in this order
void deck_boot(void *(*mem2_alloc)(size_t), int fat_ok);  // Needle, bridge and media memory; before the model scan
void deck_mic_boot(void *(*mem2_alloc)(size_t));          // after the USB keyboard driver
void deck_start(UI *u);                                   // after mem2_model_base is recorded: starts the bridge
void deck_shutdown(void);
uint32_t deck_tick(uint32_t keys);  // once per input scan; returns keys minus a press that dismissed the timer alert
void deck_quiet(void);              // stop the timer rumble before a long wait without input scans
void deck_frame(void);              // once per presented frame

// ---- chat
extern float deck_chat_mem;         // memory bar value shown while a tool works on the chat screen
// Runs a tool for msg and shows its card. Returns 0 when the message is for the chat model.
// When a voice tool ran, *heard points at the transcript to send next, otherwise NULL.
int deck_chat_tool(const char *msg, const char **heard);
// Adds the text read from the last picture when msg asks about it. Returns msg or buf.
const char *deck_with_context(const char *msg, char *buf, size_t cap);
void deck_chat_idle(void);          // call every frame while the chat waits for input
enum { PTT_TAP = 0, PTT_TEXT, PTT_NONE };
int deck_push_to_talk(const char **heard);  // call when B goes down. PTT_TAP = short press: leave the chat
void deck_flush_card(void);         // draws a card queued by the sketch or vision screen, after ui_chat_begin

// ---- screens. A non-NULL result is text to send to the chat model or to use as a story prompt.
void deck_tools_screen(void);
void deck_nand_screen(void);
const char *deck_sketch_screen(void);
const char *deck_vision_screen(int mode);  // mode 0, or WMSH_VLM_OCR / WMSH_VLM_SCENE when asked for by a message

#ifdef DECK_SELFTEST
int  deck_heap_ok(void);            // 1 while malloc is still inside MEM1
void deck_selftest(void);           // writes SD:/wai/selftest.log
void deck_log(const char *fmt, ...);
#endif
#endif
