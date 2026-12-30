#!/usr/bin/env python3
"""Convert Cactus-Compute/needle (v1, bfloat16 safetensors + tokenizer.model) to
big-endian WNL1 format (int8, int4, or fp32, group_size=32) for Nintendo Wii / Broadway.

Uses Python stdlib + numpy only (no PyTorch or sentencepiece package required).

Usage:
  python3 export_needle_wii.py --selftest
  python3 export_needle_wii.py --model-dir <hf_snapshot_dir> --bits 8 --out build/needle_v1_q8.wnl
  python3 export_needle_wii.py --model-dir <hf_snapshot_dir> --bits 4 --out build/needle_v1_q4.wnl
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import struct
import sys
import tempfile
import zlib
from pathlib import Path
from typing import Any

import numpy as np

WNL_MAGIC = 0x574E4C31  # "WNL1"
WNL_VERSION = 1
WNL_TOK_MAGIC = 0x574E4C54  # "WNLT"
WNL_FLAG_TIED_EMB = 1 << 0
WNL_FLAG_HAS_TOK = 1 << 1
WNL_FLAG_HAS_CONF_HEAD = 1 << 2

# Header: 12 x u32, 2 x f32, 2 x u32 = 64 bytes big-endian
WNL_HDR_FMT = ">12I2f2I"
WNL_HDR_SIZE = struct.calcsize(WNL_HDR_FMT)
assert WNL_HDR_SIZE == 64

# Tokenizer sub-header: 2 x u32, 4 x i32, 2 x u32 = 32 bytes big-endian
WNL_TOK_HDR_FMT = ">2I4i2I"
WNL_TOK_REC_FMT = ">fHH"

TK_NORMAL = 0
TK_UNKNOWN = 1
TK_CONTROL = 2
TK_USER_DEFINED = 3
TK_BYTE = 4

# SentencePiece ModelProto.SentencePiece.Type -> WNL tokenizer type
_SP_PROTO_TYPE_MAP = {
    1: TK_NORMAL,
    2: TK_UNKNOWN,
    3: TK_CONTROL,
    4: TK_USER_DEFINED,
    5: TK_CONTROL,  # UNUSED -> ignored like CONTROL
    6: TK_BYTE,
}

_SAFETENSORS_ITEMSIZE = {
    "BF16": 2,
    "F16": 2,
    "F32": 4,
}


def align32(n: int) -> int:
    return (n + 31) & ~31


def pad32_bytes(data: bytes) -> bytes:
    rem = (-len(data)) & 31
    return data if rem == 0 else data + (b"\x00" * rem)


def read_safetensors_as_f32(path: Path) -> tuple[dict[str, np.ndarray], dict[str, Any]]:
    raw = path.read_bytes()
    if len(raw) < 8:
        raise ValueError(f"Truncated safetensors file: {path}")
    hdr_len = struct.unpack_from("<Q", raw, 0)[0]
    if hdr_len == 0 or hdr_len > len(raw) - 8:
        raise ValueError(f"Invalid safetensors header length {hdr_len}")
    hdr = json.loads(raw[8 : 8 + hdr_len].decode("utf-8"))
    if not isinstance(hdr, dict):
        raise ValueError(f"Invalid safetensors header object in {path}")
    meta = hdr.pop("__metadata__", {})
    data_base = 8 + hdr_len
    mv = memoryview(raw)
    tensors: dict[str, np.ndarray] = {}
    for name, info in hdr.items():
        if not isinstance(info, dict):
            raise ValueError(f"Invalid safetensors entry for {name}")
        dtype = info.get("dtype")
        if dtype not in _SAFETENSORS_ITEMSIZE:
            raise ValueError(f"Unsupported safetensors dtype {dtype} for {name}")
        raw_shape = info.get("shape")
        if not isinstance(raw_shape, list):
            raise ValueError(f"Invalid shape for {name}")
        shape = tuple(int(x) for x in raw_shape)
        if any(d < 0 for d in shape):
            raise ValueError(f"Negative dimension in shape {shape} for {name}")
        offsets = info.get("data_offsets")
        if not isinstance(offsets, list) or len(offsets) != 2:
            raise ValueError(f"Invalid data_offsets for {name}")
        s, e = int(offsets[0]), int(offsets[1])
        if s < 0 or e < s or data_base + e > len(raw):
            raise ValueError(f"Out-of-bounds data_offsets [{s}, {e}] for {name}")
        expected_bytes = math.prod(shape) * _SAFETENSORS_ITEMSIZE[dtype]
        if (e - s) != expected_bytes:
            raise ValueError(f"Byte length mismatch for {name}: got {e - s}, expected {expected_bytes}")

        buf = mv[data_base + s : data_base + e]
        if dtype == "BF16":
            u16 = np.frombuffer(buf, dtype="<u2")
            f32 = (u16.astype(np.uint32) << 16).view(np.float32).reshape(shape)
            tensors[name] = np.ascontiguousarray(f32)
        elif dtype == "F32":
            tensors[name] = np.ascontiguousarray(np.frombuffer(buf, dtype="<f4").reshape(shape))
        else:  # F16
            tensors[name] = np.ascontiguousarray(
                np.frombuffer(buf, dtype="<f2").reshape(shape).astype(np.float32)
            )
    return tensors, meta


def _read_varint(buf: bytes, idx: int) -> tuple[int, int]:
    val = 0
    shift = 0
    n = len(buf)
    while True:
        if idx >= n or shift >= 70:
            raise ValueError("Truncated or overlong protobuf varint")
        b = buf[idx]
        idx += 1
        val |= (b & 0x7F) << shift
        if (b & 0x80) == 0:
            return val, idx
        shift += 7


def _to_i32(v: int) -> int:
    v &= 0xFFFFFFFF
    return v - 0x100000000 if (v & 0x80000000) else v


def _read_len_delim(buf: bytes, idx: int, limit: int) -> tuple[bytes, int]:
    ln, idx = _read_varint(buf, idx)
    if ln < 0 or idx + ln > limit:
        raise ValueError(f"Truncated protobuf length-delimited field (len={ln})")
    return buf[idx : idx + ln], idx + ln


def _parse_sp_piece_msg(buf: bytes) -> tuple[str, float, int]:
    piece = ""
    score = 0.0
    ptype = 1
    i = 0
    n = len(buf)
    while i < n:
        tag, i = _read_varint(buf, i)
        fn, wt = tag >> 3, tag & 7
        if wt == 2:
            sub, i = _read_len_delim(buf, i, n)
            if fn == 1:
                piece = sub.decode("utf-8")
        elif wt == 5:
            if i + 4 > n:
                raise ValueError("Truncated protobuf fixed32 in SentencePiece piece")
            if fn == 2:
                score = struct.unpack_from("<f", buf, i)[0]
            i += 4
        elif wt == 0:
            v, i = _read_varint(buf, i)
            if fn == 3:
                ptype = _to_i32(v)
        elif wt == 1:
            if i + 8 > n:
                raise ValueError("Truncated protobuf fixed64 in SentencePiece piece")
            i += 8
        else:
            raise ValueError(f"Unsupported protobuf wire type {wt} in SentencePiece piece")
    return piece, float(score), int(ptype)


def _parse_sp_normalizer_or_trainer(buf: bytes, is_trainer: bool) -> dict[str, Any]:
    out: dict[str, Any] = {}
    i = 0
    n = len(buf)
    while i < n:
        tag, i = _read_varint(buf, i)
        fn, wt = tag >> 3, tag & 7
        if wt == 0:
            v, i = _read_varint(buf, i)
            if is_trainer:
                if fn == 16:
                    out["byte_fallback"] = bool(v)
                elif fn == 40:
                    out["unk_id"] = _to_i32(v)
                elif fn == 41:
                    out["bos_id"] = _to_i32(v)
                elif fn == 42:
                    out["eos_id"] = _to_i32(v)
                elif fn == 43:
                    out["pad_id"] = _to_i32(v)
            else:
                if fn == 3:
                    out["add_dummy_prefix"] = bool(v)
        elif wt == 2:
            _, i = _read_len_delim(buf, i, n)
        elif wt == 5:
            if i + 4 > n:
                raise ValueError("Truncated protobuf fixed32 in spec")
            i += 4
        elif wt == 1:
            if i + 8 > n:
                raise ValueError("Truncated protobuf fixed64 in spec")
            i += 8
        else:
            raise ValueError(f"Unsupported protobuf wire type {wt} in spec")
    return out


def load_sentencepiece_proto(path: Path) -> dict[str, Any]:
    """Parse SentencePiece tokenizer.model protobuf wire format using stdlib only."""
    data = path.read_bytes()
    pieces: list[tuple[str, float, int]] = []
    # Standard sentencepiece_model.proto proto2 defaults:
    trainer_meta: dict[str, Any] = {
        "pad_id": -1,
        "eos_id": 2,
        "bos_id": 1,
        "unk_id": 0,
        "byte_fallback": False,
    }
    norm_meta: dict[str, Any] = {"add_dummy_prefix": True}

    i = 0
    n = len(data)
    while i < n:
        tag, i = _read_varint(data, i)
        fn, wt = tag >> 3, tag & 7
        if wt == 2:
            sub, i = _read_len_delim(data, i, n)
            if fn == 1:
                piece, score, sp_type = _parse_sp_piece_msg(sub)
                if sp_type not in _SP_PROTO_TYPE_MAP:
                    raise ValueError(f"Unsupported SentencePiece type {sp_type}")
                pieces.append((piece, score, _SP_PROTO_TYPE_MAP[sp_type]))
            elif fn == 2:
                trainer_meta.update(_parse_sp_normalizer_or_trainer(sub, is_trainer=True))
            elif fn == 3:
                norm_meta.update(_parse_sp_normalizer_or_trainer(sub, is_trainer=False))
        elif wt == 0:
            _, i = _read_varint(data, i)
        elif wt == 5:
            if i + 4 > n:
                raise ValueError("Truncated protobuf fixed32 in ModelProto")
            i += 4
        elif wt == 1:
            if i + 8 > n:
                raise ValueError("Truncated protobuf fixed64 in ModelProto")
            i += 8
        else:
            raise ValueError(f"Unsupported protobuf wire type {wt}")

    return {
        "pieces": pieces,
        "pad_id": int(trainer_meta["pad_id"]),
        "eos_id": int(trainer_meta["eos_id"]),
        "bos_id": int(trainer_meta["bos_id"]),
        "unk_id": int(trainer_meta["unk_id"]),
        "add_dummy_prefix": bool(norm_meta.get("add_dummy_prefix", True)),
        "byte_fallback": bool(trainer_meta.get("byte_fallback", False)),
    }


def serialize_tokenizer_blob(tok: dict[str, Any]) -> bytes:
    pieces = tok["pieces"]
    n_user_def = sum(1 for _, _, pt in pieces if int(pt) == TK_USER_DEFINED)
    if n_user_def > 16:
        print(
            f"WARNING: tokenizer has {n_user_def} USER_DEFINED tokens; runtime tracks up to 16 markers",
            file=sys.stderr,
        )
    hdr = struct.pack(
        WNL_TOK_HDR_FMT,
        WNL_TOK_MAGIC,
        len(pieces),
        int(tok["pad_id"]),
        int(tok["eos_id"]),
        int(tok["bos_id"]),
        int(tok["unk_id"]),
        1 if tok["add_dummy_prefix"] else 0,
        1 if tok["byte_fallback"] else 0,
    )
    chunks = [hdr]
    for piece, score, ptype in pieces:
        b = piece.encode("utf-8")
        if len(b) > 0xFFFF or not (0 <= int(ptype) <= 0xFFFF):
            raise ValueError(f"Token record out of u16 bounds: len={len(b)} type={ptype}")
        chunks.append(struct.pack(WNL_TOK_REC_FMT, float(score), int(ptype), len(b)))
        chunks.append(b)
    return pad32_bytes(b"".join(chunks))


def quantize_group_q8(arr: np.ndarray, gs: int) -> tuple[bytes, bytes, np.ndarray]:
    if gs <= 0:
        raise ValueError(f"group_size must be > 0, got {gs}")
    flat = np.asarray(arr, dtype=np.float32).reshape(-1)
    if flat.size == 0 or (flat.size % gs) != 0:
        raise ValueError(f"Tensor size {flat.size} not divisible by group_size={gs}")
    if not np.isfinite(flat).all():
        raise ValueError("Non-finite value (NaN/Inf) in tensor during int8 quantization")
    g = flat.reshape(-1, gs)
    amax = np.max(np.abs(g), axis=1)
    scale = (amax / 127.0).astype(np.float32)
    inv = np.zeros_like(scale, dtype=np.float32)
    np.divide(1.0, scale, out=inv, where=scale > 0.0)
    q = np.round(g * inv[:, None]).clip(-127, 127).astype(np.int8)
    recon = (q.astype(np.float32) * scale[:, None]).reshape(arr.shape)
    return pad32_bytes(q.tobytes()), pad32_bytes(scale.astype(">f4").tobytes()), recon


def quantize_group_q4(arr: np.ndarray, gs: int) -> tuple[bytes, bytes, np.ndarray]:
    if gs <= 0 or (gs % 8) != 0:
        raise ValueError(f"group_size for int4 must be a positive multiple of 8, got {gs}")
    flat = np.asarray(arr, dtype=np.float32).reshape(-1)
    if flat.size == 0 or (flat.size % gs) != 0:
        raise ValueError(f"Tensor size {flat.size} not divisible by group_size={gs}")
    if not np.isfinite(flat).all():
        raise ValueError("Non-finite value (NaN/Inf) in tensor during int4 quantization")
    g = flat.reshape(-1, gs)
    amax = np.max(np.abs(g), axis=1)
    scale = (amax / 7.0).astype(np.float32)
    inv = np.zeros_like(scale, dtype=np.float32)
    np.divide(1.0, scale, out=inv, where=scale > 0.0)
    q = np.round(g * inv[:, None]).clip(-7, 7).astype(np.int8)
    recon = (q.astype(np.float32) * scale[:, None]).reshape(arr.shape)

    q_flat = q.reshape(-1, 2)
    hi = (q_flat[:, 0].astype(np.uint8) & 0x0F) << 4
    lo = q_flat[:, 1].astype(np.uint8) & 0x0F
    packed = (hi | lo).astype(np.uint8)
    return pad32_bytes(packed.tobytes()), pad32_bytes(scale.astype(">f4").tobytes()), recon


def _cfg_int(cfg: dict[str, Any], *keys: str, default: int | None = None) -> int:
    for k in keys:
        v = cfg.get(k)
        if v is not None:
            return int(v)
    if default is not None:
        return default
    raise KeyError(f"Missing required config integer field (tried {keys})")


def build_wnl1_bytes(
    cfg: dict[str, Any],
    weights: dict[str, np.ndarray],
    bits: int,
    group_size: int = 32,
    tokenizer: dict[str, Any] | None = None,
    force_untied: bool = False,
) -> tuple[bytes, dict[str, Any]]:
    if bits not in (4, 8, 32):
        raise ValueError(f"bits must be 4, 8, or 32; got {bits}")
    d_model = _cfg_int(cfg, "d_model")
    n_enc = _cfg_int(cfg, "num_encoder_layers", "encoder_layers")
    n_dec = _cfg_int(cfg, "num_decoder_layers", "decoder_layers")
    n_heads = _cfg_int(cfg, "num_attention_heads")
    n_kv = _cfg_int(cfg, "num_key_value_heads")
    if d_model <= 0 or n_enc <= 0 or n_dec <= 0 or n_heads <= 0 or n_kv <= 0:
        raise ValueError("Model structural dimensions must be positive")
    if (n_heads % n_kv) != 0:
        raise ValueError(f"n_heads={n_heads} must be divisible by n_kv={n_kv}")
    head_dim = _cfg_int(cfg, "head_dim", default=d_model // n_heads)
    vocab_size = _cfg_int(cfg, "vocab_size")
    max_seq_len = _cfg_int(cfg, "max_position_embeddings", default=1024)
    rope_theta = float(cfg["rope_theta"])
    norm_eps = float(cfg["rms_norm_eps"])

    if head_dim <= 0 or (head_dim & 1) != 0 or vocab_size <= 0 or max_seq_len <= 0:
        raise ValueError(
            f"Invalid head_dim={head_dim}, vocab_size={vocab_size}, or max_seq_len={max_seq_len}"
        )
    if not (math.isfinite(rope_theta) and rope_theta > 0.0 and math.isfinite(norm_eps) and norm_eps > 0.0):
        raise ValueError(f"Invalid rope_theta={rope_theta} or rms_norm_eps={norm_eps}")

    q_dim = n_heads * head_dim
    kv_dim = n_kv * head_dim

    if bits in (4, 8):
        if group_size <= 0:
            raise ValueError(f"group_size must be > 0, got {group_size}")
        if bits == 4 and (group_size % 8) != 0:
            raise ValueError(f"group_size must be multiple of 8 for int4, got {group_size}")
        if (d_model % group_size) != 0 or (q_dim % group_size) != 0 or (kv_dim % group_size) != 0:
            raise ValueError(
                f"Dimensions d_model={d_model}, q_dim={q_dim}, kv_dim={kv_dim} incompatible with gs={group_size}"
            )
        if group_size != 32:
            print(
                f"WARNING: group_size={group_size} disables Broadway paired-single matmul (requires gs=32)",
                file=sys.stderr,
            )

    if "model.embed_tokens.weight" not in weights:
        raise KeyError("Missing model.embed_tokens.weight")

    tied = False
    lm_head_key = "lm_head.weight"
    if not force_untied:
        if "lm_head.weight" in weights:
            tied = bool(np.array_equal(weights["lm_head.weight"], weights["model.embed_tokens.weight"]))
        else:
            tied = True
    elif "lm_head.weight" not in weights:
        lm_head_key = "model.embed_tokens.weight"

    flags = 0
    if tied:
        flags |= WNL_FLAG_TIED_EMB
    if tokenizer is not None:
        if len(tokenizer["pieces"]) != vocab_size:
            raise ValueError(f"Tokenizer vocab {len(tokenizer['pieces'])} != model vocab_size {vocab_size}")
        flags |= WNL_FLAG_HAS_TOK

    hdr_wo_crc = struct.pack(
        ">12I2fI",
        WNL_MAGIC,
        WNL_VERSION,
        bits,
        group_size,
        d_model,
        n_enc,
        n_dec,
        n_heads,
        n_kv,
        head_dim,
        vocab_size,
        max_seq_len,
        rope_theta,
        norm_eps,
        flags,
    )
    crc = zlib.crc32(hdr_wo_crc) & 0xFFFFFFFF
    hdr = hdr_wo_crc + struct.pack(">I", crc)
    assert len(hdr) == WNL_HDR_SIZE

    parts: list[bytes] = [hdr]

    def push_f32(name: str, arr: np.ndarray, expected_len: int) -> None:
        flat = np.asarray(arr, dtype=np.float32).reshape(-1)
        if flat.size != expected_len:
            raise ValueError(f"{name}: expected {expected_len} floats, got {flat.size}")
        if not np.isfinite(flat).all():
            raise ValueError(f"{name}: contains non-finite floats")
        f = np.ascontiguousarray(flat, dtype=">f4")
        parts.append(pad32_bytes(f.tobytes()))

    # 1. Float32 norm and scalar gate block (each array 32-byte aligned)
    push_f32(
        "enc_in_norm",
        np.concatenate([weights[f"model.encoder.layers.{l}.input_layernorm.weight"].reshape(-1) for l in range(n_enc)]),
        n_enc * d_model,
    )
    push_f32(
        "enc_q_norm",
        np.concatenate([weights[f"model.encoder.layers.{l}.self_attn.q_norm.weight"].reshape(-1) for l in range(n_enc)]),
        n_enc * head_dim,
    )
    push_f32(
        "enc_k_norm",
        np.concatenate([weights[f"model.encoder.layers.{l}.self_attn.k_norm.weight"].reshape(-1) for l in range(n_enc)]),
        n_enc * head_dim,
    )
    push_f32(
        "enc_attn_gate",
        np.concatenate([weights[f"model.encoder.layers.{l}.attn_gate"].reshape(-1) for l in range(n_enc)]),
        n_enc,
    )
    push_f32("enc_final_norm", weights["model.encoder.final_norm.weight"], d_model)

    push_f32(
        "dec_in_norm",
        np.concatenate([weights[f"model.decoder.layers.{l}.input_layernorm.weight"].reshape(-1) for l in range(n_dec)]),
        n_dec * d_model,
    )
    push_f32(
        "dec_self_q_norm",
        np.concatenate([weights[f"model.decoder.layers.{l}.self_attn.q_norm.weight"].reshape(-1) for l in range(n_dec)]),
        n_dec * head_dim,
    )
    push_f32(
        "dec_self_k_norm",
        np.concatenate([weights[f"model.decoder.layers.{l}.self_attn.k_norm.weight"].reshape(-1) for l in range(n_dec)]),
        n_dec * head_dim,
    )
    push_f32(
        "dec_self_gate",
        np.concatenate([weights[f"model.decoder.layers.{l}.self_attn_gate"].reshape(-1) for l in range(n_dec)]),
        n_dec,
    )

    push_f32(
        "dec_cross_norm",
        np.concatenate([weights[f"model.decoder.layers.{l}.encoder_attn_layer_norm.weight"].reshape(-1) for l in range(n_dec)]),
        n_dec * d_model,
    )
    push_f32(
        "dec_cross_q_norm",
        np.concatenate([weights[f"model.decoder.layers.{l}.encoder_attn.q_norm.weight"].reshape(-1) for l in range(n_dec)]),
        n_dec * head_dim,
    )
    push_f32(
        "dec_cross_k_norm",
        np.concatenate([weights[f"model.decoder.layers.{l}.encoder_attn.k_norm.weight"].reshape(-1) for l in range(n_dec)]),
        n_dec * head_dim,
    )
    push_f32(
        "dec_cross_gate",
        np.concatenate([weights[f"model.decoder.layers.{l}.cross_attn_gate"].reshape(-1) for l in range(n_dec)]),
        n_dec,
    )
    push_f32("dec_final_norm", weights["model.decoder.norm.weight"], d_model)

    # 2. Quantized (or fp32) matrices
    max_abs_err = 0.0
    max_rel_err = 0.0
    sum_sq_err = 0.0
    sum_sq_ref = 0.0
    n_mats = 0

    def push_mat(name: str, expected_shape: tuple[int, int]) -> None:
        nonlocal max_abs_err, max_rel_err, sum_sq_err, sum_sq_ref, n_mats
        w = weights[name]
        if tuple(w.shape) != expected_shape:
            raise ValueError(f"{name}: expected shape {expected_shape}, got {w.shape}")
        if bits in (4, 8) and (expected_shape[1] % group_size) != 0:
            raise ValueError(f"{name}: cols {expected_shape[1]} not divisible by group_size={group_size}")
        if bits == 8:
            qb, sb, recon = quantize_group_q8(w, group_size)
            parts.append(qb)
            parts.append(sb)
        elif bits == 4:
            qb, sb, recon = quantize_group_q4(w, group_size)
            parts.append(qb)
            parts.append(sb)
        else:
            if not np.isfinite(w).all():
                raise ValueError(f"{name}: contains non-finite floats")
            f = np.ascontiguousarray(w, dtype=">f4")
            parts.append(pad32_bytes(f.tobytes()))
            recon = w.astype(np.float32)

        diff = w.astype(np.float32) - recon
        abs_e = float(np.max(np.abs(diff)))
        amax_w = float(np.max(np.abs(w)))
        rel_e = abs_e / max(amax_w, 1e-12)
        max_abs_err = max(max_abs_err, abs_e)
        max_rel_err = max(max_rel_err, rel_e)
        sum_sq_err += float(np.sum(diff.astype(np.float64) ** 2))
        sum_sq_ref += float(np.sum(w.astype(np.float64) ** 2))
        n_mats += 1

    push_mat("model.embed_tokens.weight", (vocab_size, d_model))

    for l in range(n_enc):
        p = f"model.encoder.layers.{l}.self_attn"
        push_mat(f"{p}.q_proj.weight", (q_dim, d_model))
        push_mat(f"{p}.k_proj.weight", (kv_dim, d_model))
        push_mat(f"{p}.v_proj.weight", (kv_dim, d_model))
        push_mat(f"{p}.out_proj.weight", (d_model, q_dim))

    for l in range(n_dec):
        ps = f"model.decoder.layers.{l}.self_attn"
        push_mat(f"{ps}.q_proj.weight", (q_dim, d_model))
        push_mat(f"{ps}.k_proj.weight", (kv_dim, d_model))
        push_mat(f"{ps}.v_proj.weight", (kv_dim, d_model))
        push_mat(f"{ps}.out_proj.weight", (d_model, q_dim))

        pc = f"model.decoder.layers.{l}.encoder_attn"
        push_mat(f"{pc}.q_proj.weight", (q_dim, d_model))
        push_mat(f"{pc}.k_proj.weight", (kv_dim, d_model))
        push_mat(f"{pc}.v_proj.weight", (kv_dim, d_model))
        push_mat(f"{pc}.out_proj.weight", (d_model, q_dim))

    if not tied:
        push_mat(lm_head_key, (vocab_size, d_model))

    if tokenizer is not None:
        parts.append(serialize_tokenizer_blob(tokenizer))

    blob = b"".join(parts)
    rms_rel_err = math.sqrt(sum_sq_err / max(sum_sq_ref, 1e-24))
    stats = {
        "bytes": len(blob),
        "mib": round(len(blob) / (1024.0 * 1024.0), 4),
        "sha256": hashlib.sha256(blob).hexdigest(),
        "bits": bits,
        "group_size": group_size,
        "tied_embeddings": tied,
        "has_tokenizer": tokenizer is not None,
        "num_matrices": n_mats,
        "max_abs_err": round(max_abs_err, 6),
        "max_rel_err": round(max_rel_err, 6),
        "rms_rel_err": round(rms_rel_err, 6),
    }
    return blob, stats


def parse_and_dequant_wnl1(blob: bytes) -> tuple[dict[str, Any], dict[str, np.ndarray], dict[str, Any] | None]:
    """Reference WNL1 reader + dequantizer for roundtrip verification."""
    if len(blob) < WNL_HDR_SIZE:
        raise ValueError("Truncated WNL1 header")
    hdr = struct.unpack_from(WNL_HDR_FMT, blob, 0)
    magic, ver, bits, gs, d_model, n_enc, n_dec, n_heads, n_kv, head_dim, vocab, max_seq, theta, eps, flags, crc = hdr
    if magic != WNL_MAGIC or ver != WNL_VERSION:
        raise ValueError(f"Bad WNL1 magic/ver: 0x{magic:08x} v{ver}")
    calc_crc = zlib.crc32(blob[:60]) & 0xFFFFFFFF
    if calc_crc != crc:
        raise ValueError(f"Header CRC32 mismatch: expected 0x{crc:08x}, got 0x{calc_crc:08x}")

    pos = WNL_HDR_SIZE

    def take_f32(n: int) -> np.ndarray:
        nonlocal pos
        end = pos + n * 4
        if end > len(blob):
            raise ValueError("Truncated f32 block")
        arr = np.frombuffer(blob[pos:end], dtype=">f4").astype(np.float32).copy()
        pos = align32(end)
        if pos > len(blob):
            raise ValueError("Truncated aligned f32 padding")
        return arr

    tensors: dict[str, np.ndarray] = {}
    for key, cnt in [
        ("enc_in_norm", n_enc * d_model),
        ("enc_q_norm", n_enc * head_dim),
        ("enc_k_norm", n_enc * head_dim),
        ("enc_attn_gate", n_enc),
        ("enc_final_norm", d_model),
        ("dec_in_norm", n_dec * d_model),
        ("dec_self_q_norm", n_dec * head_dim),
        ("dec_self_k_norm", n_dec * head_dim),
        ("dec_self_gate", n_dec),
        ("dec_cross_norm", n_dec * d_model),
        ("dec_cross_q_norm", n_dec * head_dim),
        ("dec_cross_k_norm", n_dec * head_dim),
        ("dec_cross_gate", n_dec),
        ("dec_final_norm", d_model),
    ]:
        tensors[key] = take_f32(cnt)

    def take_mat(rows: int, cols: int) -> np.ndarray:
        nonlocal pos
        n = rows * cols
        if bits == 32:
            return take_f32(n).reshape(rows, cols)
        if bits == 8:
            q_end = pos + n
            if q_end > len(blob):
                raise ValueError("Truncated WNL1 int8 matrix")
            q = np.frombuffer(blob[pos:q_end], dtype=np.int8).reshape(-1, gs).astype(np.float32)
            pos = align32(q_end)
        elif bits == 4:
            q_end = pos + n // 2
            if q_end > len(blob):
                raise ValueError("Truncated WNL1 int4 matrix")
            packed = np.frombuffer(blob[pos:q_end], dtype=np.uint8)
            pos = align32(q_end)
            hi = (((packed >> 4) ^ 8).astype(np.int16) - 8).astype(np.float32)
            lo = (((packed & 0x0F) ^ 8).astype(np.int16) - 8).astype(np.float32)
            q = np.empty((packed.size * 2,), dtype=np.float32)
            q[0::2] = hi
            q[1::2] = lo
            q = q.reshape(-1, gs)
        else:
            raise ValueError(f"Unsupported bits={bits}")
        if pos > len(blob):
            raise ValueError("Truncated matrix padding")
        s = take_f32(n // gs).reshape(-1, 1)
        return (q * s).reshape(rows, cols)

    q_dim = n_heads * head_dim
    kv_dim = n_kv * head_dim
    tensors["embed"] = take_mat(vocab, d_model)
    for l in range(n_enc):
        tensors[f"enc.{l}.wq"] = take_mat(q_dim, d_model)
        tensors[f"enc.{l}.wk"] = take_mat(kv_dim, d_model)
        tensors[f"enc.{l}.wv"] = take_mat(kv_dim, d_model)
        tensors[f"enc.{l}.wo"] = take_mat(d_model, q_dim)
    for l in range(n_dec):
        tensors[f"dec.{l}.swq"] = take_mat(q_dim, d_model)
        tensors[f"dec.{l}.swk"] = take_mat(kv_dim, d_model)
        tensors[f"dec.{l}.swv"] = take_mat(kv_dim, d_model)
        tensors[f"dec.{l}.swo"] = take_mat(d_model, q_dim)
        tensors[f"dec.{l}.cwq"] = take_mat(q_dim, d_model)
        tensors[f"dec.{l}.cwk"] = take_mat(kv_dim, d_model)
        tensors[f"dec.{l}.cwv"] = take_mat(kv_dim, d_model)
        tensors[f"dec.{l}.cwo"] = take_mat(d_model, q_dim)
    if (flags & WNL_FLAG_TIED_EMB) == 0:
        tensors["lm_head"] = take_mat(vocab, d_model)
    else:
        tensors["lm_head"] = tensors["embed"]

    tok_out = None
    if flags & WNL_FLAG_HAS_TOK:
        tok_hdr_sz = struct.calcsize(WNL_TOK_HDR_FMT)
        if pos + tok_hdr_sz > len(blob):
            raise ValueError("Truncated WNLT tokenizer header")
        tmagic, tvocab, pad_id, eos_id, bos_id, unk_id, dummy, bfb = struct.unpack_from(WNL_TOK_HDR_FMT, blob, pos)
        if tmagic != WNL_TOK_MAGIC or tvocab != vocab:
            raise ValueError("Invalid embedded WNLT tokenizer header")
        pos += tok_hdr_sz
        rec_sz = struct.calcsize(WNL_TOK_REC_FMT)
        pieces = []
        for _ in range(tvocab):
            if pos + rec_sz > len(blob):
                raise ValueError("Truncated WNLT piece record")
            score, ptype, slen = struct.unpack_from(WNL_TOK_REC_FMT, blob, pos)
            pos += rec_sz
            if pos + slen > len(blob):
                raise ValueError("Truncated WNLT piece bytes")
            piece = blob[pos : pos + slen].decode("utf-8")
            pos += slen
            pieces.append((piece, score, ptype))
        pos = align32(pos)
        tok_out = {
            "pieces": pieces,
            "pad_id": pad_id,
            "eos_id": eos_id,
            "bos_id": bos_id,
            "unk_id": unk_id,
            "add_dummy_prefix": bool(dummy),
            "byte_fallback": bool(bfb),
        }

    if pos != len(blob):
        raise ValueError(f"Trailing or mismatched bytes at end of WNL1: pos={pos}, len={len(blob)}")

    meta = {
        "bits": bits,
        "group_size": gs,
        "d_model": d_model,
        "n_enc": n_enc,
        "n_dec": n_dec,
        "n_heads": n_heads,
        "n_kv": n_kv,
        "head_dim": head_dim,
        "vocab": vocab,
        "max_seq": max_seq,
        "rope_theta": theta,
        "norm_eps": eps,
        "flags": flags,
    }
    return meta, tensors, tok_out


def _make_synthetic_safetensors(
    path: Path, cfg: dict[str, Any], seed: int = 1337, dtype: str = "BF16", untied: bool = False
) -> dict[str, np.ndarray]:
    rng = np.random.default_rng(seed)
    d = int(cfg["d_model"])
    n_enc = int(cfg["num_encoder_layers"])
    n_dec = int(cfg["num_decoder_layers"])
    nh = int(cfg["num_attention_heads"])
    nkv = int(cfg["num_key_value_heads"])
    hd = int(cfg.get("head_dim", d // nh))
    q_dim = nh * hd
    kv_dim = nkv * hd
    vocab = int(cfg["vocab_size"])

    def rand_arr(shape: tuple[int, ...], scale: float = 0.5) -> np.ndarray:
        raw_f = (rng.standard_normal(shape) * scale).astype(np.float32)
        if dtype == "BF16":
            f = raw_f.view(np.uint32)
            f = (f + 0x7FFF + ((f >> 16) & 1)) & 0xFFFF0000
            return f.view(np.float32)
        if dtype == "F16":
            return raw_f.astype(np.float16).astype(np.float32)
        return raw_f

    weights: dict[str, np.ndarray] = {}
    weights["model.embed_tokens.weight"] = rand_arr((vocab, d), 0.25)
    weights["lm_head.weight"] = rand_arr((vocab, d), 0.25) if untied else weights["model.embed_tokens.weight"].copy()
    weights["model.encoder.final_norm.weight"] = rand_arr((d,), 0.1)
    weights["model.decoder.norm.weight"] = rand_arr((d,), 0.1)

    for l in range(n_enc):
        p = f"model.encoder.layers.{l}"
        weights[f"{p}.input_layernorm.weight"] = rand_arr((d,), 0.1)
        weights[f"{p}.attn_gate"] = rand_arr((1,), 1.0)
        weights[f"{p}.self_attn.q_norm.weight"] = rand_arr((hd,), 0.1)
        weights[f"{p}.self_attn.k_norm.weight"] = rand_arr((hd,), 0.1)
        weights[f"{p}.self_attn.q_proj.weight"] = rand_arr((q_dim, d), 0.2)
        weights[f"{p}.self_attn.k_proj.weight"] = rand_arr((kv_dim, d), 0.2)
        weights[f"{p}.self_attn.v_proj.weight"] = rand_arr((kv_dim, d), 0.2)
        weights[f"{p}.self_attn.out_proj.weight"] = rand_arr((d, q_dim), 0.2)

    for l in range(n_dec):
        p = f"model.decoder.layers.{l}"
        weights[f"{p}.input_layernorm.weight"] = rand_arr((d,), 0.1)
        weights[f"{p}.self_attn_gate"] = rand_arr((1,), 1.0)
        weights[f"{p}.self_attn.q_norm.weight"] = rand_arr((hd,), 0.1)
        weights[f"{p}.self_attn.k_norm.weight"] = rand_arr((hd,), 0.1)
        weights[f"{p}.self_attn.q_proj.weight"] = rand_arr((q_dim, d), 0.2)
        weights[f"{p}.self_attn.k_proj.weight"] = rand_arr((kv_dim, d), 0.2)
        weights[f"{p}.self_attn.v_proj.weight"] = rand_arr((kv_dim, d), 0.2)
        weights[f"{p}.self_attn.out_proj.weight"] = rand_arr((d, q_dim), 0.2)

        weights[f"{p}.encoder_attn_layer_norm.weight"] = rand_arr((d,), 0.1)
        weights[f"{p}.cross_attn_gate"] = rand_arr((1,), 1.0)
        weights[f"{p}.encoder_attn.q_norm.weight"] = rand_arr((hd,), 0.1)
        weights[f"{p}.encoder_attn.k_norm.weight"] = rand_arr((hd,), 0.1)
        weights[f"{p}.encoder_attn.q_proj.weight"] = rand_arr((q_dim, d), 0.2)
        weights[f"{p}.encoder_attn.k_proj.weight"] = rand_arr((kv_dim, d), 0.2)
        weights[f"{p}.encoder_attn.v_proj.weight"] = rand_arr((kv_dim, d), 0.2)
        weights[f"{p}.encoder_attn.out_proj.weight"] = rand_arr((d, q_dim), 0.2)

    hdr_dict: dict[str, Any] = {"__metadata__": {"format": "pt"}}
    data_chunks: list[bytes] = []
    offset = 0
    for name in sorted(weights.keys()):
        arr = weights[name]
        if dtype == "BF16":
            b = (arr.view(np.uint32) >> 16).astype("<u2").tobytes()
        elif dtype == "F16":
            b = arr.astype("<f2").tobytes()
        else:
            b = arr.astype("<f4").tobytes()
        hdr_dict[name] = {"dtype": dtype, "shape": list(arr.shape), "data_offsets": [offset, offset + len(b)]}
        data_chunks.append(b)
        offset += len(b)

    hdr_bytes = json.dumps(hdr_dict, separators=(",", ":")).encode("utf-8")
    pad = (-len(hdr_bytes)) & 7
    hdr_bytes += b" " * pad
    path.write_bytes(struct.pack("<Q", len(hdr_bytes)) + hdr_bytes + b"".join(data_chunks))
    return weights


def _encode_varint(v: int) -> bytes:
    u = v & 0xFFFFFFFFFFFFFFFF
    out = bytearray()
    while True:
        b = u & 0x7F
        u >>= 7
        if u:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def _make_synthetic_sp_proto(path: Path) -> None:
    def field_ld(fn: int, payload: bytes) -> bytes:
        return _encode_varint((fn << 3) | 2) + _encode_varint(len(payload)) + payload

    def field_vi(fn: int, val: int) -> bytes:
        return _encode_varint((fn << 3) | 0) + _encode_varint(val)

    def piece_msg(text: str, score: float, ptype: int) -> bytes:
        return (
            field_ld(1, text.encode("utf-8"))
            + _encode_varint((2 << 3) | 5)
            + struct.pack("<f", score)
            + field_vi(3, ptype)
        )

    trainer = (
        field_vi(16, 1)
        + field_vi(40, 3)
        + field_vi(41, 2)
        + field_vi(42, 1)
        + field_vi(43, -1)  # test negative int32 varint
    )
    norm = field_vi(3, 0)  # add_dummy_prefix=False override
    parts = [
        field_ld(1, piece_msg("<unk>", 0.0, 2)),
        field_ld(1, piece_msg("</s>", 0.0, 3)),
        field_ld(1, piece_msg("<s>", 0.0, 3)),
        field_ld(1, piece_msg("<unused>", 0.0, 5)),
        field_ld(1, piece_msg("<0x41>", 0.0, 6)),
        field_ld(2, trainer),
        field_ld(3, norm),
    ]
    path.write_bytes(b"".join(parts))


def run_selftest() -> int:
    cfg = {
        "d_model": 64,
        "num_encoder_layers": 3,  # asymmetric n_enc != n_dec
        "num_decoder_layers": 2,
        "num_attention_heads": 4,
        "num_key_value_heads": 2,
        "head_dim": 16,
        "vocab_size": 128,
        "max_position_embeddings": 256,
        "rope_theta": 10000.0,
        "rms_norm_eps": 1e-6,
    }
    syn_pieces = [
        ("<pad>", 0.0, TK_CONTROL),
        ("</s>", 0.0, TK_CONTROL),
        ("<s>", 0.0, TK_CONTROL),
        ("<unk>", 0.0, TK_UNKNOWN),
        ("<tool_call>", 0.0, TK_USER_DEFINED),
        ("<tools>", 0.0, TK_USER_DEFINED),
    ]
    for i in range(6, 128):
        syn_pieces.append((f"p{i}", -float(i), TK_NORMAL))
    syn_tok = {
        "pieces": syn_pieces,
        "pad_id": -1,
        "eos_id": 1,
        "bos_id": 2,
        "unk_id": 3,
        "add_dummy_prefix": True,
        "byte_fallback": True,
    }

    # Verify exact int4 nibble packing order: [-7, +7] -> hi=0x9, lo=0x7 -> 0x97
    test_vec = np.zeros((32,), dtype=np.float32)
    test_vec[0] = -7.0
    test_vec[1] = 7.0
    qb_t, _, recon_t = quantize_group_q4(test_vec, 32)
    assert qb_t[0] == 0x97, f"Expected nibble byte 0x97, got 0x{qb_t[0]:02x}"
    assert np.allclose(recon_t[:2], [-7.0, 7.0], atol=1e-5)

    # Verify all-zero quantization group produces zero scales without RuntimeWarning
    z_qb, z_sb, z_rec = quantize_group_q4(np.zeros((32,), dtype=np.float32), 32)
    assert z_qb == b"\x00" * 32 and z_sb == b"\x00" * 32 and np.all(z_rec == 0.0)

    with tempfile.TemporaryDirectory() as td:
        td_p = Path(td)
        # Protobuf SentencePiece negative varint + UNUSED + normalizer test
        sp_path = td_p / "sp.model"
        _make_synthetic_sp_proto(sp_path)
        sp_tok = load_sentencepiece_proto(sp_path)
        assert sp_tok["pad_id"] == -1 and sp_tok["eos_id"] == 1 and sp_tok["bos_id"] == 2 and sp_tok["unk_id"] == 3
        assert sp_tok["add_dummy_prefix"] is False and sp_tok["byte_fallback"] is True
        assert sp_tok["pieces"][3][2] == TK_CONTROL and sp_tok["pieces"][4][2] == TK_BYTE

        for dt in ("BF16", "F16", "F32"):
            st_path = td_p / f"synth_{dt}.safetensors"
            ref = _make_synthetic_safetensors(st_path, cfg, dtype=dt)
            loaded, _ = read_safetensors_as_f32(st_path)
            assert len(loaded) == len(ref)
            for k in ref:
                assert np.array_equal(loaded[k], ref[k]), f"{dt} safetensors roundtrip mismatch on {k}"

        st_path = td_p / "synth.safetensors"
        loaded, _ = read_safetensors_as_f32(td_p / "synth_BF16.safetensors")

        for bits, max_rel_limit in ((8, 0.02), (4, 0.12), (32, 1e-6)):
            blob, stats = build_wnl1_bytes(cfg, loaded, bits=bits, group_size=32, tokenizer=syn_tok)
            assert stats["tied_embeddings"] is True
            assert stats["max_rel_err"] < max_rel_limit, f"bits={bits} max_rel_err={stats['max_rel_err']}"

            meta, parsed, parsed_tok = parse_and_dequant_wnl1(blob)
            assert meta["bits"] == bits and meta["n_enc"] == 3 and meta["n_dec"] == 2
            assert parsed_tok is not None and parsed_tok["pad_id"] == -1
            assert parsed_tok["pieces"][4] == ("<tool_call>", 0.0, TK_USER_DEFINED)

            w_ref = loaded["model.encoder.layers.0.self_attn.q_proj.weight"]
            w_got = parsed["enc.0.wq"]
            rel = float(np.max(np.abs(w_ref - w_got))) / float(np.max(np.abs(w_ref)))
            assert rel < max_rel_limit
            assert np.array_equal(parsed["lm_head"], parsed["embed"])

            corrupted = bytearray(blob)
            corrupted[4] ^= 0x01
            corrupt_caught = False
            try:
                parse_and_dequant_wnl1(bytes(corrupted))
            except ValueError:
                corrupt_caught = True
            assert corrupt_caught

        # Untied + no-tokenizer + missing lm_head fallback check
        loaded_no_lm = {k: v for k, v in loaded.items() if k != "lm_head.weight"}
        blob_u, stats_u = build_wnl1_bytes(cfg, loaded_no_lm, bits=8, group_size=32, tokenizer=None, force_untied=True)
        assert stats_u["tied_embeddings"] is False and stats_u["has_tokenizer"] is False
        _, parsed_u, tok_u = parse_and_dequant_wnl1(blob_u)
        assert tok_u is None and "lm_head" in parsed_u

    print("SELFTEST PASS: WNL1 int8/int4/fp32, tied/untied, SP proto (-1 varint), CRC32, WNLT_tok=OK")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--model-dir", type=Path, help="Path to Cactus-Compute/needle snapshot directory")
    ap.add_argument("--bits", type=int, choices=[4, 8, 32], default=8)
    ap.add_argument("--group-size", type=int, default=32)
    ap.add_argument("--max-seq-len", type=int, default=1024)
    ap.add_argument("--untied", action="store_true")
    ap.add_argument("--out", type=Path)
    args = ap.parse_args()

    if args.selftest:
        return run_selftest()

    if not args.model_dir or not args.out:
        ap.error("--model-dir and --out are required unless --selftest is given")
    if args.group_size <= 0:
        ap.error("--group-size must be > 0")
    if args.max_seq_len <= 0:
        ap.error("--max-seq-len must be > 0")

    cfg_path = args.model_dir / "config.json"
    st_path = args.model_dir / "model.safetensors"
    tok_path = args.model_dir / "tokenizer.model"

    if not cfg_path.is_file() or not st_path.is_file():
        print(f"ERROR: missing config.json or model.safetensors in {args.model_dir}", file=sys.stderr)
        return 1

    cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
    cfg["max_position_embeddings"] = args.max_seq_len
    weights, _ = read_safetensors_as_f32(st_path)
    if tok_path.is_file():
        tok = load_sentencepiece_proto(tok_path)
    else:
        print(f"WARNING: {tok_path} not found; exporting WNL1 without embedded WNLT tokenizer", file=sys.stderr)
        tok = None

    blob, stats = build_wnl1_bytes(
        cfg,
        weights,
        bits=args.bits,
        group_size=args.group_size,
        tokenizer=tok,
        force_untied=args.untied,
    )
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(blob)

    print(
        f"EXPORTED {args.out}: bits={stats['bits']} gs={stats['group_size']} "
        f"bytes={stats['bytes']} ({stats['mib']:.3f} MiB) sha256={stats['sha256']} "
        f"tied={stats['tied_embeddings']} tok={stats['has_tokenizer']} "
        f"max_rel_err={stats['max_rel_err']:.5f} rms_rel_err={stats['rms_rel_err']:.5f}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
