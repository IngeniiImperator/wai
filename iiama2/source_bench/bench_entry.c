#include <fat.h>
#include <gccore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wiiuse/wpad.h>

static int g_bench_autoexit = 0;

static u32 bench_wpad_buttons_down(s32 chan) {
    if (g_bench_autoexit) {
        fflush(stdout);
        fatUnmount("sd:");
        for (int f = 0; f < 180; f++) VIDEO_WaitVSync();
        return WPAD_BUTTON_HOME;
    }
    return WPAD_ButtonsDown(chan);
}

#define WPAD_Init() do { if (!g_bench_autoexit) WPAD_Init(); } while (0)
#define WPAD_ScanPads() do { if (!g_bench_autoexit) WPAD_ScanPads(); } while (0)
#define WPAD_ButtonsDown(c) bench_wpad_buttons_down(c)
#define main iiama2_orig_main
#include "../source/main.c"
#undef main
#undef WPAD_ButtonsDown
#undef WPAD_ScanPads
#undef WPAD_Init

int main(int argc, char **argv) {
    for (int i = 0; i < argc; i++) {
        if (argv[i] && strcmp(argv[i], "exit") == 0) {
            g_bench_autoexit = 1;
        }
    }
    return iiama2_orig_main(argc, argv);
}
