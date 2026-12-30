#ifndef CACT_HEADER_H
#define CACT_HEADER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Read-only .cact v3 header & directory inspector (ER-040 scope boundary).
 *
 * Governance boundary (STANDARDS.md RULE 1 / ER-040):
 *   - ER-040 ("Native Wii 2-Bit Tool-Calling and Hybrid DeltaNet Port") has
 *     er_status: proposed. Full Needle 3 sub-4-bit (2-bit group_size=128
 *     Hadamard + mHC + Engram) Wii runtime execution is intentionally gated
 *     until ER-040 is accepted by the operator.
 *   - This module parses and validates little-endian .cact v3 headers,
 *     codebook sizes, and tensor directories in read-only mode only.
 */

#define CACT_TAG_MAGIC     0x05E12A84U
#define CACT_HEADER_BYTES  196U   /* <48If = 49 * 4 bytes */
#define CACT_RECORD_BYTES  44U    /* <BBHIIIIQQII */
#define CACT_BLOB_ALIGN    64U
#define CACT_MAX_TENSORS   16384U
#define CACT_MAX_CODEBOOK  4096U

enum {
    CACT_DTYPE_FP16 = 1,
    CACT_DTYPE_FP32 = 2,
    CACT_DTYPE_CQ   = 3,
    CACT_DTYPE_RAW  = 4
};

typedef struct {
    uint32_t tag;
    uint32_t num_tensors;
    uint32_t codebook_len;
    uint32_t kv_window;
    uint32_t kv_bits;
    uint32_t vocab_size;
    uint32_t out_vocab;
    uint32_t d_model;
    uint32_t num_heads;
    uint32_t num_kv_heads;
    uint32_t num_layers;
    uint32_t qk_head_dim;
    uint32_t v_head_dim;
    uint32_t max_seq_len;
    uint32_t hada_n;
    uint32_t mhc_lanes;
    uint32_t sliding_window;
    uint32_t global_mask_lo;
    uint32_t global_mask_hi;
    uint32_t qkv_conv_taps;
    uint32_t engram_slots;
    uint32_t engram_sub_dim;
    uint32_t num_engram_tables;
    uint32_t engram_conv_taps;
    uint32_t engram_conv_dilation;
    uint32_t engram_seed_heads;
    uint32_t num_engram_orders;
    uint32_t engram_orders[4];
    uint32_t num_engram_sites;
    uint32_t engram_sites[16];
    float    rope_theta;
} CactHeader;

typedef struct {
    uint8_t  dtype;
    uint8_t  ndim;
    uint16_t pad;
    uint32_t shape[4];
    uint64_t offset;
    uint64_t nbytes;
    uint32_t group_size;
    uint32_t bits;
} CactRecord;

typedef struct {
    uint32_t count_fp16;
    uint32_t count_fp32;
    uint32_t count_cq_2b;
    uint32_t count_cq_4b;
    uint32_t count_cq_other;
    uint32_t count_raw;
    uint64_t total_payload_bytes;
    uint32_t cq_group_size_first;
    int      has_tokenizer;
    uint64_t tokenizer_offset;
    uint64_t tokenizer_bytes;
} CactSummary;

/* Always returns 0 until ER-040 is formally accepted. */
int cact_er040_runtime_allowed(void);

/* Parse little-endian .cact v3 header from buf[0..len). Returns 0 on success, -1 on error. */
int cact_parse_header(const uint8_t *buf, size_t len, CactHeader *out, char *err, size_t err_cap);

/* Validate all directory records in buf[0..len) and populate summary (and optional recs[max_recs]). */
int cact_validate_directory(const uint8_t *buf, size_t len, const CactHeader *hdr,
                            CactRecord *recs, size_t max_recs, CactSummary *summary,
                            char *err, size_t err_cap);

/* Offline synthetic .cact v3 header/directory verification + ER-040 gate check. */
int cact_header_selftest(void);

#ifdef __cplusplus
}
#endif

#endif /* CACT_HEADER_H */
