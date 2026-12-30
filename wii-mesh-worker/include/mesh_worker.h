// Layer-sharded WLM1/WLM2 worker state and RPC dispatcher.
// Allocates shard weights and local KV cache in MEM2 (Wii) or aligned_alloc (Linux).
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef WII_MESH_WORKER_H
#define WII_MESH_WORKER_H

#include <stddef.h>
#include <stdint.h>
#include "mesh_proto.h"

typedef struct {
    int8_t *q;
    float *s;
} ShardQTensor;

typedef struct {
    int dim;
    int hidden_dim;
    int n_layers;
    int n_heads;
    int n_kv_heads;
    int vocab_size;
    int seq_len;
    int gs;
    int shared;
    int flags;
    float rope_theta;
    float norm_eps;
} ShardConfig;

typedef struct {
    int loaded;
    int allow_shutdown;
    int l_start;
    int l_end;
    int n_local;
    int has_embed;
    int has_head;
    ShardConfig c;

    float *rms_att;   /* n_local * dim */
    float *rms_ffn;   /* n_local * dim */
    float *rms_final; /* dim (if has_head) */
    ShardQTensor tok; /* vocab_size * dim (if has_embed) */
    ShardQTensor wcls;/* vocab_size * dim (if has_head) */
    ShardQTensor *wq, *wk, *wv, *wo, *w1, *w2, *w3; /* length n_local */

    /* scratch buffers */
    float *x, *xb, *xb2, *hb, *hb2, *q, *att, *logits;
    /* local MEM2 KV cache for [req_id][local_layer][seq_len][kv_dim] */
    float *key_cache[WMSH_MAX_REQS];
    float *value_cache[WMSH_MAX_REQS];

    /* host raw weight storage */
    uint8_t *arena_base;
    size_t arena_used;
    size_t arena_cap;
    char source_path[512];
} ShardWorker;

void mesh_worker_init(ShardWorker *w);
void mesh_worker_free(ShardWorker *w);

const char *mesh_worker_load_shard(ShardWorker *w, const char *path,
                                   int l_start, int l_end,
                                   int has_embed, int has_head);

void mesh_worker_reset_kv(ShardWorker *w, uint32_t req_id, uint32_t prefix_len);

int mesh_worker_forward_step(ShardWorker *w, uint32_t req_id, uint32_t seq_pos,
                             uint16_t flags, const uint8_t *in_buf, uint32_t in_len,
                             uint8_t *out_buf, uint32_t *out_len);

int mesh_worker_handle_rpc(ShardWorker *w, const MeshHdr *req_hdr, const uint8_t *req_body,
                           MeshHdr *resp_hdr, uint8_t *resp_body, size_t resp_cap);

int mesh_worker_serve_client(ShardWorker *w, int client_fd, volatile int *stop_flag);
int mesh_worker_serve_client_buf(ShardWorker *w, int client_fd, volatile int *stop_flag,
                                 uint8_t *rx_buf, uint8_t *tx_buf);

uint32_t mesh_worker_mem1_free(void);
uint32_t mesh_worker_mem2_free(void);

#endif
