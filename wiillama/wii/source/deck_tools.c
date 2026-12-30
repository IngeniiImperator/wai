// NC-Deck tools: deterministic routing, model-call validation, calculator, notes, and timer.
// See deck_tools.h for the contract. No heap use of its own (stdio buffers aside) and no mutable globals.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "deck_tools.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#define MSG_MAX   1000   // longer messages are never commands (and the scans below are quadratic)
#define STEM_MAX  32
#define PATH_CAP  256
#define MODE_OCR   1     // WMSH_VLM_OCR
#define MODE_SCENE 2     // WMSH_VLM_SCENE

// ---------------------------------------------------------------- matching
static int is_sp(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static int is_dig(char c) { return c >= '0' && c <= '9'; }
static int is_let(char c) { return isalpha((unsigned char)c) || (unsigned char)c >= 0x80; }
static int is_wordc(char c) { return is_let(c) || is_dig(c); }
static const char *skip_sp(const char *s) { while (is_sp(*s)) s++; return s; }

// Match one word case-insensitively, ignoring apostrophes in the text ("what's" matches "whats"). The word
// must not run on into another letter; a digit may follow, so "3x4" and "timer5" split like in skills.c.
static const char *word(const char *s, const char *w, size_t n) {
    for (size_t i = 0; i < n; i++, s++) {
        while (i && *s == '\'') s++;
        if (tolower((unsigned char)*s) != w[i]) return NULL;
    }
    const char *e = s;
    while (*e == '\'') e++;
    return is_let(*e) ? NULL : s;
}

// Match a pattern of space-separated elements. "a|b" is a choice, a trailing '?' makes the element optional.
// Returns the text right after the last matched word, or NULL. Recursion is bounded by the pattern length.
static const char *pat(const char *s, const char *p) {
    while (*p == ' ') p++;
    if (!*p) return s;
    size_t e = strcspn(p, " ");
    const char *next = p + e, *t = s;
    int opt = p[e - 1] == '?';
    if (opt) e--;
    while (is_sp(*t) || *t == ',') t++;
    for (size_t i = 0; i < e;) {
        size_t n = strcspn(p + i, "|? ");
        const char *r = word(t, p + i, n);
        if (r && (r = pat(r, next)) != NULL) return r;
        i += n + 1;
    }
    return opt ? pat(s, next) : NULL;
}

static int word_start(const char *base, const char *s) {
    return is_wordc(*s) && (s == base || (!is_wordc(s[-1]) && s[-1] != '\'' && s[-1] != '.'));
}

// First place in s where the pattern matches at a word start; *after gets the end of the match.
static const char *find(const char *s, const char *p, const char **after) {
    for (const char *q = s; *q; q++) {
        const char *r;
        if (word_start(s, q) && (r = pat(q, p)) != NULL) {
            if (after) *after = r;
            return q;
        }
    }
    return NULL;
}
static int has(const char *s, const char *p) { return find(s, p, NULL) != NULL; }

// Nothing left except punctuation and politeness?
static int at_end(const char *s) {
    for (;;) {
        while (*s && (is_sp(*s) || strchr("?!.,=;\"'", *s))) s++;
        if (!*s) return 1;
        const char *r = pat(s, "please|thanks|now|currently|today|llami");
        if (!r) r = pat(s, "right now");
        if (!r) r = pat(s, "thank you");
        if (!r) r = pat(s, "for me");
        if (!r) r = pat(s, "at the moment");
        if (!r) return 0;
        s = r;
    }
}
static int full(const char *s, const char *p) {
    const char *r = pat(s, p);
    return r && at_end(r);
}
// full() against a NULL-terminated list
static int full_any(const char *s, const char *const *list) {
    for (; *list; list++) if (full(s, *list)) return 1;
    return 0;
}
// Start of the trailing punctuation and politeness.
static const char *tail_of(const char *s) {
    for (; *s; s++) if (at_end(s)) break;
    return s;
}

// Skip greetings and request phrases. A leading "wii" counts only after a greeting, so "wii temperature" survives.
static const char *skip_lead(const char *s) {
    for (;;) {
        while (is_sp(*s) || *s == ',' || *s == '!' || *s == ':' || (*s == '.' && is_sp(s[1]))) s++;
        const char *r = pat(s, "hey|hi|hello|ok|okay llami|wii|wai?");
        if (!r) r = pat(s, "please|llami|just");
        if (!r) r = pat(s, "can|could|would|will you");
        if (!r) r = pat(s, "i want|need you to");
        if (!r) r = pat(s, "i would like you to");
        if (!r) r = pat(s, "id like you to");
        if (!r) return s;
        s = r;
    }
}

// ---------------------------------------------------------------- numbers
// Exponent-bit test: unlike isfinite() it still works under -ffast-math.
static int finite_bits(double v) {
    union { volatile double d; volatile uint64_t u; } x;
    x.d = v;
    return ((x.u >> 52) & 0x7ff) != 0x7ff;
}
static int nan_bits(double v) {
    union { volatile double d; volatile uint64_t u; } x;
    x.d = v;
    return (x.u & 0x7fffffffffffffffULL) > 0x7ff0000000000000ULL;
}

// Number word 0..99, including "twenty five" and "twenty-five".
static const char *small_num(const char *s, int *v) {
    static const char *const ones[] = {"zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine",
        "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
    static const char *const tens[] = {"twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};
    const char *r;
    s = skip_sp(s);
    for (int i = 0; i < 20; i++)
        if ((r = word(s, ones[i], strlen(ones[i]))) != NULL) { *v = i; return r; }
    for (int i = 0; i < 8; i++) {
        if (!(r = word(s, tens[i], strlen(tens[i])))) continue;
        *v = 20 + 10 * i;
        const char *q = *r == '-' ? r + 1 : skip_sp(r);
        for (int j = 1; j < 10; j++) {
            const char *t = word(q, ones[j], strlen(ones[j]));
            if (t) { *v += j; return t; }
        }
        return r;
    }
    return NULL;
}

static const char *scale(const char *s, double *m) {
    static const struct { const char *w; double m; } S[] = {{"thousand", 1e3}, {"million", 1e6}, {"billion", 1e9}};
    for (int i = 0; i < 3; i++) {
        const char *r = pat(s, S[i].w);
        if (r) { *m = S[i].m; return r; }
    }
    return NULL;
}

// Unsigned number in digits ("1,000", ".5", "2e3", "3 million") or words ("two hundred and five").
// The result may be infinite: callers check. A comma counts only as a thousands separator.
static const char *number(const char *s, double *v) {
    s = skip_sp(s);
    double m;
    const char *r;
    if (is_dig(*s) || (*s == '.' && is_dig(s[1]))) {
        char b[64];
        size_t n = 0;
        int dot = 0;
        for (;; s++) {
            if (*s == ',' && !dot && n && is_dig(s[1]) && is_dig(s[2]) && is_dig(s[3]) && !is_dig(s[4])) continue;
            if (*s == '.' && !dot && is_dig(s[1])) dot = 1;
            else if (!is_dig(*s)) break;
            if (n > 48) return NULL;
            b[n++] = *s;
        }
        if ((*s == 'e' || *s == 'E') && (is_dig(s[1]) || ((s[1] == '-' || s[1] == '+') && is_dig(s[2])))) {
            b[n++] = 'e';
            b[n++] = s[1];
            for (s += 2; is_dig(*s); s++) {
                if (n > 60) return NULL;
                b[n++] = *s;
            }
        }
        b[n] = 0;
        *v = strtod(b, NULL);
        if ((r = pat(s, "hundred")) != NULL) { *v *= 100; return r; }
        if ((r = scale(s, &m)) != NULL) { *v *= m; return r; }
        return s;
    }
    double total = 0, limit = 1e12;
    const char *end = NULL;
    for (;;) {
        const char *q = end ? pat(end, "and?") : s, *t;
        int n;
        if (!(r = small_num(q, &n))) {
            if (end || !pat(q, "a hundred|thousand|million|billion")) break;
            r = pat(q, "a");
            n = 1;
        }
        double g = n;
        if (n > 0 && (t = pat(r, "hundred")) != NULL) {
            g *= 100;
            r = t;
            if ((t = small_num(pat(r, "and?"), &n)) != NULL && n > 0) { g += n; r = t; }
        }
        t = scale(r, &m);
        if (!t) m = 1;
        if (m >= limit) break;
        total += g * m;
        limit = m;
        end = t ? t : r;
        if (!t) break;
    }
    *v = total;
    return end;
}

// ---------------------------------------------------------------- calculator
// Precedence, loosest first:
//   1. + -                      left to right
//   2. * / and modulo           left to right; a % b keeps the sign of a, like C
//   3. percent: "a % of b"      a * b / 100, so 100 / 10% of 50 is 100 / 5
//   4. unary minus              -2^2 is -4
//   5. ^ squared cubed          ^ groups to the right, and its exponent may be negative
//   6. numbers, ( ), sqrt       sqrt takes just the next number or parenthesis
// '%' (or "percent") directly before "of" is percent; '%' between two numbers is modulo. Anything else, such as
// "100 + 10%", means different things on different calculators and is a syntax error. So is "50% - 3"; a sign
// glued to its number ("10 % -3") is still modulo.
enum { E_OK = 0, E_SYNTAX, E_DIV0, E_RANGE, E_DOMAIN, E_DEPTH };
typedef struct { const char *p; int ops, err, depth; } Calc;

static double c_expr(Calc *c);
static double c_unary(Calc *c);

// Syntax and depth errors stop the parse. Value errors (1/0) keep it going, so "1/0 bananas" is still not math.
static int c_stop(const Calc *c) { return c->err == E_SYNTAX || c->err == E_DEPTH; }
static void c_fail(Calc *c, int e) { if (!c->err || (!c_stop(c) && (e == E_SYNTAX || e == E_DEPTH))) c->err = e; }
static int c_enter(Calc *c) {
    if (++c->depth <= 125) return 1;
    c_fail(c, E_DEPTH);
    return 0;
}
static int c_word(Calc *c, const char *p) {
    const char *r = pat(c->p, p);
    if (r) c->p = r;
    return r != NULL;
}
static int c_char(Calc *c, char ch) {
    const char *s = skip_sp(c->p);
    if (*s != ch) return 0;
    c->p = s + 1;
    return 1;
}

// Integer power by squaring, exact while the result fits 53 bits.
static double int_pow(double b, unsigned n) {
    double r = 1;
    for (;;) {
        if (n & 1) r *= b;
        if (!(n >>= 1)) return r;
        b *= b;
    }
}

// One operation. Volatile operands stop -ffast-math from reassociating, fusing or using reciprocals.
static double c_op(Calc *c, char op, double a, double b) {
    volatile double x = a, y = b, r = 0;
    c->ops++;
    if (c->err) return 0;
    switch (op) {
    case '+': r = x + y; break;
    case '-': r = x - y; break;
    case '*': r = x * y; break;
    case 'p': r = x * y; r = r / 100.0; break;
    case '/':
    case '%':
        if (y == 0) { c_fail(c, E_DIV0); return 0; }
        r = op == '/' ? x / y : fmod(x, y);
        break;
    case 's':
        if (x < 0) { c_fail(c, E_DOMAIN); return 0; }
        r = sqrt(x);
        break;
    case '^':
        if (x == 0 && y < 0) { c_fail(c, E_DIV0); return 0; }
        r = pow(x, y);
        if (finite_bits(r) && fabs(r) <= 9007199254740992.0 && fabs(x) <= 9007199254740992.0 && x == floor(x)
            && y >= 0 && y <= 1e6 && y == floor(y)) r = int_pow(x, (unsigned)y);
        break;
    }
    if (nan_bits(r)) { c_fail(c, E_DOMAIN); return 0; }
    if (!finite_bits(r)) { c_fail(c, E_RANGE); return 0; }
    return r;
}

static int c_minus(Calc *c) {
    int neg = 0;
    while (c_char(c, '-') || c_word(c, "minus|negative")) neg ^= 1;
    return neg;
}

static double c_atom(Calc *c) {
    double v = 0;
    const char *r;
    if (!c_enter(c)) return 0;
    if (c_char(c, '(')) {
        v = c_expr(c);
        if (!c_char(c, ')')) c_fail(c, E_SYNTAX);
    } else if (c_word(c, "the? square root of") || c_word(c, "sqrt of?")) {
        int neg = c_minus(c);
        v = c_atom(c);
        v = c_op(c, 's', neg ? -v : v, 0);
    } else if ((r = number(c->p, &v)) != NULL) {
        c->p = r;
        if (!finite_bits(v)) { c_fail(c, E_RANGE); v = 0; }
    } else c_fail(c, E_SYNTAX);
    if (*c->p == '!') c_fail(c, E_SYNTAX);  // "5!" would be a factorial: never answer with plain 5
    c->depth--;
    return v;
}

static double c_power(Calc *c) {
    if (!c_enter(c)) return 0;
    double v = c_atom(c);
    while (!c_stop(c)) {
        if (c_word(c, "squared")) v = c_op(c, '*', v, v);
        else if (c_word(c, "cubed")) v = c_op(c, '^', v, 3);
        else break;
    }
    if (!c_stop(c) && (c_char(c, '^') || c_word(c, "to the power of"))) {
        double e = c_unary(c);
        v = c_op(c, '^', v, e);
    }
    c->depth--;
    return v;
}

static double c_unary(Calc *c) {
    int neg = c_minus(c);
    double v = c_power(c);
    return neg ? -v : v;
}

static double c_percent(Calc *c) {
    if (!c_enter(c)) return 0;
    double v = c_unary(c);
    if (!c_stop(c)) {
        const char *save = c->p;
        if ((c_char(c, '%') || c_word(c, "percent") || c_word(c, "per cent")) && c_word(c, "of")) {
            double w = c_percent(c);
            v = c_op(c, 'p', v, w);
        } else c->p = save;
    }
    c->depth--;
    return v;
}

static double c_term(Calc *c) {
    double v = c_percent(c);
    while (!c_stop(c)) {
        char op;
        if (c_char(c, '*') || c_word(c, "x|times") || c_word(c, "multiplied by")) op = '*';
        else if (c_char(c, '/') || c_word(c, "over") || c_word(c, "divided by")) op = '/';
        else if (c_word(c, "mod|modulo")) op = '%';
        else if (c_char(c, '%')) {
            const char *s = skip_sp(c->p);
            if (*s == '-' && (s == c->p || is_sp(s[1]))) { c_fail(c, E_SYNTAX); break; }
            op = '%';
        } else break;
        double w = c_percent(c);
        v = c_op(c, op, v, w);
    }
    return v;
}

static double c_expr(Calc *c) {
    double v = c_term(c);
    while (!c_stop(c)) {
        char op;
        if (c_char(c, '+') || c_word(c, "plus")) op = '+';
        else if (c_char(c, '-') || c_word(c, "minus")) op = '-';
        else break;
        double w = c_term(c);
        v = c_op(c, op, v, w);
    }
    return v;
}

static const char *calc_lead(const char *s) {
    static const char *const lead[] = {"what is|does|do", "whats", "how much is|are", "tell me", "calculate", "compute",
        "solve", "evaluate", "work|figure out", "the? answer to", "the? result|value of", NULL};
    for (int i = 0;;) {
        s = skip_lead(s);
        if (!lead[i]) return s;
        const char *r = pat(s, lead[i]);
        if (r) { s = r; i = 0; } else i++;
    }
}

// Parse s as a complete calculation. Returns an E_ code; *ops counts operations, *end is where the math stopped.
static int calc_run(const char *s, double *v, int *ops, const char **end) {
    Calc c = {s, 0, 0, 0};
    *v = c_expr(&c);
    *ops = c.ops;
    *end = c.p;
    if (!c_stop(&c)) {
        const char *q = c.p, *r;
        while ((r = pat(q, "equal|equals|make|makes|is")) != NULL) q = r;
        if (!at_end(q)) return E_SYNTAX;
    }
    return c.err;
}

int math_eval(const char *expr, double *value, char *err, size_t err_cap) {
    static const char *const text[] = {"", "I can't read that calculation", "can't divide by zero", "number too big",
        "no real answer", "too many nested parts"};
    double v = 0;
    int ops, e = E_SYNTAX;
    const char *end;
    if (expr) e = calc_run(calc_lead(expr), &v, &ops, &end);
    if (err && err_cap) snprintf(err, err_cap, "%s", text[e]);
    if (value) *value = e ? 0 : v;
    return e ? -1 : 0;
}

void math_format(double v, char *out, size_t cap) {
    if (!out || !cap) return;
    if (nan_bits(v)) snprintf(out, cap, "not a number");
    else if (!finite_bits(v)) snprintf(out, cap, "too big");
    else if (v == 0) snprintf(out, cap, "0");  // also hides negative zero
    else if (fabs(v) <= 9007199254740992.0 && v == floor(v)) snprintf(out, cap, "%.0f", v);
    else snprintf(out, cap, "%.12g", v);       // 12 digits: 0.1 + 0.2 shows as 0.3
}

// ---------------------------------------------------------------- durations
static const char *unit(const char *s, int *u) {
    const char *r;
    if (*s == '-') s++;
    if ((r = pat(s, "hours|hour|hrs|hr|h")) != NULL) *u = 3600;
    else if ((r = pat(s, "minutes|minute|mins|min|m")) != NULL) *u = 60;
    else if ((r = pat(s, "seconds|second|secs|sec|s")) != NULL) *u = 1;
    return r;
}

// One "<amount> <unit>" piece.
static const char *dur_part(const char *s, double *sec, int *u) {
    static const struct { const char *p; double f; } frac[] = {
        {"three quarters of an|a", 0.75}, {"a? quarter of? an|a?", 0.25}, {"a? half an|a?", 0.5}};
    const char *r, *q;
    double n;
    for (int i = 0; i < 3; i++)
        if ((r = pat(s, frac[i].p)) != NULL && (r = unit(r, u)) != NULL) { *sec = frac[i].f * *u; return r; }
    if ((r = number(s, &n)) == NULL) {
        if (!(r = pat(s, "a|an"))) return NULL;
        n = 1;
    }
    if ((q = pat(r, "and a half")) != NULL && (q = unit(q, u)) != NULL) { *sec = (n + 0.5) * *u; return q; }
    if (!(r = unit(r, u))) return NULL;
    *sec = n * *u;
    int u2;
    if ((q = pat(r, "and a half")) != NULL && !unit(q, &u2)) { *sec += 0.5 * *u; r = q; }
    return r;
}

// Whole duration with shrinking units ("1 hour, 5 minutes and 3 seconds"). *secs is 0 when out of range.
static const char *duration(const char *s, int *secs) {
    double total, more;
    int u, u2;
    const char *r = dur_part(s, &total, &u), *q;
    if (!r) return NULL;
    while ((q = dur_part(pat(r, "and?"), &more, &u2)) != NULL && u2 < u) { total += more; u = u2; r = q; }
    *secs = finite_bits(total) && total >= 1 && total <= 86400 ? (int)(total + 0.5) : 0;
    return r;
}

// ---------------------------------------------------------------- argument text
// Copy [s,e) trimmed, without a matching pair of quotes. Fails when empty or too long to keep whole.
static int copy_text(char *out, size_t cap, const char *s, const char *e) {
    while (s < e && (is_sp(*s) || strchr(":;,", *s) || (*s == '-' && is_sp(s[1])))) s++;
    while (e > s && is_sp(e[-1])) e--;
    if (e - s >= 2 && *s == '"' && e[-1] == '"') { s++; e--; }
    size_t n = (size_t)(e - s);
    int useful = 0;
    if (!n || n >= cap) return 0;
    for (size_t i = 0; i < n; i++) {
        out[i] = (unsigned char)s[i] < 32 || s[i] == 127 ? ' ' : s[i];
        useful |= is_wordc(s[i]);
    }
    out[n] = 0;
    if (!useful) out[0] = 0;
    return useful;
}

static int set_body(DeckCall *c, const char *s) {
    if (!copy_text(c->text, sizeof c->text, s, s + strlen(s))) return 0;
    if (full(c->text, "this|that|it|something|down|here")) { c->text[0] = 0; return 0; }
    return 1;
}

// Note name in [s,e): "my groceries note", "the note called groceries", "groceries". *noted tells whether the
// word "note" was there.
static int set_name(DeckCall *c, const char *s, const char *e, int *noted) {
    char tmp[64];
    const char *r;
    if ((r = pat(s, "my|the")) != NULL && r <= e) s = r;
    *noted = 0;
    if ((r = pat(s, "note called|named|titled?")) != NULL && r <= e) { s = r; *noted = 1; }
    while (e > s && (is_sp(e[-1]) || strchr("?!.,:;", e[-1]))) e--;
    if (e - s > 5 && is_sp(e[-5]) && word(e - 4, "note", 4)) { e -= 5; *noted = 1; }
    if (!copy_text(tmp, sizeof tmp, s, e)) return 0;
    size_t n = strlen(tmp);
    int words = 1;
    if (n > 3 && word(tmp + n - 2, "md", 2) && tmp[n - 3] == '.') tmp[n - 3] = 0;
    for (const char *p = tmp; *p; p++) words += *p == ' ';
    return words <= 4 && note_sanitize(tmp, c->note_name, sizeof c->note_name) == 0;
}

// ---------------------------------------------------------------- notes: intent
static const char *find_colon(const char *s) {
    for (const char *p = s; *p; p++) if (*p == ':' && !(p > s && is_dig(p[-1]) && is_dig(p[1]))) return p;
    return NULL;
}

// Text after "a note": an optional name, then the body. how: 2 = body may follow directly (save),
// 1 = needs ':' or "that/to/..." (make, take), 0 = needs ':' ("write a note to mom" asks for a letter).
static int note_body(DeckCall *c, const char *r, int how) {
    const char *q = pat(r, "called|named|titled"), *b;
    int noted;
    if (q) {
        const char *e = NULL, *colon = find_colon(q);
        const char *w = find(q, "with|saying|that", &b);
        q = skip_sp(q);
        if (*q == '"' && (e = strchr(q + 1, '"')) != NULL) { e++; b = e; }
        else if (colon && (!w || colon < w)) { e = colon; b = colon + 1; }
        else if (w) e = w;
        else { e = q + strcspn(q, " \t\r\n"); b = e; }
        const char *t = pat(b, "with|saying|that");
        return set_name(c, q, e, &noted) && set_body(c, t ? t : b);
    }
    q = skip_sp(r);
    if (*q == ':') return set_body(c, q + 1);
    if (how >= 1 && (q = pat(r, "that says|saying|reads")) != NULL) return set_body(c, q);
    if (how >= 1 && (q = pat(r, "that|saying|to|of|about")) != NULL) return set_body(c, q);
    return how == 2 && set_body(c, r);
}

static int parse_note_write(const char *p, DeckCall *c) {
    const char *r, *q;
    int noted;
    c->note_action = NOTE_WRITE;
    // "save a note ...", "save this as a note: ...", "make a note that ...", "write a note: ..."
    if ((r = pat(p, "save|store|record a|my? new|quick|short? note")) != NULL && note_body(c, r, 2)) return 1;
    if ((r = pat(p, "save|store|record the|this note")) != NULL && note_body(c, r, 0)) return 1;
    if ((r = pat(p, "save|store this|the? following? as|in|to a|my new? note|notes")) != NULL && note_body(c, r, 0)) return 1;
    if ((r = pat(p, "make|take a new|quick|short? note")) != NULL && note_body(c, r, 1)) return 1;
    if ((r = pat(p, "write|start|create|add a new|quick|short? note")) != NULL && note_body(c, r, 0)) return 1;
    c->note_name[0] = 0;

    // "append to groceries: eggs", "add to my groceries note: eggs"
    int append = pat(p, "append") != NULL;
    if ((r = pat(p, "add|append to")) != NULL && (q = find_colon(r)) != NULL) {
        if (pat(r, "my|the? notes") && skip_sp(pat(r, "my|the? notes")) == q) return set_body(c, q + 1);
        c->note_action = NOTE_APPEND;
        if (set_name(c, r, q, &noted) && (noted || append) && set_body(c, q + 1)) return 1;
        c->note_action = NOTE_WRITE;
        c->note_name[0] = 0;
        return 0;
    }
    // "add eggs to my notes", "add eggs to my groceries note": the last "to ..." that fits wins
    if ((r = pat(p, "add|append|save|put|store")) != NULL) {
        const char *cut = NULL;
        int kind = 0;
        for (const char *s = r; *s; s++) {
            if (!word_start(r, s)) continue;
            if (full(s, "to|in|into my|the? notes")) { cut = s; kind = 1; }
            else if ((q = pat(s, "to|in|into")) != NULL && (pat(q, "my|the") || pat(q, "note"))
                     && set_name(c, q, tail_of(q), &noted) && noted) { cut = s; kind = 2; }
        }
        if (cut && copy_text(c->text, sizeof c->text, r, cut) && !full(c->text, "this|that|it|something")) {
            if (kind == 2) {
                q = pat(cut, "to|in|into");
                c->note_action = NOTE_APPEND;
                return set_name(c, q, tail_of(q), &noted);
            }
            c->note_name[0] = 0;
            return 1;
        }
    }
    c->text[0] = c->note_name[0] = 0;
    // "write down: ...", "jot this down: ...", "note down that ..."
    if ((r = pat(p, "write|jot|note this|that|it? down")) != NULL) {
        q = skip_sp(r);
        if (*q == ':') return set_body(c, q + 1);
        if ((q = pat(r, "that")) != NULL) return set_body(c, q);
        // "write down a recipe", "write down what I say": requests to compose or dictate, not note text
        if (pat(p, "write|jot|note down") && !pat(r, "a|an|the|this|some|any|all|every|everything|anything|something|each|me|your|how|what|why|who|when|where"
                "|which|if|as|list|ideas|more|here|for|in|on|and|or|one|two|three|four|five|six|seven|eight|nine|ten")
            && !is_dig(*skip_sp(r))) return set_body(c, r);
    }
    // "remember that my locker code is 4312"; questions ("remember that ...?") and other messages are conversation
    if (!strchr(p, '?') && (r = pat(p, "remember that")) != NULL && (q = pat(r, "my")) != NULL && !at_end(q))
        return set_body(c, r);
    return 0;
}

static int parse_notes(const char *p, DeckCall *c) {
    static const char *const list[] = {"show|list|read|open|display|see|view me? all? of? my|the? saved? notes",
        "what notes do i have", "what notes are there|saved", "do i have any? notes", "what is|are in my notes",
        "whats in my notes", NULL};
    static const char *const search[] = {"search|check in|through? my|the|all? notes for|about",
        "look|search in|through my|the notes for|about", "what do my notes say about", "what does my notes say about",
        "find|show|see|read me? any|all|my|the? notes about|on|with|mentioning|containing",
        "do i have any|a? notes|note about|on|with|mentioning|containing",
        "what did i write|save|note down? about|on", NULL};
    const char *r, *q, *e;
    int noted;
    if (parse_note_write(p, c)) return 1;
    c->text[0] = c->note_name[0] = 0;
    c->note_action = NOTE_LIST;
    if (full_any(p, list)) return 1;
    c->note_action = NOTE_SEARCH;
    for (int i = 0; search[i]; i++)
        if ((r = pat(p, search[i])) != NULL) return copy_text(c->text, sizeof c->text, r, tail_of(r));
    if ((r = pat(p, "find|search|look for|up?")) != NULL && (q = find(r, "in my|the notes", &e)) != NULL && at_end(e))
        return copy_text(c->text, sizeof c->text, r, q);
    c->note_action = NOTE_READ;
    if ((r = pat(p, "read|open|show|display|view me?")) != NULL
        && (pat(r, "my") || pat(r, "note") || pat(r, "the note called|named|titled")
            || (pat(r, "the") && pat(p, "read|open"))))
        return set_name(c, r, tail_of(r), &noted) && noted;
    if ((r = pat(p, "what does")) != NULL && pat(r, "my|the") && (q = find(r, "note say", &e)) != NULL && at_end(e))
        return set_name(c, r, q + 4, &noted) && noted;
    return 0;
}

// ---------------------------------------------------------------- the other tools
static const char *timer_word(const char *s) {
    if (*s == '-') s++;
    const char *r = pat(s, "countdown timer?");
    if (!r) r = pat(s, "timer|alarm countdown?");
    return r;
}

// What may follow the duration: nothing, or a label ("for the pasta", "to check the oven").
static int timer_tail(const char *s, DeckCall *c) {
    const char *r = pat(s, "from now");
    int n;
    if (r) s = r;
    if (at_end(s)) return 1;
    if (!(r = pat(s, "to|for|called|named"))) return 0;
    r = skip_sp(r);
    if (!is_let(*r) || small_num(r, &n) || pat(r, "midnight|noon")) return 0;
    return copy_text(c->text, 40, r, tail_of(r));
}

static int parse_timer(const char *p, DeckCall *c) {
    static const char *const verbs[] = {"set|start|begin|make|create|run|add|give me? up? a|an|the|another|my",
        "set|start|begin|make|create|run|add|give me? up?", "i want|need a|an", "a|an", ""};
    const char *r, *q;
    for (int i = 0; i < 5; i++) {
        const char *v = pat(p, verbs[i]);
        if (!v) continue;
        if ((r = duration(v, &c->seconds)) != NULL && (r = timer_word(r)) != NULL)
            return c->seconds && timer_tail(r, c);
        if ((r = timer_word(v)) != NULL) {
            q = pat(r, "for|of|to|from?");
            if (*skip_sp(q) == ':') q = skip_sp(q) + 1;
            if ((r = duration(q, &c->seconds)) != NULL) return c->seconds && timer_tail(r, c);
        }
    }
    if ((r = pat(p, "count down from|for?")) != NULL || (r = pat(p, "wake|alert|notify|remind|ping me up? in|after")) != NULL)
        return (r = duration(r, &c->seconds)) != NULL && c->seconds && timer_tail(r, c);
    if ((r = pat(p, "remind me to")) != NULL)  // "remind me to call mom in 10 minutes"
        for (q = r; *q; q++) {
            const char *d;
            if (word_start(r, q) && (d = pat(q, "in")) != NULL && (d = duration(d, &c->seconds)) != NULL && at_end(d))
                return c->seconds && copy_text(c->text, 40, r, q);
        }
    return 0;
}

// The model already chose the timer: accept the one duration found anywhere in the message.
static int find_duration(const char *s, DeckCall *c) {
    int found = 0, secs;
    if (has(s, "dont|not|never|cancel|stop")) return 0;
    for (const char *p = s; *p;) {
        const char *r;
        double n;
        if (!word_start(s, p)) { p++; continue; }
        if ((r = duration(p, &secs)) != NULL) {
            if (found || !secs || (p > s && p[-1] == '-')) return 0;
            found = secs;
            p = r;
        } else if (number(p, &n)) return 0;  // a number that is not a duration: unclear
        else p++;
    }
    c->seconds = found;
    return found != 0;
}

// 9/11, 24/7, 50/50, dates and phone numbers (555-1234) are names, not sums.
static int looks_like_date(const char *s, size_t n) {
    int f[3] = {0, 0, 0}, len[3] = {0, 0, 0}, k = 0;
    char sep = 0;
    for (size_t i = 0; i < n; i++) {
        if (is_dig(s[i])) {
            if (++len[k] > 4) return 0;
            f[k] = f[k] * 10 + (s[i] - '0');
        } else {
            if ((s[i] != '/' && s[i] != '-') || (sep && s[i] != sep) || ++k > 2) return 0;
            sep = s[i];
        }
    }
    if (k == 1 && sep == '/') return (f[0] == 9 && f[1] == 11) || (f[0] == 24 && f[1] == 7) || (f[0] == 50 && f[1] == 50);
    if (k == 1 && len[0] == 3 && len[1] == 4) return 1;
    if (k != 2) return 0;
    if ((len[0] == 4 && len[1] <= 2 && len[2] <= 2) || (len[2] == 4 && len[0] <= 2 && len[1] <= 2)) return 1;
    return sep == '/' && len[0] <= 2 && len[1] <= 2 && len[2] == 2 && f[0] <= 31 && f[1] <= 31;
}

// Fires on complete calculations with at least one operation. Division by zero and overflow still count as
// math, so math_eval gets to explain them.
static int parse_math(const char *s, DeckCall *c) {
    double v;
    int ops;
    const char *end;
    s = skip_sp(calc_lead(s));
    int e = calc_run(s, &v, &ops, &end);
    if (e == E_SYNTAX || e == E_DEPTH || !ops) return 0;
    return !looks_like_date(s, (size_t)(end - s)) && copy_text(c->text, sizeof c->text, s, end);
}

// The model already chose math: also allow known filler in front. Unknown words are never skipped, since
// "cube root of 27 plus 1" must not become 28.
static int find_math(const char *s, DeckCall *c) {
    for (;;) {
        if (parse_math(s, c)) return 1;
        s = calc_lead(s);
        const char *r = pat(s, "i|me|we|my|need|want|to|know|help|with|do|find|give|show|this|the|a|math|maths|problem|sum"
                               "|calculation|expression|answer|result|for|is|and|so|then|if|quick|quickly|out|work|use|calculator");
        if (!r) return 0;
        s = r;
    }
}

#define OBJ "wii|console|cpu|gpu|processor|system|machine"
static int parse_status(const char *p) {
    static const char *const q[] = {
        "how hot|warm is the|this|your|my? " OBJ " running|getting?",
        "is the|this|your|my " OBJ " too|running|getting? hot|warm|overheating",
        "what is the|your|this|my? wii|console? " OBJ " temperature|temp",
        "whats the|your|this|my? wii|console? " OBJ " temperature|temp",
        "what is the? temperature|temp of the|this|your|my? " OBJ,
        "whats the? temperature|temp of the|this|your|my? " OBJ,
        "what temperature|temp is the|this|your|my " OBJ,
        "show|check|get|tell|give me? the|your|my? " OBJ " temperature|temp|status|info",
        "show|check|get|tell|give me? the? temperature|temp of the|this|your|my? " OBJ,
        OBJ " temperature|temp|status|info|stats",
        "how much free|available? memory|ram is free|left|available|used|there",
        "how much free|available? memory|ram is in use",
        "how much free|available? memory|ram do you have free|left|available?",
        "how much free|available? memory|ram does the|this|your|my " OBJ " have free|left|available?",
        "how much free|available memory|ram",
        "show|check me? the|your? free? memory|ram usage|use|status?",
        "free|available memory|ram", "memory|ram usage|status",
        "are you online|offline", "are you connected to? the? internet|network|wifi|bridge?",
        "is the|your? wii|wifi|network|internet|bridge connected|online|offline|working|up|down",
        "is the|this|your|my? " OBJ " connected|online|offline to? the? internet|network|wifi|bridge?",
        "what is your|my|the|this? wiis|consoles? ip address?", "whats your|my|the|this? wiis|consoles? ip address?",
        "show|check me? the|your|my? network|wifi|internet|bridge status|connection", "network|wifi|internet|bridge status",
        "show|check|get|give me? the|your|a? system? status report?", "status report?", "whats|what is? your|the? system? status", NULL};
    return full_any(p, q);
}

#define PIC "picture|image|photo|photograph|screenshot|pic|drawing"
static int parse_vision(const char *p, DeckCall *c) {
    static const char *const ocr[] = {
        "read|scan|extract|get|copy|transcribe|recognize me? the|any|this|all? text|words|writing|letters in|on|from the|this|that|my " PIC "|sign|label|page|document|camera",
        "read|scan|ocr this|that|the|my? " PIC, "read|scan this|that sign|label|page|document",
        "what does this|that|the|my " PIC "|sign|label say",
        "what text|words is|are in|on this|that|the|my " PIC,
        "what is|does written|say in|on this|that|the|my " PIC, NULL};
    static const char *const scene[] = {
        "describe this|that|the|my " PIC, "describe what you see|is in|on? this|that|the|my? " PIC "?",
        "whats|what is? in|on|shown this|that|the|my " PIC, "whats|what is? this|that a? " PIC " of",
        "what do|can you see in|on this|that|the|my " PIC, "look at this|that|the|my " PIC,
        "tell me whats|what is|you? see? in|on this|that|the|my " PIC, NULL};
    c->vlm_mode = MODE_OCR;
    if (full_any(p, ocr)) return 1;
    c->vlm_mode = MODE_SCENE;
    return full_any(p, scene);
}

static int parse_voice(const char *p) {
    static const char *const q[] = {
        "transcribe what|everything i|im am? say|saying", "transcribe my|this|the? voice|speech|audio|recording|words|microphone|mic",
        "transcribe me?", "write|type down? what i|im am? say|saying", "take|start a? dictation", "take down? dictation",
        "start listening|transcribing|recording", "listen to my voice|speech", "start voice transcription|recording|dictation|typing",
        "turn|convert my|this? voice|speech|words in|into|to text", "voice|speech to text",
        "use|open|start the|my? microphone|mic", "turn on the|my? microphone|mic", "record my voice", "voice transcription|dictation", NULL};
    return full_any(p, q);
}

// ---------------------------------------------------------------- routing
static const char *const tool_names[DECK_TOOL_COUNT] = {"", "system_status", "sd_notes", "math_eval", "timer_alarm",
    "vision_inspect", "voice_transcribe"};

const char *deck_tool_name(DeckTool t) {
    return (int)t > 0 && (int)t < DECK_TOOL_COUNT ? tool_names[t] : "";
}

const char *deck_tool_schema(void) {
    return "[{\"name\":\"system_status\",\"description\":\"Show Wii temperature, memory, and network status\",\"parameters\":{}},"
        "{\"name\":\"sd_notes\",\"description\":\"Save, read, or search notes\",\"parameters\":{"
        "\"action\":{\"type\":\"string\",\"description\":\"write, read, or search\"},"
        "\"text\":{\"type\":\"string\",\"description\":\"note text or search words\"}}},"
        "{\"name\":\"math_eval\",\"description\":\"Calculate a math expression\",\"parameters\":{"
        "\"expression\":{\"type\":\"string\",\"description\":\"math expression\"}}},"
        "{\"name\":\"timer_alarm\",\"description\":\"Set a countdown timer\",\"parameters\":{"
        "\"minutes\":{\"type\":\"integer\",\"description\":\"minutes\"}}},"
        "{\"name\":\"vision_inspect\",\"description\":\"Read text or describe an image\",\"parameters\":{"
        "\"mode\":{\"type\":\"string\",\"description\":\"ocr or scene\"}}},"
        "{\"name\":\"voice_transcribe\",\"description\":\"Transcribe speech from the microphone\",\"parameters\":{}}]";
}

const char *deck_tool_schema_n3(void) {
#define OBJ_NONE "\"parameters\":{\"type\":\"object\",\"properties\":{},\"required\":[]}}"
#define OBJ_OPEN "\"parameters\":{\"type\":\"object\",\"properties\":{"
    return "[{\"name\":\"system_status\",\"description\":\"Get the Wii console's temperature, free memory, and network connection status\"," OBJ_NONE ","
        "{\"name\":\"sd_notes\",\"description\":\"Save a new note, read a note, or search saved notes\"," OBJ_OPEN
        "\"action\":{\"type\":\"string\",\"description\":\"write, read, or search\",\"enum\":[\"write\",\"read\",\"search\"]},"
        "\"text\":{\"type\":\"string\",\"description\":\"note text or search words\"}},\"required\":[\"action\",\"text\"]}},"
        "{\"name\":\"math_eval\",\"description\":\"Calculate the result of an arithmetic expression\"," OBJ_OPEN
        "\"expression\":{\"type\":\"string\",\"description\":\"math expression\"}},\"required\":[\"expression\"]}},"
        "{\"name\":\"timer_alarm\",\"description\":\"Set a countdown timer or reminder\"," OBJ_OPEN
        "\"minutes\":{\"type\":\"integer\",\"description\":\"minutes\"}},\"required\":[\"minutes\"]}},"
        "{\"name\":\"vision_inspect\",\"description\":\"Read the text in the current picture or drawing, or describe the image\"," OBJ_OPEN
        "\"mode\":{\"type\":\"string\",\"description\":\"ocr or scene\",\"enum\":[\"ocr\",\"scene\"]}},\"required\":[\"mode\"]}},"
        "{\"name\":\"voice_transcribe\",\"description\":\"Listen to the microphone and transcribe speech to text\"," OBJ_NONE "]";
#undef OBJ_NONE
#undef OBJ_OPEN
}

static void call_init(DeckCall *c, DeckTool t, DeckSource src, float conf) {
    memset(c, 0, sizeof *c);
    c->tool = t;
    c->source = src;
    c->confidence = conf;
}

static int too_long(const char *s) {
    for (int i = 0; i <= MSG_MAX; i++) if (!s[i]) return 0;
    return 1;
}

int deck_route_rules(const char *msg, DeckCall *out) {
    if (!out) return 0;
    call_init(out, DECK_NONE, DECK_SRC_RULE, 0);
    if (!msg || too_long(msg)) return 0;
    const char *p = skip_lead(msg);
    if (!*p) return 0;
    // Notes go first: their text may contain anything, including other commands.
    for (int t = 0; t < 6; t++) {
        static const DeckTool order[] = {DECK_NOTES, DECK_TIMER, DECK_MATH, DECK_STATUS, DECK_VISION, DECK_VOICE};
        int ok = 0;
        call_init(out, order[t], DECK_SRC_RULE, 1.0f);
        switch (order[t]) {
        case DECK_NOTES:  ok = parse_notes(p, out); break;
        case DECK_TIMER:  ok = parse_timer(p, out); break;
        case DECK_MATH:   ok = parse_math(p, out); break;
        case DECK_STATUS: ok = parse_status(p); break;
        case DECK_VISION: ok = parse_vision(p, out); break;
        case DECK_VOICE:  ok = parse_voice(p); break;
        default: break;
        }
        if (ok) return 1;
    }
    call_init(out, DECK_NONE, DECK_SRC_RULE, 0);
    return 0;
}

int deck_call_from_name(const char *name, const char *msg, DeckSource src, float confidence, DeckCall *out) {
    int t = 0, ok = 0;
    if (!out) return 0;
    call_init(out, DECK_NONE, src, 0);
    if (!name || !msg || too_long(msg)) return 0;
    for (int i = 1; i < DECK_TOOL_COUNT; i++) if (!strcmp(name, tool_names[i])) t = i;
    if (!t) return 0;
    const char *p = skip_lead(msg);
    call_init(out, (DeckTool)t, src, confidence);
    switch (t) {
    case DECK_STATUS:  // these two take no arguments, so require one word that belongs to them: models over-fire here
        ok = has(p, OBJ "|hot|temperature|temp|memory|ram|network|internet|wifi|bridge|connected|connection|online"
                    "|offline|status|ip|fps|latency");
        break;
    case DECK_VOICE:
        ok = has(p, "voice|speech|speak|speaking|microphone|mic|transcribe|transcription|dictate|dictation|record|recording|listen|listening");
        break;
    case DECK_NOTES:
        ok = parse_notes(p, out);
        if (!ok && has(p, "notes|note") && has(p, "show|list|read|see|open|view|have")
            && !has(p, "save|write|add|append|delete|remove|erase|make|take|dont")) {
            // Harmless fallback: listing never writes. Everything that writes needs the explicit wording above.
            call_init(out, DECK_NOTES, src, confidence);
            out->note_action = NOTE_LIST;
            ok = 1;
        }
        break;
    case DECK_MATH:
        ok = find_math(p, out);
        break;
    case DECK_TIMER:
        ok = parse_timer(p, out);
        if (!ok) {
            call_init(out, DECK_TIMER, src, confidence);
            ok = find_duration(p, out);
        }
        break;
    case DECK_VISION:
        ok = parse_vision(p, out);
        if (!ok && has(p, "read|text|ocr|word|words|writing|written|say|says|sign|label|letters|scan")) {
            out->vlm_mode = MODE_OCR;
            ok = 1;
        } else if (!ok && has(p, PIC "|scene|camera|looking|describe")) {
            out->vlm_mode = MODE_SCENE;
            ok = 1;
        }
        break;
    }
    if (!ok) call_init(out, DECK_NONE, src, 0);
    return ok;
}

int deck_first_call_name(const char *model_text, char *name, size_t cap) {
    if (name && cap) name[0] = 0;
    if (!model_text || !name || !cap) return 0;
    const char *p = strstr(model_text, "\"name\"");
    if (!p) return 0;
    p = skip_sp(p + 6);
    if (*p != ':') return 0;
    p = skip_sp(p + 1);
    if (*p++ != '"') return 0;
    for (int i = 1; i < DECK_TOOL_COUNT; i++) {
        size_t n = strlen(tool_names[i]);
        if (!strncmp(p, tool_names[i], n) && p[n] == '"') {
            if (n >= cap) return 0;
            memcpy(name, tool_names[i], n + 1);
            return 1;
        }
    }
    return 0;
}

// ---------------------------------------------------------------- notes: storage
// Keeps [a-z0-9_-], lowercases, turns inner spaces into '-', drops everything else (so no '.', '/', '\\', ':' or
// control byte survives), and stops at 32 characters. A name without a letter or digit is refused.
int note_sanitize(const char *in, char *out, size_t cap) {
    size_t n = 0, keep = 0;
    int useful = 0;
    if (out && cap) out[0] = 0;
    if (!in || !out || cap < 2) return -1;
    for (; *in && n < STEM_MAX && n + 1 < cap; in++) {
        char c = *in;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c == ' ') {
            if (n) out[n++] = '-';
        } else if ((c >= 'a' && c <= 'z') || is_dig(c) || c == '_' || c == '-') {
            useful |= c != '_' && c != '-';
            out[n++] = c;
            keep = n;
        }
    }
    out[useful ? keep : 0] = 0;  // drops trailing spaces
    return useful ? 0 : -1;
}

static int note_path(char *out, const char *root, const char *stem, const char *ext) {
    int n = snprintf(out, PATH_CAP, "%s/%s%s", root, stem, ext);
    return n > 0 && n < PATH_CAP ? 0 : -1;
}

// 1 = exists as regular file, 0 = does not exist, -1 = directory or card error
static int exists(const char *path) {
    struct stat st;
    if (!stat(path, &st)) return S_ISREG(st.st_mode) ? 1 : -1;
    return errno == ENOENT ? 0 : -1;
}

// Power loss between the two renames in commit() leaves only the .bak: put it back.
static void recover(const char *md, const char *bak) {
    if (exists(md) == 0 && exists(bak) == 1) rename(bak, md);
}

// Move tmp over md. FAT's rename refuses an existing target, so the old note steps aside as .bak just before
// the second rename and returns if that fails. At every instant at least one complete copy is on the card.
static int commit(const char *tmp, const char *md, const char *bak, int had_old) {
    if (!rename(tmp, md)) return 0;
    if (had_old) {
        remove(bak);
        if (!rename(md, bak)) {
            if (!rename(tmp, md)) { remove(bak); return 0; }
            rename(bak, md);  // if even this fails, recover() retries on the next access
        }
    }
    remove(tmp);
    return -1;
}

// append = 0 on a name that already exists also appends: a write never destroys an earlier note, and the caller
// finds the text under the name it asked for. An empty stem picks the first free "note-<n>". A missing root is
// created (one level). On any failure the old note is unchanged.
int note_write(const char *root, const char *stem, const char *text, int append) {
    char name[40], md[PATH_CAP], tmp[PATH_CAP], bak[PATH_CAP];
    (void)append;  // both modes keep existing text, see above
    if (!root || !*root || !text) return -1;
    size_t len = strlen(text), old = 0;
    if (!len || len > NOTE_MAX_BYTES) return -1;
    int had = 1;
    if (!stem || !*stem) {
        for (int i = 1; i <= 999 && had == 1; i++) {
            snprintf(name, sizeof name, "note-%d", i);
            if (note_path(md, root, name, ".md") || note_path(bak, root, name, ".bak")) return -1;
            recover(md, bak);
            had = exists(md);
        }
        if (had) return -1;
    } else if (note_sanitize(stem, name, sizeof name)) return -1;
    if (note_path(md, root, name, ".md") || note_path(tmp, root, name, ".tmp") || note_path(bak, root, name, ".bak")) return -1;
    recover(md, bak);
    if ((had = exists(md)) < 0) return -1;

    FILE *in = NULL, *f;
    if (had && !(in = fopen(md, "rb"))) return -1;
    f = fopen(tmp, "wb");
    if (!f && !had && !mkdir(root, 0777)) f = fopen(tmp, "wb");
    if (!f) { if (in) fclose(in); return -1; }
    int bad = 0;
    if (in) {
        char buf[512], last = '\n';
        size_t n;
        while (!bad && (n = fread(buf, 1, sizeof buf, in)) > 0) {
            old += n;
            last = buf[n - 1];
            bad = old > NOTE_MAX_BYTES || fwrite(buf, 1, n, f) != n;
        }
        bad |= ferror(in) != 0;
        fclose(in);
        if (!bad && last != '\n') { old++; bad = fputc('\n', f) == EOF; }
    }
    if (!bad) bad = old + len > NOTE_MAX_BYTES || fwrite(text, 1, len, f) != len;
    if (fflush(f)) bad = 1;
    if (fclose(f)) bad = 1;
    if (bad) { remove(tmp); return -1; }
    return commit(tmp, md, bak, had);
}

int note_read(const char *root, const char *stem, char *out, size_t cap) {
    char name[40], md[PATH_CAP], bak[PATH_CAP];
    if (out && cap) out[0] = 0;
    if (!root || !*root || !out || !cap || note_sanitize(stem, name, sizeof name)) return -1;
    if (note_path(md, root, name, ".md") || note_path(bak, root, name, ".bak")) return -1;
    recover(md, bak);
    FILE *f = fopen(md, "rb");
    if (!f) return -1;
    size_t max = cap - 1 > NOTE_MAX_BYTES ? NOTE_MAX_BYTES : cap - 1;
    size_t n = fread(out, 1, max, f);
    int bad = ferror(f);
    fclose(f);
    out[bad ? 0 : n] = 0;
    return bad ? -1 : (int)n;
}

// Is this directory entry a note we could also open by name? Fills stem (40 bytes) and path (PATH_CAP).
static int note_entry(const char *root, const char *file, char *stem, char *path) {
    char raw[40];
    struct stat st;
    size_t n = strlen(file);
    if (file[0] == '.' || n < 4 || n - 3 > STEM_MAX) return 0;
    if (file[n - 3] != '.' || tolower((unsigned char)file[n - 2]) != 'm' || tolower((unsigned char)file[n - 1]) != 'd') return 0;
    memcpy(raw, file, n - 3);
    raw[n - 3] = 0;
    if (note_sanitize(raw, stem, 40)) return 0;
    for (size_t i = 0; i < n - 2; i++) if (tolower((unsigned char)raw[i]) != stem[i]) return 0;
    return !note_path(path, root, raw, file + n - 3) && !stat(path, &st) && S_ISREG(st.st_mode);
}

// A directory that does not exist yet holds no notes (0); any other failure is -1.
int note_list(const char *root, char names[][40], int max) {
    char stem[40], path[PATH_CAP];
    struct dirent *de;
    int n = 0;
    if (!root || !*root || !names || max < 0) return -1;
    DIR *d = opendir(root);
    if (!d) return errno == ENOENT ? 0 : -1;
    while ((de = readdir(d)) != NULL) {
        if (!note_entry(root, de->d_name, stem, path)) continue;
        int i = n;
        while (i > 0 && strcmp(names[i - 1], stem) > 0) i--;
        if (i >= max) continue;  // full: keep the alphabetically first ones
        if (n < max) n++;
        memmove(names + i + 1, names + i, (size_t)(n - 1 - i) * sizeof names[0]);
        memcpy(names[i], stem, sizeof stem);
    }
    closedir(d);
    return n;
}

// Does the line contain every word, ignoring case?
static int line_matches(const char *line, const char *words) {
    for (;;) {
        words = skip_sp(words);
        if (!*words) return 1;
        size_t n = 0;
        while (words[n] && !is_sp(words[n])) n++;
        const char *p = line;
        for (; *p; p++) {
            size_t i = 0;
            while (i < n && tolower((unsigned char)p[i]) == tolower((unsigned char)words[i])) i++;
            if (i == n) break;
        }
        if (!*p) return 0;
        words += n;
    }
}

// Writes "stem: line" rows while they fit, but counts every match. Lines over 511 bytes are searched in pieces.
int note_search(const char *root, const char *words, char *out, size_t cap) {
    char stem[40], path[PATH_CAP], line[512];
    struct dirent *de;
    size_t used = 0;
    int hits = 0;
    if (out && cap) out[0] = 0;
    if (!root || !*root || !words) return -1;
    if (!*skip_sp(words)) return 0;
    DIR *d = opendir(root);
    if (!d) return errno == ENOENT ? 0 : -1;
    while ((de = readdir(d)) != NULL) {
        if (!note_entry(root, de->d_name, stem, path)) continue;
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        size_t scanned = 0;
        while (scanned <= NOTE_MAX_BYTES && fgets(line, sizeof line, f)) {
            scanned += strlen(line);
            line[strcspn(line, "\r\n")] = 0;
            if (!line_matches(line, words)) continue;
            hits++;
            for (char *p = line; *p; p++) if ((unsigned char)*p < 32 || *p == 127) *p = ' ';
            size_t need = strlen(stem) + strlen(line) + 3;
            if (out && used < cap && need < cap - used) {
                snprintf(out + used, cap - used, "%s: %s\n", stem, line);
                used += need;
            }
        }
        fclose(f);
    }
    closedir(d);
    return hits;
}

// ---------------------------------------------------------------- timer
void timer_start(DeckTimer *t, uint64_t now_ms, int seconds, const char *label) {
    memset(t, 0, sizeof *t);
    if (seconds < 1) return;
    if (seconds > 86400) seconds = 86400;
    t->end_ms = now_ms + (uint64_t)seconds * 1000;
    t->active = 1;
    snprintf(t->label, sizeof t->label, "%s", label ? label : "");
}

int timer_left(const DeckTimer *t, uint64_t now_ms) {
    if (!t->active || now_ms >= t->end_ms) return 0;
    return (int)((t->end_ms - now_ms + 999) / 1000);
}

int timer_poll(DeckTimer *t, uint64_t now_ms) {
    if (!t->active || now_ms < t->end_ms) return 0;
    t->active = 0;
    t->fired = 1;
    return 1;
}
