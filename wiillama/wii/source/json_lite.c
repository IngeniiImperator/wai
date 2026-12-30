// Small bounded JSON reader and string escaper (see json_lite.h).
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#include "json_lite.h"

#include <limits.h>
#include <string.h>

/* ------------------------------------------------------------------ scanning */
static size_t skip_ws(const char *p, size_t n, size_t i) {
    while (i < n && (p[i] == ' ' || p[i] == '\t' || p[i] == '\n' || p[i] == '\r')) i++;
    return i;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int is_digit(const char *p, size_t n, size_t i) { return i < n && p[i] >= '0' && p[i] <= '9'; }

// Each scan_* takes the index of the first byte and returns the index after the value, or 0 when malformed.
static size_t scan_string(const char *p, size_t n, size_t i) {
    if (i >= n || p[i] != '"') return 0;
    for (i++; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c == '"') return i + 1;
        if (c < 0x20) return 0;
        if (c != '\\') continue;
        if (++i >= n) return 0;
        if (p[i] == 'u') {
            for (int k = 0; k < 4; k++) if (++i >= n || hex_val(p[i]) < 0) return 0;
        } else if (p[i] == '\0' || !strchr("\"\\/bfnrt", p[i])) {
            return 0;
        }
    }
    return 0;
}

static size_t scan_number(const char *p, size_t n, size_t i) {
    if (i < n && p[i] == '-') i++;
    if (!is_digit(p, n, i)) return 0;
    if (p[i] == '0') i++;
    else while (is_digit(p, n, i)) i++;
    if (i < n && p[i] == '.') {
        i++;
        if (!is_digit(p, n, i)) return 0;
        while (is_digit(p, n, i)) i++;
    }
    if (i < n && (p[i] == 'e' || p[i] == 'E')) {
        i++;
        if (i < n && (p[i] == '+' || p[i] == '-')) i++;
        if (!is_digit(p, n, i)) return 0;
        while (is_digit(p, n, i)) i++;
    }
    return i;
}

static size_t scan_word(const char *p, size_t n, size_t i, const char *w) {
    size_t k = strlen(w);
    return n - i >= k && memcmp(p + i, w, k) == 0 ? i + k : 0;
}

static size_t scan_scalar(const char *p, size_t n, size_t i) {
    if (i >= n) return 0;
    switch (p[i]) {
        case '"': return scan_string(p, n, i);
        case 't': return scan_word(p, n, i, "true");
        case 'f': return scan_word(p, n, i, "false");
        case 'n': return scan_word(p, n, i, "null");
        default:  return scan_number(p, n, i);
    }
}

// Key, colon, and following whitespace of an object member.
static size_t scan_key(const char *p, size_t n, size_t i) {
    i = scan_string(p, n, i);
    if (!i) return 0;
    i = skip_ws(p, n, i);
    if (i >= n || p[i] != ':') return 0;
    return skip_ws(p, n, i + 1);
}

// One whole value of any type. Containers use an explicit stack, so depth is bounded without recursion.
static size_t scan_value(const char *p, size_t n, size_t i) {
    char close[JSON_MAX_DEPTH];
    int depth = 0;
    for (;;) {
        if (i >= n) return 0;
        if (p[i] == '{' || p[i] == '[') {
            if (depth == JSON_MAX_DEPTH) return 0;
            char c = p[i] == '{' ? '}' : ']';
            close[depth++] = c;
            i = skip_ws(p, n, i + 1);
            if (i >= n) return 0;
            if (p[i] != c) {
                if (c == '}' && !(i = scan_key(p, n, i))) return 0;
                continue;
            }
        } else {
            i = scan_scalar(p, n, i);
            if (!i) return 0;
        }
        // A value just ended, or p[i] closes an empty container: unwind, or step to the next member.
        for (;;) {
            if (!depth) return i;
            i = skip_ws(p, n, i);
            if (i >= n) return 0;
            if (p[i] == close[depth - 1]) {
                i++;
                depth--;
                continue;
            }
            if (p[i] != ',') return 0;
            i = skip_ws(p, n, i + 1);
            if (close[depth - 1] == '}' && !(i = scan_key(p, n, i))) return 0;
            break;
        }
    }
}

int json_parse(const void *buf, size_t n, JsonSpan *root) {
    const char *p = (const char *)buf;
    if (!p || !root) return -1;
    size_t start = skip_ws(p, n, 0), end = scan_value(p, n, start);
    if (!end || skip_ws(p, n, end) != n) return -1;
    root->p = p + start;
    root->n = end - start;
    return 0;
}

JsonType json_type(JsonSpan v) {
    if (!v.p || !v.n) return JSON_BAD;
    switch (v.p[0]) {
        case '{': return JSON_OBJECT;
        case '[': return JSON_ARRAY;
        case '"': return JSON_STRING;
        case 't':
        case 'f': return JSON_BOOL;
        case 'n': return JSON_NULL;
        default:  return v.p[0] == '-' || is_digit(v.p, v.n, 0) ? JSON_NUMBER : JSON_BAD;
    }
}

/* ------------------------------------------------------------------ containers */
// Steps to the member at *pos (0 = first). Returns the index of its first byte, or 0 at the end.
static size_t member_start(JsonSpan c, size_t *pos) {
    size_t i = skip_ws(c.p, c.n, *pos ? *pos : 1);
    if (i < c.n && *pos && c.p[i] == ',') i = skip_ws(c.p, c.n, i + 1);
    return i < c.n && c.p[i] != ']' && c.p[i] != '}' ? i : 0;
}

int json_next(JsonSpan arr, size_t *pos, JsonSpan *item) {
    if (json_type(arr) != JSON_ARRAY) return 0;
    size_t i = member_start(arr, pos), end = i ? scan_value(arr.p, arr.n, i) : 0;
    if (!end) return 0;
    item->p = arr.p + i;
    item->n = end - i;
    *pos = end;
    return 1;
}

int json_get(JsonSpan obj, const char *key, JsonSpan *out) {
    if (json_type(obj) != JSON_OBJECT || !key) return 0;
    size_t pos = 0, i, klen = strlen(key);
    while ((i = member_start(obj, &pos)) != 0) {
        char name[64];
        size_t kend = scan_string(obj.p, obj.n, i), v = scan_key(obj.p, obj.n, i);
        size_t end = v ? scan_value(obj.p, obj.n, v) : 0;
        if (!end) return 0;
        JsonSpan k = { obj.p + i, kend - i };
        int len = json_string(k, name, sizeof name);
        if (len >= 0 && (size_t)len == klen && klen < sizeof name && memcmp(name, key, klen) == 0) {
            out->p = obj.p + v;
            out->n = end - v;
            return 1;
        }
        pos = end;
    }
    return 0;
}

/* ------------------------------------------------------------------ strings */
// Strict UTF-8: rejects overlong forms, surrogates, and values above U+10FFFF. Returns bytes used, 0 = bad.
static size_t utf8_get(const char *s, size_t n, uint32_t *cp) {
    const unsigned char *p = (const unsigned char *)s;
    if (!n) return 0;
    if (p[0] < 0x80) { *cp = p[0]; return 1; }
    size_t len = p[0] >= 0xF0 ? 4 : p[0] >= 0xE0 ? 3 : 2;
    if (p[0] < 0xC2 || p[0] > 0xF4 || len > n) return 0;
    uint32_t c = p[0] & (0x7FU >> len);
    for (size_t i = 1; i < len; i++) {
        if ((p[i] & 0xC0) != 0x80) return 0;
        c = (c << 6) | (p[i] & 0x3FU);
    }
    if ((len == 3 && c < 0x800) || (len == 4 && c < 0x10000) || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) return 0;
    *cp = c;
    return len;
}

static size_t utf8_put(uint32_t c, char out[4]) {
    if (c < 0x80) { out[0] = (char)c; return 1; }
    if (c < 0x800) {
        out[0] = (char)(0xC0 | (c >> 6));
        out[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = (char)(0xE0 | (c >> 12));
        out[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        out[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (c >> 18));
    out[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    out[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

static int hex4(const char *p, size_t n, size_t i, uint32_t *out) {
    uint32_t v = 0;
    if (i > n || n - i < 4) return 0;
    for (size_t k = 0; k < 4; k++) {
        int h = hex_val(p[i + k]);
        if (h < 0) return 0;
        v = (v << 4) | (uint32_t)h;
    }
    *out = v;
    return 1;
}

int json_next_cp(JsonSpan str, size_t *pos, uint32_t *cp) {
    if (json_type(str) != JSON_STRING || str.n < 2) return 0;
    size_t i = *pos ? *pos : 1, end = str.n - 1;   // end = closing quote
    if (i >= end) return 0;
    if (str.p[i] != '\\') {
        size_t len = utf8_get(str.p + i, end - i, cp);
        if (!len) { *cp = 0xFFFD; len = 1; }
        *pos = i + len;
        return 1;
    }
    if (i + 1 >= end) return 0;
    char e = str.p[i + 1];
    i += 2;
    switch (e) {
        case 'b': *cp = '\b'; break;
        case 'f': *cp = '\f'; break;
        case 'n': *cp = '\n'; break;
        case 'r': *cp = '\r'; break;
        case 't': *cp = '\t'; break;
        case 'u': {
            uint32_t hi, lo;
            if (!hex4(str.p, end, i, &hi)) return 0;
            i += 4;
            if (hi >= 0xD800 && hi < 0xDC00 && end - i >= 6 && str.p[i] == '\\' && str.p[i + 1] == 'u' &&
                hex4(str.p, end, i + 2, &lo) && lo >= 0xDC00 && lo < 0xE000) {
                hi = 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00);
                i += 6;
            } else if (hi >= 0xD800 && hi < 0xE000) {
                hi = 0xFFFD;                       // lone surrogate
            }
            *cp = hi;
            break;
        }
        default: *cp = (unsigned char)e; break;    // " \ /
    }
    *pos = i;
    return 1;
}

int json_string(JsonSpan v, char *out, size_t cap) {
    if (cap) out[0] = '\0';
    if (json_type(v) != JSON_STRING) return -1;
    size_t pos = 0, total = 0, used = 0;
    uint32_t cp;
    while (json_next_cp(v, &pos, &cp)) {
        char u[4];
        size_t k = utf8_put(cp ? cp : 0xFFFD, u);
        if (used == total && total + k < cap) {    // once one character is cut, keep only counting
            memcpy(out + used, u, k);
            used += k;
        }
        total += k;
    }
    if (cap) out[used] = '\0';
    return total > INT_MAX ? INT_MAX : (int)total;
}

int json_escape(const char *s, char *out, size_t cap) {
    static const char hex[] = "0123456789abcdef";
    if (!s || !out || !cap) return -1;
    size_t n = strlen(s), i = 0, w = 0;
    while (i < n) {
        char tmp[6];
        const char *src = tmp;
        size_t len, k = 0;
        uint32_t cp = '?';
        size_t used = utf8_get(s + i, n - i, &cp);
        if (!used) {
            used = 1;
            tmp[k++] = '?';
        } else if (cp == '"' || cp == '\\') {
            tmp[k++] = '\\';
            tmp[k++] = (char)cp;
        } else if (cp < 0x20) {
            memcpy(tmp, "\\u00", 4);
            tmp[4] = hex[cp >> 4];
            tmp[5] = hex[cp & 15];
            k = 6;
        } else {
            src = s + i;
            k = used;
        }
        len = k;
        if (len >= cap - w) return -1;             // always leaves room for the NUL
        memcpy(out + w, src, len);
        w += len;
        i += used;
    }
    out[w] = '\0';
    return w > INT_MAX ? -1 : (int)w;
}

/* ------------------------------------------------------------------ scalars */
// Hand-rolled so it needs no NUL terminator, locale, or heap, and never yields inf or NaN (-ffast-math builds).
int json_number(JsonSpan v, double *out) {
    if (json_type(v) != JSON_NUMBER || scan_number(v.p, v.n, 0) != v.n) return -1;
    size_t i = 0;
    int neg = v.p[0] == '-', exp10 = 0, frac = 0;
    uint64_t m = 0;
    for (i = (size_t)neg; i < v.n && v.p[i] != 'e' && v.p[i] != 'E'; i++) {
        if (v.p[i] == '.') { frac = 1; continue; }
        if (m < 100000000000000000ULL) {
            m = m * 10 + (uint64_t)(v.p[i] - '0');
            exp10 -= frac;
        } else {
            exp10 += !frac;                        // digits past double precision only scale
        }
    }
    if (i < v.n) {
        int eneg = v.p[++i] == '-', e = 0;
        if (v.p[i] == '-' || v.p[i] == '+') i++;
        for (; i < v.n; i++) if (e < 100000) e = e * 10 + (v.p[i] - '0');
        exp10 += eneg ? -e : e;
    }
    double r = (double)m;
    if (m) {
        if (exp10 > 280) return -1;
        if (exp10 < -300) r = 0.0;
        else if (exp10) {
            double scale = 1.0, b = 10.0;
            for (int e = exp10 < 0 ? -exp10 : exp10; e; e >>= 1, b *= e ? b : 1.0) if (e & 1) scale *= b;
            r = exp10 < 0 ? r / scale : r * scale;
        }
    }
    *out = neg ? -r : r;
    return 0;
}

int json_bool(JsonSpan v, int *out) {
    if (json_type(v) != JSON_BOOL) return -1;
    *out = v.p[0] == 't';
    return 0;
}
