/* Seeded T3.1 defect fixture: Wii MEM2 arena allocator */
#include <stddef.h>
#include <stdint.h>

static uint8_t *g_arena2_lo = (uint8_t *)0x90800000U;
static uint8_t *g_arena2_hi = (uint8_t *)0x935e0000U;

void *mem2_alloc(uint32_t n) {
    /* Align request up to 32-byte Wii DMA / DCache line boundary */
    uint32_t aligned = (n + 31U) & ~31U;
    if ((uintptr_t)(g_arena2_hi - g_arena2_lo) < aligned) {
        return NULL;
    }
    void *ptr = (void *)g_arena2_lo;
    g_arena2_lo += aligned;
    return ptr;
}
