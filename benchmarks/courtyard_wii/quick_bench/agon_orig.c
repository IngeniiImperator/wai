#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "points.h"
#ifdef GEKKO
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#else
#include <time.h>
#endif
#define COUNT (sizeof pts / sizeof pts[0])
static unsigned char cells[160 * 120];
static unsigned hist[10002];
// Camera path repeats every 3600 frames. Coordinates are in decimetres.
static uint32_t replay(unsigned frame, int width) {
    int height = width * 3 / 4;
    int t = frame % 600;
    int left = -4400 + (t < 300 ? t : 600 - t) * 20,
        top = -5500 + (int)((frame / 600) % 6) * 500;
    memset(cells, 0, width * height);
    for (unsigned i = 0; i < COUNT; i++) {
        int x = pts[i][0] - left, y = pts[i][1] - top;
        if (x >= 0 && y >= 0 && x < 3200 && y < 2400)
            cells[(y * height / 2400) * width + x * width / 3200] = 1;
    }
    uint32_t h = 2166136261u;
    for (int i = 0; i < width * height; i++)
        h = (h ^ cells[i]) * 16777619u;
    return h;
}
static double quant(unsigned n, int p) {
    unsigned total = 0;
    for (int i = 0; i <= 10001; i++) {
        total += hist[i];
        if (total * 100 >= n * (unsigned)p)
            return i / 10.;
    }
    return 0;
}
#ifdef GEKKO
static GXRModeObj *mode;
static uint32_t *fb[2];
static void draw(int index, int w) {
    int sx = (mode->fbWidth / w) & ~1, sy = mode->xfbHeight / (w * 3 / 4);
    uint32_t *out = fb[index];
    for (int y = 0; y < w * 3 / 4; y++)
        for (int x = 0; x < w; x++) {
            if (!cells[y * w + x])
                continue;
            for (int j = 0; j < sy; j++)
                for (int k = 0; k < sx - 1; k += 2) {
                    int row = y * sy + j, col = x * sx + k;
                    if (j == sy / 2 || k == 0)
                        out[(row * ((mode->fbWidth + 15) & ~15) +
                             col) /
                            2] = 0xeb80eb80;
                }
        }
}
static uint64_t micros(void) { return ticks_to_microsecs(gettime()); }
#else
static uint64_t micros(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
#endif
int main(void) {
#ifdef GEKKO
    VIDEO_Init();
    WPAD_Init();
    mode = VIDEO_GetPreferredMode(NULL);
    VIDEO_Configure(mode);
    for (int i = 0; i < 2; i++) {
        void *buf = SYS_AllocateFramebuffer(mode);
        if (!buf)
            return 1;
        fb[i] = MEM_K0_TO_K1(buf);
        VIDEO_ClearFrameBuffer(mode, fb[i], COLOR_BLACK);
    }
    VIDEO_SetNextFramebuffer(fb[0]);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
#endif
    char report[2][220] = {{0}};

#ifdef GEKKO
    int front = 0;
#endif
    for (int pass = 0; pass < 2; pass++) {
        int width = pass ? 160 : 80;
        unsigned n = 0, slow = 0;
        uint32_t checksum = 0;
        memset(hist, 0, sizeof hist);
        uint64_t start = micros(), prev = start, max = 0, now;
        do {
            uint32_t h = replay(n, width);
            if (n < 3600)
                checksum = checksum * 31u + h;
#ifdef GEKKO
            int next = 1 - front;
            front = next;
            VIDEO_ClearFrameBuffer(mode, fb[next], COLOR_BLACK);
            draw(next, width);
            VIDEO_SetNextFramebuffer(fb[next]);
            VIDEO_Flush();
            VIDEO_WaitVSync();
            {
                WPAD_ScanPads();
                if (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME)
                    return 0;
            }
#endif
            now = micros();
            uint64_t dt = now - prev;
            prev = now;
            if (dt > max)
                max = dt;
            if (dt > 33300)
                slow++;
            hist[dt > 1000000 ? 10001 : (dt + 99) / 100]++;
            n++;
#ifdef GEKKO
        } while (now - start < 600000000ULL);
#else
        } while (n < 3600);
#endif
        snprintf(report[pass], sizeof report[pass],
                 "%d x %d frames %u  fps %.2f  first3600 %08x\np50 %.1f p95 "
                 "%.1f p99 %.1f max %.3f ms  slow %u\n%s\n",
                 width, width * 3 / 4, n, n * 1e6 / (now - start), checksum,
                 quant(n, 50), quant(n, 95), quant(n, 99), max / 1000., slow,
#ifdef GEKKO
                 (n >= 3600 && n * 1000000ULL >= 30ULL * (now - start) &&
                  slow * 20 <= n)
                     ? "timing PASS - verify checksum"
                     : "timing FAIL"
#else
                 "host CPU only"
#endif
        );
    }
#ifdef GEKKO
    VIDEO_SetNextFramebuffer(fb[0]);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    console_init(fb[0], 20, 30, mode->fbWidth - 40, mode->xfbHeight - 60,
                 ((mode->fbWidth + 15) & ~15) * 2);
    printf("\033[2JAGON Wii  |  HOME exits\n");
#else
    printf("HOST projection only, no display or pacing\n");
#endif
    printf("rows %u  snapshot %.16s\n%s%s", (unsigned)COUNT, SOURCE_HASH,
           report[0], report[1]);
#ifdef GEKKO
    for (;;) {
        VIDEO_WaitVSync();
        WPAD_ScanPads();
        if (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME)
            break;
    }
#endif
    return 0;
}
