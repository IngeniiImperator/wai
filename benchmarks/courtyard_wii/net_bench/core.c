#include "core.h"
#ifdef RUNSTAMP
#include "stamp.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

#ifdef GEKKO
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <fcntl.h>
#include <network.h>
typedef mutex_t Lock;
static Lock lk;
#define LOCK() LWP_MutexLock(lk)
#define UNLOCK() LWP_MutexUnlock(lk)
static lwp_t th;
uint64_t core_now(void) { return ticks_to_microsecs(gettime()); }
#define S_RECV(s, b, n) net_recv(s, b, n, 0)
#define S_SEND(s, b, n) net_send(s, b, n, 0)
#define S_CLOSE net_close
#define AGAIN(r) ((r) == -EAGAIN || (r) == -EWOULDBLOCK)
static void nonblock(int s) { net_fcntl(s, F_SETFL, 4); }
static int listen_on(int port) {
    int r, i = 0;
    while ((r = net_init()) == -EAGAIN && i++ < 200) usleep(100000);
    for (i = 0; r >= 0 && i < 300 && !net_gethostip(); i++) usleep(100000);
    if (r < 0 || !net_gethostip()) return -1;
    int s = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    u32 one = 1;
    net_setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, 4);
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = INADDR_ANY;
    if (s < 0 || net_bind(s, (struct sockaddr *)&a, sizeof a) < 0 || net_listen(s, 2) < 0) return -1;
    nonblock(s);
    return s;
}
static int accept_on(int ls) {
    struct sockaddr_in p; socklen_t l = sizeof p;
    int c = net_accept(ls, (struct sockaddr *)&p, &l);
    if (c >= 0) { u32 one = 1; net_setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, 4); nonblock(c); }
    return c;
}
#else
#include <pthread.h>
#include <time.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&lk)
#define UNLOCK() pthread_mutex_unlock(&lk)
static pthread_t th;
uint64_t core_now(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
#define S_RECV(s, b, n) recv(s, b, n, 0)
#define S_SEND(s, b, n) send(s, b, n, MSG_NOSIGNAL)
#define S_CLOSE close
#define AGAIN(r) ((r) < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
static void nonblock(int s) { fcntl(s, F_SETFL, O_NONBLOCK); }
static int listen_on(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 2) < 0) return -1;
    nonblock(s);
    return s;
}
static int accept_on(int ls) {
    int c = accept(ls, 0, 0), one = 1;
    if (c >= 0) { setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one); nonblock(c); }
    return c;
}
#endif

#define MAGIC 0x574D5348u
#define MAXP 1024
static uint32_t rd(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void wr(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

// Histogram: 0.25 ms bins up to 1 s.
#define BINS 4000
typedef struct { uint32_t b[BINS + 1]; uint32_t n, max; uint64_t sum; } Hist;
enum { H_FRAME, H_WORK, H_GAP, H_INPUT, H_N };
static Hist hist[H_N];
static const char *hname[H_N] = {"frame", "work", "gap", "input"};
static void hadd(int h, uint32_t us) {
    Hist *x = &hist[h];
    uint32_t i = us / 250;
    x->b[i > BINS ? BINS : i]++;
    x->n++; x->sum += us;
    if (us > x->max) x->max = us;
}
static uint32_t hpct(int h, int p) {
    Hist *x = &hist[h];
    uint32_t want = (uint32_t)(((uint64_t)x->n * p + 99) / 100), t = 0;
    for (int i = 0; i <= BINS; i++) if ((t += x->b[i]) >= want && x->n) return i == BINS ? x->max : i * 250 + 250;
    return 0;
}

static struct { uint32_t over1, over2, states, stale, conns, drops, offline_frames, offline_over1, inputs, lost_inputs, bytes; } cnt;

static State cur, prev, chk[8];
static int nchk;
static uint64_t cur_at, last_rx, idle_since;
static int have, connected, port;
static volatile int stop, done;
static char info[160];

// Pending inputs.
#define NIN 64
static uint32_t in_id;
static uint64_t in_at[NIN];
static uint32_t in_tag[NIN];
static uint64_t next_auto;

// Outgoing queue from render thread.
typedef struct { uint16_t op, flags; uint32_t req, seq, len; uint8_t d[64]; } Msg;
static Msg q[64];
static int qh, qt;

static void push(int op, int flags, uint32_t req, uint32_t seq, const void *d, int len) {
    int n = (qt + 1) % 64;
    if (!connected || n == qh) return;
    Msg *m = &q[qt];
    m->op = op; m->flags = flags; m->req = req; m->seq = seq; m->len = len;
    memcpy(m->d, d, len);
    qt = n;
}

static int send_msg(int c, int op, int flags, uint32_t req, uint32_t seq, const void *d, int len) {
    uint8_t b[20 + MAXP];
    wr(b, MAGIC); wr(b + 4, (uint32_t)op << 16 | flags); wr(b + 8, req); wr(b + 12, seq); wr(b + 16, len);
    memcpy(b + 20, d, len);
    int off = 0, tot = 20 + len;
    uint64_t t0 = core_now();
#if defined(GEKKO) && defined(RUNSTAMP)
    /* LES-006: non-blocking sends can duplicate bytes, so send in blocking mode. */
    net_fcntl(c, F_SETFL, 0);
    while (off < tot) {
        int r = S_SEND(c, b + off, tot - off);
        if (r <= 0) return -1;
        off += r;
    }
    nonblock(c);
    (void)t0;
    return 0;
#endif
    while (off < tot) {
        int r = S_SEND(c, b + off, tot - off);
        if (r > 0) { off += r; continue; }
        if (!AGAIN(r) || core_now() - t0 > 2000000) return -1;
        usleep(1000);
    }
    return 0;
}

static int stats(char *o) {
#ifdef RUNSTAMP
    int n = snprintf(o, MAXP, "%s stamp_us=%u stamp_max_us=%u\n", info, (unsigned)stamp_cost_mean(), (unsigned)stamp_cost_max());
#else
    int n = snprintf(o, MAXP, "%s\n", info);
#endif
    n += snprintf(o + n, MAXP - n, "over1=%u over2=%u states=%u stale=%u conns=%u drops=%u offline_frames=%u offline_over1=%u inputs=%u lost_inputs=%u bytes=%u\n",
                  cnt.over1, cnt.over2, cnt.states, cnt.stale, cnt.conns, cnt.drops, cnt.offline_frames, cnt.offline_over1, cnt.inputs, cnt.lost_inputs, cnt.bytes);
    for (int h = 0; h < H_N; h++)
        n += snprintf(o + n, MAXP - n, "%s n=%u mean=%u p50=%u p95=%u p99=%u max=%u\n", hname[h], hist[h].n,
                      hist[h].n ? (unsigned)(hist[h].sum / hist[h].n) : 0, hpct(h, 50), hpct(h, 95), hpct(h, 99), hist[h].max);
    return n;
}

#ifdef RUNSTAMP
static const volatile uint8_t *shot;
static int shot_w, shot_h;
void core_set_frame(const void *fb, int w, int h) { shot = fb; shot_w = w; shot_h = h; }
#endif

static int handle(int c, const uint8_t *h, const uint8_t *d, int len) {
    int op = rd(h + 4) >> 16, flags = rd(h + 4) & 0xffff;
    uint32_t req = rd(h + 8), seq = rd(h + 12);
    if (op == OP_QUIT) { done = 1; return -1; }
#ifdef RUNSTAMP
    if (op == OP_SHOT) {
        /* Reply with up to 16 rows from row seq, each row in two halves. */
        static uint8_t row[640];
        for (int y = seq; shot && y < (int)seq + 16 && y < shot_h; y++)
            for (int half = 0; half < 2; half++) {
                const volatile uint8_t *src = shot + (y * shot_w) * 2 + half * 640;
                for (int i = 0; i < 640; i++) row[i] = src[i];
                if (send_msg(c, OP_SHOT, half, req, y, row, 640) < 0) return -1;
            }
        return send_msg(c, OP_SHOT, 2, req, shot_h, row, 0);
    }
    if (op == OP_STAMP) {
        char line[256];
        if (len >= (int)sizeof line) return -1;
        memcpy(line, d, len); line[len] = 0;
        stamp_command(line);
        return 0;
    }
#endif
    if (op == OP_STATS) {
        static char o[MAXP];
        LOCK();
        int n = stats(o);
        if (flags & 1) { memset(hist, 0, sizeof hist); memset(&cnt, 0, sizeof cnt); }
        UNLOCK();
        return send_msg(c, OP_STATS, 0, req, 0, o, n);
    }
    if (op != OP_STATE || len != 8 + NENT * 12) return -1;
    uint64_t t = core_now();
    LOCK();
    cnt.bytes += 20 + len;
    if (have && seq <= cur.tick) cnt.stale++;
    else {
        if (last_rx) hadd(H_GAP, t - last_rx);
        prev = have ? cur : prev;
        cur.tick = seq; cur.flags = flags; cur.ack = rd(d); cur.load = rd(d + 4);
        for (int i = 0; i < NENT * 3; i++) cur.pos[i / 3][i % 3] = (int32_t)rd(d + 8 + i * 4);
        if (!have || !last_rx) prev = cur;
        have = 1; cur_at = last_rx = t;
        cnt.states++;
        if ((flags & F_CHECK) && nchk < 8) chk[nchk++] = cur;
    }
    UNLOCK();
    return send_msg(c, OP_RECV, 0, req, seq, d, 0);
}

static void *net_main(void *arg) {
    (void)arg;
    int ls = listen_on(port);
    if (ls < 0) { done = 1; return 0; }
    idle_since = core_now();
    while (!stop && !done) {
        int c = accept_on(ls);
        if (c < 0) {
            if (core_now() - idle_since > 90000000ULL) done = 1;
            usleep(5000);
            continue;
        }
        LOCK(); connected = 1; qh = qt = 0; nchk = 0; last_rx = 0; cnt.conns++; UNLOCK();
        uint8_t buf[20 + MAXP];
        int got = 0, ok = 1;
        uint64_t seen = core_now();
        while (ok && !stop) {
            int busy = 0;
            int need = 20;
            if (got >= 20) {
                uint32_t len = rd(buf + 16);
                if (rd(buf) != MAGIC || len > MAXP) break;
                need = 20 + len;
            }
            if (got < need) {
                int r = S_RECV(c, buf + got, need - got);
                if (r > 0) { got += r; seen = core_now(); continue; }
                if (!AGAIN(r)) break;
            } else {
                if (handle(c, buf, buf + 20, need - 20) < 0) break;
#ifdef RUNSTAMP
                seen = core_now(); /* a slow reply is not idleness */
#endif
                got = 0;
                continue;
            }
            for (;;) {
                Msg m; int any = 0;
                LOCK();
                if (qh != qt) { m = q[qh]; qh = (qh + 1) % 64; any = 1; }
                UNLOCK();
                if (!any) break;
                if (send_msg(c, m.op, m.flags, m.req, m.seq, m.d, m.len) < 0) { ok = 0; break; }
                busy = 1;
            }
            if (core_now() - seen > 3000000) break;
            if (!busy) usleep(1000);
        }
        S_CLOSE(c);
        LOCK();
        connected = 0; cnt.drops++;
        for (int i = 0; i < NIN; i++) if (in_tag[i]) { in_tag[i] = 0; cnt.lost_inputs++; }
        UNLOCK();
        idle_since = core_now();
    }
    S_CLOSE(ls);
#if defined(GEKKO) && defined(RUNSTAMP)
    net_deinit();
#endif
    return 0;
}

int core_start(int p) {
    port = p;
#ifdef GEKKO
    LWP_MutexInit(&lk, 0);
    return LWP_CreateThread(&th, net_main, 0, 0, 64 * 1024, 70);
#else
    return pthread_create(&th, 0, net_main, 0);
#endif
}
void core_stop(void) {
    stop = 1;
#ifdef GEKKO
    LWP_JoinThread(th, 0);
#else
    pthread_join(th, 0);
#endif
}
int core_done(void) { return done; }
void core_set_info(const char *s) { snprintf(info, sizeof info, "%s", s); }

static void input_locked(int dx, int dz) {
    if (!connected) return;
    uint8_t d[8];
    in_id++;
    int i = in_id % NIN;
    if (in_tag[i]) cnt.lost_inputs++;
    in_tag[i] = in_id; in_at[i] = core_now();
    cnt.inputs++;
    wr(d, dx); wr(d + 4, dz);
    push(OP_INPUT, 0, in_id, 0, d, 8);
}
void core_input(int dx, int dz) { LOCK(); input_locked(dx, dz); UNLOCK(); }

void core_view(View *v) {
    uint64_t t = core_now();
    LOCK();
    if (connected && have && (cur.flags & F_AUTO) && t >= next_auto) {
        static const int dir[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
        input_locked(dir[(in_id / 4) % 4][0], dir[(in_id / 4) % 4][1]);
        next_auto = t + 250000 + (in_id * 7919) % 100000;
    }
    v->cur = cur; v->connected = connected; v->have = have;
    float a = (t - cur_at) / 66667.0f;
    if (a > 1) a = 1;
    for (int i = 0; i < NENT; i++)
        for (int k = 0; k < 3; k++)
            v->pos[i][k] = (prev.pos[i][k] + (cur.pos[i][k] - prev.pos[i][k]) * a) / 1000.0f;
    UNLOCK();
}

void core_frame(const View *v, uint32_t work, uint32_t frame) {
    static uint32_t shown;
    uint64_t t = core_now();
    LOCK();
    hadd(H_FRAME, frame); hadd(H_WORK, work);
    if (frame > 25000) cnt.over1++;
    if (frame > 41700) cnt.over2++;
    if (have && !connected) { cnt.offline_frames++; if (frame > 25000) cnt.offline_over1++; }
    if (v->have && v->cur.tick != shown) {
        shown = v->cur.tick;
        for (int i = 0; i < NIN; i++)
            if (in_tag[i] && in_tag[i] <= v->cur.ack) { hadd(H_INPUT, t - in_at[i]); in_tag[i] = 0; }
    }
    for (int j = 0; j < nchk;) {
        if (v->have && chk[j].tick <= v->cur.tick) {
            uint8_t d[NENT * 12];
            for (int i = 0; i < NENT * 3; i++) wr(d + i * 4, chk[j].pos[i / 3][i % 3]);
            push(OP_SHOWN, 0, 0, chk[j].tick, d, sizeof d);
            chk[j] = chk[--nchk];
        } else j++;
    }
    UNLOCK();
}
