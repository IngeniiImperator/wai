// Ephemeral sd:/-only Passive FTP Responder (ftpii-sd).
// Clean-room single-client RFC 959 PASV server for libogc 3.2.x without NAND/OTP/SEEPROM/DVD/USB.
// Polls passive accept concurrently with control-socket reads (required by Wii IOS /dev/net/ip/top
// + Python ftplib), uses 16 KiB IOS-safe socket chunks with 4 MiB MEM2 staging for SITE PUTAT,
// constant-time session password check, RFC 6234 SITE SHA256, and pinned passive port ring 21210..21229.

#ifndef __wii__
#define _DEFAULT_SOURCE
#endif

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __wii__
#include <fat.h>
#include <gccore.h>
#include <network.h>
#include <wiiuse/wpad.h>
#else
#include <sys/socket.h>
#endif

#define CTRL_PORT 2121
#define PASV_PORT_MIN 21210
#define PASV_PORT_MAX 21229
#define FILE_BUF_SZ 32768
#define STAGE_BUF_SZ (4U * 1024U * 1024U)
#define NET_CHUNK_INIT 16384
#define NET_CHUNK_FALLBACK 4096

static unsigned char *g_stage_buf = NULL;

#ifdef __wii__
static volatile int g_stop = 0, g_poweroff = 0;
static void on_reset(u32 irq, void *ctx) { (void)irq; (void)ctx; g_stop = 1; }
static void on_power(void) { g_poweroff = 1; g_stop = 1; }
static void on_wpad_power(s32 chan) { (void)chan; g_poweroff = 1; g_stop = 1; }
static int have_loader_stub(void) {
    return *(volatile u32 *)0x80001804 == 0x53545542U && *(volatile u32 *)0x80001808 == 0x48415858U;
}
static void poll_controllers(void) {
    static unsigned int tick = 0;
    if ((++tick & 15U) != 0U) return;
    WPAD_ScanPads();
    PAD_ScanPads();
    if ((WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) || (PAD_ButtonsDown(0) & PAD_BUTTON_START)) {
        g_stop = 1;
    }
}
#else
static volatile int g_stop = 0;
static void poll_controllers(void) {}
#endif

// Unified thin socket layer: native libogc net_* on Wii, POSIX sockets on host selftest.
static int x_socket_tcp(void) {
#ifdef __wii__
    return net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
#else
    int s = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (s >= 0) {
        int opt = 1;
        (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    }
    return s;
#endif
}

static void x_set_nonblock(int s, int nonblock) {
#ifdef __wii__
    s32 fl = net_fcntl(s, F_GETFL, 0);
    if (fl >= 0) (void)net_fcntl(s, F_SETFL, nonblock ? (fl | 4) : (fl & ~4));
#else
    int fl = fcntl(s, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(s, F_SETFL, nonblock ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
#endif
}

static int x_bind_listen(int s, uint16_t port, int backlog) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
#ifdef __wii__
    if (net_bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) return -1;
    if (net_listen(s, (u32)backlog) < 0) return -1;
#else
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) return -1;
    if (listen(s, backlog) < 0) return -1;
#endif
    return 0;
}

static int x_accept_nb(int s, struct sockaddr_in *cli) {
    memset(cli, 0, sizeof(*cli));
    socklen_t clen = sizeof(*cli);
#ifdef __wii__
    s32 r = net_accept(s, (struct sockaddr *)cli, &clen);
    if (r == -EAGAIN || r == -EWOULDBLOCK) return -2;
    return (r < 0) ? -1 : (int)r;
#else
    int r = accept(s, (struct sockaddr *)cli, &clen);
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return -2;
    return (r < 0) ? -1 : r;
#endif
}

static ssize_t x_recv_nb(int s, void *buf, size_t len) {
#ifdef __wii__
    s32 r = net_read(s, buf, (s32)len);
    if (r == -EAGAIN || r == -EWOULDBLOCK) return -2;
    return (r < 0) ? -1 : (ssize_t)r;
#else
    ssize_t r = recv(s, buf, len, 0);
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return -2;
    return (r < 0) ? -1 : r;
#endif
}

static void x_close(int s) {
    if (s < 0) return;
#ifdef __wii__
    x_set_nonblock(s, 0);
    net_close(s);
#else
    close(s);
#endif
}

static size_t g_net_chunk = NET_CHUNK_INIT;

// Endian-independent RFC 6234 SHA-256 for on-console SD readback verification.
typedef struct {
    uint32_t state[8];
    uint64_t bitcount;
    uint8_t buf[64];
    size_t buflen;
} Sha256Ctx;

static const uint32_t K256[64] = {
    0x428a2f98U,0x71374491U,0xb5c0fbcfU,0xe9b5dba5U,0x3956c25bU,0x59f111f1U,0x923f82a4U,0xab1c5ed5U,
    0xd807aa98U,0x12835b01U,0x243185beU,0x550c7dc3U,0x72be5d74U,0x80deb1feU,0x9bdc06a7U,0xc19bf174U,
    0xe49b69c1U,0xefbe4786U,0x0fc19dc6U,0x240ca1ccU,0x2de92c6fU,0x4a7484aaU,0x5cb0a9dcU,0x76f988daU,
    0x983e5152U,0xa831c66dU,0xb00327c8U,0xbf597fc7U,0xc6e00bf3U,0xd5a79147U,0x06ca6351U,0x14292967U,
    0x27b70a85U,0x2e1b2138U,0x4d2c6dfcU,0x53380d13U,0x650a7354U,0x766a0abbU,0x81c2c92eU,0x92722c85U,
    0xa2bfe8a1U,0xa81a664bU,0xc24b8b70U,0xc76c51a3U,0xd192e819U,0xd6990624U,0xf40e3585U,0x106aa070U,
    0x19a4c116U,0x1e376c08U,0x2748774cU,0x34b0bcb5U,0x391c0cb3U,0x4ed8aa4aU,0x5b9cca4fU,0x682e6ff3U,
    0x748f82eeU,0x78a5636fU,0x84c87814U,0x8cc70208U,0x90befffaU,0xa4506cebU,0xbef9a3f7U,0xc67178f2U
};

static uint32_t rotr32(uint32_t x, unsigned int n) { return (x >> n) | (x << (32U - n)); }

static void sha256_block(Sha256Ctx *c, const uint8_t blk[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) |
               ((uint32_t)blk[i * 4 + 2] << 8) | (uint32_t)blk[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->state[0], b = c->state[1], d0 = c->state[2], d = c->state[3];
    uint32_t e = c->state[4], f = c->state[5], g = c->state[6], h = c->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + K256[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & d0) ^ (b & d0);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = d0; d0 = b; b = a; a = t1 + t2;
    }
    c->state[0] += a; c->state[1] += b; c->state[2] += d0; c->state[3] += d;
    c->state[4] += e; c->state[5] += f; c->state[6] += g;  c->state[7] += h;
}

static void sha256_init(Sha256Ctx *c) {
    c->state[0] = 0x6a09e667U; c->state[1] = 0xbb67ae85U;
    c->state[2] = 0x3c6ef372U; c->state[3] = 0xa54ff53aU;
    c->state[4] = 0x510e527fU; c->state[5] = 0x9b05688cU;
    c->state[6] = 0x1f83d9abU; c->state[7] = 0x5be0cd19U;
    c->bitcount = 0;
    c->buflen = 0;
}

static void sha256_update(Sha256Ctx *c, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    c->bitcount += (uint64_t)len * 8ULL;
    while (len > 0) {
        size_t take = 64U - c->buflen;
        if (take > len) take = len;
        memcpy(c->buf + c->buflen, p, take);
        c->buflen += take;
        p += take;
        len -= take;
        if (c->buflen == 64U) {
            sha256_block(c, c->buf);
            c->buflen = 0;
        }
    }
}

static void sha256_final_hex(Sha256Ctx *c, char out_hex[65]) {
    c->buf[c->buflen++] = 0x80U;
    if (c->buflen > 56U) {
        while (c->buflen < 64U) c->buf[c->buflen++] = 0;
        sha256_block(c, c->buf);
        c->buflen = 0;
    }
    while (c->buflen < 56U) c->buf[c->buflen++] = 0;
    for (int i = 0; i < 8; i++) {
        c->buf[56 + i] = (uint8_t)((c->bitcount >> ((7 - i) * 8)) & 0xffU);
    }
    sha256_block(c, c->buf);
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++) {
        uint32_t v = c->state[i];
        for (int j = 0; j < 8; j++) {
            out_hex[i * 8 + j] = hex[(v >> ((7 - j) * 4)) & 0xfU];
        }
    }
    out_hex[64] = '\0';
}

// Blocking send_all matching joedj/ftpii/source/net.c:105 (avoids IOS non-blocking partial-queue duplication).
static int send_all(int fd, const void *buf, size_t len) {
    const char *p = (const char *)buf;
    size_t rem = len;
    int rc = 0;
    x_set_nonblock(fd, 0);
    while (rem > 0 && !g_stop) {
        size_t chunk = rem > g_net_chunk ? g_net_chunk : rem;
#ifdef __wii__
        s32 n = net_write(fd, p, (s32)chunk);
        if (n == -EINVAL && g_net_chunk > NET_CHUNK_FALLBACK) {
            g_net_chunk = NET_CHUNK_FALLBACK;
            continue;
        }
        if (n <= 0) { rc = -1; break; }
#else
        ssize_t n = send(fd, p, chunk, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { rc = -1; break; }
#endif
        p += (size_t)n;
        rem -= (size_t)n;
        poll_controllers();
    }
    x_set_nonblock(fd, 1);
    return (rc == 0 && rem == 0) ? 0 : -1;
}

static int ct_streq(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    size_t mx = la > lb ? la : lb;
    unsigned char diff = (unsigned char)(la ^ lb);
    for (size_t i = 0; i < mx; i++) {
        unsigned char ca = i < la ? (unsigned char)a[i] : 0;
        unsigned char cb = i < lb ? (unsigned char)b[i] : 0;
        diff |= (unsigned char)(ca ^ cb);
    }
    return diff == 0;
}

static int reply_fmt(int fd, int code, const char *msg) {
    char line[512];
    int n = snprintf(line, sizeof(line), "%d %s\r\n", code, msg);
    if (n <= 0 || (size_t)n >= sizeof(line)) return -1;
    return send_all(fd, line, (size_t)n);
}

static int resolve_safe_path(const char *root_prefix, const char *cwd, const char *arg,
                             char *out_virt, size_t vcap, char *out_fs, size_t fcap) {
    if (!arg) arg = "";
    if (strchr(arg, '\\') || strchr(arg, ':') || strstr(arg, "..")) return -1;

    char combined[512];
    if (arg[0] == '/') {
        snprintf(combined, sizeof(combined), "%s", arg);
    } else if (arg[0] == '\0' || strcmp(arg, ".") == 0) {
        snprintf(combined, sizeof(combined), "%s", cwd);
    } else if (strcmp(cwd, "/") == 0) {
        snprintf(combined, sizeof(combined), "/%s", arg);
    } else {
        snprintf(combined, sizeof(combined), "%s/%s", cwd, arg);
    }

    if (strstr(combined, "..")) return -1;

    char norm[512];
    size_t j = 0;
    for (size_t i = 0; combined[i] && j + 1 < sizeof(norm); i++) {
        if (combined[i] == '/' && j > 0 && norm[j - 1] == '/') continue;
        norm[j++] = combined[i];
    }
    if (j == 0) norm[j++] = '/';
    while (j > 1 && norm[j - 1] == '/') j--;
    norm[j] = '\0';

    snprintf(out_virt, vcap, "%s", norm);
    if (strcmp(norm, "/") == 0) {
        snprintf(out_fs, fcap, "%s/", root_prefix);
    } else {
        snprintf(out_fs, fcap, "%s%s", root_prefix, norm);
    }
    return 0;
}

static int open_pasv_listener(uint16_t *next_port, uint16_t *bound_port) {
    for (int tries = 0; tries <= (PASV_PORT_MAX - PASV_PORT_MIN); tries++) {
        uint16_t p = *next_port;
        *next_port = (p >= PASV_PORT_MAX) ? PASV_PORT_MIN : (uint16_t)(p + 1);

        int s = x_socket_tcp();
        if (s < 0) return -1;
        x_set_nonblock(s, 1);
        if (x_bind_listen(s, p, 2) == 0) {
            *bound_port = p;
            return s;
        }
        x_close(s);
    }
    return -1;
}

static void pump_pasv_accept(int *pasv_listen_fd, int *pasv_data_fd) {
    if (*pasv_listen_fd >= 0 && *pasv_data_fd < 0) {
        struct sockaddr_in dcli;
        int dfd = x_accept_nb(*pasv_listen_fd, &dcli);
        if (dfd >= 0) {
            x_set_nonblock(dfd, 1);
            *pasv_data_fd = dfd;
            x_close(*pasv_listen_fd);
            *pasv_listen_fd = -1;
        }
    }
}

static int wait_pasv_data_fd(int *pasv_listen_fd, int *pasv_data_fd) {
    int waited_us = 0;
    while (!g_stop && *pasv_data_fd < 0 && *pasv_listen_fd >= 0 && waited_us < 20000000) {
        pump_pasv_accept(pasv_listen_fd, pasv_data_fd);
        if (*pasv_data_fd >= 0) break;
        poll_controllers();
        usleep(1000);
        waited_us += 1000;
    }
    if (*pasv_listen_fd >= 0) {
        x_close(*pasv_listen_fd);
        *pasv_listen_fd = -1;
    }
    int dfd = *pasv_data_fd;
    *pasv_data_fd = -1;
    return dfd;
}

static void cleanup_pasv(int *pasv_listen_fd, int *pasv_data_fd) {
    if (*pasv_data_fd >= 0) { x_close(*pasv_data_fd); *pasv_data_fd = -1; }
    if (*pasv_listen_fd >= 0) { x_close(*pasv_listen_fd); *pasv_listen_fd = -1; }
}

// Non-blocking control-line reader that concurrently pumps PASV accept while waiting for STOR/RETR.
static int read_ftp_line(int cfd, char *line, size_t cap, int *pasv_listen_fd, int *pasv_data_fd) {
    size_t pos = 0;
    int idle_us = 0;
    while (!g_stop && pos + 1 < cap) {
        pump_pasv_accept(pasv_listen_fd, pasv_data_fd);
        char ch = 0;
        ssize_t n = x_recv_nb(cfd, &ch, 1);
        if (n == -2) {
            poll_controllers();
            usleep(1000);
            idle_us += 1000;
            if (idle_us > 120000000) return -1;
            continue;
        }
        if (n <= 0) return -1;
        idle_us = 0;
        if (ch == '\r') continue;
        if (ch == '\n') {
            line[pos] = '\0';
            return (int)pos;
        }
        line[pos++] = ch;
    }
    line[cap - 1] = '\0';
    return -1;
}

static int handle_client(int cfd, const char *expected_pass, const char *root_prefix,
                         unsigned int ip_parts[4], uint16_t *next_pasv_port, int *out_site_exit) {
    int authed = 0, got_user = 0;
    int pasv_listen_fd = -1;
    int pasv_data_fd = -1;
    char cwd[256] = "/";
    static unsigned char fbuf[FILE_BUF_SZ];

    if (reply_fmt(cfd, 220, "ftpii-sd ready (sd-only, non-blocking PASV)") < 0) return -1;

    char line[512];
    while (!g_stop && read_ftp_line(cfd, line, sizeof(line), &pasv_listen_fd, &pasv_data_fd) >= 0) {
        char *sp = strchr(line, ' ');
        char *arg = "";
        if (sp) {
            *sp = '\0';
            arg = sp + 1;
            while (*arg == ' ') arg++;
        }

        if (strcasecmp(line, "QUIT") == 0) {
            reply_fmt(cfd, 221, "Goodbye.");
            break;
        }
        if (strcasecmp(line, "USER") == 0) {
            got_user = 1;
            authed = 0;
            reply_fmt(cfd, 331, "Password required.");
            continue;
        }
        if (strcasecmp(line, "PASS") == 0) {
            if (got_user && ct_streq(arg, expected_pass)) {
                authed = 1;
                reply_fmt(cfd, 230, "Authenticated.");
            } else {
                authed = 0;
                reply_fmt(cfd, 530, "Authentication failed.");
            }
            continue;
        }
        if (strcasecmp(line, "FEAT") == 0) {
            reply_fmt(cfd, 211, "End");
            continue;
        }
        if (!authed) {
            reply_fmt(cfd, 530, "Please login with USER and PASS.");
            continue;
        }

        if (strcasecmp(line, "SYST") == 0) {
            reply_fmt(cfd, 215, "UNIX Type: L8");
        } else if (strcasecmp(line, "NOOP") == 0) {
            reply_fmt(cfd, 200, "OK");
        } else if (strcasecmp(line, "TYPE") == 0) {
            reply_fmt(cfd, 200, "Type set to binary.");
        } else if (strcasecmp(line, "PWD") == 0 || strcasecmp(line, "XPWD") == 0) {
            char msg[300];
            snprintf(msg, sizeof(msg), "\"%s\" is current directory.", cwd);
            reply_fmt(cfd, 257, msg);
        } else if (strcasecmp(line, "CWD") == 0) {
            char vpath[256], fspath[512];
            struct stat st;
            if (resolve_safe_path(root_prefix, cwd, arg, vpath, sizeof(vpath), fspath, sizeof(fspath)) == 0 &&
                stat(fspath, &st) == 0 && S_ISDIR(st.st_mode)) {
                snprintf(cwd, sizeof(cwd), "%s", vpath);
                reply_fmt(cfd, 250, "CWD successful.");
            } else {
                reply_fmt(cfd, 550, "Directory not found or denied.");
            }
        } else if (strcasecmp(line, "MKD") == 0 || strcasecmp(line, "XMKD") == 0) {
            char vpath[256], fspath[512];
            if (resolve_safe_path(root_prefix, cwd, arg, vpath, sizeof(vpath), fspath, sizeof(fspath)) == 0 &&
                (mkdir(fspath, 0777) == 0 || errno == EEXIST)) {
                char msg[300];
                snprintf(msg, sizeof(msg), "\"%s\" directory ready.", vpath);
                reply_fmt(cfd, 257, msg);
            } else {
                reply_fmt(cfd, 550, "MKD failed.");
            }
        } else if (strcasecmp(line, "DELE") == 0) {
            char vpath[256], fspath[512];
            if (resolve_safe_path(root_prefix, cwd, arg, vpath, sizeof(vpath), fspath, sizeof(fspath)) == 0 &&
                remove(fspath) == 0) {
                reply_fmt(cfd, 250, "File removed.");
            } else {
                reply_fmt(cfd, 550, "DELE failed.");
            }
        } else if (strcasecmp(line, "SIZE") == 0) {
            char vpath[256], fspath[512];
            struct stat st;
            if (resolve_safe_path(root_prefix, cwd, arg, vpath, sizeof(vpath), fspath, sizeof(fspath)) == 0 &&
                stat(fspath, &st) == 0 && S_ISREG(st.st_mode)) {
                char msg[64];
                snprintf(msg, sizeof(msg), "%llu", (unsigned long long)st.st_size);
                reply_fmt(cfd, 213, msg);
            } else {
                reply_fmt(cfd, 550, "SIZE unavailable.");
            }
        } else if (strcasecmp(line, "PASV") == 0) {
            cleanup_pasv(&pasv_listen_fd, &pasv_data_fd);
            uint16_t pport = 0;
            pasv_listen_fd = open_pasv_listener(next_pasv_port, &pport);
            if (pasv_listen_fd < 0) {
                reply_fmt(cfd, 425, "Cannot open passive listener.");
            } else {
                char msg[128];
                snprintf(msg, sizeof(msg), "Entering Passive Mode (%u,%u,%u,%u,%u,%u).",
                         ip_parts[0], ip_parts[1], ip_parts[2], ip_parts[3],
                         (unsigned)(pport >> 8) & 0xffU, (unsigned)pport & 0xffU);
                reply_fmt(cfd, 227, msg);
            }
        } else if (strcasecmp(line, "STOR") == 0) {
            char vpath[256], fspath[512];
            if (pasv_listen_fd < 0 && pasv_data_fd < 0) {
                reply_fmt(cfd, 425, "Use PASV first.");
            } else if (resolve_safe_path(root_prefix, cwd, arg, vpath, sizeof(vpath), fspath, sizeof(fspath)) != 0) {
                cleanup_pasv(&pasv_listen_fd, &pasv_data_fd);
                reply_fmt(cfd, 550, "Invalid path.");
            } else {
                FILE *f = fopen(fspath, "wb");
                if (!f) {
                    cleanup_pasv(&pasv_listen_fd, &pasv_data_fd);
                    reply_fmt(cfd, 550, "Cannot open file for write.");
                } else {
                    setvbuf(f, NULL, _IOFBF, FILE_BUF_SZ);
                    reply_fmt(cfd, 150, "Opening binary data connection.");
                    int dfd = wait_pasv_data_fd(&pasv_listen_fd, &pasv_data_fd);
                    if (dfd < 0) {
                        fclose(f);
                        reply_fmt(cfd, 425, "Data accept failed.");
                    } else {
                        int ok = 1;
                        size_t total = 0;
                        int idle_us = 0;
                        while (!g_stop) {
                            ssize_t r = x_recv_nb(dfd, fbuf, g_net_chunk);
                            if (r == -2) {
                                poll_controllers();
                                usleep(500);
                                idle_us += 500;
                                if (idle_us > 30000000) { ok = 0; break; }
                                continue;
                            }
                            if (r < 0) { ok = 0; break; }
                            if (r == 0) break;
                            idle_us = 0;
                            if (fwrite(fbuf, 1, (size_t)r, f) != (size_t)r) { ok = 0; break; }
                            total += (size_t)r;
                        }
                        if (fflush(f) != 0) ok = 0;
                        if (fclose(f) != 0) ok = 0;
                        x_close(dfd);
                        printf("STOR %s (%lu bytes) -> %s\n", vpath, (unsigned long)total, ok ? "ok" : "ERR");
                        reply_fmt(cfd, ok ? 226 : 550, ok ? "Transfer complete." : "Write error.");
                    }
                }
            }
        } else if (strcasecmp(line, "RETR") == 0) {
            char vpath[256], fspath[512];
            if (pasv_listen_fd < 0 && pasv_data_fd < 0) {
                reply_fmt(cfd, 425, "Use PASV first.");
            } else if (resolve_safe_path(root_prefix, cwd, arg, vpath, sizeof(vpath), fspath, sizeof(fspath)) != 0) {
                cleanup_pasv(&pasv_listen_fd, &pasv_data_fd);
                reply_fmt(cfd, 550, "Invalid path.");
            } else {
                FILE *f = fopen(fspath, "rb");
                if (!f) {
                    cleanup_pasv(&pasv_listen_fd, &pasv_data_fd);
                    reply_fmt(cfd, 550, "File not found.");
                } else {
                    setvbuf(f, NULL, _IOFBF, FILE_BUF_SZ);
                    reply_fmt(cfd, 150, "Opening binary data connection.");
                    int dfd = wait_pasv_data_fd(&pasv_listen_fd, &pasv_data_fd);
                    if (dfd < 0) {
                        fclose(f);
                        reply_fmt(cfd, 425, "Data accept failed.");
                    } else {
                        int ok = 1;
                        size_t total = 0;
                        for (;;) {
                            size_t r = fread(fbuf, 1, sizeof(fbuf), f);
                            if (r == 0) {
                                if (ferror(f)) ok = 0;
                                break;
                            }
                            if (send_all(dfd, fbuf, r) < 0) { ok = 0; break; }
                            total += r;
                        }
                        fclose(f);
                        x_close(dfd);
                        printf("RETR %s (%lu bytes) -> %s\n", vpath, (unsigned long)total, ok ? "ok" : "ERR");
                        reply_fmt(cfd, ok ? 226 : 550, ok ? "Transfer complete." : "Read/send error.");
                    }
                }
            }
        } else if (strcasecmp(line, "LIST") == 0 || strcasecmp(line, "NLST") == 0) {
            char vpath[256], fspath[512];
            const char *target = (arg[0] && arg[0] != '-') ? arg : ".";
            if (pasv_listen_fd < 0 && pasv_data_fd < 0) {
                reply_fmt(cfd, 425, "Use PASV first.");
            } else if (resolve_safe_path(root_prefix, cwd, target, vpath, sizeof(vpath), fspath, sizeof(fspath)) != 0) {
                cleanup_pasv(&pasv_listen_fd, &pasv_data_fd);
                reply_fmt(cfd, 550, "Invalid path.");
            } else {
                DIR *d = opendir(fspath);
                if (!d) {
                    cleanup_pasv(&pasv_listen_fd, &pasv_data_fd);
                    reply_fmt(cfd, 550, "Cannot open directory.");
                } else {
                    reply_fmt(cfd, 150, "Opening directory list.");
                    int dfd = wait_pasv_data_fd(&pasv_listen_fd, &pasv_data_fd);
                    if (dfd >= 0) {
                        struct dirent *de;
                        while ((de = readdir(d)) != NULL) {
                            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                            char entry[320];
                            int elen = snprintf(entry, sizeof(entry), "%s\r\n", de->d_name);
                            if (elen > 0 && send_all(dfd, entry, (size_t)elen) < 0) break;
                        }
                        x_close(dfd);
                        reply_fmt(cfd, 226, "Directory send OK.");
                    } else {
                        reply_fmt(cfd, 425, "Data accept failed.");
                    }
                    closedir(d);
                }
            }
        } else if (strcasecmp(line, "SITE") == 0 && strcasecmp(arg, "EXIT") == 0) {
            *out_site_exit = 1;
            reply_fmt(cfd, 200, "Unmounting SD and exiting ftpii-sd.");
            break;
        } else if (strcasecmp(line, "SITE") == 0 && strncasecmp(arg, "PUT ", 4) == 0) {
            const char *p = arg + 4;
            while (*p == ' ') p++;
            char *endp = NULL;
            unsigned long long nbytes = (*p >= '0' && *p <= '9') ? strtoull(p, &endp, 10) : 0ULL;
            if (*p < '0' || *p > '9' || !endp || *endp != ' ' || nbytes > (512ULL << 20)) {
                reply_fmt(cfd, 501, "Usage: SITE PUT <bytes<=536870912> <path>");
            } else {
                const char *rpath = endp + 1;
                while (*rpath == ' ') rpath++;
                char vpath[256], fspath[512];
                if (resolve_safe_path(root_prefix, cwd, rpath, vpath, sizeof(vpath), fspath, sizeof(fspath)) != 0) {
                    reply_fmt(cfd, 550, "Invalid path.");
                } else {
                    FILE *f = fopen(fspath, "wb");
                    if (!f) {
                        reply_fmt(cfd, 550, "Cannot open file for write.");
                    } else {
                        setvbuf(f, NULL, _IOFBF, FILE_BUF_SZ);
                        char msg150[96];
                        snprintf(msg150, sizeof(msg150), "Ready for %llu bytes.", nbytes);
                        if (reply_fmt(cfd, 150, msg150) < 0) {
                            fclose(f);
                            break;
                        }
                        unsigned long long rem = nbytes;
                        int ok = 1, net_dead = 0, idle_us = 0;
                        while (rem > 0 && !g_stop) {
                            size_t want = rem > (unsigned long long)g_net_chunk ? g_net_chunk : (size_t)rem;
                            ssize_t r = x_recv_nb(cfd, fbuf, want);
                            if (r == -2) {
                                poll_controllers();
                                usleep(500);
                                idle_us += 500;
                                if (idle_us > 45000000) { ok = 0; net_dead = 1; break; }
                                continue;
                            }
                            if (r <= 0) { ok = 0; net_dead = 1; break; }
                            idle_us = 0;
                            if (ok && fwrite(fbuf, 1, (size_t)r, f) != (size_t)r) ok = 0;
                            rem -= (unsigned long long)r;
                        }
                        if (fflush(f) != 0) ok = 0;
                        if (fclose(f) != 0) ok = 0;
                        if (net_dead || g_stop) break;
                        printf("SITE PUT %s (%llu bytes) -> %s\n", vpath, nbytes, ok ? "ok" : "ERR");
                        reply_fmt(cfd, ok ? 226 : 550, ok ? "Transfer complete." : "Write error.");
                    }
                }
            }
        } else if (strcasecmp(line, "SITE") == 0 && strncasecmp(arg, "GET ", 4) == 0) {
            const char *rpath = arg + 4;
            while (*rpath == ' ') rpath++;
            char vpath[256], fspath[512];
            struct stat st;
            if (resolve_safe_path(root_prefix, cwd, rpath, vpath, sizeof(vpath), fspath, sizeof(fspath)) != 0) {
                reply_fmt(cfd, 550, "Invalid path.");
            } else if (stat(fspath, &st) != 0 || !S_ISREG(st.st_mode)) {
                reply_fmt(cfd, 550, "File not found.");
            } else {
                FILE *f = fopen(fspath, "rb");
                if (!f) {
                    reply_fmt(cfd, 550, "Cannot open file for read.");
                } else {
                    setvbuf(f, NULL, _IOFBF, FILE_BUF_SZ);
                    unsigned long long expected = (unsigned long long)st.st_size;
                    char msg150[96];
                    snprintf(msg150, sizeof(msg150), "SIZE %llu", expected);
                    if (reply_fmt(cfd, 150, msg150) < 0) {
                        fclose(f);
                        break;
                    }
                    unsigned long long rem = expected;
                    int ok = 1;
                    while (rem > 0 && !g_stop) {
                        size_t want = rem > sizeof(fbuf) ? sizeof(fbuf) : (size_t)rem;
                        size_t r = fread(fbuf, 1, want, f);
                        if (r == 0) { ok = 0; break; }
                        if (send_all(cfd, fbuf, r) < 0) { ok = 0; break; }
                        rem -= (unsigned long long)r;
                    }
                    fclose(f);
                    if (!ok || g_stop) break;
                    printf("SITE GET %s (%llu bytes) -> ok\n", vpath, expected);
                    reply_fmt(cfd, 226, "Transfer complete.");
                }
            }
        } else if (strcasecmp(line, "SITE") == 0 && strncasecmp(arg, "SHA256 ", 7) == 0) {
            const char *rpath = arg + 7;
            while (*rpath == ' ') rpath++;
            char vpath[256], fspath[512];
            struct stat st;
            if (resolve_safe_path(root_prefix, cwd, rpath, vpath, sizeof(vpath), fspath, sizeof(fspath)) != 0) {
                reply_fmt(cfd, 550, "Invalid path.");
            } else if (stat(fspath, &st) != 0 || !S_ISREG(st.st_mode)) {
                reply_fmt(cfd, 550, "File not found.");
            } else {
                FILE *f = fopen(fspath, "rb");
                if (!f) {
                    reply_fmt(cfd, 550, "Cannot open file for read.");
                } else {
                    setvbuf(f, NULL, _IOFBF, FILE_BUF_SZ);
                    Sha256Ctx ctx;
                    sha256_init(&ctx);
                    unsigned long long total = 0;
                    int ok = 1;
                    for (;;) {
                        size_t r = fread(fbuf, 1, sizeof(fbuf), f);
                        if (r == 0) {
                            if (ferror(f)) ok = 0;
                            break;
                        }
                        sha256_update(&ctx, fbuf, r);
                        total += (unsigned long long)r;
                        poll_controllers();
                    }
                    fclose(f);
                    if (!ok) {
                        reply_fmt(cfd, 550, "Read error during SHA256.");
                    } else {
                        char hex64[65], msg213[128];
                        sha256_final_hex(&ctx, hex64);
                        snprintf(msg213, sizeof(msg213), "%llu %s", total, hex64);
                        printf("SITE SHA256 %s -> %llu B %s\n", vpath, total, hex64);
                        reply_fmt(cfd, 213, msg213);
                    }
                }
            }
        } else if (strcasecmp(line, "SITE") == 0 && strncasecmp(arg, "PUTAT ", 6) == 0) {
            const char *p = arg + 6;
            while (*p == ' ') p++;
            char *end1 = NULL, *end2 = NULL;
            unsigned long long offset = (*p >= '0' && *p <= '9') ? strtoull(p, &end1, 10) : 0ULL;
            const char *p2 = (end1 && *end1 == ' ') ? (end1 + 1) : "";
            unsigned long long nbytes = (*p2 >= '0' && *p2 <= '9') ? strtoull(p2, &end2, 10) : 0ULL;
            if (*p < '0' || *p > '9' || *p2 < '0' || *p2 > '9' ||
                !end1 || *end1 != ' ' || !end2 || *end2 != ' ' ||
                nbytes > (unsigned long long)STAGE_BUF_SZ || offset > 0x7fffffffULL - nbytes || !g_stage_buf) {
                reply_fmt(cfd, 501, "Usage: SITE PUTAT <offset<=2GiB> <bytes<=4194304> <path>");
            } else {
                const char *rpath = end2 + 1;
                while (*rpath == ' ') rpath++;
                char vpath[256], fspath[512];
                if (resolve_safe_path(root_prefix, cwd, rpath, vpath, sizeof(vpath), fspath, sizeof(fspath)) != 0) {
                    reply_fmt(cfd, 550, "Invalid path.");
                } else {
                    char msg150[96];
                    snprintf(msg150, sizeof(msg150), "Ready for %llu bytes at %llu.", nbytes, offset);
                    if (reply_fmt(cfd, 150, msg150) < 0) break;

                    // Receive entire chunk directly into MEM2 RAM (zero SD write stalls during TCP recv).
                    size_t got = 0;
                    int net_dead = 0, idle_us = 0;
                    while (got < (size_t)nbytes && !g_stop) {
                        size_t rem = (size_t)nbytes - got;
                        size_t want = rem > 32768U ? 32768U : rem;
                        ssize_t r = x_recv_nb(cfd, g_stage_buf + got, want);
                        if (r == -2) {
                            poll_controllers();
                            usleep(250);
                            idle_us += 250;
                            if (idle_us > 45000000) { net_dead = 1; break; }
                            continue;
                        }
                        if (r <= 0) { net_dead = 1; break; }
                        idle_us = 0;
                        got += (size_t)r;
                    }
                    if (net_dead || g_stop) break;

                    FILE *f = fopen(fspath, offset == 0ULL ? "wb" : "r+b");
                    if (!f && offset > 0ULL) f = fopen(fspath, "wb");
                    int ok = (f != NULL);
                    if (f) {
                        if (offset > 0ULL && fseek(f, (long)offset, SEEK_SET) != 0) ok = 0;
                        if (ok && nbytes > 0ULL && fwrite(g_stage_buf, 1, (size_t)nbytes, f) != (size_t)nbytes) ok = 0;
                        if (fflush(f) != 0) ok = 0;
                        if (fclose(f) != 0) ok = 0;
                    }
                    printf("SITE PUTAT %s @%llu (+%llu B) -> %s\n", vpath, offset, nbytes, ok ? "ok" : "ERR");
                    reply_fmt(cfd, ok ? 226 : 550, ok ? "Chunk written." : "SD write error.");
                }
            }
        } else {
            reply_fmt(cfd, 502, "Command not implemented.");
        }
    }

    cleanup_pasv(&pasv_listen_fd, &pasv_data_fd);
    return 0;
}

int main(int argc, char **argv) {
#ifdef __wii__
    VIDEO_Init();
    WPAD_Init();
    PAD_Init();
    SYS_SetResetCallback(on_reset);
    SYS_SetPowerCallback(on_power);
    WPAD_SetPowerButtonCallback(on_wpad_power);

    GXRModeObj *rmode = VIDEO_GetPreferredMode(NULL);
    void *xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    console_init(xfb, 20, 20, rmode->fbWidth, rmode->xfbHeight, rmode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(rmode);
    VIDEO_SetNextFramebuffer(xfb);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
    printf("\x1b[2;0H");
#endif

    printf("=== Ephemeral SD-Only Passive FTP Responder (ftpii-sd) ===\n");
#ifdef __wii__
    {
        uintptr_t lo = ((uintptr_t)SYS_GetArena2Lo() + 31U) & ~(uintptr_t)31U;
        uintptr_t hi = (uintptr_t)SYS_GetArena2Hi();
        if (hi > lo && (hi - lo) >= STAGE_BUF_SZ) {
            g_stage_buf = (unsigned char *)lo;
            SYS_SetArena2Lo((void *)(lo + STAGE_BUF_SZ));
        }
    }
    int arg_base = (argc >= 1 && argv[0] &&
                    (strstr(argv[0], ".dol") != NULL || strstr(argv[0], ".elf") != NULL)) ? 1 : 0;
#else
    g_stage_buf = (unsigned char *)malloc(STAGE_BUF_SZ);
    int arg_base = 1;
#endif
    if (argc <= arg_base || !argv[arg_base] || strlen(argv[arg_base]) < 8) {
        printf("REFUSED: session password (>=8 chars) required in first user arg.\n");
#ifdef __wii__
        for (int i = 0; i < 180; i++) VIDEO_WaitVSync();
        if (have_loader_stub()) exit(0);
#endif
        return 1;
    }
    const char *session_pass = argv[arg_base];

    unsigned int ip_parts[4] = {127, 0, 0, 1};
#ifdef __wii__
    const char *root_prefix = "sd:";
    if (!fatInitDefault()) {
        printf("ERROR: fatInitDefault() failed (is SD card inserted?).\n");
        for (int i = 0; i < 240; i++) VIDEO_WaitVSync();
        if (have_loader_stub()) exit(0);
        return 1;
    }
    char localip[16] = {0}, gateway[16] = {0}, netmask[16] = {0};
    if (if_config(localip, netmask, gateway, true, 20) < 0) {
        printf("ERROR: if_config() failed.\n");
        fatUnmount("sd");
        for (int i = 0; i < 240; i++) VIDEO_WaitVSync();
        if (have_loader_stub()) exit(0);
        return 1;
    }
    u32 raw_ip = net_gethostip();
    if (raw_ip != 0) {
        ip_parts[0] = (raw_ip >> 24) & 0xffU;
        ip_parts[1] = (raw_ip >> 16) & 0xffU;
        ip_parts[2] = (raw_ip >> 8) & 0xffU;
        ip_parts[3] = raw_ip & 0xffU;
    } else {
        (void)sscanf(localip, "%u.%u.%u.%u", &ip_parts[0], &ip_parts[1], &ip_parts[2], &ip_parts[3]);
    }
#else
    const char *root_prefix = (argc > arg_base + 1 && argv[arg_base + 1]) ? argv[arg_base + 1] : "/tmp/ftpii_sd_test";
    const char *localip = (argc > arg_base + 2 && argv[arg_base + 2]) ? argv[arg_base + 2] : "127.0.0.1";
    (void)sscanf(localip, "%u.%u.%u.%u", &ip_parts[0], &ip_parts[1], &ip_parts[2], &ip_parts[3]);
#endif

    int sfd = x_socket_tcp();
    if (sfd < 0) {
        printf("ERROR: socket() failed.\n");
        return 1;
    }
    x_set_nonblock(sfd, 1);
    uint16_t ctrl_port = (argc > arg_base + 3 && argv[arg_base + 3]) ? (uint16_t)atoi(argv[arg_base + 3]) : CTRL_PORT;

    if (x_bind_listen(sfd, ctrl_port, 2) < 0) {
        printf("ERROR: bind/listen failed on TCP %u.\n", (unsigned)ctrl_port);
        x_close(sfd);
#ifdef __wii__
        fatUnmount("sd");
        for (int i = 0; i < 180; i++) VIDEO_WaitVSync();
        if (have_loader_stub()) exit(0);
#endif
        return 1;
    }

    printf("Mounted %s ONLY | Listening on %u.%u.%u.%u:%u (PASV %d-%d)\n",
           root_prefix, ip_parts[0], ip_parts[1], ip_parts[2], ip_parts[3],
           (unsigned)ctrl_port, PASV_PORT_MIN, PASV_PORT_MAX);
    printf("Send SITE EXIT over FTP (or press HOME / Reset) to return to HBC.\n");

    uint16_t next_pasv = PASV_PORT_MIN;
    int site_exit = 0;
    while (!g_stop && !site_exit) {
        struct sockaddr_in cli;
        int cfd = x_accept_nb(sfd, &cli);
        if (cfd == -2) {
            poll_controllers();
            usleep(2000);
            continue;
        }
        if (cfd < 0) {
            usleep(5000);
            continue;
        }
        x_set_nonblock(cfd, 1);
        printf("Client connected from %s\n", inet_ntoa(cli.sin_addr));
        handle_client(cfd, session_pass, root_prefix, ip_parts, &next_pasv, &site_exit);
        x_close(cfd);
    }

    x_close(sfd);
#ifdef __wii__
    net_deinit();
    fatUnmount("sd");
    printf("SD unmounted cleanly. Returning to Homebrew Channel...\n");
    for (int i = 0; i < 60; i++) VIDEO_WaitVSync();
    if (g_poweroff) SYS_ResetSystem(SYS_POWEROFF, 0, 0);
    if (have_loader_stub()) exit(0);
#endif
    return 0;
}
