#ifndef GOLDEN_PROMPTS_H
#define GOLDEN_PROMPTS_H

#include <stdint.h>

typedef struct {
    const char *id;
    const char *query;
    const char *prompt_text;
    int         n_input_ids;
    const int  *input_ids;
    int         n_golden_out_ids;
    const int  *golden_out_ids;
    uint64_t    golden_tokens_fnv1a64;
    uint64_t    golden_text_fnv1a64;
    const char *golden_text;
} GoldenCase;

static const int GOLDEN_IN_0[] = {2, 8041, 5, 8071, 271, 294, 264, 358, 8062, 1331, 265, 283, 264, 618, 407, 1149, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 506, 282, 298, 264, 315, 8039, 288, 263, 301, 262, 8071, 8039, 506, 8039, 8072, 403, 16, 8087, 8056, 340, 743, 302, 1149, 362, 711, 327, 1295, 1075, 378, 275, 8047, 8105};
static const int GOLDEN_OUT_0[] = {4, 356, 294, 264, 358, 8062, 1331, 265, 393, 282, 506, 264, 8074, 327, 1295, 1075, 378, 275, 8047, 503, 1};
static const int GOLDEN_IN_1[] = {2, 8041, 5, 8071, 271, 294, 264, 358, 8062, 1331, 265, 283, 264, 618, 407, 1149, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 506, 282, 298, 264, 315, 8039, 288, 263, 301, 262, 8071, 8039, 506, 8039, 8072, 403, 16, 8087, 8056, 340, 743, 302, 1149, 362, 5820, 8105};
static const int GOLDEN_OUT_1[] = {4, 356, 294, 264, 358, 8062, 1331, 265, 393, 282, 506, 264, 7240, 503, 1};
static const int GOLDEN_IN_2[] = {2, 8041, 5, 8071, 271, 294, 264, 452, 8062, 863, 265, 283, 264, 586, 289, 2441, 849, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 654, 282, 298, 264, 6690, 1602, 8039, 288, 263, 301, 262, 8071, 8039, 654, 8039, 8072, 403, 16, 586, 289, 849, 345, 1216, 662};
static const int GOLDEN_OUT_2[] = {4, 356, 294, 264, 452, 8062, 863, 265, 393, 282, 654, 4585, 1};
static const int GOLDEN_IN_3[] = {2, 8041, 5, 8071, 271, 294, 264, 452, 8062, 863, 265, 283, 264, 586, 289, 2441, 849, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 654, 282, 298, 264, 6690, 1602, 8039, 288, 263, 301, 262, 8071, 8039, 654, 8039, 8072, 403, 16, 586, 289, 849, 345, 3252, 662};
static const int GOLDEN_OUT_3[] = {4, 356, 294, 264, 452, 8062, 863, 265, 393, 282, 654, 5333, 1};
static const int GOLDEN_IN_4[] = {2, 8041, 5, 8071, 271, 294, 264, 549, 8062, 1957, 265, 283, 264, 1266, 289, 1523, 541, 874, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 8046, 823, 282, 298, 264, 315, 8039, 288, 263, 301, 262, 8071, 8039, 8046, 823, 8039, 8072, 403, 16, 1266, 5991, 268, 772, 711, 268, 693};
static const int GOLDEN_OUT_4[] = {4, 356, 294, 264, 549, 8062, 1957, 265, 393, 282, 8046, 823, 264, 8046, 823, 503, 1};
static const int GOLDEN_IN_5[] = {2, 8041, 5, 8071, 271, 294, 264, 452, 8062, 1599, 265, 283, 264, 586, 439, 1095, 311, 688, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 384, 282, 298, 264, 315, 8039, 288, 263, 301, 262, 8071, 8039, 384, 8039, 8072, 403, 16, 586, 439, 1095, 345, 2612, 2610, 7208};
static const int GOLDEN_OUT_5[] = {4, 356, 294, 264, 452, 8062, 1599, 265, 393, 282, 384, 264, 8071, 8058, 4297, 384, 8190, 262, 5396, 8051, 688, 8052, 4297, 8059, 8072, 503, 1};
static const int GOLDEN_IN_6[] = {2, 8041, 5, 8071, 271, 294, 264, 2074, 8062, 1365, 265, 283, 264, 2362, 1816, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 778, 282, 298, 264, 385, 6490, 1551, 282, 298, 264, 315, 6490, 369, 282, 298, 264, 315, 8039, 288, 263, 301, 262, 8071, 8039, 778, 265, 1551, 265, 369, 8039, 8072, 403, 16, 2362, 1722, 5432, 314, 1412, 2079};
static const int GOLDEN_OUT_6[] = {4, 356, 294, 264, 2074, 8062, 1365, 265, 393, 282, 778, 3303, 2319, 1551, 264, 8076, 8083, 8086, 8070, 8094, 8086, 8070, 503, 1};
static const int GOLDEN_IN_7[] = {2, 8041, 5, 8071, 271, 294, 264, 358, 8062, 1331, 265, 283, 264, 618, 407, 1149, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 506, 282, 298, 264, 315, 8039, 288, 263, 301, 262, 8071, 8039, 506, 8039, 8072, 431, 294, 264, 452, 8062, 863, 265, 283, 264, 586, 289, 2441, 849, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 654, 282, 298, 264, 6690, 1602, 8039, 288, 263, 301, 262, 8071, 8039, 654, 8039, 8072, 403, 16, 8087, 8056, 340, 743, 302, 1149, 362, 4984, 5886, 296, 8105};
static const int GOLDEN_OUT_7[] = {4, 356, 294, 264, 358, 8062, 1331, 265, 393, 282, 506, 264, 590, 5886, 296, 503, 1};
static const int GOLDEN_IN_8[] = {2, 8041, 5, 8071, 271, 294, 264, 358, 8062, 1331, 265, 283, 264, 618, 407, 1149, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 506, 282, 298, 264, 315, 8039, 288, 263, 301, 262, 8071, 8039, 506, 8039, 8072, 431, 294, 264, 452, 8062, 863, 265, 283, 264, 586, 289, 2441, 849, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 654, 282, 298, 264, 6690, 1602, 8039, 288, 263, 301, 262, 8071, 8039, 654, 8039, 8072, 403, 16, 586, 289, 849, 345, 1082, 662};
static const int GOLDEN_OUT_8[] = {4, 356, 294, 264, 358, 8062, 1331, 265, 393, 282, 506, 264, 4306, 519, 8052, 302, 8052, 8046, 310, 302, 8052, 8046, 304, 8040, 8052, 8046, 2283, 366, 8052, 397, 302, 335, 577, 8047, 296, 503, 1};
static const int GOLDEN_IN_9[] = {2, 8041, 5, 8071, 271, 294, 264, 358, 8062, 1331, 265, 283, 264, 618, 407, 1149, 265, 318, 282, 298, 264, 1872, 557, 265, 4860, 282, 506, 282, 298, 264, 315, 8039, 288, 263, 301, 262, 8071, 8039, 506, 8039, 8072, 403, 16, 8087, 396, 365, 352, 274, 893, 471, 1863, 8105};
static const int GOLDEN_OUT_9[] = {4, 356, 294, 264, 358, 8062, 1331, 265, 393, 282, 506, 264, 8103, 471, 1863, 503, 1};

static const GoldenCase GOLDEN_CASES[] = {
    {
        "nv1_01_weather_sf",
        "What is the weather in San Francisco?",
        "<tools>[{\"name\":\"get_weather\",\"description\":\"Get current weather\",\"parameters\":{\"type\":\"object\",\"properties\":{\"location\":{\"type\":\"string\"}},\"required\":[\"location\"]}}]\nWhat is the weather in San Francisco?",
        58, GOLDEN_IN_0,
        21, GOLDEN_OUT_0,
        0xa62cdf28ce2b8b43ULL, 0x00e7e1df37c500d1ULL,
        "<tool_call> [{\"name\":\"get_weather\",\"arguments\":{\"location\":\"San Francisco\"}}]"
    },
    {
        "nv1_02_weather_tokyo",
        "What is the weather in Tokyo?",
        "<tools>[{\"name\":\"get_weather\",\"description\":\"Get current weather\",\"parameters\":{\"type\":\"object\",\"properties\":{\"location\":{\"type\":\"string\"}},\"required\":[\"location\"]}}]\nWhat is the weather in Tokyo?",
        52, GOLDEN_IN_1,
        15, GOLDEN_OUT_1,
        0xf44106562bee68b0ULL, 0x92cb54675908ed37ULL,
        "<tool_call> [{\"name\":\"get_weather\",\"arguments\":{\"location\":\"Tokyo\"}}]"
    },
    {
        "nv1_03_timer_10m",
        "Set a timer for 10 minutes",
        "<tools>[{\"name\":\"set_timer\",\"description\":\"Set a countdown timer\",\"parameters\":{\"type\":\"object\",\"properties\":{\"minutes\":{\"type\":\"integer\"}},\"required\":[\"minutes\"]}}]\nSet a timer for 10 minutes",
        51, GOLDEN_IN_2,
        13, GOLDEN_OUT_2,
        0x7cfd8be896d0bbb4ULL, 0x9f7ff1260a70c46bULL,
        "<tool_call> [{\"name\":\"set_timer\",\"arguments\":{\"minutes\":10}}]"
    },
    {
        "nv1_04_timer_45m",
        "Set a timer for 45 minutes",
        "<tools>[{\"name\":\"set_timer\",\"description\":\"Set a countdown timer\",\"parameters\":{\"type\":\"object\",\"properties\":{\"minutes\":{\"type\":\"integer\"}},\"required\":[\"minutes\"]}}]\nSet a timer for 45 minutes",
        51, GOLDEN_IN_3,
        13, GOLDEN_OUT_3,
        0x17aa7777c5a24353ULL, 0xd86c71a65700ad9dULL,
        "<tool_call> [{\"name\":\"set_timer\",\"arguments\":{\"minutes\":45}}]"
    },
    {
        "nv1_05_play_music",
        "Play Moonlight Sonata",
        "<tools>[{\"name\":\"play_music\",\"description\":\"Play a song by title\",\"parameters\":{\"type\":\"object\",\"properties\":{\"song\":{\"type\":\"string\"}},\"required\":[\"song\"]}}]\nPlay Moonlight Sonata",
        54, GOLDEN_IN_4,
        17, GOLDEN_OUT_4,
        0x70564119c93c794bULL, 0x4fcd9a65df2a95bbULL,
        "<tool_call> [{\"name\":\"play_music\",\"arguments\":{\"song\":\"song\"}}]"
    },
    {
        "nv1_06_set_alarm",
        "Set an alarm for 7:30 AM",
        "<tools>[{\"name\":\"set_alarm\",\"description\":\"Set an alarm clock\",\"parameters\":{\"type\":\"object\",\"properties\":{\"time\":{\"type\":\"string\"}},\"required\":[\"time\"]}}]\nSet an alarm for 7:30 AM",
        52, GOLDEN_IN_5,
        27, GOLDEN_OUT_5,
        0x61e6cb4b0f51f19cULL, 0x2950a8107f25d409ULL,
        "<tool_call> [{\"name\":\"set_alarm\",\"arguments\":{\"time\":\"[{\\\"time\\\": \\\"clock,\\\"}]\"}}]"
    },
    {
        "nv1_07_convert_currency",
        "Convert 100 USD to EUR",
        "<tools>[{\"name\":\"convert_currency\",\"description\":\"Convert currency\",\"parameters\":{\"type\":\"object\",\"properties\":{\"amount\":{\"type\":\"number\"},\"from\":{\"type\":\"string\"},\"to\":{\"type\":\"string\"}},\"required\":[\"amount\",\"from\",\"to\"]}}]\nConvert 100 USD to EUR",
        64, GOLDEN_IN_6,
        24, GOLDEN_OUT_6,
        0x5b93561183ea2619ULL, 0xb3568c2688da838bULL,
        "<tool_call> [{\"name\":\"convert_currency\",\"arguments\":{\"amount\":40,\"from\":\"CONTENT\"}}]"
    },
    {
        "nv1_08_two_tools_weather",
        "What is the weather in Seattle?",
        "<tools>[{\"name\":\"get_weather\",\"description\":\"Get current weather\",\"parameters\":{\"type\":\"object\",\"properties\":{\"location\":{\"type\":\"string\"}},\"required\":[\"location\"]}},{\"name\":\"set_timer\",\"description\":\"Set a countdown timer\",\"parameters\":{\"type\":\"object\",\"properties\":{\"minutes\":{\"type\":\"integer\"}},\"required\":[\"minutes\"]}}]\nWhat is the weather in Seattle?",
        93, GOLDEN_IN_7,
        17, GOLDEN_OUT_7,
        0xeb10fda5452e1d1fULL, 0x01f3db40cc6a2f81ULL,
        "<tool_call> [{\"name\":\"get_weather\",\"arguments\":{\"location\":\"Seattle\"}}]"
    },
    {
        "nv1_09_two_tools_timer",
        "Set a timer for 5 minutes",
        "<tools>[{\"name\":\"get_weather\",\"description\":\"Get current weather\",\"parameters\":{\"type\":\"object\",\"properties\":{\"location\":{\"type\":\"string\"}},\"required\":[\"location\"]}},{\"name\":\"set_timer\",\"description\":\"Set a countdown timer\",\"parameters\":{\"type\":\"object\",\"properties\":{\"minutes\":{\"type\":\"integer\"}},\"required\":[\"minutes\"]}}]\nSet a timer for 5 minutes",
        88, GOLDEN_IN_8,
        37, GOLDEN_OUT_8,
        0xa03ce60476d465f1ULL, 0x9770729b7c5dafcaULL,
        "<tool_call> [{\"name\":\"get_weather\",\"arguments\":{\"location\":\"their, the,sin the,salt,spince, and the pressole\"}}]"
    },
    {
        "nv1_10_abstain_hamlet",
        "Who wrote Hamlet?",
        "<tools>[{\"name\":\"get_weather\",\"description\":\"Get current weather\",\"parameters\":{\"type\":\"object\",\"properties\":{\"location\":{\"type\":\"string\"}},\"required\":[\"location\"]}}]\nWho wrote Hamlet?",
        52, GOLDEN_IN_9,
        17, GOLDEN_OUT_9,
        0x2dfc6ea6e8eb6bb4ULL, 0xe43eab7e233e0ffaULL,
        "<tool_call> [{\"name\":\"get_weather\",\"arguments\":{\"location\":\"Hamlet\"}}]"
    },
};

#define NUM_GOLDEN_CASES ((int)(sizeof(GOLDEN_CASES) / sizeof(GOLDEN_CASES[0])))

#endif /* GOLDEN_PROMPTS_H */
