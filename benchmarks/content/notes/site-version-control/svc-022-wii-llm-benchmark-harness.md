---
title: "SVC-022 - Nintendo Wii Native LLM Benchmark Harness and Hardware Baseline"
description: "Reference architecture and verified physical-hardware telemetry for wiillama-bench.dol, iiama2-bench.dol, ftpii-sd.dol, and roofline_cactus.py on a retail Nintendo Wii 4.3U."
section: site-version-control
sectionLabel: "Site / Version Control"
order: "022"
slug: "svc-022-wii-llm-benchmark-harness"
tags: [wii, powerpc, gekko, tev, llm, benchmarking, telemetry, memory]
status: published
draft: false
created: "2026-12-24"
updated: "2026-12-24"
version: "v0.1.0"
maturity: budding
epistemic_status: established
relatedNotes: ["svc-000-index", "rb-002-wii-native-llm-target", "adr-018-wii-native-llm-runtime-and-transfer", "les-006-wiillama-embedded-tokenizer-and-mem2", "er-040-wii-cactus-needle-2bit-port"]
---

# SVC-022 - Nintendo Wii Native LLM Benchmark Harness and Hardware Baseline

This note documents how the native Nintendo Wii small-LLM benchmark harness works and records the synthesized physical-hardware baseline captured on retail `4.3U` silicon (`729 MHz` Broadway PowerPC 750CL, `243 MHz` Hollywood GX/TEV GPU, `121.50 MHz` Macronix DSP). Raw per-boot JSON, CSV, and hardware probe outputs live in gitignored `~/wii-benchmarks/.audit/` (`meth-007` Lesson 11).

## Objective: What the Harness Measures

Stock console demos prove that tokens print on a television, but leave memory headroom, numerical parity, context-depth degradation, and CPU vs GPU tradeoffs unquantified. The harness establishes deterministic, repeatable measurements across four axes:

1. **Exact arena and heap accounting:** Boot and post-load bounds for `MEM1` (`SYS_GetArena1Lo/Hi`) and `MEM2` (`SYS_GetArena2Lo/Hi`), `MEM2 -> MEM1` spillover byte counts, and `mallinfo()` heap drift across 10 multi-turn iterations.
2. **Bit-exact numerical parity:** On-console `llm_selftest()` paired-single vs scalar relative error, `iiama2.c` integer TEV stage FNV-1a hashes verified against `tools/tev_sim/check_dolphin.py`, and 64-bit FNV-1a greedy token-stream hashes compared against Linux host `W_q8 * x_fp32` references.
3. **End-to-end latency and scaling:** Front SD FAT32 sequential read bandwidth, cold `chat_prime()` prefix throughput, prompt prefill (`16`, `128`, `256`/`512` tokens), warm and cold TTFT, 128-token greedy and sampled decode percentiles (`min`, `p50`, `p95`, `max`), 4-point KV context-depth scaling, and `llm_forget()` RoPE KV-shift cost.
4. **Silicon subsystem ceilings:** CPU streaming bandwidth from `MEM1` vs `MEM2`, Hollywood TEV pixel-stage matmul throughput (`split`, `clamp8`, `exact11`), and `121.50 MHz` audio DSP DMA/MAC concurrency.

## Function and Process: Harness Components

| Component | Location | Role |
|-----------|----------|------|
| `wiillama-bench.dol` | `~/WiiLlama/wii/source_bench/bench_main.c` (`Makefile.bench`) | Headless `60.75 MHz` timebase benchmark for `WLM1`/`WLM2` `int8` models (`260K`, `15M`, `32M`); bypasses `skills.c` and `KEYBOARD_Init()`, writes `bench_<tag>.{json,csv}`. |
| `bench_host_fp32` / `bench_host_q8` | `~/WiiLlama/` | Linux x86_64 host parity runners matching Broadway `W_q8 * x_fp32` and scalar `!GEKKO` `W_q8 * x_q8`. |
| `iiama2-bench.dol` | `~/iiama2.c/source_bench/bench_entry.c` (`Makefile.bench`) | Automated wrapper around `brysontang/iiama2.c` `SD:/llama/probe.txt` and `bench.txt`; writes `probe_out.txt` and `bench_out.txt`. |
| `ftpii-sd.dol` + `ftp_deploy.py` | `~/ftpii-sd/` and `~/wii-benchmarks/ftp_deploy.py` | Ephemeral authenticated outbound transfer utility using `4 MiB` `MEM2`-staged `SITE PUTAT` chunks and on-console RFC 6234 `SITE SHA256` verification. |
| `roofline_cactus.py` | `~/wii-benchmarks/roofline_cactus.py` | Stdlib roofline and RAM-bank calculator (`--selftest` verified within `0.78%` of `needle3.cact` byte size) calibrated from `.audit/` telemetry. |

## Structure and Physical: Verified Hardware Baseline

### 1. Memory Hierarchy and Storage Bus Bandwidths

| Bus / Memory Bank | Usable Capacity at Boot | Read Bandwidth (`Measured` vs `Reference`) | Role in Wii LLM Inference |
|-------------------|-------------------------|--------------------------------------------|---------------------------|
| `MEM1` (`0x80000000`, 1T-SRAM) | `21.57 MiB` (`22,616,292` B free; `~19 MiB` post-XFB/tok) | **Measured:** `408 MB/s` (CPU stream); `498.5 MB/s` (`DSP` 4 KiB DMA) | Fastest weight/activation bank; fits `<= 16M` `int8` models (`iiama2.c` `stories15M`) or hot layers in a split allocator. |
| `MEM2` (`0x90000800..0x935e0000`, GDDR3) | `53.87 MiB` (`56,489,984` B; top `10.1 MiB` reserved by IOS) | **Measured:** `147 MB/s` (CPU stream); `168.9 MB/s` (`DSP` 4 KiB DMA) | Primary bank for `32M` `int8` (`42.01 MiB` total), `Needle-3` `121M` 2-bit (`37.21 MiB`), or Hollywood TEV weight textures (`21.95 MiB` for `15M`). |
| Internal Front SD (`SDHC` FAT32) | Up to `32 GB` FAT32 (`> 32 GB` formatted FAT32) | **Measured:** `10.20 - 10.26 MiB/s` (`256 KiB` sequential reads) | Cold model load (`3.30s` for `33.7 MiB`), KV-cache snapshot preload (`~0.30s`), sparse MoE cold-expert fetch, and multi-GB N-gram/RAG lookup (`< 1 ms` per 512 B row). |
| External USB 2.0 (`IOS58` `/dev/usb2`, no cIOS) | Arbitrary flash/SSD (`FAT32`) | **Reference (Wiibrew/libogc):** `~2.5 - 5.4 MB/s` stock `libogc` (`8-12 MB/s` requires cIOS) | Bulk model library and RAG/N-gram storage; slower than internal Front SD for per-token weight paging under no-cIOS posture. |
| GameCube Memory Card / EXI (`Slot A`/`B`) | `0.5 - 8 MiB` official cards; SDGecko `FAT32` | **Reference (YAGCD/EXI):** `~1.2 - 2.3 MB/s` PIO (`16-32 MHz` EXI; DMA unusable due to shift-register bug) | Unsuitable for per-token weight paging; useful for small state blobs or `pico-gecko` co-processor RPC on `RVL-001` consoles. |
| Internal `802.11g` Wi-Fi (`IOS` `/dev/net/ip/top`) | LAN stream | **Measured:** `~101 - 327 KiB/s` TCP (**Reference:** `4-7 MB/s` with USB `AX88772` Ethernet) | `wiiload` binary push, `ftpii-sd` telemetry collection, or speculative-decoding draft verification against a LAN server. |

### 2. Broadway CPU Scaling (`wiillama-bench.dol`, `W_q8 * x_fp32` Paired-Singles)

Across all runs (`3` cold boots each on `260K` and `32M`, `1` cold boot on `15M`), run-to-run variance stayed below `0.05%`, `llm_selftest()` worst relative error was `4.62e-08` (`0` bad outputs), `MEM2` spillover was `0`, 10-turn heap drift was `0 B`, and every greedy 128-token FNV-1a hash matched Linux `bench_host_fp32` 100%:

| Metric | `stories260K` (embedded `MEM1`/`MEM2`) | `stories15M` (`SD -> MEM2` `WLM1`) | `Minueza-32M-Chat` (`SD -> MEM2` `WLM2`) |
|--------|----------------------------------------|------------------------------------|------------------------------------------|
| Parameters / Group size / Context | `260K` / `gs=64` / `512` | `15.19M` / `gs=32` / `256` | `32.79M` / `gs=52` / `1024` |
| `MEM2` used (`weights + KV/state`) | `0.90 MiB` (`52.97 MiB` free) | `19.82 MiB` (`33.95 MiB` free) | `42.01 MiB` (`11.77 MiB` free) |
| Front SD read (`model.bin`) | Embedded in `.dol` (`0 ms`) | `16.31 MiB` in `1,590 ms` (`10.26 MiB/s`) | `33.70 MiB` in `3,304 ms` (`10.20 MiB/s`) |
| Cold `chat_prime` (`133` tok) | N/A (completion) | N/A (completion) | `15,452.2 ms` (`8.61 tok/s`) |
| Prompt prefill (`@16 / @128 / @max`) | `524.6 / 329.0 / 142.0 tok/s` | `18.09 / 16.37 / 14.76 tok/s` | `9.09 / 8.64 / 7.27 tok/s` |
| Greedy 128-tok decode (`mean`) | `231.00 tok/s` (`4.33 ms/tok`) | `6.84 tok/s` (`146.29 ms/tok`) | `4.60 tok/s` (`217.44 ms/tok`) |
| Greedy `p50 / p95` latency | `4.31 / 5.57 ms` | `146.30 / 152.43 ms` | `217.48 / 223.81 ms` |
| Warm TTFT (`25`-tok prompt) | `117.96 ms` | `1,483.73 ms` | `3,209.06 ms` (`18,661 ms` cold) |
| Sampled 128-tok decode | `227.11 tok/s` | `6.83 tok/s` | `4.60 tok/s` |
| Context depth (`shallow -> deep`) | `301.6 (@64) -> 80.4 (@496) tok/s` | `7.16 (@32) -> 6.20 (@240) tok/s` | `5.03 (@64) -> 2.80 (@896) tok/s` |
| `llm_forget` KV RoPE shift | `4.82 ms` (`384` shifted) | `27.66 ms` (`128` shifted) | `86.95 ms` (`768` shifted) |
| Greedy 128-tok FNV-1a parity | `3360c6bfb605ff89` (exact match) | `57adca229b132b06` (exact match) | `2e15bbd4b84c5f84` (exact match) |

### 3. `MEM1` vs `MEM2` and Hollywood TEV GPU Acceleration (`iiama2.c` on `stories15M`)

Running the identical `stories15M` checkpoint through `brysontang/iiama2.c` (`check_dolphin.py` passed all 6 integer TEV selftest hashes bit-for-bit: `cls 85eac69e`, `clamp8 0c0b1c61/e5eeeecb`, `exact11 fcd2a4a2/ad79457a`, `exp 5d9f9e87`) isolates both the **`MEM1` vs `MEM2` memory-bank effect** and **Hollywood TEV GPU offload**:

| Engine (`stories15M` `int8`, `64` steps) | Weights Bank | Measured `tok/s` | `ms/tok` (`matmuls` + `other`) | Speedup vs `MEM2` CPU (`6.84 tok/s`) |
|------------------------------------------|--------------|------------------|--------------------------------|--------------------------------------|
| `WiiLlama` (`wiillama-bench.dol` CPU) | `MEM2` (`147 MB/s`) | `6.84 tok/s` | `146.29 ms` | `1.00x` |
| `iiama2.c` `[CPU]` (`int8` + `int8` KV) | `MEM1` (`408 MB/s`) | `12.66 tok/s` | `78.97 ms` (`76.56` + `2.41`) | `1.85x` (pure `MEM1` SRAM advantage) |
| `iiama2.c` `[split]` (TEV classifier + CPU top-256) | `MEM1` layers + `MEM2` TEV `cls` | `25.38 tok/s` | `39.40 ms` (`35.90` + `3.50`) | `3.71x` (`classifier` `46.46 -> 5.78 ms`) |
| `iiama2.c` `[GPU, fast (clamp8)]` (all matmuls on TEV) | `MEM2` TEV textures (`21.95 MiB`) | `61.89 tok/s` | `16.16 ms` (`12.74` + `3.42`) | `9.05x` (`4.89x` vs `MEM1` CPU) |

Hardware DSP probes (`iiama2_probe_out.txt`) also confirmed that the Wii's `121.50 MHz` audio DSP (`0.61 us` mailbox ping) streams `MEM1` at `498.5 MB/s` and `MEM2` at `168.9 MB/s` concurrently with Broadway CPU reads (`CPU 408 MB/s + DSP 484 MB/s` simultaneously) and sums 6-pass TEV framebuffer tiles in `76.8 us`.

## Verification

```bash
python3 ~/wii-benchmarks/roofline_cactus.py --selftest
PYTHONPATH=~/iiama2.c/tools/tev_sim ~/WiiLlama/.venv/bin/python \
  ~/iiama2.c/tools/tev_sim/check_dolphin.py \
  ~/iiama2.c/models/stories15M.bin ~/iiama2.c/models/tokenizer.bin \
  ~/wii-benchmarks/.audit/iiama2_bench_out.txt
```
