// Linux test for wiillama/wii/source/bridge_client.c and json_lite.c: JSON and INI fuzzing, an in-process fake
// server for hostile replies, and a real cactus_bridge.py that the test starts, restarts, and stops itself.
//
// From the wai directory (repeat with -fsanitize=thread):
//   gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -Iwii-mesh-worker/include
//     -Iwiillama/wii/source wiillama/tools/bridge_client_test.c wiillama/wii/source/bridge_client.c
//     wiillama/wii/source/json_lite.c wii-mesh-worker/source/mesh_net.c -Wl,--wrap=mesh_net_init
//     -lm -lpthread -o /tmp/bridge_client_test
//   /tmp/bridge_client_test [--offline]          (--offline skips the real bridge)
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "bridge_client.h"
#include "json_lite.h"
#include "mesh_net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BRIDGE_PY   "cactus/host_bench/.venv/bin/python"
#define BRIDGE_MAIN "cactus/bridge/cactus_bridge.py"
#define FIXTURES    "cactus/host_bench/.cache/fixtures/"
#define REAL_PORT   14310

static int passed, failed;
static double worst_poll_ms;
static uint8_t mem[BRIDGE_MEM_BYTES] __attribute__((aligned(32)));

#define T(cond, ...) do { \
    if (cond) passed++; \
    else { failed++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

static void sleep_ms(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static uint32_t rng_state = 0x1234567;
static uint32_t rnd(uint32_t n) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state % n;
}

/* ------------------------------------------------------------------ mesh_net_init wrapper */
int __real_mesh_net_init(int ms);
int __wrap_mesh_net_init(int ms);
static int net_fail, net_calls, net_wait, net_stall_ms;      // atomic
int __wrap_mesh_net_init(int ms) {
    __atomic_add_fetch(&net_calls, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&net_wait, ms, __ATOMIC_SEQ_CST);
    int stall = __atomic_load_n(&net_stall_ms, __ATOMIC_SEQ_CST);
    if (stall) sleep_ms(stall);
    return __atomic_load_n(&net_fail, __ATOMIC_SEQ_CST) ? -1 : __real_mesh_net_init(ms);
}

/* ------------------------------------------------------------------ client helpers */
static BridgeState wait_job(BridgeResult *r, int timeout_ms) {
    double end = now_ms() + timeout_ms;
    memset(r, 0, sizeof *r);
    for (;;) {
        double t0 = now_ms();
        BridgeState s = bridge_poll(r);
        double dt = now_ms() - t0;
        if (dt > worst_poll_ms) worst_poll_ms = dt;
        if (s != BR_BUSY) return s;
        if (now_ms() > end) return BR_BUSY;
        sleep_ms(1);
    }
}

static DeckConfig config_for(int port) {
    DeckConfig c;
    deck_config_defaults(&c);
    strcpy(c.ip, "127.0.0.1");
    c.port = port;
    return c;
}

static void start(int port) {
    DeckConfig c = config_for(port);
    T(bridge_init(&c, mem, sizeof mem) == 0, "bridge_init");
}

static int is_ascii(const char *s) {
    for (; *s; s++) if (*s < 0x20 || *s > 0x7E) return 0;
    return 1;
}

/* ------------------------------------------------------------------ json_lite */
static int parse_str(const char *s, JsonSpan *v) { return json_parse(s, strlen(s), v); }

static void walk(JsonSpan v, int depth) {
    static const char *keys[] = { "ok", "text", "calls", "name", "a", "" };
    JsonSpan c;
    size_t pos = 0;
    char buf[24];
    double d;
    int b;
    (void)json_string(v, buf, 1 + rnd(sizeof buf));
    (void)json_number(v, &d);
    (void)json_bool(v, &b);
    if (depth > 40) return;
    while (json_next(v, &pos, &c)) walk(c, depth + 1);
    for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) if (json_get(v, keys[i], &c)) walk(c, depth + 1);
}

static void test_json(void) {
    JsonSpan r, v, item;
    char s[64];
    double d;
    int b;
    size_t pos = 0;
    const char *doc =
        " {\"x\":{\"text\":\"nested\",\"ok\":false},\"s\":\"\\\"text\\\":\\\"fake\\\"\",\"arr\":[1,[2,3],{\"text\":4},\"z\"],"
        "\"te\\u0078t\":\"real\",\"ok\":true,\"n\":-12.5e1,\"u\":\"\\u00e9\\ud83d\\ude00\\ud800!\",\"e\":[],\"o\":{}} ";
    T(parse_str(doc, &r) == 0, "valid document");
    T(json_get(r, "text", &v) == 1 && json_string(v, s, sizeof s) == 4 && !strcmp(s, "real"), "top-level key: %s", s);
    T(json_get(r, "ok", &v) && json_bool(v, &b) == 0 && b == 1, "bool");
    T(json_get(r, "n", &v) && json_number(v, &d) == 0 && d == -125.0, "number");
    T(json_get(r, "u", &v) && json_string(v, s, sizeof s) == 10 &&
      !strcmp(s, "\xC3\xA9\xF0\x9F\x98\x80\xEF\xBF\xBD!"), "unicode escapes");
    T(json_string(v, s, 4) == 10 && !strcmp(s, "\xC3\xA9"), "cut on a character boundary");
    T(!json_get(r, "fake", &v) && !json_get(r, "z", &v) && !json_get(r, "", &v), "absent keys");
    T(json_get(r, "arr", &v), "array");
    int n = 0;
    while (json_next(v, &pos, &item)) n++;
    T(n == 4, "array items %d", n);
    pos = 0;
    T(json_get(r, "e", &v) && !json_next(v, &pos, &item), "empty array");
    T(json_get(r, "o", &v) && !json_get(v, "a", &item), "empty object");

    static const char *bad[] = {
        "", " ", "{", "}", "[", "[1,]", "[,1]", "{\"a\"}", "{\"a\":}", "{\"a\":1,}", "{a:1}", "[1 2]", "[1}", "01", "1.",
        ".5", "-", "+1", "1e", "NaN", "Infinity", "nul", "truex", "\"", "\"\\x\"", "\"\\u12g4\"", "\"\\u12", "\"\n\"",
        "{} {}", "[1]]", "\"a\\", "{\"a\":1 \"b\":2}" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) T(parse_str(bad[i], &r) < 0, "must reject: %s", bad[i]);
    static const struct { const char *s; double v; } nums[] = {
        { "0", 0 }, { "-0", 0 }, { "0.75", 0.75 }, { "93.9", 93.9 }, { "1e3", 1000 }, { "2E-2", 0.02 },
        { "123456789012345678901234567890", 1.2345678901234568e29 }, { "0.00000000000000000000000000001", 1e-29 } };
    for (size_t i = 0; i < sizeof nums / sizeof *nums; i++) {
        T(parse_str(nums[i].s, &r) == 0 && json_number(r, &d) == 0, "number %s", nums[i].s);
        double err = d - nums[i].v, tol = nums[i].v * 1e-12;
        T((err < 0 ? -err : err) <= (tol < 0 ? -tol : tol), "number %s = %.17g", nums[i].s, d);
    }
    T(parse_str("1e999999999999", &r) == 0 && json_number(r, &d) < 0, "huge exponent refused");
    char deep[2 * JSON_MAX_DEPTH + 8];
    for (int k = JSON_MAX_DEPTH; k <= JSON_MAX_DEPTH + 1; k++) {
        memset(deep, '[', (size_t)k);
        memset(deep + k, ']', (size_t)k);
        T((json_parse(deep, (size_t)k * 2, &r) == 0) == (k == JSON_MAX_DEPTH), "depth %d", k);
    }
    T(json_escape("a\"b\\c\n\xC3\xA9\xFFz", s, sizeof s) == 17 && !strcmp(s, "a\\\"b\\\\c\\u000a\xC3\xA9?z"), "escape: %s", s);
    T(json_escape("abc", s, 4) == 3 && json_escape("abc", s, 3) == -1 && json_escape("\n", s, 6) == -1, "escape bounds");

    // Fuzz in exact-size heap blocks so any over-read trips ASan
    int valid = 0;
    static const char alphabet[] = "{}[]\",:\\u0129eE+-.truefalsn \t\n";
    for (int it = 0; it < 200000; it++) {
        size_t len;
        char *p;
        if (it % 4 == 0) {
            len = rnd(40);
            p = malloc(len ? len : 1);
            for (size_t i = 0; i < len; i++) p[i] = alphabet[rnd(sizeof alphabet - 1)];
        } else {
            len = strlen(doc);
            if (it % 4 == 1) len = rnd((uint32_t)len + 1);
            p = malloc(len ? len : 1);
            memcpy(p, doc, len);
            for (uint32_t m = rnd(4); m && len; m--) {
                p[rnd((uint32_t)len)] = rnd(2) ? (char)rnd(256) : alphabet[rnd(sizeof alphabet - 1)];
            }
        }
        if (json_parse(p, len, &r) == 0) { valid++; walk(r, 0); }
        else { JsonSpan raw = { p, len }; walk(raw, 0); }     // unvalidated spans must also stay in bounds
        char src[32], out[40];
        size_t sl = rnd(sizeof src);
        for (size_t i = 0; i < sl; i++) src[i] = (char)(1 + rnd(255));
        src[sl] = '\0';
        size_t cap = 3 + rnd(sizeof out - 3);
        out[0] = '"';
        int e = json_escape(src, out + 1, cap - 2);
        if (e >= 0) {
            out[1 + e] = '"';
            if (json_parse(out, (size_t)e + 2, &r) != 0) T(0, "escaped text must parse");
        }
        free(p);
    }
    T(valid > 1000, "fuzz reached valid documents: %d", valid);
    printf("json: 200000 fuzz cases, %d parsed\n", valid);
}

/* ------------------------------------------------------------------ config */
static char ini_path[] = "/tmp/wai_bridge_test_XXXXXX";

static int load_ini(DeckConfig *c, const char *text, size_t n) {
    FILE *f = fopen(ini_path, "wb");
    if (!f) return -2;
    fwrite(text, 1, n, f);
    fclose(f);
    return deck_config_load(c, ini_path);
}

static void test_config(void) {
    DeckConfig c;
    int fd = mkstemp(ini_path);
    T(fd >= 0, "temp file");
    close(fd);
#define INI(s) T(load_ini(&c, s, sizeof(s) - 1) == 0, "load")
    INI("\xEF\xBB\xBF[bridge]\r\n ip = 127.0.0.1 ; note\r\nport=14310 # x\r\n\r\n[ Needle ]\r\nLAYERS = 20\r\ntau=0.5\r\nlocal = Always\r\n");
    T(!strcmp(c.ip, "127.0.0.1") && c.port == 14310 && c.layers == 20 && c.tau == 0.5f && c.needle_local == 2, "full config");
    INI("# c\n; c\nip=127.0.0.1\n[other]\nip=127.0.0.1\n[needle]\nport=5\nlocal=off");
    T(!c.ip[0] && c.port == 4310 && c.layers == 20 && c.tau == 0.75f && c.needle_local == 0, "wrong sections ignored");
    INI("[bridge\nip=127.0.0.1\n[bridge]x\nip=127.0.0.1\n");
    T(!c.ip[0], "malformed section header");
    static const char *bad_ip[] = { "1.2.3", "203.0.113.4.5", "256.1.1.1", "203.0.113.4x", "0203.0.113.4", "a.b.c.d", "1..2.3", "-203.0.113.4",
                                    "1.2.3.", "203.0.113.4444", "host" };
    for (size_t i = 0; i < sizeof bad_ip / sizeof *bad_ip; i++) {
        char t[80];
        int n = snprintf(t, sizeof t, "[bridge]\nip=%s\nport=99\n", bad_ip[i]);
        T(load_ini(&c, t, (size_t)n) == 0 && !c.ip[0] && c.port == 99, "bad ip %s", bad_ip[i]);
    }
    INI("[bridge]\nport=0\nport=65536\nport=-1\nport=9x\nport=\nport=99999999999999999999\n[needle]\nlayers=6\nlayers=11\n"
        "tau=1.01\ntau=-0.1\ntau=nan\ntau=1e999\ntau=abc\ntau=\nlocal=maybe\nlocal=\n");
    T(c.port == 4310 && c.layers == 20 && c.tau == 0.75f && c.needle_local == 1, "bad values keep defaults");
    INI("[bridge]\nport=65535\n[needle]\ntau=.25\ntau=1\n");
    T(c.port == 65535 && c.tau == 1.0f, "edges");
    char big[400];
    int n = snprintf(big, sizeof big, "[bridge]\nport=7 %0250d\nport=8\n", 0);
    T(load_ini(&c, big, (size_t)n) == 0 && c.port == 8, "overlong line skipped");
    T(deck_config_load(&c, "/nonexistent/config.ini") == -1 && c.port == 4310 && !c.ip[0], "missing file");

    const char seed[] = "\xEF\xBB\xBF[bridge]\r\nip=127.0.0.1\r\nport=4310\r\n[needle]\nlayers=20 ; c\ntau=0.5\nlocal=tools\n";
    int insane = 0;
    for (int it = 0; it < 20000; it++) {
        char t[sizeof seed];
        memcpy(t, seed, sizeof seed);
        size_t len = it % 3 ? sizeof seed - 1 : rnd(sizeof seed);
        for (uint32_t m = rnd(8); m && len; m--) t[rnd((uint32_t)len)] = rnd(2) ? (char)rnd(256) : "[]=#;\r\n. 09"[rnd(11)];
        struct in_addr a;
        if (load_ini(&c, t, len) != 0 || c.port < 1 || c.port > 65535 || (c.layers != 10 && c.layers != 20) ||
            !(c.tau >= 0.0f && c.tau <= 1.0f) || c.needle_local < 0 || c.needle_local > 2 ||
            (c.ip[0] && inet_pton(AF_INET, c.ip, &a) != 1)) insane++;
    }
    T(!insane, "config fuzz: %d bad results", insane);
    unlink(ini_path);
    printf("config: 20000 fuzz cases\n");
}

/* ------------------------------------------------------------------ fake server */
typedef enum {
    F_BODY = 0,       // reply to the last frame with fake.body, ACK the others
    F_ECHO, F_BAD_MAGIC, F_WRONG_OP, F_WRONG_REQ, F_WRONG_SEQ, F_TRUNCATED, F_OVERSIZED, F_DRIP, F_SILENT,
    F_ERR,            // ERR flag plus fake.body
    F_ERR_CHUNK1,     // ERR on the second chunk
    F_BAD_ACK_LEN, F_BAD_ACK_FLAG,
    F_CLOSE_AFTER,    // echo once, then close
    F_CLOSE_ON_REQ    // read the request, then close without a reply
} FakeMode;

static struct {
    pthread_mutex_t mu;
    pthread_t th;
    int lfd, port, stop;
    FakeMode mode;
    const char *body;
    size_t body_len;
    int conns, frames;
    size_t data_bytes;                 // payload bytes of the current connection
    uint8_t last[65536];
    uint32_t last_len;
    uint16_t last_flags;
} fake = { .mu = PTHREAD_MUTEX_INITIALIZER };
#define LOCKED(stmt) do { pthread_mutex_lock(&fake.mu); stmt; pthread_mutex_unlock(&fake.mu); } while (0)

static int fake_stopped(void) { int s; LOCKED(s = fake.stop); return s; }

static int fake_read(int fd, uint8_t *p, size_t n) {
    while (n) {
        struct pollfd pf = { fd, POLLIN, 0 };
        if (fake_stopped()) return -1;
        if (poll(&pf, 1, 20) <= 0) continue;
        ssize_t r = recv(fd, p, n, 0);
        if (r <= 0) return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static void fake_reply(int fd, MeshHdr h, const void *body, uint32_t len) {
    uint8_t raw[20];
    h.payload_len = len;
    mesh_hdr_encode(raw, &h);
    if (send(fd, raw, 20, MSG_NOSIGNAL | (len ? MSG_MORE : 0)) == 20 && len) (void)!send(fd, body, len, MSG_NOSIGNAL);
}

static void fake_client(int fd) {
    static uint8_t buf[65536];
    uint8_t raw[20];
    MeshHdr h;
    while (fake_read(fd, raw, 20) == 0) {
        mesh_hdr_decode(raw, &h);
        if (h.magic != WMSH_MAGIC || h.payload_len > sizeof buf || fake_read(fd, buf, h.payload_len) < 0) return;
        FakeMode mode;
        const char *body;
        size_t blen;
        LOCKED(mode = fake.mode; body = fake.body; blen = fake.body_len; fake.frames++; fake.data_bytes += h.payload_len;
               memcpy(fake.last, buf, h.payload_len); fake.last_len = h.payload_len; fake.last_flags = h.flags);
        int cont = h.flags & WMSH_FLAG_CHUNK_CONT;
        MeshHdr r = h;
        if (cont) r.flags = WMSH_FLAG_CHUNK_CONT;
        switch (mode) {
            case F_BODY: fake_reply(fd, r, body, cont ? 0 : (uint32_t)blen); break;
            case F_ECHO: fake_reply(fd, r, buf, h.payload_len); break;
            case F_BAD_MAGIC: r.magic ^= 1; fake_reply(fd, r, buf, h.payload_len); break;
            case F_WRONG_OP: r.op++; fake_reply(fd, r, buf, h.payload_len); break;
            case F_WRONG_REQ: r.req_id++; fake_reply(fd, r, buf, h.payload_len); break;
            case F_WRONG_SEQ: r.seq_pos++; fake_reply(fd, r, buf, h.payload_len); break;
            case F_TRUNCATED:
                mesh_hdr_encode(raw, &h);
                (void)!send(fd, raw, 20, MSG_NOSIGNAL);
                (void)!send(fd, buf, h.payload_len / 2, MSG_NOSIGNAL);
                return;
            case F_OVERSIZED: {
                r.payload_len = 0xFFFFFFF0U;
                mesh_hdr_encode(raw, &r);
                (void)!send(fd, raw, 20, MSG_NOSIGNAL);
                break;
            }
            case F_DRIP:
                mesh_hdr_encode(raw, &h);
                for (int i = 0; i < 20 && !fake_stopped(); i++) {
                    if (send(fd, raw + i, 1, MSG_NOSIGNAL) != 1) return;
                    sleep_ms(400);
                }
                break;
            case F_SILENT: break;
            case F_ERR: r.flags |= WMSH_FLAG_ERR; fake_reply(fd, r, body, (uint32_t)blen); break;
            case F_ERR_CHUNK1:
                if (h.seq_pos == 1) { r.flags |= WMSH_FLAG_ERR; fake_reply(fd, r, body, (uint32_t)blen); }
                else fake_reply(fd, r, NULL, 0);
                break;
            case F_BAD_ACK_LEN: fake_reply(fd, r, "x", 1); break;
            case F_BAD_ACK_FLAG: r.flags = 0; fake_reply(fd, r, NULL, 0); break;
            case F_CLOSE_AFTER: fake_reply(fd, r, buf, h.payload_len); return;
            case F_CLOSE_ON_REQ: return;
        }
    }
}

static void *fake_main(void *arg) {
    (void)arg;
    while (!fake_stopped()) {
        struct pollfd pf = { fake.lfd, POLLIN, 0 };
        if (poll(&pf, 1, 20) <= 0) continue;
        int fd = accept(fake.lfd, NULL, NULL);
        if (fd < 0) continue;
        LOCKED(fake.conns++; fake.data_bytes = 0);
        fake_client(fd);
        close(fd);
    }
    return NULL;
}

static int listen_any(int backlog, int *port) {
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t sl = sizeof sa;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(fd, backlog) < 0) return -1;
    getsockname(fd, (struct sockaddr *)&sa, &sl);
    *port = ntohs(sa.sin_port);
    return fd;
}

static void fake_start(void) {
    fake.lfd = listen_any(16, &fake.port);
    T(fake.lfd >= 0 && pthread_create(&fake.th, NULL, fake_main, NULL) == 0, "fake server");
}

static void fake_stop(void) {
    LOCKED(fake.stop = 1);
    pthread_join(fake.th, NULL);
    close(fake.lfd);
}

static void fake_mode(FakeMode m, const char *body) {
    LOCKED(fake.mode = m; fake.body = body; fake.body_len = body ? strlen(body) : 0; fake.conns = fake.frames = 0);
}

static void fake_counts(int *conns, int *frames) { LOCKED(*conns = fake.conns; *frames = fake.frames); }

static const char SCHEMA[] =
    "[{\"name\":\"set_timer\",\"description\":\"Set a countdown timer\",\"parameters\":{\"type\":\"object\",\"properties\":"
    "{\"minutes\":{\"type\":\"integer\"}},\"required\":[\"minutes\"]}},{\"name\":\"launch_app\",\"description\":"
    "\"Launch a homebrew app by name\",\"parameters\":{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"}},"
    "\"required\":[\"name\"]}}]";

static void test_fake(void) {
    static uint8_t media[WMSH_VLM_MAX_BYTES + 1];
    BridgeResult r;
    int conns, frames;
    for (size_t i = 0; i < sizeof media; i++) media[i] = (uint8_t)rnd(256);
    fake_start();

    // Ping, connection reuse, and results that must be collected before the next job
    fake_mode(F_ECHO, NULL);
    start(fake.port);
    T(bridge_nic_mode() == -1 && bridge_rtt_ms() == -1 && !bridge_online(), "nothing up before the first job");
    T(bridge_poll(&r) == BR_IDLE, "idle");
    for (int i = 0; i < 5; i++) {
        T(bridge_ping() == 0, "queue ping");
        T(bridge_ping() == -1, "busy");
        T(wait_job(&r, 5000) == BR_DONE && r.ok && r.job == BR_JOB_PING, "ping: %s", r.error);
        T(bridge_poll(&r) == BR_IDLE, "result returned once");
    }
    fake_counts(&conns, &frames);
    T(conns == 1 && frames == 5, "one connection for 5 pings: %d/%d", conns, frames);
    T(bridge_online() && bridge_rtt_ms() >= 0 && bridge_nic_mode() == WMSH_NIC_POSIX, "getters");
    T(__atomic_load_n(&net_wait, __ATOMIC_SEQ_CST) == 1500, "wired timeout");

    // The server closes an idle connection: exactly one reconnect, no error
    fake_mode(F_CLOSE_AFTER, NULL);
    for (int i = 0; i < 3; i++) {
        T(bridge_ping() == 0 && wait_job(&r, 5000) == BR_DONE, "ping after server close: %s", r.error);
        sleep_ms(30);
    }
    fake_counts(&conns, &frames);
    T(conns == 2 && frames == 3, "reconnects after close: %d/%d", conns, frames);
    bridge_shutdown();

    // Hostile replies. A fresh connection is never retried, and the client recovers on the next job.
    static const struct { FakeMode mode; const char *name, *error; } hostile[] = {
        { F_BAD_MAGIC, "bad magic", "bad reply" },       { F_WRONG_OP, "wrong op", "bad reply" },
        { F_WRONG_REQ, "wrong req_id", "bad reply" },    { F_WRONG_SEQ, "wrong seq_pos", "bad reply" },
        { F_OVERSIZED, "oversized length", "bad reply" }, { F_TRUNCATED, "truncated body", "Lost" },
        { F_CLOSE_ON_REQ, "close on request", "Lost" },
    };
    for (size_t i = 0; i < sizeof hostile / sizeof *hostile; i++) {
        start(fake.port);
        fake_mode(hostile[i].mode, NULL);
        T(bridge_ping() == 0 && wait_job(&r, 6000) == BR_FAILED && strstr(r.error, hostile[i].error), "%s: %s",
          hostile[i].name, r.error);
        T(!bridge_online() && bridge_rtt_ms() == -1, "%s: offline", hostile[i].name);
        fake_counts(&conns, &frames);
        T(conns == 1 && frames == 1, "%s: no retry on a fresh connection: %d/%d", hostile[i].name, conns, frames);
        fake_mode(F_ECHO, NULL);
        T(bridge_ping() == 0 && wait_job(&r, 5000) == BR_DONE, "%s: recovers: %s", hostile[i].name, r.error);
        fake_mode(hostile[i].mode, NULL);                         // the same fault on a reused connection
        T(bridge_ping() == 0 && wait_job(&r, 6000) == BR_FAILED, "%s: reused", hostile[i].name);
        fake_counts(&conns, &frames);
        int io = hostile[i].error[0] == 'L';
        T(conns == io && frames == 1 + io, "%s: retry only for I/O failures: %d/%d", hostile[i].name, conns, frames);
        bridge_shutdown();
    }
    start(fake.port);
    fake_mode(F_DRIP, NULL);
    double t0 = now_ms();
    T(bridge_ping() == 0 && wait_job(&r, 8000) == BR_FAILED && strstr(r.error, "too long"), "slow drip: %s", r.error);
    double drip = now_ms() - t0;
    T(drip > 3900 && drip < 5500, "slow drip ended after %.0f ms", drip);
    bridge_shutdown();

    // Chunking
    start(fake.port);
    const char *asr_ok = "{\"ok\":true,\"text\":\"hi\",\"ms\":1.6}";
    static const struct { size_t bytes; int frames; } sizes[] = {
        { 2, 1 }, { 65528, 1 }, { 65530, 2 }, { 65536, 2 }, { 65538, 3 }, { 160000, 5 }, { WMSH_ASR_MAX_BYTES, 10 } };
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        size_t sent;
        uint16_t flags;
        fake_mode(F_BODY, asr_ok);
        LOCKED(fake.data_bytes = 0);
        T(bridge_asr(media, sizes[i].bytes, 16000, 1, 1) == 0 && wait_job(&r, 5000) == BR_DONE && !strcmp(r.text, "hi") &&
          r.engine_ms == 2, "asr %zu: %s", sizes[i].bytes, r.error);
        fake_counts(&conns, &frames);
        LOCKED(sent = fake.data_bytes; flags = fake.last_flags);
        T(frames == sizes[i].frames && sent == sizes[i].bytes + 8, "asr %zu: %d frames", sizes[i].bytes, frames);
        T(flags == (WMSH_FLAG_PCM_BE | (frames > 1 ? WMSH_FLAG_CHUNK_END : 0)), "asr flags %x", flags);
    }
    fake_mode(F_BODY, asr_ok);
    T(bridge_asr(media, WMSH_ASR_MAX_BYTES + 2, 16000, 1, 0) == 0 && wait_job(&r, 1000) == BR_FAILED &&
      strstr(r.error, "too long"), "asr cap: %s", r.error);
    T(bridge_vlm(media, WMSH_VLM_MAX_BYTES + 1, WMSH_IMG_PNG, 640, 480, WMSH_VLM_OCR) == 0 &&
      wait_job(&r, 1000) == BR_FAILED && strstr(r.error, "too large"), "vlm cap: %s", r.error);
    T(bridge_asr(NULL, 4, 16000, 1, 0) == 0 && wait_job(&r, 1000) == BR_FAILED, "null audio");
    T(bridge_vlm(media, 9, WMSH_IMG_PNG, 65537, 480, WMSH_VLM_OCR) == 0 && wait_job(&r, 1000) == BR_FAILED, "vlm width");
    T(bridge_tool("", SCHEMA, -1.0f) == 0 && wait_job(&r, 1000) == BR_FAILED, "empty prompt");
    fake_counts(&conns, &frames);
    T(frames == 0, "invalid jobs send nothing");

    // ERR replies keep the connection, including halfway through a stream
    const char *err = "{\"ok\":false,\"error\":\"no \\u201cgood\\u201d \\u2014 try\\nagain\\u00e9\"}";
    fake_mode(F_ERR, err);
    T(bridge_tool("x", SCHEMA, -1.0f) == 0 && wait_job(&r, 5000) == BR_FAILED && !strcmp(r.error, "no \"good\" - try again"),
      "error text: %s", r.error);
    T(bridge_online(), "a refusal still counts as online");
    fake_mode(F_ERR_CHUNK1, err);
    LOCKED(fake.conns = 0);
    T(bridge_asr(media, 160000, 16000, 1, 0) == 0 && wait_job(&r, 5000) == BR_FAILED && r.error[0] == 'n', "chunk error");
    fake_counts(&conns, &frames);
    T(frames == 2, "stops after the refused chunk: %d", frames);
    fake_mode(F_ERR, "not json");
    T(bridge_tool("x", SCHEMA, -1.0f) == 0 && wait_job(&r, 5000) == BR_FAILED && strstr(r.error, "refused"), "error without JSON");
    fake_mode(F_ECHO, NULL);
    T(bridge_ping() == 0 && wait_job(&r, 5000) == BR_DONE, "ping after errors");
    fake_counts(&conns, &frames);
    T(conns == 0, "errors kept the connection");
    fake_mode(F_BAD_ACK_LEN, NULL);
    T(bridge_asr(media, 160000, 16000, 1, 0) == 0 && wait_job(&r, 5000) == BR_FAILED && strstr(r.error, "bad"), "ACK with body");
    fake_mode(F_BAD_ACK_FLAG, NULL);
    T(bridge_asr(media, 160000, 16000, 1, 0) == 0 && wait_job(&r, 5000) == BR_FAILED && strstr(r.error, "bad"), "ACK flags");

    // Reply contents
    fake_mode(F_BODY, "{\"ok\":true,\"mode\":1,\"ocr_text\":\"  A\\u00a0\\t B\\u2013C \\u2018q\\u2019 \xE2\x80\x9Cz\xE2\x80\x9D \\u0007\\u00e9\\u2026\","
                      "\"objects\":[\"cat\",\"\\u00e9\",\"a,b\"],\"span_count\":2,\"ms\":837.4}");
    T(bridge_vlm(media, 72000, WMSH_IMG_RGB24, 200, 120, WMSH_VLM_SCENE) == 0 && wait_job(&r, 5000) == BR_DONE &&
      !strcmp(r.text, "A B-C 'q' \"z\" ...") && !strcmp(r.objects, "cat, a b") && r.engine_ms == 837,
      "vlm: [%s] [%s] %s", r.text, r.objects, r.error);
    static char huge[60000];
    strcpy(huge, "{\"ok\":true,\"objects\":[");
    for (int i = 0; i < 64; i++) sprintf(huge + strlen(huge), "%s\"object-number-%d\"", i ? "," : "", i);
    strcat(huge, "],\"ocr_text\":\"");
    size_t hn = strlen(huge);
    memset(huge + hn, 'w', 50000);
    strcpy(huge + hn + 50000, "\"}");
    fake_mode(F_BODY, huge);
    T(bridge_vlm(media, 100, WMSH_IMG_PNG, 64, 64, WMSH_VLM_OCR) == 0 && wait_job(&r, 5000) == BR_DONE &&
      strlen(r.text) == sizeof r.text - 1 && strlen(r.objects) < sizeof r.objects, "long reply is cut");
    const char *last_obj = strrchr(r.objects, ' ');
    T(last_obj && !strncmp(last_obj + 1, "object-number-", 14) && last_obj[15], "whole object names: %s", last_obj);

    static const struct { const char *body, *tool; int abstained; } tools[] = {
        { "{\"ok\":true,\"calls\":[{\"name\":\"set_timer\",\"arguments\":{\"name\":\"no\"}}],\"confidence\":0.9,\"abstained\":false}", "set_timer", 0 },
        { "{\"ok\":true,\"calls\":[{\"arguments\":{\"name\":\"no\"},\"name\":\"yes\"}],\"confidence\":0.9,\"abstained\":false}", "yes", 0 },
        { "{\"ok\":true,\"calls\":[],\"suppressed_calls\":[{\"name\":\"evil\"}],\"confidence\":0.1,\"abstained\":true}", "", 1 },
        { "{\"ok\":true,\"calls\":[{\"name\":\"evil\"}],\"confidence\":0.1,\"abstained\":true}", "", 1 },
        { "{\"ok\":true,\"calls\":[],\"confidence\":null,\"abstained\":false}", "", 0 },
        { "{\"ok\":true,\"calls\":[{\"name\":\"0123456789012345678901234567890123456789\"}],\"abstained\":false}", "", 0 },
        { "{\"ok\":true,\"calls\":[{\"name\":7}],\"abstained\":false}", "", 0 },
        { "{\"ok\":true,\"text\":\"{\\\"calls\\\":[{\\\"name\\\":\\\"evil\\\"}]}\"}", "", 0 },
    };
    for (size_t i = 0; i < sizeof tools / sizeof *tools; i++) {
        fake_mode(F_BODY, tools[i].body);
        T(bridge_tool("say \"hi\"\n", SCHEMA, -1.0f) == 0 && wait_job(&r, 5000) == BR_DONE && !strcmp(r.tool, tools[i].tool) &&
          r.abstained == tools[i].abstained, "tool %zu: [%s] %d %s", i, r.tool, r.abstained, r.error);
    }
    char want[1024], got[1024] = "";
    int wn = snprintf(want, sizeof want, "{\"prompt\":\"say \\\"hi\\\"\\u000a\",\"tools\":%s,\"tau\":0.7500,\"layers\":20}", SCHEMA);
    LOCKED(memcpy(got, fake.last, fake.last_len < sizeof got ? fake.last_len : 0));
    T((int)strlen(got) == wn && !strcmp(got, want), "tool request: %s", got);
    memset(huge, 'p', sizeof huge - 1);
    static char long_schema[8000];
    memset(long_schema, ' ', sizeof long_schema - 1);
    T(bridge_tool(huge, long_schema, -1.0f) == 0 && wait_job(&r, 5000) == BR_FAILED && strstr(r.error, "too long"), "oversized tool request");

    static const char *garbage[] = { "", "{", "null", "[]", "{\"ok\":1}", "{\"text\":\"x\"}", "{\"ok\":true}", "{\"ok\":true,\"text\":5}",
                                     "{\"ok\":true,\"text\":\"x\"}{", "\xFF\xFE\x00", "{\"ok\":true,\"text\":NaN}" };
    for (size_t i = 0; i < sizeof garbage / sizeof *garbage; i++) {
        fake_mode(F_BODY, garbage[i]);
        T(bridge_asr(media, 100, 16000, 1, 0) == 0 && wait_job(&r, 5000) == BR_FAILED && strstr(r.error, "bad reply"),
          "garbage %zu: %s", i, r.error);
    }
    const char *seeds[] = { asr_ok, tools[0].body, "{\"ok\":true,\"ocr_text\":\"a\\u2014b\",\"objects\":[\"x\",{},3],\"ms\":1}" };
    int unclean = 0, ok = 0;
    for (int it = 0; it < 1500; it++) {
        static char body[512];
        int k = it % 3;
        fake_mode(F_ECHO, NULL);                   // the server must not hold `body` while it changes
        size_t n = strlen(seeds[k]);
        memcpy(body, seeds[k], n);
        for (uint32_t m = rnd(3); m; m--) body[rnd((uint32_t)n)] = (char)rnd(256);
        if (!rnd(5)) n = rnd((uint32_t)n);
        fake_mode(F_BODY, body);
        LOCKED(fake.body_len = n);
        int q = k == 0 ? bridge_asr(media, 100, 16000, 1, 0) : k == 1 ? bridge_tool("x", SCHEMA, -1.0f)
                       : bridge_vlm(media, 100, WMSH_IMG_PNG, 64, 64, WMSH_VLM_OCR);
        BridgeState s = wait_job(&r, 5000);
        if (q || (s != BR_DONE && s != BR_FAILED) || !is_ascii(r.text) || !is_ascii(r.objects) || !is_ascii(r.tool) ||
            !is_ascii(r.error) || (s == BR_FAILED) != (r.error[0] != 0)) unclean++;
        ok += s == BR_DONE;
    }
    T(!unclean && ok > 100, "reply fuzz: %d unclean, %d accepted", unclean, ok);
    printf("fake server: 1500 mutated replies, %d still accepted\n", ok);

    // Cancel and shutdown while a receive is blocked
    double worst = 0;
    for (int i = 0; i < 10; i++) {
        fake_mode(F_SILENT, NULL);
        T(bridge_asr(media, 100, 16000, 1, 0) == 0, "queue silent job");
        sleep_ms(i * 20);
        t0 = now_ms();
        bridge_cancel();
        T(wait_job(&r, 5000) == BR_FAILED && !strcmp(r.error, "Cancelled"), "cancel: %s", r.error);
        double dt = now_ms() - t0;
        if (dt > worst) worst = dt;
    }
    T(worst < 200, "cancel took %.1f ms", worst);
    fake_mode(F_ECHO, NULL);
    bridge_cancel();                               // no job: must not poison the next one
    T(bridge_ping() == 0 && wait_job(&r, 5000) == BR_DONE, "ping after cancel: %s", r.error);
    fake_mode(F_SILENT, NULL);
    T(bridge_ping() == 0, "queue");
    sleep_ms(50);
    t0 = now_ms();
    bridge_shutdown();
    double sd = now_ms() - t0;
    T(sd < 300, "shutdown during a blocked receive took %.1f ms", sd);
    T(bridge_ping() == -1 && bridge_poll(&r) == BR_IDLE, "stopped");
    bridge_shutdown();
    printf("fake server: worst cancel %.1f ms, shutdown %.1f ms, slow drip ended at %.0f ms\n", worst, sd, drip);
    fake_stop();
}

/* ------------------------------------------------------------------ no server, no network, disabled */
static void test_offline_cases(void) {
    BridgeResult r;
    DeckConfig c;
    int port, lfd;
    deck_config_defaults(&c);
    T(bridge_init(&c, mem, sizeof mem) == 0, "disabled init");
    T(bridge_ping() == -1 && bridge_tool("x", "[]", -1.0f) == -1 && bridge_poll(&r) == BR_IDLE && !bridge_online(), "disabled jobs");
    bridge_cancel();
    bridge_shutdown();
    c = config_for(1);
    T(bridge_init(&c, mem, 100) == -1 && bridge_init(&c, mem + 1, sizeof mem) == -1 && bridge_init(&c, NULL, sizeof mem) == -1,
      "bad memory");
    strcpy(c.ip, "not-an-ip");
    T(bridge_init(&c, mem, sizeof mem) == 0 && bridge_ping() == -1, "bad ip means disabled");

    lfd = listen_any(0, &port);                    // then closed, so the port refuses connections
    close(lfd);
    start(port);
    c = config_for(port);
    T(bridge_init(&c, mem, sizeof mem) == -1, "double init");
    double t0 = now_ms();
    T(bridge_ping() == 0 && wait_job(&r, 5000) == BR_FAILED && strstr(r.error, "Cannot reach") && !bridge_online(),
      "bridge down: %s", r.error);
    printf("bridge down: failed after %.1f ms\n", now_ms() - t0);
    bridge_shutdown();

    lfd = listen_any(0, &port);                    // a full backlog drops SYNs: the connect must time out
    int fill[4];
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    for (int i = 0; i < 4; i++) {
        fill[i] = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        (void)!connect(fill[i], (struct sockaddr *)&sa, sizeof sa);
    }
    sleep_ms(50);
    start(port);
    t0 = now_ms();
    T(bridge_ping() == 0 && wait_job(&r, 6000) == BR_FAILED && strstr(r.error, "Cannot reach"), "no answer: %s", r.error);
    double dt = now_ms() - t0;
    T(dt > 2900 && dt < 3500, "connect timeout took %.0f ms", dt);
    printf("connect timeout: %.0f ms\n", dt);
    bridge_shutdown();
    for (int i = 0; i < 4; i++) close(fill[i]);
    close(lfd);

    // mesh_net_init fails: one attempt, then at most one more every 10 s
    start(port);
    __atomic_store_n(&net_fail, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&net_calls, 0, __ATOMIC_SEQ_CST);
    for (int i = 0; i < 3; i++) {
        T(bridge_ping() == 0 && wait_job(&r, 1000) == BR_FAILED && strstr(r.error, "No network"), "no network: %s", r.error);
    }
    T(__atomic_load_n(&net_calls, __ATOMIC_SEQ_CST) == 1 && bridge_nic_mode() == -1, "one init attempt");
    __atomic_store_n(&net_fail, 0, __ATOMIC_SEQ_CST);
    sleep_ms(10100);
    for (int i = 0; i < 2; i++) (void)(bridge_ping() == 0 && wait_job(&r, 1000));
    T(__atomic_load_n(&net_calls, __ATOMIC_SEQ_CST) == 2 && bridge_nic_mode() == WMSH_NIC_POSIX, "retried once after 10 s");
    bridge_shutdown();
}

// The worker is stuck in network bring-up: shutdown gives up on it in time. Runs in a child process because the
// abandoned thread is never joined.
static void test_stuck_shutdown(void) {
    pid_t pid = fork();
    if (pid == 0) {
        __atomic_store_n(&net_stall_ms, 20000, __ATOMIC_SEQ_CST);
        start(1);
        int bad = bridge_ping() != 0;
        sleep_ms(100);
        double t0 = now_ms();
        bridge_shutdown();
        double dt = now_ms() - t0;
        DeckConfig c = config_for(1);
        printf("shutdown with a stuck worker: %.0f ms\n", dt);
        _exit(bad || failed || dt > 3500 || bridge_init(&c, mem, sizeof mem) != -1 || bridge_ping() != -1);
    }
    int st = -1;
    waitpid(pid, &st, 0);
    T(WIFEXITED(st) && WEXITSTATUS(st) == 0, "bounded shutdown: %x", st);
}

/* ------------------------------------------------------------------ real bridge */
static uint8_t *read_file(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    rewind(f);
    uint8_t *p = malloc((size_t)len);
    *n = fread(p, 1, (size_t)len, f);
    fclose(f);
    return p;
}

static int port_open(int port) {
    int fd = mesh_tcp_connect("127.0.0.1", (uint16_t)port, 200);
    mesh_close(fd);
    return fd >= 0;
}

static pid_t bridge_spawn(void) {
    char port[8];
    snprintf(port, sizeof port, "%d", REAL_PORT);
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open("/tmp/wai_bridge_client_test_server.log", O_WRONLY | O_CREAT | O_APPEND, 0600);
        dup2(fd, 1);
        dup2(fd, 2);
        execl(BRIDGE_PY, BRIDGE_PY, BRIDGE_MAIN, "--host", "127.0.0.1", "--port", port, (char *)NULL);
        _exit(127);
    }
    double t0 = now_ms();
    while (now_ms() - t0 < 120000) {
        int st;
        if (port_open(REAL_PORT)) {
            printf("real bridge up after %.0f ms\n", now_ms() - t0);
            return pid;
        }
        if (waitpid(pid, &st, WNOHANG) == pid) return -1;
        sleep_ms(100);
    }
    return pid;
}

static void bridge_kill(pid_t pid) {
    kill(pid, SIGTERM);
    for (int i = 0; i < 200; i++) {
        if (waitpid(pid, NULL, WNOHANG) == pid) return;
        sleep_ms(100);
    }
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
}

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static void show(const char *what, int *ms, int n, const BridgeResult *r) {
    qsort(ms, (size_t)n, sizeof *ms, cmp_int);
    printf("  %-26s n=%-3d rtt p50=%d max=%d ms, engine=%d ms", what, n, ms[n / 2], ms[n - 1], r->engine_ms);
    if (r->job == BR_JOB_TOOL) printf(", tool=[%s] conf=%.4f abstained=%d", r->tool, (double)r->confidence, r->abstained);
    if (r->job == BR_JOB_ASR || r->job == BR_JOB_VLM) printf(", text=[%.90s]", r->text);
    if (r->job == BR_JOB_VLM) printf(", objects=[%.60s]", r->objects);
    printf("\n");
}

static void test_real(void) {
    BridgeResult r;
    size_t wn = 0, pn = 0;
    int ms[64];
    uint8_t *wav = read_file(FIXTURES "whistle_5s.wav", &wn), *png = read_file(FIXTURES "mirage_hud_640x480.png", &pn);
    T(wav && png && wn == 160044, "fixtures");
    if (!wav || !png) return;
    T(!port_open(REAL_PORT), "port %d must be free", REAL_PORT);
    pid_t pid = bridge_spawn();
    T(pid > 0, "bridge start");
    if (pid <= 0) return;
    size_t pcm_n = wn - 44;
    uint8_t *le = wav + 44, *be = malloc(pcm_n);
    for (size_t i = 0; i < pcm_n; i += 2) { be[i] = le[i + 1]; be[i + 1] = le[i]; }

    start(REAL_PORT);
    for (int i = 0; i < 50; i++) {
        T(bridge_ping() == 0 && wait_job(&r, 5000) == BR_DONE, "real ping: %s", r.error);
        ms[i] = r.rtt_ms;
    }
    show("ping", ms, 50, &r);
    char text_le[sizeof r.text] = "";
    for (int e = 0; e < 2; e++) {
        for (int i = 0; i < 5; i++) {
            T(bridge_asr(e ? be : le, pcm_n, 16000, 1, e) == 0 && wait_job(&r, 60000) == BR_DONE, "real asr: %s", r.error);
            ms[i] = r.rtt_ms;
        }
        show(e ? "asr 5 s, big-endian" : "asr 5 s, little-endian", ms, 5, &r);
        if (!e) strcpy(text_le, r.text);
        else T(!strcmp(text_le, r.text), "both byte orders give the same text");
    }
    size_t cn = 0;
    uint8_t *clip = read_file("/usr/share/sounds/alsa/Front_Left.wav", &cn);
    if (clip && cn > 44) {
        size_t n = (cn - 44) & ~(size_t)1;
        T(bridge_asr(clip + 44, n, 48000, 1, 0) == 0 && wait_job(&r, 60000) == BR_DONE && strcasestr(r.text, "left"),
          "speech clip: [%s] %s", r.text, r.error);
        ms[0] = r.rtt_ms;
        show("asr speech clip 48 kHz", ms, 1, &r);
    }
    free(clip);
    for (int i = 0; i < 3; i++) {
        T(bridge_vlm(png, pn, WMSH_IMG_PNG, 640, 480, WMSH_VLM_SCENE) == 0 && wait_job(&r, 70000) == BR_DONE &&
          strcasestr(r.text, "ONLINE"), "real vlm: [%s] %s", r.text, r.error);
        ms[i] = r.rtt_ms;
    }
    show("vlm png 640x480", ms, 3, &r);
    static uint8_t rgb[200 * 120 * 3];
    memset(rgb, 255, sizeof rgb);
    T(bridge_vlm(rgb, sizeof rgb, WMSH_IMG_RGB24, 200, 120, WMSH_VLM_OCR) == 0 && wait_job(&r, 70000) == BR_DONE,
      "real chunked vlm: %s", r.error);
    T(bridge_vlm(png, pn, WMSH_IMG_PNG, 64, 48, WMSH_VLM_OCR) == 0 && wait_job(&r, 70000) == BR_FAILED &&
      strstr(r.error, "dimensions"), "real error text: %s", r.error);
    for (int i = 0; i < 5; i++) {
        T(bridge_tool("Set a timer for 10 minutes", SCHEMA, -1.0f) == 0 && wait_job(&r, 60000) == BR_DONE &&
          !strcmp(r.tool, "set_timer") && !r.abstained && r.confidence >= 0.75f, "tool accept: [%s] %s", r.tool, r.error);
        ms[i] = r.rtt_ms;
    }
    show("tool accept (20 layers)", ms, 5, &r);
    for (int i = 0; i < 3; i++) {
        T(bridge_tool("asdf qwer", SCHEMA, -1.0f) == 0 && wait_job(&r, 60000) == BR_DONE && !r.tool[0] && r.abstained,
          "tool abstain: [%s] %s", r.tool, r.error);
        ms[i] = r.rtt_ms;
    }
    show("tool abstain (20 layers)", ms, 3, &r);

    T(bridge_vlm(png, pn, WMSH_IMG_PNG, 640, 480, WMSH_VLM_SCENE) == 0, "queue slow job");
    sleep_ms(150);
    T(bridge_poll(NULL) == BR_BUSY, "slow job is running");
    double t0 = now_ms();
    bridge_cancel();
    T(wait_job(&r, 5000) == BR_FAILED && !strcmp(r.error, "Cancelled"), "cancel slow job: %s", r.error);
    printf("  cancel during VLM: %.1f ms\n", now_ms() - t0);
    T(bridge_ping() == 0 && wait_job(&r, 5000) == BR_DONE, "ping after cancel: %s", r.error);

    bridge_kill(pid);
    T(bridge_ping() == 0 && wait_job(&r, 5000) == BR_FAILED && !bridge_online(), "bridge stopped: %s", r.error);
    pid = bridge_spawn();
    T(pid > 0, "bridge restart");
    T(bridge_ping() == 0 && wait_job(&r, 5000) == BR_DONE && bridge_online(), "ping after restart: %s", r.error);
    if (pid > 0) {                                 // restart between two jobs: the stale connection is replaced silently
        bridge_kill(pid);
        pid = bridge_spawn();
        T(pid > 0 && bridge_asr(le, pcm_n, 16000, 1, 0) == 0 && wait_job(&r, 60000) == BR_DONE,
          "job on a stale connection: %s", r.error);
        printf("  asr over a stale connection: rtt %d ms\n", r.rtt_ms);
    }
    bridge_shutdown();
    if (pid > 0) bridge_kill(pid);
    free(be);
    free(wav);
    free(png);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_stuck_shutdown();
    test_json();
    test_config();
    test_fake();
    test_offline_cases();
    if (argc < 2 || strcmp(argv[1], "--offline")) test_real();
    printf("worst bridge_poll call: %.3f ms\n", worst_poll_ms);
    printf("%s: %d passed, %d failed\n", failed ? "FAIL" : "PASS", passed, failed);
    return failed != 0;
}
