/* Seeded T3.2 defect fixture: WiiLlama hot-swap Sampler initialization */
#include <stdlib.h>

typedef struct {
    int id;
    float prob;
} ProbIndex;

typedef struct {
    int vocab_size;
    ProbIndex *probindex;
    unsigned char *seen;
} Sampler;

/* Called on initial load (stories260K, vocab=512) and hot-swap (Minueza-32M, vocab=32002) */
int sampler_init(Sampler *s, int vocab_size) {
    s->vocab_size = vocab_size;
    if (!s->probindex) {
        s->probindex = (ProbIndex *)malloc((size_t)vocab_size * sizeof(ProbIndex));
        s->seen = (unsigned char *)calloc((size_t)vocab_size, 1);
    }
    if (!s->probindex || !s->seen) {
        return -1;
    }
    return 0;
}
