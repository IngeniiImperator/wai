---
title: "Establish Nintendo Wii native small-LLM target, hardware telemetry suite, and Cactus/Qwen roofline"
slug: "2026-12-24-wii-native-llm-benchmark-baseline"
date: "2026-12-24"
version: "v0.1.0"
session_scope: "Harden Ubuntu 24.04 NAT VM, provision devkitPPC manually without root scripts, deploy ved1j/WiiLlama (260K, 15M, Minueza-32M-Chat) and brysontang/iiama2.c to retail Nintendo Wii 4.3U hardware, capture deterministic CPU/GPU/DSP/SD telemetry, and model Cactus Needle-3 plus Qwen3.8/Qwen4 fit."
pr: []
changed:
  - "content/notes/operations-runbooks/rb-002-wii-native-llm-target.md (NEW): step-by-step least-privilege runbook for Ubuntu UFW lockdown, manual devkitPro APT provisioning, model conversion, and ephemeral SD deployment."
  - "content/notes/site-version-control/svc-022-wii-llm-benchmark-harness.md (NEW): architecture and verified physical-hardware baseline across Broadway paired-singles, MEM1 vs MEM2, Front SD, Hollywood TEV GPU, and 121.5 MHz DSP."
  - "content/notes/architecture-decisions/adr-018-wii-native-llm-runtime-and-transfer.md (NEW): records runtime selection, manual GPG keyring trust boundary, headless benchmark targets, and MEM2-staged outbound SD transfer."
  - "content/notes/enhancement-requests/er-040-wii-cactus-needle-2bit-port.md (NEW): proposes a split MEM1/MEM2 PowerPC + TEV engine for 2-bit Cactus-Compute/needle3 (121M), vocabulary-pruned Qwen3.8/Qwen4 hybrid DeltaNet slices, and sparse SD/USB N-gram/MoE offload."
  - "content/notes/lessons-learned/les-006-wiillama-embedded-tokenizer-and-mem2.md (NEW): documents nine empirical devkitPro, wiiload argv[0], IOS socket, KEYBOARD_Init(), embedded tokenizer, libogc GQR7 IRQ clobber, Sampler overflow, and 53.87 MiB MEM2 lessons."
  - "roofline_cactus.py (NEW): stdlib hardware-calibrated roofline and RAM-bank fit model with runnable --selftest verification."
  - "ftp_deploy.py (NEW): authenticated outbound client with resumable MEM2-staged SITE PUTAT uploads, on-console RFC 6234 SITE SHA256 verification, and runnable --selftest."
  - "scratchpad.md: condensed verified state across all 8 execution stages."
  - "AGENTS.md: area agent guide with dash-free validation command."
stable:
  - "Stock ved1j/WiiLlama wii/wiillama.dol (10c4110e...) and stock brysontang/iiama2.c iiama2.dol (77429844...) remain unmodified in their upstream checkouts."
  - "Ubuntu 24.04 UFW remains on default deny incoming and per-port default deny outgoing."
opened:
  - "wii-cactus-needle-qwen-hybrid-port"
resolved: []
filing:
  - "er-040"
tags: [wii, powerpc, devkitpro, llm, benchmarking, cactus-compute, qwen, security]
draft: false
---

# Establish Nintendo Wii native small-LLM target, hardware telemetry suite, and Cactus/Qwen roofline

**Author:** Syntaxis

A retail Nintendo Wii (`4.3U`, Homebrew Channel + BootMii, no cIOS) is now provisioned, deployed (`SD:/apps/wiillama/`), and benchmarked end-to-end from a locked-down Ubuntu 24.04.5 LTS VirtualBox NAT guest, with raw hardware telemetry archived in gitignored `~/wii-benchmarks/.audit/` and Norma-compliant documentation staged under `~/wii-benchmarks/content/`.

## Why

Running small language models natively on 2006 console silicon (`729 MHz` PowerPC 750CL Broadway, `243 MHz` Hollywood TEV GPU, `24 MiB` `MEM1` + `64 MiB` `MEM2`) requires empirical measurements of real memory-bank ceilings, SD/network I/O, numerical parity, and GPU matmul speedups rather than emulator estimates or unverified cross-compilation assumptions.

## Key design decisions

- **Manual least-privilege toolchain & strict UFW egress ([[rb-002-wii-native-llm-target]], [[adr-018-wii-native-llm-runtime-and-transfer]]):** Verified `devkitpro-pub.gpg` unprivileged (`EF430A2C881536E3E3CD3D98C9D672AF4128A2F1`), provisioned `/usr/share/keyring/devkitpro-pub.gpg` (`0644 root:root`) without remote root scripts, and kept UFW on `default deny incoming` and `default deny outgoing`.
- **Dedicated headless benchmark `.dol` targets ([[svc-022-wii-llm-benchmark-harness]], [[les-006-wiillama-embedded-tokenizer-and-mem2]]):** Built `wiillama-bench.dol` and `iiama2-bench.dol` alongside untouched stock `.dol` binaries, bypassing `skills.c` shortcuts and `KEYBOARD_Init()` USB handle locks while verifying `wiiload 0.5.3` `argv[0]` shifts and bit-exact greedy FNV-1a token hashes.
- **Honest 2-bit Cactus & `Qwen3.8`/`Qwen4` scoping ([[er-040-wii-cactus-needle-2bit-port]]):** Proved via `roofline_cactus.py` why `270M+` Cactus models and `248,320`-vocab `Qwen3.8`/`Qwen4` models overflow `53.87 MiB` `MEM2`, while `Cactus-Compute/needle3` (`121M`, `33.70 MiB` `.cact`) and vocabulary-pruned `Qwen3.8`/`Qwen4` hybrid Gated DeltaNet models fit cleanly and benefit from `O(1)` recurrent state plus sparse Front SD N-gram/MoE lookups.

## Verification

- **Physical Wii `wiillama-bench.dol` parity & stability:** `stories260K` (`231.00 tok/s`, FNV `3360c6bfb605ff89`), `stories15M` (`6.84 tok/s` from `MEM2`, FNV `57adca229b132b06`), and `Minueza-32M-Chat` (`4.60 tok/s`, `10.20 MiB/s` SD read, `42.01 / 53.87 MiB` `MEM2`, FNV `2e15bbd4b84c5f84`) all matched Linux `bench_host_fp32` 100% with `< 0.05%` jitter, `0` spillovers, and `0 B` 10-turn heap drift.
- **Physical Wii `iiama2.c` GPU/memory/DSP verification:** `check_dolphin.py` passed all 6 integer Hollywood TEV stage hashes (`Exit code: 0`), measuring `MEM1` at `408 MB/s`, `MEM2` at `147 MB/s`, `DSP` at `121.50 MHz` (`498.5 MB/s` `MEM1` DMA), `12.66 tok/s` on `MEM1` CPU (`1.85x` vs `MEM2`), `25.38 tok/s` on `split`, and `61.89 tok/s` on `GPU, fast (clamp8)` (`9.05x` vs `MEM2` CPU).
- **Local unit & schema gates:** `python3 ~/wii-benchmarks/ftp_deploy.py selftest` passed, `python3 ~/wii-benchmarks/roofline_cactus.py --selftest` passed (`0.78%` accuracy vs actual `needle3.cact`), and zero em/en dashes, echelon ordering, frontmatter schema, and LAN-identifier redaction checks passed across `content/`.

## Status

Staged in `~/wii-benchmarks/` for inclusion in a standalone Wii GitHub repository (`norma-agent` remains strictly untouched).

## Related

- [[rb-002-wii-native-llm-target]]
- [[svc-022-wii-llm-benchmark-harness]]
- [[adr-018-wii-native-llm-runtime-and-transfer]]
- [[er-040-wii-cactus-needle-2bit-port]]
- [[les-006-wiillama-embedded-tokenizer-and-mem2]]
