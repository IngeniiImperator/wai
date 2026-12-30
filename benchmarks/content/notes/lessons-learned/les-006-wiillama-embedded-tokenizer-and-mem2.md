---
title: "LES-006 - Wii Native LLM Gotchas: Embedded Tokenizers, MEM2 Ceilings, wiiload argv, and IOS Socket State"
description: "Catalogues nine empirical hardware, toolchain, kernel, and IOS networking pitfalls encountered while bringing up native LLM inference and offline model hot-swapping on a stock Nintendo Wii 4.3U."
section: lessons-learned
sectionLabel: "Lessons Learned"
order: "006"
slug: "les-006-wiillama-embedded-tokenizer-and-mem2"
tags: [wii, devkitpro, libogc, networking, memory, tokenizer, debugging]
status: published
draft: false
created: "2026-12-24"
updated: "2026-12-24"
version: "v0.1.0"
maturity: evergreen
epistemic_status: established
lesson_category: hardware-and-runtime
rule_established: "On Wii devkitPPC targets, reload volatile GQR1..7 registers immediately before paired-single loops whenever libogc GX_DrawDone() or LWP_ThreadSleep may yield, resize Sampler buffers on vocabulary changes when hot-swapping models, verify embedded bin2o tokenizers by SHA-256, and use blocking net_write with net_deinit() on exit."
relatedNotes: ["rb-002-wii-native-llm-target", "svc-022-wii-llm-benchmark-harness", "adr-018-wii-native-llm-runtime-and-transfer", "er-040-wii-cactus-needle-2bit-port"]
---

# LES-006 - Wii Native LLM Gotchas: Embedded Tokenizers, MEM2 Ceilings, wiiload argv, and IOS Socket State

## What happened

During Stages 2 through 8 of standing up a retail Nintendo Wii (`4.3U`, Homebrew Channel, no cIOS) as an automated and offline-swappable LLM target from an Ubuntu 24.04 VirtualBox NAT guest, nine subtle toolchain, kernel, firmware, and silicon behaviors surfaced that would silently break model decoding, fault in paired-single assembly, corrupt transfers, or wedge automated `wiiload` runs if undocumented:

1. **Cloudflare WAF `403` on `apt.devkitpro.org`:** Fetching `https://apt.devkitpro.org/devkitpro-pub.gpg` with default `curl` or `wget` User-Agents returns HTTP `403 Forbidden`. Passing `wget -U "dkp apt"` (matching upstream's `install-devkitpro-pacman` bootstrapper) succeeds cleanly while `Debian APT-HTTP/1.3` works natively.
2. **Embedded `bin2o` tokenizers ignore SD `tokchat.bin`:** `ved1j/WiiLlama` (`wii/source/main.c:688-692`) selects between `tok512_bin`, `tok32k_bin`, and `tokchat_bin` compiled directly into `.dol` RAM (`MEM1`) via `bin2o`. Placing a new `tokchat.bin` on `SD:/apps/wiillama/` has zero runtime effect unless `wii/data/tokchat.bin` matches bit-for-bit or `.dol` is rebuilt.
3. **Host `!GEKKO` vs Broadway `GEKKO` activation quantization divergence:** In `WiiLlama` `wii/source/llm.c:129-181`, `#ifdef GEKKO` computes `W_int8 * x_fp32` directly in PowerPC paired-single registers (`quantize()` is a no-op when `gs % 4 == 0`), whereas `!GEKKO` host C quantizes activations (`W_int8 * x_int8`). Naive Linux host runs therefore diverge on greedy token hashes (`bdc59d32b66d2507` vs `3360c6bfb605ff89` on `260K`; `331781d9157c75e9` vs `2e15bbd4b84c5f84` on `32M`) unless host parity builds evaluate `W_int8 * x_fp32`.
4. **`wiiload 0.5.3` conditional `argv[0]` omission:** Disassembly of `/opt/devkitpro/tools/bin/wiiload` (`0.5.3-1`) revealed two distinct `argv` wire layouts: `wiiload app.dol` (zero extra args) sends `basename("app.dol")` at `argv[0]`, whereas `wiiload app.dol arg1 ...` omits the binary name and places `arg1` at `argv[0]`. Standard `argv[1]` parsers drop the first argument or reject passwords over `wiiload`.
5. **IOS `/dev/net/ip/top` socket stalls and non-blocking `net_write` byte duplication:** Using libogc's POSIX `soc` devoptab wrapper stalled `accept()`/`recv()` on stock IOS, and calling `net_write()` on a non-blocking socket over `802.11g` duplicated partially queued TCP bytes whenever IOS returned `-EAGAIN`. Restoring blocking mode (`FIONBIO = 0`, matching `joedj/ftpii/source/net.c:105`) before `net_write()` and calling `net_deinit()` prior to `exit(0)` eliminated corruption and restored HBC's `4299` listener within ~15 seconds.
6. **`KEYBOARD_Init()` blocks HBC `4299` reload on `exit(0)`:** Stock `WiiLlama` initializes `/dev/usb/oh0` via `KEYBOARD_Init()`. Returning to HBC via **Home** leaves HBC's `4299` TCP port closed (`Connection refused`) until exiting HBC to the Wii System Menu and re-launching HBC. Omitting `KEYBOARD_Init()` in headless benchmark `.dol` targets keeps multi-boot `wiiload` automation reliable.
7. **Usable `MEM2` ceiling (`53.87 MiB`, not `64 MiB`) and the `248,320` Vocabulary Wall:** Although the Wii contains `64 MiB` of physical `MEM2` (`0x90000000..0x94000000`), IOS reserves the top `~10.1 MiB` (`SYS_GetArena2Hi() = 0x935e0000`), leaving exactly `56,489,984` bytes (`53.87 MiB`) at homebrew boot. Modern multilingual vocabularies (`151,936` to `262,144` tokens in `Qwen3.5`, `Qwen3.8`, `Qwen4`, and `Gemma-3`) consume `60-242 MiB` in `embed_tokens` alone even at 2-bit/4-bit/8-bit before loading layer 0.
8. **`libogc 3.2.1` (`tuxedo`) `KThreadSwitchTo` resets volatile `GQR7` across `GX_DrawDone()`, causing `Exception (Alignment)` at `0x8001AAD8`:** Matching crash registers `GPR02 = 0x800962E8` (`_SDA2_BASE_`) and `GPR13 = 0x800ABA40` (`_SDA_BASE_`) pinpointed `iiama2-bench.elf` `axpy_s8` (`psq_l f7, 2(r10), 0, 7` at `source/llm.c:431`) during 6-pass `GXM_EXACT11` TEV inference. `brysontang/iiama2.c` wrote `GQR7 = 0x00060006` (`GQR_S8`) once before the layer loop; when `GX_DrawDone()` slept via `LWP_ThreadSleep` -> `KThreadSwitchTo` -> `__PPCContextPrepareToJump` (`0x80056184`), `libogc 3.2.1` skipped saving caller-saved `GQR0..7`, and `PPCExcptIrqHandler` (`0x800560f0`) restored `KThread+444` (`0` = `GQR_TYPE_FLOAT`, 4-byte alignment) into `GQR7`, faulting on 2-byte-aligned `0x802A644A`. Reloading `mtspr 919` (`GQR_S8`) + `isync` right before `qk4_s8` and `axpy_s8` (`source/llm.c:753,784`) fixed `GXM_EXACT11` on hardware.
9. **Upstream `WiiLlama` `H_MODEL` no-op and `sampler_init` buffer overflow on vocabulary growth (`512 -> 32002`):** Stock `WiiLlama` highlighted the round `MODEL` parameter badge (`H_MODEL`) on hover (`ui.c:335`) while ignoring clicks (`h != H_MODEL` in `main.c:792`), and `sampler_init()` (`llm.c:441`) checked `if (!s->probindex)` without tracking allocated capacity - so loading `stories260K` (`vocab=512`) and hot-swapping to `Minueza-32M` (`vocab=32002`) would overflow `s->seen` by `31,490` bytes in `MEM1`. Tracking `s->cap`, freeing `Model`/`Tokenizer`/`Sampler`/`Chat` heap allocations, and rewinding `SYS_SetArena2Lo(mem2_model_base)` achieved zero-leak offline model cycling verified across 12 full swaps under AddressSanitizer/UBSan.

## Why this matters

Without isolating each hardware and firmware boundary, failures masquerade as unrelated bugs: a `wiiload` `argv[0]` shift looks like bad FTP authentication, IOS non-blocking `net_write` retry duplication looks like SD corruption, `libogc 3.2.1`'s asymmetric `KThreadSwitchTo` / `PPCExcptIrqHandler` `GQR7` restore looks like unaligned weight pointers, `!GEKKO` host `x_q8` activation quantization looks like broken PowerPC paired-single assembly, and `64 MiB` paper math causes `MEM2 -> MEM1` spillover crashes at boot.

## Rule established

- Reload caller-saved `GQR1..7` (`mtspr 913..919`) immediately inside or before every PowerPC paired-single inner loop if any intervening call (`GX_DrawDone`, `VIDEO_WaitVSync`, `fread`, mutex/condvar) can block in `libogc`.
- When hot-swapping models in `MEM2`, checkpoint `SYS_GetArena2Lo()` right after permanent UI allocations, free all `MEM1` `malloc` metadata (`wq..w3`, `Tokenizer`, `Sampler`, `Chat`), and resize `Sampler` buffers whenever `vocab_size > s->cap`.
- Compare `sha256sum` of converted `tok*.bin` against embedded `wii/data/tok*.bin` before deploying any `WiiLlama` `model.bin`.
- Budget Wii `MEM2` strictly against `53.87 MiB` (`56,489,984` bytes) usable arena and prune modern BPE vocabularies (`<= 16,384` tokens) before targeting Wii silicon.
- In every custom Wii `.dol` accepting `wiiload` arguments, inspect `argv[0]` for `.dol`/`.elf` suffixes (`arg_base = 1` vs `0`).
- Use native `<network.h>` `net_*` calls with blocking `net_write`, `MEM2`-staged chunked SD writes, and `net_deinit()` before `exit(0)`; never initialize `/dev/usb/oh0` (`KEYBOARD_Init()`) in unattended `wiiload` runners.
- Never send empty `nc -vz` probes to HBC `4299`; refresh stale `802.11g` PS-Poll / host ARP timers cleanly when `21.1s` Winsock SYN timeouts appear.

## Related

- [[rb-002-wii-native-llm-target]]
- [[svc-022-wii-llm-benchmark-harness]]
- [[adr-018-wii-native-llm-runtime-and-transfer]]
- [[er-040-wii-cactus-needle-2bit-port]]
