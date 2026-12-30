#include "needle.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#define WNL_HOST_BIG_ENDIAN 1
#elif defined(GEKKO) || defined(__BIG_ENDIAN__)
#define WNL_HOST_BIG_ENDIAN 1
#else
#define WNL_HOST_BIG_ENDIAN 0
#endif

#if defined(GEKKO)
extern void matmul_q8_ps(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d);
extern void matmul_q8_ps_x4(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d, int gs);
extern void matmul_q4_ps(float *xout, const float *x, const uint8_t *w, const float *ws, int n, int d);
extern void matmul_q4_ps_x4(float *xout, const float *x, const uint8_t *w, const float *ws, int n, int d, int gs);
extern void att_dot_ps(float *out, const float *q, const float *k, int stride_bytes, int hs, int count);
extern void att_mix_ps(float *out, const float *a, const float *v, int stride_bytes, int hs, int count);
#endif

/* ------------------------------------------------------------------ byte helpers */
static uint16_t rd_be16(const uint8_t *p) {
    /* Volatile byte loads prevent GCC on big-endian PowerPC from merging unaligned reads into lhz/lfsx. */
    volatile const uint8_t *vp = p;
    return ((uint16_t)vp[0] << 8) | (uint16_t)vp[1];
}

static uint32_t rd_be32(const uint8_t *p) {
    volatile const uint8_t *vp = p;
    return ((uint32_t)vp[0] << 24)
         | ((uint32_t)vp[1] << 16)
         | ((uint32_t)vp[2] << 8)
         | (uint32_t)vp[3];
}

static float rd_be_f32(const uint8_t *p) {
    uint32_t u = rd_be32(p);
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static size_t align32_sz(size_t n) {
    if (n > SIZE_MAX - 31U) return SIZE_MAX;
    return (n + 31U) & ~(size_t)31U;
}

static int checked_mul_sz(size_t a, size_t b, size_t *out) {
    if (a != 0U && b > SIZE_MAX / a) return -1;
    *out = a * b;
    return 0;
}

uint32_t needle_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1U));
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

uint64_t needle_fnv1a64_bytes(const uint8_t *data, size_t len) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)data[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

uint64_t needle_fnv1a64_i32_le(const int *vals, int count) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (int i = 0; i < count; i++) {
        uint32_t v = (uint32_t)vals[i];
        for (int b = 0; b < 4; b++) {
            h ^= (uint64_t)((v >> (b * 8)) & 0xFFU);
            h *= 0x100000001b3ULL;
        }
    }
    return h;
}

uint64_t needle_fnv1a64_f32_le(const float *vals, int count) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (int i = 0; i < count; i++) {
        uint32_t v = 0;
        memcpy(&v, &vals[i], sizeof(v));
        for (int b = 0; b < 4; b++) {
            h ^= (uint64_t)((v >> (b * 8)) & 0xFFU);
            h *= 0x100000001b3ULL;
        }
    }
    return h;
}

static uint32_t fnv1a32_str(const char *s, size_t len) {
    uint32_t h = 0x811c9dc5U;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint8_t)s[i];
        h *= 0x01000193U;
    }
    return h;
}

/* ------------------------------------------------------------------ WNL1 loader */
typedef struct {
    const uint8_t *buf;
    size_t         len;
    size_t         pos;
    NeedleAllocFn  alloc_fn;
    void          *alloc_ctx;
    size_t        *meta_bytes;
} WnlCursor;

static const float *take_f32_block(WnlCursor *c, size_t count, const char **err_out) {
    size_t bytes = 0U;
    if (checked_mul_sz(count, 4U, &bytes) != 0 || bytes > c->len - c->pos) {
        *err_out = "truncated WNL1 float32 block";
        return NULL;
    }
    const uint8_t *src = c->buf + c->pos;
    size_t next_pos = align32_sz(c->pos + bytes);
    if (next_pos > c->len) next_pos = c->len;
    c->pos = next_pos;

#if WNL_HOST_BIG_ENDIAN
    if (((uintptr_t)src & 31U) == 0U) {
        return (const float *)src;
    }
#endif
    size_t alloc_b = align32_sz(bytes ? bytes : 32U);
    if (alloc_b == SIZE_MAX) {
        *err_out = "f32 block size overflow";
        return NULL;
    }
    float *dst = (float *)c->alloc_fn(alloc_b, NEEDLE_MEM_META, c->alloc_ctx);
    if (!dst) {
        *err_out = "OOM allocating f32 block";
        return NULL;
    }
    *c->meta_bytes += alloc_b;
    for (size_t i = 0; i < count; i++) {
        dst[i] = rd_be_f32(src + i * 4U);
    }
    return dst;
}

static int take_qmat(WnlCursor *c, WnlQMat *out, int rows, int cols, uint32_t bits, uint32_t gs, const char **err_out) {
    size_t n = 0U;
    if (rows <= 0 || cols <= 0 || checked_mul_sz((size_t)rows, (size_t)cols, &n) != 0) {
        *err_out = "invalid matrix shape";
        return -1;
    }
    out->rows = rows;
    out->cols = cols;
    if (bits == 32U) {
        out->q = take_f32_block(c, n, err_out);
        out->s = NULL;
        return out->q ? 0 : -1;
    }
    size_t q_bytes = (bits == 8U) ? n : (n / 2U);
    if (q_bytes > c->len - c->pos) {
        *err_out = "truncated WNL1 quantized matrix";
        return -1;
    }
    out->q = c->buf + c->pos;
    size_t next_pos = align32_sz(c->pos + q_bytes);
    if (next_pos > c->len) next_pos = c->len;
    c->pos = next_pos;

    size_t n_groups = n / (size_t)gs;
    out->s = take_f32_block(c, n_groups, err_out);
    return out->s ? 0 : -1;
}

static int parse_hex_byte_token(const char *s, size_t len, uint8_t *out_b) {
    if (len != 6U || s[0] != '<' || s[1] != '0' || (s[2] != 'x' && s[2] != 'X') || s[5] != '>') {
        return -1;
    }
    unsigned v = 0;
    for (int i = 3; i <= 4; i++) {
        char ch = s[i];
        v <<= 4;
        if (ch >= '0' && ch <= '9') v |= (unsigned)(ch - '0');
        else if (ch >= 'a' && ch <= 'f') v |= (unsigned)(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') v |= (unsigned)(ch - 'A' + 10);
        else return -1;
    }
    *out_b = (uint8_t)v;
    return 0;
}

static const char *load_wnlt_tokenizer(WnlCursor *c, NeedleModel *m) {
    if (32U > c->len - c->pos) return "truncated WNLT header";
    const uint8_t *hp = c->buf + c->pos;
    uint32_t tmagic = rd_be32(hp + 0);
    uint32_t tvocab = rd_be32(hp + 4);
    if (tmagic != WNL_TOK_MAGIC || tvocab != m->cfg.vocab_size || tvocab == 0U || tvocab > (1U << 20)) {
        return "invalid WNLT tokenizer header";
    }
    c->pos += 32U;

    WnlTokenizer *tok = &m->tok;
    memset(tok, 0, sizeof(*tok));
    tok->vocab_size       = tvocab;
    tok->pad_id           = (int)(int32_t)rd_be32(hp + 8);
    tok->eos_id           = (int)(int32_t)rd_be32(hp + 12);
    tok->bos_id           = (int)(int32_t)rd_be32(hp + 16);
    tok->unk_id           = (int)(int32_t)rd_be32(hp + 20);
    tok->add_dummy_prefix = rd_be32(hp + 24) != 0U;
    tok->byte_fallback    = rd_be32(hp + 28) != 0U;
    if (tok->eos_id < 0 || (uint32_t)tok->eos_id >= tvocab ||
        tok->bos_id < 0 || (uint32_t)tok->bos_id >= tvocab ||
        tok->unk_id < 0 || (uint32_t)tok->unk_id >= tvocab ||
        tok->pad_id < -1 || (tok->pad_id >= 0 && (uint32_t)tok->pad_id >= tvocab)) {
        return "invalid WNLT special token id";
    }
    for (int i = 0; i < 256; i++) tok->byte_ids[i] = tok->unk_id;

    size_t pbytes = 0U;
    if (checked_mul_sz((size_t)tvocab, sizeof(WnlPiece), &pbytes) != 0) {
        return "WNLT pieces size overflow";
    }
    tok->pieces = (WnlPiece *)c->alloc_fn(pbytes, NEEDLE_MEM_META, c->alloc_ctx);
    if (!tok->pieces) return "OOM allocating tokenizer pieces";
    m->bytes_meta += align32_sz(pbytes);

    uint32_t hcap = 1U;
    while (hcap < tvocab * 2U) hcap <<= 1;
    tok->hash_cap = hcap;
    size_t hbytes = 0U;
    if (checked_mul_sz((size_t)hcap, sizeof(int32_t), &hbytes) != 0) {
        return "WNLT hash size overflow";
    }
    tok->hash_keys = (int32_t *)c->alloc_fn(hbytes, NEEDLE_MEM_META, c->alloc_ctx);
    if (!tok->hash_keys) return "OOM allocating tokenizer hash";
    m->bytes_meta += align32_sz(hbytes);
    for (uint32_t i = 0; i < hcap; i++) tok->hash_keys[i] = -1;

    uint32_t mask = hcap - 1U;
    for (uint32_t id = 0; id < tvocab; id++) {
        if (8U > c->len - c->pos) return "truncated WNLT piece record";
        const uint8_t *rp = c->buf + c->pos;
        float score = rd_be_f32(rp + 0);
        uint16_t ptype = rd_be16(rp + 4);
        uint16_t slen = rd_be16(rp + 6);
        c->pos += 8U;
        if ((size_t)slen > c->len - c->pos) return "truncated WNLT piece bytes";
        const char *str = (const char *)(c->buf + c->pos);
        c->pos += (size_t)slen;

        tok->pieces[id].piece = str;
        tok->pieces[id].len   = slen;
        tok->pieces[id].type  = (uint8_t)ptype;
        tok->pieces[id].score = score;

        if (ptype == WNL_TK_BYTE) {
            uint8_t b = 0;
            if (parse_hex_byte_token(str, slen, &b) == 0) {
                tok->byte_ids[b] = (int)id;
            }
        } else if (ptype == WNL_TK_USER_DEFINED && tok->n_markers < 16) {
            tok->markers[tok->n_markers++] = (int)id;
        }

        uint32_t slot = fnv1a32_str(str, slen) & mask;
        for (uint32_t probe = 0; probe < hcap; probe++) {
            int32_t prev = tok->hash_keys[slot];
            if (prev < 0) {
                tok->hash_keys[slot] = (int32_t)id;
                break;
            }
            if (tok->pieces[prev].len == slen &&
                (slen == 0U || memcmp(tok->pieces[prev].piece, str, slen) == 0)) {
                tok->hash_keys[slot] = (int32_t)id;
                break;
            }
            slot = (slot + 1U) & mask;
        }
    }

    /* Sort USER_DEFINED markers by descending length for longest-prefix matching. */
    for (int i = 1; i < tok->n_markers; i++) {
        int cur = tok->markers[i];
        int j = i - 1;
        while (j >= 0 && tok->pieces[tok->markers[j]].len < tok->pieces[cur].len) {
            tok->markers[j + 1] = tok->markers[j];
            j--;
        }
        tok->markers[j + 1] = cur;
    }

    tok->loaded = 1;
    return NULL;
}

const char *needle_load(NeedleModel *m, const uint8_t *buf, size_t len,
                        int max_enc_cap, int max_dec_cap,
                        NeedleAllocFn alloc_fn, void *alloc_ctx) {
    if (!m || !buf || !alloc_fn) return "null argument";
    memset(m, 0, sizeof(*m));
    m->use_ps = 1;

    if (((uintptr_t)buf & 31U) != 0U) return "WNL1 buffer must be 32-byte aligned";
    if (len < WNL_HDR_BYTES) return "buffer smaller than WNL1 64-byte header";

    WnlHeader *h = &m->cfg;
    h->magic        = rd_be32(buf + 0);
    h->version      = rd_be32(buf + 4);
    h->bits         = rd_be32(buf + 8);
    h->group_size   = rd_be32(buf + 12);
    h->d_model      = rd_be32(buf + 16);
    h->n_enc        = rd_be32(buf + 20);
    h->n_dec        = rd_be32(buf + 24);
    h->n_heads      = rd_be32(buf + 28);
    h->n_kv         = rd_be32(buf + 32);
    h->head_dim     = rd_be32(buf + 36);
    h->vocab_size   = rd_be32(buf + 40);
    h->max_seq_len  = rd_be32(buf + 44);
    h->rope_theta   = rd_be_f32(buf + 48);
    h->norm_eps     = rd_be_f32(buf + 52);
    h->flags        = rd_be32(buf + 56);
    h->header_crc32 = rd_be32(buf + 60);

    if (h->magic != WNL_MAGIC || h->version != WNL_VERSION) return "bad WNL1 magic or version";
    if (needle_crc32(buf, 60U) != h->header_crc32) return "WNL1 header CRC32 mismatch";
    if (h->flags & ~(WNL_FLAG_TIED_EMB | WNL_FLAG_HAS_TOK)) return "unsupported WNL1 flags";
    if (h->bits != 4U && h->bits != 8U && h->bits != 32U) return "unsupported WNL1 quant bits";
    if (h->group_size == 0U || (h->bits == 4U && (h->group_size & 7U) != 0U)) {
        return "invalid WNL1 group_size";
    }
    if (h->d_model == 0U || h->d_model > 16384U ||
        h->n_enc == 0U || h->n_enc > 256U ||
        h->n_dec == 0U || h->n_dec > 256U ||
        h->n_heads == 0U || h->n_heads > 256U ||
        h->n_kv == 0U || (h->n_heads % h->n_kv) != 0U ||
        h->head_dim == 0U || h->head_dim > 1024U || (h->head_dim & 1U) != 0U ||
        h->vocab_size == 0U || h->vocab_size > 1048576U ||
        h->max_seq_len == 0U || h->max_seq_len > 65536U ||
        !isfinite(h->rope_theta) || h->rope_theta <= 0.0f ||
        !isfinite(h->norm_eps) || h->norm_eps <= 0.0f) {
        return "invalid WNL1 geometry";
    }
    uint64_t q_dim64  = (uint64_t)h->n_heads * (uint64_t)h->head_dim;
    uint64_t kv_dim64 = (uint64_t)h->n_kv * (uint64_t)h->head_dim;
    if (q_dim64 > 65536ULL || kv_dim64 > 65536ULL ||
        (h->d_model % h->group_size) != 0U ||
        (q_dim64 % (uint64_t)h->group_size) != 0ULL ||
        (kv_dim64 % (uint64_t)h->group_size) != 0ULL) {
        return "WNL1 geometry incompatible with group_size";
    }

    m->q_dim  = (int)q_dim64;
    m->kv_dim = (int)kv_dim64;
    m->kv_rep = (int)(h->n_heads / h->n_kv);

    int hdr_seq = (int)h->max_seq_len;
    m->max_enc_len = (max_enc_cap > 0 && max_enc_cap < hdr_seq) ? max_enc_cap : hdr_seq;
    m->max_dec_len = (max_dec_cap > 0 && max_dec_cap < hdr_seq) ? max_dec_cap : hdr_seq;

    WnlCursor cur = {buf, len, WNL_HDR_BYTES, alloc_fn, alloc_ctx, &m->bytes_meta};
    const char *err = NULL;

    int d = (int)h->d_model;
    int hd = (int)h->head_dim;
    int ne = (int)h->n_enc;
    int nd = (int)h->n_dec;
    int vs = (int)h->vocab_size;

    m->enc_in_norms     = take_f32_block(&cur, (size_t)ne * (size_t)d, &err);  if (!m->enc_in_norms) return err;
    m->enc_q_norms      = take_f32_block(&cur, (size_t)ne * (size_t)hd, &err); if (!m->enc_q_norms) return err;
    m->enc_k_norms      = take_f32_block(&cur, (size_t)ne * (size_t)hd, &err); if (!m->enc_k_norms) return err;
    m->enc_attn_gates   = take_f32_block(&cur, (size_t)ne, &err);              if (!m->enc_attn_gates) return err;
    m->enc_final_norm   = take_f32_block(&cur, (size_t)d, &err);               if (!m->enc_final_norm) return err;

    m->dec_in_norms     = take_f32_block(&cur, (size_t)nd * (size_t)d, &err);  if (!m->dec_in_norms) return err;
    m->dec_self_q_norms = take_f32_block(&cur, (size_t)nd * (size_t)hd, &err); if (!m->dec_self_q_norms) return err;
    m->dec_self_k_norms = take_f32_block(&cur, (size_t)nd * (size_t)hd, &err); if (!m->dec_self_k_norms) return err;
    m->dec_self_gates   = take_f32_block(&cur, (size_t)nd, &err);              if (!m->dec_self_gates) return err;

    m->dec_cross_norms   = take_f32_block(&cur, (size_t)nd * (size_t)d, &err);  if (!m->dec_cross_norms) return err;
    m->dec_cross_q_norms = take_f32_block(&cur, (size_t)nd * (size_t)hd, &err); if (!m->dec_cross_q_norms) return err;
    m->dec_cross_k_norms = take_f32_block(&cur, (size_t)nd * (size_t)hd, &err); if (!m->dec_cross_k_norms) return err;
    m->dec_cross_gates   = take_f32_block(&cur, (size_t)nd, &err);              if (!m->dec_cross_gates) return err;
    m->dec_final_norm    = take_f32_block(&cur, (size_t)d, &err);               if (!m->dec_final_norm) return err;

    size_t el_bytes = (size_t)ne * sizeof(NeedleEncLayer);
    size_t dl_bytes = (size_t)nd * sizeof(NeedleDecLayer);
    m->enc_layers = (NeedleEncLayer *)alloc_fn(el_bytes, NEEDLE_MEM_META, alloc_ctx);
    m->dec_layers = (NeedleDecLayer *)alloc_fn(dl_bytes, NEEDLE_MEM_META, alloc_ctx);
    if (!m->enc_layers || !m->dec_layers) return "OOM allocating layer tables";
    m->bytes_meta += align32_sz(el_bytes) + align32_sz(dl_bytes);

    if (take_qmat(&cur, &m->embed, vs, d, h->bits, h->group_size, &err) != 0) return err;

    for (int l = 0; l < ne; l++) {
        NeedleEncLayer *el = &m->enc_layers[l];
        el->in_norm   = m->enc_in_norms + (size_t)l * (size_t)d;
        el->q_norm    = m->enc_q_norms + (size_t)l * (size_t)hd;
        el->k_norm    = m->enc_k_norms + (size_t)l * (size_t)hd;
        el->attn_gate = m->enc_attn_gates[l];
        if (take_qmat(&cur, &el->wq, m->q_dim,  d,        h->bits, h->group_size, &err) != 0) return err;
        if (take_qmat(&cur, &el->wk, m->kv_dim, d,        h->bits, h->group_size, &err) != 0) return err;
        if (take_qmat(&cur, &el->wv, m->kv_dim, d,        h->bits, h->group_size, &err) != 0) return err;
        if (take_qmat(&cur, &el->wo, d,         m->q_dim, h->bits, h->group_size, &err) != 0) return err;
    }

    for (int l = 0; l < nd; l++) {
        NeedleDecLayer *dl = &m->dec_layers[l];
        dl->in_norm      = m->dec_in_norms + (size_t)l * (size_t)d;
        dl->self_q_norm  = m->dec_self_q_norms + (size_t)l * (size_t)hd;
        dl->self_k_norm  = m->dec_self_k_norms + (size_t)l * (size_t)hd;
        dl->self_gate    = m->dec_self_gates[l];
        if (take_qmat(&cur, &dl->swq, m->q_dim,  d,        h->bits, h->group_size, &err) != 0) return err;
        if (take_qmat(&cur, &dl->swk, m->kv_dim, d,        h->bits, h->group_size, &err) != 0) return err;
        if (take_qmat(&cur, &dl->swv, m->kv_dim, d,        h->bits, h->group_size, &err) != 0) return err;
        if (take_qmat(&cur, &dl->swo, d,         m->q_dim, h->bits, h->group_size, &err) != 0) return err;

        dl->cross_norm   = m->dec_cross_norms + (size_t)l * (size_t)d;
        dl->cross_q_norm = m->dec_cross_q_norms + (size_t)l * (size_t)hd;
        dl->cross_k_norm = m->dec_cross_k_norms + (size_t)l * (size_t)hd;
        dl->cross_gate   = m->dec_cross_gates[l];
        if (take_qmat(&cur, &dl->cwq, m->q_dim,  d,        h->bits, h->group_size, &err) != 0) return err;
        if (take_qmat(&cur, &dl->cwk, m->kv_dim, d,        h->bits, h->group_size, &err) != 0) return err;
        if (take_qmat(&cur, &dl->cwv, m->kv_dim, d,        h->bits, h->group_size, &err) != 0) return err;
        if (take_qmat(&cur, &dl->cwo, d,         m->q_dim, h->bits, h->group_size, &err) != 0) return err;
    }

    if ((h->flags & WNL_FLAG_TIED_EMB) == 0U) {
        if (take_qmat(&cur, &m->lm_head, vs, d, h->bits, h->group_size, &err) != 0) return err;
    } else {
        m->lm_head = m->embed;
    }

    if (h->flags & WNL_FLAG_HAS_TOK) {
        err = load_wnlt_tokenizer(&cur, m);
        if (err) return err;
    }

    /* Hot scratch buffers (NEEDLE_MEM_SCRATCH -> MEM1) */
    int max_seq = (m->max_enc_len > m->max_dec_len) ? m->max_enc_len : m->max_dec_len;
    int half = hd / 2;

    #define ALLOC_MEM_ARRAY(ptr, cnt_a, cnt_b, cnt_c, tier, bytes_acc, oom_msg) do { \
        size_t _n1 = 0U, _n2 = 0U, _nb = 0U, _ab = 0U; \
        if (checked_mul_sz((size_t)(cnt_a), (size_t)(cnt_b), &_n1) != 0 || \
            checked_mul_sz(_n1, (size_t)(cnt_c), &_n2) != 0 || \
            checked_mul_sz(_n2, sizeof(float), &_nb) != 0) { \
            return "buffer size overflow"; \
        } \
        _ab = align32_sz(_nb ? _nb : 32U); \
        if (_ab == SIZE_MAX) return "buffer alignment overflow"; \
        (ptr) = (float *)alloc_fn(_ab, (tier), alloc_ctx); \
        if (!(ptr)) return (oom_msg); \
        if (((uintptr_t)(ptr) & 7U) != 0U) return "allocator returned <8-byte aligned pointer"; \
        (bytes_acc) += _ab; \
    } while (0)

    ALLOC_MEM_ARRAY(m->rope_cos, max_seq, half, 1, NEEDLE_MEM_SCRATCH, m->bytes_scratch, "OOM allocating hot scratch");
    ALLOC_MEM_ARRAY(m->rope_sin, max_seq, half, 1, NEEDLE_MEM_SCRATCH, m->bytes_scratch, "OOM allocating hot scratch");
    ALLOC_MEM_ARRAY(m->x,        d,       1,    1, NEEDLE_MEM_SCRATCH, m->bytes_scratch, "OOM allocating hot scratch");
    ALLOC_MEM_ARRAY(m->h,        d,       1,    1, NEEDLE_MEM_SCRATCH, m->bytes_scratch, "OOM allocating hot scratch");
    ALLOC_MEM_ARRAY(m->q,        m->q_dim,1,    1, NEEDLE_MEM_SCRATCH, m->bytes_scratch, "OOM allocating hot scratch");
    ALLOC_MEM_ARRAY(m->ctx,      m->q_dim,1,    1, NEEDLE_MEM_SCRATCH, m->bytes_scratch, "OOM allocating hot scratch");
    ALLOC_MEM_ARRAY(m->out_vec,  d,       1,    1, NEEDLE_MEM_SCRATCH, m->bytes_scratch, "OOM allocating hot scratch");
    ALLOC_MEM_ARRAY(m->scores,   max_seq, 1,    1, NEEDLE_MEM_SCRATCH, m->bytes_scratch, "OOM allocating hot scratch");
    ALLOC_MEM_ARRAY(m->logits,   vs,      1,    1, NEEDLE_MEM_SCRATCH, m->bytes_scratch, "OOM allocating hot scratch");

    for (int pos = 0; pos < max_seq; pos++) {
        for (int j = 0; j < half; j++) {
            float inv_freq = 1.0f / powf(h->rope_theta, (float)(2 * j) / (float)hd);
            float freq = (float)pos * inv_freq;
            m->rope_cos[(size_t)pos * (size_t)half + (size_t)j] = cosf(freq);
            m->rope_sin[(size_t)pos * (size_t)half + (size_t)j] = sinf(freq);
        }
    }

    /* Encoder & KV caches (NEEDLE_MEM_CACHE -> MEM2).
     * enc_q, enc_k, and enc_v are only live during encoder self-attention in needle_encode() before
     * dec_cross_k is written, so alias them inside dec_cross_k whenever its footprint and 32-byte
     * sub-slice alignment cover all three buffers (saves 1.00 MiB of MEM2 at max_enc_len=256). */
    ALLOC_MEM_ARRAY(m->enc_x,       m->max_enc_len, d,              1,         NEEDLE_MEM_CACHE, m->bytes_cache, "OOM allocating KV/encoder cache");
    ALLOC_MEM_ARRAY(m->dec_cross_k, nd,             m->max_enc_len, m->kv_dim, NEEDLE_MEM_CACHE, m->bytes_cache, "OOM allocating KV/encoder cache");
    ALLOC_MEM_ARRAY(m->dec_cross_v, nd,             m->max_enc_len, m->kv_dim, NEEDLE_MEM_CACHE, m->bytes_cache, "OOM allocating KV/encoder cache");
    if ((size_t)nd * (size_t)m->kv_dim >= (size_t)m->q_dim + 2U * (size_t)m->kv_dim &&
        (((size_t)m->max_enc_len * (size_t)m->q_dim * sizeof(float)) & 31U) == 0U &&
        (((size_t)m->max_enc_len * (size_t)m->kv_dim * sizeof(float)) & 31U) == 0U) {
        m->enc_q = m->dec_cross_k;
        m->enc_k = m->enc_q + (size_t)m->max_enc_len * (size_t)m->q_dim;
        m->enc_v = m->enc_k + (size_t)m->max_enc_len * (size_t)m->kv_dim;
    } else {
        ALLOC_MEM_ARRAY(m->enc_q,   m->max_enc_len, m->q_dim,       1,         NEEDLE_MEM_CACHE, m->bytes_cache, "OOM allocating KV/encoder cache");
        ALLOC_MEM_ARRAY(m->enc_k,   m->max_enc_len, m->kv_dim,      1,         NEEDLE_MEM_CACHE, m->bytes_cache, "OOM allocating KV/encoder cache");
        ALLOC_MEM_ARRAY(m->enc_v,   m->max_enc_len, m->kv_dim,      1,         NEEDLE_MEM_CACHE, m->bytes_cache, "OOM allocating KV/encoder cache");
    }
    ALLOC_MEM_ARRAY(m->dec_self_k,  nd,             m->max_dec_len, m->kv_dim, NEEDLE_MEM_CACHE, m->bytes_cache, "OOM allocating KV/encoder cache");
    ALLOC_MEM_ARRAY(m->dec_self_v,  nd,             m->max_dec_len, m->kv_dim, NEEDLE_MEM_CACHE, m->bytes_cache, "OOM allocating KV/encoder cache");

    #undef ALLOC_MEM_ARRAY
    return NULL;
}

/* ------------------------------------------------------------------ WNLT tokenizer */
static int tok_lookup(const WnlTokenizer *tok, const char *s, size_t len, int normal_only) {
    if (!tok->loaded || tok->hash_cap == 0U) return -1;
    uint32_t mask = tok->hash_cap - 1U;
    uint32_t slot = fnv1a32_str(s, len) & mask;
    for (uint32_t probe = 0; probe < tok->hash_cap; probe++) {
        int32_t id = tok->hash_keys[slot];
        if (id < 0) return -1;
        if ((!normal_only || tok->pieces[id].type == WNL_TK_NORMAL) &&
            tok->pieces[id].len == len &&
            (len == 0U || memcmp(tok->pieces[id].piece, s, len) == 0)) {
            return (int)id;
        }
        slot = (slot + 1U) & mask;
    }
    return -1;
}

static size_t utf8_cp_len(const char *s, size_t rem) {
    if (rem == 0U) return 0U;
    uint8_t c = (uint8_t)s[0];
    size_t l = 1U;
    if ((c & 0x80U) == 0U) return 1U;
    else if ((c & 0xE0U) == 0xC0U) l = 2U;
    else if ((c & 0xF0U) == 0xE0U) l = 3U;
    else if ((c & 0xF8U) == 0xF0U) l = 4U;
    else return 1U;
    if (l > rem) return 1U;
    for (size_t k = 1U; k < l; k++) {
        if (((uint8_t)s[k] & 0xC0U) != 0x80U) return 1U;
    }
    return l;
}

typedef struct {
    uint16_t off;
    uint16_t len;
} SymSpan;

static int bpe_segment(const WnlTokenizer *tok, const char *seg, size_t seg_len,
                       int *out_ids, int pos, int max_ids) {
    if (seg_len == 0U) return pos;
    enum { MAX_SYMS = 2048 };
    SymSpan syms[MAX_SYMS];
    int n_syms = 0;
    size_t i = 0U;
    while (i < seg_len) {
        if (n_syms >= MAX_SYMS) return -1;
        size_t cl = utf8_cp_len(seg + i, seg_len - i);
        syms[n_syms].off = (uint16_t)i;
        syms[n_syms].len = (uint16_t)cl;
        n_syms++;
        i += cl;
    }

    char pair_buf[512];
    while (n_syms > 1) {
        float best_score = 0.0f;
        int best_j = -1;
        for (int j = 0; j < n_syms - 1; j++) {
            size_t l1 = syms[j].len;
            size_t l2 = syms[j + 1].len;
            if (l1 + l2 >= sizeof(pair_buf)) continue;
            memcpy(pair_buf, seg + syms[j].off, l1);
            memcpy(pair_buf + l1, seg + syms[j + 1].off, l2);
            int id = tok_lookup(tok, pair_buf, l1 + l2, 1);
            if (id >= 0) {
                float sc = tok->pieces[id].score;
                if (best_j < 0 || sc > best_score) {
                    best_score = sc;
                    best_j = j;
                }
            }
        }
        if (best_j < 0) break;
        syms[best_j].len = (uint16_t)(syms[best_j].len + syms[best_j + 1].len);
        for (int k = best_j + 1; k < n_syms - 1; k++) {
            syms[k] = syms[k + 1];
        }
        n_syms--;
    }

    for (int s = 0; s < n_syms; s++) {
        const char *p = seg + syms[s].off;
        size_t l = syms[s].len;
        int id = tok_lookup(tok, p, l, 1);
        if (id >= 0) {
            if (pos >= max_ids) return -1;
            out_ids[pos++] = id;
        } else if (tok->byte_fallback) {
            for (size_t b = 0; b < l; b++) {
                if (pos >= max_ids) return -1;
                out_ids[pos++] = tok->byte_ids[(uint8_t)p[b]];
            }
        } else {
            if (pos >= max_ids) return -1;
            out_ids[pos++] = tok->unk_id;
        }
    }
    return pos;
}

int needle_tok_encode(const NeedleModel *m, const char *text, int add_bos,
                      int *out_ids, int max_ids) {
    if (!m || !m->tok.loaded || !text || !out_ids || max_ids <= 0) return -1;
    const WnlTokenizer *tok = &m->tok;

    int count = 0;
    if (add_bos) {
        if (count >= max_ids) return -1;
        out_ids[count++] = tok->bos_id;
    }
    if (text[0] == '\0') return count;

    /* Replace ' ' with UTF-8 U+2581 (\xE2\x96\x81), optionally prepending U+2581. */
    char esc_buf[4096];
    size_t esc_len = 0U;
    if (tok->add_dummy_prefix) {
        if (esc_len + 3U >= sizeof(esc_buf)) return -1;
        esc_buf[esc_len++] = (char)0xE2;
        esc_buf[esc_len++] = (char)0x96;
        esc_buf[esc_len++] = (char)0x81;
    }
    for (size_t i = 0; text[i] != '\0'; i++) {
        if (text[i] == ' ') {
            if (esc_len + 3U >= sizeof(esc_buf)) return -1;
            esc_buf[esc_len++] = (char)0xE2;
            esc_buf[esc_len++] = (char)0x96;
            esc_buf[esc_len++] = (char)0x81;
        } else {
            if (esc_len + 1U >= sizeof(esc_buf)) return -1;
            esc_buf[esc_len++] = text[i];
        }
    }
    esc_buf[esc_len] = '\0';

    size_t seg_start = 0U;
    size_t i = 0U;
    while (i < esc_len) {
        int matched_id = -1;
        for (int mi = 0; mi < tok->n_markers; mi++) {
            int mid = tok->markers[mi];
            size_t mlen = tok->pieces[mid].len;
            if (mlen > 0U && i + mlen <= esc_len &&
                memcmp(esc_buf + i, tok->pieces[mid].piece, mlen) == 0) {
                matched_id = mid;
                break;
            }
        }
        if (matched_id >= 0) {
            if (i > seg_start) {
                count = bpe_segment(tok, esc_buf + seg_start, i - seg_start, out_ids, count, max_ids);
                if (count < 0) return -1;
            }
            if (count >= max_ids) return -1;
            out_ids[count++] = matched_id;
            i += tok->pieces[matched_id].len;
            seg_start = i;
        } else {
            i++;
        }
    }
    if (esc_len > seg_start) {
        count = bpe_segment(tok, esc_buf + seg_start, esc_len - seg_start, out_ids, count, max_ids);
        if (count < 0) return -1;
    }
    return count;
}

typedef struct {
    char   *out;
    size_t  cap;
    size_t  j;
    int     add_dummy_prefix;
    int     seen_first;
    uint8_t pend[3];
    int     pend_len;
} TokDecState;

static void dec_emit_char(TokDecState *st, uint8_t ch, int is_sp_space) {
    if (is_sp_space) {
        if (st->add_dummy_prefix && !st->seen_first && st->j == 0U) {
            st->seen_first = 1;
            return;
        }
        st->seen_first = 1;
        if (st->j + 1U < st->cap) st->out[st->j++] = ' ';
        return;
    }
    if (st->add_dummy_prefix && !st->seen_first && st->j == 0U && ch == ' ') {
        st->seen_first = 1;
        return;
    }
    st->seen_first = 1;
    if (st->j + 1U < st->cap) st->out[st->j++] = (char)ch;
}

static void dec_push_byte(TokDecState *st, uint8_t b) {
    st->pend[st->pend_len++] = b;
    while (st->pend_len > 0) {
        if (st->pend_len == 1) {
            if (st->pend[0] == 0xE2U) break;
            dec_emit_char(st, st->pend[0], 0);
            st->pend_len = 0;
        } else if (st->pend_len == 2) {
            if (st->pend[0] == 0xE2U && st->pend[1] == 0x96U) break;
            dec_emit_char(st, st->pend[0], 0);
            st->pend[0] = st->pend[1];
            st->pend_len = 1;
        } else {
            if (st->pend[0] == 0xE2U && st->pend[1] == 0x96U && st->pend[2] == 0x81U) {
                dec_emit_char(st, 0, 1);
                st->pend_len = 0;
            } else {
                dec_emit_char(st, st->pend[0], 0);
                st->pend[0] = st->pend[1];
                st->pend[1] = st->pend[2];
                st->pend_len = 2;
            }
        }
    }
}

int needle_tok_decode(const NeedleModel *m, const int *ids, int count,
                      int skip_eos, char *out_text, size_t out_cap) {
    if (!m || !m->tok.loaded || !out_text || out_cap == 0U || count < 0 || (count > 0 && !ids)) {
        return -1;
    }
    const WnlTokenizer *tok = &m->tok;
    TokDecState st;
    memset(&st, 0, sizeof(st));
    st.out = out_text;
    st.cap = out_cap;
    st.add_dummy_prefix = tok->add_dummy_prefix;

    for (int i = 0; i < count; i++) {
        int id = ids[i];
        if (id < 0 || (uint32_t)id >= tok->vocab_size) continue;
        if (skip_eos && id == tok->eos_id) continue;
        const WnlPiece *p = &tok->pieces[id];
        if (p->type == WNL_TK_BYTE) {
            uint8_t b = 0;
            if (parse_hex_byte_token(p->piece, p->len, &b) == 0) {
                dec_push_byte(&st, b);
            }
        } else if (p->type == WNL_TK_CONTROL || p->type == WNL_TK_UNKNOWN) {
            continue;
        } else {
            for (uint16_t k = 0; k < p->len; k++) {
                dec_push_byte(&st, (uint8_t)p->piece[k]);
            }
        }
    }
    for (int k = 0; k < st.pend_len; k++) {
        dec_emit_char(&st, st.pend[k], 0);
    }
    out_text[st.j] = '\0';
    return (int)st.j;
}

/* ------------------------------------------------------------------ kernels */
static void zc_rms_norm(float *out, const float *x, const float *w, int dim, float eps) {
    float ss = 0.0f;
    for (int i = 0; i < dim; i++) {
        ss += x[i] * x[i];
    }
    float inv = 1.0f / sqrtf(ss / (float)dim + eps);
    for (int i = 0; i < dim; i++) {
        out[i] = (x[i] * inv) * (1.0f + w[i]);
    }
}

static float sigmoidf_clamped(float x) {
    if (x > 40.0f) x = 40.0f;
    if (x < -40.0f) x = -40.0f;
    return 1.0f / (1.0f + expf(-x));
}

static void apply_rope(float *vec, const float *cos_row, const float *sin_row, int head_dim) {
    int half = head_dim / 2;
    for (int j = 0; j < half; j++) {
        float x1 = vec[j];
        float x2 = vec[j + half];
        float c  = cos_row[j];
        float s  = sin_row[j];
        vec[j]        = x1 * c - x2 * s;
        vec[j + half] = x2 * c + x1 * s;
    }
}

static void softmax_inplace(float *x, int n) {
    float m = x[0];
    for (int i = 1; i < n; i++) {
        if (x[i] > m) m = x[i];
    }
    float sum = 0.0f;
    for (int i = 0; i < n; i++) {
        float e = expf(x[i] - m);
        x[i] = e;
        sum += e;
    }
    float inv = 1.0f / sum;
    for (int i = 0; i < n; i++) {
        x[i] *= inv;
    }
}

static void dequant_embed_row(float *out, const WnlQMat *emb, int tok_id,
                              uint32_t bits, uint32_t gs, float scale_emb) {
    int d = emb->cols;
    if (tok_id < 0 || tok_id >= emb->rows) tok_id = 0;
    if (bits == 32U) {
        const float *src = (const float *)emb->q + (size_t)tok_id * (size_t)d;
        for (int i = 0; i < d; i++) out[i] = src[i] * scale_emb;
        return;
    }
    int ng = d / (int)gs;
    const float *sr = emb->s + (size_t)tok_id * (size_t)ng;
    if (bits == 8U) {
        const int8_t *qr = (const int8_t *)emb->q + (size_t)tok_id * (size_t)d;
        for (int g = 0; g < ng; g++) {
            float sc = sr[g] * scale_emb;
            const int8_t *qg = qr + (size_t)g * (size_t)gs;
            float *og = out + (size_t)g * (size_t)gs;
            for (uint32_t k = 0; k < gs; k++) {
                og[k] = (float)qg[k] * sc;
            }
        }
    } else {
        const uint8_t *qr = (const uint8_t *)emb->q + (size_t)tok_id * (size_t)(d / 2);
        for (int g = 0; g < ng; g++) {
            float sc = sr[g] * scale_emb;
            const uint8_t *qg = qr + (size_t)g * (size_t)(gs / 2U);
            float *og = out + (size_t)g * (size_t)gs;
            for (uint32_t k = 0; k < gs; k += 2U) {
                uint8_t b = qg[k >> 1];
                int hi = (int)(((b >> 4) & 0x0FU) ^ 8U) - 8;
                int lo = (int)((b & 0x0FU) ^ 8U) - 8;
                og[k]     = (float)hi * sc;
                og[k + 1] = (float)lo * sc;
            }
        }
    }
}

static void matmul_scalar_q8(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d, int gs) {
    int ng = n / gs;
    for (int r = 0; r < d; r++) {
        const int8_t *wr = w + (size_t)r * (size_t)n;
        const float *sr  = ws + (size_t)r * (size_t)ng;
        float row_sum = 0.0f;
        for (int g = 0; g < ng; g++) {
            const int8_t *wg = wr + (size_t)g * (size_t)gs;
            const float *xg  = x + (size_t)g * (size_t)gs;
            float gsum = 0.0f;
            for (int k = 0; k < gs; k++) {
                gsum += (float)wg[k] * xg[k];
            }
            row_sum += gsum * sr[g];
        }
        xout[r] = row_sum;
    }
}

static void matmul_scalar_q4(float *xout, const float *x, const uint8_t *w, const float *ws, int n, int d, int gs) {
    int ng = n / gs;
    int half_n = n / 2;
    int half_gs = gs / 2;
    for (int r = 0; r < d; r++) {
        const uint8_t *wr = w + (size_t)r * (size_t)half_n;
        const float *sr   = ws + (size_t)r * (size_t)ng;
        float row_sum = 0.0f;
        for (int g = 0; g < ng; g++) {
            const uint8_t *wg = wr + (size_t)g * (size_t)half_gs;
            const float *xg   = x + (size_t)g * (size_t)gs;
            float gsum = 0.0f;
            for (int k = 0; k < gs; k += 2) {
                uint8_t b = wg[k >> 1];
                int hi = (int)(((b >> 4) & 0x0FU) ^ 8U) - 8;
                int lo = (int)((b & 0x0FU) ^ 8U) - 8;
                gsum += (float)hi * xg[k] + (float)lo * xg[k + 1];
            }
            row_sum += gsum * sr[g];
        }
        xout[r] = row_sum;
    }
}

static void matmul_dispatch(const NeedleModel *m, float *xout, const float *x, const WnlQMat *w) {
    int n = w->cols;
    int d = w->rows;
    int gs = (int)m->cfg.group_size;

    if (m->cfg.bits == 32U) {
        const float *wf = (const float *)w->q;
        for (int r = 0; r < d; r++) {
            const float *wr = wf + (size_t)r * (size_t)n;
            float s = 0.0f;
            for (int k = 0; k < n; k++) s += wr[k] * x[k];
            xout[r] = s;
        }
        return;
    }

#if defined(GEKKO)
    if (m->use_ps && n >= 32 && (n % 32) == 0 && d > 0 && gs == 32) {
        int d4 = d & ~3;
        if (m->cfg.bits == 8U) {
            const int8_t *wq = (const int8_t *)w->q;
            if (d4 > 0) matmul_q8_ps_x4(xout, x, wq, w->s, n, d4, gs);
            if (d4 < d) matmul_q8_ps(xout + d4, x, wq + (size_t)d4 * (size_t)n,
                                     w->s + (size_t)d4 * (size_t)(n / gs), n, d - d4);
            return;
        }
        if (m->cfg.bits == 4U) {
            const uint8_t *wq = (const uint8_t *)w->q;
            if (d4 > 0) matmul_q4_ps_x4(xout, x, wq, w->s, n, d4, gs);
            if (d4 < d) matmul_q4_ps(xout + d4, x, wq + (size_t)d4 * (size_t)(n / 2),
                                     w->s + (size_t)d4 * (size_t)(n / gs), n, d - d4);
            return;
        }
    }
#endif

    if (m->cfg.bits == 8U) {
        matmul_scalar_q8(xout, x, (const int8_t *)w->q, w->s, n, d, gs);
    } else {
        matmul_scalar_q4(xout, x, (const uint8_t *)w->q, w->s, n, d, gs);
    }
}

static void att_dot_dispatch(const NeedleModel *m, float *out, const float *q, const float *k,
                             int stride_floats, int hs, int count) {
#if defined(GEKKO)
    if (m->use_ps && hs >= 2 && (hs & 1) == 0) {
        att_dot_ps(out, q, k, stride_floats * (int)sizeof(float), hs, count);
        return;
    }
#else
    (void)m;
#endif
    for (int t = 0; t < count; t++) {
        const float *kt = k + (size_t)t * (size_t)stride_floats;
        float s = 0.0f;
        for (int i = 0; i < hs; i++) s += q[i] * kt[i];
        out[t] = s;
    }
}

static void att_mix_dispatch(const NeedleModel *m, float *out, const float *a, const float *v,
                             int stride_floats, int hs, int count) {
#if defined(GEKKO)
    if (m->use_ps && hs >= 2 && (hs & 1) == 0) {
        att_mix_ps(out, a, v, stride_floats * (int)sizeof(float), hs, count);
        return;
    }
#else
    (void)m;
#endif
    for (int t = 0; t < count; t++) {
        const float *vt = v + (size_t)t * (size_t)stride_floats;
        float at = a[t];
        for (int i = 0; i < hs; i++) out[i] += at * vt[i];
    }
}

/* ------------------------------------------------------------------ Encoder & Decoder */
/* Run the optional poll hook every 8 positions (t = 0 included, so also between layers). */
static int poll_abort(const NeedleModel *m, int t) {
    return m->poll && (t & 7) == 0 && m->poll(m->poll_ud) != 0;
}

int needle_encode(NeedleModel *m, const int *enc_ids, int enc_len,
                  NeedleCkptFn ckpt_fn, void *ckpt_ctx) {
    if (!m || !enc_ids || enc_len <= 0 || enc_len > m->max_enc_len) return -1;

    int d      = (int)m->cfg.d_model;
    int nh     = (int)m->cfg.n_heads;
    int nkv    = (int)m->cfg.n_kv;
    int hd     = (int)m->cfg.head_dim;
    int vs     = (int)m->cfg.vocab_size;
    int half   = hd / 2;
    float eps  = m->cfg.norm_eps;
    float scale_emb  = sqrtf((float)d);
    float attn_scale = 1.0f / sqrtf((float)hd);

    for (int t = 0; t < enc_len; t++) {
        if (enc_ids[t] < 0 || enc_ids[t] >= vs) return -1;
    }

    m->enc_len = enc_len;
    for (int t = 0; t < enc_len; t++) {
        dequant_embed_row(m->enc_x + (size_t)t * (size_t)d, &m->embed, enc_ids[t],
                          m->cfg.bits, m->cfg.group_size, scale_emb);
    }

    for (int l = 0; l < (int)m->cfg.n_enc; l++) {
        const NeedleEncLayer *el = &m->enc_layers[l];
        for (int t = 0; t < enc_len; t++) {
            if (poll_abort(m, t)) return NEEDLE_ABORTED;
            float *xt = m->enc_x + (size_t)t * (size_t)d;
            float *qt = m->enc_q + (size_t)t * (size_t)m->q_dim;
            float *kt = m->enc_k + (size_t)t * (size_t)m->kv_dim;
            float *vt = m->enc_v + (size_t)t * (size_t)m->kv_dim;

            zc_rms_norm(m->h, xt, el->in_norm, d, eps);
            matmul_dispatch(m, qt, m->h, &el->wq);
            matmul_dispatch(m, kt, m->h, &el->wk);
            matmul_dispatch(m, vt, m->h, &el->wv);

            const float *cos_t = m->rope_cos + (size_t)t * (size_t)half;
            const float *sin_t = m->rope_sin + (size_t)t * (size_t)half;
            for (int qh = 0; qh < nh; qh++) {
                float *q_head = qt + (size_t)qh * (size_t)hd;
                zc_rms_norm(q_head, q_head, el->q_norm, hd, eps);
                apply_rope(q_head, cos_t, sin_t, hd);
            }
            for (int kvh = 0; kvh < nkv; kvh++) {
                float *k_head = kt + (size_t)kvh * (size_t)hd;
                zc_rms_norm(k_head, k_head, el->k_norm, hd, eps);
                apply_rope(k_head, cos_t, sin_t, hd);
            }
        }

        float gate = sigmoidf_clamped(el->attn_gate);
        for (int t = 0; t < enc_len; t++) {
            if (poll_abort(m, t)) return NEEDLE_ABORTED;
            const float *qt = m->enc_q + (size_t)t * (size_t)m->q_dim;
            for (int qh = 0; qh < nh; qh++) {
                int kvh = qh / m->kv_rep;
                att_dot_dispatch(m, m->scores,
                                 qt + (size_t)qh * (size_t)hd,
                                 m->enc_k + (size_t)kvh * (size_t)hd,
                                 m->kv_dim, hd, enc_len);
                for (int s = 0; s < enc_len; s++) m->scores[s] *= attn_scale;
                softmax_inplace(m->scores, enc_len);

                float *ctx_h = m->ctx + (size_t)qh * (size_t)hd;
                memset(ctx_h, 0, (size_t)hd * sizeof(float));
                att_mix_dispatch(m, ctx_h, m->scores,
                                 m->enc_v + (size_t)kvh * (size_t)hd,
                                 m->kv_dim, hd, enc_len);
            }
            matmul_dispatch(m, m->out_vec, m->ctx, &el->wo);
            float *xt = m->enc_x + (size_t)t * (size_t)d;
            for (int i = 0; i < d; i++) xt[i] += gate * m->out_vec[i];
        }

        if (ckpt_fn) {
            ckpt_fn(0, l, m->enc_x, enc_len, d, ckpt_ctx);
        }
    }

    for (int t = 0; t < enc_len; t++) {
        float *xt = m->enc_x + (size_t)t * (size_t)d;
        zc_rms_norm(xt, xt, m->enc_final_norm, d, eps);
    }
    if (ckpt_fn) {
        ckpt_fn(1, -1, m->enc_x, enc_len, d, ckpt_ctx);
    }

    /* Precompute decoder cross-attention K (with k_norm, NO RoPE) and V once per prompt. */
    for (int l = 0; l < (int)m->cfg.n_dec; l++) {
        const NeedleDecLayer *dl = &m->dec_layers[l];
        size_t l_stride = (size_t)m->max_enc_len * (size_t)m->kv_dim;
        float *ck_layer = m->dec_cross_k + (size_t)l * l_stride;
        float *cv_layer = m->dec_cross_v + (size_t)l * l_stride;
        for (int t = 0; t < enc_len; t++) {
            if (poll_abort(m, t)) return NEEDLE_ABORTED;
            const float *et = m->enc_x + (size_t)t * (size_t)d;
            float *ckt = ck_layer + (size_t)t * (size_t)m->kv_dim;
            float *cvt = cv_layer + (size_t)t * (size_t)m->kv_dim;
            matmul_dispatch(m, ckt, et, &dl->cwk);
            matmul_dispatch(m, cvt, et, &dl->cwv);
            for (int kvh = 0; kvh < nkv; kvh++) {
                float *kc_head = ckt + (size_t)kvh * (size_t)hd;
                zc_rms_norm(kc_head, kc_head, dl->cross_k_norm, hd, eps);
            }
        }
    }
    return 0;
}

int needle_decode_step(NeedleModel *m, int pos, int dec_tok_id,
                       NeedleCkptFn ckpt_fn, void *ckpt_ctx,
                       float *out_max_prob) {
    if (!m || pos < 0 || pos >= m->max_dec_len || m->enc_len <= 0) return -1;
    if (dec_tok_id < 0 || (uint32_t)dec_tok_id >= m->cfg.vocab_size) return -1;

    int d      = (int)m->cfg.d_model;
    int nh     = (int)m->cfg.n_heads;
    int nkv    = (int)m->cfg.n_kv;
    int hd     = (int)m->cfg.head_dim;
    int half   = hd / 2;
    int vs     = (int)m->cfg.vocab_size;
    float eps  = m->cfg.norm_eps;
    float scale_emb  = sqrtf((float)d);
    float attn_scale = 1.0f / sqrtf((float)hd);

    dequant_embed_row(m->x, &m->embed, dec_tok_id, m->cfg.bits, m->cfg.group_size, scale_emb);

    const float *cos_p = m->rope_cos + (size_t)pos * (size_t)half;
    const float *sin_p = m->rope_sin + (size_t)pos * (size_t)half;

    for (int l = 0; l < (int)m->cfg.n_dec; l++) {
        const NeedleDecLayer *dl = &m->dec_layers[l];

        /* 1. Causal self-attention (with q_norm/k_norm + RoPE) */
        size_t self_stride = (size_t)m->max_dec_len * (size_t)m->kv_dim;
        float *sk_layer = m->dec_self_k + (size_t)l * self_stride;
        float *sv_layer = m->dec_self_v + (size_t)l * self_stride;
        float *k_slot = sk_layer + (size_t)pos * (size_t)m->kv_dim;
        float *v_slot = sv_layer + (size_t)pos * (size_t)m->kv_dim;

        zc_rms_norm(m->h, m->x, dl->in_norm, d, eps);
        matmul_dispatch(m, m->q, m->h, &dl->swq);
        matmul_dispatch(m, k_slot, m->h, &dl->swk);
        matmul_dispatch(m, v_slot, m->h, &dl->swv);

        for (int qh = 0; qh < nh; qh++) {
            float *qh_ptr = m->q + (size_t)qh * (size_t)hd;
            zc_rms_norm(qh_ptr, qh_ptr, dl->self_q_norm, hd, eps);
            apply_rope(qh_ptr, cos_p, sin_p, hd);
        }
        for (int kvh = 0; kvh < nkv; kvh++) {
            float *kh_ptr = k_slot + (size_t)kvh * (size_t)hd;
            zc_rms_norm(kh_ptr, kh_ptr, dl->self_k_norm, hd, eps);
            apply_rope(kh_ptr, cos_p, sin_p, hd);
        }

        int self_count = pos + 1;
        for (int qh = 0; qh < nh; qh++) {
            int kvh = qh / m->kv_rep;
            att_dot_dispatch(m, m->scores,
                             m->q + (size_t)qh * (size_t)hd,
                             sk_layer + (size_t)kvh * (size_t)hd,
                             m->kv_dim, hd, self_count);
            for (int t = 0; t < self_count; t++) m->scores[t] *= attn_scale;
            softmax_inplace(m->scores, self_count);

            float *ctx_h = m->ctx + (size_t)qh * (size_t)hd;
            memset(ctx_h, 0, (size_t)hd * sizeof(float));
            att_mix_dispatch(m, ctx_h, m->scores,
                             sv_layer + (size_t)kvh * (size_t)hd,
                             m->kv_dim, hd, self_count);
        }
        matmul_dispatch(m, m->out_vec, m->ctx, &dl->swo);
        float sg = sigmoidf_clamped(dl->self_gate);
        for (int i = 0; i < d; i++) m->x[i] += sg * m->out_vec[i];

        /* 2. Encoder cross-attention (with q_norm/k_norm, NO RoPE) */
        size_t cross_stride = (size_t)m->max_enc_len * (size_t)m->kv_dim;
        const float *ck_layer = m->dec_cross_k + (size_t)l * cross_stride;
        const float *cv_layer = m->dec_cross_v + (size_t)l * cross_stride;

        zc_rms_norm(m->h, m->x, dl->cross_norm, d, eps);
        matmul_dispatch(m, m->q, m->h, &dl->cwq);
        for (int qh = 0; qh < nh; qh++) {
            float *qh_ptr = m->q + (size_t)qh * (size_t)hd;
            zc_rms_norm(qh_ptr, qh_ptr, dl->cross_q_norm, hd, eps);
        }

        for (int qh = 0; qh < nh; qh++) {
            int kvh = qh / m->kv_rep;
            att_dot_dispatch(m, m->scores,
                             m->q + (size_t)qh * (size_t)hd,
                             ck_layer + (size_t)kvh * (size_t)hd,
                             m->kv_dim, hd, m->enc_len);
            for (int t = 0; t < m->enc_len; t++) m->scores[t] *= attn_scale;
            softmax_inplace(m->scores, m->enc_len);

            float *ctx_h = m->ctx + (size_t)qh * (size_t)hd;
            memset(ctx_h, 0, (size_t)hd * sizeof(float));
            att_mix_dispatch(m, ctx_h, m->scores,
                             cv_layer + (size_t)kvh * (size_t)hd,
                             m->kv_dim, hd, m->enc_len);
        }
        matmul_dispatch(m, m->out_vec, m->ctx, &dl->cwo);
        float cg = sigmoidf_clamped(dl->cross_gate);
        for (int i = 0; i < d; i++) m->x[i] += cg * m->out_vec[i];

        if (ckpt_fn && pos == 0) {
            ckpt_fn(2, l, m->x, 1, d, ckpt_ctx);
        }
    }

    zc_rms_norm(m->x, m->x, m->dec_final_norm, d, eps);
    if (ckpt_fn && pos == 0) {
        ckpt_fn(3, -1, m->x, 1, d, ckpt_ctx);
    }

    matmul_dispatch(m, m->logits, m->x, &m->lm_head);

    int best_id = 0;
    float max_l = m->logits[0];
    for (int i = 1; i < vs; i++) {
        if (m->logits[i] > max_l) {
            max_l = m->logits[i];
            best_id = i;
        }
    }
    if (out_max_prob) {
        double sum_e = 0.0;
        for (int i = 0; i < vs; i++) {
            sum_e += exp((double)(m->logits[i] - max_l));
        }
        *out_max_prob = (float)(1.0 / sum_e);
    }
    return best_id;
}

int needle_generate_greedy(NeedleModel *m, const int *enc_ids, int enc_len,
                           int max_new_tokens, NeedleGenResult *res) {
    if (!m || !res || max_new_tokens <= 0) return -1;
    if (max_new_tokens > 128) max_new_tokens = 128;
    memset(res, 0, sizeof(*res));

    if (needle_encode(m, enc_ids, enc_len, NULL, NULL) != 0) return -1;

    int cur_tok = m->tok.loaded ? m->tok.eos_id : 1; /* decoder_start_token_id = 1 */
    int eos_id  = cur_tok;

    double log_sum = 0.0;
    double prob_sum = 0.0;
    double prob_min = 1.0;

    for (int step = 0; step < max_new_tokens && step < m->max_dec_len; step++) {
        float prob = 0.0f;
        int nxt = needle_decode_step(m, step, cur_tok, NULL, NULL, &prob);
        if (nxt < 0) return -1;

        res->token_ids[res->n_tokens++] = nxt;
        double pd = (double)prob;
        if (pd < 1e-30) pd = 1e-30;
        log_sum += log(pd);
        prob_sum += (double)prob;
        if (step == 0 || (double)prob < prob_min) prob_min = (double)prob;

        cur_tok = nxt;
        if (nxt == eos_id) break;
    }

    if (res->n_tokens > 0) {
        res->token_prob_geom_mean = exp(log_sum / (double)res->n_tokens);
        res->token_prob_mean      = prob_sum / (double)res->n_tokens;
        res->token_prob_min       = prob_min;
    }
    res->tokens_fnv1a64 = needle_fnv1a64_i32_le(res->token_ids, res->n_tokens);
    if (m->tok.loaded) {
        needle_tok_decode(m, res->token_ids, res->n_tokens, 1, res->text, sizeof(res->text));
        res->text_fnv1a64 = needle_fnv1a64_bytes((const uint8_t *)res->text, strlen(res->text));
    }
    return 0;
}

/* ------------------------------------------------------------------ selftest */
typedef struct {
    void *ptrs[256];
    int   n;
} SelftestAlloc;

static void *selftest_alloc_cb(size_t bytes, int tier, void *ctx) {
    (void)tier;
    SelftestAlloc *sa = (SelftestAlloc *)ctx;
    size_t sz = align32_sz(bytes ? bytes : 32U);
    if (!sa || sa->n >= 256 || sz > SIZE_MAX - 31U) return NULL;
    void *raw = calloc(1U, sz + 31U);
    if (!raw) return NULL;
    sa->ptrs[sa->n++] = raw;
    return (void *)(((uintptr_t)raw + 31U) & ~(uintptr_t)31U);
}

static int check_ptr_align32(const void *p) {
    return p == NULL || (((uintptr_t)p & 31U) == 0U);
}

static int check_ptr_align4(const void *p) {
    return p == NULL || (((uintptr_t)p & 3U) == 0U);
}

static int verify_model_alignment(const NeedleModel *m) {
    if (!check_ptr_align32(m->enc_in_norms) || !check_ptr_align32(m->enc_q_norms) ||
        !check_ptr_align32(m->enc_k_norms) || !check_ptr_align32(m->enc_attn_gates) ||
        !check_ptr_align32(m->enc_final_norm) || !check_ptr_align32(m->dec_in_norms) ||
        !check_ptr_align32(m->dec_self_q_norms) || !check_ptr_align32(m->dec_self_k_norms) ||
        !check_ptr_align32(m->dec_self_gates) || !check_ptr_align32(m->dec_cross_norms) ||
        !check_ptr_align32(m->dec_cross_q_norms) || !check_ptr_align32(m->dec_cross_k_norms) ||
        !check_ptr_align32(m->dec_cross_gates) || !check_ptr_align32(m->dec_final_norm)) {
        return -1;
    }
    if (!check_ptr_align32(m->embed.q) || !check_ptr_align32(m->embed.s) ||
        !check_ptr_align32(m->lm_head.q) || !check_ptr_align32(m->lm_head.s)) {
        return -1;
    }
    for (uint32_t l = 0; l < m->cfg.n_enc; l++) {
        const NeedleEncLayer *el = &m->enc_layers[l];
        if (!check_ptr_align4(el->in_norm) || !check_ptr_align4(el->q_norm) || !check_ptr_align4(el->k_norm) ||
            !check_ptr_align32(el->wq.q) || !check_ptr_align32(el->wq.s) ||
            !check_ptr_align32(el->wk.q) || !check_ptr_align32(el->wk.s) ||
            !check_ptr_align32(el->wv.q) || !check_ptr_align32(el->wv.s) ||
            !check_ptr_align32(el->wo.q) || !check_ptr_align32(el->wo.s)) {
            return -1;
        }
    }
    for (uint32_t l = 0; l < m->cfg.n_dec; l++) {
        const NeedleDecLayer *dl = &m->dec_layers[l];
        if (!check_ptr_align4(dl->in_norm) || !check_ptr_align4(dl->self_q_norm) || !check_ptr_align4(dl->self_k_norm) ||
            !check_ptr_align4(dl->cross_norm) || !check_ptr_align4(dl->cross_q_norm) || !check_ptr_align4(dl->cross_k_norm) ||
            !check_ptr_align32(dl->swq.q) || !check_ptr_align32(dl->swq.s) ||
            !check_ptr_align32(dl->swk.q) || !check_ptr_align32(dl->swk.s) ||
            !check_ptr_align32(dl->swv.q) || !check_ptr_align32(dl->swv.s) ||
            !check_ptr_align32(dl->swo.q) || !check_ptr_align32(dl->swo.s) ||
            !check_ptr_align32(dl->cwq.q) || !check_ptr_align32(dl->cwq.s) ||
            !check_ptr_align32(dl->cwk.q) || !check_ptr_align32(dl->cwk.s) ||
            !check_ptr_align32(dl->cwv.q) || !check_ptr_align32(dl->cwv.s) ||
            !check_ptr_align32(dl->cwo.q) || !check_ptr_align32(dl->cwo.s)) {
            return -1;
        }
    }
    if (!check_ptr_align32(m->rope_cos) || !check_ptr_align32(m->rope_sin) ||
        !check_ptr_align32(m->x) || !check_ptr_align32(m->h) || !check_ptr_align32(m->q) ||
        !check_ptr_align32(m->ctx) || !check_ptr_align32(m->out_vec) ||
        !check_ptr_align32(m->scores) || !check_ptr_align32(m->logits) ||
        !check_ptr_align32(m->enc_x) || !check_ptr_align32(m->enc_q) ||
        !check_ptr_align32(m->enc_k) || !check_ptr_align32(m->enc_v) ||
        !check_ptr_align32(m->dec_cross_k) || !check_ptr_align32(m->dec_cross_v) ||
        !check_ptr_align32(m->dec_self_k) || !check_ptr_align32(m->dec_self_v)) {
        return -1;
    }
    return 0;
}

static void selftest_free_all(SelftestAlloc *sa) {
    for (int i = 0; i < sa->n; i++) free(sa->ptrs[i]);
    sa->n = 0;
}

static void wr_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFU);
}

static void wr_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static void wr_be_f32(uint8_t *p, float f) {
    uint32_t u = 0;
    memcpy(&u, &f, 4U);
    wr_be32(p, u);
}

static int build_synthetic_wnl1(uint8_t *buf, size_t cap, uint32_t bits, size_t *out_len) {
    enum {
        SYN_D = 64, SYN_NE = 1, SYN_ND = 1, SYN_NH = 4, SYN_NKV = 2,
        SYN_HD = 16, SYN_VS = 64, SYN_MS = 32, SYN_GS = 32,
        SYN_QD = SYN_NH * SYN_HD, SYN_KVD = SYN_NKV * SYN_HD
    };
    const uint32_t d = SYN_D, ne = SYN_NE, nd = SYN_ND, nh = SYN_NH, nkv = SYN_NKV;
    const uint32_t hd = SYN_HD, vs = SYN_VS, ms = SYN_MS, gs = SYN_GS;
    size_t pos = 0;
    if (cap < 65536U) return -1;
    memset(buf, 0, cap);

    wr_be32(buf + 0,  WNL_MAGIC);
    wr_be32(buf + 4,  WNL_VERSION);
    wr_be32(buf + 8,  bits);
    wr_be32(buf + 12, gs);
    wr_be32(buf + 16, d);
    wr_be32(buf + 20, ne);
    wr_be32(buf + 24, nd);
    wr_be32(buf + 28, nh);
    wr_be32(buf + 32, nkv);
    wr_be32(buf + 36, hd);
    wr_be32(buf + 40, vs);
    wr_be32(buf + 44, ms);
    wr_be_f32(buf + 48, 10000.0f);
    wr_be_f32(buf + 52, 1e-6f);
    wr_be32(buf + 56, WNL_FLAG_TIED_EMB | WNL_FLAG_HAS_TOK);
    wr_be32(buf + 60, needle_crc32(buf, 60U));
    pos = 64U;

    const size_t fcounts[14] = {
        (size_t)SYN_NE * SYN_D, (size_t)SYN_NE * SYN_HD, (size_t)SYN_NE * SYN_HD, SYN_NE, SYN_D,
        (size_t)SYN_ND * SYN_D, (size_t)SYN_ND * SYN_HD, (size_t)SYN_ND * SYN_HD, SYN_ND,
        (size_t)SYN_ND * SYN_D, (size_t)SYN_ND * SYN_HD, (size_t)SYN_ND * SYN_HD, SYN_ND, SYN_D
    };
    unsigned rng = 0x13572468U;
    for (int b = 0; b < 14; b++) {
        for (size_t i = 0; i < fcounts[b]; i++) {
            rng = rng * 1664525U + 1013904223U;
            float v = ((int)((rng >> 16) & 255U) - 128) * 0.002f;
            wr_be_f32(buf + pos + i * 4U, v);
        }
        pos = align32_sz(pos + fcounts[b] * 4U);
    }

    const size_t mat_shapes[13][2] = {
        {SYN_VS, SYN_D},
        {SYN_QD, SYN_D}, {SYN_KVD, SYN_D}, {SYN_KVD, SYN_D}, {SYN_D, SYN_QD},
        {SYN_QD, SYN_D}, {SYN_KVD, SYN_D}, {SYN_KVD, SYN_D}, {SYN_D, SYN_QD},
        {SYN_QD, SYN_D}, {SYN_KVD, SYN_D}, {SYN_KVD, SYN_D}, {SYN_D, SYN_QD}
    };
    for (int m = 0; m < 13; m++) {
        size_t n = mat_shapes[m][0] * mat_shapes[m][1];
        size_t qb = (bits == 8U) ? n : (n / 2U);
        if (pos + qb + (n / gs) * 4U + 4096U > cap) return -1;
        if (bits == 8U) {
            for (size_t i = 0; i < qb; i++) {
                rng = rng * 1664525U + 1013904223U;
                int8_t qv = (int8_t)(((int)((rng >> 16) & 63U)) - 32);
                buf[pos + i] = (uint8_t)qv;
            }
        } else {
            for (size_t i = 0; i < qb; i++) {
                rng = rng * 1664525U + 1013904223U;
                int hi = ((int)((rng >> 16) & 15U)) - 8;
                int lo = ((int)((rng >> 20) & 15U)) - 8;
                buf[pos + i] = (uint8_t)(((hi & 0x0F) << 4) | (lo & 0x0F));
            }
        }
        pos = align32_sz(pos + qb);
        for (size_t g = 0; g < n / gs; g++) {
            wr_be_f32(buf + pos + g * 4U, 0.01f * (float)(1U + (g & 3U)));
        }
        pos = align32_sz(pos + (n / gs) * 4U);
    }

    /* Embedded WNLT tokenizer (64 pieces) */
    wr_be32(buf + pos + 0,  WNL_TOK_MAGIC);
    wr_be32(buf + pos + 4,  vs);
    wr_be32(buf + pos + 8,  0U);
    wr_be32(buf + pos + 12, 1U);
    wr_be32(buf + pos + 16, 2U);
    wr_be32(buf + pos + 20, 3U);
    wr_be32(buf + pos + 24, 1U);
    wr_be32(buf + pos + 28, 1U);
    pos += 32U;

    const char *base_pieces[12] = {
        "<pad>", "</s>", "<s>", "<unk>", "<tool_call>", "<tools>",
        "\xE2\x96\x81", "\xE2\x96\x81hi", "hi", "a", "b", "ab"
    };
    const uint16_t base_types[12] = {
        WNL_TK_CONTROL, WNL_TK_CONTROL, WNL_TK_CONTROL, WNL_TK_UNKNOWN,
        WNL_TK_USER_DEFINED, WNL_TK_USER_DEFINED,
        WNL_TK_NORMAL, WNL_TK_NORMAL, WNL_TK_NORMAL, WNL_TK_NORMAL, WNL_TK_NORMAL, WNL_TK_NORMAL
    };
    for (uint32_t id = 0; id < vs; id++) {
        char tmp[16];
        const char *p = NULL;
        uint16_t pt = WNL_TK_NORMAL;
        float sc = -(float)id;
        if (id < 12U) {
            p = base_pieces[id];
            pt = base_types[id];
            sc = (id == 11U) ? -0.1f : -(float)id;
        } else {
            snprintf(tmp, sizeof(tmp), "t%u", (unsigned)id);
            p = tmp;
        }
        uint16_t sl = (uint16_t)strlen(p);
        wr_be_f32(buf + pos, sc);
        wr_be16(buf + pos + 4U, pt);
        wr_be16(buf + pos + 6U, sl);
        memcpy(buf + pos + 8U, p, sl);
        pos += 8U + sl;
    }
    pos = align32_sz(pos);
    *out_len = pos;
    return 0;
}

int needle_selftest(int run_ps_kernels) {
#if defined(GEKKO)
    if (run_ps_kernels) {
        enum { N = 128, R = 11 };
        static float x[N] __attribute__((aligned(32)));
        static float ws[N * R / 32] __attribute__((aligned(32)));
        static float out[R + 1] __attribute__((aligned(32)));
        static float kv[R * 64 + 8] __attribute__((aligned(32)));
        static float mix[64] __attribute__((aligned(32)));
        static int8_t w8[N * R] __attribute__((aligned(32)));
        static uint8_t w4[(N / 2) * R] __attribute__((aligned(32)));

        unsigned r = 0x24681357U;
        for (int i = 0; i < N; i++) { r = r * 1103515245U + 12345U; x[i] = ((int)((r >> 16) & 511U) - 256) / 64.0f; }
        for (int i = 0; i < N * R; i++) { r = r * 1103515245U + 12345U; w8[i] = (int8_t)(r >> 16); }
        for (int i = 0; i < (N / 2) * R; i++) {
            r = r * 1103515245U + 12345U;
            int hi = ((int)((r >> 16) & 15U)) - 8;
            int lo = ((int)((r >> 20) & 15U)) - 8;
            w4[i] = (uint8_t)(((hi & 0x0F) << 4) | (lo & 0x0F));
        }
        /* Also test early exits with sentinel untouched */
        out[0] = 9876.5f;
        matmul_q8_ps(out, x, w8, ws, N, 0);
        matmul_q8_ps_x4(out, x, w8, ws, N, 0, 32);
        matmul_q4_ps(out, x, w4, ws, N, 0);
        matmul_q4_ps_x4(out, x, w4, ws, N, 0, 32);
        att_dot_ps(out, x, kv, 64 * 4, 64, 0);
        att_mix_ps(out, x, kv, 64 * 4, 64, 0);
        if (out[0] != 9876.5f) return -17;
        for (int i = 0; i < N * R / 32; i++) { r = r * 1103515245U + 12345U; ws[i] = ((r >> 16) & 511U) / 2000.0f; }
        for (int i = 0; i < R * 64 + 8; i++) { r = r * 1103515245U + 12345U; kv[i] = ((int)((r >> 16) & 511U) - 256) / 200.0f; }

        for (int d = 1; d <= R; d++) {
            int d4 = d & ~3;
            out[d] = 9876.5f;
            if (d4 > 0) matmul_q8_ps_x4(out, x, w8, ws, N, d4, 32);
            if (d4 < d) matmul_q8_ps(out + d4, x, w8 + d4 * N, ws + d4 * (N / 32), N, d - d4);
            if (out[d] != 9876.5f) return -10;
            for (int i = 0; i < d; i++) {
                float ref = 0.0f, mag = 1.0f;
                for (int j = 0; j < N; j++) {
                    float p = (float)w8[i * N + j] * x[j] * ws[(i * N + j) / 32];
                    ref += p;
                    mag += fabsf(p);
                }
                if (!(fabsf(out[i] - ref) / mag < 1e-4f)) return -11;
            }

            out[d] = 9876.5f;
            if (d4 > 0) matmul_q4_ps_x4(out, x, w4, ws, N, d4, 32);
            if (d4 < d) matmul_q4_ps(out + d4, x, w4 + d4 * (N / 2), ws + d4 * (N / 32), N, d - d4);
            if (out[d] != 9876.5f) return -12;
            for (int i = 0; i < d; i++) {
                float ref = 0.0f, mag = 1.0f;
                for (int j = 0; j < N; j++) {
                    uint8_t b = w4[i * (N / 2) + (j >> 1)];
                    int qv = (j & 1) == 0 ? ((int)(((b >> 4) & 0xFU) ^ 8U) - 8) : ((int)((b & 0xFU) ^ 8U) - 8);
                    float p = (float)qv * x[j] * ws[(i * N + j) / 32];
                    ref += p;
                    mag += fabsf(p);
                }
                if (!(fabsf(out[i] - ref) / mag < 1e-4f)) return -13;
            }
        }

        for (int n = 1; n <= R; n++) {
            out[n] = 9876.5f;
            att_dot_ps(out, x, kv, 64 * 4, 64, n);
            if (out[n] != 9876.5f) return -14;
            for (int i = 0; i < 64; i++) mix[i] = (float)i;
            att_mix_ps(mix, x, kv, 64 * 4, 64, n);
            for (int t = 0; t < n; t++) {
                float ref = 0.0f;
                for (int i = 0; i < 64; i++) ref += x[i] * kv[t * 64 + i];
                if (!(fabsf(out[t] - ref) / 50.0f < 1e-4f)) return -15;
            }
            for (int i = 0; i < 64; i++) {
                float ref = (float)i;
                for (int t = 0; t < n; t++) ref += x[t] * kv[t * 64 + i];
                if (!(fabsf(mix[i] - ref) / 50.0f < 1e-4f)) return -16;
            }
        }
    }
#else
    (void)run_ps_kernels;
#endif

    uint8_t *wbuf_raw = (uint8_t *)malloc(131072U + 31U);
    if (!wbuf_raw) return -1;
    uint8_t *wbuf = (uint8_t *)(((uintptr_t)wbuf_raw + 31U) & ~(uintptr_t)31U);

    const uint32_t modes[2] = {8U, 4U};
    for (int mi = 0; mi < 2; mi++) {
        size_t wlen = 0;
        if (build_synthetic_wnl1(wbuf, 131072U, modes[mi], &wlen) != 0) {
            free(wbuf_raw);
            return -2;
        }
        SelftestAlloc sa;
        memset(&sa, 0, sizeof(sa));
        NeedleModel m;
        /* Misaligned WNL1 buffer (+4 and +1) must be cleanly rejected */
        if (needle_load(&m, wbuf + 4, wlen - 4U, 32, 32, selftest_alloc_cb, &sa) == NULL) {
            selftest_free_all(&sa);
            free(wbuf_raw);
            return -18;
        }
        selftest_free_all(&sa);

        memset(&sa, 0, sizeof(sa));
        const char *err = needle_load(&m, wbuf, wlen, 32, 32, selftest_alloc_cb, &sa);
        if (err) {
            selftest_free_all(&sa);
            free(wbuf_raw);
            return -3;
        }
        /* Verify 32-byte alignment on every tensor/scale/norm/scratch pointer and odd-offset tokenizer float */
        if (verify_model_alignment(&m) != 0 || fabsf(m.tok.pieces[1].score - (-1.0f)) > 1e-6f ||
            fabsf(m.tok.pieces[11].score - (-0.1f)) > 1e-6f) {
            selftest_free_all(&sa);
            free(wbuf_raw);
            return -19;
        }

        int ids[32];
        int nid = needle_tok_encode(&m, "<tools>hi ab", 1, ids, 32);
        if (nid != 6 || ids[0] != 2 || ids[1] != 6 || ids[2] != 5 || ids[3] != 8 || ids[4] != 6 || ids[5] != 11) {
            selftest_free_all(&sa);
            free(wbuf_raw);
            return -4;
        }
        char dec[64];
        needle_tok_decode(&m, ids, nid, 1, dec, sizeof(dec));
        if (strcmp(dec, "<tools>hi ab") != 0) {
            selftest_free_all(&sa);
            free(wbuf_raw);
            return -5;
        }

        NeedleGenResult r_ps, r_sc;
        m.use_ps = 1;
        if (needle_generate_greedy(&m, ids, nid, 6, &r_ps) != 0) {
            selftest_free_all(&sa);
            free(wbuf_raw);
            return -6;
        }
        m.use_ps = 0;
        if (needle_generate_greedy(&m, ids, nid, 6, &r_sc) != 0) {
            selftest_free_all(&sa);
            free(wbuf_raw);
            return -7;
        }
        if (r_ps.tokens_fnv1a64 != r_sc.tokens_fnv1a64) {
            selftest_free_all(&sa);
            free(wbuf_raw);
            return -8;
        }
        selftest_free_all(&sa);

        /* Verify header CRC32 check catches bit flip */
        wbuf[8] ^= 0x01U;
        memset(&sa, 0, sizeof(sa));
        err = needle_load(&m, wbuf, wlen, 32, 32, selftest_alloc_cb, &sa);
        selftest_free_all(&sa);
        if (!err) {
            free(wbuf_raw);
            return -9;
        }
    }

    free(wbuf_raw);
    return 0;
}
