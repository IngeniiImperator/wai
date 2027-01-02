// Local 5-minute harness combining PR #8 and PR #9 workloads with split timing.
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "points.h"
#ifdef GEKKO
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include <network.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#ifdef RUNSTAMP
#include "stamp.h"
#endif
#else
#include <time.h>
#endif

#ifndef CASE_SECONDS
#define CASE_SECONDS 75
#endif
#define MAXF 12000
#define COUNT (sizeof pts / sizeof pts[0])
static unsigned char cells[160 * 120];

static void agon_project(unsigned frame, int width) {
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
}
static uint32_t agon_hash(int width) {
    int height = width * 3 / 4;
    uint32_t h = 2166136261u;
    for (int i = 0; i < width * height; i++)
        h = (h ^ cells[i]) * 16777619u;
    return h;
}

enum { W = 120, H = 60 };
static int16_t height[H][W], velocity[H][W];
static uint8_t pixels[H][W];
static int bound(int v, int limit) {
    return v > limit ? limit : v < -limit ? -limit : v;
}
static void step(unsigned frame) {
    if (frame % 8 == 0) {
        unsigned i = frame / 8;
        height[3 + (i * 37) % 54][3 + (i * 53) % 114] = -1600;
    }
    for (int y = 1; y < H - 1; y++)
        for (int x = 1; x < W - 1; x++) {
            int lap = height[y - 1][x] + height[y][x + 1] + height[y][x - 1] +
                      height[y + 1][x] - height[y][x] * 4;
            velocity[y][x] = bound(velocity[y][x] * 31 / 32 + lap / 4, 8192);
        }
    for (int y = 1; y < H - 1; y++)
        for (int x = 1; x < W - 1; x++)
            height[y][x] = bound(height[y][x] + velocity[y][x], 8192);
}
static void water_work(unsigned frame, int active) {
    if (active)
        step(frame);
    for (int y = 1; y < H - 1; y++)
        for (int x = 1; x < W - 1; x++) {
            int dx = height[y][x + 1] - height[y][x - 1];
            int dy = height[y + 1][x] - height[y - 1][x];
            int tile = ((x + 32 + bound(dx / 32, 30)) / 6 ^
                        (y + 32 + bound(dy / 32, 30)) / 6) & 1;
            pixels[y][x] = 100 + tile * 48 + bound((dx - dy) / 10, 80);
        }
}
static uint32_t water_hash(void) {
    uint32_t h = 2166136261u;
    for (int y = 1; y < H - 1; y++)
        for (int x = 1; x < W - 1; x++) {
            h = (h ^ (uint16_t)height[y][x]) * 16777619u;
            h = (h ^ (uint16_t)velocity[y][x]) * 16777619u;
            h = (h ^ pixels[y][x]) * 16777619u;
        }
    return h;
}

static int fbw = 640, fbh = 480;
static uint32_t *fb[2];
static void agon_draw(int index, int w) {
    int sx = (fbw / w) & ~1, sy = fbh / (w * 3 / 4);
    uint32_t *out = fb[index];
    for (int y = 0; y < w * 3 / 4; y++)
        for (int x = 0; x < w; x++) {
            if (!cells[y * w + x])
                continue;
            for (int j = 0; j < sy; j++)
                for (int k = 0; k < sx - 1; k += 2) {
                    int row = y * sy + j, col = x * sx + k;
                    if (j == sy / 2 || k == 0)
                        out[(row * ((fbw + 15) & ~15) + col) / 2] = 0xeb80eb80;
                }
        }
}
static void water_draw(int index) {
    int stride = ((fbw + 15) & ~15) / 2;
    int cols = fbw / (2 * W), rows = fbh / H;
    int x0 = (fbw / 2 - cols * W) / 2, y0 = (fbh - rows * H) / 2;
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

#ifdef GEKKO
static GXRModeObj *mode;
static uint64_t micros(void) { return ticks_to_microsecs(gettime()); }
static void clear(int i) { VIDEO_ClearFrameBuffer(mode, fb[i], COLOR_BLACK); }
static void present(int i) {
    VIDEO_SetNextFramebuffer(fb[i]);
    VIDEO_Flush();
    VIDEO_WaitVSync();
}
static int home(void) {
    WPAD_ScanPads();
    return (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) != 0;
}
#else
static uint64_t micros(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
static void clear(int i) { memset(fb[i], 0, fbw * fbh * 2); }
static void present(int i) { (void)i; }
static int home(void) { return 0; }
#endif

enum { S_WORK, S_HASH, S_CLEAR, S_DRAW, S_CPU, S_FRAME, S_N };
static const char *sname[S_N] = {"work", "hash", "clear", "draw", "cpu", "frame"};
static uint32_t samp[S_N][MAXF];
static int cmp(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}
static uint32_t pct(uint32_t *v, unsigned n, int p) {
    unsigned i = (n * p + 99) / 100;
    return v[i ? i - 1 : 0];
}

static char out[6000];
static int olen;
#define OUT(...) (olen += snprintf(out + olen, sizeof out - olen, __VA_ARGS__))

#ifdef GEKKO
static void serve(void) {
    s32 r;
    int tries = 0;
    while ((r = net_init()) == -EAGAIN && tries++ < 200) usleep(100000);
    for (int t = 0; r >= 0 && t < 300 && !net_gethostip(); t++) usleep(100000);
    if (r < 0 || !net_gethostip()) { printf("network unavailable (%d)\n", (int)r); goto wait; }
    {
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof sa);
        sa.sin_family = AF_INET;
        sa.sin_port = htons(4311);
        sa.sin_addr.s_addr = INADDR_ANY;
        s32 ls = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
        if (ls < 0 || net_bind(ls, (struct sockaddr *)&sa, sizeof sa) < 0 || net_listen(ls, 2) < 0) {
            printf("listen failed\n");
            goto wait;
        }
        net_fcntl(ls, F_SETFL, 4);
        printf("results ready on port 4311\n");
        uint64_t t0 = micros();
        while (micros() - t0 < 600000000ULL) {
            VIDEO_WaitVSync();
            if (home()) break;
            struct sockaddr_in peer;
            socklen_t pl = sizeof peer;
            s32 c = net_accept(ls, (struct sockaddr *)&peer, &pl);
            if (c < 0) continue;
            net_fcntl(c, F_SETFL, 4);
            int off = 0, quit = 0;
            uint64_t t1 = micros();
            while (micros() - t1 < 10000000ULL) {
                if (off < olen) {
                    int n = olen - off > 1024 ? 1024 : olen - off;
                    s32 w = net_write(c, out + off, n);
                    if (w > 0) off += w;
                } else {
                    char b;
                    s32 g = net_read(c, &b, 1);
                    if (g == 1) { quit = b == 'Q'; break; }
                    if (g == 0) break;
                }
                usleep(5000);
            }
            net_close(c);
            if (quit) break;
        }
        net_close(ls);
        return;
    }
wait:
    for (uint64_t t0 = micros(); micros() - t0 < 600000000ULL;) {
        VIDEO_WaitVSync();
        if (home()) break;
    }
}
#endif

#ifdef RUNSTAMP
int main(int argc, char **argv) {
    stamp_init(argc, argv, "quick-bench");
#else
int main(void) {
#endif
    static const char *names[4] = {"agon80", "agon160", "flat", "waves"};
    static char screen[4][160];
    unsigned tv = 0;
#ifdef GEKKO
    VIDEO_Init();
    WPAD_Init();
    mode = VIDEO_GetPreferredMode(NULL);
    VIDEO_Configure(mode);
    fbw = mode->fbWidth;
    fbh = mode->xfbHeight;
    tv = mode->viTVMode;
    for (int i = 0; i < 2; i++) {
        void *buf = SYS_AllocateFramebuffer(mode);
        if (!buf) return 1;
        fb[i] = MEM_K0_TO_K1(buf);
        clear(i);
    }
    VIDEO_SetNextFramebuffer(fb[0]);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
#else
    fb[0] = malloc(fbw * fbh * 2);
    fb[1] = malloc(fbw * fbh * 2);
#endif
#ifdef RUNSTAMP
    OUT("run=%s build=%s\n", stamp_run_id(), stamp_build());
#endif
    OUT("quick_bench tv=%u fb=%dx%d case_s=%d snapshot=%.16s\n", tv, fbw, fbh, CASE_SECONDS, SOURCE_HASH);
    int front = 0;
    for (int k = 0; k < 4; k++) {
        int width = k ? 160 : 80;
        unsigned n = 0, slow = 0, r1 = 0, r2 = 0, r3 = 0;
        uint32_t checksum = 0;
        memset(height, 0, sizeof height);
        memset(velocity, 0, sizeof velocity);
        memset(pixels, 0, sizeof pixels);
#ifdef RUNSTAMP
        stamp_phase(names[k]);
#endif
#ifdef GEKKO
        VIDEO_WaitVSync();
#endif
        uint64_t start = micros(), prev = start, now;
        do {
            uint64_t a = micros();
            if (k < 2) agon_project(n, width); else water_work(n, k == 3);
            uint64_t b = micros();
            uint32_t h = k < 2 ? agon_hash(width) : water_hash();
            if (n < 3600) checksum = checksum * 31u + h;
            uint64_t c = micros();
            front = 1 - front;
            clear(front);
            uint64_t d = micros();
            if (k < 2) agon_draw(front, width); else water_draw(front);
            uint64_t e = micros();
#ifdef RUNSTAMP
            uint64_t s0 = micros();
            stamp_frame();
            stamp_blit_xfb(fb[front], fbw, fbh);
            stamp_cost(micros() - s0);
#endif
            present(front);
            if (home()) return 0;
            now = micros();
            uint32_t dt = now - prev;
            prev = now;
            samp[S_WORK][n] = b - a;
            samp[S_HASH][n] = c - b;
            samp[S_CLEAR][n] = d - c;
            samp[S_DRAW][n] = e - d;
            samp[S_CPU][n] = e - a;
            samp[S_FRAME][n] = dt;
            if (dt > 33300) slow++;
            if (dt < 25000) r1++; else if (dt < 41700) r2++; else r3++;
            n++;
#ifdef GEKKO
        } while (now - start < CASE_SECONDS * 1000000ULL && n < MAXF);
#else
        } while (n < 3600);
#endif
        double fps = n * 1e6 / (now - start);
        OUT("case %s frames=%u fps=%.2f checksum=%08x complete=%d over33.3=%u r1=%u r2=%u r3plus=%u\n",
            names[k], n, fps, (unsigned)checksum, n >= 3600, slow, r1, r2, r3);
        double mean[S_N];
        for (int s = 0; s < S_N; s++) {
            uint64_t sum = 0;
            for (unsigned i = 0; i < n; i++) sum += samp[s][i];
            mean[s] = (double)sum / n;
            qsort(samp[s], n, sizeof(uint32_t), cmp);
            OUT("  %s_us mean=%.0f p50=%u p95=%u p99=%u max=%u\n", sname[s], mean[s],
                (unsigned)pct(samp[s], n, 50), (unsigned)pct(samp[s], n, 95),
                (unsigned)pct(samp[s], n, 99), (unsigned)samp[s][n - 1]);
        }
        snprintf(screen[k], sizeof screen[k],
                 "%-8s %5.2f fps  sum %08x  n=%u\n  cpu %.2f ms (work %.2f hash %.2f clr %.2f draw %.2f)\n  cpu p95 %.2f ms  late %u\n",
                 names[k], fps, (unsigned)checksum, n, mean[S_CPU] / 1000, mean[S_WORK] / 1000,
                 mean[S_HASH] / 1000, mean[S_CLEAR] / 1000, mean[S_DRAW] / 1000,
                 pct(samp[S_CPU], n, 95) / 1000.0, r2 + r3);
    }
#ifdef RUNSTAMP
    OUT("stamp_us mean=%u max=%u\n", (unsigned)stamp_cost_mean(), (unsigned)stamp_cost_max());
#endif
    OUT("END\n");
#ifdef GEKKO
    present(0);
    console_init(fb[0], 40, 40, fbw - 40, fbh - 40, ((fbw + 15) & ~15) * 2);
    printf("WAI quick bench  tv=%u %dx%d\n\n", tv, fbw, fbh);
    for (int k = 0; k < 4; k++) printf("%s\n", screen[k]);
    serve();
#else
    fputs(out, stdout);
#endif
    return 0;
}
