#!/usr/bin/env python3
"""Deterministic synthetic fixture generator for the Cactus v4.0.0 Linux host suite.

Stdlib-only generator producing:
  - 16 kHz 16-bit mono PCM WAV clips (1.0s, 5.0s, 15.0s speech-like formant +
    amplitude-modulated bursts, plus 1.0s silence boundary clip) via stdlib `wave`.
  - 640x480 8-bit RGB PNG images (synthetic receipt table, status HUD badge,
    and bar chart with crisp bitmap glyphs) via stdlib `zlib` + `struct`.

Outputs go into `.cache/fixtures/` by default (gitignored) so zero binary blobs
ever appear as untracked artifacts in git.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import struct
import sys
import wave
import zlib

SAMPLE_RATE = 16000

# Minimal 5x7 uppercase/digit/symbol bitmap font (5 columns wide, 7 rows tall; each row is 5-bit mask)
FONT_5X7: dict[str, tuple[int, ...]] = {
    " ": (0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00),
    "0": (0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E),
    "1": (0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E),
    "2": (0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F),
    "3": (0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E),
    "4": (0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02),
    "5": (0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E),
    "6": (0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E),
    "7": (0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08),
    "8": (0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E),
    "9": (0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C),
    "A": (0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),
    "B": (0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E),
    "C": (0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E),
    "D": (0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C),
    "E": (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F),
    "F": (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10),
    "G": (0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F),
    "H": (0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),
    "I": (0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E),
    "K": (0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11),
    "L": (0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F),
    "M": (0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11),
    "N": (0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11),
    "O": (0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),
    "P": (0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10),
    "Q": (0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D),
    "R": (0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11),
    "S": (0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E),
    "T": (0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04),
    "U": (0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),
    "V": (0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04),
    "W": (0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11),
    "X": (0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11),
    "Y": (0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04),
    ":": (0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00),
    ".": (0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C),
    "-": (0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00),
    "$": (0x04, 0x0F, 0x14, 0x0E, 0x05, 0x1E, 0x04),
    "%": (0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03),
}


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def write_wav_pcm16(path: str, samples: list[int]) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(SAMPLE_RATE)
        wf.writeframes(struct.pack(f"<{len(samples)}h", *samples))


def synth_speech_like_samples(duration_s: float, seed_phase: float = 0.0) -> list[int]:
    """Deterministic 16 kHz formant-modulated syllable bursts + pause boundaries."""
    n = int(round(duration_s * SAMPLE_RATE))
    out = [0] * n
    for i in range(n):
        t = i / SAMPLE_RATE
        # 4 Hz syllabic envelope with crisp pauses every 1.25s
        syllable = 0.5 * (1.0 + math.sin(2.0 * math.pi * 3.8 * t + seed_phase))
        pause_gate = 1.0 if (t % 1.25) < 0.95 else 0.0
        env = (syllable ** 1.6) * pause_gate
        # Fundamental pitch gliding 125..155 Hz + vocal formants ~520 Hz & ~1450 Hz
        f0 = 135.0 + 18.0 * math.sin(2.0 * math.pi * 0.7 * t)
        sig = (
            0.50 * math.sin(2.0 * math.pi * f0 * t)
            + 0.30 * math.sin(2.0 * math.pi * 520.0 * t)
            + 0.20 * math.sin(2.0 * math.pi * 1450.0 * t)
        )
        val = int(max(-32767, min(32767, round(env * sig * 14000.0))))
        out[i] = val
    return out


def _png_chunk(tag: bytes, payload: bytes) -> bytes:
    crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)


def write_rgb_png(path: str, width: int, height: int, rgb: bytearray) -> None:
    assert len(rgb) == width * height * 3
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    stride = width * 3
    raw_rows = bytearray()
    for y in range(height):
        raw_rows.append(0)  # filter type 0 (None)
        raw_rows.extend(rgb[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(raw_rows), level=6)
    png = b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", ihdr) + _png_chunk(b"IDAT", idat) + _png_chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def decode_rgb_png(path: str) -> tuple[int, int, bytes]:
    """Pure-stdlib 8-bit RGB PNG decoder supporting filters 0..4."""
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path} is not a PNG")
    pos = 8
    width = height = 0
    idat = bytearray()
    while pos + 8 <= len(data):
        ln, tag = struct.unpack_from(">I4s", data, pos)
        payload = data[pos + 8 : pos + 8 + ln]
        pos += 12 + ln
        if tag == b"IHDR":
            width, height, bit_depth, color_type, _, _, _ = struct.unpack(">IIBBBBB", payload)
            if bit_depth != 8 or color_type != 2:
                raise ValueError(f"unsupported PNG format depth={bit_depth} color={color_type}")
        elif tag == b"IDAT":
            idat.extend(payload)
        elif tag == b"IEND":
            break
    raw = zlib.decompress(bytes(idat))
    stride = width * 3
    out = bytearray(width * height * 3)
    in_off = 0
    for y in range(height):
        flt = raw[in_off]
        in_off += 1
        row = raw[in_off : in_off + stride]
        in_off += stride
        out_off = y * stride
        if flt == 0:
            out[out_off : out_off + stride] = row
        else:
            for x in range(stride):
                a = out[out_off + x - 3] if x >= 3 else 0
                b = out[out_off - stride + x] if y > 0 else 0
                c = out[out_off - stride + x - 3] if (y > 0 and x >= 3) else 0
                if flt == 1:
                    v = (row[x] + a) & 0xFF
                elif flt == 2:
                    v = (row[x] + b) & 0xFF
                elif flt == 3:
                    v = (row[x] + ((a + b) >> 1)) & 0xFF
                elif flt == 4:
                    p = a + b - c
                    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                    pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                    v = (row[x] + pr) & 0xFF
                else:
                    raise ValueError(f"unsupported PNG filter {flt}")
                out[out_off + x] = v
    return width, height, bytes(out)


class Canvas:
    def __init__(self, width: int = 640, height: int = 480, bg: tuple[int, int, int] = (248, 250, 252)):
        self.w = width
        self.h = height
        self.buf = bytearray(bytes(bg) * (width * height))

    def fill_rect(self, x0: int, y0: int, x1: int, y1: int, color: tuple[int, int, int]) -> None:
        r, g, b = color
        x0, x1 = max(0, x0), min(self.w, x1)
        y0, y1 = max(0, y0), min(self.h, y1)
        row = bytes((r, g, b)) * max(0, x1 - x0)
        if not row:
            return
        stride = self.w * 3
        for y in range(y0, y1):
            off = y * stride + x0 * 3
            self.buf[off : off + len(row)] = row

    def draw_text(self, x: int, y: int, text: str, scale: int = 3, color: tuple[int, int, int] = (15, 23, 42)) -> None:
        cx = x
        for ch in text.upper():
            glyph = FONT_5X7.get(ch, FONT_5X7[" "])
            for ry, mask in enumerate(glyph):
                for rx in range(5):
                    if (mask >> (4 - rx)) & 1:
                        self.fill_rect(cx + rx * scale, y + ry * scale, cx + (rx + 1) * scale, y + (ry + 1) * scale, color)
            cx += 6 * scale


def make_receipt_png(path: str) -> list[str]:
    c = Canvas(640, 480, (255, 255, 255))
    c.fill_rect(40, 30, 600, 450, (250, 250, 250))
    c.fill_rect(40, 30, 600, 34, (30, 41, 59))
    c.fill_rect(40, 446, 600, 450, (30, 41, 59))
    c.fill_rect(60, 105, 580, 108, (100, 116, 139))
    c.fill_rect(60, 315, 580, 318, (100, 116, 139))
    c.draw_text(70, 55, "INVOICE 2026-0419", scale=4, color=(15, 23, 42))
    c.draw_text(70, 130, "ITEM          QTY   PRICE", scale=3, color=(51, 65, 85))
    c.draw_text(70, 180, "COFFEE BEANS   2   $18.00", scale=3, color=(15, 23, 42))
    c.draw_text(70, 230, "OAT MILK       1   $21.10", scale=3, color=(15, 23, 42))
    c.draw_text(70, 340, "TAX                $3.40", scale=3, color=(15, 23, 42))
    c.draw_text(70, 390, "TOTAL              $42.50", scale=4, color=(15, 23, 42))
    write_rgb_png(path, 640, 480, c.buf)
    return ["INVOICE", "2026-0419", "42.50", "3.40", "TOTAL"]


def make_hud_png(path: str) -> list[str]:
    c = Canvas(640, 480, (15, 23, 42))
    c.fill_rect(40, 40, 600, 440, (30, 41, 59))
    c.fill_rect(60, 60, 220, 120, (22, 163, 74))
    c.draw_text(78, 78, "ONLINE", scale=4, color=(255, 255, 255))
    c.draw_text(60, 160, "NODE: WII-01", scale=4, color=(226, 232, 240))
    c.draw_text(60, 230, "MEM2: 53.8", scale=4, color=(56, 189, 248))
    c.draw_text(60, 300, "TEMP: 41C", scale=4, color=(250, 204, 21))
    c.draw_text(60, 370, "LOAD: 24%", scale=4, color=(226, 232, 240))
    write_rgb_png(path, 640, 480, c.buf)
    return ["ONLINE", "WII-01", "53.8", "41C"]


def make_barchart_png(path: str) -> list[str]:
    c = Canvas(640, 480, (255, 255, 255))
    c.draw_text(110, 36, "NEEDLE 3 DEPTH", scale=4, color=(15, 23, 42))
    # Axes
    c.fill_rect(100, 90, 104, 380, (30, 41, 59))
    c.fill_rect(100, 376, 580, 380, (30, 41, 59))
    c.draw_text(32, 90, "100", scale=3, color=(71, 85, 105))
    c.draw_text(48, 230, "50", scale=3, color=(71, 85, 105))
    c.draw_text(64, 365, "0", scale=3, color=(71, 85, 105))
    bars = [
        ("2L", 80, (148, 163, 184)),
        ("6L", 160, (59, 130, 246)),
        ("10L", 220, (16, 185, 129)),
        ("20L", 265, (99, 102, 241)),
    ]
    for idx, (label, bh, color) in enumerate(bars):
        x0 = 140 + idx * 110
        c.fill_rect(x0, 376 - bh, x0 + 64, 376, color)
        c.draw_text(x0 + 8, 396, label, scale=3, color=(15, 23, 42))
    write_rgb_png(path, 640, 480, c.buf)
    return ["NEEDLE", "2L", "6L", "10L", "20L"]


def generate_all(out_dir: str) -> dict:
    os.makedirs(out_dir, exist_ok=True)
    wav_specs = [
        ("whistle_1s.wav", 1.0, False, 0.0),
        ("whistle_5s.wav", 5.0, False, 0.4),
        ("whistle_15s.wav", 15.0, False, 0.9),
        ("whistle_silence_1s.wav", 1.0, True, 0.0),
    ]
    wav_meta = []
    for name, dur, silent, phase in wav_specs:
        path = os.path.join(out_dir, name)
        samples = [0] * int(round(dur * SAMPLE_RATE)) if silent else synth_speech_like_samples(dur, phase)
        write_wav_pcm16(path, samples)
        wav_meta.append({
            "filename": name,
            "path": path,
            "duration_s": dur,
            "silent": silent,
            "bytes": os.path.getsize(path),
            "sha256": sha256_file(path),
        })

    png_specs = [
        ("mirage_receipt_640x480.png", "receipt", make_receipt_png),
        ("mirage_hud_640x480.png", "hud_badge", make_hud_png),
        ("mirage_barchart_640x480.png", "bar_chart", make_barchart_png),
    ]
    png_meta = []
    for name, kind, fn in png_specs:
        path = os.path.join(out_dir, name)
        expected_tokens = fn(path)
        png_meta.append({
            "filename": name,
            "path": path,
            "kind": kind,
            "width": 640,
            "height": 480,
            "expected_tokens": expected_tokens,
            "bytes": os.path.getsize(path),
            "sha256": sha256_file(path),
        })

    manifest = {"wav": wav_meta, "png": png_meta}
    mpath = os.path.join(out_dir, "media_manifest.json")
    with open(mpath, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")
    return manifest


def main() -> int:
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", default=os.path.join(here, ".cache", "fixtures"))
    args = ap.parse_args()
    manifest = generate_all(args.out_dir)
    print(json.dumps(manifest, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
