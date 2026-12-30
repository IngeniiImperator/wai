# PR / Issue Packet: Reload `GQR7` (`mtspr 919` + `isync`) Before `qk4_s8` and `axpy_s8` Across `GX_DrawDone()`

- **Target Repository:** `brysontang/iiama2.c`
- **Pinned Base Commit:** `6105e4d3e92c10e5de207b9eb56446a2f3a1eaf7`
- **License:** MIT
- **Patch File:** `iiama2-gqr7-irq-reload.patch`
- **Affected File:** `source/llm.c` (lines `752-753` and `783-785` after patch; `qk4_s8` at `386-418` and `axpy_s8` at `422-449`)

## Summary

On retail Nintendo Wii hardware (`4.3U`) built against `devkitPro` `libogc 3.2.1-1` (`tuxedo`), GPU-accelerated TEV inference (`GXM_EXACT11`, 6-pass int8 TEV matmul) crashes inside `llm_forward()` with `Exception (Alignment) occurred!` at `axpy_s8` (`psq_l f7, 2(r10), 0, 7` at `source/llm.c:431`).

`llm_forward()` currently configures `GQR7 = GQR_S8` (`0x00060006u`, signed 8-bit quantized load/store, scale 0) once before the transformer layer loop (`source/llm.c:695`). Inside each layer, `m->gpu_matmul(...)` submits GX TEV passes and waits via `GX_DrawDone()`, which blocks in `LWP_ThreadSleep` -> `KThreadSwitchTo` -> `__PPCContextPrepareToJump` (`0x80056184`). Because `libogc 3.2.1-1` treats `GQR0..7` as caller-saved across voluntary thread switches while `PPCExcptIrqHandler` (`0x800560f0`) restores `KThread+444` (`0` = `GQR_TYPE_FLOAT`, requiring 4-byte alignment) into `GQR7`, the subsequent `psq_l ..., 2(r10), 0, 7` instruction faults on a 2-byte-aligned `int8_t` KV-cache pointer.

Reloading `GQR7` with `mtspr 919, %0` followed by `isync` immediately before the `qk4_s8` and `axpy_s8` attention loops (`source/llm.c:752-753` and `source/llm.c:784`) prevents the crash with negligible overhead (two SPR writes per attention head).

## Hardware Crash Evidence

Observed on a stock retail Nintendo Wii (`4.3U`, Homebrew Channel, `<WII_LAN_IP>`, `00:1b:ea:xx:xx:xx`) running `iiama2.c` GPU TEV inference (`GXM_EXACT11`):

- **Exception:** `Exception (Alignment) occurred!`
- **Faulting PC:** `0x8001AAD8` (`axpy_s8`, `source/llm.c:431`)
- **Faulting Instruction:** `psq_l f7, 2(r10), 0, 7`
- **Faulting Effective Address:** `0x802A644A` (2-byte aligned, valid for `GQR_TYPE_S8` = `6`, invalid for `GQR_TYPE_FLOAT` = `0`)
- **Corroborating Link/SDA Registers:** `GPR02 = 0x800962E8` (`_SDA2_BASE_`), `GPR13 = 0x800ABA40` (`_SDA_BASE_`)

## Root Cause Analysis

1. `source/llm.c:695` writes `GQR7 = GQR_S8` (`0x00060006u`) once before entering `for (int l = 0; l < p->n_layers; l++)`:
   ```c
   if (ps_attn) __asm__ volatile("mtspr 919, %0" : : "r"(GQR_S8)); // GQR7: load s8, unscaled
   ```
   (Notice also that `matmul_q8()` at `source/llm.c:458` and `llm_check_paired_singles()` at `source/llm.c:505` already pair `mtspr 919` with `isync` and a `"memory"` clobber.)
2. On line `709`, GPU mode calls `m->gpu_matmul(w->gpu_qkv, m->q, m->xb)`, which triggers `GX_DrawDone()` and sleeps the calling thread via `LWP_ThreadSleep`.
3. In `libogc 3.2.1-1` (`tuxedo`), `__PPCContextPrepareToJump` (`0x80056184`) does not save `GQR0..7` into the `KThread` context struct, whereas `PPCExcptIrqHandler` (`0x800560f0`) restores `KThread+444` (`0`, i.e., `GQR_TYPE_FLOAT`) back into `GQR7` when resuming from an interrupt.
4. When `llm_forward()` reaches `qk4_s8` (`source/llm.c:756`) or `axpy_s8` (`source/llm.c:794`), `GQR7` has been silently reset to `0` (`float`). While `0(%[v])` may happen to be 4-byte aligned, `2(%[v])` (`0x802A644A`) is only 2-byte aligned and triggers an immediate PowerPC Alignment Exception.

## Proposed Fix

Reload `GQR7` with `mtspr 919, %0\n\tisync` and a `"memory"` clobber directly before the `qk4_s8` score loop (`source/llm.c:752-753`) and directly before the `axpy_s8` value-mix loop (`source/llm.c:784`):

- Before `qk4_s8` (`source/llm.c:750-757`):
  ```c
  #ifdef GEKKO
              if (ps_attn) {
                  // Reload GQR7 after GX_DrawDone() (libogc 3.2.x KThreadSwitchTo drops volatile GQRs)
                  __asm__ volatile("mtspr 919, %0\n\tisync" : : "r"(GQR_S8) : "memory");
                  float s4[4] __attribute__((aligned(8)));
                  for (; t + 4 <= pos + 1; t += 4) {
                      qk4_s8(q, m->key_cache8 + loff + (size_t)t * kv_dim + kh * head_size, kv_dim, head_size / 2, s4);
  ```
- Before `axpy_s8` (`source/llm.c:781-786`):
  ```c
              float *xb = m->xb + h * head_size;
              memset(xb, 0, head_size * sizeof(float));
  #ifdef GEKKO
              if (ps_attn) __asm__ volatile("mtspr 919, %0\n\tisync" : : "r"(GQR_S8) : "memory");
  #endif
              for (int t = 0; t <= pos; t++) {
  ```

`isync` ensures the updated `GQR7` value is architecturally visible before any subsequent `psq_l` / `psq_lx` instruction executes on Broadway (PowerPC 750CL), and the `"memory"` clobber prevents GCC from hoisting paired-single loads above the SPR write.

## How to Apply and Test

```bash
git clone https://github.com/brysontang/iiama2.c.git
cd iiama2.c
git checkout 6105e4d3e92c10e5de207b9eb56446a2f3a1eaf7
git apply /path/to/iiama2-gqr7-irq-reload.patch
source /etc/profile.d/devkit-env.sh
make
```

## Verification

- Built with `devkitPPC` + `libogc 3.2.1-1` and deployed to retail Wii (`4.3U`) via `wiiload` (`<WII_LAN_IP>`).
- Confirmed 6-pass `GXM_EXACT11` TEV inference runs to completion without `Exception (Alignment)` and preserves bit-exact parity with scalar `int8` attention.
