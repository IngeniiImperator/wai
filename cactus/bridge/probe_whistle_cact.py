#!/usr/bin/env python3
"""probe_whistle_cact: read-only metadata and Wii memory-fit probe for whistle.cact (CACT v3).

Inspects the header, tensor directory, codebook, and audio manifest only. It never decodes CQ
weights and never runs inference, which is the boundary ER-040 sets while it is `proposed`.

Usage:
  probe_whistle_cact.py [path/to/whistle.cact]
  probe_whistle_cact.py --json
  probe_whistle_cact.py --selftest      (synthetic archives, no model file needed)

Exit codes: 0 = probe completed (whatever the fit verdict), 1 = bad archive or failed selftest,
2 = model file not found.

Copyright (c) 2026 Syntaxis (Wai Project). SPDX-License-Identifier: MIT
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import struct
import sys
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

ROOT = Path(__file__).resolve().parents[2]
MODEL_GLOB = "cactus/host_bench/.cache/cactus/models/whistle/*/whistle.cact"
HF_SNAPSHOT_GLOB = "cactus/host_bench/.cache/hf/hub/models--Cactus-Compute--whistle/snapshots/*"
GATE_SOURCE = ROOT / "cactus/wii-needle/source/cact_header.c"
ER_040 = ROOT / "benchmarks/content/notes/enhancement-requests/er-040-wii-cactus-needle-2bit-port.md"

# ---------------------------------------------------------------- CACT v3 layout
TAG = 0x05E12A84
HDR = struct.Struct("<48If")
REC = struct.Struct("<BBHIIIIQQII")
ALIGN = 64
FP16, FP32, CQ, RAW = 1, 2, 3, 4
DTYPES = {FP16: "FP16", FP32: "FP32", CQ: "CQ", RAW: "RAW"}
ELEM_BYTES = {FP16: 2, FP32: 4}
SCALARS = (
    "tag", "num_tensors", "codebook_len", "kv_window", "kv_bits", "vocab", "out_vocab", "d_model",
    "num_heads", "num_kv_heads", "num_layers", "qk_head_dim", "v_head_dim", "max_seq_len", "hada_n",
    "mhc_lanes", "sliding_window", "global_mask_lo", "global_mask_hi", "qkv_conv_taps",
    "engram_slots", "engram_sub_dim", "engram_num_tables", "engram_conv_taps", "engram_conv_dilation",
    "engram_seed_heads",
)
MANIFEST_MAGIC = 3246.0
MANIFEST = (
    "magic", "version", "text_vocab", "enc_layers", "enc_lanes", "conv_kernel", "stem_channels",
    "stem_stages", "mels", "sample_rate", "n_fft", "win", "hop",
)

# ---------------------------------------------------------------- Wii budget (bytes)
# Measured or link-derived for the planned Needle + WiiLlama image, cyber_bg already in MEM2.
MEM1_ARENA_FREE = 21_512_480      # trial co-resident link: 0x81800000 - __Arena1Lo (0x8037bee0)
MEM1_LWP_WORKSPACE = 65_536       # __lwp_wkspace_init(0x10000) in libogc SYS_Init
MEM1_NEEDLE = 16_918_336          # needle_v1.wnl + scratch + metadata, matches bench mem1_used
MEM1_HEAP_PEAK = 2_198_688        # 32M bench heap after turn 1, includes tokenizer and sampler
MEM1_THREAD_STACKS = 57_344       # lwIP tcpip 32 KiB + ASIX rx 16 KiB + link watcher 8 KiB
MEM2_ARENA_FREE = 56_387_424      # 0x90000800..0x935e0000 minus IOS IPC heaps
MEM2_FIXED = 3_211_264 + 4_032    # canvas, cyber_bg, PCM, PNG, WMSH, plus the libwiieth IPC heap
NEEDLE_ENC_POS, NEEDLE_DEC_POS = 22_528, 16_384
NEEDLE_CAPS = (256, 128)
LLM_USED = {"none": 0, "stories15M": 20_786_592, "Minueza-32M-Chat": 44_046_688}

AUDIO_SECONDS = (1, 5, 10, 30)    # 10 s is the WMSH ASR upload cap, 30 s the model maximum


class CactError(ValueError):
    """The archive is malformed or is not CACT v3."""


# ---------------------------------------------------------------- parsing
def cq_row_bytes(width: int, bits: int, group: int) -> int:
    padded = (width + group - 1) // group * group
    crumb_bits = 2 if bits == 5 else bits
    return padded * crumb_bits // 8 + padded // group * 2


def expected_bytes(t: dict[str, Any]) -> int | None:
    if t["dtype"] in ELEM_BYTES:
        return math.prod(t["shape"]) * ELEM_BYTES[t["dtype"]]
    if t["dtype"] == CQ:
        return t["shape"][0] * cq_row_bytes(t["shape"][1], t["bits"], t["group_size"])
    return None


def parse_cact(raw: bytes) -> dict[str, Any]:
    if len(raw) < HDR.size:
        raise CactError(f"file is {len(raw)} B, smaller than the {HDR.size} B header")
    words = HDR.unpack_from(raw)
    header: dict[str, Any] = dict(zip(SCALARS, words))
    if header["tag"] != TAG:
        raise CactError(f"bad tag 0x{header['tag']:08x}, expected 0x{TAG:08x}")
    header["rope_theta"] = words[48]
    at = len(SCALARS)
    for name, slots in (("engram_orders", 4), ("engram_sites", 16)):
        count = words[at]
        if count > slots:
            raise CactError(f"{name} count {count} exceeds its {slots} header slots")
        header[name] = list(words[at + 1:at + 1 + count])
        at += 1 + slots

    n, cb_len = header["num_tensors"], header["codebook_len"]
    dir_at = HDR.size + 4 * cb_len
    dir_end = dir_at + n * REC.size
    if n == 0 or dir_end > len(raw):
        raise CactError(f"directory of {n} records does not fit in {len(raw)} B")
    codebook = list(struct.unpack_from(f"<{cb_len}f", raw, HDR.size))

    tensors, previous_end = [], dir_end
    for i in range(n):
        dtype, ndim, _, *rest = REC.unpack_from(raw, dir_at + i * REC.size)
        shape, (offset, nbytes, group, bits) = rest[:4], rest[4:]
        if dtype not in DTYPES or not (dtype != RAW) <= ndim <= 4:
            raise CactError(f"tensor {i}: dtype {dtype} / ndim {ndim} is invalid")
        t = {"index": i, "dtype": dtype, "shape": list(shape[:ndim]), "offset": offset,
             "nbytes": nbytes, "group_size": group, "bits": bits}
        if offset % ALIGN:
            raise CactError(f"tensor {i}: offset {offset} is not {ALIGN}-byte aligned")
        if offset < previous_end or offset + nbytes > len(raw):
            raise CactError(f"tensor {i}: [{offset}, {offset + nbytes}) overlaps or is out of bounds")
        if dtype == CQ and (ndim != 2 or group == 0 or bits not in (1, 2, 3, 4, 5)):
            raise CactError(f"tensor {i}: invalid CQ record (ndim {ndim}, group {group}, bits {bits})")
        want = expected_bytes(t)
        if want is not None and want != nbytes:
            raise CactError(f"tensor {i}: {nbytes} B stored, {want} B implied by its shape")
        previous_end = offset + nbytes
        tensors.append(t)
    return {"header": header, "codebook": codebook, "tensors": tensors, "directory_end": dir_end}


def tensor_names(h: dict[str, Any], audio: dict[str, int]) -> list[str]:
    """Names in cactus-compute 4.0.0 export order; the archive itself stores none."""
    hada = ("d1", "d2", "b2", "d3", "d4", "w1a", "w1b", "w2a", "w2b", "w3a", "w3b", "cond_v", "cond_u")
    proj = ("q_proj", "k_proj", "v_proj", "gate_proj", "out_proj")
    mhc = tuple(f"mhc_{k}" for k in ("a_pre", "a_post", "a_res", "b_pre", "b_post", "b_res",
                                    "phi_pre", "phi_post", "phi_res"))
    names = ["embedding"]
    taps = ("q_taps", "k_taps", "v_taps") if h["qkv_conv_taps"] else ()
    for i in range(h["num_layers"]):
        names += [f"dec{i}.{k}" for k in ("norm_in", *proj[:3], *taps, "q_norm", "k_norm", "gate_proj",
                                         "out_proj", "post_norm", "attn_gate", "pre_hada", *hada)]
    names += [f"dec.{k}" for k in mhc] + ["dec.hada_p1", "dec.hada_p2"]
    for s in range(len(h["engram_sites"])):
        names += [f"engram{s}.{k}" for k in ("tables", "key_proj", "value_proj", "taps")]
    names += ["dec.final_norm", "audio.manifest"]
    for i in range(h["num_layers"]):
        names += [f"cross{i}.{k}" for k in ("norm", *proj, "q_norm", "k_norm", "post_norm", "gate")]
    names.append("cross.pe_gate")
    for i in range(audio["enc_layers"]):
        names += [f"enc{i}.{k}" for k in ("pre_hada_0", "norm_in", "post_norm", "conv_norm", "conv_out_norm",
                                         "pre_hada_1", *proj, "q_norm", "k_norm", "attn_gate", "pw1", "pw2",
                                         "dw", *(f"mlp0.{x}" for x in hada), *(f"mlp1.{x}" for x in hada))]
    names += [f"enc.{k}" for k in mhc] + ["enc.final_norm", "stem.w"]
    for i in range(1, audio["stem_stages"]):
        names += [f"stem.dw_{i}", f"stem.pw_{i}"]
    return names + ["stem.out", "mel", "tokenizer"]


def read_manifest(raw: bytes, tensors: list[dict[str, Any]]) -> dict[str, int]:
    for t in tensors:
        if t["dtype"] == FP32 and t["shape"] == [len(MANIFEST)]:
            values = struct.unpack_from(f"<{len(MANIFEST)}f", raw, t["offset"])
            if values[0] == MANIFEST_MAGIC:
                if not all(math.isfinite(v) for v in values):
                    raise CactError("audio manifest contains non-finite values")
                out = {k: int(v) for k, v in zip(MANIFEST, values)}
                if out["sample_rate"] <= 0 or out["hop"] <= 0 or out["mels"] <= 0 or out["stem_stages"] < 0:
                    raise CactError("audio manifest has non-positive audio geometry")
                return out
    raise CactError("no audio manifest: this is not a Whistle archive")


def component(name: str) -> str:
    head = name.split(".")[0].rstrip("0123456789")
    return {"embedding": "token_embedding", "dec": "decoder_self_mlp", "cross": "decoder_cross_attention",
            "engram": "decoder_engram", "enc": "encoder", "stem": "conv_stem", "mel": "mel_filterbank",
            "audio": "manifest", "tokenizer": "tokenizer"}[head]


# ---------------------------------------------------------------- footprint
def frames_for(seconds: float, a: dict[str, int]) -> tuple[int, int]:
    mel = int(seconds * a["sample_rate"]) // a["hop"] + 1
    enc = mel
    for _ in range(a["stem_stages"]):
        enc = (enc + 1) // 2
    return mel, enc + enc % 2


def activations(seconds: float, h: dict[str, Any], a: dict[str, int]) -> dict[str, int]:
    """Estimated peak working set: fp32 activations, KV caches at the header's kv_bits."""
    mel, t = frames_for(seconds, a)
    d, heads, kvh, qk, vd = h["d_model"], h["num_heads"], h["num_kv_heads"], h["qk_head_dim"], h["v_head_dim"]
    kv_bits, ch = h["kv_bits"], a["stem_channels"]
    bins1 = (a["mels"] + 1) // 2
    bins2 = (bins1 + 1) // 2
    mel_b = mel * a["mels"] * 4
    stem_full = ((mel + 1) // 2 * bins1 + (mel + 3) // 4 * bins2) * ch * 4
    stem_streamed = 3 * (bins1 + bins2) * ch * 4
    encoder = t * 4 * (a["enc_lanes"] * d + 2 * d + 2 * d + heads * qk + kvh * (qk + vd))
    enc_out = t * d * 4
    cross_kv = h["num_layers"] * ((t * heads * (qk + vd) * kv_bits + 7) // 8)
    self_kv = h["num_layers"] * ((h["max_seq_len"] * kvh * (qk + vd) * kv_bits + 7) // 8)
    decoder = enc_out + cross_kv + self_kv + h["vocab"] * 4 + 2 * h["mhc_lanes"] * d * 4
    return {
        "mel_frames": mel, "encoder_frames": t, "pcm_s16": int(seconds * a["sample_rate"]) * 2,
        "mel_fp32": mel_b, "stem_full": stem_full, "stem_streamed": stem_streamed, "encoder_fp32": encoder,
        "encoder_output": enc_out, "cross_kv": cross_kv, "self_kv": self_kv, "decoder_total": decoder,
        "peak_streamed_stem": max(mel_b + stem_streamed + enc_out, mel_b + encoder, decoder),
        "peak_full_stem": max(mel_b + stem_full, mel_b + encoder, decoder),
    }


def budgets() -> dict[str, int]:
    mem1 = MEM1_ARENA_FREE - MEM1_LWP_WORKSPACE - MEM1_HEAP_PEAK - MEM1_THREAD_STACKS
    cache = NEEDLE_CAPS[0] * NEEDLE_ENC_POS + NEEDLE_CAPS[1] * NEEDLE_DEC_POS
    out = {"MEM1 without Needle": mem1, "MEM1 beside Needle": mem1 - MEM1_NEEDLE,
           "MEM2 with fixed buffers only": MEM2_ARENA_FREE - MEM2_FIXED}
    for llm, used in LLM_USED.items():
        out[f"MEM2 + Needle cache {NEEDLE_CAPS} + LLM {llm}"] = MEM2_ARENA_FREE - MEM2_FIXED - cache - used
    return out


# ---------------------------------------------------------------- policy boundary
def policy() -> dict[str, Any]:
    allowed, status = None, "unknown"
    if GATE_SOURCE.is_file():
        body = re.search(r"int cact_er040_runtime_allowed\(void\)\s*\{(.*?)\n\}", GATE_SOURCE.read_text(), re.S)
        ret = re.search(r"return\s+(\d+)\s*;", body.group(1)) if body else None
        allowed = bool(int(ret.group(1))) if ret else None
    if ER_040.is_file():
        found = re.search(r"^er_status:\s*(\S+)", ER_040.read_text(), re.M)
        status = found.group(1) if found else "unknown"
    names_whistle = ER_040.is_file() and "whistle" in ER_040.read_text().lower()
    declared, texts = None, []
    for snap in ROOT.glob(HF_SNAPSHOT_GLOB):
        texts += [p.name for p in snap.iterdir() if p.name.upper().startswith(("LICENSE", "README", "NOTICE"))]
        config = snap / "config.json"
        if config.is_file():
            declared = json.loads(config.read_text()).get("license", declared)
    return {
        "cact_er040_runtime_allowed": allowed, "er_040_status": status, "er_040_names_whistle": names_whistle,
        "native_runtime_permitted": allowed is True and status == "accepted" and names_whistle,
        "weights_license_in_local_snapshot": declared, "license_files_in_local_snapshot": sorted(texts),
        "license_resolved_locally": bool(declared or texts),
    }


# ---------------------------------------------------------------- report
def build_report(path: Path, raw: bytes) -> dict[str, Any]:
    parsed = parse_cact(raw)
    h, tensors = parsed["header"], parsed["tensors"]
    audio = read_manifest(raw, tensors)
    names = tensor_names(h, audio)
    if len(names) != len(tensors):
        raise CactError(f"export order gives {len(names)} tensors, archive has {len(tensors)}")
    for t, name in zip(tensors, names):
        t["name"] = name
    by_name = {t["name"]: t for t in tensors}
    d = h["d_model"]
    for name, shape in (("embedding", [h["vocab"], d]), ("audio.manifest", [len(MANIFEST)]),
                        ("enc0.pw1", [2 * d, d]), ("mel", [audio["n_fft"] // 2 + 1, audio["mels"]])):
        if by_name[name]["shape"] != shape:
            raise CactError(f"{name}: shape {by_name[name]['shape']}, expected {shape}")

    parts: dict[str, dict[str, int]] = {}
    kinds: dict[str, dict[str, int]] = {}
    for t in tensors:
        elements = 0 if t["dtype"] == RAW else math.prod(t["shape"])
        kind = DTYPES[t["dtype"]] + (f"{t['bits']}" if t["dtype"] == CQ else "")
        for table, key in ((parts, component(t["name"])), (kinds, kind)):
            row = table.setdefault(key, {"tensors": 0, "elements": 0, "bytes": 0})
            row["tensors"] += 1
            row["elements"] += elements
            row["bytes"] += t["nbytes"]

    engram_tables = sum(t["nbytes"] for t in tensors if t["name"].endswith(".tables"))
    expanded = sum(math.prod(t["shape"]) + math.prod(t["shape"]) // t["group_size"] * 4
                   if t["dtype"] == CQ and not t["name"].endswith(".tables") else t["nbytes"] for t in tensors)
    weights = {"file": len(raw), "without_engram_tables": len(raw) - engram_tables,
               "engram_tables": engram_tables, "s8_expanded_except_engram": expanded}
    enc_macs = sum(math.prod(t["shape"]) for t in tensors if t["dtype"] == CQ and t["name"].startswith("enc"))

    acts = {str(s): activations(s, h, audio) for s in AUDIO_SECONDS}
    fits = {}
    for pool, free in budgets().items():
        fits[pool] = {"free": free, "after_weights": free - len(raw), "fits": {
            str(s): free - len(raw) - acts[str(s)]["peak_streamed_stem"] >= 0 for s in AUDIO_SECONDS}}
    gate = policy()
    return {
        "path": str(path), "file_bytes": len(raw), "sha256": hashlib.sha256(raw).hexdigest(),
        "header": h, "codebook": parsed["codebook"], "audio_frontend": audio, "dtypes": kinds,
        "components": parts, "weights": weights, "encoder_matmul_macs_per_frame": enc_macs,
        "activations": acts, "budgets": fits, "policy": gate,
        "verdict": {
            "native_wii_runtime": "PERMITTED" if gate["native_runtime_permitted"] else "BLOCKED",
            "recommended_path": "mesh offload over WMSH ASR; metadata inspection only on the Wii",
            "fits_beside_needle_and_32m": fits[_pool("Minueza-32M-Chat")]["fits"]["10"],
            "fits_beside_needle_and_15m": fits[_pool("stories15M")]["fits"]["10"],
        },
        "tensors": [{**t, "dtype": DTYPES[t["dtype"]]} for t in tensors],
    }


def _pool(llm: str) -> str:
    return f"MEM2 + Needle cache {NEEDLE_CAPS} + LLM {llm}"


def print_report(r: dict[str, Any]) -> None:
    h, a, p = r["header"], r["audio_frontend"], r["policy"]
    print(f"{r['path']}\n  {r['file_bytes']:,} B  sha256 {r['sha256']}")
    print(f"\nHeader: {h['num_tensors']} tensors, d_model {h['d_model']}, vocab {h['vocab']}, "
          f"{h['num_layers']} decoder + {a['enc_layers']} encoder layers, heads {h['num_heads']}/{h['num_kv_heads']} kv, "
          f"qk {h['qk_head_dim']} v {h['v_head_dim']}, max_seq {h['max_seq_len']}, kv_bits {h['kv_bits']}")
    print(f"        mHC lanes {h['mhc_lanes']}, qkv taps {h['qkv_conv_taps']}, engram {h['engram_num_tables']} x "
          f"{h['engram_slots']} x {h['engram_sub_dim']} at layers {h['engram_sites']}, rope {h['rope_theta']:g}")
    cb = r["codebook"]
    print(f"Codebook ({len(cb)} f32): " + ", ".join(f"{v:.4f}" for v in cb))
    print(f"Frontend: {a['sample_rate']} Hz, n_fft {a['n_fft']}, win {a['win']}, hop {a['hop']}, {a['mels']} mels, "
          f"{a['stem_stages']} stride-2 conv stages x {a['stem_channels']} ch, encoder conv kernel {a['conv_kernel']}")
    for title, table in (("Dtype", r["dtypes"]), ("Component", r["components"])):
        print(f"\n{title:<26}{'tensors':>8}{'elements':>14}{'bytes':>14}")
        for key, row in table.items():
            print(f"{key:<26}{row['tensors']:>8}{row['elements']:>14,}{row['bytes']:>14,}")
    print("\nWeight layouts (bytes)")
    for key, value in r["weights"].items():
        print(f"  {key:<28}{value:>14,}")
    print(f"  encoder matmul MACs per 80 ms frame: {r['encoder_matmul_macs_per_frame']:,}")
    print("\nEstimated activations (bytes, fp32 work buffers)")
    print(f"  {'audio':<7}{'frames':>7}{'encoder':>12}{'cross KV':>12}{'self KV':>12}{'peak':>12}{'peak, unstreamed stem':>24}")
    for s, v in r["activations"].items():
        print(f"  {s + ' s':<7}{v['encoder_frames']:>7}{v['encoder_fp32']:>12,}{v['cross_kv']:>12,}{v['self_kv']:>12,}"
              f"{v['peak_streamed_stem']:>12,}{v['peak_full_stem']:>24,}")
    print(f"\n{'Wii pool':<58}{'free':>13}{'after weights':>15}  fits at " + "/".join(f"{s}s" for s in AUDIO_SECONDS))
    for pool, row in r["budgets"].items():
        marks = "/".join("yes" if row["fits"][str(s)] else "NO" for s in AUDIO_SECONDS)
        print(f"{pool:<58}{row['free']:>13,}{row['after_weights']:>15,}  {marks}")
    print(f"\nPolicy: cact_er040_runtime_allowed={p['cact_er040_runtime_allowed']}, ER-040 status {p['er_040_status']}, "
          f"ER-040 names Whistle: {p['er_040_names_whistle']}")
    print(f"        weights license resolved locally: {p['license_resolved_locally']}")
    print(f"Verdict: native Wii runtime {r['verdict']['native_wii_runtime']}; {r['verdict']['recommended_path']}")


# ---------------------------------------------------------------- selftest
def _synthetic(specs: list[tuple], tag: int = TAG) -> bytearray:
    words = [0] * 48
    words[26:29], words[31:34] = [2, 2, 3], [2, 3, 7]
    values = {"tag": tag, "num_tensors": len(specs), "codebook_len": 28, "kv_bits": 8, "vocab": 8, "d_model": 128}
    for key, value in values.items():
        words[SCALARS.index(key)] = value
    out = bytearray(HDR.pack(*words, 100000.0) + struct.pack("<28f", *range(28)))
    at, blobs = len(out) + len(specs) * REC.size, []
    for dtype, shape, group, bits, nbytes in specs:
        at = (at + ALIGN - 1) // ALIGN * ALIGN
        out += REC.pack(dtype, len(shape), 0, *shape, *[0] * (4 - len(shape)), at, nbytes, group, bits)
        blobs.append((at, nbytes))
        at += nbytes
    return out + bytes(at - len(out))


def selftest() -> int:
    good = [(FP16, (128,), 0, 0, 256), (FP32, (13,), 0, 0, 52), (CQ, (8, 128), 128, 4, 528),
            (CQ, (4, 256), 128, 2, 272), (RAW, (), 0, 0, 100)]
    rec0 = HDR.size + 28 * 4
    failures = []

    def check(name: str, ok: bool) -> None:
        print(f"  {'PASS' if ok else 'FAIL'}  {name}")
        if not ok:
            failures.append(name)

    def rejects(raw: bytes) -> bool:
        try:
            parse_cact(bytes(raw))
        except CactError:
            return True
        return False

    raw = _synthetic(good)
    parsed = parse_cact(bytes(raw))
    check("header is 196 B and a record is 44 B", (HDR.size, REC.size) == (196, 44))
    check("synthetic archive parses", [t["nbytes"] for t in parsed["tensors"]] == [256, 52, 528, 272, 100])
    check("engram orders and sites decode from their fixed slots",
          (parsed["header"]["engram_orders"], parsed["header"]["engram_sites"]) == ([2, 3], [3, 7]))
    check("codebook round-trips", parsed["codebook"] == [float(i) for i in range(28)])
    check("CQ row size matches known Whistle tensors",
          8199 * cq_row_bytes(512, 4, 128) == 2_164_536 and 73728 * cq_row_bytes(128, 2, 128) == 2_506_752)
    check("rejects a bad tag", rejects(_synthetic(good, tag=0xDEADBEEF)))
    check("rejects a truncated header", rejects(raw[:100]))
    check("rejects a truncated directory", rejects(raw[:rec0 + 60]))
    check("rejects a truncated payload", rejects(raw[:-1]))
    check("rejects a CQ size mismatch", rejects(_synthetic([(CQ, (8, 128), 128, 4, 512)])))
    check("rejects a zero CQ group", rejects(_synthetic([(CQ, (8, 128), 0, 4, 528)])))
    check("rejects an unknown dtype", rejects(_synthetic([(9, (8,), 0, 0, 16)])))
    shifted = bytearray(raw)
    struct.pack_into("<Q", shifted, rec0 + 20, struct.unpack_from("<Q", raw, rec0 + 20)[0] + 4)
    check("rejects a misaligned offset", rejects(shifted))
    overlap = bytearray(raw)
    struct.pack_into("<Q", overlap, rec0 + REC.size + 20, struct.unpack_from("<Q", raw, rec0 + 20)[0])
    check("rejects overlapping tensors", rejects(overlap))
    audio = {"sample_rate": 16000, "hop": 160, "stem_stages": 3}
    check("1 s gives 101 mel and 14 encoder frames", frames_for(1, audio) == (101, 14))
    check("native runtime is never permitted unless ER-040 is accepted",
          not policy()["native_runtime_permitted"] or policy()["er_040_status"] == "accepted")
    print(f"selftest: {'FAIL' if failures else 'PASS'}")
    return 1 if failures else 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Read-only whistle.cact metadata and Wii memory-fit probe")
    ap.add_argument("path", nargs="?", type=Path, help="whistle.cact (default: host_bench cache)")
    ap.add_argument("--json", action="store_true", help="emit the full report, including every tensor, as JSON")
    ap.add_argument("--selftest", action="store_true", help="check the parser on synthetic archives")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    path = args.path or next(iter(sorted(ROOT.glob(MODEL_GLOB))), None)
    if path is None or not path.is_file():
        print(f"probe_whistle_cact: model not found ({path or MODEL_GLOB})", file=sys.stderr)
        return 2
    try:
        report = build_report(path, path.read_bytes())
    except CactError as exc:
        print(f"probe_whistle_cact: {path}: {exc}", file=sys.stderr)
        return 1
    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print_report(report)
    return 0


if __name__ == "__main__":
    sys.exit(main())
