---
title: "ER-040 - Native Wii 2-Bit Tool-Calling and Hybrid DeltaNet Port (Cactus Needle-3, Qwen3.8, and Qwen4)"
description: "Proposes a custom PowerPC 750CL + Hollywood TEV + split MEM1/MEM2 inference engine for 2-bit Cactus-Compute/needle3 (121M) and vocabulary-pruned Qwen3.8 / Qwen4 hybrid Gated DeltaNet models, plus sparse SD/USB N-gram and MoE offload."
section: enhancement-requests
sectionLabel: "Enhancement Requests"
order: "040"
slug: "er-040-wii-cactus-needle-2bit-port"
tags: [enhancement-request, wii, powerpc, cactus-compute, needle3, qwen, quantization, tev]
status: published
draft: false
created: "2026-12-24"
updated: "2026-12-24"
version: "v0.1.0"
maturity: seedling
epistemic_status: working
relatedNotes: ["er-000-index", "adr-018-wii-native-llm-runtime-and-transfer", "svc-022-wii-llm-benchmark-harness", "rb-002-wii-native-llm-target", "les-006-wiillama-embedded-tokenizer-and-mem2"]
relatedPrompts: ["steward"]
er_type: feature
er_priority: P2
er_status: proposed
er_format: rfc-lite
ux_surface: non-ui
---

# ER-040 - Native Wii 2-Bit Tool-Calling and Hybrid DeltaNet Port (Cactus Needle-3, Qwen3.8, and Qwen4)

<!-- C2-squared echelon tags (meth-001): invisible when rendered; guide authoring. -->

<!-- echelon: Objective -->
## Summary

Proposes a Phase 2 native C99 PowerPC 750CL (`paired-single`) + Hollywood TEV (`I4`/`I8` texture) + split `MEM1`/`MEM2` runtime to execute sub-4-bit tool-calling and hybrid linear-attention models on retail Nintendo Wii hardware: specifically `Cactus-Compute/needle3` (`121.02M` params, `33.70 MiB` `.cact`) and vocabulary-pruned/sliced `Qwen3.8` (`qwen3_5_text` / `qwen3_next`) and `Qwen4` (`qwen4_text`) checkpoints, augmented by out-of-core Front SD (`10.26 MiB/s`) sparse expert and N-gram lookup tables. Filed as `er_status: proposed` per `STANDARDS.md` RULE 1.

<!-- echelon: Objective/Function -->
## Motivation

Stage 7 and Stage 8 hardware benchmarks ([[svc-022-wii-llm-benchmark-harness]]) proved that a stock Wii (`21.57 MiB` usable `MEM1` at `408 MB/s` + `53.87 MiB` usable `MEM2` at `147 MB/s` = `75.44 MiB` total usable RAM) runs `int8` Llama/Mistral models up to `~38M` parameters in `MEM2` (`4.60 tok/s` on `Minueza-32M-Chat`) and reaches `61.89 tok/s` on `15.2M` parameters when matmuls run on the `243 MHz` Hollywood TEV GPU.

Three constraints prevent running modern on-device tool-calling models (`Cactus Compute`) or current `Qwen3.8` / `Qwen4` architectures out of the box:

1. **No PowerPC runtime in `cactus-compute` and `270M+` RAM overflow:** `cactus-compute` ships prebuilt ARM64/x86_64/WebAssembly binaries (`libcactus`) and no big-endian 32-bit PowerPC backend. Furthermore, calibrated modeling in `~/wii-benchmarks/roofline_cactus.py` proves that every `270M - 1.7B` Cactus Hub checkpoint (`gemma-3-270m-it` at `115.7 MiB`, `LFM2-350M` at `116.5 MiB`, `Qwen3-0.6B` at `212.5 MiB`) exceeds physical Wii RAM (`88 MiB` raw, `75.44 MiB` usable) even at 2-bit/4-bit due to `65k - 262k` token embedding tables.
2. **Why `Cactus-Compute/needle3` (`121M`) DOES fit:** Inspection of `Cactus-Compute/needle3` (`c95d25b4efa1e9601e785d92438e4ade0dbddbf8`) confirmed `vocab_size = 8,192`, `hidden_size = 768`, `20` layers, and `embedding=4, mhc=4, default=2, group_size=128` quantization, producing an actual `needle3.cact` file of `35,335,380` bytes (`33.70 MiB`, within `896` bytes of `Minueza-32M-Chat`!). Even all `20` layers fit in `MEM2` (`37.21 MiB` with `kv_window=256`), and shallow `10L` (`21.20 MiB`) and `6L` (`14.79 MiB`) slices fit with `> 32 MiB` headroom.
3. **The `Qwen3.8` / `Qwen4` `248,320` Vocabulary Wall vs Hybrid `DeltaNet` Advantage:**
   - Official `Qwen3.8` checkpoints start at `27.78B` (`Qwen/Qwen3.8-27B`, `qwen3_5_text`) and the only public `Qwen4` checkpoint as of December 2026 is `Qwen/Qwen4-35B-A3B` (`56.82B` total / `3.8B` active + `20.5B` N-gram PLE). Official `0.8B` siblings (`Qwen/Qwen3.5-0.8B`) and community conversions (`minusgato/Minus-Qwen4-0.8B`) use `vocab_size = 248,320`, whose tied `dim=1024` embedding table alone (`254.3M` params) exceeds `53.87 MiB` `MEM2` even at 2-bit.
   - However, both `Qwen3.8` (`qwen3_5_text`) and `Qwen4` (`qwen4_text`) use a `3:1` hybrid layout (`3x Gated DeltaNet` linear attention with constant `O(1)` recurrent matrix state + `1x Gated/Indexed Attention`), eliminating `75%` of linear KV-cache memory growth and avoiding the context-depth slowdown measured on `Minueza-32M` (`5.03 -> 2.80 tok/s`). Existing Hub checkpoints (`kurogane/qwen35_3.5m_dclm100m`, `theo77186/Qwen3-Next-70M-TinyStories`, `wcardia/WM1` `12L`, and `minusgato/Minus-Qwen4-0.8B` `6L`) plus clean distilled `38M` (`int8`) and `130M` (`2-bit`) students fit cleanly inside `MEM2` once vocabulary rows are remapped to `8,192 - 16,384` tokens.

<!-- echelon: Function/Process -->
## Proposal

Build an unprivileged C99 Wii inference target (`wii-hybrid-llm.dol`) in four modular increments:

1. **Split `MEM1` (`~19 MiB` @ `408 MB/s`) + `MEM2` (`53.87 MiB` @ `147 MB/s`) Arena Allocator:** Expand usable model + KV capacity from `53.87 MiB` to `~72 MiB` (`+34%`) with zero hardware modifications by pinning the output classifier, hot early layers, and inner-loop scratch buffers in `MEM1` 1T-SRAM (`1.85x` measured CPU speedup over `MEM2`) while placing remaining layers and TEV `I4`/`I8` textures in `MEM2`.
2. **`NeedleForToolCalling` (`Cactus-Compute/needle3`) PowerPC + TEV Kernels:**
   - Big-endian `.cact` loader supporting `group_size=128` 2-bit layer weights and 4-bit embeddings/`mHC` weights, paired with LUT-free bit-shift unpack into Broadway paired-single (`psq_l` / `ps_madd`) registers and optional Hollywood `GX_TF_I4` / `GX_TF_I8` TEV texture matmuls.
   - `Needle-3` architectural operators: Fast Walsh-Hadamard (`hadamard`) FFN butterfly (`O(d log d)`), 4-lane Hyper-Connections (`mhc_lanes=4`), 3-tap causal QKV depthwise `conv1d` (`qkv_conv_taps=3`), asymmetric GQA (`qk_head_dim=48`, `value_head_dim=64`, `rope_theta=100000`, `sliding_window=1024` with full attention at `[4, 9, 14, 19]`), `Engram` bigram/trigram slot lookup (`slots=18432, sub_dim=128` at `[3, 7, 11, 15, 19]`), and the scalar `confidence` head.
   - Runtime `--layers {6,10,20}` depth-slice selector.
3. **`Qwen3.8` (`qwen3_5_text` / `qwen3_next`) and `Qwen4` (`qwen4_text`) Hybrid Kernels + Offline Vocab Remapper:**
   - Offline Python converter (`tools/export_qwen_wii.py`, `numpy` + `safetensors` header parser only) performing lossless English/tool BPE row pruning (`248,320` or `151,936 -> 8,192 / 16,384` tokens) and big-endian `int8`/`4-bit`/`2-bit` export.
   - Gated DeltaNet recurrent kernel (`conv1d` `k=4`, L2-normalized Q/K, gated delta state update `S = alpha * S + beta * (v - S*k) * k^T` in `MEM1` SRAM), sigmoid output-gated GQA (`Qwen3.8`), Qwen Indexed/Sparse Attention (`indexer_compress_ratio=4`, `Qwen4`), and 4-stream low-rank Hyper-Connections (`hc_count=4, hc_lowrank=128`, shared conceptually between `Needle-3` and `Qwen4`).
4. **Sparse Out-of-Core Front SD / USB Extensions (Avoiding Dense Paging Traps):**
   - **KV-cache `chat_prime` snapshot file (`SD:/apps/.../prime.kv`):** Load primed system-prompt KV states at `10.26 MiB/s` in `< 0.8s` instead of recomputing `15.45s` of prefill at boot.
   - **Out-of-core `PLE` / `Engram` N-gram & RAG index on Front SD or `IOS58` USB 2.0:** Serve multi-gigabyte `Qwen4`-style Per-Layer N-gram Embedding tables (`1` 512-byte sector seek per token = `< 1 ms` on flash SD) and sparse cold MoE experts (`theo77186/Qwen3-Next-70M-TinyStories` / fine-grained MoE) without dense per-token weight swapping (which `10.26 MiB/s` SD and `2.5-5.4 MB/s` stock USB 2.0 / `1.2-2.3 MB/s` EXI Memory Card buses bottleneck to `< 0.35 tok/s`).

Relevant `ux-*` laws (if any): none apply (`ux_surface: non-ui`; embedded C99 kernels and CLI conversion tooling).

<!-- echelon: Task -->
## Acceptance criteria

- [ ] Operator accepts `ER-040` (`er_status: accepted`) before C99 runtime implementation begins (`STANDARDS.md` RULE 1).
- [ ] Linux host reference and `wii-hybrid-llm.dol` achieve greedy FNV-1a token parity on `Cactus-Compute/needle3` (`6L`, `10L`, and `20L`) and on at least one real `Qwen3.8`-architecture checkpoint (`kurogane/qwen35_3.5m_dclm100m` or vocab-pruned `theo77186/Qwen3-Next-70M-TinyStories`).
- [ ] Split `MEM1 + MEM2` allocator demonstrates zero uncontrolled spillovers and sustains within the calibrated roofline ranges below on physical Wii `4.3U` hardware.

<!-- echelon: Structure -->
## Calibrated Memory and Throughput Projections (`roofline_cactus.py`)

Calibrated from measured physical Wii `MEM1` (`408 MB/s`), `MEM2` (`147 MB/s`), Broadway paired-single (`4.60 - 12.66 tok/s`), and Hollywood TEV (`61.89 tok/s` `clamp8`) telemetry:

| Candidate Model / Slice | Quantization | Weights (`MiB`) | Total `MEM2` (`MiB`) | Fits `53.87 MiB` `MEM2`? | Projected Broadway CPU | Projected TEV Hybrid |
|-------------------------|--------------|-----------------|----------------------|--------------------------|------------------------|----------------------|
| `Cactus-Compute/needle3` (`20L` full, `121.0M`) | `.cact` `4b` emb / `2b` layers | `33.96` (`33.70` actual) | `37.21` | Yes (`16.66 MiB` free) | `2.04 - 2.66 tok/s` | `3.90 - 5.77 tok/s` |
| `Cactus-Compute/needle3` (`10L` slice, `63.7M`) | `.cact` `4b` emb / `2b` layers | `18.57` | `21.20` | Yes (`32.67 MiB` free) | `3.77 - 4.97 tok/s` | `7.23 - 10.50 tok/s` |
| `Cactus-Compute/needle3` (`6L` slice, `40.7M`) | `.cact` `4b` emb / `2b` layers | `12.42` | `14.79` | Yes (`39.08 MiB` free) | `5.69 - 7.61 tok/s` | `10.97 - 15.60 tok/s` |
| `Cactus-Compute/gemma-3-270m-it` (`268.1M`) | `.cact` `4b` emb / `2b` layers | `111.91` | `115.66` | No (`262k` vocab wall) | N/A | N/A |
| `Cactus-Compute/Qwen3-0.6B` (`596.0M`) | `.cact` `4b` emb / `2b` layers | `196.97` | `212.47` | No (`152k` vocab + `28L`) | N/A | N/A |
| `kurogane/qwen35_3.5m_dclm100m` (`3.54M`, `Qwen3.8` arch) | `int8` (`as-is`) | `3.58` | `6.33` (fits `MEM1`!) | Yes (`> 47 MiB` free) | `24.1 - 26.7 tok/s` (`~45+` in `MEM1`) | `29.5 - 39.2 tok/s` |
| `theo77186/Qwen3-Next-70M-TinyStories` (`68.3M` MoE) | `4-bit` (`as-is`, `152k` vocab) | `34.61` | `37.86` | Yes (`16.01 MiB` free) | `3.15 - 3.82 tok/s` | `4.71 - 6.52 tok/s` |
| `theo77186/Qwen3-Next-70M-TinyStories` (`31.5M` pruned) | `int8` (`vocab -> 8,192`, `12.9M` active) | `31.93` | `36.18` | Yes (`17.69 MiB` free) | `7.31 - 7.98 tok/s` | `8.90 - 12.25 tok/s` |
| `wcardia/WM1` (`Qwen3.8` arch, `12L` + `8k` vocab, `153.5M`) | Cactus `2-bit` | `43.17` | `47.67` | Yes (`6.20 MiB` free) | `1.32 - 1.73 tok/s` | `2.60 - 3.83 tok/s` |
| `minusgato/Minus-Qwen4-0.8B` (`6L` + `8k` vocab, `147.0M`) | Cactus `2-bit` (needs SFT heal) | `41.42` | `44.92` | Yes (`8.95 MiB` free) | `1.38 - 1.81 tok/s` | `2.75 - 4.03 tok/s` |
| Distilled `Qwen3.8-Wii-38M` / `Qwen4-Wii-38M` (`12L`, `16k` vocab) | `int8` (`9` DeltaNet + `3` Attn) | `38.38` | `44.26` | Yes (`9.61 MiB` free) | `2.53 - 2.75 tok/s` | `3.08 - 4.26 tok/s` |
| Distilled `Qwen3.8-Wii-130M` / `Qwen4-Wii-130M` (`16L`, `16k` vocab) | Cactus `2-bit` (`12` DeltaNet + `4` Attn) | `37.74` | `42.49` | Yes (`11.38 MiB` free) | `1.51 - 1.99 tok/s` | `2.96 - 4.31 tok/s` |
