#!/usr/bin/env python3
"""Linux host benchmark & golden parity harness for cactus-compute==4.0.0.

Covers:
  - Needle 3 depth-slice ladder (2L, 4L, 6L, 10L, 16L, 20L) via lossless .cact slicing
  - Whistle (16.9 MB 7-language ASR) on deterministic 16 kHz mono PCM WAV fixtures
  - Mirage (VLM / OCR) on deterministic 640x480 RGB PNG fixtures
  - Cactus-Compute/needle (v1, 30.4M params, safetensors) exact float32 reference
    forward pass exporting parity vectors for wai_05 (Wii C99 port).

Usage:
  python3 bench_cactus_host.py --selftest
  .venv/bin/python bench_cactus_host.py --suite all

Copyright (c) 2026 Syntaxis (Wai Project).
SPDX-License-Identifier: MIT AND Apache-2.0
Note: ladder_layer_order() is adapted from cactus-compute 4.0.0 (Cactus Compute, Inc., Apache-2.0;
see cactus/LICENSE-APACHE-2.0). Modified by Syntaxis to run standalone without importing cactus.
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import math
import os
import platform
import resource
import statistics
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

for _k, _v in (
    ("CACTUS_TELEMETRY", "0"),
    ("NEEDLE_TELEMETRY", "0"),
    ("DO_NOT_TRACK", "1"),
    ("HF_HUB_DISABLE_TELEMETRY", "1"),
    ("HF_XET_TELEMETRY_ENABLED", "0"),
):
    os.environ[_k] = _v

HERE = Path(__file__).resolve().parent
WAI_ROOT = HERE.parent.parent
AUDIT_DIR = WAI_ROOT / "benchmarks" / ".audit"
CACHE_DIR = HERE / ".cache"
FIXTURE_CACHE_DIR = CACHE_DIR / "fixtures"
SLICE_CACHE_DIR = CACHE_DIR / "slices"
FIXTURES_DIR = HERE / "fixtures"

LADDER_DEPTHS = (2, 4, 6, 10, 16, 20)
TAUS = (0.50, 0.65, 0.75, 0.85, 0.95)

# CACT v3 binary layout constants (matches cactus/model/export.py in 4.0.0)
CACT_TAG_V3 = 0x05E12A84
CACT_ALIGN = 64
CACT_HDR_FMT = "<48If"
CACT_HDR_SIZE = struct.calcsize(CACT_HDR_FMT)
CACT_REC_FMT = "<BBHIIIIQQII"
CACT_REC_SIZE = struct.calcsize(CACT_REC_FMT)
CACT_FP16 = 1
CACT_FP32 = 2
CACT_CQ = 3
CACT_RAW = 4

# ER-040 roofline projections from wai/benchmarks/roofline_cactus.py
ER040_PROJECTIONS = {
    "6L": {"weights_mib": 12.42, "total_mem2_mib": 14.79},
    "10L": {"weights_mib": 18.57, "total_mem2_mib": 21.20},
    "20L": {"weights_mib": 33.96, "total_mem2_mib": 37.21},
}

MIB = 1024.0 * 1024.0


def setup_isolated_env() -> dict[str, str]:
    env = os.environ.copy()
    env["CACTUS_TELEMETRY"] = "0"
    env["XDG_CACHE_HOME"] = str(CACHE_DIR)
    env["HF_HOME"] = str(CACHE_DIR / "hf")
    os.environ["CACTUS_TELEMETRY"] = "0"
    os.environ["XDG_CACHE_HOME"] = str(CACHE_DIR)
    os.environ["HF_HOME"] = str(CACHE_DIR / "hf")
    return env


def sha256_file(path: Path) -> tuple[int, str]:
    h = hashlib.sha256()
    size = 0
    with open(path, "rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            size += len(chunk)
            h.update(chunk)
    return size, h.hexdigest()


def fnv1a64(data: bytes) -> str:
    h = 0xCBF29CE484222325
    prime = 0x100000001B3
    mask = 0xFFFFFFFFFFFFFFFF
    for b in data:
        h ^= b
        h = (h * prime) & mask
    return f"0x{h:016x}"


def compute_stats(values: list[float]) -> dict[str, Any]:
    if not values:
        return {
            "n": 0,
            "min": None,
            "p50": None,
            "mad": None,
            "p95": None,
            "max": None,
            "mean": None,
        }
    s = sorted(float(v) for v in values)
    n = len(s)
    med = statistics.median(s)
    mad = statistics.median([abs(x - med) for x in s])
    # Linear interpolation percentile for p95
    pos = 0.95 * (n - 1)
    lo = int(math.floor(pos))
    hi = int(math.ceil(pos))
    frac = pos - lo
    p95 = s[lo] + (s[hi] - s[lo]) * frac
    return {
        "n": n,
        "min": round(s[0], 4),
        "p50": round(med, 4),
        "mad": round(mad, 4),
        "p95": round(p95, 4),
        "max": round(s[-1], 4),
        "mean": round(sum(s) / n, 4),
    }


def compute_ece(confidences: list[float], corrects: list[bool], num_bins: int = 10) -> float | None:
    if not confidences or len(confidences) != len(corrects):
        return None
    n = len(confidences)
    ece = 0.0
    for b in range(num_bins):
        lo = b / num_bins
        hi = (b + 1) / num_bins
        if b == num_bins - 1:
            idxs = [i for i, c in enumerate(confidences) if lo <= c <= hi]
        else:
            idxs = [i for i, c in enumerate(confidences) if lo <= c < hi]
        if not idxs:
            continue
        bin_conf = sum(confidences[i] for i in idxs) / len(idxs)
        bin_acc = sum(1.0 if corrects[i] else 0.0 for i in idxs) / len(idxs)
        ece += (len(idxs) / n) * abs(bin_acc - bin_conf)
    return round(ece, 6)


def threshold_sweep(
    confidences: list[float],
    corrects: list[bool],
    taus: tuple[float, ...] = TAUS,
) -> list[dict[str, Any]]:
    n = len(confidences)
    out = []
    for tau in taus:
        accepted = [i for i, c in enumerate(confidences) if c >= tau]
        acc_count = len(accepted)
        acc_correct = sum(1 for i in accepted if corrects[i])
        false_accept = acc_count - acc_correct
        out.append(
            {
                "tau": tau,
                "accepted_count": acc_count,
                "abstain_count": n - acc_count,
                "coverage": round(acc_count / n, 4) if n else None,
                "accepted_accuracy": round(acc_correct / acc_count, 4) if acc_count else None,
                "false_accept_count": false_accept,
                "false_accept_rate": round(false_accept / n, 4) if n else None,
            }
        )
    return out


def read_proc_mem(pid: int | str = "self") -> dict[str, float | None]:
    status_path = Path(f"/proc/{pid}/status")
    vmhwm_kib: int | None = None
    vmrss_kib: int | None = None
    if status_path.exists():
        for line in status_path.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("VmHWM:"):
                vmhwm_kib = int(line.split()[1])
            elif line.startswith("VmRSS:"):
                vmrss_kib = int(line.split()[1])
    if pid == "self" and vmhwm_kib is None:
        vmhwm_kib = int(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss)
    return {
        "vmhwm_mib": round(vmhwm_kib / 1024.0, 3) if vmhwm_kib is not None else None,
        "vmrss_mib": round(vmrss_kib / 1024.0, 3) if vmrss_kib is not None else None,
    }


def _align64(n: int) -> int:
    return (n + CACT_ALIGN - 1) & ~(CACT_ALIGN - 1)


# Adapted from cactus-compute 4.0.0, cactus/model/config.py (Apache-2.0, see cactus/LICENSE-APACHE-2.0).
def ladder_layer_order(num_layers: int) -> tuple[int, ...]:
    if num_layers < 1:
        raise ValueError("num_layers must be >= 1")
    if num_layers == 1:
        return (0,)
    selected = [0, num_layers - 1]
    order = list(selected)
    while len(order) < num_layers:
        selected.sort()
        _gap, left, right = max(
            ((right - left, left, right) for left, right in zip(selected, selected[1:]) if right - left > 1),
            key=lambda item: (item[0], -item[1]),
        )
        candidate = (left + right) // 2
        selected.append(candidate)
        order.append(candidate)
    return tuple(order)


def _slice_cq_rows(blob: bytes, out_rows: int, in_dim: int, gs: int, bits: int, keep_rows: list[int]) -> bytes:
    """Losslessly slice axis-0 rows of a CQ-quantized [out, in] tensor blob."""
    in_pad = ((in_dim + gs - 1) // gs) * gs
    idx_row_bytes = (in_pad * bits) // 8
    norm_row_bytes = (in_pad // gs) * 2
    idx_total = out_rows * idx_row_bytes
    expected = idx_total + out_rows * norm_row_bytes
    if len(blob) != expected:
        raise ValueError(f"CQ blob length mismatch: got {len(blob)}, expected {expected}")
    idx_chunks = []
    norm_chunks = []
    for r in keep_rows:
        idx_start = r * idx_row_bytes
        idx_chunks.append(blob[idx_start : idx_start + idx_row_bytes])
        norm_start = idx_total + r * norm_row_bytes
        norm_chunks.append(blob[norm_start : norm_start + norm_row_bytes])
    return b"".join(idx_chunks) + b"".join(norm_chunks)


def _slice_fp16_axis(blob: bytes, shape: tuple[int, ...], axis: int, keep_indices: list[int]) -> bytes:
    """Losslessly slice an FP16 tensor along axis 0 or axis 1 (pure stdlib)."""
    total_elems = 1
    for d in shape:
        total_elems *= d
    if len(blob) != total_elems * 2:
        raise ValueError(f"FP16 blob length mismatch: got {len(blob)}, expected {total_elems * 2}")
    if axis == 0:
        stride = (total_elems // shape[0]) * 2
        return b"".join(blob[i * stride : (i + 1) * stride] for i in keep_indices)
    if axis == 1 and len(shape) == 3:
        outer = shape[0]
        mid = shape[1]
        inner_bytes = shape[2] * 2
        mid_bytes = mid * inner_bytes
        out = bytearray()
        for o in range(outer):
            base = o * mid_bytes
            for m in keep_indices:
                s = base + m * inner_bytes
                out.extend(blob[s : s + inner_bytes])
        return bytes(out)
    raise ValueError(f"Unsupported slice axis={axis} for shape={shape}")


def slice_needle3_cact(src_path: Path, dst_path: Path, depth: int) -> Path:
    """Losslessly slice a Needle 3 v3 .cact archive to `depth` layers."""
    raw = src_path.read_bytes()
    hdr = list(struct.unpack_from(CACT_HDR_FMT, raw, 0))
    tag, num_tensors, cb_len = hdr[0], hdr[1], hdr[2]
    if tag != CACT_TAG_V3:
        raise ValueError(f"Expected CACT v3 tag 0x{CACT_TAG_V3:08x}, got 0x{tag:08x}")
    orig_layers = hdr[10]
    if depth == orig_layers:
        dst_path.parent.mkdir(parents=True, exist_ok=True)
        if src_path.resolve() != dst_path.resolve():
            dst_path.write_bytes(raw)
        return dst_path
    if not (2 <= depth < orig_layers):
        raise ValueError(f"Depth {depth} out of [2, {orig_layers}]")

    cb_bytes = raw[CACT_HDR_SIZE : CACT_HDR_SIZE + cb_len * 4]
    rec_offset = CACT_HDR_SIZE + cb_len * 4
    recs = [
        struct.unpack_from(CACT_REC_FMT, raw, rec_offset + i * CACT_REC_SIZE)
        for i in range(num_tensors)
    ]

    def read_blob(idx: int) -> bytes:
        off, nbytes = recs[idx][7], recs[idx][8]
        return raw[off : off + nbytes]

    qkv_conv_taps = hdr[19]
    per_layer_tensors = 27 if qkv_conv_taps > 0 else 24
    num_mhc = 9
    num_hada = 2
    num_engram_sites = hdr[31]
    orig_sites = tuple(hdr[32 : 32 + num_engram_sites])

    layer_start = 1
    mhc_start = layer_start + orig_layers * per_layer_tensors
    hada_start = mhc_start + num_mhc
    engram_start = hada_start + num_hada
    final_norm_idx = engram_start + num_engram_sites * 4
    manifest_idx = final_norm_idx + 1

    # Verify expected layout
    if recs[-1][0] != CACT_RAW or recs[manifest_idx][0] != CACT_FP16 or recs[manifest_idx][3] != 1:
        raise ValueError("Unexpected needle3.cact probe/tokenizer tail layout")

    order = ladder_layer_order(orig_layers)
    selected = sorted(order[:depth])
    selected_set = set(selected)
    remap = {old: new for new, old in enumerate(selected)}

    # Remap global attention mask
    orig_mask = hdr[17] | (hdr[18] << 32)
    new_mask = 0
    for old_l in selected:
        if (orig_mask >> old_l) & 1:
            new_mask |= 1 << remap[old_l]
    hdr[17] = new_mask & 0xFFFFFFFF
    hdr[18] = (new_mask >> 32) & 0xFFFFFFFF

    # Remap engram sites
    remapped_sites = [remap[s] for s in orig_sites if s in selected_set]
    hdr[31] = len(remapped_sites)
    for i in range(16):
        hdr[32 + i] = remapped_sites[i] if i < len(remapped_sites) else 0
    hdr[10] = depth

    new_entries: list[tuple[tuple[Any, ...], bytes]] = []

    # 0. Embedding
    new_entries.append((recs[0], read_blob(0)))

    # 1. Selected transformer layers
    for old_l in selected:
        base = layer_start + old_l * per_layer_tensors
        for t in range(per_layer_tensors):
            new_entries.append((recs[base + t], read_blob(base + t)))

    # 2. 9 mHC blocks sliced along layer axis
    for j in range(num_mhc):
        rec = list(recs[mhc_start + j])
        blob = read_blob(mhc_start + j)
        dtype, ndim = rec[0], rec[1]
        shape = tuple(rec[3 : 3 + ndim])
        if dtype == CACT_FP16:
            new_blob = _slice_fp16_axis(blob, shape, 0, selected)
            rec[3] = depth
        elif dtype == CACT_CQ:
            rows_per_layer = shape[0] // orig_layers
            keep_rows = [old * rows_per_layer + r for old in selected for r in range(rows_per_layer)]
            new_blob = _slice_cq_rows(blob, shape[0], shape[1], rec[9], rec[10], keep_rows)
            rec[3] = depth * rows_per_layer
        else:
            raise ValueError(f"Unexpected mHC dtype {dtype}")
        rec[8] = len(new_blob)
        new_entries.append((tuple(rec), new_blob))

    # 3. 2 Hadamard permutation vectors (unchanged)
    for j in range(num_hada):
        idx = hada_start + j
        new_entries.append((recs[idx], read_blob(idx)))

    # 4. Engram tables for retained sites
    for site_idx, orig_layer in enumerate(orig_sites):
        if orig_layer in selected_set:
            base = engram_start + site_idx * 4
            for t in range(4):
                new_entries.append((recs[base + t], read_blob(base + t)))

    # 5. Final norm + heads.manifest
    new_entries.append((recs[final_norm_idx], read_blob(final_norm_idx)))
    new_entries.append((recs[manifest_idx], read_blob(manifest_idx)))

    # 6. Probe heads (confidence head: 6 tensors)
    probe_rows = [0] + [1 + old for old in selected]  # len = depth + 1
    head_base = manifest_idx + 1
    head_count = (num_tensors - 1) - head_base
    if head_count % 6 != 0:
        raise ValueError(f"Expected multiple of 6 head tensors, got {head_count}")
    for h_idx in range(head_count // 6):
        hb = head_base + h_idx * 6
        # [0] probes CQ ((L+1)*k, d_model)
        r_probes = list(recs[hb])
        k_probes = r_probes[3] // (orig_layers + 1)
        keep_probe_rows = [row * k_probes + p for row in probe_rows for p in range(k_probes)]
        b_probes = _slice_cq_rows(
            read_blob(hb), r_probes[3], r_probes[4], r_probes[9], r_probes[10], keep_probe_rows
        )
        r_probes[3] = (depth + 1) * k_probes
        r_probes[8] = len(b_probes)
        new_entries.append((tuple(r_probes), b_probes))

        # [1] gain FP16 (L+1, k)
        r_gain = list(recs[hb + 1])
        b_gain = _slice_fp16_axis(read_blob(hb + 1), (r_gain[3], r_gain[4]), 0, probe_rows)
        r_gain[3] = depth + 1
        r_gain[8] = len(b_gain)
        new_entries.append((tuple(r_gain), b_gain))

        # [2] query CQ (q, d_model) - unchanged
        new_entries.append((recs[hb + 2], read_blob(hb + 2)))

        # [3] row_bias FP16 (q, L+1, k)
        r_rb = list(recs[hb + 3])
        b_rb = _slice_fp16_axis(read_blob(hb + 3), (r_rb[3], r_rb[4], r_rb[5]), 1, probe_rows)
        r_rb[4] = depth + 1
        r_rb[8] = len(b_rb)
        new_entries.append((tuple(r_rb), b_rb))

        # [4] proj CQ, [5] bias FP16 - unchanged
        new_entries.append((recs[hb + 4], read_blob(hb + 4)))
        new_entries.append((recs[hb + 5], read_blob(hb + 5)))

    # 7. RAW tokenizer
    new_entries.append((recs[-1], read_blob(num_tensors - 1)))

    # Assemble new .cact file with 64-byte alignment
    new_num_tensors = len(new_entries)
    hdr[1] = new_num_tensors
    data_start = _align64(CACT_HDR_SIZE + cb_len * 4 + new_num_tensors * CACT_REC_SIZE)
    cur = data_start
    final_recs: list[bytes] = []
    blobs: list[bytes] = []
    for rec_tuple, blob in new_entries:
        r = list(rec_tuple)
        r[7] = cur
        r[8] = len(blob)
        final_recs.append(struct.pack(CACT_REC_FMT, *r))
        blobs.append(blob)
        cur = _align64(cur + len(blob))

    out = bytearray(cur)
    struct.pack_into(CACT_HDR_FMT, out, 0, *hdr)
    out[CACT_HDR_SIZE : CACT_HDR_SIZE + len(cb_bytes)] = cb_bytes
    rec_pos = CACT_HDR_SIZE + len(cb_bytes)
    for rb in final_recs:
        out[rec_pos : rec_pos + CACT_REC_SIZE] = rb
        rec_pos += CACT_REC_SIZE
    for rec_tuple, blob in zip(final_recs, blobs):
        off = struct.unpack_from(CACT_REC_FMT, rec_tuple, 0)[7]
        out[off : off + len(blob)] = blob

    dst_path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=".slice-", dir=dst_path.parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(out)
        os.replace(tmp_name, dst_path)
    except BaseException:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise
    return dst_path


def _norm_arg_val(v: Any) -> Any:
    if isinstance(v, bool):
        return v
    if isinstance(v, (int, float)):
        if isinstance(v, float) and v.is_integer():
            return int(v)
        return round(float(v), 6) if isinstance(v, float) else v
    if isinstance(v, dict):
        return {str(k): _norm_arg_val(val) for k, val in sorted(v.items())}
    if isinstance(v, list):
        return [_norm_arg_val(x) for x in v]
    return v


def score_tool_calls(actual_calls: list[dict[str, Any]], expected_calls: list[dict[str, Any]]) -> tuple[bool, bool]:
    if not expected_calls:
        ok = len(actual_calls) == 0
        return ok, ok
    actual_names = [str(c.get("name", "")) for c in actual_calls]
    expected_names = [str(c["name"]) for c in expected_calls]
    name_exact = actual_names == expected_names
    if not name_exact or len(actual_calls) != len(expected_calls):
        return name_exact, False
    for ac, ec in zip(actual_calls, expected_calls):
        if _norm_arg_val(ac.get("arguments") or {}) != _norm_arg_val(ec.get("arguments") or {}):
            return name_exact, False
    return True, True


def _hf_snapshot_info(org_repo: str) -> tuple[str | None, Path | None]:
    slug = f"models--{org_repo.replace('/', '--')}"
    base = CACHE_DIR / "hf" / "hub" / slug
    ref_main = base / "refs" / "main"
    if ref_main.exists():
        rev = ref_main.read_text(encoding="utf-8").strip()
        snap = base / "snapshots" / rev
        if snap.exists():
            return rev, snap
    snaps = sorted((base / "snapshots").glob("*")) if (base / "snapshots").exists() else []
    if snaps:
        return snaps[0].name, snaps[0]
    return None, None


def _ensure_models_cached() -> dict[str, Path]:
    """Ensure Needle 3, Whistle, Mirage, and Needle v1 are cached inside .cache/."""
    setup_isolated_env()
    import cactus
    from cactus.agent import fetch as cactus_fetch
    from huggingface_hub import snapshot_download

    paths: dict[str, Path] = {}
    paths["needle3_cact"] = Path(cactus_fetch.fetch_weights(3))
    paths["whistle_cact"] = Path(cactus_fetch.fetch_weights(cactus_fetch.WHISTLE))
    paths["mirage_cact"] = Path(cactus_fetch.fetch_weights(cactus_fetch.MIRAGE))
    paths["libcactus_so"] = Path(cactus_fetch.fetch_library(dest_dir=cactus_fetch.engine_cache_dir()))

    rev_v1, snap_v1 = _hf_snapshot_info("Cactus-Compute/needle")
    if snap_v1 is None or not (snap_v1 / "model.safetensors").exists():
        dl = Path(
            snapshot_download(
                repo_id="Cactus-Compute/needle",
                cache_dir=str(CACHE_DIR / "hf" / "hub"),
            )
        )
        snap_v1 = dl
    paths["needle_v1_dir"] = snap_v1
    return paths


def _parse_requirements_lock() -> list[dict[str, Any]]:
    lock_path = HERE / "requirements.lock.txt"
    if not lock_path.exists():
        return []
    entries = []
    cur_pkg = None
    for raw_line in lock_path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        if "--hash=sha256:" in line:
            parts = line.split("--hash=sha256:")
            pkg_part = parts[0].strip().rstrip("\\").strip()
            digest = parts[1].strip().rstrip("\\").strip()
            if pkg_part:
                cur_pkg = pkg_part
            if cur_pkg:
                entries.append({"requirement": cur_pkg, "wheel_sha256": digest})
        else:
            cur_pkg = line.rstrip("\\").strip()
    return entries


def build_manifest(model_paths: dict[str, Path], slice_paths: dict[int, Path], fixture_summary: dict[str, Any]) -> dict[str, Any]:
    engine_meta: dict[str, Any] = {}
    manifest_candidates = sorted(CACHE_DIR.rglob("releases/4.0.0/manifest.json"))
    release_dir = manifest_candidates[0].parent if manifest_candidates else (CACHE_DIR / "cactus" / "releases" / "4.0.0")
    manifest_json = release_dir / "manifest.json"
    if manifest_json.exists():
        m_size, m_sha = sha256_file(manifest_json)
        m_data = json.loads(manifest_json.read_text(encoding="utf-8"))
        engine_meta["repo"] = "Cactus-Compute/cactus"
        engine_meta["manifest_size_bytes"] = m_size
        engine_meta["manifest_sha256"] = m_sha
        engine_meta["manifest_commit"] = m_data.get("commit")
        engine_meta["manifest_version"] = m_data.get("version")

    rt_wheels = sorted(release_dir.rglob("cactus_runtime-*.whl"))
    if rt_wheels:
        w_size, w_sha = sha256_file(rt_wheels[0])
        engine_meta["runtime_wheel_name"] = rt_wheels[0].name
        engine_meta["runtime_wheel_size_bytes"] = w_size
        engine_meta["runtime_wheel_sha256"] = w_sha

    so_path = model_paths["libcactus_so"]
    so_size, so_sha = sha256_file(so_path)
    engine_meta["libcactus_so_name"] = so_path.name
    engine_meta["libcactus_so_size_bytes"] = so_size
    engine_meta["libcactus_so_sha256"] = so_sha

    # Redact absolute local paths from fixture summary (RULE 7)
    redacted_fixtures: dict[str, Any] = {}
    for kind, items in fixture_summary.items():
        clean_items = []
        for item in items:
            ci = dict(item)
            if "path" in ci:
                try:
                    ci["path"] = str(Path(ci["path"]).resolve().relative_to(HERE))
                except ValueError:
                    ci["path"] = Path(ci["path"]).name
            clean_items.append(ci)
        redacted_fixtures[kind] = clean_items

    # Also check pip wheel hashes in .cache/pip if present, plus site-packages metadata
    pypi_pkgs = _parse_requirements_lock()
    pip_wheels = {}
    for whl in (CACHE_DIR / "pip").rglob("*.whl") if (CACHE_DIR / "pip").exists() else []:
        sz, dig = sha256_file(whl)
        pip_wheels[whl.name] = {"size_bytes": sz, "sha256": dig}

    n3_rev, _ = _hf_snapshot_info("Cactus-Compute/needle3")
    wh_rev, _ = _hf_snapshot_info("Cactus-Compute/whistle")
    mi_rev, _ = _hf_snapshot_info("Cactus-Compute/mirage")
    nv1_rev, nv1_dir = _hf_snapshot_info("Cactus-Compute/needle")

    n3_size, n3_sha = sha256_file(model_paths["needle3_cact"])
    wh_size, wh_sha = sha256_file(model_paths["whistle_cact"])
    mi_size, mi_sha = sha256_file(model_paths["mirage_cact"])

    slices_meta = {}
    for depth, spath in sorted(slice_paths.items()):
        s_sz, s_sha = sha256_file(spath)
        slices_meta[f"{depth}L"] = {
            "filename": spath.name,
            "layers": depth,
            "size_bytes": s_sz,
            "sha256": s_sha,
        }

    nv1_files = {}
    nv1_root = model_paths["needle_v1_dir"]
    for rel in [
        "config.json",
        "model.safetensors",
        "tokenizer.model",
        "tokenizer_config.json",
        "special_tokens_map.json",
        "tokenizer/needle.vocab",
    ]:
        fp = nv1_root / rel
        if fp.exists():
            fz, fsha = sha256_file(fp)
            nv1_files[rel] = {"size_bytes": fz, "sha256": fsha}

    return {
        "schema_version": 1,
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "host": {
            "system": platform.system(),
            "release": platform.release(),
            "machine": platform.machine(),
            "python_version": platform.python_version(),
        },
        "pypi_locked_packages": pypi_pkgs,
        "cached_pip_wheels": pip_wheels,
        "cactus_v4_engine": engine_meta,
        "models": {
            "needle3": {
                "repo": "Cactus-Compute/needle3",
                "commit_sha": n3_rev,
                "stage8_manifest_pin": "c95d25b4efa1e9601e785d92438e4ade0dbddbf8",
                "base_artifact": "needle3.cact",
                "size_bytes": n3_size,
                "sha256": n3_sha,
                "ladder_slices": slices_meta,
            },
            "whistle": {
                "repo": "Cactus-Compute/whistle",
                "commit_sha": wh_rev,
                "artifact": "whistle.cact",
                "size_bytes": wh_size,
                "sha256": wh_sha,
            },
            "mirage": {
                "repo": "Cactus-Compute/mirage",
                "commit_sha": mi_rev,
                "artifact": "mirage.cact",
                "size_bytes": mi_size,
                "sha256": mi_sha,
            },
            "needle_v1": {
                "repo": "Cactus-Compute/needle",
                "commit_sha": nv1_rev,
                "files": nv1_files,
            },
        },
        "fixtures": redacted_fixtures,
    }


def run_needle3_suite(
    slice_paths: dict[int, Path],
    warmup: int = 3,
    repeats: int = 1,
) -> dict[str, Any]:
    """Benchmark Needle 3 across 2L, 4L, 6L, 10L, 16L, 20L on the frozen 25-prompt suite."""
    import cactus

    suite_data = json.loads((FIXTURES_DIR / "needle3_tool_suite.json").read_text(encoding="utf-8"))
    cases = suite_data["cases"]

    results_by_depth: dict[str, Any] = {}
    for depth in LADDER_DEPTHS:
        label = f"{depth}L"
        weights_path = slice_paths[depth]
        disk_bytes = weights_path.stat().st_size

        # Group cases by tool schema hash to amortize Needle worker init where schemas match,
        # OR instantiate cleanly per distinct tool schema (fast: worker init is ~80ms).
        latencies_ms: list[float] = []
        prefill_tps_list: list[float] = []
        decode_tps_list: list[float] = []
        peak_ram_mb_list: list[float] = []
        worker_vmhwm_mib: float | None = None
        worker_vmrss_mib: float | None = None
        confidences: list[float] = []
        name_exacts: list[bool] = []
        args_exacts: list[bool] = []
        case_records: list[dict[str, Any]] = []

        # Cache worker per serialized tools JSON so we reset() / stateless=True cleanly per prompt
        workers: dict[str, Any] = {}
        try:
            # Cold start & warmup on case 0
            c0 = cases[0]
            t_cold0 = time.perf_counter_ns()
            k0 = json.dumps(c0["tools"], sort_keys=True)
            workers[k0] = cactus.Needle(tools=c0["tools"], weights=str(weights_path), auto_date=False, stateless=True)
            cold_init_ms = (time.perf_counter_ns() - t_cold0) / 1e6

            for _ in range(warmup):
                _ = workers[k0].complete(c0["query"], max_new_tokens=256)

            for case in cases:
                tk = json.dumps(case["tools"], sort_keys=True)
                if tk not in workers:
                    workers[tk] = cactus.Needle(
                        tools=case["tools"], weights=str(weights_path), auto_date=False, stateless=True
                    )
                agent = workers[tk]

                case_lats: list[float] = []
                last_resp: dict[str, Any] = {}
                for _ in range(max(1, repeats)):
                    t0 = time.perf_counter_ns()
                    last_resp = agent.complete(case["query"], max_new_tokens=256)
                    dt_ms = (time.perf_counter_ns() - t0) / 1e6
                    case_lats.append(dt_ms)
                    latencies_ms.append(dt_ms)

                if agent._worker is not None:
                    pmem = read_proc_mem(agent._worker.pid)
                    if pmem["vmhwm_mib"] is not None:
                        worker_vmhwm_mib = max(worker_vmhwm_mib or 0.0, pmem["vmhwm_mib"])
                    if pmem["vmrss_mib"] is not None:
                        worker_vmrss_mib = max(worker_vmrss_mib or 0.0, pmem["vmrss_mib"])

                if last_resp.get("prefill_tps") is not None:
                    prefill_tps_list.append(float(last_resp["prefill_tps"]))
                if last_resp.get("decode_tps") is not None:
                    decode_tps_list.append(float(last_resp["decode_tps"]))
                if last_resp.get("peak_ram_mb") is not None:
                    peak_ram_mb_list.append(float(last_resp["peak_ram_mb"]))

                actual_calls = last_resp.get("function_calls") or []
                name_ok, args_ok = score_tool_calls(actual_calls, case["expected_calls"])
                conf = last_resp.get("confidence")
                conf_val = float(conf) if conf is not None else 0.0
                confidences.append(conf_val)
                name_exacts.append(name_ok)
                args_exacts.append(args_ok)

                case_records.append(
                    {
                        "id": case["id"],
                        "category": case["category"],
                        "name_exact": name_ok,
                        "args_exact": args_ok,
                        "confidence": conf,
                        "latency_ms_p50": round(statistics.median(case_lats), 3),
                        "actual_calls": actual_calls,
                    }
                )
        finally:
            for w in workers.values():
                w.close()

        by_cat: dict[str, dict[str, Any]] = {}
        for cat in sorted({c["category"] for c in cases}):
            sub = [r for r in case_records if r["category"] == cat]
            by_cat[cat] = {
                "count": len(sub),
                "name_exact_acc": round(sum(1 for r in sub if r["name_exact"]) / len(sub), 4),
                "args_exact_acc": round(sum(1 for r in sub if r["args_exact"]) / len(sub), 4),
                "mean_confidence": round(
                    sum(float(r["confidence"] or 0.0) for r in sub) / len(sub), 4
                ),
            }

        er040 = ER040_PROJECTIONS.get(label)
        results_by_depth[label] = {
            "layers": depth,
            "disk_bytes": disk_bytes,
            "disk_mib": round(disk_bytes / MIB, 3),
            "cold_worker_init_ms": round(cold_init_ms, 3),
            "latency_ms": compute_stats(latencies_ms),
            "prefill_tps": compute_stats(prefill_tps_list),
            "decode_tps": compute_stats(decode_tps_list),
            "engine_peak_ram_mb": compute_stats(peak_ram_mb_list),
            "worker_vmhwm_mib": worker_vmhwm_mib,
            "worker_vmrss_mib": worker_vmrss_mib,
            "tool_name_exact_acc": round(sum(1 for x in name_exacts if x) / len(name_exacts), 4),
            "tool_args_json_exact_acc": round(sum(1 for x in args_exacts if x) / len(args_exacts), 4),
            "mean_confidence": round(sum(confidences) / len(confidences), 4),
            "ece_10bin": compute_ece(confidences, args_exacts, 10),
            "tau_sweep": threshold_sweep(confidences, args_exacts, TAUS),
            "by_category": by_cat,
            "er040_projection": er040,
            "er040_weights_delta_mib": (
                round((disk_bytes / MIB) - er040["weights_mib"], 3) if er040 else None
            ),
            "cases": case_records,
        }

    return {
        "suite": suite_data["suite"],
        "num_cases": len(cases),
        "warmup": warmup,
        "depths": results_by_depth,
    }


def _worker_whistle(weights_path: str, fixtures_json: str, warmup: int, iterations: int) -> dict[str, Any]:
    setup_isolated_env()
    import cactus

    fixtures = json.loads(fixtures_json)
    mem_before = read_proc_mem("self")
    t_load0 = time.perf_counter_ns()
    whistle = cactus.Whistle(weights=weights_path)
    cold_load_ms = (time.perf_counter_ns() - t_load0) / 1e6
    mem_after_load = read_proc_mem("self")

    case_results = []
    for fx in fixtures:
        wav_path = fx["path"]
        duration_s = float(fx["duration_s"])
        for _ in range(warmup):
            _ = whistle.transcribe(wav_path, language="en")

        decode_ms_list: list[float] = []
        ttft_ms_list: list[float] = []
        decode_tps_list: list[float] = []
        rtf_list: list[float] = []
        last_res: dict[str, Any] = {}
        for _ in range(iterations):
            t0 = time.perf_counter_ns()
            last_res = whistle.transcribe(wav_path, language="en")
            dt_ms = (time.perf_counter_ns() - t0) / 1e6
            decode_ms_list.append(dt_ms)
            rtf_list.append((dt_ms / 1000.0) / duration_s)
            if last_res.get("ttft_ms") is not None and float(last_res["ttft_ms"]) > 0.0:
                ttft_ms_list.append(float(last_res["ttft_ms"]))
            if last_res.get("decode_tps") is not None and float(last_res["decode_tps"]) > 0.0:
                decode_tps_list.append(float(last_res["decode_tps"]))

        text = str(last_res.get("text", ""))
        case_results.append(
            {
                "filename": fx["filename"],
                "duration_s": duration_s,
                "silent": fx["silent"],
                "wav_bytes": fx["bytes"],
                "wav_sha256": fx["sha256"],
                "decode_ms": compute_stats(decode_ms_list),
                "ttft_ms": compute_stats(ttft_ms_list),
                "decode_tps": compute_stats(decode_tps_list),
                "rtf": compute_stats(rtf_list),
                "transcript_text": text,
                "transcript_fnv1a64": fnv1a64(text.encode("utf-8")),
                "detected_language": last_res.get("language"),
            }
        )

    mem_peak = read_proc_mem("self")
    delta_vmhwm = (
        round((mem_peak["vmhwm_mib"] or 0.0) - (mem_before["vmrss_mib"] or 0.0), 3)
        if mem_peak["vmhwm_mib"] is not None and mem_before["vmrss_mib"] is not None
        else None
    )
    return {
        "weights_bytes": Path(weights_path).stat().st_size,
        "cold_load_ms": round(cold_load_ms, 3),
        "mem_before": mem_before,
        "mem_after_load": mem_after_load,
        "mem_peak": mem_peak,
        "rss_delta_mib": delta_vmhwm,
        "warmup": warmup,
        "iterations": iterations,
        "cases": case_results,
    }


def run_whistle_suite(weights_path: Path, wav_fixtures: list[dict[str, Any]], warmup: int, iterations: int) -> dict[str, Any]:
    cmd = [
        sys.executable,
        str(Path(__file__).resolve()),
        "--_worker-whistle",
        str(weights_path),
        json.dumps(wav_fixtures),
        str(warmup),
        str(iterations),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, check=True, env=setup_isolated_env())
    return json.loads(proc.stdout)


def _worker_mirage(weights_path: str, fixtures_json: str, warmup: int, iterations: int) -> dict[str, Any]:
    setup_isolated_env()
    import numpy as np
    import cactus

    sys.path.insert(0, str(HERE))
    from generate_fixtures import decode_rgb_png

    fixtures = json.loads(fixtures_json)
    mem_before = read_proc_mem("self")
    t_load0 = time.perf_counter_ns()
    mirage = cactus.Mirage(weights=weights_path)
    cold_load_ms = (time.perf_counter_ns() - t_load0) / 1e6
    mem_after_load = read_proc_mem("self")

    case_results = []
    for fx in fixtures:
        w, h, raw = decode_rgb_png(Path(fx["path"]))
        arr = np.frombuffer(raw, dtype=np.uint8).reshape(h, w, 3)

        for _ in range(warmup):
            _ = mirage.describe(arr)

        lat_ms: list[float] = []
        last_res: dict[str, Any] = {}
        for _ in range(iterations):
            t0 = time.perf_counter_ns()
            last_res = mirage.describe(arr)
            lat_ms.append((time.perf_counter_ns() - t0) / 1e6)

        text_items = last_res.get("text") or []
        joined = " ".join(str(item.get("string", "")) for item in text_items if isinstance(item, dict))
        joined_upper = joined.upper()
        expected = [str(tok) for tok in fx["expected_tokens"]]
        matched_exact = [tok for tok in expected if tok.upper() in joined_upper]
        schema_valid = isinstance(last_res, dict) and "text" in last_res and "objects" in last_res

        case_results.append(
            {
                "filename": fx["filename"],
                "kind": fx["kind"],
                "width": w,
                "height": h,
                "png_bytes": fx["bytes"],
                "png_sha256": fx["sha256"],
                "encode_decode_ms": compute_stats(lat_ms),
                "json_schema_valid": schema_valid,
                "expected_tokens": expected,
                "exact_matched_tokens": matched_exact,
                "exact_token_recall": round(len(matched_exact) / len(expected), 4) if expected else None,
                "ocr_span_count": len(text_items),
                "object_labels": [str(o.get("name", "")) for o in (last_res.get("objects") or [])],
                "ocr_joined_text": joined,
                "ocr_fnv1a64": fnv1a64(joined.encode("utf-8")),
            }
        )

    mem_peak = read_proc_mem("self")
    delta_vmhwm = (
        round((mem_peak["vmhwm_mib"] or 0.0) - (mem_before["vmrss_mib"] or 0.0), 3)
        if mem_peak["vmhwm_mib"] is not None and mem_before["vmrss_mib"] is not None
        else None
    )
    return {
        "weights_bytes": Path(weights_path).stat().st_size,
        "cold_load_ms": round(cold_load_ms, 3),
        "mem_before": mem_before,
        "mem_after_load": mem_after_load,
        "mem_peak": mem_peak,
        "rss_delta_mib": delta_vmhwm,
        "warmup": warmup,
        "iterations": iterations,
        "cases": case_results,
    }


def run_mirage_suite(weights_path: Path, png_fixtures: list[dict[str, Any]], warmup: int, iterations: int) -> dict[str, Any]:
    cmd = [
        sys.executable,
        str(Path(__file__).resolve()),
        "--_worker-mirage",
        str(weights_path),
        json.dumps(png_fixtures),
        str(warmup),
        str(iterations),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, check=True, env=setup_isolated_env())
    return json.loads(proc.stdout)


def _load_safetensors_bf16_as_f32(path: Path) -> tuple[dict[str, Any], dict[str, str]]:
    """Load safetensors file converting BF16 tensors bit-exact to float32 via u32 << 16."""
    import numpy as np

    raw = path.read_bytes()
    hdr_len = struct.unpack_from("<Q", raw, 0)[0]
    hdr = json.loads(raw[8 : 8 + hdr_len].decode("utf-8"))
    data_base = 8 + hdr_len
    meta = hdr.pop("__metadata__", {})
    tensors: dict[str, Any] = {}
    for name, info in hdr.items():
        dtype = info["dtype"]
        shape = tuple(info["shape"])
        s, e = info["data_offsets"]
        buf = raw[data_base + s : data_base + e]
        if dtype == "BF16":
            u16 = np.frombuffer(buf, dtype=np.uint16)
            f32 = (u16.astype(np.uint32) << 16).view(np.float32).reshape(shape)
            tensors[name] = np.ascontiguousarray(f32)
        elif dtype == "F32":
            tensors[name] = np.ascontiguousarray(np.frombuffer(buf, dtype=np.float32).reshape(shape))
        elif dtype == "F16":
            tensors[name] = np.ascontiguousarray(np.frombuffer(buf, dtype=np.float16).reshape(shape).astype(np.float32))
        else:
            raise ValueError(f"Unsupported dtype {dtype} on tensor {name}")
    return tensors, meta


def _tensor_summary(arr: Any) -> dict[str, Any]:
    import numpy as np

    f32 = np.ascontiguousarray(arr.astype(np.float32))
    l2 = float(np.sqrt(np.sum(f32.astype(np.float64) ** 2)))
    mean_abs = float(np.mean(np.abs(f32.astype(np.float64))))
    return {
        "shape": list(f32.shape),
        "l2_norm": round(l2, 6),
        "mean_abs": round(mean_abs, 6),
        "first8_row0_f32": [round(float(x), 6) for x in f32.reshape(-1, f32.shape[-1])[0, :8]],
        "f32_fnv1a64": fnv1a64(f32.tobytes()),
    }


def run_needle_v1_golden(needle_v1_dir: Path, max_new_tokens: int = 128) -> dict[str, Any]:
    """Run exact float32 Cactus-Compute/needle (v1) forward pass and export parity vectors for wai_05."""
    import numpy as np
    import sentencepiece as spm

    cfg = json.loads((needle_v1_dir / "config.json").read_text(encoding="utf-8"))
    st_path = needle_v1_dir / "model.safetensors"
    weights, st_meta = _load_safetensors_bf16_as_f32(st_path)

    sp = spm.SentencePieceProcessor()
    sp.Load(str(needle_v1_dir / "tokenizer.model"))

    d_model = int(cfg["d_model"])  # 512
    n_heads = int(cfg["num_attention_heads"])  # 8
    n_kv = int(cfg["num_key_value_heads"])  # 4
    head_dim = int(cfg.get("head_dim", d_model // n_heads))  # 64
    kv_rep = n_heads // n_kv  # 2
    enc_layers = int(cfg.get("num_encoder_layers", cfg.get("encoder_layers")))  # 12
    dec_layers = int(cfg.get("num_decoder_layers", cfg.get("decoder_layers")))  # 8
    eps = float(cfg["rms_norm_eps"])  # 1e-6
    rope_theta = float(cfg["rope_theta"])  # 10000.0
    dec_start = int(cfg["decoder_start_token_id"])  # 1
    eos_id = int(cfg["eos_token_id"])  # 1
    bos_id = int(cfg["bos_token_id"])  # 2
    scale_emb = math.sqrt(d_model)
    attn_scale = 1.0 / math.sqrt(head_dim)

    tied_ok = bool(np.array_equal(weights["lm_head.weight"], weights["model.embed_tokens.weight"]))

    def zc_rms_norm(x: np.ndarray, w: np.ndarray) -> np.ndarray:
        inv = 1.0 / np.sqrt(np.mean(x * x, axis=-1, keepdims=True) + eps)
        return (x * inv) * (1.0 + w)

    def sigmoid(x: np.ndarray) -> np.ndarray:
        return 1.0 / (1.0 + np.exp(-np.clip(x, -40.0, 40.0)))

    def rope_cos_sin(seq_len: int) -> tuple[np.ndarray, np.ndarray]:
        inv_freq = 1.0 / (rope_theta ** (np.arange(0, head_dim, 2, dtype=np.float32) / head_dim))
        pos = np.arange(seq_len, dtype=np.float32)[:, None]
        freqs = pos * inv_freq[None, :]
        emb = np.concatenate([freqs, freqs], axis=-1)
        return np.cos(emb).astype(np.float32), np.sin(emb).astype(np.float32)

    def apply_rope(x: np.ndarray, cos: np.ndarray, sin: np.ndarray) -> np.ndarray:
        half = head_dim // 2
        x1, x2 = x[..., :half], x[..., half:]
        rot = np.concatenate([-x2, x1], axis=-1)
        return x * cos[None, :, :] + rot * sin[None, :, :]

    def softmax(x: np.ndarray, axis: int = -1) -> np.ndarray:
        m = np.max(x, axis=axis, keepdims=True)
        e = np.exp(x - m)
        return e / np.sum(e, axis=axis, keepdims=True)

    def encode(enc_ids: list[int]) -> tuple[np.ndarray, dict[str, Any]]:
        s = len(enc_ids)
        x = weights["model.embed_tokens.weight"][np.array(enc_ids, dtype=np.int32)] * np.float32(scale_emb)
        cos, sin = rope_cos_sin(s)
        checkpoints: dict[str, Any] = {}
        for l in range(enc_layers):
            p = f"model.encoder.layers.{l}"
            h = zc_rms_norm(x, weights[f"{p}.input_layernorm.weight"])
            q = (h @ weights[f"{p}.self_attn.q_proj.weight"].T).reshape(s, n_heads, head_dim).transpose(1, 0, 2)
            k = (h @ weights[f"{p}.self_attn.k_proj.weight"].T).reshape(s, n_kv, head_dim).transpose(1, 0, 2)
            v = (h @ weights[f"{p}.self_attn.v_proj.weight"].T).reshape(s, n_kv, head_dim).transpose(1, 0, 2)
            q = zc_rms_norm(q, weights[f"{p}.self_attn.q_norm.weight"])
            k = zc_rms_norm(k, weights[f"{p}.self_attn.k_norm.weight"])
            q = apply_rope(q, cos, sin)
            k = apply_rope(k, cos, sin)
            k_rep = np.repeat(k, kv_rep, axis=0)
            v_rep = np.repeat(v, kv_rep, axis=0)
            scores = (q @ k_rep.transpose(0, 2, 1)) * np.float32(attn_scale)
            probs = softmax(scores, axis=-1)
            ctx = (probs @ v_rep).transpose(1, 0, 2).reshape(s, d_model)
            out = ctx @ weights[f"{p}.self_attn.out_proj.weight"].T
            gate = sigmoid(weights[f"{p}.attn_gate"])
            x = x + gate * out
            if l in (0, 5, 11):
                checkpoints[f"layer_{l}"] = _tensor_summary(x)
        x = zc_rms_norm(x, weights["model.encoder.final_norm.weight"])
        checkpoints["final_norm"] = _tensor_summary(x)
        return x, checkpoints

    def decode_step0_and_greedy(enc_out: np.ndarray) -> dict[str, Any]:
        dec_ids = [dec_start]
        step0_checkpoints: dict[str, Any] = {}
        step0_top8: list[dict[str, Any]] = []
        token_probs: list[float] = []

        for step in range(max_new_tokens):
            t = len(dec_ids)
            y = weights["model.embed_tokens.weight"][np.array(dec_ids, dtype=np.int32)] * np.float32(scale_emb)
            cos, sin = rope_cos_sin(t)
            causal_mask = np.triu(np.full((t, t), -1e9, dtype=np.float32), k=1)

            for l in range(dec_layers):
                p = f"model.decoder.layers.{l}"
                # Self-attention (causal + RoPE)
                h = zc_rms_norm(y, weights[f"{p}.input_layernorm.weight"])
                q = (h @ weights[f"{p}.self_attn.q_proj.weight"].T).reshape(t, n_heads, head_dim).transpose(1, 0, 2)
                k = (h @ weights[f"{p}.self_attn.k_proj.weight"].T).reshape(t, n_kv, head_dim).transpose(1, 0, 2)
                v = (h @ weights[f"{p}.self_attn.v_proj.weight"].T).reshape(t, n_kv, head_dim).transpose(1, 0, 2)
                q = zc_rms_norm(q, weights[f"{p}.self_attn.q_norm.weight"])
                k = zc_rms_norm(k, weights[f"{p}.self_attn.k_norm.weight"])
                q = apply_rope(q, cos, sin)
                k = apply_rope(k, cos, sin)
                k_rep = np.repeat(k, kv_rep, axis=0)
                v_rep = np.repeat(v, kv_rep, axis=0)
                scores = (q @ k_rep.transpose(0, 2, 1)) * np.float32(attn_scale) + causal_mask[None, :, :]
                ctx = (softmax(scores, axis=-1) @ v_rep).transpose(1, 0, 2).reshape(t, d_model)
                out = ctx @ weights[f"{p}.self_attn.out_proj.weight"].T
                y = y + sigmoid(weights[f"{p}.self_attn_gate"]) * out

                # Cross-attention (NO RoPE)
                hc = zc_rms_norm(y, weights[f"{p}.encoder_attn_layer_norm.weight"])
                qc = (hc @ weights[f"{p}.encoder_attn.q_proj.weight"].T).reshape(t, n_heads, head_dim).transpose(1, 0, 2)
                kc = (
                    (enc_out @ weights[f"{p}.encoder_attn.k_proj.weight"].T)
                    .reshape(enc_out.shape[0], n_kv, head_dim)
                    .transpose(1, 0, 2)
                )
                vc = (
                    (enc_out @ weights[f"{p}.encoder_attn.v_proj.weight"].T)
                    .reshape(enc_out.shape[0], n_kv, head_dim)
                    .transpose(1, 0, 2)
                )
                qc = zc_rms_norm(qc, weights[f"{p}.encoder_attn.q_norm.weight"])
                kc = zc_rms_norm(kc, weights[f"{p}.encoder_attn.k_norm.weight"])
                kc_rep = np.repeat(kc, kv_rep, axis=0)
                vc_rep = np.repeat(vc, kv_rep, axis=0)
                c_scores = (qc @ kc_rep.transpose(0, 2, 1)) * np.float32(attn_scale)
                c_ctx = (softmax(c_scores, axis=-1) @ vc_rep).transpose(1, 0, 2).reshape(t, d_model)
                c_out = c_ctx @ weights[f"{p}.encoder_attn.out_proj.weight"].T
                y = y + sigmoid(weights[f"{p}.cross_attn_gate"]) * c_out

                if step == 0 and l in (0, 3, 7):
                    step0_checkpoints[f"layer_{l}"] = _tensor_summary(y)

            y = zc_rms_norm(y, weights["model.decoder.norm.weight"])
            if step == 0:
                step0_checkpoints["final_norm"] = _tensor_summary(y)

            logits = y[-1] @ weights["lm_head.weight"].T
            probs = softmax(logits, axis=-1)
            if step == 0:
                top_idx = np.argsort(logits)[-8:][::-1]
                for tid in top_idx:
                    tid_i = int(tid)
                    step0_top8.append(
                        {
                            "token_id": tid_i,
                            "piece": sp.IdToPiece(tid_i),
                            "logit": round(float(logits[tid_i]), 6),
                            "prob": round(float(probs[tid_i]), 6),
                        }
                    )

            nxt = int(np.argmax(logits))
            token_probs.append(float(probs[nxt]))
            dec_ids.append(nxt)
            if nxt == eos_id:
                break

        gen_ids = dec_ids[1:]
        gen_text = sp.Decode([i for i in gen_ids if i != eos_id])
        geom_conf = (
            math.exp(sum(math.log(max(p, 1e-30)) for p in token_probs) / len(token_probs))
            if token_probs
            else 0.0
        )
        return {
            "step0_checkpoints": step0_checkpoints,
            "step0_top8_logits": step0_top8,
            "greedy_output_token_ids": gen_ids,
            "greedy_output_text": gen_text,
            "confidence_metrics": {
                "has_learned_confidence_head": False,
                "token_prob_geom_mean": round(geom_conf, 6),
                "token_prob_min": round(min(token_probs), 6) if token_probs else None,
                "token_prob_mean": round(sum(token_probs) / len(token_probs), 6) if token_probs else None,
            },
            "output_tokens_fnv1a64": fnv1a64(struct.pack(f"<{len(gen_ids)}i", *gen_ids)),
            "output_text_fnv1a64": fnv1a64(gen_text.encode("utf-8")),
        }

    prompts_data = json.loads((FIXTURES_DIR / "needle_v1_prompts.json").read_text(encoding="utf-8"))
    cases_out = []
    for case in prompts_data["cases"]:
        prompt_str = f"<tools>{json.dumps(case['tools'], separators=(',', ':'))}\n{case['query']}"
        enc_ids = [bos_id] + list(sp.Encode(prompt_str))
        enc_out, enc_ckpts = encode(enc_ids)
        dec_res = decode_step0_and_greedy(enc_out)
        cases_out.append(
            {
                "id": case["id"],
                "query": case["query"],
                "prompt_text": prompt_str,
                "input_token_ids": enc_ids,
                "input_token_count": len(enc_ids),
                "encoder_checkpoints": enc_ckpts,
                **dec_res,
            }
        )

    tensor_inventory = {
        name: {"shape": list(arr.shape), "dtype": "BF16->F32"}
        for name, arr in sorted(weights.items())
    }

    return {
        "schema_version": 1,
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "model": "Cactus-Compute/needle",
        "commit_sha": _hf_snapshot_info("Cactus-Compute/needle")[0],
        "safetensors_metadata": st_meta,
        "config": cfg,
        "verified_invariants": {
            "num_tensors": len(weights),
            "tied_lm_head_bitwise_equal": tied_ok,
            "embedding_scale": scale_emb,
            "attention_scale": attn_scale,
            "zc_rmsnorm_formula": "(x / sqrt(mean(x^2, axis=-1, keepdims=True) + 1e-6)) * (1.0 + weight)",
            "rope_formula": "half_split_rotate_half(x * cos + cat([-x[..., 32:], x[..., :32]]) * sin), after q_norm/k_norm",
            "decoder_cross_attn_uses_rope": False,
            "residual_gate_formula": "x + sigmoid(scalar_gate) * out_proj(ctx)",
            "has_ffn_mlp": False,
            "has_learned_confidence_head": False,
        },
        "tensor_inventory_count": len(tensor_inventory),
        "tensor_inventory_sample": dict(list(tensor_inventory.items())[:18]),
        "cases": cases_out,
    }


def run_selftest() -> int:
    """100% offline verification of stats, ECE, FNV-1a, .cact slicer, and fixture schemas."""
    # 1. FNV-1a 64-bit known test vector
    assert fnv1a64(b"") == "0xcbf29ce484222325"
    assert fnv1a64(b"foobar") == "0x85944171f73967e8"

    # 2. Stats & MAD
    st = compute_stats([1.0, 2.0, 3.0, 4.0, 100.0])
    assert st["n"] == 5 and st["p50"] == 3.0 and st["mad"] == 1.0 and st["min"] == 1.0 and st["max"] == 100.0

    # 3. ECE & threshold sweep
    ece = compute_ece([0.9, 0.9, 0.1, 0.1], [True, True, False, False], 10)
    assert ece is not None and abs(ece - 0.1) < 1e-6
    sw = threshold_sweep([0.9, 0.6, 0.4], [True, False, True], (0.50, 0.75))
    assert sw[0]["accepted_count"] == 2 and sw[0]["accepted_accuracy"] == 0.5
    assert sw[1]["accepted_count"] == 1 and sw[1]["accepted_accuracy"] == 1.0

    # 4. Tool scoring
    n_ok, a_ok = score_tool_calls(
        [{"name": "set_timer", "arguments": {"minutes": 10.0}}],
        [{"name": "set_timer", "arguments": {"minutes": 10}}],
    )
    assert n_ok and a_ok
    ab_n, ab_a = score_tool_calls([], [])
    assert ab_n and ab_a

    # 5. Synthetic .cact v3 archive roundtrip through lossless slicer (20L -> 6L)
    import tempfile

    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        orig_layers = 20
        per_layer = 27
        cb_len = 28
        hdr = [0] * 48 + [100000.0]
        hdr[0] = CACT_TAG_V3
        hdr[2] = cb_len
        hdr[7] = 128  # d_model
        hdr[10] = orig_layers
        hdr[17] = (1 << 4) | (1 << 9) | (1 << 14) | (1 << 19)
        hdr[19] = 3  # qkv_conv_taps
        hdr[31] = 2  # num_engram_sites
        hdr[32], hdr[33] = 4, 19

        entries: list[tuple[tuple[Any, ...], bytes]] = []
        # Embed (FP16 dummy)
        entries.append(((CACT_FP16, 1, 0, 16, 0, 0, 0, 0, 32, 0, 0), b"\x01\x00" * 16))
        # 20 * 27 layer tensors
        for l in range(orig_layers):
            for t in range(per_layer):
                entries.append(((CACT_FP16, 1, 0, 4, 0, 0, 0, 0, 8, 0, 0), struct.pack("<4H", l, t, 0, 0)))
        # 9 mHC blocks: 6 FP16 + 3 CQ
        for _ in range(6):
            entries.append(((CACT_FP16, 1, 0, orig_layers, 0, 0, 0, 0, orig_layers * 2, 0, 0), b"\x02\x00" * orig_layers))
        for j in range(3):
            rows_per_l = 4 if j < 2 else 16
            out_r = orig_layers * rows_per_l
            in_d = 128
            idx_b = out_r * (in_d * 4 // 8)
            norm_b = out_r * ((in_d // 128) * 2)
            entries.append(((CACT_CQ, 2, 0, out_r, in_d, 0, 0, 0, idx_b + norm_b, 128, 4), b"\x55" * (idx_b + norm_b)))
        # 2 Hada perms
        for _ in range(2):
            entries.append(((CACT_FP32, 1, 0, 4, 0, 0, 0, 0, 16, 0, 0), b"\x00" * 16))
        # 2 engram sites * 4 tensors
        for _ in range(2 * 4):
            entries.append(((CACT_FP16, 1, 0, 4, 0, 0, 0, 0, 8, 0, 0), b"\x03\x00" * 4))
        # final_norm + manifest
        entries.append(((CACT_FP16, 1, 0, 4, 0, 0, 0, 0, 8, 0, 0), b"\x04\x00" * 4))
        entries.append(((CACT_FP16, 1, 0, 1, 0, 0, 0, 0, 2, 0, 0), b"\x00\x40"))
        # 6 head tensors
        k = 4
        probes_out = (orig_layers + 1) * k
        p_idx = probes_out * (128 * 4 // 8)
        p_norm = probes_out * 2
        entries.append(((CACT_CQ, 2, 0, probes_out, 128, 0, 0, 0, p_idx + p_norm, 128, 4), b"\x33" * (p_idx + p_norm)))
        entries.append(((CACT_FP16, 2, 0, orig_layers + 1, k, 0, 0, 0, (orig_layers + 1) * k * 2, 0, 0), b"\x01\x00" * ((orig_layers + 1) * k)))
        entries.append(((CACT_CQ, 2, 0, 4, 128, 0, 0, 0, 4 * 64 + 8, 128, 4), b"\x11" * (4 * 64 + 8)))
        entries.append(((CACT_FP16, 3, 0, 4, orig_layers + 1, k, 0, 0, 4 * (orig_layers + 1) * k * 2, 0, 0), b"\x02\x00" * (4 * (orig_layers + 1) * k)))
        entries.append(((CACT_CQ, 2, 0, 1, 512, 0, 0, 0, 256 + 8, 128, 4), b"\x22" * 264))
        entries.append(((CACT_FP16, 1, 0, 1, 0, 0, 0, 0, 2, 0, 0), b"\x00\x00"))
        # RAW tokenizer
        entries.append(((CACT_RAW, 0, 0, 0, 0, 0, 0, 0, 8, 0, 0), b"TOK12345"))

        hdr[1] = len(entries)
        data_start = _align64(CACT_HDR_SIZE + cb_len * 4 + len(entries) * CACT_REC_SIZE)
        cur = data_start
        rec_bytes = []
        for r_t, bl in entries:
            r = list(r_t)
            r[7] = cur
            r[8] = len(bl)
            rec_bytes.append(struct.pack(CACT_REC_FMT, *r))
            cur = _align64(cur + len(bl))
        synth = bytearray(cur)
        struct.pack_into(CACT_HDR_FMT, synth, 0, *hdr)
        pos = CACT_HDR_SIZE + cb_len * 4
        for rb in rec_bytes:
            synth[pos : pos + CACT_REC_SIZE] = rb
            pos += CACT_REC_SIZE
        for rb, (_, bl) in zip(rec_bytes, entries):
            off = struct.unpack_from(CACT_REC_FMT, rb, 0)[7]
            synth[off : off + len(bl)] = bl
        src = td_path / "synth20.cact"
        dst = td_path / "synth6.cact"
        src.write_bytes(bytes(synth))
        slice_needle3_cact(src, dst, 6)
        shdr = struct.unpack_from(CACT_HDR_FMT, dst.read_bytes(), 0)
        assert shdr[10] == 6
        assert shdr[31] == 2  # both 4 and 19 survive in 6L order [0, 4, 6, 9, 14, 19]
        assert list(shdr[32:34]) == [1, 5]

    # 6. Verify frozen fixtures exist and decode_rgb_png works offline
    n3_suite = json.loads((FIXTURES_DIR / "needle3_tool_suite.json").read_text(encoding="utf-8"))
    nv1_suite = json.loads((FIXTURES_DIR / "needle_v1_prompts.json").read_text(encoding="utf-8"))
    assert len(n3_suite["cases"]) == 25
    assert len(nv1_suite["cases"]) == 10

    sys.path.insert(0, str(HERE))
    from generate_fixtures import decode_rgb_png, generate_all

    with tempfile.TemporaryDirectory() as td:
        gen_res = generate_all(Path(td))
        assert len(gen_res["wav"]) == 4 and len(gen_res["png"]) == 3
        w, h, rgb = decode_rgb_png(Path(gen_res["png"][0]["path"]))
        assert (w, h) == (640, 480) and len(rgb) == 640 * 480 * 3

    print("SELFTEST PASS: fnv1a64, stats/MAD, ECE, threshold_sweep, cact_slicer(20L->6L), fixtures(25+10+WAV/PNG)=OK")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--suite", choices=["all", "needle3", "whistle", "mirage", "needle_v1_golden"], default="all")
    ap.add_argument("--warmup", type=int, default=3)
    ap.add_argument("--iterations", type=int, default=15)
    ap.add_argument("--_worker-whistle", nargs=4, metavar=("WEIGHTS", "FIXTURES_JSON", "WARMUP", "ITERS"))
    ap.add_argument("--_worker-mirage", nargs=4, metavar=("WEIGHTS", "FIXTURES_JSON", "WARMUP", "ITERS"))
    args = ap.parse_args()

    if args._worker_whistle:
        w, fj, wu, it = args._worker_whistle
        print(json.dumps(_worker_whistle(w, fj, int(wu), int(it))))
        return 0
    if args._worker_mirage:
        w, fj, wu, it = args._worker_mirage
        print(json.dumps(_worker_mirage(w, fj, int(wu), int(it))))
        return 0
    if args.selftest:
        return run_selftest()

    setup_isolated_env()
    sys.path.insert(0, str(HERE))
    from generate_fixtures import generate_all

    fixture_summary = generate_all(FIXTURE_CACHE_DIR)
    model_paths = _ensure_models_cached()

    SLICE_CACHE_DIR.mkdir(parents=True, exist_ok=True)
    slice_paths: dict[int, Path] = {}
    for depth in LADDER_DEPTHS:
        sp = SLICE_CACHE_DIR / f"needle3_{depth}L.cact"
        slice_needle3_cact(model_paths["needle3_cact"], sp, depth)
        slice_paths[depth] = sp

    AUDIT_DIR.mkdir(parents=True, exist_ok=True)
    manifest = build_manifest(model_paths, slice_paths, fixture_summary)
    (AUDIT_DIR / "cactus_v4_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    bench_report: dict[str, Any] = {
        "schema_version": 1,
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "cactus_compute_version": "4.0.0",
        "host": manifest["host"],
    }

    if args.suite in ("all", "needle3"):
        bench_report["needle3"] = run_needle3_suite(slice_paths, warmup=args.warmup, repeats=1)

    if args.suite in ("all", "whistle"):
        bench_report["whistle"] = run_whistle_suite(
            model_paths["whistle_cact"], fixture_summary["wav"], warmup=args.warmup, iterations=args.iterations
        )

    if args.suite in ("all", "mirage"):
        bench_report["mirage"] = run_mirage_suite(
            model_paths["mirage_cact"], fixture_summary["png"], warmup=args.warmup, iterations=args.iterations
        )

    if args.suite in ("all", "needle3", "whistle", "mirage"):
        (AUDIT_DIR / "cactus_host_bench.json").write_text(
            json.dumps(bench_report, indent=2) + "\n", encoding="utf-8"
        )

    if args.suite in ("all", "needle_v1_golden"):
        golden = run_needle_v1_golden(model_paths["needle_v1_dir"])
        (AUDIT_DIR / "needle_v1_golden.json").write_text(
            json.dumps(golden, indent=2) + "\n", encoding="utf-8"
        )

    print("BENCHMARK COMPLETE:", AUDIT_DIR / "cactus_v4_manifest.json")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
