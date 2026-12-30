// WMSH: Big-endian Wii Mesh RPC framing protocol (20-byte header + bounded payload).
// Network byte order (big-endian) is native on Wii PowerPC 750CL and explicit on x86_64/ARM64.
//
// Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
#ifndef WII_MESH_PROTO_H
#define WII_MESH_PROTO_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define WMSH_MAGIC        0x574D5348U /* "WMSH" */
#define WMSH_PROTO_VER    1U
#define WMSH_DEFAULT_PORT 4310U
#define WMSH_UDP_PORT     4312U
#define WMSH_MAX_PAYLOAD  65536U
#define WMSH_MAX_REQS     4U

enum {
    WMSH_OP_HELLO        = 1, /* Capabilities, MEM1/MEM2 free bytes, NIC mode (POSIX vs Wi-Fi vs AX88772) */
    WMSH_OP_LOAD_SHARD   = 2, /* Load layer range [l_start, l_end) from path or embedded asset */
    WMSH_OP_FORWARD_STEP = 3, /* Run [l_start, l_end) at seq_pos; return activation or next token */
    WMSH_OP_ALLREDUCE    = 4, /* Sum partial activation vectors across peers (Phase 4C TP) */
    WMSH_OP_RESET_KV     = 5, /* Zero or rewind local MEM2 KV cache for req_id / prefix_len */
    WMSH_OP_PING         = 6, /* Zero-compute MEM2-to-MEM2 RTT probe */
    WMSH_OP_SHUTDOWN     = 7, /* Clean remote exit back to Homebrew Channel (when enabled) */
    /* Served by cactus/bridge/cactus_bridge.py only; mesh workers answer WMSH_FLAG_ERR. */
    WMSH_OP_ASR_WHISTLE  = 8, /* Audio PCM -> Whistle ASR UTF-8 JSON transcript */
    WMSH_OP_VLM_MIRAGE   = 9, /* PNG/RGB frame -> Mirage VLM/OCR UTF-8 JSON */
    WMSH_OP_TOOL_NEEDLE3 = 10 /* Tool schema + prompt JSON -> Needle 3 (10L/20L) tool-call JSON */
};

enum {
    WMSH_FLAG_FP32         = 0x0000U, /* Exact float32 activation vector */
    WMSH_FLAG_FP16         = 0x0001U, /* IEEE binary16 activation vector */
    WMSH_FLAG_INT8_PER_TOK = 0x0002U, /* Per-token symmetric int8 + 1x fp32 max-abs/127 scale */
    WMSH_FLAG_FMT_MASK     = 0x0003U,
    WMSH_FLAG_INPUT_TOKEN  = 0x0004U, /* FORWARD_STEP input is 4-byte int32 token_id (Stage 0) */
    WMSH_FLAG_NO_LOGITS    = 0x0008U, /* Final stage prefill: skip rms_final + wcls matmul */
    WMSH_FLAG_RETURN_ACT   = 0x0010U, /* Force returning activation vector instead of argmax token */
    WMSH_FLAG_CHUNK_CONT   = 0x0020U, /* Multi-frame stream continuation chunk (server ACKs with 0-byte payload) */
    WMSH_FLAG_CHUNK_END    = 0x0040U, /* Final chunk of stream (or single-shot when neither CONT nor END, or END set) */
    WMSH_FLAG_PCM_BE       = 0x0080U, /* Audio samples are big-endian s16 (default 0 = little-endian s16 WAV PCM) */
    WMSH_FLAG_ERR          = 0x8000U  /* Response error bit */
};

/* Multi-frame chunking for ASR_WHISTLE / VLM_MIRAGE when 8-byte sub-header + data > WMSH_MAX_PAYLOAD:
 *   seq_pos 0      CHUNK_CONT  sub-header + data  -> ACK (flags = CHUNK_CONT, payload_len = 0)
 *   seq_pos 1..k-1 CHUNK_CONT  raw data           -> ACK
 *   seq_pos k      CHUNK_END   raw data           -> UTF-8 JSON result
 * Streams are keyed by (op, req_id) per connection. Any WMSH_FLAG_ERR reply discards the stream. */
#define WMSH_SUBHDR_BYTES  8U
#define WMSH_ASR_MAX_BYTES 320000U /* Reassembled PCM cap */
#define WMSH_VLM_MAX_BYTES 524288U /* Reassembled image cap */

enum {
    WMSH_IMG_PNG   = 1,
    WMSH_IMG_RGB24 = 2
};

enum {
    WMSH_VLM_OCR    = 1,
    WMSH_VLM_SCENE  = 2,
    WMSH_VLM_SKETCH = 3
};

enum {
    WMSH_NIC_POSIX   = 0,
    WMSH_NIC_WIFI    = 1,
    WMSH_NIC_AX88772 = 2
};

typedef struct __attribute__((packed)) {
    uint32_t magic;       /* 0x574D5348 "WMSH" */
    uint16_t op;          /* WMSH_OP_* */
    uint16_t flags;       /* WMSH_FLAG_* */
    uint32_t req_id;      /* Concurrent micro-batch slot (0..WMSH_MAX_REQS-1) */
    uint32_t seq_pos;     /* Token position in [0, seq_len) */
    uint32_t payload_len; /* Strict cap <= WMSH_MAX_PAYLOAD (65536 B) */
} MeshHdr;                /* 20 bytes */

_Static_assert(sizeof(MeshHdr) == 20, "MeshHdr must be 20 bytes");

typedef struct {
    uint32_t proto_ver;
    uint32_t nic_mode;
    uint32_t mem1_free;
    uint32_t mem2_free;
    uint32_t max_payload;
    uint16_t l_start;
    uint16_t l_end;
    uint32_t dim;
    uint32_t seq_len;
} MeshHelloInfo; /* 32 bytes serialized */

typedef struct {
    uint32_t sample_rate_hz; /* 8000..48000 */
    uint16_t channels;       /* 1 or 2 (interleaved) */
    uint16_t bits;           /* 16 */
} MeshAsrHdr;                /* 8 bytes serialized */

typedef struct {
    uint16_t width;
    uint16_t height;
    uint16_t fmt;  /* WMSH_IMG_* */
    uint16_t mode; /* WMSH_VLM_* */
} MeshVlmHdr;      /* 8 bytes serialized */

static inline uint16_t mesh_rd_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t mesh_rd_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void mesh_wr_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static inline void mesh_wr_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static inline float mesh_rd_bef32(const uint8_t *p) {
    uint32_t u = mesh_rd_be32(p);
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static inline void mesh_wr_bef32(uint8_t *p, float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    mesh_wr_be32(p, u);
}

static inline void mesh_hdr_encode(uint8_t out[20], const MeshHdr *h) {
    mesh_wr_be32(out + 0, h->magic);
    mesh_wr_be16(out + 4, h->op);
    mesh_wr_be16(out + 6, h->flags);
    mesh_wr_be32(out + 8, h->req_id);
    mesh_wr_be32(out + 12, h->seq_pos);
    mesh_wr_be32(out + 16, h->payload_len);
}

static inline void mesh_hdr_decode(const uint8_t in[20], MeshHdr *h) {
    h->magic = mesh_rd_be32(in + 0);
    h->op = mesh_rd_be16(in + 4);
    h->flags = mesh_rd_be16(in + 6);
    h->req_id = mesh_rd_be32(in + 8);
    h->seq_pos = mesh_rd_be32(in + 12);
    h->payload_len = mesh_rd_be32(in + 16);
}

static inline void mesh_asr_hdr_encode(uint8_t out[8], const MeshAsrHdr *h) {
    mesh_wr_be32(out + 0, h->sample_rate_hz);
    mesh_wr_be16(out + 4, h->channels);
    mesh_wr_be16(out + 6, h->bits);
}

static inline void mesh_asr_hdr_decode(const uint8_t in[8], MeshAsrHdr *h) {
    h->sample_rate_hz = mesh_rd_be32(in + 0);
    h->channels = mesh_rd_be16(in + 4);
    h->bits = mesh_rd_be16(in + 6);
}

static inline void mesh_vlm_hdr_encode(uint8_t out[8], const MeshVlmHdr *h) {
    mesh_wr_be16(out + 0, h->width);
    mesh_wr_be16(out + 2, h->height);
    mesh_wr_be16(out + 4, h->fmt);
    mesh_wr_be16(out + 6, h->mode);
}

static inline void mesh_vlm_hdr_decode(const uint8_t in[8], MeshVlmHdr *h) {
    h->width = mesh_rd_be16(in + 0);
    h->height = mesh_rd_be16(in + 2);
    h->fmt = mesh_rd_be16(in + 4);
    h->mode = mesh_rd_be16(in + 6);
}

static inline uint16_t mesh_fp32_to_fp16(float f) {
    uint32_t x;
    memcpy(&x, &f, sizeof(x));
    uint32_t sign = (x >> 16) & 0x8000U;
    uint32_t exp = (x >> 23) & 0xFFU;
    uint32_t mant = x & 0x007FFFFFU;

    if (exp == 0xFFU) {
        return (uint16_t)(sign | 0x7C00U | (mant ? 0x0200U : 0U));
    }
    int32_t new_exp = (int32_t)exp - 127 + 15;
    if (new_exp >= 31) {
        return (uint16_t)(sign | 0x7BFFU); /* saturate to max finite fp16 */
    }
    if (new_exp <= 0) {
        if (new_exp < -10) return (uint16_t)sign;
        mant |= 0x00800000U;
        uint32_t shift = (uint32_t)(14 - new_exp);
        uint32_t sub = mant >> shift;
        if ((mant >> (shift - 1U)) & 1U) sub++;
        return (uint16_t)(sign | sub);
    }
    uint32_t half = sign | ((uint32_t)new_exp << 10) | (mant >> 13);
    if (mant & 0x00001000U) half++;
    return (uint16_t)half;
}

static inline float mesh_fp16_to_fp32(uint16_t h) {
    uint32_t sign = ((uint32_t)h & 0x8000U) << 16;
    uint32_t exp = ((uint32_t)h >> 10) & 0x1FU;
    uint32_t mant = (uint32_t)h & 0x03FFU;
    uint32_t out;

    if (exp == 0U) {
        if (mant == 0U) {
            out = sign;
        } else {
            exp = 127U - 14U;
            while ((mant & 0x0400U) == 0U) {
                mant <<= 1;
                exp--;
            }
            mant &= 0x03FFU;
            out = sign | (exp << 23) | (mant << 13);
        }
    } else if (exp == 31U) {
        out = sign | 0x7F800000U | (mant << 13);
    } else {
        out = sign | ((exp + 127U - 15U) << 23) | (mant << 13);
    }
    float f;
    memcpy(&f, &out, sizeof(f));
    return f;
}

static inline uint32_t mesh_act_wire_bytes(int dim, uint16_t fmt) {
    if (dim <= 0) return 0U;
    uint64_t bytes = 0ULL;
    switch (fmt & WMSH_FLAG_FMT_MASK) {
        case WMSH_FLAG_FP32:
            bytes = (uint64_t)dim * 4ULL;
            break;
        case WMSH_FLAG_FP16:
            bytes = (uint64_t)dim * 2ULL;
            break;
        case WMSH_FLAG_INT8_PER_TOK:
            bytes = 4ULL + (uint64_t)dim;
            break;
        default:
            return 0U;
    }
    if (bytes > (uint64_t)WMSH_MAX_PAYLOAD) return 0U;
    return (uint32_t)bytes;
}

static inline uint32_t mesh_pack_act(uint8_t *dst, size_t dst_cap, const float *src, int dim, uint16_t fmt) {
    if (!dst || !src || dim <= 0) return 0U;
    uint32_t need = mesh_act_wire_bytes(dim, fmt);
    if (need == 0U || (size_t)need > dst_cap) return 0U;
    uint16_t f = fmt & WMSH_FLAG_FMT_MASK;
    if (f == WMSH_FLAG_FP32) {
        for (int i = 0; i < dim; i++) mesh_wr_bef32(dst + (size_t)i * 4U, src[i]);
        return need;
    }
    if (f == WMSH_FLAG_FP16) {
        for (int i = 0; i < dim; i++) mesh_wr_be16(dst + (size_t)i * 2U, mesh_fp32_to_fp16(src[i]));
        return need;
    }
    if (f == WMSH_FLAG_INT8_PER_TOK) {
        float wmax = 0.0f;
        for (int i = 0; i < dim; i++) {
            float v = fabsf(src[i]);
            if (v > wmax) wmax = v;
        }
        float scale = wmax / 127.0f;
        float inv = scale > 0.0f ? (1.0f / scale) : 0.0f;
        mesh_wr_bef32(dst, scale);
        int8_t *q = (int8_t *)(dst + 4);
        for (int i = 0; i < dim; i++) {
            int v = (int)roundf(src[i] * inv);
            if (v > 127) v = 127;
            if (v < -127) v = -127;
            q[i] = (int8_t)v;
        }
        return need;
    }
    return 0U;
}

static inline int mesh_unpack_act(float *dst, const uint8_t *src, uint32_t src_len, int dim, uint16_t fmt) {
    if (!dst || !src || dim <= 0) return -1;
    uint16_t f = fmt & WMSH_FLAG_FMT_MASK;
    uint32_t need = mesh_act_wire_bytes(dim, f);
    if (need == 0U || src_len != need) return -1;
    if (f == WMSH_FLAG_FP32) {
        for (int i = 0; i < dim; i++) dst[i] = mesh_rd_bef32(src + (size_t)i * 4U);
        return 0;
    }
    if (f == WMSH_FLAG_FP16) {
        for (int i = 0; i < dim; i++) dst[i] = mesh_fp16_to_fp32(mesh_rd_be16(src + (size_t)i * 2U));
        return 0;
    }
    if (f == WMSH_FLAG_INT8_PER_TOK) {
        float scale = mesh_rd_bef32(src);
        const int8_t *q = (const int8_t *)(src + 4);
        for (int i = 0; i < dim; i++) dst[i] = (float)q[i] * scale;
        return 0;
    }
    return -1;
}

#endif
