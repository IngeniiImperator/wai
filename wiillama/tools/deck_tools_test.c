// Standalone test for deck_tools.c. From the repository root:
//   gcc -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Iwiillama/wii/source
//       wiillama/tools/deck_tools_test.c wiillama/wii/source/deck_tools.c -lm -o /tmp/deck_tools_test
// Run it again with -ffast-math, which the Wii build uses.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "deck_tools.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s | ", __LINE__, #c); \
    printf(" " __VA_ARGS__); printf("\n"); } } while (0)

// Stand-in for libc rename: like FAT it can refuse an existing target, and it can fail on the n-th call.
static int fat_mode, rename_calls;
static unsigned rename_fail_mask;
int rename(const char *a, const char *b) {
    int n = rename_calls++;
    if (n < 32 && (rename_fail_mask >> n & 1)) { errno = EIO; return -1; }
    if (fat_mode && !access(b, F_OK)) { errno = EEXIST; return -1; }
    return renameat(AT_FDCWD, a, AT_FDCWD, b);
}
static void rename_setup(int fat, unsigned mask) { fat_mode = fat; rename_fail_mask = mask; rename_calls = 0; }

// ---------------------------------------------------------------- routing
typedef struct { const char *msg; DeckTool tool; int arg; const char *text, *name; } Route;
// arg: note action, seconds, or vision mode

static void check_call(const char *msg, int got, const DeckCall *c, const Route *w) {
    CHECK(got == (w->tool != DECK_NONE) && c->tool == w->tool, "'%s' -> %d %s", msg, got, deck_tool_name(c->tool));
    if (!got || c->tool != w->tool) return;
    int arg = c->tool == DECK_NOTES ? (int)c->note_action : c->tool == DECK_TIMER ? c->seconds : c->vlm_mode;
    CHECK(arg == w->arg, "'%s' arg %d, want %d", msg, arg, w->arg);
    if (w->text) CHECK(!strcmp(c->text, w->text), "'%s' text '%s'", msg, c->text);
    if (w->name) CHECK(!strcmp(c->note_name, w->name), "'%s' name '%s'", msg, c->note_name);
}

static void test_route(void) {
    static const Route R[] = {
        // timers
        {"set a timer for 5 minutes", DECK_TIMER, 300, "", 0}, {"start a 90 second countdown", DECK_TIMER, 90, 0, 0},
        {"Hey Llami, can you set a timer for ten minutes please?", DECK_TIMER, 600, 0, 0},
        {"set a timer for 1 hour and 30 minutes", DECK_TIMER, 5400, 0, 0}, {"timer for half an hour", DECK_TIMER, 1800, 0, 0},
        {"set a timer for ninety seconds", DECK_TIMER, 90, 0, 0}, {"set a twenty-five minute timer", DECK_TIMER, 1500, 0, 0},
        {"5-minute timer", DECK_TIMER, 300, 0, 0}, {"set an hour timer", DECK_TIMER, 3600, 0, 0},
        {"timer 1h 5m 3s", DECK_TIMER, 3903, 0, 0}, {"set timer: 45s", DECK_TIMER, 45, 0, 0},
        {"set a timer for an hour and a half", DECK_TIMER, 5400, 0, 0}, {"set a timer for 1.5 hours", DECK_TIMER, 5400, 0, 0},
        {"set a timer for two and a half minutes", DECK_TIMER, 150, 0, 0}, {"count down from 30 seconds", DECK_TIMER, 30, 0, 0},
        {"set a timer for a quarter of an hour", DECK_TIMER, 900, 0, 0}, {"set an alarm for 24 hours", DECK_TIMER, 86400, 0, 0},
        {"set a timer for 8 minutes for the pasta", DECK_TIMER, 480, "the pasta", 0},
        {"wake me up in 20 minutes", DECK_TIMER, 1200, 0, 0}, {"remind me to call mom in 10 minutes", DECK_TIMER, 600, "call mom", 0},
        {"set a timer for one hundred and five seconds", DECK_TIMER, 105, 0, 0},
        {"set a timer for 0 minutes", DECK_NONE, 0, 0, 0}, {"set a timer for 25 hours", DECK_NONE, 0, 0, 0},
        {"set a timer for 86401 seconds", DECK_NONE, 0, 0, 0}, {"set a timer for -5 minutes", DECK_NONE, 0, 0, 0},
        {"set a timer for 1e999 hours", DECK_NONE, 0, 0, 0}, {"set a timer", DECK_NONE, 0, 0, 0}, {"set a timer for 5", DECK_NONE, 0, 0, 0},
        {"set an alarm for 7 am", DECK_NONE, 0, 0, 0}, {"set a timer for 5 minutes to midnight", DECK_NONE, 0, 0, 0},
        {"I ran for 5 minutes", DECK_NONE, 0, 0, 0}, {"how do I set a timer for 5 minutes", DECK_NONE, 0, 0, 0},
        {"don't set a timer for 5 minutes", DECK_NONE, 0, 0, 0}, {"set a timer for 2 days", DECK_NONE, 0, 0, 0},
        // note writes
        {"save a note: buy milk", DECK_NOTES, NOTE_WRITE, "buy milk", ""}, {"Save a note that the key is under the mat.", DECK_NOTES, NOTE_WRITE, "the key is under the mat.", ""},
        {"save a note buy milk", DECK_NOTES, NOTE_WRITE, "buy milk", ""},
        {"save a note called groceries: milk, eggs", DECK_NOTES, NOTE_WRITE, "milk, eggs", "groceries"},
        {"save a note called Shopping List with bread", DECK_NOTES, NOTE_WRITE, "bread", "shopping-list"},
        {"save a note called \"to do\" call mom", DECK_NOTES, NOTE_WRITE, "call mom", "to-do"},
        {"save a note called plan meet at 5:30", DECK_NOTES, NOTE_WRITE, "meet at 5:30", "plan"},
        {"save a note called ../../etc/passwd: x1", DECK_NOTES, NOTE_WRITE, "x1", "etcpasswd"},
        {"write a note: set a timer for 5 minutes", DECK_NOTES, NOTE_WRITE, "set a timer for 5 minutes", ""},
        {"make a note to call mom", DECK_NOTES, NOTE_WRITE, "call mom", ""}, {"write this down: 2+2", DECK_NOTES, NOTE_WRITE, "2+2", ""},
        {"write down buy milk", DECK_NOTES, NOTE_WRITE, "buy milk", ""}, {"jot down that rent is due", DECK_NOTES, NOTE_WRITE, "rent is due", ""},
        {"add bread to my notes", DECK_NOTES, NOTE_WRITE, "bread", ""}, {"add to my notes: bread", DECK_NOTES, NOTE_WRITE, "bread", ""},
        {"add eggs to my groceries note", DECK_NOTES, NOTE_APPEND, "eggs", "groceries"},
        {"append to groceries: eggs", DECK_NOTES, NOTE_APPEND, "eggs", "groceries"},
        {"add to my groceries note: eggs", DECK_NOTES, NOTE_APPEND, "eggs", "groceries"},
        {"append eggs to the note called groceries", DECK_NOTES, NOTE_APPEND, "eggs", "groceries"},
        // things that must never write
        {"note that cats are cute animals, right?", DECK_NONE, 0, 0, 0}, {"save a note", DECK_NONE, 0, 0, 0}, {"save a note?", DECK_NONE, 0, 0, 0},
        {"save this to my notes", DECK_NONE, 0, 0, 0}, {"write a note to my mom about the party", DECK_NONE, 0, 0, 0},
        {"write a short poem about the sea", DECK_NONE, 0, 0, 0}, {"write down a recipe for pancakes", DECK_NONE, 0, 0, 0},
        {"how do I save a note", DECK_NONE, 0, 0, 0}, {"append 5 to the list in python", DECK_NONE, 0, 0, 0},
        {"write down everything you know about cats", DECK_NONE, 0, 0, 0}, {"write down me a poem", DECK_NONE, 0, 0, 0},
        {"add a note of humor to my speech", DECK_NONE, 0, 0, 0}, {"create a note that explains gravity", DECK_NONE, 0, 0, 0},
        {"save the note for later", DECK_NONE, 0, 0, 0}, {"555-1234", DECK_NONE, 0, 0, 0}, {"create a note: tea", DECK_NOTES, NOTE_WRITE, "tea", ""},
        {"save the whales", DECK_NONE, 0, 0, 0}, {"take note of the time", DECK_NONE, 0, 0, 0}, {"add eggs to the bowl", DECK_NONE, 0, 0, 0},
        {"remember that I like tea", DECK_NONE, 0, 0, 0}, {"remember when my dog ran off", DECK_NONE, 0, 0, 0},
        {"what did you write about", DECK_NONE, 0, 0, 0}, {"listen to my story", DECK_NONE, 0, 0, 0},
        {"remember that my", DECK_NONE, 0, 0, 0}, {"remember that my?", DECK_NONE, 0, 0, 0},
        {"remember that my birthday is tomorrow?", DECK_NONE, 0, 0, 0}, {"what is a musical note", DECK_NONE, 0, 0, 0},
        // other notes
        {"search my notes for milk", DECK_NOTES, NOTE_SEARCH, "milk", ""}, {"find milk in my notes", DECK_NOTES, NOTE_SEARCH, "milk", 0},
        {"what do my notes say about rent?", DECK_NOTES, NOTE_SEARCH, "rent", 0}, {"list my notes", DECK_NOTES, NOTE_LIST, "", ""},
        {"show me all of my notes please", DECK_NOTES, NOTE_LIST, 0, 0}, {"what notes do I have?", DECK_NOTES, NOTE_LIST, 0, 0},
        {"read my groceries note", DECK_NOTES, NOTE_READ, "", "groceries"}, {"read note groceries", DECK_NOTES, NOTE_READ, 0, "groceries"},
        {"open the note called groceries.md please", DECK_NOTES, NOTE_READ, 0, "groceries"},
        {"what does my groceries note say?", DECK_NOTES, NOTE_READ, 0, "groceries"},
        // math
        {"what is 48 times 17", DECK_MATH, 0, "48 times 17", 0}, {"calculate (12+5)*3", DECK_MATH, 0, "(12+5)*3", 0},
        {"how much is 15 percent of 80", DECK_MATH, 0, "15 percent of 80", 0}, {"What's 20% of 50?", DECK_MATH, 0, "20% of 50", 0},
        {"2+2=", DECK_MATH, 0, "2+2", 0}, {"what is 5 divided by 0?", DECK_MATH, 0, "5 divided by 0", 0},
        {"-3 + 5", DECK_MATH, 0, "-3 + 5", 0}, {"what does 6 x 7 equal", DECK_MATH, 0, "6 x 7", 0},
        {"what is the square root of 144", DECK_MATH, 0, 0, 0}, {"10-2-3", DECK_MATH, 0, 0, 0},
        {"what is 9/11", DECK_NONE, 0, 0, 0}, {"2026-12-30", DECK_NONE, 0, 0, 0}, {"12/25/26", DECK_NONE, 0, 0, 0}, {"42", DECK_NONE, 0, 0, 0},
        {"what is 2024?", DECK_NONE, 0, 0, 0}, {"what is 5!", DECK_NONE, 0, 0, 0}, {"why is 7 x 6 equal to 42?", DECK_NONE, 0, 0, 0},
        {"1/0 bananas", DECK_NONE, 0, 0, 0}, {"what is love times infinity", DECK_NONE, 0, 0, 0},
        // status
        {"how hot is the wii", DECK_STATUS, 0, 0, 0}, {"how much memory is free", DECK_STATUS, 0, 0, 0}, {"system status", DECK_STATUS, 0, 0, 0}, {"what's your status?", DECK_STATUS, 0, 0, 0},
        {"wii temperature", DECK_STATUS, 0, 0, 0}, {"What's the wii's IP address?", DECK_STATUS, 0, 0, 0}, {"are you online?", DECK_STATUS, 0, 0, 0},
        {"how much free ram do you have", DECK_STATUS, 0, 0, 0}, {"what is the temperature of the console", DECK_STATUS, 0, 0, 0},
        {"how hot is the sun", DECK_NONE, 0, 0, 0}, {"what is the temperature", DECK_NONE, 0, 0, 0},
        {"how much memory does a computer need", DECK_NONE, 0, 0, 0}, {"what is a wii", DECK_NONE, 0, 0, 0},
        // vision
        {"read the text in this picture", DECK_VISION, 1, 0, 0}, {"what does this sign say?", DECK_VISION, 1, 0, 0},
        {"describe this picture", DECK_VISION, 2, 0, 0}, {"what's in this photo?", DECK_VISION, 2, 0, 0},
        {"what is this a picture of", DECK_VISION, 2, 0, 0}, {"what's this a picture of?", DECK_VISION, 2, 0, 0},
        {"tell me what you see in this picture", DECK_VISION, 2, 0, 0}, {"tell me what's in this image", DECK_VISION, 2, 0, 0}, {"paint a picture of a cat", DECK_NONE, 0, 0, 0},
        {"describe the picture of dorian gray", DECK_NONE, 0, 0, 0}, {"read me a story", DECK_NONE, 0, 0, 0},
        // voice
        {"transcribe what I say", DECK_VOICE, 0, 0, 0}, {"transcribe what I'm saying", DECK_VOICE, 0, 0, 0}, {"write down what I say", DECK_VOICE, 0, 0, 0},
        {"take dictation", DECK_VOICE, 0, 0, 0}, {"listen to me", DECK_NONE, 0, 0, 0}, {"what is a microphone", DECK_NONE, 0, 0, 0},
        // chat
        {"tell me a fun fact about the sea", DECK_NONE, 0, 0, 0}, {"why is the sky blue", DECK_NONE, 0, 0, 0}, {"explain gravity simply", DECK_NONE, 0, 0, 0},
        {"how do computers work", DECK_NONE, 0, 0, 0}, {"I have two dogs", DECK_NONE, 0, 0, 0}, {"what year was it 10 years after the war", DECK_NONE, 0, 0, 0},
        {"hi", DECK_NONE, 0, 0, 0}, {"", DECK_NONE, 0, 0, 0}, {"?", DECK_NONE, 0, 0, 0}, {"one on one", DECK_NONE, 0, 0, 0},
        {"give me a second", DECK_NONE, 0, 0, 0}, {"tell me about World War 2 - the end", DECK_NONE, 0, 0, 0},
        {"what is one way to learn 3 things", DECK_NONE, 0, 0, 0},
    };
    DeckCall c;
    for (size_t i = 0; i < sizeof R / sizeof *R; i++) {
        int r = deck_route_rules(R[i].msg, &c);
        check_call(R[i].msg, r, &c, &R[i]);
        if (r) CHECK(c.source == DECK_SRC_RULE && c.confidence == 1.0f, "%s", R[i].msg);
    }
    CHECK(!deck_route_rules(NULL, &c)); CHECK(!deck_route_rules("2+2", NULL));

    char big[3000] = "save a note: ";
    memset(big + 13, 'a', 300); big[313] = 0;
    CHECK(!deck_route_rules(big, &c), "a body that does not fit must not be cut silently");
    big[13 + 255] = 0;
    CHECK(deck_route_rules(big, &c) && strlen(c.text) == 255);
    memset(big, 'a', sizeof big - 1); big[sizeof big - 1] = 0;
    CHECK(!deck_route_rules(big, &c));
}

static void test_names(void) {
    static const struct { const char *name; Route w; } N[] = {
        {"math_eval", {"can you work out 48 times 17 for me", DECK_MATH, 0, "48 times 17", 0}},
        {"math_eval", {"I need help with this math problem: (1+2)*3", DECK_MATH, 0, "(1+2)*3", 0}},
        {"math_eval", {"the cube root of 27 plus 1", DECK_NONE, 0, 0, 0}}, {"math_eval", {"subtract 5 from 3 plus 2", DECK_NONE, 0, 0, 0}},
        {"math_eval", {"tell me a joke", DECK_NONE, 0, 0, 0}},
        {"timer_alarm", {"my eggs need 7 minutes", DECK_TIMER, 420, 0, 0}}, {"timer_alarm", {"5 minutes or 10 minutes", DECK_NONE, 0, 0, 0}},
        {"timer_alarm", {"don't time 5 minutes", DECK_NONE, 0, 0, 0}}, {"timer_alarm", {"set a timer", DECK_NONE, 0, 0, 0}},
        {"timer_alarm", {"about -5 minutes", DECK_NONE, 0, 0, 0}}, {"timer_alarm", {"boil for 1 day and 2 hours", DECK_NONE, 0, 0, 0}},
        {"sd_notes", {"save a note: buy milk", DECK_NOTES, NOTE_WRITE, "buy milk", ""}},
        {"sd_notes", {"note that cats are cute animals, right?", DECK_NONE, 0, 0, 0}}, {"sd_notes", {"please save something", DECK_NONE, 0, 0, 0}},
        {"sd_notes", {"I want to see the notes", DECK_NOTES, NOTE_LIST, 0, 0}}, {"sd_notes", {"delete the notes I have", DECK_NONE, 0, 0, 0}},
        {"system_status", {"are you ok in there", DECK_NONE, 0, 0, 0}}, {"voice_transcribe", {"take down my words", DECK_NONE, 0, 0, 0}},
        {"vision_inspect", {"what words are on the box", DECK_VISION, 1, 0, 0}}, {"vision_inspect", {"describe the scene", DECK_VISION, 2, 0, 0}},
        {"vision_inspect", {"why is the sky blue", DECK_NONE, 0, 0, 0}},
        {"rm_rf", {"2+2", DECK_NONE, 0, 0, 0}}, {"", {"2+2", DECK_NONE, 0, 0, 0}},
    };
    DeckCall c;
    for (size_t i = 0; i < sizeof N / sizeof *N; i++) {
        int r = deck_call_from_name(N[i].name, N[i].w.msg, DECK_SRC_NEEDLE1, 0.5f, &c);
        check_call(N[i].w.msg, r, &c, &N[i].w);
        CHECK(c.source == DECK_SRC_NEEDLE1 && c.confidence == (r ? 0.5f : 0.0f));
    }
    CHECK(!deck_call_from_name(NULL, "x", DECK_SRC_USER, 1, &c)); CHECK(!deck_call_from_name("math_eval", NULL, DECK_SRC_USER, 1, &c));

    char n[40];
    CHECK(deck_first_call_name("<tool_call> [{\"name\":\"sd_notes\",\"arguments\":{\"action\":\"read\"}}]", n, sizeof n) && !strcmp(n, "sd_notes"));
    CHECK(deck_first_call_name("[{ \"name\" : \"math_eval\"", n, sizeof n) && !strcmp(n, "math_eval"));
    CHECK(!deck_first_call_name("[{\"name\":\"math_evaluate\"}]", n, sizeof n) && !*n);
    CHECK(!deck_first_call_name("[{\"name\":\"bogus\"},{\"name\":\"math_eval\"}]", n, sizeof n), "only the first name counts");
    CHECK(!deck_first_call_name("[{\"name\":\"math_eval", n, sizeof n)); CHECK(!deck_first_call_name("[{\"name\":\"math_eval\"}]", n, 9));
    CHECK(deck_first_call_name("[{\"name\":\"math_eval\"}]", n, 10)); CHECK(!deck_first_call_name("\"name\"", n, sizeof n));
    CHECK(!deck_first_call_name(NULL, n, sizeof n)); CHECK(!deck_first_call_name("", n, sizeof n));

    CHECK(!strcmp(deck_tool_name(DECK_STATUS), "system_status") && !strcmp(deck_tool_name(DECK_VOICE), "voice_transcribe"));
    CHECK(!*deck_tool_name(DECK_NONE) && !*deck_tool_name(DECK_TOOL_COUNT) && !*deck_tool_name((DeckTool)-1));
    CHECK(!strcmp(deck_tool_schema(), "[{\"name\":\"system_status\",\"description\":\"Show Wii temperature, memory, and network status\",\"parameters\":{}},{\"name\":\"sd_notes\",\"description\":\"Save, read, or search notes\",\"parameters\":{\"action\":{\"type\":\"string\",\"description\":\"write, read, or search\"},\"text\":{\"type\":\"string\",\"description\":\"note text or search words\"}}},{\"name\":\"math_eval\",\"description\":\"Calculate a math expression\",\"parameters\":{\"expression\":{\"type\":\"string\",\"description\":\"math expression\"}}},{\"name\":\"timer_alarm\",\"description\":\"Set a countdown timer\",\"parameters\":{\"minutes\":{\"type\":\"integer\",\"description\":\"minutes\"}}},{\"name\":\"vision_inspect\",\"description\":\"Read text or describe an image\",\"parameters\":{\"mode\":{\"type\":\"string\",\"description\":\"ocr or scene\"}}},{\"name\":\"voice_transcribe\",\"description\":\"Transcribe speech from the microphone\",\"parameters\":{}}]"));
}

// ---------------------------------------------------------------- math
static void test_math(void) {
    static const struct { const char *e, *want; } M[] = {  // want NULL = error
        {"42", "42"}, {"48 times 17", "816"}, {"(12+5)*3", "51"}, {"15 percent of 80", "12"}, {"20% of 50", "10"},
        {"100 / 10% of 50", "20"}, {"10 + 20% of 50", "20"}, {"20% of 50 * 2", "20"}, {"10% of 20% of 50", "1"}, {"-20% of 50", "-10"},
        {"17 % 5", "2"}, {"17%5", "2"}, {"-7 % 3", "-1"}, {"10 % -3", "1"}, {"17 mod 5", "2"}, {"2 * 7 % 4", "2"}, {"5 % 0", NULL},
        {"50% - 3", NULL}, {"100 + 10%", NULL}, {"10%", NULL}, {"15 percent", NULL},
        {"2^10", "1024"}, {"2^3^2", "512"}, {"-2^2", "-4"}, {"(-2)^2", "4"}, {"2^-1", "0.5"}, {"3^33", "5559060566555523"}, {"3^40", "1.21576654591e+19"}, {"10^15", "1000000000000000"},
        {"9 squared", "81"}, {"2 cubed", "8"}, {"2 to the power of 8", "256"}, {"0^0", "1"}, {"0^-1", NULL}, {"(-8)^0.5", NULL},
        {"sqrt 144", "12"}, {"sqrt(16)+9", "13"}, {"the square root of 81", "9"}, {"sqrt -4", NULL}, {"sqrt(2)^2", "2"},
        {"0.1+0.2", "0.3"}, {".5 + .25", "0.75"}, {"1,000 * 3", "3000"}, {"1,000,000 + 1", "1000001"}, {"1,5 + 1", NULL}, {"2e3 + 1", "2001"},
        {"3x4", "12"}, {"3 X 4", "12"}, {"7 - 11", "-4"}, {"5 - -3", "8"}, {"10 - 2 - 3", "5"}, {"10/4", "2.5"}, {"2/3", "0.666666666667"},
        {"8 over 2", "4"}, {"two plus two", "4"}, {"twenty-five minus five", "20"}, {"twenty - five", "15"}, {"two hundred and five plus one", "206"},
        {"three thousand four hundred plus 1", "3401"}, {"3 million / 2", "1500000"}, {"five multiplied by minus 2", "-10"},
        {"What is 12 times 7?", "84"}, {"Hey Llami, what does 6 x 7 equal?", "42"}, {"how much is 2+2, please", "4"}, {"(2+2)*3 =", "12"},
        {"1/3*3", "1"}, {"9007199254740992 + 0", "9007199254740992"}, {"0 * -1", "0"}, {"1e-200 * 1e-200", "0"},
        {"5/0", NULL}, {"0/0", NULL}, {"5/(3-3)", NULL}, {"1e308*10", NULL}, {"1e999", NULL}, {"9^9^9^9", NULL}, {"-1e308-1e308", NULL},
        {"1e999 - 1e999", NULL}, {"nan", NULL}, {"inf + 1", NULL}, {"0x10", "0"}, {"", NULL}, {"   ", NULL}, {"+", NULL}, {"1 +", NULL}, {"((((", NULL},
        {"1 2", NULL}, {"2+2 cats", NULL}, {"(1", NULL}, {"1)", NULL}, {"1..2+3", NULL}, {"5!", NULL}, {"3+5!", NULL}, {"2(3)", NULL}, {"1/0 cats", NULL},
        {"48 * 17.978;", "862.944"}, {"two three", NULL}, {"2 ** 3", NULL}, {"system(1)", NULL},
    };
    double v;
    char err[64], out[64];
    for (size_t i = 0; i < sizeof M / sizeof *M; i++) {
        *err = 0;
        int r = math_eval(M[i].e, &v, err, sizeof err);
        math_format(v, out, sizeof out);
        CHECK(r == (M[i].want ? 0 : -1), "'%s' -> %d %s '%s'", M[i].e, r, out, err);
        if (M[i].want) CHECK(!strcmp(out, M[i].want) && !*err, "'%s' = %s, want %s", M[i].e, out, M[i].want);
        else CHECK(*err, "'%s' has no message", M[i].e);
    }
    CHECK(math_eval("5/0", &v, err, sizeof err) && strstr(err, "zero")); CHECK(math_eval("9^9^9", &v, err, sizeof err) && strstr(err, "big"));
    CHECK(math_eval("5/0", &v, NULL, 0) == -1); CHECK(math_eval("1+", &v, err, 1) == -1 && !*err); CHECK(math_eval(NULL, &v, err, sizeof err) == -1);
    CHECK(math_eval("48*17", &v, err, sizeof err) == 0 && v == 816.0); CHECK(math_eval("7^20", &v, NULL, 0) == 0 && v == 79792266297612001.0);

    // every kind of nesting, far too deep and just fine
    static const char *const nest[] = {"(", "-(", "sqrt ", "2^", "1% of ", "- "};
    static char deep[70000];
    for (size_t k = 0; k < sizeof nest / sizeof *nest; k++) {
        size_t n = strlen(nest[k]), p = 0;
        for (int i = 0; i < 10000; i++, p += n) memcpy(deep + p, nest[k], n);
        strcpy(deep + p, "1");
        int r = math_eval(deep, &v, err, sizeof err);
        CHECK(k == 5 ? r == 0 : r == -1, "nest %s", nest[k]);
    }
    strcpy(deep, "((((((((((((((((((((((((((((((1+1))))))))))))))))))))))))))))))");
    CHECK(math_eval(deep, &v, err, sizeof err) == 0 && v == 2.0, "30 levels: %s", err);

    uint64_t bits = 0x7ff0000000000000ULL;
    memcpy(&v, &bits, 8); math_format(v, out, sizeof out); CHECK(!strcmp(out, "too big"), "%s", out);
    bits = 0x7ff8000000000000ULL;
    memcpy(&v, &bits, 8); math_format(v, out, sizeof out); CHECK(!strcmp(out, "not a number"), "%s", out);
    math_format(1234.5, out, 3); CHECK(!strcmp(out, "12")); math_format(1, out, 0);
}

// ---------------------------------------------------------------- notes
static char base[64], root[96], outside[96];

static void put_file(const char *name, const char *text) {
    char p[256];
    snprintf(p, sizeof p, "%s/%s", root, name);
    FILE *f = fopen(p, "wb");
    if (!f) { perror(p); exit(1); }
    fputs(text, f);
    fclose(f);
}
static int have(const char *name) {
    char p[256];
    snprintf(p, sizeof p, "%s/%s", root, name);
    return !access(p, F_OK);
}
static void wipe(const char *dir) {
    DIR *d = opendir(dir);
    struct dirent *e;
    char p[512];
    if (!d) return;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (remove(p)) { wipe(p); remove(p); }
    }
    closedir(d);
}
static int count(const char *dir) {
    DIR *d = opendir(dir);
    int n = -2;
    if (!d) return -1;
    while (readdir(d)) n++;
    closedir(d);
    return n;
}
static int open_fds(void) { return count("/proc/self/fd"); }

static void test_sanitize(void) {
    static const struct { const char *in, *want; } S[] = {
        {"Groceries", "groceries"}, {"to do list", "to-do-list"}, {"  a b  ", "a-b"}, {"a_b-9", "a_b-9"}, {"../../etc/passwd", "etcpasswd"},
        {"sd:/apps\\x", "sdappsx"}, {"a\nb\tc\x7f", "abc"}, {"caf\xc3\xa9", "caf"}, {"0123456789012345678901234567890123456789", "01234567890123456789012345678901"},
        {"", NULL}, {"..", NULL}, {"   ", NULL}, {"/", NULL}, {"---", NULL}, {"_", NULL}, {"\x01\x02", NULL}, {"\xe2\x82\xac", NULL},
    };
    char o[40], o2[40];
    for (size_t i = 0; i < sizeof S / sizeof *S; i++) {
        int r = note_sanitize(S[i].in, o, sizeof o);
        CHECK(r == (S[i].want ? 0 : -1) && !strcmp(o, S[i].want ? S[i].want : ""), "'%s' -> %d '%s'", S[i].in, r, o);
        if (!r) CHECK(!note_sanitize(o, o2, sizeof o2) && !strcmp(o, o2));
    }
    CHECK(note_sanitize(NULL, o, sizeof o) == -1); CHECK(note_sanitize("a", o, 1) == -1); CHECK(note_sanitize("a", NULL, 0) == -1);
    CHECK(note_sanitize("abcdef", o, 4) == 0 && !strcmp(o, "abc"));
}

static void test_notes(void) {
    static char buf[NOTE_MAX_BYTES + 100], big[NOTE_MAX_BYTES + 100];
    char names[64][40];
    CHECK(note_list(root, names, 64) == 0, "missing directory"); CHECK(note_search(root, "x", buf, sizeof buf) == 0);
    CHECK(note_read(root, "x", buf, sizeof buf) == -1);

    for (int fat = 0; fat < 2; fat++) {
        wipe(root); rmdir(root);
        rename_setup(fat, 0);
        CHECK(note_write(root, "Groceries", "milk", 0) == 0, "creates the directory");
        CHECK(note_read(root, "groceries", buf, sizeof buf) == 4 && !strcmp(buf, "milk"));
        CHECK(note_write(root, "groceries", "eggs", 1) == 0 && note_read(root, "groceries", buf, sizeof buf) == 9 && !strcmp(buf, "milk\neggs"));
        CHECK(note_write(root, "groceries", "tea", 0) == 0 && note_read(root, "groceries", buf, sizeof buf) == 13 && !strcmp(buf, "milk\neggs\ntea"), "write keeps old text");
        CHECK(count(root) == 1, "no temporary files left: %d", count(root));
        CHECK(note_write(root, "", "one", 0) == 0 && note_write(root, NULL, "two", 0) == 0);
        CHECK(note_read(root, "note-1", buf, sizeof buf) == 3 && note_read(root, "note-2", buf, sizeof buf) == 3 && !strcmp(buf, "two"));
        CHECK(note_read(root, "groceries", buf, 5) == 4 && !strcmp(buf, "milk")); CHECK(note_read(root, "groceries", buf, 0) == -1);

        // size cap, exact and one over, on new and existing notes
        memset(big, 'x', sizeof big);
        big[NOTE_MAX_BYTES + 1] = 0; CHECK(note_write(root, "big", big, 0) == -1 && !have("big.md"));
        big[NOTE_MAX_BYTES] = 0;     CHECK(note_write(root, "big", big, 0) == 0 && note_read(root, "big", buf, sizeof buf) == NOTE_MAX_BYTES);
        CHECK(note_write(root, "big", "y", 1) == -1 && note_read(root, "big", buf, sizeof buf) == NOTE_MAX_BYTES && !strcmp(buf, big));
        CHECK(note_write(root, "groceries", "", 0) == -1); CHECK(note_write(root, "...", "x", 0) == -1); CHECK(note_write("", "x", "x", 0) == -1);
        CHECK(count(root) == 4, "%d", count(root));
    }

    // FAT rename order: tmp->md (refused), md->bak, tmp->md, then bak->md to undo. Fail each in turn.
    for (unsigned mask = 0; mask < 16; mask++) {
        wipe(root);
        rename_setup(1, 0);
        CHECK(note_write(root, "a", "old", 0) == 0);
        rename_setup(1, mask);
        int r = note_write(root, "a", "new", 1);
        rename_setup(1, 0);
        int n = note_read(root, "a", buf, sizeof buf);  // recovers a stranded .bak
        CHECK(n > 0 && !strcmp(buf, r ? "old" : "old\nnew"), "mask %u r %d '%s'", mask, r, buf);
        CHECK(count(root) == 1, "mask %u leaves %d files", mask, count(root));
    }
    wipe(root);
    put_file("a.bak", "saved"); CHECK(note_write(root, "a", "more", 0) == 0 && note_read(root, "a", buf, sizeof buf) == 10 && !strcmp(buf, "saved\nmore"));
    put_file("a.bak", "stale"); CHECK(note_write(root, "a", "x", 1) == 0 && note_read(root, "a", buf, sizeof buf) == 12 && !have("a.bak"));

    // listing and searching
    wipe(root);
    put_file("pear.md", "Buy MILK today\nnothing\r\nmilk and tea\n"); put_file("apple.md", "tea\n"); put_file("fig.MD", "milk\x01");
    put_file(".hidden.md", "milk"); put_file("x.txt", "milk"); put_file("a b.md", "milk"); put_file(".md", "milk"); put_file("y.tmp", "milk");
    put_file("0123456789012345678901234567890123456789.md", "milk");
    char p[256];
    snprintf(p, sizeof p, "%s/dir.md", root); mkdir(p, 0777);
    CHECK(note_list(root, names, 64) == 3 && !strcmp(names[0], "apple") && !strcmp(names[1], "fig") && !strcmp(names[2], "pear"));
    memset(names, 7, sizeof names);
    CHECK(note_list(root, names, 2) == 2 && !strcmp(names[0], "apple") && !strcmp(names[1], "fig") && names[2][0] == 7);
    CHECK(note_list(root, names, 0) == 0);
    CHECK(note_search(root, "milk", buf, sizeof buf) == 3 && strstr(buf, "pear: Buy MILK today\n") && strstr(buf, "fig: milk \n"), "%s", buf);
    CHECK(note_search(root, "TEA milk", buf, sizeof buf) == 1 && !strcmp(buf, "pear: milk and tea\n"));
    CHECK(note_search(root, "zebra", buf, sizeof buf) == 0 && !*buf); CHECK(note_search(root, " ", buf, sizeof buf) == 0);
    CHECK(note_search(root, "milk", buf, 8) == 3 && strlen(buf) < 8); CHECK(note_search(root, "milk", NULL, 0) == 3);
    snprintf(p, sizeof p, "%s/pear.md", root);
    CHECK(note_list(p, names, 64) == -1 && note_search(p, "x", buf, sizeof buf) == -1, "root is a file");
    CHECK(note_write(p, "x", "x", 0) == -1);
    memset(big, 'r', 400); big[400] = 0;
    CHECK(note_write(big, "x", "x", 0) == -1 && note_read(big, "x", buf, sizeof buf) == -1);

    // descriptors: errors and successes alike must close everything
    int before = open_fds();
    for (int i = 0; i < 50; i++) {
        note_list(root, names, 64); note_search(root, "milk", buf, sizeof buf); note_write(root, "pear", "z", 1);
        rename_setup(1, 7); note_write(root, "pear", "z", 1); rename_setup(0, 0);
        note_read(root, "pear", buf, sizeof buf); note_read(root, "none", buf, sizeof buf); note_write(root, "dir", "z", 1);
    }
    CHECK(before == open_fds());
}

static void test_traversal(void) {
    static const char *const T[] = {"../outside", "..\\outside", "../../outside", "/etc/passwd", "sd:/boot", "....//....//outside", "a/../../outside",
        "..%2foutside", "\x2e\x2e/outside", "./../outside.md", "~/outside", "outside\n/../x", "con:", "../outside.md\x01"};
    char buf[64];
    wipe(root);
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        char msg[200];
        DeckCall c;
        CHECK(note_write(root, T[i], "evil", 0) == 0);
        note_read(root, T[i], buf, sizeof buf);
        snprintf(msg, sizeof msg, "save a note called \"%s\": evil", T[i]);
        if (deck_route_rules(msg, &c)) {
            CHECK(!strpbrk(c.note_name, "./\\:"), "%s", c.note_name);
            note_write(root, c.note_name, c.text, 0);
        }
    }
    FILE *f = fopen(outside, "rb");
    size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f) fclose(f);
    buf[n] = 0;
    CHECK(!strcmp(buf, "untouched")); CHECK(count(base) == 2, "%d entries beside the root", count(base));
    CHECK(note_read(root, "../outside", buf, sizeof buf) >= 0 && strcmp(buf, "untouched"));
}

static void test_timer(void) {
    DeckTimer t;
    timer_start(&t, 1000, 5, "tea");
    CHECK(t.active && !t.fired && !strcmp(t.label, "tea") && timer_left(&t, 1000) == 5 && timer_left(&t, 1001) == 5 && timer_left(&t, 2000) == 4);
    CHECK(timer_left(&t, 5999) == 1 && !timer_poll(&t, 5999) && timer_left(&t, 6000) == 0);
    CHECK(timer_poll(&t, 6000) == 1 && t.fired && !t.active); CHECK(!timer_poll(&t, 6001) && !timer_poll(&t, 99999) && timer_left(&t, 0) == 0);
    timer_start(&t, 0, 0, NULL); CHECK(!t.active && !timer_poll(&t, 1u << 30));
    timer_start(&t, 0, 1 << 30, "a label that is much longer than forty characters in total"); CHECK(timer_left(&t, 0) == 86400 && strlen(t.label) == 39);
    timer_start(&t, 5000000000ULL, 86400, NULL); CHECK(timer_left(&t, 5000000000ULL) == 86400 && !*t.label);
}

// ---------------------------------------------------------------- fuzz
static uint32_t rng = 2463534242u;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

static void check_safe_call(const DeckCall *c, int r) {
    CHECK(memchr(c->text, 0, sizeof c->text) && memchr(c->note_name, 0, sizeof c->note_name));
    CHECK(strspn(c->note_name, "abcdefghijklmnopqrstuvwxyz0123456789_-") == strlen(c->note_name));
    CHECK(r ? c->tool > DECK_NONE && c->tool < DECK_TOOL_COUNT : c->tool == DECK_NONE);
    if (c->tool == DECK_TIMER) CHECK(c->seconds >= 1 && c->seconds <= 86400);
    if (c->tool == DECK_NOTES && (c->note_action == NOTE_WRITE || c->note_action == NOTE_APPEND)) CHECK(c->text[0]);
    if (c->tool == DECK_MATH) {
        double v;
        char err[48];
        int e = math_eval(c->text, &v, err, sizeof err);
        CHECK(!e || strcmp(err, "I can't read that calculation"), "routed '%s'", c->text);
    }
}

static void fuzz(int rounds) {
    static const char *const W[] = {"save", "a", "note", "notes", "called", ":", "to", "my", "timer", "for", "5", "minutes", "and", "half", "an", "hour",
        "1e308", "*", "^", "-", "(", ")", "%", "of", "percent", "sqrt", "/", "0", "set", "what is", "times", "hundred", "twenty", "-", "add", "in", "the",
        "read", "search", "\"", "\"name\"", "\"math_eval\"", "\"sd_notes\"", "{", ".5", ",", "../", "'", "write down", "that", "remind me", "x", "!", "wii", "how hot is"};
    char s[260], name[40], err[24], o[40];
    DeckCall c;
    double v;
    int routed = 0, solved = 0;
    for (int i = 0; i < rounds; i++) {
        size_t n = 0;
        if (i & 1) {
            for (int k = rnd() % 14; k >= 0 && n < 200; k--)
                n += (size_t)snprintf(s + n, sizeof s - n, "%s%s", W[rnd() % (sizeof W / sizeof *W)], rnd() % 5 ? " " : "");
            if (n && rnd() % 4 == 0) s[rnd() % n] = (char)(rnd() % 255 + 1);
        } else {
            int ascii = rnd() & 1;
            for (size_t len = rnd() % 120; n < len; n++) s[n] = (char)(ascii ? 32 + rnd() % 95 : rnd() % 255 + 1);
        }
        s[n] = 0;
        char *h = malloc(n + 1);  // exact-size heap copy, so AddressSanitizer sees any overread
        if (!h) exit(1);
        memcpy(h, s, n + 1);
        int r = deck_route_rules(h, &c);
        routed += r;
        check_safe_call(&c, r);
        r = deck_call_from_name(deck_tool_name((DeckTool)(rnd() % 7)), h, DECK_SRC_NEEDLE3, 0.9f, &c);
        check_safe_call(&c, r);
        r = math_eval(h, &v, err, sizeof err);
        solved += !r;
        uint64_t bits;
        memcpy(&bits, &v, 8);
        CHECK((bits >> 52 & 0x7ff) != 0x7ff, "'%s' gives inf or nan", h);
        math_format(v, o, sizeof o);
        if (!note_sanitize(h, o, 2 + rnd() % 39))
            CHECK(*o && strlen(o) <= 32 && strspn(o, "abcdefghijklmnopqrstuvwxyz0123456789_-") == strlen(o));
        if (deck_first_call_name(h, name, sizeof name)) CHECK(strstr(h, name) != NULL);
        free(h);
    }
    CHECK(routed > 50 && solved > 50, "fuzzer reaches too little: %d %d", routed, solved);
    printf("fuzz: %d rounds, %d routed, %d solved\n", rounds, routed, solved);
}

int main(void) {
    snprintf(base, sizeof base, "/tmp/deck_tools_XXXXXX");
    if (!mkdtemp(base)) { perror("mkdtemp"); return 1; }
    snprintf(root, sizeof root, "%s/notes", base);
    snprintf(outside, sizeof outside, "%s/outside.md", base);
    FILE *f = fopen(outside, "wb");
    if (!f) { perror(outside); return 1; }
    fputs("untouched", f);
    fclose(f);

    test_route();
    test_names();
    test_math();
    test_sanitize();
    test_notes();
    test_traversal();
    test_timer();
    fuzz(300000);

    wipe(base);
    rmdir(base);
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
