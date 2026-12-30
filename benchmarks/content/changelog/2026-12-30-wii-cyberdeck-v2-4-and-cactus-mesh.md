---
title: "Backfill PR #1: Wii NC-Deck v2.4 UI, native wii-needle, libwiieth WMSH mesh, and 12-op profiler"
slug: "2026-12-30-wii-cyberdeck-v2-4-and-cactus-mesh"
date: "2026-12-30"
version: "v0.1.0-backfill.1"
session_scope: "Backfill changelog entry covering merged PR #1 (eff3702, 110c311, dc85991): WiiLlama NC-Deck v2.4 Cyberdeck/Matrix UI, offline hot-swapper and WKV1 KV cache, GQR7 TEV IRQ fix, 12-operator mftb profiler, Cactus v4.0.0 host suite, native MEM1-resident wii-needle v1 runtime, and libwiieth WMSH pipeline mesh worker."
pr: [1]
changed:
  - "wiillama/ (NEW in standalone repo): NC-Deck v2.4 Cyberdeck HUD and Matrix digital-rain UI, JetBrainsMono Nerd Font atlases, zero-leak MEM2 model hot-swapper, atomic WKV1 KV-prefix cache, and 12-operator mftb hardware profiler."
  - "iiama2/ and ftpii-sd/ (NEW in standalone repo): Hollywood TEV GQR7 + isync IRQ-clobber fix and single-client MEM2-staged sd:/ FTP responder."
  - "cactus/host_bench/ and cactus/wii-needle/ (NEW): locked cactus-compute==4.0.0 Linux benchmark suite and native C99 + paired-single Cactus-Compute/needle v1 runtime (int8 and MEM1-resident int4)."
  - "wii-eth/ and wii-mesh-worker/ (NEW): vendored libwiieth with Apple A1277 05ac:1402 patch and WMSH 4310/tcp pipeline-parallel worker verified on live Ubuntu VM -> Wii 1 Wi-Fi."
  - "benchmarks/analyze_metrics.py, PROVENANCE.md,adr-019, rb-003, and svc-023 (NEW): Plane A statistical evaluator, cryptographic artifact lineage ledger, and Wave 1/2 architecture and operations notes."
stable:
  - "Greedy 128-token FNV-1a hashes on retail Wii 4.3U match Stage 7 baselines across stories260K (3360c6bfb605ff89), stories15M (57adca229b132b06), and Minueza-32M-Chat (2e15bbd4b84c5f84)."
opened: []
resolved: []
filing: []
tags: [wii, wiillama, nc-deck, cactus-compute, wii-needle, libwiieth, wmsh, benchmarking]
draft: false
---

# Backfill PR #1: Wii NC-Deck v2.4 UI, native wii-needle, libwiieth WMSH mesh, and 12-op profiler

**Author:** Syntaxis

This backfill entry records the standalone repository import and Wave 1/2 hardware deliverables merged in [PR #1](https://github.com/IngeniiImperator/wai/pull/1) (`dc85991`).

## Why

Consolidating `wiillama/`, `iiama2/`, `ftpii-sd/`, `cactus/`, `wii-eth/`, `wii-mesh-worker/`, and `benchmarks/` into `IngeniiImperator/wai` established reproducible `devkitPPC r51-1` builds, cryptographic provenance (`PROVENANCE.md`), native `MEM1`-resident `Needle v1` tool-calling (`10.79 tok/s`), and `WMSH` (`4310/tcp`) pipeline transport on retail Wii `4.3U` hardware.

## Verification

- **Retail Wii `4.3U` hardware:** Verified `wiillama-bench.dol` (`+0.006%..+0.117%` `mftb` profiler overhead), `wii-needle.dol` (`10/10` tool-call accuracy and `10/10` FNV-1a parity in both `int8` and `MEM1`-resident `int4`), and `wii-mesh-worker.dol` (`128/128` FNV-1a parity on live `Ubuntu VM -> Wii 1` Wi-Fi).
- **Host selftests:** `analyze_metrics.py --selftest`, `roofline_cactus.py --selftest`, `ftp_deploy.py selftest`, and `bench_cactus_host.py --selftest` all passed.

## Related

- [[svc-023-wii-cyberdeck-matrix-ui-and-hot-swapper]]
- [[adr-019-wii-hardware-ram-and-mesh-architecture]]
- [[rb-003-cactus-suite-and-multi-wii-mesh]]
