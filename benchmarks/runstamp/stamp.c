#include "stamp.h"
#include "font8x16.h"
#ifdef STAMP_HAVE_BUILD
#include "build_info.h"
#else
#define STAMP_BUILD "dev build, no build info"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef GEKKO
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <network.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
static mutex_t lk;
static int lk_on;
#define LOCK() do { if (lk_on) LWP_MutexLock(lk); } while (0)
#define UNLOCK() do { if (lk_on) LWP_MutexUnlock(lk); } while (0)
static uint64_t mono_ms(void) { return ticks_to_millisecs(gettime()); }
#else
#define LOCK()
#define UNLOCK()
static uint64_t mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
#endif

uint8_t stamp_px[STAMP_H][STAMP_W];
static char run_id[25] = "unstamped", task_s[32], phase_s[32], cap_s[STAMP_TEXT];
static uint64_t base_utc, base_mono, cap_until;
static int synced;
static uint32_t frame_no;
static char shown[STAMP_ROWS][STAMP_COLS + 1];
static uint64_t cost_sum;
static uint32_t cost_n, cost_max;
void stamp_cost(uint32_t us) { cost_sum += us; cost_n++; if (us > cost_max) cost_max = us; }
uint32_t stamp_cost_mean(void) { return cost_n ? cost_sum / cost_n : 0; }
uint32_t stamp_cost_max(void) { return cost_max; }

static void clean(char *dst, const char *src, size_t n) {
    size_t i = 0;
    for (; src[i] && i + 1 < n; i++) {
        unsigned char c = src[i];
        dst[i] = c >= 32 && c < 127 ? c : '?';
    }
    dst[i] = 0;
}

static void set_utc(uint64_t ms) { base_utc = ms; base_mono = mono_ms(); synced = 1; }

void stamp_init(int argc, char **argv, const char *task) {
#ifdef GEKKO
    if (!lk_on && LWP_MutexInit(&lk, 0) == 0) lk_on = 1;
#endif
    clean(task_s, task, sizeof task_s);
    base_utc = (uint64_t)time(NULL) * 1000;
    base_mono = mono_ms();
    /* wiiload puts the first argument in argv[0] (LES-006), so scan from 0. */
    for (int i = 0; argv && i < argc; i++) {
        if (!strncmp(argv[i], "--run=", 6)) clean(run_id, argv[i] + 6, sizeof run_id);
        else if (!strncmp(argv[i], "--task=", 7)) clean(task_s, argv[i] + 7, sizeof task_s);
        else if (!strncmp(argv[i], "--utc=", 6)) set_utc(strtoull(argv[i] + 6, 0, 10));
    }
}

const char *stamp_run_id(void) { return run_id; }
const char *stamp_build(void) { return STAMP_BUILD; }

void stamp_phase(const char *p) { LOCK(); clean(phase_s, p, sizeof phase_s); UNLOCK(); }

void stamp_caption(const char *author, const char *text, uint32_t ttl) {
    char a[16], t[STAMP_TEXT];
    clean(a, author, sizeof a);
    clean(t, text, sizeof t);
    LOCK();
    if (a[0]) snprintf(cap_s, sizeof cap_s, "%s: %.130s", a, t);
    else snprintf(cap_s, sizeof cap_s, "%s", t);
    cap_until = mono_ms() + ttl;
    UNLOCK();
}

int stamp_command(const char *line) {
    if (!strncmp(line, "P|", 2)) { stamp_phase(line + 2); return 0; }
    if (!strncmp(line, "T|", 2)) {
        uint64_t v = strtoull(line + 2, 0, 10);
        if (v < 1700000000000ULL) return -1;
        LOCK(); set_utc(v); UNLOCK();
        return 0;
    }
    if (!strncmp(line, "C|", 2)) {
        char *end;
        unsigned long ttl = strtoul(line + 2, &end, 10);
        if (*end != '|') return -1;
        const char *bar = strchr(end + 1, '|');
        if (!bar) return -1;
        char a[16];
        size_t n = bar - (end + 1);
        if (n >= sizeof a) n = sizeof a - 1;
        memcpy(a, end + 1, n); a[n] = 0;
        stamp_caption(a, bar + 1, ttl > 600000 ? 600000 : ttl);
        return 0;
    }
    return -1;
}

static int put(int row, const char *s, uint8_t v) {
    int changed = 0, end = 0;
    for (int i = 0; i < STAMP_COLS; i++) {
        char c = end ? 0 : s[i];
        if (!c) end = 1;
        if (c == shown[row][i]) continue;
        shown[row][i] = c;
        changed = 1;
        const unsigned char *g = stamp_font[(c ? c : ' ') - 32];
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 8; x++)
                stamp_px[row * 16 + y][16 + i * 8 + x] = g[y] & (0x80 >> x) ? v : 0;
    }
    return changed << row;
}

int stamp_frame(void) {
    char l[STAMP_ROWS][STAMP_COLS + 1] = {{0}}, tmp[256];
    frame_no++;
    LOCK();
    uint64_t m = mono_ms();
    time_t s = (base_utc + (m - base_mono)) / 1000;
    struct tm tm;
    gmtime_r(&s, &tm);
    char ts[24];
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm);
    snprintf(tmp, sizeof tmp, "WAI | %s | %s%s | f%06u", run_id, ts, synced ? "Z" : "?", (unsigned)frame_no);
    clean(l[0], tmp, sizeof l[0]);
    snprintf(tmp, sizeof tmp, "%s%s%s", task_s, phase_s[0] ? " > " : "", phase_s);
    clean(l[2], tmp, sizeof l[2]);
    clean(l[1], STAMP_BUILD, sizeof l[1]);
    if (m < cap_until) {
        size_t n = strlen(cap_s), cut = n;
        if (n > STAMP_COLS) {
            cut = STAMP_COLS;
            while (cut > STAMP_COLS / 2 && cap_s[cut] != ' ') cut--;
            if (cap_s[cut] != ' ') cut = STAMP_COLS;
        }
        memcpy(l[3], cap_s, cut);
        const char *rest = cap_s + cut;
        while (*rest == ' ') rest++;
        clean(l[4], rest, sizeof l[4]);
    }
    UNLOCK();
    int m2 = 0;
    for (int r = 0; r < STAMP_ROWS; r++) m2 |= put(r, l[r], r < 3 ? 1 : 2);
    return m2;
}

void stamp_blit_xfb(uint32_t *fb, int w, int h) {
    static const uint8_t Y[3] = {16, 235, 210};
    int stride = ((w + 15) & ~15) / 2, y0 = h - STAMP_H - 16;
    for (int y = 0; y < STAMP_H; y++)
        for (int x = 0; x < STAMP_W && x < w; x += 2) {
            uint8_t a = stamp_px[y][x], b = stamp_px[y][x + 1];
            uint32_t c = (a == 2 || b == 2) ? 0x00100092 : 0x00800080;
            fb[(y0 + y) * stride + x / 2] = (uint32_t)Y[a] << 24 | (uint32_t)Y[b] << 8 | c;
        }
}

#ifdef GEKKO
static int lport;
static volatile int net_up;
static void *listener(void *arg) {
    (void)arg;
    int r, i = 0;
    while ((r = net_init()) == -EAGAIN && i++ < 200) usleep(100000);
    for (i = 0; r >= 0 && i < 300 && !net_gethostip(); i++) usleep(100000);
    if (r >= 0) net_up = 1;
    if (r < 0 || !net_gethostip()) return 0;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(lport); a.sin_addr.s_addr = INADDR_ANY;
    int ls = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    u32 one = 1;
    net_setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, 4);
    if (ls < 0 || net_bind(ls, (struct sockaddr *)&a, sizeof a) < 0 || net_listen(ls, 2) < 0) return 0;
    for (;;) {
        struct sockaddr_in p; socklen_t pl = sizeof p;
        int c = net_accept(ls, (struct sockaddr *)&p, &pl);
        if (c < 0) { usleep(100000); continue; }
        net_fcntl(c, F_SETFL, 4);
        char line[256]; int n = 0;
        uint64_t seen = mono_ms();
        while (mono_ms() - seen < 5000) {
            char b[128];
            int g = net_recv(c, b, sizeof b, 0);
            if (g == -EAGAIN || g == -EWOULDBLOCK) { usleep(10000); continue; }
            if (g <= 0) break;
            seen = mono_ms();
            for (int k = 0; k < g; k++) {
                if (b[k] == '\n') {
                    line[n] = 0; n = 0;
                    if (stamp_command(line)) net_send(c, "ERR\n", 4, 0);
                    else net_send(c, "OK\n", 3, 0);
                } else if (n < 255) line[n++] = b[k];
            }
        }
        net_close(c);
    }
}
void stamp_shutdown(void) { if (net_up) net_deinit(); }
void stamp_listen(int port) {
    static lwp_t t;
    lport = port;
    LWP_CreateThread(&t, listener, 0, 0, 32 * 1024, 50);
}
#endif
