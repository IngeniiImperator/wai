# Upstream Contribution Packets

Standalone, ready-to-submit upstream patches, issue reports, and documentation notes derived from bringing up native LLM inference and offline model hot-swapping on a retail Nintendo Wii (`4.3U`, Broadway PowerPC 750CL, `libogc 3.2.1-1`).

All artifacts are scrubbed of local network identifiers (`<WII_LAN_IP>`, `00:1b:ea:xx:xx:xx`, `<BUILD_USER>`) and follow each upstream repository's license and commit baseline.

## Packet Index

| # | File(s) | Target Repository | Pinned Commit / Version | License | Summary |
| --- | --- | --- | --- | --- | --- |
| 1 | `iiama2-gqr7-irq-reload.md`, `iiama2-gqr7-irq-reload.patch` | `brysontang/iiama2.c` | `6105e4d3e92c10e5de207b9eb56446a2f3a1eaf7` | MIT | Reload `GQR7` (`mtspr 919` + `isync`) before `qk4_s8` and `axpy_s8` in `source/llm.c` so `GX_DrawDone()` thread yields on `libogc 3.2.x` cannot fault `psq_l` with `Exception (Alignment)`. |
| 2 | `libogc-tuxedo-gqr-context-issue.md` | `devkitPro/libogc` (`tuxedo`) | `libogc 3.2.1-1` | zlib / libogc | Report asymmetric `GQR0..7` handling between `KThreadSwitchTo` / `__PPCContextPrepareToJump` (`0x80056184`) and `PPCExcptIrqHandler` (`0x800560f0`), which resets `GQR7` to `0` (`GQR_TYPE_FLOAT`) across `GX_DrawDone()` / `LWP_ThreadSleep`. |
| 3 | `wiillama-hotswap-sampler-wkv1.md` | `ved1j/WiiLlama` | `1f4ce7dd188cb14c5bdc9508553bec84e74f9782` | MIT | Fix `Sampler` heap overflow on vocabulary growth (`512 -> 32002`), add `llm_free`/`tok_free`/`sampler_free` and `SYS_SetArena2Lo(mem2_model_base)` rewind for zero-leak offline model hot-swapping, wire up `H_MODEL` clicks, and add `WKV1` (`model.bin.kv`) KV-prefix caching. |
| 4 | `devkitpro-waf-manual-keyring.md` | `devkitPro/general-tools` (pacman docs) | `devkitpro-pacman` APT repo (`stable`) | GPL-3.0 / docs | Document manual unprivileged keyring provisioning using `wget -U "dkp apt"` to pass the `apt.devkitpro.org` Cloudflare WAF, with explicit SHA-256 and GPG fingerprint verification. |

## Verification Notes

- Hardware validation was performed on a stock retail Nintendo Wii (`4.3U`, Homebrew Channel, no cIOS) over `<WII_LAN_IP>` (`00:1b:ea:xx:xx:xx`).
- Host memory-safety validation for `WiiLlama` model hot-swapping was performed across 12 full model swaps under AddressSanitizer and UndefinedBehaviorSanitizer.
