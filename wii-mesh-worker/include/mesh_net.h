// Unified dual-target transport layer: POSIX sockets on Linux, libwiieth netx (AX88772 + Wi-Fi fallback) on Wii.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef WII_MESH_NET_H
#define WII_MESH_NET_H

#include <stddef.h>
#include <stdint.h>
#include "mesh_proto.h"

int mesh_net_init(int wired_timeout_ms);
void mesh_net_shutdown(void);
int mesh_net_nic_mode(void);
uint32_t mesh_net_local_ip(void);

int mesh_tcp_listen(uint16_t port, int backlog);
int mesh_tcp_accept(int listen_fd, uint32_t *peer_ip_be);
int mesh_tcp_connect(const char *ip_str, uint16_t port, int timeout_ms);

int mesh_udp_bind(uint16_t port);
int mesh_udp_recv(int fd, uint8_t *buf, size_t cap, uint32_t *peer_ip_be, uint16_t *peer_port);
int mesh_udp_send(int fd, const uint8_t *buf, size_t len, uint32_t peer_ip_be, uint16_t peer_port);

int mesh_set_nonblock(int fd, int on);
int mesh_set_nodelay(int fd, int on);
int mesh_set_timeout(int fd, int recv_ms, int send_ms);
void mesh_close(int fd);

int mesh_send_all(int fd, const void *buf, size_t len);
int mesh_recv_exact(int fd, void *buf, size_t len);
int mesh_send_all_ex(int fd, const void *buf, size_t len, volatile int *stop_flag, int total_timeout_ms);
int mesh_recv_exact_ex(int fd, void *buf, size_t len, volatile int *stop_flag, int total_timeout_ms);
int mesh_rpc_call(int fd, const MeshHdr *req_hdr, const uint8_t *req_body,
                  MeshHdr *resp_hdr, uint8_t *resp_body, size_t resp_cap);
int mesh_rpc_call_ex(int fd, const MeshHdr *req_hdr, const uint8_t *req_body,
                     MeshHdr *resp_hdr, uint8_t *resp_body, size_t resp_cap,
                     int timeout_ms);

#endif
