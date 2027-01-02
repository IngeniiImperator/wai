#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef GEKKO
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#else
#include <time.h>
#endif
// Original fixed-point wave workload. No external data or ROM required.
enum { W = 120, H = 60 };
static int16_t height[H][W], velocity[H][W];
static uint8_t pixels[H][W];
static unsigned hist[10002];
static int bound(int v, int limit) {
    return v > limit ? limit : v < -limit ? -limit : v;
}
static void step(unsigned frame) {
    if (frame % 8 == 0) {
        unsigned i = frame / 8;
        height[3 + (i * 37) % 54][3 + (i * 53) % 114] = -1600;
    }
    // Complete the velocity pass before changing any height.
    for (int y = 1; y < H - 1; y++)
        for (int x = 1; x < W - 1; x++) {
            int lap = height[y - 1][x] + height[y + 1][x] + height[y][x - 1] +
                      height[y][x + 1] - 4 * height[y][x];
            velocity[y][x] = bound(velocity[y][x] * 31 / 32 + lap / 4, 8192);
        }
    for (int y = 1; y < H - 1; y++)
        for (int x = 1; x < W - 1; x++)
            height[y][x] = bound(height[y][x] + velocity[y][x], 8192);
}
static uint32_t replay(unsigned frame, int active) {
    if (active)
        step(frame);
    uint32_t h = 2166136261u;
    for (int y = 1; y < H - 1; y++)
        for (int x = 1; x < W - 1; x++) {
            int dx = height[y][x + 1] - height[y][x - 1];
            int dy = height[y + 1][x] - height[y - 1][x];
            int tile = ((x + 32 + bound(dx / 32, 30)) / 6 ^
                        (y + 32 + bound(dy / 32, 30)) / 6) &
                       1;
            pixels[y][x] = 100 + tile * 48 + bound((dx - dy) / 10, 80);
            h = (h ^ (uint16_t)height[y][x]) * 16777619u;
            h = (h ^ (uint16_t)velocity[y][x]) * 16777619u;
            h = (h ^ pixels[y][x]) * 16777619u;
        }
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
static void draw(int index) {
    int stride = ((mode->fbWidth + 15) & ~15) / 2;
    int cols = mode->fbWidth / (2 * W), rows = mode->xfbHeight / H;
    int x0 = (mode->fbWidth / 2 - cols * W) / 2,
        y0 = (mode->xfbHeight - rows * H) / 2;
    for (int y = 0; y < H; y++)
        for (int r = 0; r < rows; r++) {
            uint32_t *dst = fb[index] + (y0 + y * rows + r) * stride + x0;
            for (int x = 0; x < W; x++) {
                uint32_t luma = pixels[y][x];
                uint32_t pair = (luma << 24) | (luma << 8) | 0x00a80060u;
                for (int c = 0; c < cols; c++)
                    *dst++ = pair;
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
        memset(height, 0, sizeof height);
        memset(velocity, 0, sizeof velocity);
        uint64_t solve_us = 0;
        unsigned n = 0, slow = 0;
        uint32_t checksum = 0;
        memset(hist, 0, sizeof hist);
        uint64_t start = micros(), prev = start, max = 0, now;
        do {
            uint64_t begin = micros();
            uint32_t h = replay(n, pass);
            solve_us += micros() - begin;
            if (n < 3600)
                checksum = checksum * 31u + h;
#ifdef GEKKO
            int next = 1 - front;
            front = next;
            VIDEO_ClearFrameBuffer(mode, fb[next], COLOR_BLACK);
            draw(next);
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
        snprintf(
            report[pass], sizeof report[pass],
            "%s CPU %.1f us frames %u  fps %.2f  first3600 %08x\np50 %.1f p95 "
            "%.1f p99 %.1f max %.3f ms  slow %u\n%s\n",
            pass ? "waves" : "flat", (double)solve_us / n, n,
            n * 1e6 / (now - start), checksum, quant(n, 50), quant(n, 95),
            quant(n, 99), max / 1000., slow,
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
    printf("\033[2JWater Wii  |  HOME exits\n");
#else
    printf("HOST CPU only, no display or pacing\n");
#endif
    printf("120 x 60 | first 3600 checksums\n%s%s", report[0], report[1]);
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
