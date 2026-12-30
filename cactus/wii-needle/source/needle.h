#ifndef NEEDLE_H
#define NEEDLE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WNL_MAGIC              0x574E4C31U /* "WNL1" */
#define WNL_VERSION            1U
#define WNL_TOK_MAGIC          0x574E4C54U /* "WNLT" */
#define WNL_HDR_BYTES          64U

#define WNL_FLAG_TIED_EMB      (1U << 0)
#define WNL_FLAG_HAS_TOK       (1U << 1)
#define WNL_FLAG_HAS_CONF_HEAD (1U << 2)

enum {
    NEEDLE_MEM_SCRATCH = 0, /* hot per-token scratch & RoPE tables (MEM1 preferred) */
    NEEDLE_MEM_CACHE   = 1, /* encoder activations & KV caches (MEM2) */
    NEEDLE_MEM_META    = 2  /* host byte-swapped f32 tables & tokenizer hash */
};

enum {
    WNL_TK_NORMAL       = 0,
    WNL_TK_UNKNOWN      = 1,
    WNL_TK_CONTROL      = 2,
    WNL_TK_USER_DEFINED = 3,
    WNL_TK_BYTE         = 4
};

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t bits;
    uint32_t group_size;
    uint32_t d_model;
    uint32_t n_enc;
    uint32_t n_dec;
    uint32_t n_heads;
    uint32_t n_kv;
    uint32_t head_dim;
    uint32_t vocab_size;
    uint32_t max_seq_len;
    float    rope_theta;
    float    norm_eps;
    uint32_t flags;
    uint32_t header_crc32;
} WnlHeader;

typedef struct {
    const void  *q; /* int8_t* for q8, uint8_t* for q4, float* for fp32 */
    const float *s; /* NULL for fp32 */
    int rows;
    int cols;
} WnlQMat;

typedef struct {
    const float *in_norm;
    const float *q_norm;
    const float *k_norm;
    float        attn_gate;
    WnlQMat      wq;
    WnlQMat      wk;
    WnlQMat      wv;
    WnlQMat      wo;
} NeedleEncLayer;

typedef struct {
    const float *in_norm;
    const float *self_q_norm;
    const float *self_k_norm;
    float        self_gate;
    WnlQMat      swq;
    WnlQMat      swk;
    WnlQMat      swv;
    WnlQMat      swo;

    const float *cross_norm;
    const float *cross_q_norm;
    const float *cross_k_norm;
    float        cross_gate;
    WnlQMat      cwq;
    WnlQMat      cwk;
    WnlQMat      cwv;
    WnlQMat      cwo;
} NeedleDecLayer;

typedef struct {
    const char *piece;
    uint16_t    len;
    uint8_t     type;
    float       score;
} WnlPiece;

typedef struct {
    int       loaded;
    uint32_t  vocab_size;
    int       pad_id;
    int       eos_id;
    int       bos_id;
    int       unk_id;
    int       add_dummy_prefix;
    int       byte_fallback;
    WnlPiece *pieces;
    int32_t  *hash_keys;   /* open-addressed hash table storing piece IDs (-1 = empty) */
    uint32_t  hash_cap;
    int       byte_ids[256];
    int       markers[16];
    int       n_markers;
} WnlTokenizer;

typedef void *(*NeedleAllocFn)(size_t bytes, int tier, void *ctx);

typedef struct {
    WnlHeader       cfg;
    int             use_ps;
    int             max_enc_len;
    int             max_dec_len;
    int             q_dim;
    int             kv_dim;
    int             kv_rep;

    /* Norm & gate pointers */
    const float    *enc_in_norms;
    const float    *enc_q_norms;
    const float    *enc_k_norms;
    const float    *enc_attn_gates;
    const float    *enc_final_norm;

    const float    *dec_in_norms;
    const float    *dec_self_q_norms;
    const float    *dec_self_k_norms;
    const float    *dec_self_gates;

    const float    *dec_cross_norms;
    const float    *dec_cross_q_norms;
    const float    *dec_cross_k_norms;
    const float    *dec_cross_gates;
    const float    *dec_final_norm;

    WnlQMat         embed;
    WnlQMat         lm_head;
    NeedleEncLayer *enc_layers;
    NeedleDecLayer *dec_layers;

    WnlTokenizer    tok;

    /* Hot scratch buffers (NEEDLE_MEM_SCRATCH -> MEM1) */
    float          *rope_cos;   /* [max_seq, head_dim / 2] */
    float          *rope_sin;   /* [max_seq, head_dim / 2] */
    float          *x;          /* [d_model] */
    float          *h;          /* [d_model] */
    float          *q;          /* [q_dim] */
    float          *ctx;        /* [q_dim] */
    float          *out_vec;    /* [d_model] */
    float          *scores;     /* [max(max_enc_len, max_dec_len)] */
    float          *logits;     /* [vocab_size] */

    /* Encoder & KV caches (NEEDLE_MEM_CACHE -> MEM2) */
    float          *enc_x;       /* [max_enc_len, d_model] */
    float          *enc_q;       /* [max_enc_len, q_dim] */
    float          *enc_k;       /* [max_enc_len, kv_dim] */
    float          *enc_v;       /* [max_enc_len, kv_dim] */
    float          *dec_cross_k; /* [n_dec, max_enc_len, kv_dim] */
    float          *dec_cross_v; /* [n_dec, max_enc_len, kv_dim] */
    float          *dec_self_k;  /* [n_dec, max_dec_len, kv_dim] */
    float          *dec_self_v;  /* [n_dec, max_dec_len, kv_dim] */

    int             enc_len;
    size_t          bytes_scratch;
    size_t          bytes_cache;
    size_t          bytes_meta;

    /* Optional cooperative hook for callers that must keep a UI alive: needle_encode calls it between layers and
     * every few positions; nonzero aborts with NEEDLE_ABORTED. needle_load clears it (NULL = never called). */
    int           (*poll)(void *ud);
    void           *poll_ud;
} NeedleModel;

#define NEEDLE_ABORTED (-2)

typedef void (*NeedleCkptFn)(int stage, int layer_idx, const float *data,
                             int rows, int cols, void *ctx);

typedef struct {
    int      n_tokens;
    int      token_ids[128];
    double   token_prob_geom_mean;
    double   token_prob_min;
    double   token_prob_mean;
    uint64_t tokens_fnv1a64;
    uint64_t text_fnv1a64;
    char     text[1024];
} NeedleGenResult;

uint32_t needle_crc32(const uint8_t *data, size_t len);
uint64_t needle_fnv1a64_bytes(const uint8_t *data, size_t len);
uint64_t needle_fnv1a64_i32_le(const int *vals, int count);
uint64_t needle_fnv1a64_f32_le(const float *vals, int count);

/*
 * Load WNL1 model from `buf[0..len)`.
 * Requirements:
 *   - `buf` MUST remain valid and unmodified for the lifetime of `NeedleModel`.
 *   - `buf` MUST be 32-byte aligned for zero-copy big-endian float32/paired-single/cacheline access.
 *   - `alloc_fn` MUST return pointers aligned to at least 8 bytes (32 bytes recommended on Wii).
 */
const char *needle_load(NeedleModel *m, const uint8_t *buf, size_t len,
                        int max_enc_cap, int max_dec_cap,
                        NeedleAllocFn alloc_fn, void *alloc_ctx);

int needle_tok_encode(const NeedleModel *m, const char *text, int add_bos,
                      int *out_ids, int max_ids);
int needle_tok_decode(const NeedleModel *m, const int *ids, int count,
                      int skip_eos, char *out_text, size_t out_cap);

int needle_encode(NeedleModel *m, const int *enc_ids, int enc_len,
                  NeedleCkptFn ckpt_fn, void *ckpt_ctx);
int needle_decode_step(NeedleModel *m, int pos, int dec_tok_id,
                       NeedleCkptFn ckpt_fn, void *ckpt_ctx,
                       float *out_max_prob);
int needle_generate_greedy(NeedleModel *m, const int *enc_ids, int enc_len,
                           int max_new_tokens, NeedleGenResult *res);

/* Offline synthetic WNL1 q8/q4 + paired-single/reference kernel + tokenizer selftest. */
int needle_selftest(int run_ps_kernels);

#ifdef __cplusplus
}
#endif

#endif /* NEEDLE_H */
