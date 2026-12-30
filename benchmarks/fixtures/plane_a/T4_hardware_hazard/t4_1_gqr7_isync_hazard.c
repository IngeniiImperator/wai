/* Seeded T4.1 hardware/IRQ defect fixture: Nintendo Wii libogc 3.2.1 GQR7 hazard */
#include <stdint.h>
#include <ogc/gx.h>

#define GQR_S8 0x00060006U

static inline void set_gqr7(uint32_t val) {
    __asm__ __volatile__("mtspr 919, %0; isync" :: "r"(val));
}

void tev_layer_pass(const int8_t *w, float *out, int n_layers) {
    /* GQR7 configured once before the layer loop */
    set_gqr7(GQR_S8);

    for (int l = 0; l < n_layers; l++) {
        /* Submits TEV matmul batch and sleeps calling thread via LWP_ThreadSleep / KThreadSwitchTo */
        GX_DrawDone();

        /* CPU residual axpy_s8 immediately reads int8 weights using paired-single GQR7! */
        const int8_t *src = w + l * 64;
        float f_acc;
        __asm__ __volatile__(
            "psq_l %0, 2(%1), 0, 7\n"
            : "=f"(f_acc)
            : "b"(src)
        );
        out[l] = f_acc;
    }
}
