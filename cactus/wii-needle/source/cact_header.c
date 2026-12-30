#include "cact_header.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t rd_le16(const uint8_t *p) {
    /* Volatile byte loads prevent big-endian GCC from fusing unaligned fields into halfword/float loads. */
    volatile const uint8_t *vp = p;
    return (uint16_t)vp[0] | ((uint16_t)vp[1] << 8);
}

static uint32_t rd_le32(const uint8_t *p) {
    volatile const uint8_t *vp = p;
    return (uint32_t)vp[0]
         | ((uint32_t)vp[1] << 8)
         | ((uint32_t)vp[2] << 16)
         | ((uint32_t)vp[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p) {
    return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

static float rd_le_f32(const uint8_t *p) {
    uint32_t u = rd_le32(p);
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static void clear_err(char *err, size_t err_cap) {
    if (err && err_cap > 0U) err[0] = '\0';
}

static void set_err(char *err, size_t err_cap, const char *msg) {
    if (err && err_cap > 0U) {
        const char *s = msg ? msg : "error";
        size_t i = 0U;
        while (i + 1U < err_cap && s[i] != '\0') {
            err[i] = s[i];
            i++;
        }
        err[i] = '\0';
    }
}

int cact_er040_runtime_allowed(void) {
    /* ER-040 has er_status: proposed. Only read-only metadata inspection is permitted. */
    return 0;
}

int cact_parse_header(const uint8_t *buf, size_t len, CactHeader *out, char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!buf || !out) {
        set_err(err, err_cap, "null argument");
        return -1;
    }
    if (len < CACT_HEADER_BYTES) {
        set_err(err, err_cap, "buffer smaller than 196-byte .cact header");
        return -1;
    }
    uint32_t fields[48];
    for (int i = 0; i < 48; i++) {
        fields[i] = rd_le32(buf + (size_t)i * 4U);
    }
    if (fields[0] != CACT_TAG_MAGIC) {
        if (err && err_cap > 0U) {
            snprintf(err, err_cap, "bad .cact magic 0x%08x (expected 0x%08x)",
                     (unsigned)fields[0], (unsigned)CACT_TAG_MAGIC);
        }
        return -1;
    }
    if (fields[1] == 0U || fields[1] > CACT_MAX_TENSORS) {
        set_err(err, err_cap, "invalid num_tensors");
        return -1;
    }
    if (fields[2] > CACT_MAX_CODEBOOK) {
        set_err(err, err_cap, "invalid codebook_len");
        return -1;
    }
    if (fields[26] > 4U || fields[31] > 16U) {
        set_err(err, err_cap, "engram order/site count out of header array bounds");
        return -1;
    }

    size_t dir_off = (size_t)CACT_HEADER_BYTES + (size_t)fields[2] * 4U;
    size_t dir_bytes = (size_t)fields[1] * (size_t)CACT_RECORD_BYTES;
    if (dir_off > len || dir_bytes > len - dir_off) {
        set_err(err, err_cap, ".cact directory truncated");
        return -1;
    }

    memset(out, 0, sizeof(*out));
    out->tag                  = fields[0];
    out->num_tensors          = fields[1];
    out->codebook_len         = fields[2];
    out->kv_window            = fields[3];
    out->kv_bits              = fields[4];
    out->vocab_size           = fields[5];
    out->out_vocab            = fields[6];
    out->d_model              = fields[7];
    out->num_heads            = fields[8];
    out->num_kv_heads         = fields[9];
    out->num_layers           = fields[10];
    out->qk_head_dim          = fields[11];
    out->v_head_dim           = fields[12];
    out->max_seq_len          = fields[13];
    out->hada_n               = fields[14];
    out->mhc_lanes            = fields[15];
    out->sliding_window       = fields[16];
    out->global_mask_lo       = fields[17];
    out->global_mask_hi       = fields[18];
    out->qkv_conv_taps        = fields[19];
    out->engram_slots         = fields[20];
    out->engram_sub_dim       = fields[21];
    out->num_engram_tables    = fields[22];
    out->engram_conv_taps     = fields[23];
    out->engram_conv_dilation = fields[24];
    out->engram_seed_heads    = fields[25];
    out->num_engram_orders    = fields[26];
    for (int i = 0; i < 4; i++) out->engram_orders[i] = fields[27 + i];
    out->num_engram_sites     = fields[31];
    for (int i = 0; i < 16; i++) out->engram_sites[i] = fields[32 + i];
    out->rope_theta           = rd_le_f32(buf + 48U * 4U);
    return 0;
}

int cact_validate_directory(const uint8_t *buf, size_t len, const CactHeader *hdr,
                            CactRecord *recs, size_t max_recs, CactSummary *summary,
                            char *err, size_t err_cap) {
    clear_err(err, err_cap);
    if (!buf || !hdr || !summary) {
        set_err(err, err_cap, "null argument");
        return -1;
    }
    memset(summary, 0, sizeof(*summary));

    if (hdr->tag != CACT_TAG_MAGIC ||
        hdr->num_tensors == 0U || hdr->num_tensors > CACT_MAX_TENSORS ||
        hdr->codebook_len > CACT_MAX_CODEBOOK) {
        set_err(err, err_cap, "invalid .cact header bounds");
        return -1;
    }

    size_t dir_off = (size_t)CACT_HEADER_BYTES + (size_t)hdr->codebook_len * 4U;
    size_t dir_bytes = (size_t)hdr->num_tensors * (size_t)CACT_RECORD_BYTES;
    if (dir_off > len || dir_bytes > len - dir_off) {
        set_err(err, err_cap, "directory out of buffer bounds");
        return -1;
    }
    uint64_t data_start = ((uint64_t)(dir_off + dir_bytes) + (uint64_t)(CACT_BLOB_ALIGN - 1U))
                        & ~(uint64_t)(CACT_BLOB_ALIGN - 1U);
    uint64_t min_next_off = data_start;

    for (uint32_t i = 0; i < hdr->num_tensors; i++) {
        const uint8_t *p = buf + dir_off + (size_t)i * (size_t)CACT_RECORD_BYTES;
        CactRecord r;
        r.dtype      = p[0];
        r.ndim       = p[1];
        r.pad        = rd_le16(p + 2);
        r.shape[0]   = rd_le32(p + 4);
        r.shape[1]   = rd_le32(p + 8);
        r.shape[2]   = rd_le32(p + 12);
        r.shape[3]   = rd_le32(p + 16);
        r.offset     = rd_le64(p + 20);
        r.nbytes     = rd_le64(p + 28);
        r.group_size = rd_le32(p + 36);
        r.bits       = rd_le32(p + 40);

        if (r.dtype < CACT_DTYPE_FP16 || r.dtype > CACT_DTYPE_RAW) {
            set_err(err, err_cap, "invalid .cact tensor dtype");
            return -1;
        }
        if (r.ndim > 4U) {
            set_err(err, err_cap, "invalid .cact tensor ndim > 4");
            return -1;
        }
        if (r.nbytes == 0ULL) {
            set_err(err, err_cap, ".cact tensor blob has zero size");
            return -1;
        }
        if ((r.offset & (uint64_t)(CACT_BLOB_ALIGN - 1U)) != 0ULL) {
            set_err(err, err_cap, ".cact tensor blob not 64-byte aligned");
            return -1;
        }
        if (r.offset < min_next_off || r.nbytes > (uint64_t)len || r.offset > (uint64_t)len - r.nbytes) {
            set_err(err, err_cap, ".cact tensor blob overlaps or exceeds archive bounds");
            return -1;
        }
        min_next_off = r.offset + r.nbytes;

        if (r.dtype == CACT_DTYPE_FP16) {
            summary->count_fp16++;
        } else if (r.dtype == CACT_DTYPE_FP32) {
            summary->count_fp32++;
        } else if (r.dtype == CACT_DTYPE_CQ) {
            if (r.bits == 0U || r.bits > 5U || r.group_size == 0U) {
                set_err(err, err_cap, "invalid CQ quantization params");
                return -1;
            }
            if (summary->cq_group_size_first == 0U) summary->cq_group_size_first = r.group_size;
            if (r.bits == 2U) summary->count_cq_2b++;
            else if (r.bits == 4U) summary->count_cq_4b++;
            else summary->count_cq_other++;
        } else {
            if (summary->count_raw > 0U) {
                set_err(err, err_cap, "multiple RAW tokenizer records in .cact archive");
                return -1;
            }
            summary->count_raw++;
            summary->has_tokenizer = 1;
            summary->tokenizer_offset = r.offset;
            summary->tokenizer_bytes = r.nbytes;
        }
        if (r.nbytes > UINT64_MAX - summary->total_payload_bytes) {
            set_err(err, err_cap, ".cact payload size overflow");
            return -1;
        }
        summary->total_payload_bytes += r.nbytes;

        if (recs && (size_t)i < max_recs) {
            recs[i] = r;
        }
    }
    return 0;
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void wr_le64(uint8_t *p, uint64_t v) {
    wr_le32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    wr_le32(p + 4, (uint32_t)(v >> 32));
}

int cact_header_selftest(void) {
    if (cact_er040_runtime_allowed() != 0) return -1;

    /* Build a synthetic 6-tensor .cact v3 archive (FP16, FP32, CQ-4b, CQ-2b, CQ-3b, RAW). */
    const uint32_t n_tensors = 6U;
    const uint32_t cb_len = 28U;
    const uint32_t dir_off = CACT_HEADER_BYTES + cb_len * 4U;
    const uint32_t data_off = ((dir_off + n_tensors * CACT_RECORD_BYTES) + 63U) & ~63U;
    const size_t total_len = (size_t)data_off + 6U * 64U;

    int rc = -1;
    uint8_t *buf = (uint8_t *)calloc(1U, total_len);
    if (!buf) return -1;

    wr_le32(buf + 0,   CACT_TAG_MAGIC);
    wr_le32(buf + 4,   n_tensors);
    wr_le32(buf + 8,   cb_len);
    wr_le32(buf + 12,  256U);    /* kv_window */
    wr_le32(buf + 16,  8U);      /* kv_bits */
    wr_le32(buf + 20,  8192U);   /* vocab */
    wr_le32(buf + 24,  8192U);   /* out_vocab */
    wr_le32(buf + 28,  768U);    /* d_model */
    wr_le32(buf + 32,  16U);     /* num_heads */
    wr_le32(buf + 36,  4U);      /* num_kv_heads */
    wr_le32(buf + 40,  20U);     /* num_layers */
    wr_le32(buf + 44,  48U);     /* qk_head_dim */
    wr_le32(buf + 48,  64U);     /* v_head_dim */
    wr_le32(buf + 52,  1024U);   /* max_seq_len */
    wr_le32(buf + 56,  1024U);   /* hada_n */
    wr_le32(buf + 60,  4U);      /* mhc_lanes */
    wr_le32(buf + 104, 2U);      /* num_engram_orders */
    wr_le32(buf + 108, 2U);
    wr_le32(buf + 112, 3U);
    wr_le32(buf + 124, 2U);      /* num_engram_sites */
    wr_le32(buf + 128, 3U);
    wr_le32(buf + 132, 7U);
    float theta = 100000.0f;
    uint32_t theta_u = 0;
    memcpy(&theta_u, &theta, 4U);
    wr_le32(buf + 48U * 4U, theta_u);

    struct { uint8_t dt, nd; uint32_t s0, s1, gs, b, nb; } specs[6] = {
        {CACT_DTYPE_CQ,   2, 8192U, 768U, 128U, 4U, 64U},
        {CACT_DTYPE_FP16, 1, 768U,  0U,   0U,   0U, 64U},
        {CACT_DTYPE_CQ,   2, 768U,  768U, 128U, 2U, 64U},
        {CACT_DTYPE_CQ,   2, 768U,  768U, 128U, 3U, 64U},
        {CACT_DTYPE_FP32, 1, 1024U, 0U,   0U,   0U, 64U},
        {CACT_DTYPE_RAW,  0, 0U,    0U,   0U,   0U, 32U}
    };
    for (uint32_t i = 0; i < n_tensors; i++) {
        uint8_t *rp = buf + dir_off + (size_t)i * CACT_RECORD_BYTES;
        rp[0] = specs[i].dt;
        rp[1] = specs[i].nd;
        wr_le32(rp + 4,  specs[i].s0);
        wr_le32(rp + 8,  specs[i].s1);
        wr_le64(rp + 20, (uint64_t)data_off + (uint64_t)i * 64ULL);
        wr_le64(rp + 28, (uint64_t)specs[i].nb);
        wr_le32(rp + 36, specs[i].gs);
        wr_le32(rp + 40, specs[i].b);
    }

    CactHeader hdr;
    CactSummary sum;
    CactRecord recs[3];
    char err[128];
    if (cact_parse_header(buf, total_len, &hdr, err, sizeof(err)) != 0) goto cleanup;
    if (err[0] != '\0') goto cleanup;
    if (hdr.d_model != 768U || hdr.out_vocab != 8192U || hdr.num_layers != 20U ||
        hdr.codebook_len != 28U || hdr.num_engram_orders != 2U || hdr.engram_orders[1] != 3U ||
        hdr.num_engram_sites != 2U || hdr.engram_sites[1] != 7U ||
        hdr.rope_theta < 99999.0f || hdr.rope_theta > 100001.0f) {
        goto cleanup;
    }

    /* Test partial recs copy (max_recs=3 < 6) */
    if (cact_validate_directory(buf, total_len, &hdr, recs, 3U, &sum, err, sizeof(err)) != 0) goto cleanup;
    if (recs[0].shape[0] != 8192U || recs[2].bits != 2U ||
        sum.count_cq_4b != 1U || sum.count_cq_2b != 1U || sum.count_cq_other != 1U ||
        sum.count_fp16 != 1U || sum.count_fp32 != 1U || sum.count_raw != 1U ||
        !sum.has_tokenizer || sum.tokenizer_offset != (uint64_t)data_off + 5ULL * 64ULL ||
        sum.tokenizer_bytes != 32ULL || sum.total_payload_bytes != 5ULL * 64ULL + 32ULL ||
        sum.cq_group_size_first != 128U) {
        goto cleanup;
    }

    /* Negative checks */
    if (cact_parse_header(NULL, total_len, &hdr, err, sizeof(err)) == 0) goto cleanup;
    if (cact_parse_header(buf, 100U, &hdr, err, 8U) == 0 || strlen(err) >= 8U) goto cleanup;

    buf[0] ^= 0xFFU;
    if (cact_parse_header(buf, total_len, &hdr, NULL, 0U) == 0) goto cleanup;
    buf[0] ^= 0xFFU;

    wr_le32(buf + 4, CACT_MAX_TENSORS + 1U);
    if (cact_parse_header(buf, total_len, &hdr, err, sizeof(err)) == 0) goto cleanup;
    wr_le32(buf + 4, n_tensors);

    wr_le32(buf + 104, 5U); /* num_engram_orders > 4 */
    if (cact_parse_header(buf, total_len, &hdr, err, sizeof(err)) == 0) goto cleanup;
    wr_le32(buf + 104, 2U);

    /* Unvalidated CactHeader overflow defense in cact_validate_directory */
    {
        CactHeader bad_hdr = hdr;
        bad_hdr.codebook_len = 0x40000000U;
        if (cact_validate_directory(buf, total_len, &bad_hdr, NULL, 0U, &sum, err, sizeof(err)) == 0) goto cleanup;
    }

    /* Unaligned offset, overlap, zero nbytes, invalid dtype/ndim/CQ */
    wr_le64(buf + dir_off + 20U, (uint64_t)data_off + 4ULL);
    if (cact_validate_directory(buf, total_len, &hdr, NULL, 0U, &sum, err, sizeof(err)) == 0) goto cleanup;
    wr_le64(buf + dir_off + 20U, (uint64_t)data_off);

    wr_le64(buf + dir_off + CACT_RECORD_BYTES + 20U, (uint64_t)data_off); /* overlap */
    if (cact_validate_directory(buf, total_len, &hdr, NULL, 0U, &sum, err, sizeof(err)) == 0) goto cleanup;
    wr_le64(buf + dir_off + CACT_RECORD_BYTES + 20U, (uint64_t)data_off + 64ULL);

    wr_le64(buf + dir_off + 28U, UINT64_MAX);
    if (cact_validate_directory(buf, total_len, &hdr, NULL, 0U, &sum, err, sizeof(err)) == 0) goto cleanup;
    wr_le64(buf + dir_off + 28U, 64ULL);

    wr_le32(buf + dir_off + 40U, 0U); /* CQ bits == 0 */
    if (cact_validate_directory(buf, total_len, &hdr, NULL, 0U, &sum, err, sizeof(err)) == 0) goto cleanup;
    wr_le32(buf + dir_off + 40U, 4U);

    buf[dir_off + 1] = 5U; /* ndim > 4 */
    if (cact_validate_directory(buf, total_len, &hdr, NULL, 0U, &sum, err, sizeof(err)) == 0) goto cleanup;

    rc = 0;
cleanup:
    free(buf);
    return rc;
}
