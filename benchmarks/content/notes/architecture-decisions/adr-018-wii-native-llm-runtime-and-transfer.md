---
title: "ADR-018 - Native Wii Small-LLM Runtime, Manual Least-Privilege Toolchain, and Ephemeral SD Transfer"
description: "Selects ved1j/WiiLlama (Broadway paired-singles) plus brysontang/iiama2.c (Hollywood TEV GPU profiler), manual keyring-scoped devkitPro APT provisioning, and ephemeral outbound single-port/PASV SD transfer under default-deny UFW."
section: architecture-decisions
sectionLabel: "Architecture Decisions"
order: "018"
slug: "adr-018-wii-native-llm-runtime-and-transfer"
tags: [adr, wii, powerpc, devkitpro, llm, security, ufw, benchmarking]
status: published
draft: false
created: "2026-12-24"
updated: "2026-12-24"
version: "v0.1.0"
maturity: budding
epistemic_status: established
relatedNotes: ["rb-002-wii-native-llm-target", "svc-022-wii-llm-benchmark-harness", "les-006-wiillama-embedded-tokenizer-and-mem2", "er-040-wii-cactus-needle-2bit-port", "meth-001-c2-squared", "meth-007-aidlc-sdlc-overlay"]
---

# ADR-018 - Native Wii Small-LLM Runtime, Manual Least-Privilege Toolchain, and Ephemeral SD Transfer

<!-- C2-squared echelon tags (meth-001): invisible when rendered; guide authoring. -->

<!-- echelon: Objective/Function -->
## Status

Accepted (2026-12-24). Verified end-to-end on physical Nintendo Wii `4.3U` hardware driven from an isolated Ubuntu 24.04.5 LTS VirtualBox guest.

<!-- echelon: Objective/Function -->
## Context

Standing up a retail Nintendo Wii (`729 MHz` PowerPC 750CL Broadway CPU, `243 MHz` Hollywood GX/TEV GPU, `24 MiB` `MEM1` 1T-SRAM + `64 MiB` `MEM2` GDDR3, stock IOS `4.3U` with Homebrew Channel and no custom cIOS) as a reproducible small-LLM target from an Ubuntu 24.04 VM required resolving four architectural choices under strict host/guest isolation:

1. **Toolchain trust boundary:** Upstream devkitPro installation instructions recommend piping `install-devkitpro-pacman` directly to `sudo bash` or running privileged Docker containers. Both violate least-privilege execution and obscure GPG keyring provenance.
2. **Inference runtime selection:** General-purpose C++ runtimes (`llama.cpp`, `Cactus Compute` `libcactus`) ship x86_64, ARM64, and WebAssembly SIMD backends without big-endian 32-bit PowerPC 750CL (`paired-single` SIMD) support or two-bank `24 MiB + 64 MiB` arena awareness. Meanwhile, two purpose-built Wii C99 engines exist: `ved1j/WiiLlama` (GQA/Llama/Mistral chat support up to `34M` `int8` parameters with Broadway paired-single assembly) and `brysontang/iiama2.c` (`TinyStories-15M` `int8` with Broadway CPU, Hollywood 8-bit/11-bit TEV GPU matmul offload, and 121.5 MHz DSP/memory hardware probes).
3. **Network and firewall posture:** VirtualBox NAT (`10.0.2.15/24`) isolates the guest from unsolicited LAN traffic while the operator mandated `ufw default deny incoming` and `ufw default deny outgoing` with per-port egress allowlists. Classic active FTP (`PORT`) requires inbound TCP data connections from `<WII_LAN_IP>` back into the NAT guest, which NAT and `deny incoming` drop.
4. **Telemetry integrity:** Stock `WiiLlama` intercepts arithmetic, time, and system questions via hardcoded shortcuts (`skills.c`), renders interactively with `KEYBOARD_Init()`, and writes no machine-readable latency or memory-bank statistics.

Alternatives considered:

- **Cross-compile `llama.cpp` or claim `cactus-compute` compatibility directly:** Rejected. Stock `llama.cpp` lacks Gekko paired-single assembly and `MEM1`/`MEM2` split-arena allocators, while `cactus-compute` distributes closed/prebuilt ARM/x86/Wasm binaries (`libcactus`) and 270M+ default Hub models (`>= 82 MiB` weights at 2-bit/4-bit) that exceed physical Wii RAM. A ground-up 2-bit PowerPC port is scoped honestly in [[er-040-wii-cactus-needle-2bit-port]].
- **Run upstream `install-devkitpro-pacman` as root or loosen `/opt/devkitpro` permissions:** Rejected. Manual GPG fingerprint verification (`EF430A2C881536E3E3CD3D98C9D672AF4128A2F1`) and `0644 root:root` `/usr/share/keyring/devkitpro-pub.gpg` achieve identical package state (`devkitPPC r51-1`, `libogc 3.2.1-1`) with full auditability.
- **Switch VirtualBox back to Bridged networking or enable inbound FTP:** Rejected. Outbound `wiiload` (`4299/tcp`) plus an ephemeral RAM-resident transfer `.dol` (`ftpii-sd.dol`) using outbound connections (`2121/tcp`), one-session random passwords, `4 MiB` `MEM2`-staged resumable `SITE PUTAT` writes, and on-console RFC 6234 `SITE SHA256` verification preserve strict NAT + `deny incoming` isolation.

<!-- echelon: Process -->
## Decision

Adopt a dual-engine native C99 benchmark and deployment architecture governed by five invariants:

1. **Manual keyring-scoped devkitPro APT setup:** Provision `/usr/share/keyring/devkitpro-pub.gpg` (`SHA-256 534ce02efac65851a80e542b915d1650047c3c6df43c7e20be1375dfa9ab247f`) and `/etc/apt/sources.list.d/devkitpro.list` manually; restrict `sudo` exclusively to `apt`, `ufw`, and `dkp-pacman`; execute all builds and Python conversions as an unprivileged `<BUILD_USER>`.
2. **Complementary native Wii C99 engines:** Use `ved1j/WiiLlama` (`1f4ce7dd188cb14c5bdc9508553bec84e74f9782`) as the interactive `SD:/apps/wiillama/boot.dol` chat target (`Felladrin/Minueza-32M-Chat` `WLM2` `int8`, `1024` context) and Broadway CPU scaling baseline (`260K`, `15M`, `32M`), paired with `brysontang/iiama2.c` (`6105e4d3e92c10e5de207b9eb56446a2f3a1eaf7`) to measure physical `MEM1`/`MEM2` bandwidth, 121.5 MHz DSP ceiling, and Hollywood TEV GPU (`split`, `clamp8`, `exact11`) speedup on identical `stories15M` weights.
3. **Separate deterministic benchmark binaries (`wiillama-bench.dol` and `iiama2-bench.dol`):** Keep stock `wiillama.dol` and `iiama2.dol` unmodified; compile dedicated headless benchmark `.dol` targets that bypass `skills.c` and `KEYBOARD_Init()`, time every phase via Broadway's `60.75 MHz` hardware timebase (`gettime()`), verify bit-exact greedy FNV-1a token parity against Linux host `W_q8 * x_fp32` references, write structured `.json`/`.csv`/`bench_out.txt` telemetry to SD, and unmount FAT cleanly before returning to Homebrew Channel.
4. **Ephemeral authenticated outbound SD transfer (`ftpii-sd.dol`):** Push `ftpii-sd.dol` into RAM via `wiiload` only during deployment/collection windows with a 96-bit random session password, stage uploads in `MEM2` (`SITE PUTAT`) to decouple `802.11g` TCP receive from FAT32 SD cluster writes, verify on-console `SITE SHA256`, call `net_deinit()` on `SITE EXIT`, and remove the temporary outbound `2121/tcp` UFW rule immediately afterward.
5. **Raw vs curated separation (`meth-007` Lesson 11):** Retain raw `.json`, `.csv`, `probe_out.txt`, and `bench_out.txt` artifacts in gitignored `~/wii-benchmarks/.audit/` and synthesize verified findings into Norma notes and stage-gated `scratchpad.md`.

<!-- echelon: Function/Task -->
## Consequences

**Easier**

- Reproducible sub-millisecond timing stability (`< 0.05%` run-to-run jitter across 3 cold boots) with cryptographic FNV-1a output parity between Linux x86_64 (`W_q8 * x_fp32`) and 729 MHz PowerPC Broadway paired-single assembly (`3360c6bfb605ff89` on `260K`; `2e15bbd4b84c5f84` on `Minueza-32M-Chat`).
- Hands-free multi-boot benchmarking over `wiiload` without pulling the SD card or opening inbound firewall ports on the Ubuntu VM.
- Direct empirical calibration of `MEM1`/`MEM2` bandwidth and CPU vs TEV throughput for evaluating 2-bit `Cactus-Compute/needle3` and pruned/sliced `Qwen3.8` and `Qwen4` architectures ([[er-040-wii-cactus-needle-2bit-port]]).

**Harder**

- `WiiLlama` embeds tokenizers (`tokchat.bin`, `tok32k.bin`, `tok512.bin`) into `.dol` at link time, so switching to a model with a distinct vocabulary requires rebuilding `.dol` rather than only swapping `SD:/apps/wiillama/model.bin` ([[les-006-wiillama-embedded-tokenizer-and-mem2]]).
- Wii `802.11g` (`~100-250 KiB/s` sustained TCP over IOS `/dev/net/ip/top`) takes ~3-5 minutes to upload a `34 MiB` model, making `MEM2`-staged chunked resume (`SITE PUTAT`) essential for multi-megabyte transfers.

**Revisit**

- Evaluate [[er-040-wii-cactus-needle-2bit-port]] if operator workflows require structured tool calling (`Needle-3` `121M`) or hybrid Gated DeltaNet reasoning (`Qwen3.8` / `Qwen4` student slices) within `53.87 MiB` `MEM2`.
