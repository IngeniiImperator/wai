#!/usr/bin/env python3
"""cactus-bridge: WMSH TCP daemon serving Whistle ASR, Mirage VLM/OCR, and Needle 3 tool calls.

Speaks the big-endian WMSH framing from wii-mesh-worker/include/mesh_proto.h so a Wii (or any
WMSH client) can offload opcodes 8, 9, and 10 to a Linux host or the Dory ARM64 container.

Usage:
  cactus_bridge.py --host 0.0.0.0 --port 4310 --allow <WII_LAN_IP>
  cactus_bridge.py --ping 127.0.0.1:4310
  cactus_bridge.py --selftest        (offline, mock engines)
  cactus_bridge.py --selftest-live   (real cactus-compute==4.0.0 models over loopback)

Copyright (c) 2026 Syntaxis (Wai Project).
SPDX-License-Identifier: MIT AND Apache-2.0
Note: ladder_layer_order() is adapted from cactus-compute 4.0.0 (Cactus Compute, Inc., Apache-2.0;
see cactus/LICENSE-APACHE-2.0). Modified by Syntaxis to run standalone without importing cactus.
"""
from __future__ import annotations

import argparse
import ipaddress
import json
import math
import os
import random
import signal
import socket
import statistics
import struct
import sys
import tempfile
import threading
import time
import traceback
import zlib
from collections import OrderedDict
from pathlib import Path
from typing import Any, Callable

for _k, _v in (
    ("CACTUS_TELEMETRY", "0"),
    ("NEEDLE_TELEMETRY", "0"),
    ("DO_NOT_TRACK", "1"),
    ("HF_HUB_DISABLE_TELEMETRY", "1"),
    ("HF_XET_TELEMETRY_ENABLED", "0"),
):
    os.environ[_k] = _v

import numpy as np

HERE = Path(__file__).resolve().parent

# ---------------------------------------------------------------- WMSH protocol (mirrors mesh_proto.h)
MAGIC = 0x574D5348
HDR = struct.Struct(">IHHIII")
ASR_HDR = struct.Struct(">IHH")
VLM_HDR = struct.Struct(">HHHH")
HELLO = struct.Struct(">IIIIIHHII")
PROTO_VER = 1
NIC_POSIX = 0
MAX_PAYLOAD = 65536
DEFAULT_PORT = 4310

OP_HELLO, OP_PING, OP_ASR, OP_VLM, OP_TOOL = 1, 6, 8, 9, 10
FLAG_CONT, FLAG_END, FLAG_PCM_BE, FLAG_ERR = 0x0020, 0x0040, 0x0080, 0x8000
IMG_PNG, IMG_RGB24 = 1, 2
VLM_OCR, VLM_SCENE, VLM_SKETCH = 1, 2, 3

# ---------------------------------------------------------------- limits
STREAM_CAPS = {OP_ASR: 320_000, OP_VLM: 524_288}
MAX_STREAMS = 4
STREAM_TTL_S = 60.0
MAX_CONNS = 32
IDLE_TIMEOUT_S = 300.0
FRAME_TIMEOUT_S = 15.0
MAX_JSON = 60_000
MAX_IMG_DIM = 2048
SAMPLE_RATE = 16_000
NEEDLE_LAYERS = (2, 4, 6, 10, 16, 20)
NEEDLE_POOL_MAX = 6
SKETCH_DARK_MEAN = 80.0
SKETCH_LETTER_PX = 32  # Mirage OCR expects document-sized text; canvas-sized letters read as nothing


class BridgeError(Exception):
    """Client-caused failure whose message is safe to return on the wire."""


def log(msg: str) -> None:
    print(f"[cactus-bridge] {msg}", file=sys.stderr, flush=True)


# ---------------------------------------------------------------- JSON replies
def encode_json(obj: dict[str, Any]) -> bytes:
    return json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8", "replace")


def encode_json_capped(obj: dict[str, Any], shrink: tuple[str, ...]) -> bytes:
    """Serialize to <= MAX_JSON bytes, halving the named str/list fields in order as needed."""
    out = encode_json(obj)
    for key in shrink:
        while len(out) > MAX_JSON and obj[key]:
            obj[key] = obj[key][: len(obj[key]) // 2]
            out = encode_json(obj)
    if len(out) > MAX_JSON:
        raise BridgeError("result exceeds reply limit")
    return out


def error_json(msg: str) -> bytes:
    return encode_json({"ok": False, "error": msg[:500]})


# ---------------------------------------------------------------- audio
def decode_pcm16(data: bytes, rate: int, channels: int, bits: int, big_endian: bool) -> np.ndarray:
    """s16le/s16be PCM to 16 kHz mono float32 in [-1, 1]."""
    if bits != 16:
        raise BridgeError(f"unsupported bits={bits} (need 16)")
    if channels not in (1, 2):
        raise BridgeError(f"unsupported channels={channels} (need 1 or 2)")
    if not 8000 <= rate <= 48000:
        raise BridgeError(f"unsupported sample_rate_hz={rate} (need 8000..48000)")
    if not data or len(data) % (2 * channels):
        raise BridgeError("PCM is empty or not a whole number of frames")
    pcm = np.frombuffer(data, dtype=">i2" if big_endian else "<i2").astype(np.float32) / 32768.0
    if channels == 2:
        pcm = pcm.reshape(-1, 2).mean(axis=1)
    if rate != SAMPLE_RATE:
        n = max(1, len(pcm) * SAMPLE_RATE // rate)
        pcm = np.interp(np.arange(n) * (rate / SAMPLE_RATE), np.arange(len(pcm)), pcm)
    return np.ascontiguousarray(pcm, dtype=np.float32)


# ---------------------------------------------------------------- PNG (numpy + zlib, no Pillow)
def _png_unfilter(raw: np.ndarray, bpp: int) -> np.ndarray:
    """Undo PNG row filters. raw is (H, 1 + stride) uint8 with the filter type in column 0."""
    filt, body = raw[:, 0].astype(np.int32), raw[:, 1:]
    mx = int(filt.max())
    if mx > 4:
        raise BridgeError("bad PNG filter type")
    if mx == 0:
        return body.copy()
    h, stride = body.shape
    cols = stride // bpp
    # Fast low-memory path for filter types 0 (None), 1 (Sub), and 2 (Up), which cover Wii and standard PNGs.
    if mx <= 2:
        out = np.empty((h, stride), dtype=np.uint8)
        prev = np.zeros(stride, dtype=np.uint16)
        for y in range(h):
            ft = int(filt[y])
            row = body[y]
            if ft == 0:
                cur = row
            elif ft == 1:
                cur = (np.cumsum(row.reshape(cols, bpp), axis=0, dtype=np.uint32) & 0xFF).astype(np.uint8).reshape(stride)
            else:
                cur = ((row.astype(np.uint16) + prev) & 0xFF).astype(np.uint8)
            out[y] = cur
            prev = cur.astype(np.uint16)
        return out
    src = body.reshape(h, cols, bpp).astype(np.int16)
    out16 = np.zeros((h + 1, cols + 1, bpp), dtype=np.int16)
    for d in range(h + cols - 1):
        ys = np.arange(max(0, d - cols + 1), min(h, d + 1))
        xs = d - ys
        a, b, c = out16[ys + 1, xs], out16[ys, xs + 1], out16[ys, xs]
        pa, pb, pc = np.abs(b - c), np.abs(a - c), np.abs(a + b - 2 * c)
        paeth = np.where((pa <= pb) & (pa <= pc), a, np.where(pb <= pc, b, c))
        ft = filt[ys][:, None]
        pred = np.where(ft == 0, 0, np.where(ft == 1, a, np.where(ft == 2, b, np.where(ft == 3, (a + b) >> 1, paeth))))
        out16[ys + 1, xs + 1] = (src[ys, xs] + pred) & 0xFF
    return out16[1:, 1:].reshape(h, stride).astype(np.uint8)


def _over_white(rgb: np.ndarray, alpha: np.ndarray) -> np.ndarray:
    a = alpha[..., None].astype(np.uint32)
    return ((rgb.astype(np.uint32) * a + 255 * (255 - a) + 127) // 255).astype(np.uint8)


def decode_png(data: bytes, expected_size: tuple[int, int] | None = None) -> np.ndarray:
    """Non-interlaced PNG to (H, W, 3) uint8. 1/2/4/8-bit gray and palette, 8-bit GA/RGB/RGBA."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise BridgeError("not a PNG")
    pos, ihdr, plte, trns, idat, ended = 8, None, None, b"", [], False
    while pos + 12 <= len(data) and not ended:
        n, tag = struct.unpack_from(">I4s", data, pos)
        if n > len(data) - pos - 12:
            raise BridgeError("truncated PNG chunk")
        body = data[pos + 8 : pos + 8 + n]
        if struct.unpack_from(">I", data, pos + 8 + n)[0] != zlib.crc32(tag + body):
            raise BridgeError("PNG chunk CRC mismatch")
        pos += 12 + n
        if ihdr is None:
            if tag != b"IHDR" or n != 13:
                raise BridgeError("PNG IHDR missing")
            ihdr = struct.unpack(">IIBBBBB", body)
        elif tag == b"PLTE":
            if n == 0 or n % 3 or n > 768:
                raise BridgeError("bad PNG palette")
            plte = np.frombuffer(body, np.uint8).reshape(-1, 3)
        elif tag == b"tRNS":
            trns = body
        elif tag == b"IDAT":
            idat.append(body)
        elif tag == b"IEND":
            ended = True
    if ihdr is None or not ended:
        raise BridgeError("truncated PNG")

    w, h, depth, color, comp, fmethod, interlace = ihdr
    if not (0 < w <= MAX_IMG_DIM and 0 < h <= MAX_IMG_DIM):
        raise BridgeError(f"PNG dimensions out of range (max {MAX_IMG_DIM})")
    if expected_size is not None and (w, h) != expected_size:
        raise BridgeError("PNG dimensions do not match MeshVlmHdr")
    chans = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color)
    if chans is None or comp or fmethod or interlace or not (
        depth == 8 or (depth in (1, 2, 4) and color in (0, 3))
    ):
        raise BridgeError(f"unsupported PNG (depth={depth} color={color} interlace={interlace})")
    if color == 3 and plte is None:
        raise BridgeError("PNG palette missing")

    stride = (w * chans * depth + 7) // 8
    want = h * (stride + 1)
    try:
        dec = zlib.decompressobj()
        raw = dec.decompress(b"".join(idat), want + 1)  # bounded: no zip bombs
        if not dec.eof:
            raw += dec.decompress(b"", 1)
        if dec.eof:
            dec.flush()
    except zlib.error as exc:
        raise BridgeError("corrupt PNG data") from exc
    if len(raw) != want or not dec.eof or dec.unused_data:
        raise BridgeError("PNG data length mismatch")
    rows = _png_unfilter(np.frombuffer(raw, np.uint8).reshape(h, stride + 1), chans)
    if depth < 8:
        shifts = np.arange(8 - depth, -1, -depth, dtype=np.uint8)
        rows = ((rows[:, :, None] >> shifts) & ((1 << depth) - 1)).reshape(h, -1)[:, :w]

    if color == 3:
        if rows.max() >= len(plte):
            raise BridgeError("PNG palette index out of range")
        rgb = plte[rows]
        if trns:
            alpha = np.full(256, 255, np.uint8)
            alpha[: min(256, len(trns))] = np.frombuffer(trns[:256], np.uint8)
            rgb = _over_white(rgb, alpha[rows])
        return rgb
    px = rows.reshape(h, w, chans)
    if color == 2:
        return px
    if color == 6:
        return _over_white(px[..., :3], px[..., 3])
    gray = np.repeat(px[..., :1] * np.uint8(255 // ((1 << depth) - 1)), 3, axis=2)
    return _over_white(gray, px[..., 1]) if color == 4 else gray


def decode_image(data: bytes, width: int, height: int, fmt: int) -> np.ndarray:
    if not (0 < width <= MAX_IMG_DIM and 0 < height <= MAX_IMG_DIM):
        raise BridgeError(f"image dimensions out of range (max {MAX_IMG_DIM})")
    if fmt == IMG_RGB24:
        if len(data) != width * height * 3:
            raise BridgeError("RGB24 length must be width * height * 3")
        return np.frombuffer(data, np.uint8).reshape(height, width, 3)
    if fmt == IMG_PNG:
        return decode_png(data, expected_size=(width, height))
    raise BridgeError(f"unsupported image fmt={fmt}")


def normalize_sketch(rgb: np.ndarray) -> np.ndarray:
    """Dark-background sketches become dark-ink-on-light, where Mirage OCR recall is higher."""
    return 255 - rgb if rgb.mean() < SKETCH_DARK_MEAN else rgb


def _stroke_heights(ink: np.ndarray) -> list[int]:
    """Heights of the 8-connected ink shapes, found by joining horizontal runs row by row."""
    if int(np.count_nonzero(np.diff(ink.astype(np.int8), axis=1))) > 50_000:
        return []  # high-frequency stipple/noise is not large-letter handwriting
    parent: list[int] = []
    top: list[int] = []
    bottom: list[int] = []

    def find(i: int) -> int:
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i

    prev: list[tuple[int, int, int]] = []
    for y in range(ink.shape[0]):
        edges = np.flatnonzero(np.diff(ink[y].astype(np.int8), prepend=0, append=0))
        row, first = [], 0
        for a, b in zip(edges[::2].tolist(), edges[1::2].tolist()):
            label = -1
            while first < len(prev) and prev[first][1] < a:  # both rows are sorted, so one sweep is enough
                first += 1
            for k in range(first, len(prev)):
                pa, _pb, pl = prev[k]
                if pa > b:
                    break
                root = find(pl)
                if label < 0:
                    label = root
                elif root != label:
                    parent[root] = label
                    top[label] = min(top[label], top[root])
            if label < 0:
                label = len(parent)
                parent.append(label)
                top.append(y)
                bottom.append(y)
            bottom[label] = y
            row.append((a, b, label))
        prev = row
    return [bottom[i] - top[i] + 1 for i in range(len(parent)) if parent[i] == i]


def shrink_handwriting(rgb: np.ndarray) -> np.ndarray | None:
    """Dark-on-light sketch scaled so its letters are SKETCH_LETTER_PX tall, or None when they are small already."""
    gray = rgb.mean(axis=2)
    ink = gray < np.median(gray) - 60
    tall = sorted(h for h in _stroke_heights(ink) if h >= 12)  # dots and specks say nothing about letter size
    if not tall:
        return None
    letter = tall[len(tall) * 6 // 10]
    if letter <= SKETCH_LETTER_PX * 5 // 4:
        return None
    h, w = gray.shape
    f = SKETCH_LETTER_PX / letter
    nh, nw = max(1, round(h * f)), max(1, round(w * f))
    ys, xs = np.linspace(0, h, nh + 1).astype(int), np.linspace(0, w, nw + 1).astype(int)
    area = np.pad(ink.astype(np.float64), ((1, 0), (1, 0))).cumsum(0).cumsum(1)[np.ix_(ys, xs)]
    cover = np.diff(np.diff(area, axis=0), axis=1) / np.outer(np.diff(ys), np.diff(xs))
    out = np.full((h, w), 255, np.uint8)
    y0, x0 = (h - nh) // 2, (w - nw) // 2
    out[y0:y0 + nh, x0:x0 + nw] = 255 - np.minimum(1.0, cover * 1.5) * 255  # thin strokes stay dark
    return np.repeat(out[..., None], 3, axis=2)


# ---------------------------------------------------------------- Needle 3 .cact depth slicer
# Self-contained copy of the lossless slicer in host_bench/bench_cactus_host.py.
CACT_TAG_V3 = 0x05E12A84
CACT_HDR = struct.Struct("<48If")
CACT_REC = struct.Struct("<BBHIIIIQQII")
CACT_FP16, CACT_CQ, CACT_RAW = 1, 3, 4


def _align64(n: int) -> int:
    return (n + 63) & ~63


# Adapted from cactus-compute 4.0.0, cactus/model/config.py (Apache-2.0, see cactus/LICENSE-APACHE-2.0).
def ladder_layer_order(num_layers: int) -> list[int]:
    order = [0, num_layers - 1]
    while len(order) < num_layers:
        s = sorted(order)
        left, right = max(
            ((l, r) for l, r in zip(s, s[1:]) if r - l > 1), key=lambda p: (p[1] - p[0], -p[0])
        )
        order.append((left + right) // 2)
    return order


def _slice_cq_rows(blob: bytes, rows: int, in_dim: int, gs: int, bits: int, keep: list[int]) -> bytes:
    pad = ((in_dim + gs - 1) // gs) * gs
    idx_b, norm_b = pad * bits // 8, pad // gs * 2
    if len(blob) != rows * (idx_b + norm_b):
        raise ValueError("CQ blob length mismatch")
    base = rows * idx_b
    return b"".join(blob[r * idx_b : (r + 1) * idx_b] for r in keep) + b"".join(
        blob[base + r * norm_b : base + (r + 1) * norm_b] for r in keep
    )


def _slice_fp16(blob: bytes, shape: tuple[int, ...], axis: int, keep: list[int]) -> bytes:
    return np.take(np.frombuffer(blob, "<u2").reshape(shape), keep, axis=axis).tobytes()


def slice_needle3_cact(src: Path, dst: Path, depth: int) -> Path:
    """Losslessly slice a Needle 3 v3 .cact archive to `depth` layers (atomic write)."""
    raw = src.read_bytes()
    hdr = list(CACT_HDR.unpack_from(raw, 0))
    n_tensors, cb_len, layers = hdr[1], hdr[2], hdr[10]
    if hdr[0] != CACT_TAG_V3 or not 2 <= depth < layers:
        raise ValueError(f"cannot slice .cact tag=0x{hdr[0]:08x} layers={layers} to {depth}")
    rec_off = CACT_HDR.size + cb_len * 4
    recs = [CACT_REC.unpack_from(raw, rec_off + i * CACT_REC.size) for i in range(n_tensors)]

    def blob(i: int) -> bytes:
        return raw[recs[i][7] : recs[i][7] + recs[i][8]]

    per_layer = 27 if hdr[19] > 0 else 24
    sites = hdr[32 : 32 + hdr[31]]
    mhc = 1 + layers * per_layer
    hada = mhc + 9
    engram = hada + 2
    final_norm = engram + len(sites) * 4
    manifest = final_norm + 1
    if recs[-1][0] != CACT_RAW or recs[manifest][0] != CACT_FP16 or recs[manifest][3] != 1:
        raise ValueError("unexpected needle3.cact tail layout")

    keep = sorted(ladder_layer_order(layers)[:depth])
    remap = {old: new for new, old in enumerate(keep)}
    mask = hdr[17] | (hdr[18] << 32)
    new_mask = sum(1 << new for old, new in remap.items() if (mask >> old) & 1)
    hdr[17], hdr[18] = new_mask & 0xFFFFFFFF, new_mask >> 32
    new_sites = [remap[s] for s in sites if s in remap]
    hdr[31] = len(new_sites)
    hdr[32:48] = new_sites + [0] * (16 - len(new_sites))
    hdr[10] = depth

    entries: list[tuple[list[Any], bytes]] = []

    def copy(*idx: int) -> None:
        entries.extend((list(recs[i]), blob(i)) for i in idx)

    copy(0)
    for old in keep:
        copy(*range(1 + old * per_layer, 1 + (old + 1) * per_layer))
    for i in range(mhc, hada):
        rec = list(recs[i])
        if rec[0] == CACT_FP16:
            data, rec[3] = _slice_fp16(blob(i), tuple(rec[3 : 3 + rec[1]]), 0, keep), depth
        elif rec[0] == CACT_CQ:
            per = rec[3] // layers
            rows = [old * per + r for old in keep for r in range(per)]
            data, rec[3] = _slice_cq_rows(blob(i), rec[3], rec[4], rec[9], rec[10], rows), depth * per
        else:
            raise ValueError("unexpected mHC dtype")
        entries.append((rec, data))
    copy(hada, hada + 1)
    for si, old in enumerate(sites):
        if old in remap:
            copy(*range(engram + si * 4, engram + si * 4 + 4))
    copy(final_norm, manifest)

    probe_rows = [0] + [1 + old for old in keep]
    if (n_tensors - 2 - manifest) % 6:
        raise ValueError("unexpected probe head tensor count")
    for hb in range(manifest + 1, n_tensors - 1, 6):
        rec = list(recs[hb])
        k = rec[3] // (layers + 1)
        rows = [r * k + p for r in probe_rows for p in range(k)]
        data = _slice_cq_rows(blob(hb), rec[3], rec[4], rec[9], rec[10], rows)
        rec[3] = (depth + 1) * k
        entries.append((rec, data))
        rec = list(recs[hb + 1])
        data, rec[3] = _slice_fp16(blob(hb + 1), (rec[3], rec[4]), 0, probe_rows), depth + 1
        entries.append((rec, data))
        copy(hb + 2)
        rec = list(recs[hb + 3])
        data, rec[4] = _slice_fp16(blob(hb + 3), (rec[3], rec[4], rec[5]), 1, probe_rows), depth + 1
        entries.append((rec, data))
        copy(hb + 4, hb + 5)
    copy(n_tensors - 1)

    hdr[1] = len(entries)
    cur = _align64(rec_off + len(entries) * CACT_REC.size)
    for rec, data in entries:
        rec[7], rec[8] = cur, len(data)
        cur = _align64(cur + len(data))
    out = bytearray(cur)
    CACT_HDR.pack_into(out, 0, *hdr)
    out[CACT_HDR.size : rec_off] = raw[CACT_HDR.size : rec_off]
    for i, (rec, data) in enumerate(entries):
        CACT_REC.pack_into(out, rec_off + i * CACT_REC.size, *rec)
        out[rec[7] : rec[7] + len(data)] = data

    dst.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=".slice-", dir=dst.parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(out)
        os.replace(tmp, dst)
    except BaseException:
        os.unlink(tmp)
        raise
    return dst


# ---------------------------------------------------------------- engines
def setup_env(cache_dir: str | None = None) -> Path:
    """Telemetry off, and pin the model cache before cactus is imported."""
    bench_cache = HERE.parent / "host_bench" / ".cache"
    if cache_dir:
        root = Path(cache_dir).resolve()
    elif bench_cache.is_dir():
        root = bench_cache
    else:
        root = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache")
    os.environ["CACTUS_TELEMETRY"] = "0"
    os.environ["NEEDLE_TELEMETRY"] = "0"
    os.environ["DO_NOT_TRACK"] = "1"
    os.environ["HF_HUB_DISABLE_TELEMETRY"] = "1"
    os.environ["HF_XET_TELEMETRY_ENABLED"] = "0"
    os.environ["XDG_CACHE_HOME"] = str(root)
    os.environ["HF_HOME"] = str(root / "hf")
    return root


class LruPool:
    """Bounded LRU of closeable workers. Callers must hold the inference lock."""

    def __init__(self, cap: int, factory: Callable[..., Any]) -> None:
        self.cap, self.factory = cap, factory
        self.items: OrderedDict[Any, Any] = OrderedDict()

    def get(self, key: Any, *args: Any) -> Any:
        if key in self.items:
            self.items.move_to_end(key)
            return self.items[key]
        while len(self.items) >= self.cap:
            self.items.popitem(last=False)[1].close()
        worker = self.items[key] = self.factory(key, *args)
        return worker

    def drop(self, key: Any) -> None:
        worker = self.items.pop(key, None)
        if worker is not None:
            worker.close()

    def close(self) -> None:
        while self.items:
            self.items.popitem()[1].close()


def pool_key(layers: int, tools: list[dict[str, Any]]) -> tuple[int, str]:
    return layers, json.dumps(tools, sort_keys=True, separators=(",", ":"))


class CactusEngines:
    """Real cactus-compute engines. Every method must run under Bridge.infer_lock."""

    def __init__(self, cache_root: Path) -> None:
        self.cache_root = cache_root
        self._whistle: Any = None
        self._mirage: Any = None
        self._closed = False
        self.pool = LruPool(NEEDLE_POOL_MAX, self._new_needle)

    def _check_open(self) -> None:
        if self._closed:
            raise BridgeError("bridge is shutting down")

    def preload(self) -> None:
        import cactus

        self._check_open()
        self._whistle = self._whistle or cactus.Whistle()
        self._mirage = self._mirage or cactus.Mirage()
        self._needle_weights(10)

    def _cached_needle3(self) -> Path | None:
        env = os.environ.get("CACTUS_NEEDLE_WEIGHTS")
        if env and Path(env).is_file():
            return Path(env)
        hits = sorted((self.cache_root / "cactus" / "models" / "needle3").glob("*/needle3.cact"))
        return hits[-1] if hits else None

    def _needle_weights(self, layers: int) -> Path:
        dst = self.cache_root / "slices" / f"needle3_{layers}L.cact"
        if layers != 20 and dst.is_file():
            return dst
        base = self._cached_needle3()
        if base is None:
            from cactus.agent import fetch

            base = Path(fetch.fetch_weights(3))
        return base if layers == 20 else slice_needle3_cact(base, dst, layers)

    def _new_needle(self, key: tuple[int, str], tools: list[dict[str, Any]]) -> Any:
        import cactus

        self._check_open()
        # Pass the client's own key order: Needle 3 is sensitive to it (name before description
        # scores higher), so the sorted canonical form is only used as the pool key.
        return cactus.Needle(tools=tools, weights=str(self._needle_weights(key[0])), auto_date=False, stateless=True)

    def transcribe(self, pcm: np.ndarray) -> dict[str, Any]:
        self._check_open()
        if self._whistle is None:
            import cactus

            self._whistle = cactus.Whistle()
        return self._whistle.transcribe(pcm, language="en")

    def describe(self, rgb: np.ndarray) -> dict[str, Any]:
        self._check_open()
        if self._mirage is None:
            import cactus

            self._mirage = cactus.Mirage()
        return self._mirage.describe(rgb)

    def complete(self, layers: int, tools: list[dict[str, Any]], prompt: str, max_new_tokens: int) -> dict[str, Any]:
        self._check_open()
        key = pool_key(layers, tools)
        try:
            return self.pool.get(key, tools).complete(prompt, max_new_tokens=max_new_tokens)
        except Exception:
            self.pool.drop(key)  # a failed worker process is not reusable
            raise

    def close(self) -> None:
        self._closed = True
        self.pool.close()


def mem_available_bytes() -> int:
    try:
        for line in Path("/proc/meminfo").read_text().splitlines():
            if line.startswith("MemAvailable:"):
                return min(int(line.split()[1]) * 1024, 0xFFFFFFFF)
    except (OSError, ValueError):
        pass
    return 0


# ---------------------------------------------------------------- daemon
class Stream:
    __slots__ = ("sub", "flags", "data", "next_seq", "touched")

    def __init__(self, sub: bytes, flags: int, data: bytes) -> None:
        self.sub, self.flags, self.data = sub, flags, bytearray(data)
        self.next_seq, self.touched = 1, time.monotonic()


def _recv_exact(sock: socket.socket, n: int, deadline: float) -> bytes | None:
    """Exactly n bytes, or None on EOF. The deadline covers the whole read, so slow drips fail too."""
    buf = bytearray(n)
    view, got = memoryview(buf), 0
    while got < n:
        left = deadline - time.monotonic()
        if left <= 0:
            raise TimeoutError
        sock.settimeout(left)
        r = sock.recv_into(view[got:])
        if r == 0:
            return None
        got += r
    return bytes(buf)


def _num(req: dict[str, Any], key: str, default: Any, lo: float, hi: float, kinds: tuple[type, ...]) -> Any:
    v = req.get(key, default)
    if isinstance(v, bool) or not isinstance(v, kinds) or not lo <= v <= hi:
        raise BridgeError(f"{key} must be a number in [{lo}, {hi}]")
    return v


def _norm_ip(raw: str) -> str:
    ip = ipaddress.ip_address(raw.strip().split("%", 1)[0])
    if isinstance(ip, ipaddress.IPv6Address) and ip.ipv4_mapped is not None:
        ip = ip.ipv4_mapped
    return str(ip)


def _safe_score(obj: dict[str, Any]) -> float:
    try:
        v = float(obj.get("score") or 0.0)
    except (TypeError, ValueError):
        return 0.0
    return v if math.isfinite(v) else 0.0


class Bridge:
    def __init__(self, engines: Any, host: str, port: int, *,
                 idle_timeout: float = IDLE_TIMEOUT_S, frame_timeout: float = FRAME_TIMEOUT_S,
                 allow: tuple[str, ...] = ()) -> None:
        self.engines = engines
        self.idle_timeout, self.frame_timeout = idle_timeout, frame_timeout
        self.infer_lock = threading.Lock()
        self.stop_event = threading.Event()
        self.slots = threading.BoundedSemaphore(MAX_CONNS)
        self.decode_slots = threading.BoundedSemaphore(2)
        self.allow = frozenset(_norm_ip(a) for a in allow) | {"127.0.0.1", "::1"} if allow else frozenset()
        self.listener = socket.create_server((host, port), backlog=128)
        self.listener.settimeout(0.25)
        self.port = self.listener.getsockname()[1]

    def serve_forever(self) -> None:
        try:
            while not self.stop_event.is_set():
                try:
                    conn, peer = self.listener.accept()
                except TimeoutError:
                    continue
                except OSError as exc:
                    log(f"accept failed: {exc}")
                    time.sleep(0.1)
                    continue
                try:
                    peer_ip = _norm_ip(peer[0])
                except ValueError:
                    peer_ip = peer[0]
                if self.allow and peer_ip not in self.allow:
                    log("refused a client that is not in --allow")
                    conn.close()
                    continue
                if not self.slots.acquire(blocking=False):
                    conn.close()
                    continue
                try:
                    threading.Thread(target=self._serve_conn, args=(conn,), daemon=True).start()
                except RuntimeError:
                    conn.close()
                    self.slots.release()
        finally:
            self.listener.close()
            if self.infer_lock.acquire(timeout=10):
                try:
                    self.engines.close()
                finally:
                    self.infer_lock.release()

    def _serve_conn(self, conn: socket.socket) -> None:
        streams: dict[tuple[int, int], Stream] = {}
        try:
            with conn:
                conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                conn.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
                while not self.stop_event.is_set():
                    first = _recv_exact(conn, 1, time.monotonic() + self.idle_timeout)
                    if first is None:
                        return
                    deadline = time.monotonic() + self.frame_timeout
                    rest = _recv_exact(conn, HDR.size - 1, deadline)
                    if rest is None:
                        return
                    magic, op, flags, req_id, seq, plen = HDR.unpack(first + rest)
                    if magic != MAGIC or plen > MAX_PAYLOAD:
                        # Framing is lost, so answer once and hang up.
                        self._reply(conn, op, flags | FLAG_ERR, req_id, seq, error_json("bad magic or payload_len"))
                        return
                    body = _recv_exact(conn, plen, deadline)
                    if body is None:
                        return
                    out_flags, out = self._dispatch(streams, op, flags, req_id, seq, body)
                    self._reply(conn, op, out_flags, req_id, seq, out)
        except OSError:
            pass  # peer reset, or an idle / half-open client timed out
        except Exception:
            log(f"connection handler failed:\n{traceback.format_exc()}")
        finally:
            self.slots.release()

    def _reply(self, conn: socket.socket, op: int, flags: int, req_id: int, seq: int, body: bytes) -> None:
        conn.settimeout(self.frame_timeout)
        conn.sendall(HDR.pack(MAGIC, op, flags, req_id, seq, len(body)) + body)

    def _dispatch(self, streams: dict[tuple[int, int], Stream], op: int, flags: int, req_id: int,
                  seq: int, body: bytes) -> tuple[int, bytes]:
        ok_flags = flags & ~FLAG_ERR
        try:
            if op == OP_HELLO:
                return ok_flags, HELLO.pack(
                    PROTO_VER, NIC_POSIX, 0, mem_available_bytes(), MAX_PAYLOAD, 0, 20, 512, 1024
                )
            if op == OP_PING:
                return ok_flags, body
            if op in STREAM_CAPS:
                job = self._reassemble(streams, op, flags, req_id, seq, body)
                if job is None:
                    return FLAG_CONT, b""
                return ok_flags, (self._asr if op == OP_ASR else self._vlm)(*job)
            if op == OP_TOOL:
                if flags & FLAG_CONT:
                    raise BridgeError("TOOL_NEEDLE3 is single-shot")
                return ok_flags, self._tool(body)
            raise BridgeError(f"unsupported opcode {op}")
        except BridgeError as exc:
            msg = str(exc)
        except Exception as exc:
            log(f"op {op} failed:\n{traceback.format_exc()}")
            msg = f"internal error: {type(exc).__name__}"
        streams.pop((op, req_id), None)
        return flags | FLAG_ERR, error_json(msg)

    @staticmethod
    def _reassemble(streams: dict[tuple[int, int], Stream], op: int, flags: int, req_id: int,
                    seq: int, body: bytes) -> tuple[bytes, int, bytes] | None:
        """Return (sub-header, flags, data) once a request is complete, else None to ACK a chunk."""
        key, cap = (op, req_id), STREAM_CAPS[op]
        cont, end = bool(flags & FLAG_CONT), bool(flags & FLAG_END)
        if cont and end:
            raise BridgeError("CHUNK_CONT and CHUNK_END are exclusive")
        if seq > 0 and not (cont or end):
            streams.pop(key, None)
            raise BridgeError("non-zero seq_pos without CHUNK_CONT or CHUNK_END")
        if seq == 0:
            # Single-shot, or chunk 0 of a (re)started stream. Both carry the 8-byte sub-header.
            streams.pop(key, None)
            if len(body) < 8:
                raise BridgeError("missing 8-byte sub-header")
            sub, data = body[:8], body[8:]
            if not cont:
                return sub, flags & ~FLAG_CONT, data
            now = time.monotonic()
            for k in [k for k, s in streams.items() if now - s.touched > STREAM_TTL_S]:
                del streams[k]
            if len(streams) >= MAX_STREAMS:
                raise BridgeError(f"too many active streams (max {MAX_STREAMS})")
            streams[key] = Stream(sub, flags & ~FLAG_CONT, data)
            return None
        s = streams.get(key)
        if s is None:
            raise BridgeError("no active stream for this req_id")
        if seq != s.next_seq:
            raise BridgeError(f"out-of-order chunk seq_pos={seq} (expected {s.next_seq})")
        if len(s.data) + len(body) > cap:
            raise BridgeError(f"stream exceeds {cap} bytes")
        s.data += body
        s.next_seq += 1
        s.touched = time.monotonic()
        if cont:
            return None
        del streams[key]
        return s.sub, (s.flags | flags) & ~FLAG_CONT, bytes(s.data)

    def _asr(self, sub: bytes, flags: int, data: bytes) -> bytes:
        rate, channels, bits = ASR_HDR.unpack(sub)
        pcm = decode_pcm16(data, rate, channels, bits, bool(flags & FLAG_PCM_BE))
        with self.infer_lock:
            t0 = time.perf_counter()
            res = self.engines.transcribe(pcm)
            ms = (time.perf_counter() - t0) * 1e3
        return encode_json_capped({
            "ok": True, "text": str(res.get("text", "")), "lang": res.get("language") or "en",
            "samples": len(pcm), "duration_s": round(len(pcm) / SAMPLE_RATE, 3), "ms": round(ms, 1),
        }, ("text",))

    def _vlm(self, sub: bytes, _flags: int, data: bytes) -> bytes:
        width, height, fmt, mode = VLM_HDR.unpack(sub)
        if mode not in (VLM_OCR, VLM_SCENE, VLM_SKETCH):
            raise BridgeError(f"unsupported VLM mode={mode}")
        with self.decode_slots:  # a tiny PNG can unpack to 2048 x 2048, so 32 clients at once would fill the memory
            rgb = decode_image(data, width, height, fmt)
            if mode == VLM_SKETCH:
                rgb = normalize_sketch(rgb)
            small = shrink_handwriting(rgb) if mode == VLM_SKETCH else None
            with self.infer_lock:  # still inside the decode slot, so waiting clients do not pile up decoded images
                t0 = time.perf_counter()
                res = self.engines.describe(rgb if small is None else small)
                if small is not None and not res.get("text"):  # a drawing, not writing: look at it full size
                    res = self.engines.describe(rgb)
                ms = (time.perf_counter() - t0) * 1e3
        spans = [str(t.get("string", "")) for t in res.get("text") or [] if isinstance(t, dict)]
        found = [o for o in res.get("objects") or [] if isinstance(o, dict) and o.get("name")]
        found.sort(key=lambda o: -_safe_score(o))
        objects = list(dict.fromkeys(str(o["name"])[:128] for o in found))[:64]
        return encode_json_capped({
            "ok": True, "mode": mode, "ocr_text": " ".join(s for s in spans if s), "objects": objects,
            "span_count": len(spans), "ms": round(ms, 1),
        }, ("ocr_text", "objects"))

    def _tool(self, body: bytes) -> bytes:
        def _bad_const(c: str) -> Any:
            raise BridgeError(f"non-finite JSON number {c}")

        try:
            req = json.loads(body.decode("utf-8"), parse_constant=_bad_const)
        except (ValueError, RecursionError) as exc:
            raise BridgeError("request is not valid UTF-8 JSON") from exc
        if not isinstance(req, dict):
            raise BridgeError("request must be a JSON object")
        prompt, tools = req.get("prompt"), req.get("tools")
        if not isinstance(prompt, str) or not prompt.strip():
            raise BridgeError("prompt must be a non-empty string")
        try:
            json.dumps([prompt, tools], ensure_ascii=False).encode("utf-8")
        except UnicodeEncodeError as exc:  # a lone surrogate would crash the engine worker
            raise BridgeError("prompt and tools must be valid Unicode") from exc
        if not isinstance(tools, list) or not all(
            isinstance(t, dict) and isinstance(t.get("name"), str) and t["name"] for t in tools
        ):
            raise BridgeError("tools must be a list of objects with a name")
        layers = req.get("layers", 10)
        if type(layers) is not int or layers not in NEEDLE_LAYERS:
            raise BridgeError(f"layers must be one of {list(NEEDLE_LAYERS)}")
        tau = _num(req, "tau", 0.75, 0.0, 1.0, (int, float))
        max_new = _num(req, "max_new_tokens", 256, 1, 1024, (int,))
        with self.infer_lock:
            t0 = time.perf_counter()
            res = self.engines.complete(layers, tools, prompt, max_new)
            ms = (time.perf_counter() - t0) * 1e3
        calls = res.get("function_calls") or []
        suppressed = res.get("suppressed_calls") or []  # the engine itself can withhold calls
        conf = res.get("confidence")
        if isinstance(conf, float) and not math.isfinite(conf):
            conf = None
        if calls and conf is not None and conf < tau:
            calls, suppressed = [], suppressed + calls
        out = {
            "ok": True, "calls": calls, "text": str(res.get("text") or res.get("reasoning") or ""),
            "confidence": conf, "abstained": bool(suppressed) and not calls, "layers": layers,
            "ms": round(ms, 1),
        }
        if suppressed:
            out["suppressed_calls"] = suppressed
        return encode_json_capped(out, ("text",))


# ---------------------------------------------------------------- client (used by --ping and selftests)
class Client:
    def __init__(self, host: str, port: int, timeout: float = 120.0) -> None:
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.timeout = timeout

    def __enter__(self) -> "Client":
        return self

    def __exit__(self, *exc: Any) -> None:
        self.sock.close()

    def recv_reply(self) -> tuple[int, int, int, int, bytes]:
        deadline = time.monotonic() + self.timeout
        raw = _recv_exact(self.sock, HDR.size, deadline)
        if raw is None:
            raise ConnectionError("bridge closed the connection")
        magic, op, flags, req_id, seq, plen = HDR.unpack(raw)
        if magic != MAGIC or plen > MAX_PAYLOAD:
            raise ConnectionError("bad reply header")
        body = _recv_exact(self.sock, plen, deadline)
        if body is None:
            raise ConnectionError("truncated reply")
        return op, flags, req_id, seq, body

    def call(self, op: int, body: bytes = b"", flags: int = 0, req_id: int = 0, seq: int = 0) -> tuple[int, bytes]:
        self.sock.sendall(HDR.pack(MAGIC, op, flags, req_id, seq, len(body)) + body)
        r_op, r_flags, r_id, r_seq, out = self.recv_reply()
        if (r_op, r_id, r_seq) != (op, req_id, seq):
            raise ConnectionError("reply does not match request")
        return r_flags, out

    def send_media(self, op: int, sub: bytes, data: bytes, flags: int = 0, req_id: int = 0,
                   chunk: int = 32768) -> dict[str, Any]:
        """Single-shot when it fits in one frame, else the CHUNK_CONT / CHUNK_END protocol."""
        if len(data) + 8 <= MAX_PAYLOAD and len(data) <= chunk:
            r_flags, out = self.call(op, sub + data, flags, req_id)
        else:
            parts = [data[i : i + chunk] for i in range(0, len(data), chunk)]
            for seq, part in enumerate(parts[:-1]):
                r_flags, out = self.call(op, (sub if seq == 0 else b"") + part, flags | FLAG_CONT, req_id, seq)
                if r_flags != FLAG_CONT or out:
                    raise RuntimeError(f"chunk {seq} rejected: {out!r}")
            r_flags, out = self.call(op, parts[-1], flags | FLAG_END, req_id, len(parts) - 1)
        res = json.loads(out)
        if bool(r_flags & FLAG_ERR) == bool(res["ok"]):
            raise RuntimeError("ERR flag and JSON ok disagree")
        return res

    def tool(self, **req: Any) -> dict[str, Any]:
        return json.loads(self.call(OP_TOOL, encode_json(req))[1])


def ping(target: str) -> int:
    host, _, port = target.rpartition(":")
    try:
        with Client(host or "127.0.0.1", int(port), timeout=4.0) as c:
            t0 = time.perf_counter()
            flags, out = c.call(OP_PING, b"cactus-bridge")
            ok = out == b"cactus-bridge" and not flags & FLAG_ERR
    except (OSError, ValueError) as exc:
        print(f"PING failed: {exc}", file=sys.stderr)
        return 1
    print(f"PING {'ok' if ok else 'mismatch'} {(time.perf_counter() - t0) * 1e3:.2f} ms")
    return 0 if ok else 1


# ---------------------------------------------------------------- selftest fixtures
def encode_png(px: np.ndarray, color: int, depth: int = 8, palette: np.ndarray | None = None,
               filters: tuple[int, ...] = (0,)) -> bytes:
    """Test encoder. px is (H, W) indices/gray or (H, W, C); row filters cycle through `filters`."""
    h, w = px.shape[:2]
    if depth < 8:
        per = 8 // depth
        padded = np.zeros((h, (w + per - 1) // per * per), np.uint8)
        padded[:, :w] = px
        shifts = np.arange(8 - depth, -1, -depth, dtype=np.uint8)
        rows = np.bitwise_or.reduce(padded.reshape(h, -1, per) << shifts, axis=2)
    else:
        rows = px.reshape(h, -1)
    bpp = 1 if px.ndim == 2 else px.shape[2]
    x = rows.astype(np.int32)
    a, b, c = np.zeros_like(x), np.zeros_like(x), np.zeros_like(x)
    a[:, bpp:], b[1:], c[1:, bpp:] = x[:, :-bpp], x[:-1], x[:-1, :-bpp]
    pa, pb, pc = np.abs(b - c), np.abs(a - c), np.abs(a + b - 2 * c)
    paeth = np.where((pa <= pb) & (pa <= pc), a, np.where(pb <= pc, b, c))
    ft = np.resize(np.array(filters), h)
    pred = np.choose(ft[:, None], (np.zeros_like(x), a, b, (a + b) >> 1, paeth))
    raw = np.concatenate([ft[:, None], (x - pred) & 0xFF], axis=1).astype(np.uint8).tobytes()

    def chunk(tag: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, color, 0, 0, 0))
            + (chunk(b"PLTE", palette.tobytes()) if palette is not None else b"")
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def speech_like_pcm(seconds: float) -> bytes:
    """Deterministic formant-modulated s16le tone bursts at 16 kHz."""
    t = np.arange(int(seconds * SAMPLE_RATE)) / SAMPLE_RATE
    env = (0.5 * (1 + np.sin(2 * np.pi * 3.8 * t + 0.4))) ** 1.6 * ((t % 1.25) < 0.95)
    f0 = 135.0 + 18.0 * np.sin(2 * np.pi * 0.7 * t)
    sig = 0.5 * np.sin(2 * np.pi * f0 * t) + 0.3 * np.sin(2 * np.pi * 520 * t) + 0.2 * np.sin(2 * np.pi * 1450 * t)
    return np.round(env * sig * 14000).astype("<i2").tobytes()


SKETCH_LINES = ("WII DECK", "NODE 42", "RAM 64MB")
_GLYPHS = {  # 5x7, one 5-bit row mask per entry
    "W": (17, 17, 17, 21, 21, 27, 17), "I": (14, 4, 4, 4, 4, 4, 14), "D": (28, 18, 17, 17, 17, 18, 28),
    "E": (31, 16, 16, 30, 16, 16, 31), "C": (14, 17, 16, 16, 16, 17, 14), "K": (17, 18, 20, 24, 20, 18, 17),
    "N": (17, 25, 21, 19, 17, 17, 17), "O": (14, 17, 17, 17, 17, 17, 14), "4": (2, 6, 10, 18, 31, 2, 2),
    "2": (14, 17, 1, 2, 4, 8, 31), "R": (30, 17, 17, 30, 20, 18, 17), "A": (14, 17, 17, 31, 17, 17, 17),
    "M": (17, 27, 21, 21, 17, 17, 17), "6": (6, 8, 16, 30, 17, 17, 14), "B": (30, 17, 17, 30, 17, 17, 30),
}


def sketch_indices(scale: int = 6, radius: float = 1.5) -> np.ndarray:
    """640x480 brush-stroke lettering plus a wireframe box. 0 = background, 1..3 = ink per line."""
    img = np.zeros((480, 640), np.uint8)
    yy, xx = np.mgrid[0:480, 0:640]

    def stroke(x0: float, y0: float, x1: float, y1: float, ink: int) -> None:
        n = int(max(abs(x1 - x0), abs(y1 - y0))) + 1
        for u in np.linspace(0.0, 1.0, n + 1):
            cx, cy = x0 + (x1 - x0) * u, y0 + (y1 - y0) * u
            win = np.s_[max(0, int(cy) - 4) : int(cy) + 5, max(0, int(cx) - 4) : int(cx) + 5]
            img[win][(xx[win] - cx) ** 2 + (yy[win] - cy) ** 2 <= radius**2] = ink

    for i, text in enumerate(SKETCH_LINES):
        for j, ch in enumerate(text):
            lit = {(c, r) for r, m in enumerate(_GLYPHS.get(ch, ())) for c in range(5) if m >> (4 - c) & 1}
            for c, r in lit:
                for dc, dr in ((0, 0), (1, 0), (0, 1), (1, 1), (-1, 1)):
                    if (c + dc, r + dr) not in lit:
                        continue
                    if dc and dr and ((c + dc, r) in lit or (c, r + dr) in lit):
                        continue
                    ox, oy = 40 + j * 6 * scale, 60 + i * 130
                    stroke(ox + c * scale, oy + r * scale, ox + (c + dc) * scale, oy + (r + dr) * scale, i + 1)
    for x0, y0, x1, y1 in ((420, 60, 600, 60), (600, 60, 600, 380), (600, 380, 420, 380), (420, 380, 420, 60)):
        stroke(x0, y0, x1, y1, 1)
    return img


def sketch_png(dark: bool) -> bytes:
    """Sketch as a 4-bit indexed PNG in cyberdeck neon-on-black or ink-on-white."""
    pal = np.zeros((16, 3), np.uint8)
    pal[:4] = ((8, 12, 16), (0, 255, 65), (0, 229, 255), (255, 176, 0)) if dark else (
        (255, 255, 255), (20, 20, 20), (20, 20, 20), (20, 20, 20))
    return encode_png(sketch_indices(), 3, 4, pal)


def word_recall(text: str) -> float:
    got, want = text.upper().split(), " ".join(SKETCH_LINES).split()
    return sum(w in got for w in want) / len(want)


# Pen strokes on a 1 x 2 grid, for canvas-sized handwriting.
_PEN = {
    "H": ((0, 0, 0, 2), (1, 0, 1, 2), (0, 1, 1, 1)), "I": ((.5, 0, .5, 2),), "E": ((1, 0, 0, 0, 0, 2, 1, 2), (0, 1, .8, 1)),
    "L": ((0, 0, 0, 2, 1, 2),), "O": ((.5, 0, 0, .5, 0, 1.5, .5, 2, 1, 1.5, 1, .5, .5, 0),), "N": ((0, 2, 0, 0, 1, 2, 1, 0),),
    "M": ((0, 2, 0, 0, .5, 1, 1, 0, 1, 2),), "K": ((0, 0, 0, 2), (1, 0, 0, 1.1, 1, 2)), "T": ((0, 0, 1, 0), (.5, 0, .5, 2)),
    "A": ((0, 2, .5, 0, 1, 2), (.2, 1.3, .8, 1.3)), "D": ((0, 0, 0, 2, .6, 2, 1, 1.5, 1, .5, .6, 0, 0, 0),),
    "S": ((1, .3, .5, 0, 0, .4, .2, .9, .8, 1.1, 1, 1.6, .5, 2, 0, 1.7),), "4": ((.8, 2, .8, 0, 0, 1.3, 1, 1.3),),
    "7": ((0, 0, 1, 0, .3, 2),), "+": ((.5, .6, .5, 1.4), (.1, 1, .9, 1)),
}


def handwriting(lines: tuple[str, ...], pen: int, seed: int, width: int = 640, height: int = 430) -> np.ndarray:
    """Shaky black pen strokes on white, sized to fill the Wii sketch canvas."""
    rng, img = np.random.default_rng(seed), np.full((height, width), 255, np.uint8)
    yy, xx = np.mgrid[-pen:pen + 1, -pen:pen + 1]
    dot = yy * yy + xx * xx <= pen * pen
    cw = min(110, 480 // max(map(len, lines)))
    ch = min(1.2 * cw, 300 / (2.4 * len(lines)))
    for row, text in enumerate(lines):
        x0 = (width - len(text) * (cw + 24)) // 2
        for i, c in enumerate(text):
            for line in _PEN.get(c, ()):
                pts = np.array(line, float).reshape(-1, 2) * (cw, ch) + (x0 + i * (cw + 24), 60 + row * ch * 2.6)
                pts += rng.uniform(-5, 5, pts.shape)
                for a, b in zip(pts, pts[1:]):
                    for u in np.linspace(0, 1, int(np.abs(b - a).max()) + 2):
                        x, y = (a + (b - a) * u).astype(int).clip(pen, (width - pen - 1, height - pen - 1))
                        img[y - pen:y + pen + 1, x - pen:x + pen + 1][dot] = 0
    return np.repeat(img[..., None], 3, axis=2)


class MockEngines:
    """Deterministic engines that also detect any overlapping (unlocked) inference."""

    def __init__(self) -> None:
        self.busy = self.overlaps = 0
        self.last: Any = None
        self.reply: dict[str, Any] | None = None
        self.closed: list[Any] = []
        self.pool = LruPool(NEEDLE_POOL_MAX, lambda key, _tools: self._Worker(self, key))

    class _Worker:
        def __init__(self, owner: "MockEngines", key: Any) -> None:
            self.owner, self.key = owner, key

        def close(self) -> None:
            self.owner.closed.append(self.key)

    def _run(self, value: Any, default: dict[str, Any]) -> dict[str, Any]:
        self.overlaps += self.busy
        self.busy = 1
        time.sleep(0.002)
        self.last = value
        self.busy = 0
        return self.reply or default

    def transcribe(self, pcm: np.ndarray) -> dict[str, Any]:
        return self._run(pcm, {"text": f"n={len(pcm)}", "language": "en"})

    def describe(self, rgb: np.ndarray) -> dict[str, Any]:
        return self._run(rgb, {
            "text": [{"string": "HELLO"}, {"string": "WII"}],
            "objects": [{"name": "box", "score": 0.2}, {"name": "cat", "score": 0.9}, {"name": "box", "score": 0.1}],
        })

    def complete(self, layers: int, tools: list[dict[str, Any]], prompt: str, max_new_tokens: int) -> dict[str, Any]:
        self.pool.get(pool_key(layers, tools), tools)
        return self._run(prompt, {"function_calls": [{"name": "t", "arguments": {}}], "confidence": 0.6})

    def close(self) -> None:
        self.pool.close()


def check(cond: Any, what: str) -> None:
    """Assertion that survives python -O."""
    if not cond:
        raise AssertionError(what)


def _start(engines: Any, **kw: Any) -> tuple[Bridge, threading.Thread]:
    bridge = Bridge(engines, "127.0.0.1", 0, **kw)
    th = threading.Thread(target=bridge.serve_forever, daemon=True)
    th.start()
    return bridge, th


def run_selftest() -> int:
    check(HDR.size == 20 and ASR_HDR.size == 8 and VLM_HDR.size == 8 and HELLO.size == 32, "wire sizes")
    check(HDR.pack(MAGIC, 8, 0x20, 1, 2, 3).hex() == "574d534800080020000000010000000200000003", "header bytes")

    # PNG decode against known pixels, all five row filters, odd widths for sub-byte packing
    rng = np.random.default_rng(7)
    every = (0, 1, 2, 3, 4)
    n_png = 0
    for flt in ((0,), (4,), every):
        for depth in (1, 2, 4, 8):
            idx = rng.integers(0, 1 << depth, (23, 37), dtype=np.uint8)
            pal = rng.integers(0, 256, (1 << depth, 3), dtype=np.uint8)
            check(np.array_equal(decode_png(encode_png(idx, 3, depth, pal, flt)), pal[idx]), f"palette {depth}-bit")
            gray = idx * np.uint8(255 // ((1 << depth) - 1))
            check(np.array_equal(decode_png(encode_png(idx, 0, depth, None, flt)), np.repeat(gray[..., None], 3, 2)),
                  f"gray {depth}-bit")
            n_png += 2
        rgb = rng.integers(0, 256, (23, 37, 3), dtype=np.uint8)
        check(np.array_equal(decode_png(encode_png(rgb, 2, filters=flt)), rgb), "RGB")
        opaque = np.concatenate([rgb, np.full((23, 37, 1), 255, np.uint8)], 2)
        check(np.array_equal(decode_png(encode_png(opaque, 6, filters=flt)), rgb), "RGBA opaque")
        opaque[..., 3] = 0
        check((decode_png(encode_png(opaque, 6, filters=flt)) == 255).all(), "RGBA transparent is white")
        n_png += 3
    print(f"[1/6] PNG decoder: {n_png} indexed/gray/RGB/RGBA images x filters 0..4 pixel-exact")

    # PCM conversion
    ramp = np.array([-32768, 0, 16384, 32767], "<i2")
    le = decode_pcm16(ramp.tobytes(), 16000, 1, 16, False)
    check(np.allclose(le, [-1, 0, 0.5, 32767 / 32768]), "s16le scale")
    check(np.array_equal(le, decode_pcm16(ramp.astype(">i2").tobytes(), 16000, 1, 16, True)), "s16be")
    check(np.allclose(decode_pcm16(ramp.tobytes(), 16000, 2, 16, False), [-0.5, (16384 + 32767) / 65536]), "downmix")
    for rate in (8000, 22050, 44100, 48000):
        tone = (np.sin(2 * np.pi * 440 * np.arange(rate) / rate) * 20000).astype("<i2").tobytes()
        out = decode_pcm16(tone, rate, 1, 16, False)
        ref = np.sin(2 * np.pi * 440 * np.arange(SAMPLE_RATE) / SAMPLE_RATE) * 20000 / 32768
        check(len(out) == SAMPLE_RATE and np.abs(out - ref)[:-4].max() < 0.02, f"resample {rate}")
    print("[2/6] PCM: s16le/s16be, stereo downmix, 8/22.05/44.1/48 kHz -> 16 kHz")

    eng = MockEngines()
    bridge, th = _start(eng, frame_timeout=0.6)
    try:
        with Client("127.0.0.1", bridge.port, 10) as c:
            flags, out = c.call(OP_HELLO)
            ver, nic, _, ram, maxp, ls, le_, dim, slen = HELLO.unpack(out)
            check((ver, nic, maxp, ls, le_, dim, slen) == (1, 0, 65536, 0, 20, 512, 1024) and ram > 0, "HELLO")
            blob = bytes(range(256)) * 256
            check(c.call(OP_PING, blob) == (0, blob), "64 KiB PING echo")

            pcm = speech_like_pcm(5.0)
            check(len(pcm) == 160_000, "5 s PCM size")
            sub = ASR_HDR.pack(16000, 1, 16)
            r = c.send_media(OP_ASR, sub, pcm, req_id=2)
            check(r["ok"] and r["samples"] == 80000 and r["duration_s"] == 5.0 and r["lang"] == "en", "chunked ASR")
            check(np.array_equal(eng.last, np.frombuffer(pcm, "<i2").astype(np.float32) / 32768), "reassembled PCM")
            be = np.frombuffer(pcm, "<i2").astype(">i2").tobytes()
            c.send_media(OP_ASR, sub, be, flags=FLAG_PCM_BE)
            check(np.array_equal(eng.last, np.frombuffer(pcm, "<i2").astype(np.float32) / 32768), "chunked s16be")
            for fl in (0, FLAG_END):
                check(json.loads(c.call(OP_ASR, sub + pcm[:3200], fl)[1])["samples"] == 1600, "single-shot ASR")

            # Interleaved streams, then the 5th concurrent stream is refused
            for rid in range(4):
                check(c.call(OP_ASR, sub + pcm[:4], FLAG_CONT, rid) == (FLAG_CONT, b""), "open stream")
            check(c.call(OP_ASR, sub + pcm[:4], FLAG_CONT, 4)[0] & FLAG_ERR, "5th stream refused")
            for rid in range(4):
                check(json.loads(c.call(OP_ASR, pcm[4:8], FLAG_END, rid, 1)[1])["samples"] == 4, "finish stream")
            print("[3/6] HELLO, 64 KiB PING, 160 KB ASR in 32 KB chunks (LE + BE), interleaved streams")

            pal = np.array([[8, 12, 16], [0, 255, 65]], np.uint8)
            idx = np.zeros((32, 48), np.uint8)
            idx[8:12, 8:40] = 1
            png = encode_png(idx, 3, 4, pal, every)
            for mode, want in ((VLM_OCR, pal[idx]), (VLM_SKETCH, 255 - pal[idx])):
                r = c.send_media(OP_VLM, VLM_HDR.pack(48, 32, IMG_PNG, mode), png)
                check(np.array_equal(eng.last, want), f"VLM pixels mode {mode}")
                check((r["mode"], r["ocr_text"], r["objects"], r["span_count"]) == (mode, "HELLO WII", ["cat", "box"], 2),
                      "VLM reply")
            raw = rng.integers(0, 256, (160, 160, 3), dtype=np.uint8)
            check(c.send_media(OP_VLM, VLM_HDR.pack(160, 160, IMG_RGB24, VLM_SCENE), raw.tobytes())["ok"], "RGB24")
            check(np.array_equal(eng.last, raw), "chunked RGB24 pixels")
            eng.reply = {"text": [{"string": "\u00e9" * 50000}], "objects": [{"name": "x" * 500}] * 9}
            _, out = c.call(OP_VLM, VLM_HDR.pack(48, 32, IMG_PNG, VLM_OCR) + png)
            check(len(out) <= MAX_JSON and json.loads(out)["ok"], "reply cap")
            eng.reply = None

            tool = {"name": "t", "parameters": {}}
            r = c.tool(prompt="go", tools=[tool])
            check(r["abstained"] and r["calls"] == [] and r["suppressed_calls"] and r["layers"] == 10, "tau abstain")
            r = c.tool(prompt="go", tools=[tool], tau=0.5, layers=20)
            check(not r["abstained"] and len(r["calls"]) == 1 and "suppressed_calls" not in r, "tau accept")
            eng.reply = {"function_calls": [{"name": "t"}], "confidence": None}
            check(len(c.tool(prompt="go", tools=[tool])["calls"]) == 1, "no confidence means no abstain")
            eng.reply = {"function_calls": [], "suppressed_calls": [{"name": "t"}], "confidence": 0.05}
            check(c.tool(prompt="go", tools=[tool])["abstained"], "engine-suppressed calls")
            eng.reply = None
            for i in range(8):
                c.tool(prompt="go", tools=[{"name": f"t{i}"}])
            check(len(eng.pool.items) == NEEDLE_POOL_MAX and len(eng.closed) == 4, "LRU evicts and closes")
            c.tool(prompt="go", tools=[{"parameters": {}, "name": "t7"}])
            c.tool(prompt="go", tools=[{"name": "t7", "parameters": {}}])
            check(len(eng.closed) == 5, "key order does not duplicate workers")
        print("[4/6] VLM PNG/RGB24/sketch inversion, reply cap, Needle 3 tau abstain, LRU pool")

        # Malformed requests: each must produce a clean ERR and leave the connection usable
        ok_sub, vsub = ASR_HDR.pack(16000, 1, 16), VLM_HDR.pack(48, 32, IMG_PNG, VLM_OCR)
        bomb = encode_png(np.zeros((2000, 2000), np.uint8), 0)
        lying = bytearray(encode_png(np.zeros((8, 8), np.uint8), 0))
        struct.pack_into(">II", lying, 16, 48, 32)
        struct.pack_into(">I", lying, 29, zlib.crc32(bytes(lying[12:29])))
        t_ok = {"prompt": "x", "tools": [{"name": "t"}]}
        bad: list[tuple[int, bytes, int, int]] = [
            (0, b"", 0, 0), (7, b"", 0, 0), (11, b"x", 0, 0), (65535, b"", 0, 0),
            (OP_ASR, b"", 0, 0), (OP_ASR, ok_sub[:7], 0, 0), (OP_ASR, ok_sub, 0, 0), (OP_ASR, ok_sub + b"\0", 0, 0),
            (OP_ASR, ASR_HDR.pack(7999, 1, 16) + b"\0\0", 0, 0), (OP_ASR, ASR_HDR.pack(48001, 1, 16) + b"\0\0", 0, 0),
            (OP_ASR, ASR_HDR.pack(16000, 3, 16) + bytes(6), 0, 0), (OP_ASR, ASR_HDR.pack(16000, 1, 8) + b"\0\0", 0, 0),
            (OP_ASR, b"\0\0", FLAG_CONT, 5), (OP_ASR, b"\0\0", FLAG_END, 5),
            (OP_ASR, ok_sub + b"\0\0", 0, 1),
            (OP_ASR, ok_sub + b"\0\0", FLAG_CONT | FLAG_END, 0),
            (OP_VLM, vsub, 0, 0), (OP_VLM, vsub + b"junk" * 9, 0, 0), (OP_VLM, vsub + png[:-20], 0, 0),
            (OP_VLM, vsub + png[:60] + b"\xff" + png[61:], 0, 0), (OP_VLM, vsub + bytes(lying), 0, 0),
            (OP_VLM, VLM_HDR.pack(48, 33, IMG_PNG, VLM_OCR) + png, 0, 0),
            (OP_VLM, VLM_HDR.pack(48, 32, 9, VLM_OCR) + png, 0, 0), (OP_VLM, VLM_HDR.pack(48, 32, IMG_PNG, 9) + png, 0, 0),
            (OP_VLM, VLM_HDR.pack(0, 0, IMG_RGB24, VLM_OCR), 0, 0), (OP_VLM, vsub + bomb, 0, 0),
            (OP_VLM, VLM_HDR.pack(65535, 65535, IMG_RGB24, VLM_OCR) + b"x", 0, 0),
            (OP_TOOL, b"", 0, 0), (OP_TOOL, b"\xff\xfe", 0, 0), (OP_TOOL, b"[]", 0, 0), (OP_TOOL, b"[" * 60000, 0, 0),
            (OP_TOOL, encode_json(t_ok), FLAG_CONT, 0),
        ] + [(OP_TOOL, json.dumps({**t_ok, **d}).encode(), 0, 0) for d in (
            {"prompt": ""}, {"prompt": 5}, {"prompt": "\ud800"}, {"tools": {}}, {"tools": ["t"]}, {"tools": [{}]}, {"layers": 3},
            {"layers": True}, {"layers": "10"}, {"layers": []}, {"tau": 2}, {"tau": "x"}, {"tau": float("nan")},
            {"max_new_tokens": 0}, {"max_new_tokens": 10**9}, {"max_new_tokens": 1.5})]
        with Client("127.0.0.1", bridge.port, 10) as c:
            for i, (op, body, fl, seq) in enumerate(bad):
                rf, out = c.call(op, body, fl, 1, seq)
                res = json.loads(out)
                check(rf & FLAG_ERR and res["ok"] is False and res["error"], f"malformed case {i}")
                check("internal" not in res["error"], f"malformed case {i} hit internal error: {res['error']}")
            # Sequence gap and size cap both discard the stream
            c.call(OP_ASR, ok_sub + b"\0\0", FLAG_CONT, 1)
            check(c.call(OP_ASR, b"\0\0", FLAG_CONT, 1, 2)[0] & FLAG_ERR, "seq gap")
            check(c.call(OP_ASR, b"\0\0", FLAG_CONT, 1, 1)[0] & FLAG_ERR, "stream discarded after gap")
            c.call(OP_ASR, ok_sub + bytes(65528), FLAG_CONT, 1)
            seq = 1
            while not c.call(OP_ASR, bytes(65536), FLAG_CONT, 1, seq)[0] & FLAG_ERR:
                seq += 1
            check(seq == 4, "ASR 320000 byte cap")
            check(c.call(OP_PING, b"alive") == (0, b"alive"), "connection usable after errors")

        for hdr in (HDR.pack(0xDEADBEEF, OP_PING, 0, 0, 0, 0), HDR.pack(MAGIC, OP_PING, 0, 0, 0, 0xFFFFFFFF)):
            with Client("127.0.0.1", bridge.port, 5) as c:
                c.sock.sendall(hdr)
                check(c.recv_reply()[1] & FLAG_ERR, "bad framing gets ERR")
                check(c.sock.recv(1) == b"", "bad framing closes")
        with Client("127.0.0.1", bridge.port, 5) as c:  # half-open: partial header then silence
            c.sock.sendall(HDR.pack(MAGIC, OP_PING, 0, 0, 0, 8)[:10])
            t0 = time.monotonic()
            check(c.sock.recv(1) == b"" and time.monotonic() - t0 < 3, "half-open client dropped")
        prng = random.Random(1234)
        for i in range(300):
            with Client("127.0.0.1", bridge.port, 5) as c:
                n = prng.randrange(0, 400)
                body = prng.randbytes(n)
                if i % 3:
                    body = HDR.pack(MAGIC, prng.randrange(0, 12), prng.randrange(65536), prng.randrange(8),
                                    prng.randrange(4), n) + body
                try:
                    c.sock.sendall(body)
                except OSError:
                    pass
        print(f"[5/6] {len(bad)} malformed requests + bad framing + half-open + 300 random frames: clean ERR, no crash")

        errs: list[BaseException] = []

        def hammer(rid: int) -> None:
            try:
                with Client("127.0.0.1", bridge.port, 30) as c:
                    for k in range(6):
                        n = 20000 + 1000 * rid + k
                        r = c.send_media(OP_ASR, ok_sub, bytes(2 * n), req_id=rid)
                        check(r.get("text") == f"n={n}", "cross-connection mixup")
            except BaseException as exc:
                errs.append(exc)

        threads = [threading.Thread(target=hammer, args=(i,)) for i in range(8)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        check(not errs, f"concurrent clients: {errs[:1]}")
        check(eng.overlaps == 0, "inference lock violated")
        check(ping(f"127.0.0.1:{bridge.port}") == 0, "--ping")
    finally:
        bridge.stop_event.set()
        th.join(10)
    check(not th.is_alive() and not eng.pool.items, "clean shutdown")
    print("[6/6] 8 concurrent clients, zero overlapping inference, clean shutdown")
    print("SELFTEST PASS")
    return 0


def _timed(fn: Callable[[], dict[str, Any]], n: int = 5) -> tuple[dict[str, Any], str]:
    """Run once untimed, then n timed round trips. Fails on any not-ok reply."""
    res = fn()
    lat = []
    for _ in range(n):
        t0 = time.perf_counter()
        res = fn()
        lat.append((time.perf_counter() - t0) * 1e3)
        check(res["ok"], f"live RPC failed: {res}")
    return res, f"p50={statistics.median(lat):.1f} ms max={max(lat):.1f} ms (n={n})"


def run_selftest_live(cache_root: Path) -> int:
    import wave

    import cactus

    check(cactus.__version__ == "4.0.0", f"need cactus-compute 4.0.0, found {cactus.__version__}")
    t0 = time.perf_counter()
    engines = CactusEngines(cache_root)
    engines.preload()
    print(f"Loaded Whistle + Mirage + Needle 3 slice in {(time.perf_counter() - t0) * 1e3:.0f} ms")
    bridge, th = _start(engines)

    def show(name: str, res: dict[str, Any], lat: str) -> None:
        print(f"\n{name}: {lat}\n  {json.dumps(res, ensure_ascii=False)[:600]}")

    try:
        with Client("127.0.0.1", bridge.port) as c:
            check(len(c.call(OP_HELLO)[1]) == 32, "HELLO")

            # Whistle: 5 s in 32 KB chunks (synthetic tones, so only the plumbing is asserted)
            pcm = speech_like_pcm(5.0)
            res, lat = _timed(lambda: c.send_media(OP_ASR, ASR_HDR.pack(16000, 1, 16), pcm))
            check(res["samples"] == 80000 and res["duration_s"] == 5.0, "5 s ASR metadata")
            show("Whistle 5 s synthetic, 5 chunks", res, lat)

            # Whistle accuracy on recorded speech, sent as chunked 48 kHz big-endian PCM
            clip = Path("/usr/share/sounds/alsa/Front_Left.wav")
            if clip.is_file():
                with wave.open(str(clip)) as wf:
                    rate, ch, frames = wf.getframerate(), wf.getnchannels(), wf.readframes(wf.getnframes())
                be = np.frombuffer(frames, "<i2").astype(">i2").tobytes()
                res, lat = _timed(lambda: c.send_media(OP_ASR, ASR_HDR.pack(rate, ch, 16), be, flags=FLAG_PCM_BE))
                check("LEFT" in res["text"].upper(), f"speech transcript: {res['text']!r}")
                show(f"Whistle recorded speech, {rate} Hz s16be", res, lat)
            else:
                print("\nWhistle recorded speech: SKIPPED (no ALSA sample clip on this host)")

            # Mirage sketch OCR, dark and light, against the un-normalized dark baseline
            for label, dark, mode, floor in (("dark-bg SKETCH", True, VLM_SKETCH, 0.8),
                                             ("light-bg SKETCH", False, VLM_SKETCH, 0.8),
                                             ("dark-bg OCR (no inversion, baseline)", True, VLM_OCR, 0.0)):
                png = sketch_png(dark)
                res, lat = _timed(lambda: c.send_media(OP_VLM, VLM_HDR.pack(640, 480, IMG_PNG, mode), png), 3)
                rec = word_recall(res["ocr_text"])
                show(f"Mirage {label}, {len(png)} B PNG, word recall {rec:.2f}", res, lat)
                check(rec >= floor, f"{label} recall {rec:.2f} below {floor}")

            notes = (("HELLO",), ("MILK",), ("HI",), ("SEND", "TEA"), ("7+4",), ("LAMP",), ("TODO", "EMAIL"), ("NOTES",))
            hits = 0
            for i, lines in enumerate(notes):
                r = c.send_media(OP_VLM, VLM_HDR.pack(640, 430, IMG_PNG, VLM_SKETCH),
                                 encode_png(handwriting(lines, 3 + i % 3, i), 2))
                hits += r["ocr_text"].upper().split() == list(lines)
                print(f"    handwriting {' '.join(lines)!r} -> {r['ocr_text']!r} {r['objects']} {r['ms']} ms")
            check(hits >= len(notes) * 3 // 4, f"canvas-sized handwriting: {hits}/{len(notes)}")

            fixture = cache_root / "fixtures" / "mirage_hud_640x480.png"
            if fixture.is_file():
                res, lat = _timed(
                    lambda: c.send_media(OP_VLM, VLM_HDR.pack(640, 480, IMG_PNG, VLM_SCENE), fixture.read_bytes()), 3)
                check("ONLINE" in res["ocr_text"].upper(), "HUD fixture OCR")
                show("Mirage HUD fixture 640x480 RGB", res, lat)
            else:
                print("\nMirage HUD fixture: SKIPPED (run host_bench/generate_fixtures.py to create it)")

            tools = [
                {"name": "set_timer", "description": "Set a countdown timer", "parameters": {
                    "type": "object", "properties": {"minutes": {"type": "integer"}}, "required": ["minutes"]}},
                {"name": "launch_app", "description": "Launch a homebrew app by name", "parameters": {
                    "type": "object", "properties": {"name": {"type": "string"}}, "required": ["name"]}},
            ]
            want = [{"name": "set_timer", "arguments": {"minutes": 10}}]
            for layers in (10, 20):
                res, lat = _timed(lambda: c.tool(prompt="Set a timer for 10 minutes", tools=tools, layers=layers))
                check(res["calls"] == want and not res["abstained"], f"{layers}L tool call: {res}")
                show(f"Needle 3 {layers}L tool call", res, lat)
                res, lat = _timed(lambda: c.tool(prompt="asdf qwer", tools=tools, layers=layers), 3)
                check(res["abstained"] and res["calls"] == [] and res["suppressed_calls"], f"{layers}L abstain: {res}")
                show(f"Needle 3 {layers}L abstain", res, lat)

            # All three engines at once from separate connections
            sketch, results = sketch_png(True), {}

            def worker(name: str, fn: Callable[[Client], dict[str, Any]]) -> None:
                with Client("127.0.0.1", bridge.port) as cc:
                    results[name] = fn(cc)

            jobs = {
                "asr": lambda cc: cc.send_media(OP_ASR, ASR_HDR.pack(16000, 1, 16), pcm),
                "vlm": lambda cc: cc.send_media(OP_VLM, VLM_HDR.pack(640, 480, IMG_PNG, VLM_SKETCH), sketch),
                "tool": lambda cc: cc.tool(prompt="Set a timer for 10 minutes", tools=tools),
            }
            threads = [threading.Thread(target=worker, args=kv) for kv in jobs.items()]
            for t in threads:
                t.start()
            for t in threads:
                t.join()
            check(len(results) == 3 and all(r["ok"] for r in results.values()), f"concurrent engines: {results}")
            print("\nConcurrent ASR + VLM + tool call from 3 connections: ok")
    finally:
        bridge.stop_event.set()
        th.join(15)
    print("SELFTEST-LIVE PASS")
    return 0


def _is_loopback_host(host: str) -> bool:
    h = host.strip().strip("[]").lower()
    if h == "localhost":
        return True
    try:
        return ipaddress.ip_address(h).is_loopback
    except ValueError:
        return False


def main() -> int:
    ap = argparse.ArgumentParser(description="WMSH bridge for Whistle, Mirage, and Needle 3")
    ap.add_argument("--host", default="127.0.0.1",
                    help="bind address (default: 127.0.0.1; non-loopback requires --allow or --allow-any)")
    ap.add_argument("--port", type=int, default=DEFAULT_PORT)
    ap.add_argument("--allow", metavar="IP", action="append", default=[],
                    type=_norm_ip, help="accept only this client IP (repeatable; or set WAI_BRIDGE_ALLOW=ip1,ip2)")
    ap.add_argument("--allow-any", action="store_true",
                    help="allow any LAN client when bound to a non-loopback --host (trusted LAN only)")
    ap.add_argument("--cache-dir", help="model cache root (default: host_bench/.cache, else $XDG_CACHE_HOME)")
    ap.add_argument("--lazy", action="store_true", help="listen immediately and load models on first use")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--ping", metavar="HOST:PORT", help="probe a running bridge, exit 0 when healthy")
    mode.add_argument("--selftest", action="store_true")
    mode.add_argument("--selftest-live", action="store_true")
    args = ap.parse_args()

    if args.ping:
        return ping(args.ping)
    if args.selftest:
        return run_selftest()
    env_allow = [ _norm_ip(x) for x in os.environ.get("WAI_BRIDGE_ALLOW", "").split(",") if x.strip() ]
    allow_ips = tuple(dict.fromkeys([*args.allow, *env_allow]))
    if not _is_loopback_host(args.host) and not allow_ips and not args.allow_any:
        ap.error("non-loopback --host requires --allow <WII_LAN_IP> (or WAI_BRIDGE_ALLOW, or explicit --allow-any)")
    cache_root = setup_env(args.cache_dir)
    if args.selftest_live:
        return run_selftest_live(cache_root)

    engines = CactusEngines(cache_root)
    if not args.lazy:
        log("loading models (first run downloads them)")
        engines.preload()
    bridge = Bridge(engines, args.host, args.port, allow=allow_ips)
    if not allow_ips and not _is_loopback_host(args.host):
        log("warning: --allow-any enabled; any device on this network can use the bridge")
    for sig in (signal.SIGINT, signal.SIGTERM):
        signal.signal(sig, lambda *_: bridge.stop_event.set())
    log(f"listening on {args.host}:{bridge.port}")
    bridge.serve_forever()
    log("stopped")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
