// Unified dual-target transport layer: POSIX sockets on Linux, libwiieth netx on Wii.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef __wii__
#define _POSIX_C_SOURCE 200809L
#endif

#include "mesh_net.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __wii__
#include <gccore.h>
#include <network.h>
#include <ogc/lwp_watchdog.h>
#include <wiieth_netx.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#endif

static void sleep_us(unsigned int usec) {
#ifdef __wii__
    usleep(usec);
#else
    struct timespec ts = { (time_t)(usec / 1000000U), (long)((usec % 1000000U) * 1000U) };
    nanosleep(&ts, NULL);
#endif
}

static uint64_t net_now_ms(void) {
#ifdef __wii__
    return (uint64_t)ticks_to_millisecs(gettime());
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
#endif
}

static int g_nic_mode = WMSH_NIC_POSIX;
static int g_net_chunk = 16384;

int mesh_net_init(int wired_timeout_ms) {
#ifdef __wii__
    s32 r = netx_init(wired_timeout_ms);
    if (r < 0) return -1;
    g_nic_mode = netx_wired ? WMSH_NIC_AX88772 : WMSH_NIC_WIFI;
    return g_nic_mode;
#else
    (void)wired_timeout_ms;
    g_nic_mode = WMSH_NIC_POSIX;
    return g_nic_mode;
#endif
}

void mesh_net_shutdown(void) {
#ifdef __wii__
    wiieth_stop(200);
    if (!netx_wired) net_deinit();
#endif
}

int mesh_net_nic_mode(void) {
    return g_nic_mode;
}

uint32_t mesh_net_local_ip(void) {
#ifdef __wii__
    return (uint32_t)net_gethostip();
#else
    return 0x7F000001U;
#endif
}

int mesh_set_nonblock(int fd, int on) {
#ifdef __wii__
    s32 fl = net_fcntl(fd, F_GETFL, 0);
    if (fl < 0) return -1;
    return net_fcntl(fd, F_SETFL, on ? (fl | NETX_O_NONBLOCK) : (fl & ~NETX_O_NONBLOCK)) < 0 ? -1 : 0;
#else
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) return -1;
    return fcntl(fd, F_SETFL, on ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK)) < 0 ? -1 : 0;
#endif
}

int mesh_set_nodelay(int fd, int on) {
#ifdef __wii__
    return netx_set_nodelay(fd, on) < 0 ? -1 : 0;
#else
    int val = on ? 1 : 0;
    return setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &val, sizeof(val)) < 0 ? -1 : 0;
#endif
}

int mesh_set_reuseaddr(int fd, int on) {
#ifdef __wii__
    return netx_set_reuseaddr(fd, on) < 0 ? -1 : 0;
#else
    int val = on ? 1 : 0;
    return setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &val, sizeof(val)) < 0 ? -1 : 0;
#endif
}

int mesh_set_timeout(int fd, int recv_ms, int send_ms) {
#ifdef __wii__
    if (fd >= WIIETH_FD_BASE) {
        return wiieth_set_timeout(fd, recv_ms, send_ms) < 0 ? -1 : 0;
    }
    struct timeval rt = { recv_ms / 1000, (recv_ms % 1000) * 1000 };
    struct timeval st = { send_ms / 1000, (send_ms % 1000) * 1000 };
    s32 r1 = net_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof(rt));
    s32 r2 = net_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &st, sizeof(st));
    return (r1 < 0 || r2 < 0) ? -1 : 0;
#else
    struct timeval rt = { recv_ms / 1000, (recv_ms % 1000) * 1000 };
    struct timeval st = { send_ms / 1000, (send_ms % 1000) * 1000 };
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof(rt)) < 0) return -1;
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &st, sizeof(st)) < 0) return -1;
    return 0;
#endif
}

void mesh_close(int fd) {
    if (fd < 0) return;
#ifdef __wii__
    net_close(fd);
#else
    close(fd);
#endif
}

int mesh_tcp_listen(uint16_t port, int backlog) {
#ifdef __wii__
    s32 s = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (s < 0) return -1;
    (void)mesh_set_reuseaddr((int)s, 1);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = INADDR_ANY;
    if (net_bind(s, (struct sockaddr *)&sa, sizeof(sa)) < 0 ||
        net_listen(s, (u32)backlog) < 0) {
        net_close(s);
        return -1;
    }
    return (int)s;
#else
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    (void)mesh_set_reuseaddr(s, 1);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&sa, sizeof(sa)) < 0 ||
        listen(s, backlog) < 0) {
        close(s);
        return -1;
    }
    return s;
#endif
}

int mesh_tcp_accept(int listen_fd, uint32_t *peer_ip_be) {
    struct sockaddr_in peer;
    socklen_t plen = sizeof(peer);
    memset(&peer, 0, sizeof(peer));
#ifdef __wii__
    s32 c = net_accept((s32)listen_fd, (struct sockaddr *)&peer, &plen);
    if (c == -EAGAIN || c == -EWOULDBLOCK) return -2;
    if (c < 0) return -1;
    (void)mesh_set_nodelay((int)c, 1);
    if (peer_ip_be) *peer_ip_be = (uint32_t)peer.sin_addr.s_addr;
    return (int)c;
#else
    int c = accept(listen_fd, (struct sockaddr *)&peer, &plen);
    if (c < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return -2;
        return -1;
    }
    if (mesh_set_nodelay(c, 1) < 0) {
        close(c);
        return -1;
    }
    if (peer_ip_be) *peer_ip_be = (uint32_t)peer.sin_addr.s_addr;
    return c;
#endif
}

int mesh_tcp_connect(const char *ip_str, uint16_t port, int timeout_ms) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
#ifdef __wii__
    sa.sin_addr.s_addr = inet_addr(ip_str);
    if (sa.sin_addr.s_addr == INADDR_NONE) return -1;
    s32 s = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (s < 0) return -1;
    if (timeout_ms > 0) (void)mesh_set_timeout((int)s, timeout_ms, timeout_ms);
    if (net_connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        net_close(s);
        return -1;
    }
    (void)mesh_set_nodelay((int)s, 1);
    return (int)s;
#else
    if (inet_pton(AF_INET, ip_str, &sa.sin_addr) != 1) return -1;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    if (timeout_ms > 0) {
        if (mesh_set_nonblock(s, 1) < 0) {
            close(s);
            return -1;
        }
        int r = connect(s, (struct sockaddr *)&sa, sizeof(sa));
        if (r < 0) {
            if (errno != EINPROGRESS) {
                close(s);
                return -1;
            }
            uint64_t deadline = net_now_ms() + (uint64_t)timeout_ms;
            for (;;) {
                uint64_t now = net_now_ms();
                if (now >= deadline) {
                    close(s);
                    return -1;
                }
                int rem_ms = (int)(deadline - now);
                struct pollfd pfd;
                pfd.fd = s;
                pfd.events = POLLOUT;
                pfd.revents = 0;
                int pr = poll(&pfd, 1, rem_ms);
                if (pr < 0 && errno == EINTR) continue;
                if (pr <= 0) {
                    close(s);
                    return -1;
                }
                break;
            }
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            if (getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &slen) < 0 || so_err != 0) {
                close(s);
                return -1;
            }
        }
        if (mesh_set_nonblock(s, 0) < 0 || mesh_set_timeout(s, timeout_ms, timeout_ms) < 0) {
            close(s);
            return -1;
        }
    } else {
        if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
            close(s);
            return -1;
        }
    }
    if (mesh_set_nodelay(s, 1) < 0) {
        close(s);
        return -1;
    }
    return s;
#endif
}

int mesh_udp_bind(uint16_t port) {
#ifdef __wii__
    s32 s = net_socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (s < 0) return -1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = INADDR_ANY;
    if (net_bind(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        net_close(s);
        return -1;
    }
    return (int)s;
#else
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(s);
        return -1;
    }
    return s;
#endif
}

int mesh_udp_recv(int fd, uint8_t *buf, size_t cap, uint32_t *peer_ip_be, uint16_t *peer_port) {
    struct sockaddr_in peer;
    socklen_t plen = sizeof(peer);
    memset(&peer, 0, sizeof(peer));
#ifdef __wii__
    s32 n = net_recvfrom((s32)fd, buf, (s32)cap, 0, (struct sockaddr *)&peer, &plen);
    if (n == -EAGAIN || n == -EWOULDBLOCK) return -2;
    if (n < 0) return -1;
#else
    ssize_t n = recvfrom(fd, buf, cap, 0, (struct sockaddr *)&peer, &plen);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return -2;
        return -1;
    }
#endif
    if (peer_ip_be) *peer_ip_be = (uint32_t)peer.sin_addr.s_addr;
    if (peer_port) *peer_port = ntohs(peer.sin_port);
    return (int)n;
}

int mesh_udp_send(int fd, const uint8_t *buf, size_t len, uint32_t peer_ip_be, uint16_t peer_port) {
    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_port = htons(peer_port);
    peer.sin_addr.s_addr = peer_ip_be;
#ifdef __wii__
    s32 n = net_sendto((s32)fd, buf, (s32)len, 0, (struct sockaddr *)&peer, sizeof(peer));
    return n < 0 ? -1 : (int)n;
#else
    ssize_t n = sendto(fd, buf, len, 0, (struct sockaddr *)&peer, sizeof(peer));
    return n < 0 ? -1 : (int)n;
#endif
}

int mesh_send_all_ex(int fd, const void *buf, size_t len, volatile int *stop_flag, int total_timeout_ms) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t rem = len;
    uint64_t deadline = (total_timeout_ms > 0) ? (net_now_ms() + (uint64_t)total_timeout_ms) : 0ULL;
#ifdef __wii__
    int was_nonblock = 0;
    if (fd < WIIETH_FD_BASE) {
        s32 fl0 = net_fcntl((s32)fd, F_GETFL, 0);
        if (fl0 >= 0 && (fl0 & NETX_O_NONBLOCK) != 0) {
            was_nonblock = 1;
            (void)mesh_set_nonblock(fd, 0);
        }
    }
#endif

    while (rem > 0) {
        if (stop_flag && *stop_flag) {
#ifdef __wii__
            if (was_nonblock) (void)mesh_set_nonblock(fd, 1);
#endif
            return -1;
        }
        if (deadline > 0ULL && net_now_ms() >= deadline) {
#ifdef __wii__
            if (was_nonblock) (void)mesh_set_nonblock(fd, 1);
#endif
            return -1;
        }
        size_t chunk = rem > (size_t)g_net_chunk ? (size_t)g_net_chunk : rem;
#ifdef __wii__
        s32 n = net_send((s32)fd, p, (s32)chunk, 0);
        if (n == -EINVAL && g_net_chunk > 4096) {
            g_net_chunk = 4096;
            continue;
        }
        if (n == -EAGAIN || n == -EWOULDBLOCK) {
            s32 fl = net_fcntl((s32)fd, F_GETFL, 0);
            if (fl >= 0 && (fl & NETX_O_NONBLOCK) != 0) {
                sleep_us(200);
                continue;
            }
            if (was_nonblock) (void)mesh_set_nonblock(fd, 1);
            return -1;
        }
        if (n <= 0) {
            if (was_nonblock) (void)mesh_set_nonblock(fd, 1);
            return -1;
        }
#else
        ssize_t n = send(fd, p, chunk, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int fl = fcntl(fd, F_GETFL, 0);
            if (fl >= 0 && (fl & O_NONBLOCK) != 0) {
                sleep_us(200);
                continue;
            }
            return -1;
        }
        if (n <= 0) return -1;
#endif
        p += (size_t)n;
        rem -= (size_t)n;
    }
#ifdef __wii__
    if (was_nonblock) (void)mesh_set_nonblock(fd, 1);
#endif
    return 0;
}

int mesh_recv_exact_ex(int fd, void *buf, size_t len, volatile int *stop_flag, int total_timeout_ms) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    uint64_t deadline = (total_timeout_ms > 0) ? (net_now_ms() + (uint64_t)total_timeout_ms) : 0ULL;

    while (got < len) {
        if (stop_flag && *stop_flag) return -1;
        if (deadline > 0ULL && net_now_ms() >= deadline) return -1;
        size_t rem = len - got;
        size_t chunk = rem > (size_t)g_net_chunk ? (size_t)g_net_chunk : rem;
#ifdef __wii__
        s32 n = net_recv((s32)fd, p + got, (s32)chunk, 0);
        if (n == -EINVAL && g_net_chunk > 4096) {
            g_net_chunk = 4096;
            continue;
        }
        if (n == -EAGAIN || n == -EWOULDBLOCK) {
            s32 fl = net_fcntl((s32)fd, F_GETFL, 0);
            if (fl >= 0 && (fl & NETX_O_NONBLOCK) != 0) {
                sleep_us(200);
                continue;
            }
            return -1;
        }
        if (n <= 0) return -1;
#else
        ssize_t n = recv(fd, p + got, chunk, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int fl = fcntl(fd, F_GETFL, 0);
            if (fl >= 0 && (fl & O_NONBLOCK) != 0) {
                sleep_us(200);
                continue;
            }
            return -1;
        }
        if (n <= 0) return -1;
#endif
        got += (size_t)n;
    }
    return 0;
}

int mesh_send_all(int fd, const void *buf, size_t len) {
    return mesh_send_all_ex(fd, buf, len, NULL, 10000);
}

int mesh_recv_exact(int fd, void *buf, size_t len) {
    return mesh_recv_exact_ex(fd, buf, len, NULL, 10000);
}

static int drain_bytes(int fd, size_t len) {
    uint8_t sink[512];
    size_t rem = len;
    while (rem > 0U) {
        size_t take = rem > sizeof(sink) ? sizeof(sink) : rem;
        if (mesh_recv_exact(fd, sink, take) < 0) return -1;
        rem -= take;
    }
    return 0;
}

int mesh_rpc_call_ex(int fd, const MeshHdr *req_hdr, const uint8_t *req_body,
                     MeshHdr *resp_hdr, uint8_t *resp_body, size_t resp_cap,
                     int timeout_ms) {
    if (!req_hdr || !resp_hdr || req_hdr->payload_len > WMSH_MAX_PAYLOAD) return -1;
    if (req_hdr->payload_len > 0U && !req_body) return -1;
    int tmo = timeout_ms > 0 ? timeout_ms : 10000;
    uint8_t hdr_buf[20];
    mesh_hdr_encode(hdr_buf, req_hdr);
    if (mesh_send_all_ex(fd, hdr_buf, 20, NULL, tmo) < 0) return -1;
    if (req_hdr->payload_len > 0U) {
        if (mesh_send_all_ex(fd, req_body, req_hdr->payload_len, NULL, tmo) < 0) return -1;
    }
    if (mesh_recv_exact_ex(fd, hdr_buf, 20, NULL, tmo) < 0) return -1;
    mesh_hdr_decode(hdr_buf, resp_hdr);
    if (resp_hdr->magic != WMSH_MAGIC || resp_hdr->payload_len > WMSH_MAX_PAYLOAD) return -1;
    if (resp_hdr->payload_len > resp_cap || (resp_hdr->payload_len > 0U && !resp_body)) {
        (void)drain_bytes(fd, resp_hdr->payload_len);
        return -1;
    }
    if (resp_hdr->payload_len > 0U) {
        if (mesh_recv_exact_ex(fd, resp_body, resp_hdr->payload_len, NULL, tmo) < 0) return -1;
    }
    return 0;
}

int mesh_rpc_call(int fd, const MeshHdr *req_hdr, const uint8_t *req_body,
                  MeshHdr *resp_hdr, uint8_t *resp_body, size_t resp_cap) {
    return mesh_rpc_call_ex(fd, req_hdr, req_body, resp_hdr, resp_body, resp_cap, 10000);
}
