// NC-Deck tools: deterministic routing, model-call validation, calculator, notes, and timer.
// Host-portable C99 (no libogc). Models only choose a tool; arguments come from the user's own words.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef WIILLAMA_DECK_TOOLS_H
#define WIILLAMA_DECK_TOOLS_H
#include <stddef.h>
#include <stdint.h>

typedef enum {
    DECK_NONE = 0,
    DECK_STATUS,
    DECK_NOTES,
    DECK_MATH,
    DECK_TIMER,
    DECK_VISION,
    DECK_VOICE,
    DECK_TOOL_COUNT
} DeckTool;

typedef enum { DECK_SRC_RULE = 0, DECK_SRC_NEEDLE1, DECK_SRC_NEEDLE3, DECK_SRC_USER } DeckSource;
typedef enum { NOTE_LIST = 0, NOTE_WRITE, NOTE_APPEND, NOTE_READ, NOTE_SEARCH } NoteAction;

typedef struct {
    DeckTool   tool;
    DeckSource source;
    float      confidence;   // 1.0 for rules
    NoteAction note_action;
    char       note_name[40];  // sanitized stem, "" = choose automatically
    char       text[256];      // note body, search words, or math expression
    int        seconds;        // timer length, 1..86400
    int        vlm_mode;       // WMSH_VLM_OCR (1), WMSH_VLM_SCENE (2)
} DeckCall;

const char *deck_tool_name(DeckTool t);  // "system_status", "sd_notes", ... ("" for DECK_NONE)
const char *deck_tool_schema(void);      // JSON array of all six tools in the flat form Needle v1 was tested with
const char *deck_tool_schema_n3(void);   // the same tools as JSON Schema with longer descriptions, for Needle 3

// Exact-rule router. Returns 1 and fills *out only when the message is unambiguous, else 0.
int deck_route_rules(const char *msg, DeckCall *out);
// Turn a model's chosen tool name into a safe call. Arguments are re-derived from msg, never trusted from
// the model. Returns 1 when complete, 0 when the tool is unknown or msg lacks a required argument.
int deck_call_from_name(const char *name, const char *msg, DeckSource src, float confidence, DeckCall *out);
// First tool name in Needle v1 output such as `<tool_call> [{"name":"x",...`. Returns 1 on a known tool.
int deck_first_call_name(const char *model_text, char *name, size_t cap);

// Exact expression evaluator: + - * / ^ %, parentheses, unary minus, sqrt, words such as "times" and
// "percent of". Returns 0 on success, -1 with a short message in err.
int math_eval(const char *expr, double *value, char *err, size_t err_cap);
void math_format(double v, char *out, size_t cap);

// Notes live in one flat directory as <stem>.md. Every name passes note_sanitize, so no path can escape root.
#define NOTE_MAX_BYTES 8192
int note_sanitize(const char *in, char *out, size_t cap);  // 0 = ok, -1 = nothing usable
int note_write(const char *root, const char *stem, const char *text, int append);  // atomic replace; 0 / -1
int note_read(const char *root, const char *stem, char *out, size_t cap);          // bytes, or -1
int note_list(const char *root, char names[][40], int max);                        // count, sorted, or -1
int note_search(const char *root, const char *words, char *out, size_t cap);       // number of matching lines, or -1

// One countdown. now_ms is any monotonic millisecond clock.
typedef struct { uint64_t end_ms; int active, fired; char label[40]; } DeckTimer;
void timer_start(DeckTimer *t, uint64_t now_ms, int seconds, const char *label);
int  timer_left(const DeckTimer *t, uint64_t now_ms);  // whole seconds left, rounded up; 0 when idle or due
int  timer_poll(DeckTimer *t, uint64_t now_ms);        // 1 exactly once, when it expires

#endif
