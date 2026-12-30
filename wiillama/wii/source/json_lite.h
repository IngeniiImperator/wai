// Small bounded JSON reader and string escaper. No heap, no recursion, no NUL terminator needed on input.
//
// json_parse checks the whole document once. Every other call takes a span it returned (or a child span) and
// never reads outside it, so key lookups cannot match text inside strings or nested objects.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef WIILLAMA_JSON_LITE_H
#define WIILLAMA_JSON_LITE_H
#include <stddef.h>
#include <stdint.h>

#define JSON_MAX_DEPTH 32

typedef enum {
    JSON_BAD = 0, JSON_OBJECT, JSON_ARRAY, JSON_STRING, JSON_NUMBER, JSON_BOOL, JSON_NULL
} JsonType;

typedef struct { const char *p; size_t n; } JsonSpan;   // exactly one value, no surrounding whitespace

int      json_parse(const void *buf, size_t n, JsonSpan *root);  // 0 = one valid document, -1 = anything else
JsonType json_type(JsonSpan v);

int json_get(JsonSpan obj, const char *key, JsonSpan *out);      // 1 = found (first match), 0 = absent
int json_next(JsonSpan arr, size_t *pos, JsonSpan *item);        // 1 = item, 0 = end; start with *pos = 0
int json_next_cp(JsonSpan str, size_t *pos, uint32_t *cp);       // decoded code points; bad UTF-8 gives U+FFFD

// UTF-8, always NUL-terminated when cap > 0, cut on a character boundary. Returns the untruncated length
// (so >= cap means it did not fit), or -1 when v is not a string. U+0000 becomes U+FFFD.
int json_string(JsonSpan v, char *out, size_t cap);
int json_number(JsonSpan v, double *out);                        // 0 / -1
int json_bool(JsonSpan v, int *out);                             // 0 / -1

// Escapes NUL-terminated s for use between quotes (quotes not added). Bad UTF-8 bytes become '?'.
// Returns the length written, or -1 when it does not fit.
int json_escape(const char *s, char *out, size_t cap);

#endif
