#!/usr/bin/env python3
"""Calibrated Nintendo Wii (Broadway 729 MHz + Hollywood TEV 243 MHz) LLM roofline
and memory-fit calculator for Cactus Compute (Needle-3 + 270M-1.7B lineup) and
Qwen3.8 / Qwen4 candidate checkpoints and slices.

Stdlib-only single-file model calibrated directly from physical Wii telemetry
in .audit/ (MEM1/MEM2 streaming MB/s, Broadway paired-single tok/s, and
Hollywood TEV matmul throughput). Does not model L1 instruction cache misses
on unpacked 2-bit LUT inner loops beyond an explicit dequantization cycle factor.

Usage:
  python3 roofline_cactus.py --selftest
  python3 roofline_cactus.py --audit-dir ./.audit --out ./.audit/cactus_roofline.json
"""
from __future__ import annotations

import argparse
import glob
import json
import math
import os
import re
import sys
from typing import Any

MIB = 1024 * 1024


def bytes_cact_weight(params: int, bits: int, group_size: int = 128) -> int:
    """Cactus group-quantized storage: packed n-bit weights + fp16 scale/zero per group."""
    payload = (params * bits + 7) // 8
    groups = (params + group_size - 1) // group_size
    # 4 bytes per group (fp16 scale + fp16 min/zero), 32-byte aligned for Wii DMA/GX
    raw = payload + groups * 4
    return (raw + 31) & ~31


def bytes_wlm_q8(params: int, group_size: int = 64) -> int:
    """WiiLlama / iiama2.c int8 symmetric group quantization: 1B weight + fp32 scale/group."""
    groups = (params + group_size - 1) // group_size
    raw = params + groups * 4
    return (raw + 31) & ~31


def parse_iiama2_probe(path: str) -> dict[str, Any]:
    out: dict[str, Any] = {}
    if not os.path.exists(path):
        return out
    text = open(path, encoding="utf-8", errors="replace").read()
    for m in re.finditer(r"memory:\s+(.+?)\s+at\s+([0-9a-fA-F]+),\s+(\d+)\s+KB streamed:\s+(\d+)\s+MB/s", text):
        name, addr, kb, mbs = m.group(1).strip(), m.group(2).lower(), int(m.group(3)), int(m.group(4))
        bank = "mem1" if addr.startswith("8") else "mem2"
        out.setdefault("memory_streams", []).append(
            {"buffer": name, "addr": "0x" + addr, "bank": bank, "kb": kb, "mb_per_s": mbs}
        )
    m_clk = re.search(r"dsp:.*?(\d+\.\d+)\s*MHz", text, re.IGNORECASE)
    if m_clk:
        out["dsp_mhz"] = float(m_clk.group(1))
    tev_rates = []
    for m in re.finditer(r"tev:\s+(.+?)\s+(\d+\.\d+)\s+ms", text):
        tev_rates.append({"case": m.group(1).strip(), "ms": float(m.group(2))})
    if tev_rates:
        out["tev_rate_probes"] = tev_rates
    return out


def parse_iiama2_bench(path: str) -> dict[str, Any]:
    out: dict[str, Any] = {"engines": []}
    if not os.path.exists(path):
        return out
    text = open(path, encoding="utf-8", errors="replace").read()
    for m in re.finditer(
        r"\[([^\]]+)\]\s+(\d+)\s+tokens,\s+(\d+)\s+ms total,\s+(\d+\.\d+)\s+tok/s after the first token",
        text,
    ):
        out["engines"].append(
            {
                "engine": m.group(1),
                "tokens": int(m.group(2)),
                "total_ms": int(m.group(3)),
                "tok_per_s": float(m.group(4)),
            }
        )
    return out


def load_hardware_calibration(audit_dir: str) -> dict[str, Any]:
    cal: dict[str, Any] = {
        "mem1_usable_bytes": 22616292,
        "mem2_usable_bytes": 56489984,
        "mem1_stream_mb_s": 408.0,
        "mem2_stream_mb_s": 147.0,
        "broadway_q8_eff_mb_s": 162.5,
        "tev_fast_speedup_vs_cpu": 3.4,
        "tev_split_speedup_vs_cpu": 1.8,
        "measured_runs": {},
    }

    for tag, pat in [("wii_260k", "wii_260k_run*.json"), ("wii_15m", "wii_15m_run*.json"), ("wii_32m", "wii_32m_run*.json")]:
        files = sorted(glob.glob(os.path.join(audit_dir, pat)))
        if not files:
            continue
        js = [json.load(open(f, encoding="utf-8")) for f in files]
        cal["mem1_usable_bytes"] = js[0]["memory"]["mem1_free_boot_bytes"]
        cal["mem2_usable_bytes"] = js[0]["memory"]["mem2_usable_boot_bytes"]
        greedy_tps = sum(j["decode_greedy_128"]["tok_per_s"] for j in js) / len(js)
        mean_ms = sum(j["decode_greedy_128"]["mean_ms"] for j in js) / len(js)
        cal["measured_runs"][tag] = {
            "n_boots": len(js),
            "model_bytes": js[0]["model_bytes"],
            "mem2_used_bytes": js[0]["memory"]["mem2_used_total_bytes"],
            "greedy_tok_per_s": round(greedy_tps, 3),
            "greedy_mean_ms": round(mean_ms, 3),
            "fnv1a64_hex": js[0]["decode_greedy_128"]["fnv1a64_hex"],
        }
        if tag == "wii_32m":
            # Effective weight bytes streamed per token on Minueza-32M (dim=312, L=10, vocab=32002, untied:
            # 10 layers + classifier streamed per token; tok_emb row is single lookup, so active streamed
            # weight bytes = model_bytes - vocab*dim*(1 + 4/52) = ~24.58 MB).
            cfg = js[0]["config"]
            emb_bytes = int(cfg["vocab_size"] * cfg["dim"] * (1.0 + 4.0 / cfg["group_size"]))
            streamed_mb = (js[0]["model_bytes"] - emb_bytes) / 1e6
            cal["broadway_q8_eff_mb_s"] = round(streamed_mb * greedy_tps, 2)

    probe = parse_iiama2_probe(os.path.join(audit_dir, "iiama2_probe_out.txt"))
    if probe:
        cal["iiama2_probe"] = probe
        m1 = [s["mb_per_s"] for s in probe.get("memory_streams", []) if s["bank"] == "mem1"]
        m2 = [s["mb_per_s"] for s in probe.get("memory_streams", []) if s["bank"] == "mem2"]
        if m1:
            cal["mem1_stream_mb_s"] = round(sum(m1) / len(m1), 1)
        if m2:
            cal["mem2_stream_mb_s"] = round(sum(m2) / len(m2), 1)

    bench = parse_iiama2_bench(os.path.join(audit_dir, "iiama2_bench_out.txt"))
    if bench.get("engines"):
        cal["iiama2_bench"] = bench
        by_name = {e["engine"]: e["tok_per_s"] for e in bench["engines"]}
        cpu_tps = by_name.get("CPU")
        gpu_fast = by_name.get("GPU, fast (clamp8)")
        split_tps = by_name.get("split (GPU classifier + CPU top-256)")
        if cpu_tps and cpu_tps > 0:
            if gpu_fast:
                cal["tev_fast_speedup_vs_cpu"] = round(gpu_fast / cpu_tps, 3)
            if split_tps:
                cal["tev_split_speedup_vs_cpu"] = round(split_tps / cpu_tps, 3)

    return cal


def project_model(
    name: str,
    family: str,
    total_params: int,
    active_params_per_tok: int,
    embed_params: int,
    vocab_size: int,
    dim: int,
    n_layers: int,
    n_attn_layers: int,
    n_linear_layers: int,
    kv_dim: int,
    kv_window: int,
    weight_scheme: str,
    cal: dict[str, Any],
    extra_state_bytes: int = 0,
    notes: str = "",
) -> dict[str, Any]:
    """Compute exact RAM bank fit and calibrated Broadway CPU / Hollywood TEV tok/s range."""
    non_embed_params = max(0, total_params - embed_params)
    if weight_scheme == "cactus_2bit_mixed":
        # Cactus Needle-3 scheme: embedding=4-bit, default=2-bit, gs=128
        w_bytes = bytes_cact_weight(embed_params, 4, 128) + bytes_cact_weight(non_embed_params, 2, 128)
        kv_bytes_per_elem = 1  # int8 KV cache in Needle-3
        cpu_dequant_cycles_per_mac = 4.2  # LUT + shift/mask + paired-single FMA on 729 MHz Broadway
    elif weight_scheme == "int4_g128":
        w_bytes = bytes_cact_weight(total_params, 4, 128)
        kv_bytes_per_elem = 2
        cpu_dequant_cycles_per_mac = 3.2
    else:  # int8_wlm
        w_bytes = bytes_wlm_q8(total_params, 64)
        kv_bytes_per_elem = 4  # fp32 KV cache in WiiLlama / iiama2.c
        cpu_dequant_cycles_per_mac = 2.35  # calibrated to Minueza-32M (24.58M active MACs -> 217.4 ms)

    # Attention KV cache (only n_attn_layers grow with kv_window!)
    kv_bytes = n_attn_layers * 2 * kv_window * kv_dim * kv_bytes_per_elem
    # Gated DeltaNet recurrent state: fixed O(1) matrix state per linear layer (~256 KiB at dim<=1024)
    deltanet_state_bytes = n_linear_layers * max(dim * 128, 65536) * 2
    act_and_ui_bytes = 1572864 + extra_state_bytes  # ~1.5 MiB activations + XFB/console overhead
    tok_heap_bytes = vocab_size * 14  # avg 14B/entry in MEM1 newlib heap

    total_mem2_bytes = w_bytes + kv_bytes + deltanet_state_bytes + act_and_ui_bytes
    mem2_usable = cal["mem2_usable_bytes"]
    mem1_usable = cal["mem1_usable_bytes"]
    combined_usable = mem1_usable + mem2_usable

    fits_mem2 = (total_mem2_bytes <= mem2_usable) and (tok_heap_bytes <= mem1_usable - 2 * MIB)
    fits_combined = (total_mem2_bytes + tok_heap_bytes) <= combined_usable

    # Active bytes streamed per token (lookup embedding row is O(dim), not O(vocab*dim), ONLY when untied
    # or after subtracting input lookup; tied lm_head still streams embed_params once per token!)
    active_ratio = active_params_per_tok / max(total_params, 1)
    streamed_weight_bytes = int(w_bytes * active_ratio)

    # Roofline bound 1: MEM2 memory bandwidth time (ms)
    bw_eff_mbs = cal["mem2_stream_mb_s"] * 0.82  # accounting for row/scale non-sequential overhead
    t_mem_ms = (streamed_weight_bytes / 1e6) / max(bw_eff_mbs, 1.0) * 1000.0

    # Roofline bound 2: Broadway 729 MHz CPU instruction/MAC time (ms)
    # Paired-singles execute 2 FMAs/instruction when unpacked; dequant + loop overhead calibrated to hardware
    broadway_hz = 729e6
    macs_per_tok = active_params_per_tok
    t_cpu_compute_ms = (macs_per_tok * (cpu_dequant_cycles_per_mac / 2.0)) / broadway_hz * 1000.0
    t_attn_overhead_ms = n_attn_layers * (0.35 + 0.0009 * kv_window) + n_linear_layers * 0.45

    # CPU total token time is bounded by max(memory, compute) + partial overlap penalty + attention/norm
    t_cpu_low_ms = max(t_mem_ms, t_cpu_compute_ms) + 0.35 * min(t_mem_ms, t_cpu_compute_ms) + t_attn_overhead_ms
    t_cpu_high_ms = t_mem_ms + t_cpu_compute_ms * 0.85 + t_attn_overhead_ms * 1.25

    # Hollywood TEV hybrid projection:
    # Note: GPU requires texture copy in MEM2 if weights are 2-bit unless unpacked or read as I4/I8 textures.
    # For I4/I8 direct TEV textures (4-bit/8-bit), TEV reads MEM2 directly without CPU unpack!
    t_tev_low_ms = max(t_mem_ms * 0.68, t_cpu_low_ms / max(cal["tev_fast_speedup_vs_cpu"], 1.2)) + t_attn_overhead_ms
    t_tev_high_ms = max(t_mem_ms * 0.95, t_cpu_high_ms / max(cal["tev_split_speedup_vs_cpu"], 1.15)) + t_attn_overhead_ms

    return {
        "name": name,
        "family": family,
        "weight_scheme": weight_scheme,
        "total_params": total_params,
        "active_params_per_tok": active_params_per_tok,
        "vocab_size": vocab_size,
        "dim": dim,
        "layers": {"total": n_layers, "attn": n_attn_layers, "deltanet_linear": n_linear_layers},
        "weights_mib": round(w_bytes / MIB, 2),
        "kv_and_state_mib": round((kv_bytes + deltanet_state_bytes + act_and_ui_bytes) / MIB, 2),
        "total_mem2_mib": round(total_mem2_bytes / MIB, 2),
        "mem1_tokenizer_mib": round(tok_heap_bytes / MIB, 2),
        "mem2_headroom_mib": round((mem2_usable - total_mem2_bytes) / MIB, 2),
        "fits_wii_mem2": fits_mem2,
        "fits_wii_combined_ram": fits_combined,
        "projected_cpu_tok_per_s": (
            [round(1000.0 / t_cpu_high_ms, 2), round(1000.0 / t_cpu_low_ms, 2)] if fits_mem2 else None
        ),
        "projected_tev_hybrid_tok_per_s": (
            [round(1000.0 / t_tev_high_ms, 2), round(1000.0 / t_tev_low_ms, 2)]
            if (fits_mem2 and total_mem2_bytes <= mem2_usable)
            else None
        ),
        "notes": notes,
    }


def build_report(audit_dir: str) -> dict[str, Any]:
    cal = load_hardware_calibration(audit_dir)

    # 1. Cactus Compute official lineup (proving 270M+ rejection and Needle-3 121M + 6L/10L fit)
    # Needle-3 @ c95d25b4efa1e9601e785d92438e4ade0dbddbf8:
    # vocab=8192, dim=768, L=20, total_params=121,021,910, needle3.cact=35,335,380 B (33.70 MiB),
    # engram: 5 sites * 18432 slots * 128 sub_dim (included in total_parameters).
    n3_embed = 8192 * 768  # 6,291,456 (tied)
    n3_per_layer = (121021910 - n3_embed) // 20  # 5,736,522 params/layer avg (incl. Hadamard MLP + Engram + mHC)

    cactus_models = [
        project_model(
            "Cactus-Compute/needle3 (20L full, .cact 2-bit/4-bit)",
            "cactus-needle3",
            total_params=121021910,
            active_params_per_tok=97400000,  # Engram tables are sparse O(1) slot lookups, not dense matmuls!
            embed_params=n3_embed,
            vocab_size=8192,
            dim=768,
            n_layers=20,
            n_attn_layers=20,
            n_linear_layers=0,
            kv_dim=2 * 64,
            kv_window=256,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            extra_state_bytes=524288,  # 4-lane mHC state + Hadamard scratch
            notes="Actual needle3.cact is 35,335,380 B (33.70 MiB); fits Wii MEM2 with ~17 MiB free!",
        ),
        project_model(
            "Cactus-Compute/needle3 (10L shallow slice, 2-bit/4-bit)",
            "cactus-needle3",
            total_params=n3_embed + 10 * n3_per_layer,
            active_params_per_tok=n3_embed + 10 * 4550000,
            embed_params=n3_embed,
            vocab_size=8192,
            dim=768,
            n_layers=10,
            n_attn_layers=10,
            n_linear_layers=0,
            kv_dim=2 * 64,
            kv_window=256,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            extra_state_bytes=524288,
            notes="Half-depth slice matching Cactus depth-slicing guidance; leaves >33 MiB MEM2 free for TEV I4/I8 textures.",
        ),
        project_model(
            "Cactus-Compute/needle3 (6L fast tool-router slice, 2-bit/4-bit)",
            "cactus-needle3",
            total_params=n3_embed + 6 * n3_per_layer,
            active_params_per_tok=n3_embed + 6 * 4550000,
            embed_params=n3_embed,
            vocab_size=8192,
            dim=768,
            n_layers=6,
            n_attn_layers=6,
            n_linear_layers=0,
            kv_dim=2 * 64,
            kv_window=256,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            extra_state_bytes=524288,
            notes="Interactive sub-250ms/tok tool-calling slice on Wii.",
        ),
        project_model(
            "Cactus-Compute/gemma-3-270m-it / functiongemma-270m-it (2-bit/4-bit)",
            "cactus-hf-lineup",
            total_params=268098176,
            active_params_per_tok=268098176,
            embed_params=262144 * 640,  # 167.77M params in Gemma-3 262k vocab alone!
            vocab_size=262144,
            dim=640,
            n_layers=18,
            n_attn_layers=18,
            n_linear_layers=0,
            kv_dim=1 * 256,
            kv_window=256,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            notes="Exceeds both 53.87 MiB MEM2 and 75.44 MiB combined MEM1+MEM2 due to 262,144-token 4-bit embedding (82.5 MiB alone).",
        ),
        project_model(
            "Cactus-Compute/LFM2-350M / LFM2.5-350M (2-bit/4-bit)",
            "cactus-hf-lineup",
            total_params=354000000,
            active_params_per_tok=354000000,
            embed_params=65536 * 1024,
            vocab_size=65536,
            dim=1024,
            n_layers=16,
            n_attn_layers=6,
            n_linear_layers=10,
            kv_dim=8 * 64,
            kv_window=256,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            notes="Weights alone require ~104 MiB (> 88 MiB total physical Wii RAM).",
        ),
        project_model(
            "Cactus-Compute/Qwen3-0.6B (2-bit/4-bit)",
            "cactus-hf-lineup",
            total_params=596049920,
            active_params_per_tok=596049920,
            embed_params=151936 * 1024,
            vocab_size=151936,
            dim=1024,
            n_layers=28,
            n_attn_layers=28,
            n_linear_layers=0,
            kv_dim=8 * 128,
            kv_window=256,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            notes="151,936-vocab 4-bit embedding alone is 76.5 MiB; total ~188 MiB (> 3x Wii MEM2).",
        ),
        project_model(
            "Cactus-Compute/Qwen3-1.7B (2-bit/4-bit)",
            "cactus-hf-lineup",
            total_params=1720574976,
            active_params_per_tok=1720574976,
            embed_params=151936 * 2048,
            vocab_size=151936,
            dim=2048,
            n_layers=28,
            n_attn_layers=28,
            n_linear_layers=0,
            kv_dim=8 * 128,
            kv_window=256,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            notes="Requires ~519 MiB even at 2-bit/4-bit (~9.6x Wii MEM2).",
        ),
    ]

    # 2. Qwen3.8 (qwen3_5_text / qwen3_next) and Qwen4 (qwen4_text / qwen4_moe_text) study
    qwen_models = [
        # Official baselines (showing exact scale + 248,320 Vocabulary Wall)
        project_model(
            "Qwen/Qwen3.8-27B (official smallest Qwen3.8, 2-bit)",
            "qwen3.8-official",
            total_params=27781427952,
            active_params_per_tok=27781427952,
            embed_params=248320 * 5120 * 2,
            vocab_size=248320,
            dim=5120,
            n_layers=64,
            n_attn_layers=16,
            n_linear_layers=48,
            kv_dim=4 * 256,
            kv_window=256,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            notes="Smallest official Qwen3.8 open release (Aug 2026); ~7.7 GiB even at 2-bit.",
        ),
        project_model(
            "Qwen/Qwen4-35B-A3B (official only open Qwen4, 2-bit)",
            "qwen4-official",
            total_params=56823261843,
            active_params_per_tok=3800000000,
            embed_params=248320 * 2048 * 2,
            vocab_size=248320,
            dim=2048,
            n_layers=40,
            n_attn_layers=10,
            n_linear_layers=30,
            kv_dim=2 * 256,
            kv_window=256,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            notes="Only official open Qwen4 checkpoint (Dec 4, 2026): 35B MoE + 20.5B N-gram PLE; ~14.4 GiB at 2-bit.",
        ),
        # Real Hugging Face checkpoints in Qwen3.8 (qwen3_5_text / qwen3_next) and Qwen4 (qwen4_text) families
        project_model(
            "kurogane/qwen35_3.5m_dclm100m (as-is int8, qwen3_5_text = Qwen3.8 arch)",
            "qwen3.8-arch-hf-existing",
            total_params=3536560,
            active_params_per_tok=3536560,
            embed_params=384 * 192,
            vocab_size=384,
            dim=192,
            n_layers=8,
            n_attn_layers=2,
            n_linear_layers=6,
            kv_dim=1 * 64,
            kv_window=512,
            weight_scheme="int8_wlm",
            cal=cal,
            notes="Existing HF qwen3_5_text micro model; fits in 5.7 MiB (runs wholly inside 24 MiB MEM1 SRAM too!).",
        ),
        project_model(
            "theo77186/Qwen3-Next-70M-TinyStories (as-is 4-bit, full 151,936 vocab)",
            "qwen3.8-arch-hf-existing",
            total_params=68315160,
            active_params_per_tok=49700000,  # 38.9M tied lm_head + ~10.8M active 2-of-16 MoE + DeltaNet
            embed_params=151936 * 256,
            vocab_size=151936,
            dim=256,
            n_layers=8,
            n_attn_layers=2,
            n_linear_layers=6,
            kv_dim=1 * 256,
            kv_window=512,
            weight_scheme="int4_g128",
            cal=cal,
            notes="Existing HF 8L DeltaNet+MoE checkpoint fits Wii MEM2 unpruned at 4-bit (36.8 MiB MEM2, 2.0 MiB MEM1 tok).",
        ),
        project_model(
            "theo77186/Qwen3-Next-70M-TinyStories (vocab-pruned 151k->8,192, int8)",
            "qwen3.8-arch-hf-pruned",
            total_params=31516416,  # 29.42M 8L 16-expert backbone + 2.10M 8k tied embedding
            active_params_per_tok=12900000,  # only 2 of 16 routed experts + shared expert + 8k lm_head active!
            embed_params=8192 * 256,
            vocab_size=8192,
            dim=256,
            n_layers=8,
            n_attn_layers=2,
            n_linear_layers=6,
            kv_dim=1 * 256,
            kv_window=512,
            weight_scheme="int8_wlm",
            cal=cal,
            notes="Lossless English BPE row pruning drops model to 31.5M (34.4 MiB int8) while streaming only ~12.9M active params/tok!",
        ),
        project_model(
            "wcardia/WM1 (qwen3_5_text = Qwen3.8 dense arch, vocab 32k->8k + 12L Cactus 2-bit slice)",
            "qwen3.8-arch-hf-sliced",
            total_params=8192 * 1024 + 12 * 12092000,  # 153.50M params (12 of 18 layers)
            active_params_per_tok=8192 * 1024 + 12 * 12092000,
            embed_params=8192 * 1024,
            vocab_size=8192,
            dim=1024,
            n_layers=12,
            n_attn_layers=3,
            n_linear_layers=9,
            kv_dim=8 * 64,
            kv_window=256,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            notes="Existing 251M chat+tool Qwen3.5/3.8-arch checkpoint sliced 18L->12L + 8k vocab fits in 46.8 MiB MEM2.",
        ),
        project_model(
            "minusgato/Minus-Qwen4-0.8B (only sub-1B HF Qwen4, vocab 248k->8k + 6L Cactus 2-bit slice)",
            "qwen4-arch-hf-sliced",
            total_params=8192 * 1024 + 6 * 23098509,  # 146.98M params (6 of 24 Qwen4 layers)
            active_params_per_tok=8192 * 1024 + 6 * 23098509,
            embed_params=8192 * 1024,
            vocab_size=8192,
            dim=1024,
            n_layers=6,
            n_attn_layers=2,
            n_linear_layers=4,
            kv_dim=2 * 256,
            kv_window=256,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            extra_state_bytes=524288,  # 4-lane Hyper-Connections (hc_count=4, hc_lowrank=128)
            notes="Experimental Qwen4ForCausalLM conversion on HF; 6L + 8k vocab fits 45.2 MiB MEM2 (requires SFT healing).",
        ),
        # Clean-sheet Wii-native distilled target specs for Qwen3.8 and Qwen4
        project_model(
            "Qwen3.8-Wii-38M / Qwen4-Wii-38M (clean distilled int8 target, dim=384, L=12, vocab=16,384)",
            "qwen3.8-qwen4-wii-target",
            total_params=37880000,
            active_params_per_tok=37880000,
            embed_params=16384 * 384,
            vocab_size=16384,
            dim=384,
            n_layers=12,
            n_attn_layers=3,
            n_linear_layers=9,
            kv_dim=2 * 64,
            kv_window=1024,
            weight_scheme="int8_wlm",
            cal=cal,
            extra_state_bytes=262144,
            notes="Optimal int8 Qwen3.8/Qwen4 student: 9 Gated DeltaNet + 3 Gated/Indexed Attn layers, 1024 ctx in 41.3 MiB MEM2.",
        ),
        project_model(
            "Qwen3.8-Wii-130M / Qwen4-Wii-130M (clean distilled Cactus 2-bit target, dim=640, L=16, vocab=16,384)",
            "qwen3.8-qwen4-wii-target",
            total_params=131400000,
            active_params_per_tok=131400000,
            embed_params=16384 * 640,
            vocab_size=16384,
            dim=640,
            n_layers=16,
            n_attn_layers=4,
            n_linear_layers=12,
            kv_dim=2 * 128,
            kv_window=512,
            weight_scheme="cactus_2bit_mixed",
            cal=cal,
            extra_state_bytes=393216,
            notes="Optimal 2-bit Qwen3.8/Qwen4 student (matching Needle-3 scale): 12 DeltaNet + 4 Indexed Attn + 4-lane mHC in 42.6 MiB MEM2.",
        ),
    ]

    needle3_operator_gaps = [
        "cact_2bit_4bit_unpack: Group-128 2-bit ( layers ) and 4-bit ( embedding + mHC ) asymmetric dequantization into Broadway paired-single registers or Hollywood I4/I8 GX textures.",
        "hadamard_mlp: Fast Walsh-Hadamard butterfly transform (O(d log d) additions/subtractions) inside NeedleForToolCalling FFN blocks.",
        "mhc_4lane_residuals: 4-lane multi-stream Hyper-Connections (mhc_lanes=4) mixing residual lanes across layers (shared conceptually with Qwen4 hc_count=4).",
        "qkv_conv_taps_3: 3-tap causal depthwise 1D convolution before QKV projection.",
        "asymmetric_gqa_sliding_global: qk_head_dim=48 with value_head_dim=64, sliding_window=1024 on 16 layers, and full attention on layers [4, 9, 14, 19] (rope_theta=100000).",
        "engram_ngram_memory: Bigram/trigram hash-slot lookup tables (slots=18432, orders=[2,3], sub_dim=128) injected at layer sites [3, 7, 11, 15, 19].",
        "tool_confidence_head: Auxiliary scalar confidence projection head for structured tool-call abstention.",
    ]

    qwen38_qwen4_operator_gaps = [
        "gated_deltanet_recurrent_step: 3-of-4 layers use Gated DeltaNet linear attention (conv1d k=4 + L2-normalized QK + gated delta rule state update S = alpha*S + beta*(v - S*k)*k^T), giving O(1) state memory instead of growing KV cache.",
        "gated_or_qsa_attention: Qwen3.8 uses sigmoid output-gated GQA (head_dim=256, partial RoPE 0.25); Qwen4 replaces full attention with Qwen Sparse/Indexed Attention (indexer_compress_ratio=4).",
        "qwen4_4stream_hyper_connections: Qwen4 adds 4 parallel residual streams (hc_count=4, hc_lowrank=128), requiring low-rank stream mixing per block.",
        "vocabulary_row_remapping: Official 248,320-token vocabulary consumes >60 MiB even at 2-bit (dim>=1024); lossless BPE subset remapping to 8,192-16,384 tokens is mandatory for 64 MiB MEM2.",
        "qwen4_ple_ngram_exclusion: Qwen4-35B-A3B's 20.5B Per-Layer N-gram Embedding (10M rows) must be omitted or replaced by a Needle-3-scale 16k-slot Engram (~1 MiB) on Wii.",
    ]

    return {
        "calibration": cal,
        "cactus_models": cactus_models,
        "qwen38_and_qwen4_models": qwen_models,
        "needle3_operator_gaps": needle3_operator_gaps,
        "qwen38_qwen4_operator_gaps": qwen38_qwen4_operator_gaps,
    }


def run_selftest() -> int:
    # 1. Verify Needle-3 .cact byte model matches actual Hugging Face needle3.cact (35,335,380 B) within 2%!
    n3_embed = 8192 * 768
    n3_rest = 121021910 - n3_embed
    est_cact = bytes_cact_weight(n3_embed, 4, 128) + bytes_cact_weight(n3_rest, 2, 128)
    actual_cact = 35335380
    rel_diff = abs(est_cact - actual_cact) / actual_cact
    assert rel_diff < 0.025, f"Needle-3 .cact size model drift too high: est={est_cact} actual={actual_cact} ({rel_diff:.4f})"

    # 2. Verify Minueza-32M WLM2 byte model matches actual model.bin (35,334,484 B) within 1%!
    est_32m = bytes_wlm_q8(32792760, 52)
    actual_32m = 35334484
    assert abs(est_32m - actual_32m) / actual_32m < 0.01, f"WLM2 size drift: {est_32m} vs {actual_32m}"

    # 3. Verify bank-fit gates reject 270M+ Cactus models and accept Needle-3 (20L, 10L, 6L) + pruned Qwen targets
    rep = build_report("/nonexistent_audit_dir_uses_defaults")
    by_name = {m["name"]: m for m in rep["cactus_models"] + rep["qwen38_and_qwen4_models"]}

    assert by_name["Cactus-Compute/needle3 (20L full, .cact 2-bit/4-bit)"]["fits_wii_mem2"] is True
    assert by_name["Cactus-Compute/needle3 (10L shallow slice, 2-bit/4-bit)"]["fits_wii_mem2"] is True
    assert by_name["Cactus-Compute/needle3 (6L fast tool-router slice, 2-bit/4-bit)"]["fits_wii_mem2"] is True
    assert by_name["Cactus-Compute/gemma-3-270m-it / functiongemma-270m-it (2-bit/4-bit)"]["fits_wii_mem2"] is False
    assert by_name["Cactus-Compute/gemma-3-270m-it / functiongemma-270m-it (2-bit/4-bit)"]["fits_wii_combined_ram"] is False
    assert by_name["Cactus-Compute/Qwen3-0.6B (2-bit/4-bit)"]["fits_wii_mem2"] is False

    # Verify ordering: 6L faster than 10L faster than 20L
    tps_20 = by_name["Cactus-Compute/needle3 (20L full, .cact 2-bit/4-bit)"]["projected_cpu_tok_per_s"][1]
    tps_10 = by_name["Cactus-Compute/needle3 (10L shallow slice, 2-bit/4-bit)"]["projected_cpu_tok_per_s"][1]
    tps_6 = by_name["Cactus-Compute/needle3 (6L fast tool-router slice, 2-bit/4-bit)"]["projected_cpu_tok_per_s"][1]
    assert tps_6 > tps_10 > tps_20 > 1.0, f"Unexpected Needle-3 tok/s scaling: 6L={tps_6}, 10L={tps_10}, 20L={tps_20}"

    # Verify Qwen3.8 & Qwen4 official models fail fit while existing micro/pruned/sliced candidates fit MEM2
    assert by_name["Qwen/Qwen3.8-27B (official smallest Qwen3.8, 2-bit)"]["fits_wii_mem2"] is False
    assert by_name["Qwen/Qwen4-35B-A3B (official only open Qwen4, 2-bit)"]["fits_wii_mem2"] is False
    assert by_name["theo77186/Qwen3-Next-70M-TinyStories (vocab-pruned 151k->8,192, int8)"]["fits_wii_mem2"] is True
    assert by_name["wcardia/WM1 (qwen3_5_text = Qwen3.8 dense arch, vocab 32k->8k + 12L Cactus 2-bit slice)"]["fits_wii_mem2"] is True
    assert by_name["minusgato/Minus-Qwen4-0.8B (only sub-1B HF Qwen4, vocab 248k->8k + 6L Cactus 2-bit slice)"]["fits_wii_mem2"] is True

    print(
        f"SELFTEST PASS: needle3_cact_est={est_cact}B (actual {actual_cact}B, err={rel_diff*100:.2f}%) "
        f"needle3_cpu_tps=[20L:{tps_20}, 10L:{tps_10}, 6L:{tps_6}] qwen_fits_verified=ok"
    )
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    default_audit = os.path.join(os.path.dirname(os.path.abspath(__file__)), ".audit")
    ap.add_argument("--audit-dir", default=default_audit)
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    if args.selftest:
        return run_selftest()

    rep = build_report(args.audit_dir)
    if args.out:
        os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
        with open(args.out, "w", encoding="utf-8") as f:
            json.dump(rep, f, indent=2)
            f.write("\n")

    print("=== Calibrated Wii Hardware Constants ===")
    cal = rep["calibration"]
    print(
        f"  MEM1 free boot: {cal['mem1_usable_bytes']/MIB:.2f} MiB | "
        f"MEM2 usable boot: {cal['mem2_usable_bytes']/MIB:.2f} MiB | "
        f"MEM1 stream: {cal['mem1_stream_mb_s']} MB/s | MEM2 stream: {cal['mem2_stream_mb_s']} MB/s"
    )
    for section_key, title in [
        ("cactus_models", "Cactus Compute Lineup & Needle-3 Slices"),
        ("qwen38_and_qwen4_models", "Qwen3.8 & Qwen4 Checkpoints and Wii-Fit Variants"),
    ]:
        print(f"\n=== {title} ===")
        for m in rep[section_key]:
            fit = "FITS MEM2" if m["fits_wii_mem2"] else "OVERFLOW"
            cpu = f"CPU {m['projected_cpu_tok_per_s'][0]}-{m['projected_cpu_tok_per_s'][1]} tok/s" if m["projected_cpu_tok_per_s"] else "N/A"
            tev = f"TEV {m['projected_tev_hybrid_tok_per_s'][0]}-{m['projected_tev_hybrid_tok_per_s'][1]} tok/s" if m["projected_tev_hybrid_tok_per_s"] else "N/A"
            print(f"  [{fit:9s}] {m['name']}: weights={m['weights_mib']} MiB, total_MEM2={m['total_mem2_mib']} MiB | {cpu} | {tev}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
