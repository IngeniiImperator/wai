// Client for cactus/bridge/cactus_bridge.py (see bridge_client.h). Transport: wii-mesh-worker/source/mesh_net.c.
//
// Threading: bridge_init, bridge_shutdown, the job calls, and bridge_poll belong to one (UI) thread; bridge_cancel
// and the bridge_online / rtt / nic getters may be called from any thread. The job and result structs have one
// owner at a time: storing BR_BUSY hands them to the worker, storing BR_DONE / BR_FAILED hands them back.
//
// Unblocking: every socket stays non-blocking and only the worker touches it. Closing it from another thread is
// not safe on the wired stack (lwIP is built with LWIP_NETCONN_FULLDUPLEX=0, so lwip_close frees a netconn that
// lwip_recv still waits on) and is undocumented on IOS, so cancel sets a flag the receive loop reads every few ms.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef __wii__
#define _POSIX_C_SOURCE 200809L
#endif

#include "bridge_client.h"
#include "json_lite.h"
#include "mesh_net.h"
#include "mesh_proto.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifdef __wii__
#include <gccore.h>
#include <network.h>
#include <ogc/cond.h>
#include <ogc/lwp_watchdog.h>
#include <ogc/mutex.h>
#include <unistd.h>
#include <wiieth_netx.h>
#else
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#endif

#define WIRED_WAIT_MS      1500
#define NET_RETRY_MS       10000
#define CONNECT_TIMEOUT_MS 3000
#define PING_TIMEOUT_MS    4000
#define JOB_TIMEOUT_MS     60000
#define SEND_TIMEOUT_MS    10000
#define SHUTDOWN_WAIT_MS   2800
#define CHUNK_BYTES        32768U
#define RECV_MAX           4096U    // IOS rejects large reads with -EINVAL
#define TX_HDR_OFF         12U      // puts the payload on a 32-byte boundary
#define RX_OFF             (65536U + 2048U)

_Static_assert(BRIDGE_MEM_BYTES >= RX_OFF + WMSH_MAX_PAYLOAD, "bridge memory too small for both frames");
_Static_assert(TX_HDR_OFF + 20U + WMSH_MAX_PAYLOAD <= RX_OFF, "tx frame overlaps rx buffer");

/* ------------------------------------------------------------------ platform shim */
#define LOAD(p)     __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)

#ifdef __wii__
typedef lwp_t   PlatThread;
typedef mutex_t PlatMutex;
typedef cond_t  PlatCond;
#define WORKER_PRIO  50             // the UI (main) thread runs at 64
#define WORKER_STACK (32 * 1024)
static uint8_t worker_stack[WORKER_STACK] __attribute__((aligned(32)));

static int  plat_mutex_init(PlatMutex *m) { return LWP_MutexInit(m, false) == 0 ? 0 : -1; }
static void plat_mutex_free(PlatMutex *m) { LWP_MutexDestroy(*m); }
static void plat_lock(PlatMutex *m) { LWP_MutexLock(*m); }
static void plat_unlock(PlatMutex *m) { LWP_MutexUnlock(*m); }
static int  plat_cond_init(PlatCond *c) { return LWP_CondInit(c) == 0 ? 0 : -1; }
static void plat_cond_free(PlatCond *c) { LWP_CondDestroy(*c); }
static void plat_signal(PlatCond *c) { LWP_CondBroadcast(*c); }
static void plat_wait(PlatCond *c, PlatMutex *m, int ms) {   // ms < 0 = forever
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    if (ms < 0) LWP_CondWait(*c, *m);
    else LWP_CondTimedWait(*c, *m, &ts);
}
static int plat_thread(PlatThread *t, void *(*fn)(void *)) {
    return LWP_CreateThread(t, fn, NULL, worker_stack, WORKER_STACK, WORKER_PRIO) == 0 ? 0 : -1;
}
static void     plat_join(PlatThread t) { LWP_JoinThread(t, NULL); }
static uint64_t plat_ms(void) { return (uint64_t)ticks_to_millisecs(gettime()); }
static void     plat_sleep_us(unsigned us) { usleep(us); }

// > 0 bytes, 0 = nothing yet, -1 = closed or failed
static int plat_recv(int fd, void *buf, size_t cap) {
    s32 n = net_recv(fd, buf, (s32)cap, 0);
    if (n > 0) return (int)n;
    return n == -EAGAIN || n == -EWOULDBLOCK ? 0 : -1;
}

// mesh_tcp_connect blocks in net_connect with no working limit (lwIP ignores SO_SNDTIMEO there), so connect
// without blocking and ask again until the stack reports a result.
static int plat_connect(const char *ip, int port, volatile int *cancel) {
    struct sockaddr_in sa;
    uint64_t deadline = plat_ms() + CONNECT_TIMEOUT_MS;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((u16)port);
    sa.sin_addr.s_addr = inet_addr(ip);
    s32 s = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (s < 0) return -1;
    (void)mesh_set_timeout(s, CONNECT_TIMEOUT_MS, SEND_TIMEOUT_MS);
    if (mesh_set_nonblock(s, 1) == 0) {
        for (;;) {
            s32 r = net_connect(s, (struct sockaddr *)&sa, sizeof sa);
            if (r >= 0 || r == -EISCONN) {
                (void)mesh_set_nodelay(s, 1);
                return (int)s;
            }
            if (r != -EINPROGRESS && r != -EALREADY && r != -EAGAIN) break;
            if (LOAD(cancel) || plat_ms() >= deadline) break;
            usleep(5000);
        }
    }
    net_close(s);
    return -1;
}
#define STOP_FLAG(p) (p)
#else
typedef pthread_t       PlatThread;
typedef pthread_mutex_t PlatMutex;
typedef pthread_cond_t  PlatCond;

static int  plat_mutex_init(PlatMutex *m) { return pthread_mutex_init(m, NULL) == 0 ? 0 : -1; }
static void plat_mutex_free(PlatMutex *m) { pthread_mutex_destroy(m); }
static void plat_lock(PlatMutex *m) { pthread_mutex_lock(m); }
static void plat_unlock(PlatMutex *m) { pthread_mutex_unlock(m); }
static int  plat_cond_init(PlatCond *c) {
    pthread_condattr_t a;
    if (pthread_condattr_init(&a) != 0) return -1;
    int r = pthread_condattr_setclock(&a, CLOCK_MONOTONIC) != 0 || pthread_cond_init(c, &a) != 0;
    pthread_condattr_destroy(&a);
    return r ? -1 : 0;
}
static void plat_cond_free(PlatCond *c) { pthread_cond_destroy(c); }
static void plat_signal(PlatCond *c) { pthread_cond_broadcast(c); }
static void plat_wait(PlatCond *c, PlatMutex *m, int ms) {   // ms < 0 = forever
    if (ms < 0) { pthread_cond_wait(c, m); return; }
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_nsec -= 1000000000L; ts.tv_sec++; }
    pthread_cond_timedwait(c, m, &ts);
}
static int plat_thread(PlatThread *t, void *(*fn)(void *)) {
    // The worker inherits a mask with SIGPIPE blocked: mesh_net sends without MSG_NOSIGNAL.
    sigset_t pipe_set, old;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_set, &old);
    int r = pthread_create(t, NULL, fn, NULL);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    return r == 0 ? 0 : -1;
}
static void     plat_join(PlatThread t) { pthread_join(t, NULL); }
static uint64_t plat_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U;
}
static void plat_sleep_us(unsigned us) {
    struct timespec ts = { us / 1000000U, (long)(us % 1000000U) * 1000L };
    nanosleep(&ts, NULL);
}
static int plat_recv(int fd, void *buf, size_t cap) {
    ssize_t n = recv(fd, buf, cap, MSG_DONTWAIT);
    if (n > 0) return (int)n;
    return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
}
static int plat_connect(const char *ip, int port, volatile int *cancel) {
    (void)cancel;
    int fd = mesh_tcp_connect(ip, (uint16_t)port, CONNECT_TIMEOUT_MS);
    if (fd >= 0 && mesh_set_nonblock(fd, 1) < 0) { mesh_close(fd); return -1; }
    return fd;
}
#define STOP_FLAG(p) (p)
#endif

/* ------------------------------------------------------------------ config */
void deck_config_defaults(DeckConfig *c) {
    memset(c, 0, sizeof *c);
    c->port = (int)WMSH_DEFAULT_PORT;
    c->layers = 20;
    c->tau = 0.75f;
    c->needle_local = 1;
}

// Dotted quad only. Leading zeros, 0.0.0.0, and 255.255.255.255 are refused.
static int valid_ipv4(const char *s) {
    uint32_t addr = 0;
    for (int part = 0; part < 4; part++) {
        int v = 0, digits = 0;
        const char *first = s;
        while (*s >= '0' && *s <= '9' && digits < 4) { v = v * 10 + (*s++ - '0'); digits++; }
        if (!digits || digits > 3 || v > 255 || (digits > 1 && *first == '0')) return 0;
        if (*s++ != (part < 3 ? '.' : '\0')) return 0;
        addr = (addr << 8) | (uint32_t)v;
    }
    return addr != 0U && addr != 0xFFFFFFFFU;
}

static int parse_uint(const char *s, int max, int *out) {
    int v = 0;
    if (!*s) return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (*s - '0');
        if (v > max) return -1;
    }
    *out = v;
    return 0;
}

static int same_word(const char *a, const char *b) {   // b is lower case
    for (; *a && *b; a++, b++) if ((*a >= 'A' && *a <= 'Z' ? *a + 32 : *a) != *b) return 0;
    return *a == *b;
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = '\0';
    return s;
}

static void config_set(DeckConfig *c, const char *section, const char *key, const char *val) {
    int v;
    if (same_word(section, "bridge")) {
        if (same_word(key, "ip") && (!*val || valid_ipv4(val))) snprintf(c->ip, sizeof c->ip, "%s", val);
        else if (same_word(key, "port") && parse_uint(val, 65535, &v) == 0 && v > 0) c->port = v;
    } else if (same_word(section, "needle")) {
        if (same_word(key, "layers") && parse_uint(val, 20, &v) == 0 && (v == 10 || v == 20)) {
            c->layers = v;
        } else if (same_word(key, "tau")) {
            char num[32];
            double d;
            JsonSpan s;
            int n = snprintf(num, sizeof num, "%s%s", *val == '.' ? "0" : "", val);
            if (n > 0 && (size_t)n < sizeof num && json_parse(num, (size_t)n, &s) == 0 && json_number(s, &d) == 0 &&
                d >= 0.0 && d <= 1.0) c->tau = (float)d;
        } else if (same_word(key, "local")) {
            if (same_word(val, "off")) c->needle_local = 0;
            else if (same_word(val, "tools")) c->needle_local = 1;
            else if (same_word(val, "always")) c->needle_local = 2;
        }
    }
}

static void config_line(DeckConfig *c, char section[16], char *line) {
    line[strcspn(line, "#;")] = '\0';
    char *s = trim(line);
    if (*s == '[') {
        char *end = strchr(s, ']');
        section[0] = '\0';                             // a malformed header disables what follows it
        if (!end || end[1]) return;
        *end = '\0';
        s = trim(s + 1);
        if (strlen(s) < 16) snprintf(section, 16, "%s", s);
        return;
    }
    char *eq = strchr(s, '=');
    if (!eq) return;
    *eq = '\0';
    config_set(c, section, trim(s), trim(eq + 1));
}

int deck_config_load(DeckConfig *c, const char *path) {
    deck_config_defaults(c);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    char line[160], section[16] = "";
    size_t n = 0;
    int ch, bad = 0, first = 1;
    long total = 0;
    do {
        ch = ++total > 65536 ? EOF : fgetc(f);
        if (ch == EOF || ch == '\n') {
            line[n] = '\0';
            int bom = first && strncmp(line, "\xEF\xBB\xBF", 3) == 0;
            if (!bad) config_line(c, section, line + (bom ? 3 : 0));
            n = 0;
            bad = first = 0;
        } else if (!ch || n + 1 >= sizeof line) {
            bad = 1;                                   // binary or overlong: skip the whole line
        } else {
            line[n++] = (char)ch;
        }
    } while (ch != EOF);
    fclose(f);
    return 0;
}

/* ------------------------------------------------------------------ text for the 7-bit font */
typedef struct { char *out; size_t cap, n; int space, full; } TextOut;

static void text_put(TextOut *t, uint32_t cp) {
    char one[2] = { (char)cp, '\0' };
    const char *s = one;
    if (cp == ' ' || (cp >= 9 && cp <= 13) || cp == 0x85 || cp == 0xA0 || (cp >= 0x2000 && cp <= 0x200A) ||
        cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000) {
        t->space = t->n > 0;
        return;
    }
    if (cp < 0x20 || cp >= 0x7F) {
        if ((cp >= 0x2018 && cp <= 0x201B) || cp == 0x2032 || cp == 0xB4 || cp == 0x2BC) s = "'";
        else if ((cp >= 0x201C && cp <= 0x201F) || cp == 0x2033 || cp == 0xAB || cp == 0xBB) s = "\"";
        else if ((cp >= 0x2010 && cp <= 0x2015) || cp == 0x2212) s = "-";
        else if (cp == 0x2026) s = "...";
        else return;
    }
    size_t k = strlen(s), gap = t->space ? 1 : 0;
    if (t->full || t->n + gap + k >= t->cap) { t->full = 1; return; }
    if (gap) t->out[t->n++] = ' ';
    memcpy(t->out + t->n, s, k);
    t->n += k;
    t->out[t->n] = '\0';
    t->space = 0;
}

static size_t text_from_json(JsonSpan v, char *out, size_t cap) {
    TextOut t = { out, cap, 0, 0, 0 };
    size_t pos = 0;
    uint32_t cp;
    out[0] = '\0';
    while (!t.full && json_next_cp(v, &pos, &cp)) text_put(&t, cp);
    return t.n;
}

/* ------------------------------------------------------------------ state */
typedef struct {
    BridgeJob   kind;
    const void *data;
    size_t      bytes;
    int         rate, channels, big_endian;
    int         fmt, width, height, mode;
    const char *prompt, *schema;
    float       tau;
} Job;

static struct {
    int inited, stuck;                  // UI thread. stuck = the worker outlived bridge_shutdown
    PlatThread thread;
    PlatMutex  mu;                      // guards queued, quit, exited
    PlatCond   cv;
    int queued, quit, exited;
    int state, online, rtt, nic;        // atomic
    volatile int cancel;                // atomic
    Job job;                            // see the ownership note at the top
    BridgeResult res;
    DeckConfig cfg;                     // constant while the worker runs
    uint8_t *tx, *rx;                   // worker only from here on
    int fd, net_up, net_tried;
    uint64_t net_failed_ms;
    uint32_t serial;
} g = { .rtt = -1, .nic = -1, .fd = -1 };

/* ------------------------------------------------------------------ WMSH exchange (worker thread) */
typedef enum {
    XS_OK = 0,
    XS_ERR,       // the bridge refused the request; the connection is still good
    XS_IO,        // send or receive failed: retried once when the connection was reused
    XS_TIMEOUT,
    XS_PROTO,     // the reply makes no sense
    XS_CANCEL
} XStatus;

static void drop_connection(void) {
    mesh_close(g.fd);                   // ignores -1
    g.fd = -1;
}

static XStatus recv_all(uint8_t *buf, size_t len, uint64_t deadline) {
    size_t got = 0;
    for (int idle = 0; got < len;) {
        if (LOAD(&g.cancel)) return XS_CANCEL;
        size_t want = len - got > RECV_MAX ? RECV_MAX : len - got;
        int n = plat_recv(g.fd, buf + got, want);
        if (n < 0) return XS_IO;
        got += (size_t)n;
        // Checked after the read, so a worker starved by inference still accepts a reply that already arrived.
        if (got < len && plat_ms() >= deadline) return XS_TIMEOUT;
        if (n > 0) idle = 0;
        else plat_sleep_us(++idle < 40 ? 500 : 4000);
    }
    return XS_OK;
}

static uint8_t *tx_payload(void) { return g.tx + TX_HDR_OFF + 20; }

// Pulls error text out of {"ok":false,"error":"..."}.
static void set_remote_error(const uint8_t *body, size_t n) {
    JsonSpan root, v;
    if (json_parse(body, n, &root) < 0 || !json_get(root, "error", &v) ||
        !text_from_json(v, g.res.error, sizeof g.res.error)) {
        snprintf(g.res.error, sizeof g.res.error, "The bridge refused the request");
    }
}

// Sends the frame whose payload is already in tx_payload() and reads the matching reply into g.rx.
static XStatus exchange(uint16_t op, uint16_t flags, uint32_t req_id, uint32_t seq, uint32_t len,
                        uint64_t deadline, MeshHdr *reply) {
    MeshHdr h = { WMSH_MAGIC, op, flags, req_id, seq, len };
    uint8_t raw[20];
    uint64_t now = plat_ms();
    if (LOAD(&g.cancel)) return XS_CANCEL;
    if (now >= deadline) return XS_TIMEOUT;
    int left = deadline - now > SEND_TIMEOUT_MS ? SEND_TIMEOUT_MS : (int)(deadline - now);
    mesh_hdr_encode(g.tx + TX_HDR_OFF, &h);
    if (mesh_send_all_ex(g.fd, g.tx + TX_HDR_OFF, 20U + len, STOP_FLAG(&g.cancel), left) < 0) {
        return LOAD(&g.cancel) ? XS_CANCEL : plat_ms() >= now + (uint64_t)left ? XS_TIMEOUT : XS_IO;
    }
    XStatus st = recv_all(raw, sizeof raw, deadline);
    if (st != XS_OK) return st;
    mesh_hdr_decode(raw, reply);
    if (reply->magic != WMSH_MAGIC || reply->op != op || reply->req_id != req_id || reply->seq_pos != seq ||
        reply->payload_len > WMSH_MAX_PAYLOAD) return XS_PROTO;
    st = recv_all(g.rx, reply->payload_len, deadline);
    if (st != XS_OK) return st;
    if (reply->flags & WMSH_FLAG_ERR) {
        set_remote_error(g.rx, reply->payload_len);
        return XS_ERR;
    }
    return XS_OK;
}

static XStatus send_media(uint16_t op, uint16_t flags, uint32_t req_id, const uint8_t sub[8],
                          uint64_t deadline, MeshHdr *reply) {
    const uint8_t *data = (const uint8_t *)g.job.data;
    size_t left = g.job.bytes;
    int chunked = left > WMSH_MAX_PAYLOAD - WMSH_SUBHDR_BYTES;
    for (uint32_t seq = 0;; seq++) {
        size_t off = seq == 0 ? WMSH_SUBHDR_BYTES : 0;
        size_t take = chunked && left > CHUNK_BYTES ? CHUNK_BYTES : left;
        int last = take == left;
        if (off) memcpy(tx_payload(), sub, off);
        memcpy(tx_payload() + off, data, take);
        uint16_t f = (uint16_t)(flags | (!chunked ? 0U : last ? WMSH_FLAG_CHUNK_END : WMSH_FLAG_CHUNK_CONT));
        XStatus st = exchange(op, f, req_id, seq, (uint32_t)(off + take), deadline, reply);
        if (st != XS_OK) return st;
        if (last) return reply->flags & WMSH_FLAG_CHUNK_CONT ? XS_PROTO : XS_OK;
        if (reply->flags != WMSH_FLAG_CHUNK_CONT || reply->payload_len != 0) return XS_PROTO;
        data += take;
        left -= take;
    }
}

static int json_int(JsonSpan root, const char *key) {
    JsonSpan v;
    double d;
    if (!json_get(root, key, &v) || json_number(v, &d) < 0 || d < 0.0 || d > 1e9) return 0;
    return (int)(d + 0.5);
}

static void parse_objects(JsonSpan arr) {
    size_t pos = 0, n = 0;
    JsonSpan item;
    char name[132];
    while (json_next(arr, &pos, &item)) {
        size_t k = text_from_json(item, name, sizeof name);
        if (!k) continue;
        if (n + k + 2 >= sizeof g.res.objects) break;  // whole names only
        for (size_t i = 0; i < k; i++) if (name[i] == ',') name[i] = ' ';
        n += (size_t)snprintf(g.res.objects + n, sizeof g.res.objects - n, "%s%s", n ? ", " : "", name);
    }
}

static void parse_tool(JsonSpan root) {
    JsonSpan v, call;
    double d;
    size_t pos = 0;
    if (json_get(root, "confidence", &v) && json_number(v, &d) == 0 && d >= 0.0 && d <= 1.0) {
        g.res.confidence = (float)d;
    }
    if (json_get(root, "abstained", &v)) (void)json_bool(v, &g.res.abstained);
    if (g.res.abstained || !json_get(root, "calls", &v) || !json_next(v, &pos, &call)) return;
    if (json_get(call, "name", &v)) {
        int n = json_string(v, g.res.tool, sizeof g.res.tool);
        int ok = n > 0 && (size_t)n < sizeof g.res.tool;       // a cut-off name could match the wrong tool
        for (int i = 0; ok && i < n; i++) ok = g.res.tool[i] > 0x20 && g.res.tool[i] < 0x7F;
        if (!ok) g.res.tool[0] = '\0';
    }
}

static XStatus parse_reply(size_t n) {
    JsonSpan root, v;
    int ok = 0;
    if (json_parse(g.rx, n, &root) < 0 || !json_get(root, "ok", &v) || json_bool(v, &ok) < 0) return XS_PROTO;
    if (!ok) {
        set_remote_error(g.rx, n);
        return XS_ERR;
    }
    g.res.engine_ms = json_int(root, "ms");
    if (g.job.kind == BR_JOB_TOOL) {
        parse_tool(root);
        return XS_OK;
    }
    if (!json_get(root, g.job.kind == BR_JOB_ASR ? "text" : "ocr_text", &v) || json_type(v) != JSON_STRING) {
        return XS_PROTO;
    }
    text_from_json(v, g.res.text, sizeof g.res.text);
    if (g.job.kind == BR_JOB_VLM && json_get(root, "objects", &v)) parse_objects(v);
    return XS_OK;
}

// Returns the payload length, or 0 when prompt plus schema do not fit in one frame. tau is printed as an integer
// fraction because newlib's %f allocates.
static uint32_t build_tool_request(void) {
    char *p = (char *)tx_payload();
    size_t cap = WMSH_MAX_PAYLOAD, n = 0, k = strlen(g.job.schema);
    float t = g.job.tau >= 0.0f && g.job.tau <= 1.0f ? g.job.tau : g.cfg.tau;
    int tau = (int)(t * 10000.0f + 0.5f);
    n = (size_t)snprintf(p, cap, "{\"prompt\":\"");
    int e = json_escape(g.job.prompt, p + n, cap - n);
    if (e < 0) return 0;
    n += (size_t)e;
    if (k + 80 >= cap - n) return 0;
    n += (size_t)snprintf(p + n, cap - n, "\",\"tools\":");
    memcpy(p + n, g.job.schema, k);
    n += k;
    n += (size_t)snprintf(p + n, cap - n, ",\"tau\":%d.%04d,\"layers\":%d}", tau / 10000, tau % 10000, g.cfg.layers);
    return (uint32_t)n;
}

static XStatus attempt_job(void) {
    const Job *j = &g.job;
    uint64_t deadline = plat_ms() + (j->kind == BR_JOB_PING ? PING_TIMEOUT_MS : JOB_TIMEOUT_MS);
    uint32_t req_id = g.serial++ % WMSH_MAX_REQS;   // changes every time, so a stale reply cannot match
    uint8_t sub[8];
    MeshHdr reply;
    XStatus st;
    switch (j->kind) {
        case BR_JOB_ASR: {
            MeshAsrHdr h = { (uint32_t)j->rate, (uint16_t)j->channels, 16 };
            mesh_asr_hdr_encode(sub, &h);
            st = send_media(WMSH_OP_ASR_WHISTLE, j->big_endian ? WMSH_FLAG_PCM_BE : 0, req_id, sub, deadline, &reply);
            break;
        }
        case BR_JOB_VLM: {
            MeshVlmHdr h = { (uint16_t)j->width, (uint16_t)j->height, (uint16_t)j->fmt, (uint16_t)j->mode };
            mesh_vlm_hdr_encode(sub, &h);
            st = send_media(WMSH_OP_VLM_MIRAGE, 0, req_id, sub, deadline, &reply);
            break;
        }
        case BR_JOB_TOOL: {
            uint32_t len = build_tool_request();
            if (!len) {
                snprintf(g.res.error, sizeof g.res.error, "The message is too long");
                return XS_ERR;
            }
            st = exchange(WMSH_OP_TOOL_NEEDLE3, 0, req_id, 0, len, deadline, &reply);
            break;
        }
        default: {
            uint8_t *p = tx_payload();
            memcpy(p, "wai-bridge-ping!", 16);
            mesh_wr_be32(p + 12, g.serial);
            st = exchange(WMSH_OP_PING, 0, req_id, 0, 16, deadline, &reply);
            if (st == XS_OK && (reply.payload_len != 16 || memcmp(g.rx, p, 16) != 0)) st = XS_PROTO;
            return st;
        }
    }
    return st == XS_OK ? parse_reply(reply.payload_len) : st;
}

static const char *check_job(const Job *j) {
    switch (j->kind) {
        case BR_JOB_ASR:
            if (!j->data || !j->bytes) return "No audio to send";
            if (j->bytes > WMSH_ASR_MAX_BYTES) return "The recording is too long";
            if (j->rate < 8000 || j->rate > 48000 || j->channels < 1 || j->channels > 2) return "Unsupported audio format";
            return NULL;
        case BR_JOB_VLM:
            if (!j->data || !j->bytes) return "No image to send";
            if (j->bytes > WMSH_VLM_MAX_BYTES) return "The image file is too large";
            if (j->width < 1 || j->width > 2048 || j->height < 1 || j->height > 2048) return "Unsupported image size";
            if (j->fmt < WMSH_IMG_PNG || j->fmt > WMSH_IMG_RGB24 || j->mode < WMSH_VLM_OCR || j->mode > WMSH_VLM_SKETCH) {
                return "Unsupported image format";
            }
            return NULL;
        case BR_JOB_TOOL:
            return j->prompt && *j->prompt && j->schema && *j->schema ? NULL : "Nothing to send";
        default:
            return NULL;
    }
}

static int network_ready(void) {
    if (g.net_up) return 1;
    if (g.net_tried && plat_ms() - g.net_failed_ms < NET_RETRY_MS) return 0;
    g.net_tried = 1;
    int mode = mesh_net_init(WIRED_WAIT_MS);
    if (mode < 0) {
        g.net_failed_ms = plat_ms();
        return 0;
    }
    STORE(&g.nic, mode);
    g.net_up = 1;
    return 1;
}

static void run_job(void) {
    BridgeResult *r = &g.res;
    const char *why = check_job(&g.job);
    XStatus st = XS_ERR;
    if (!why && !network_ready()) {
        why = "No network connection";
        STORE(&g.online, 0);
    }
    if (!why) {
        uint64_t t0 = plat_ms();
        for (;;) {
            int reused = g.fd >= 0;
            if (LOAD(&g.cancel)) { st = XS_CANCEL; break; }
            if (!reused && (g.fd = plat_connect(g.cfg.ip, g.cfg.port, &g.cancel)) < 0) {
                st = XS_IO;
                why = "Cannot reach the bridge";
                break;
            }
            st = attempt_job();
            if (st == XS_OK || st == XS_ERR) break;
            drop_connection();
            if (st != XS_IO || !reused) break;      // the second pass is on a fresh connection, so it ends here
        }
        r->rtt_ms = (int)(plat_ms() - t0);
        if (st == XS_IO && !why) why = "Lost the connection to the bridge";
        if (st == XS_TIMEOUT) why = "The bridge took too long to answer";
        if (st == XS_PROTO) why = "The bridge sent a bad reply";
        if (st != XS_CANCEL) STORE(&g.online, st == XS_OK || st == XS_ERR);
        if (g.job.kind == BR_JOB_PING && st != XS_CANCEL) STORE(&g.rtt, st == XS_OK ? r->rtt_ms : -1);
    }
    r->ok = st == XS_OK;
    if (LOAD(&g.cancel)) {                         // also catches a cancel that raced with the reply
        BridgeJob kind = r->job;
        memset(r, 0, sizeof *r);
        r->job = kind;
        drop_connection();
        why = "Cancelled";
    }
    if (why) snprintf(r->error, sizeof r->error, "%s", why);
}

static void *worker_main(void *arg) {
    (void)arg;
    for (;;) {
        plat_lock(&g.mu);
        while (!g.queued && !g.quit) plat_wait(&g.cv, &g.mu, -1);
        int quit = g.quit;
        g.queued = 0;
        plat_unlock(&g.mu);
        if (quit) break;
        run_job();
        STORE(&g.state, g.res.ok ? BR_DONE : BR_FAILED);
    }
    drop_connection();
    plat_lock(&g.mu);
    g.exited = 1;
    plat_signal(&g.cv);
    plat_unlock(&g.mu);
    return NULL;
}

/* ------------------------------------------------------------------ public API */
int bridge_init(const DeckConfig *cfg, void *mem, size_t mem_bytes) {
    if (g.inited || g.stuck || !cfg || !mem || mem_bytes < BRIDGE_MEM_BYTES || ((uintptr_t)mem & 31U)) return -1;
    memset(&g, 0, sizeof g);
    g.rtt = g.nic = g.fd = -1;
    if (!memchr(cfg->ip, '\0', sizeof cfg->ip) || !valid_ipv4(cfg->ip)) return 0;    // disabled: no thread
    g.cfg = *cfg;
    if (g.cfg.port < 1 || g.cfg.port > 65535) g.cfg.port = (int)WMSH_DEFAULT_PORT;
    if (g.cfg.layers != 20) g.cfg.layers = 10;
    if (!(g.cfg.tau >= 0.0f && g.cfg.tau <= 1.0f)) g.cfg.tau = 0.75f;
    g.tx = (uint8_t *)mem;
    g.rx = g.tx + RX_OFF;
    if (plat_mutex_init(&g.mu) < 0) return -1;
    if (plat_cond_init(&g.cv) < 0) {
        plat_mutex_free(&g.mu);
        return -1;
    }
    if (plat_thread(&g.thread, worker_main) < 0) {
        plat_cond_free(&g.cv);
        plat_mutex_free(&g.mu);
        return -1;
    }
    g.inited = 1;
    return 0;
}

void bridge_shutdown(void) {
    if (!g.inited) return;
    g.inited = 0;
    uint64_t deadline = plat_ms() + SHUTDOWN_WAIT_MS, now;
    plat_lock(&g.mu);
    g.quit = 1;
    STORE(&g.cancel, 1);
    plat_signal(&g.cv);
    while (!g.exited && (now = plat_ms()) < deadline) plat_wait(&g.cv, &g.mu, (int)(deadline - now));
    int exited = g.exited;
    plat_unlock(&g.mu);
    if (!exited) {
        // Only net_init or a stuck Wi-Fi send can get here. Leave the thread (and mem) alone; the app is exiting.
        g.stuck = 1;
#ifdef __wii__
        wiieth_stop(200);                          // no USB traffic may be pending when IOS reloads
#endif
        return;
    }
    plat_join(g.thread);
    if (g.net_tried) mesh_net_shutdown();
    plat_cond_free(&g.cv);
    plat_mutex_free(&g.mu);
    STORE(&g.state, BR_IDLE);
    STORE(&g.online, 0);
    STORE(&g.rtt, -1);
    STORE(&g.nic, -1);
}

// A finished job must be collected with bridge_poll before the next one is accepted, so no result is lost.
static int submit(const Job *j) {
    if (!g.inited || LOAD(&g.state) != BR_IDLE) return -1;
    g.job = *j;
    memset(&g.res, 0, sizeof g.res);
    g.res.job = j->kind;
    STORE(&g.cancel, 0);
    plat_lock(&g.mu);
    STORE(&g.state, BR_BUSY);
    g.queued = 1;
    plat_signal(&g.cv);
    plat_unlock(&g.mu);
    return 0;
}

int bridge_ping(void) {
    Job j = { .kind = BR_JOB_PING };
    return submit(&j);
}

int bridge_asr(const void *pcm, size_t bytes, int rate, int channels, int big_endian) {
    Job j = { .kind = BR_JOB_ASR, .data = pcm, .bytes = bytes, .rate = rate, .channels = channels,
              .big_endian = big_endian };
    return submit(&j);
}

int bridge_vlm(const void *image, size_t bytes, int fmt, int width, int height, int mode) {
    Job j = { .kind = BR_JOB_VLM, .data = image, .bytes = bytes, .fmt = fmt, .width = width, .height = height,
              .mode = mode };
    return submit(&j);
}

int bridge_tool(const char *prompt, const char *schema_json, float tau) {
    Job j = { .kind = BR_JOB_TOOL, .prompt = prompt, .schema = schema_json, .tau = tau };
    return submit(&j);
}

BridgeState bridge_poll(BridgeResult *out) {
    BridgeState s = (BridgeState)LOAD(&g.state);
    if (s == BR_DONE || s == BR_FAILED) {
        if (out) *out = g.res;
        STORE(&g.state, BR_IDLE);
    }
    return s;
}

void bridge_cancel(void) {
    if (LOAD(&g.state) == BR_BUSY) STORE(&g.cancel, 1);
}

int bridge_online(void) { return LOAD(&g.online); }
int bridge_rtt_ms(void) { return LOAD(&g.rtt); }
int bridge_nic_mode(void) { return LOAD(&g.nic); }
