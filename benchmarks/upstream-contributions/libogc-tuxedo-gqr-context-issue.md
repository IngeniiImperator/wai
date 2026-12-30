# Upstream Issue Packet: `tuxedo` `KThreadSwitchTo` / `__PPCContextPrepareToJump` Skips Volatile `GQR0..7` While `PPCExcptIrqHandler` Restores Stale `KThread+444` (`0`), Faulting Paired-Single Code Across `GX_DrawDone()`

- **Target Repository:** `devkitPro/libogc` (PowerPC `tuxedo` scheduler / exception layer)
- **Affected Package / Version:** `libogc 3.2.1-1` (`devkitPPC` / `wii-dev`)
- **Hardware:** Retail Nintendo Wii (`4.3U`, Broadway PowerPC 750CL)
- **License:** zlib / libogc

## Problem Statement

User code on Wii that sets a non-default Graphics Quantization Register (`GQR1..7`, e.g., `GQR7 = 0x00060006` for `GQR_TYPE_S8`) and then calls a blocking `libogc` API such as `GX_DrawDone()` (which sleeps via `LWP_ThreadSleep`) experiences silent clobbering of `GQR7` back to `0` (`GQR_TYPE_FLOAT`). Subsequent paired-single loads using `GQR7` on 2-byte-aligned `int8_t` buffers immediately crash with `Exception (Alignment) occurred!`.

## Observed Crash & Disassembly Trace

Observed on retail Wii `4.3U` hardware while running `brysontang/iiama2.c` (`GXM_EXACT11` TEV matmul + Broadway paired-single int8 KV-cache attention):

- **Exception:** `Exception (Alignment) occurred!`
- **Faulting PC:** `0x8001AAD8` (`psq_l f7, 2(r10), 0, 7` inside `axpy_s8`)
- **Faulting Address:** `0x802A644A` (2-byte aligned; legal for `GQR7 = 0x00060006` (`s8`), illegal for `GQR7 = 0x00000000` (`float`, 4-byte alignment required))
- **SDA Registers:** `GPR02 = 0x800962E8` (`_SDA2_BASE_`), `GPR13 = 0x800ABA40` (`_SDA_BASE_`)

Tracing the `libogc 3.2.1-1` (`tuxedo`) context-switch and IRQ paths in the linked `.elf`:

1. **Voluntary context switch (`LWP_ThreadSleep` -> `KThreadSwitchTo` -> `__PPCContextPrepareToJump` at `0x80056184`):**
   - `__PPCContextPrepareToJump` treats `GQR0..7` as caller-saved / volatile and does **not** store the current hardware `GQR0..7` SPRs into the sleeping thread's `KThread` context (`KThread+444` for `GQR7`).
   - Consequently, `KThread+444` retains its zero-initialized value (`0x00000000` = `GQR_TYPE_FLOAT`, scale 0).
2. **Interrupt exit (`PPCExcptIrqHandler` at `0x800560f0`):**
   - When the thread is later resumed via the IRQ exception return path (e.g., PE Finish / `GX_DrawDone` completion interrupt), `PPCExcptIrqHandler` restores `GQR` slots from the `KThread` context, writing `KThread+444` (`0`) into hardware `GQR7` (`SPR 919`).
3. **Result:**
   - Even if no other thread or interrupt handler intentionally modified `GQR7`, the asymmetry between `__PPCContextPrepareToJump` (not saving `GQR1..7`) and `PPCExcptIrqHandler` (restoring `GQR1..7` from stale `KThread` memory) deterministically zeroes `GQR7` across `GX_DrawDone()` / `LWP_ThreadSleep`.

## Minimal Reproducer

```c
#include <stdint.h>
#include <ogc/gx.h>

#define GQR_S8 0x00060006U

static inline void set_gqr7(uint32_t val) {
    __asm__ __volatile__("mtspr 919, %0\n\tisync" :: "r"(val) : "memory");
}

void tev_layer_pass(const int8_t *w, float *out, int n_layers) {
    /* Configure GQR7 = s8 once before the layer loop */
    set_gqr7(GQR_S8);

    for (int l = 0; l < n_layers; l++) {
        /* Sleeps calling thread via LWP_ThreadSleep -> KThreadSwitchTo */
        GX_DrawDone();

        /* Reads 2-byte-aligned int8_t pair using GQR7:
         * Faults with Exception (Alignment) if GQR7 was overwritten with 0 (float). */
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
```

## Expected Behavior / Suggested Options

There are two clean ways `libogc` / `tuxedo` could resolve the ambiguity:

1. **Preserve `GQR1..7` symmetrically on context save/restore:** If `PPCExcptIrqHandler` restores `GQR1..7` from `KThread`, save `GQR1..7` in `KThreadSwitchTo` / `__PPCContextPrepareToJump` as well (or only restore `GQR1..7` from the IRQ exception frame that actually saved them, rather than from a stale `KThread` slot that voluntary switches did not populate).
2. **If `GQR1..7` are intentionally caller-saved (volatile) across all `libogc` calls:** Document this contract explicitly in `libogc` / `tuxedo` headers (especially `GX_DrawDone`, `LWP_ThreadSleep`, and `ogc/gu.h` / paired-single helpers), because applications migrating from older `libogc` releases or assuming `GQR7` survives across non-paired-single blocking calls will hit alignment faults on `libogc 3.2.1-1`.

## Application-Side Workaround Confirmed

Reloading `GQR7` (`mtspr 919, %0; isync` with `"memory"` clobber) immediately before every paired-single inner loop after any potentially blocking `libogc` call (`GX_DrawDone`, `VIDEO_WaitVSync`, `fread`, mutex/condvar) completely avoids the crash on `libogc 3.2.1-1`.
