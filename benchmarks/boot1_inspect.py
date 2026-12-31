#!/usr/bin/env python3
"""Hash and strings inspect for a copied BootMii boot1 dump.

Looks for the dual-rank MEM2 constants 0x0d8b4200 and 0x80003118 as
big-endian words. Does not decrypt NAND, does not read keys.bin, and
does not touch the console.

Usage:
  python3 benchmarks/boot1_inspect.py --selftest
  python3 benchmarks/boot1_inspect.py --dump /path/to/boot1.bin
"""
from __future__ import annotations

import argparse
import hashlib
import os
import sys
import tempfile

NAND_SIZE = 0x21000000
NAND_SIZE_WITH_SPARE = NAND_SIZE + 0x400
PROBE_A = bytes.fromhex("0d8b4200")
PROBE_B = bytes.fromhex("80003118")
ASCII_MARKERS = (b"boot1", b"BOOT1", b"Nintendo", b"MEM2")


def sha256_file(path: str) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        while True:
            chunk = handle.read(1024 * 1024)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def find_all(blob: bytes, needle: bytes) -> list[int]:
    hits = []
    start = 0
    while True:
        idx = blob.find(needle, start)
        if idx < 0:
            return hits
        hits.append(idx)
        start = idx + 1


def inspect_blob(blob: bytes) -> dict:
    return {
        "size": len(blob),
        "probe_0d8b4200": find_all(blob, PROBE_A),
        "probe_80003118": find_all(blob, PROBE_B),
        "ascii_hits": {
            marker.decode("ascii"): blob.find(marker) for marker in ASCII_MARKERS if marker in blob
        },
        "looks_like_nand": len(blob) in (NAND_SIZE, NAND_SIZE_WITH_SPARE),
    }


def inspect_path(path: str) -> dict:
    with open(path, "rb") as handle:
        blob = handle.read()
    result = inspect_blob(blob)
    result["sha256"] = sha256_file(path)
    result["path"] = os.path.basename(path)
    return result


def selftest() -> int:
    fails = 0
    fixture = b"XXXX" + PROBE_A + b"YYYY" + PROBE_B + b"boot1-fixture"
    got = inspect_blob(fixture)
    if got["probe_0d8b4200"] != [4]:
        fails += 1
    if got["probe_80003118"] != [12]:
        fails += 1
    if "boot1" not in got["ascii_hits"]:
        fails += 1
    empty = inspect_blob(b"\x00" * 64)
    if empty["probe_0d8b4200"] or empty["probe_80003118"]:
        fails += 1
    if empty["looks_like_nand"]:
        fails += 1
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "boot1.bin")
        with open(path, "wb") as handle:
            handle.write(fixture)
        dumped = inspect_path(path)
        if dumped["sha256"] != hashlib.sha256(fixture).hexdigest():
            fails += 1
        if dumped["size"] != len(fixture):
            fails += 1
    if fails:
        print(f"boot1_inspect selftest FAIL ({fails})")
        return 1
    print("boot1_inspect selftest PASS")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Inspect a copied BootMii boot1 dump")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--dump", help="path to a copied boot1 dump (not a live NAND read)")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    if not args.dump:
        ap.error("--dump is required unless --selftest")
    if not os.path.isfile(args.dump):
        print(f"missing dump: {args.dump}", file=sys.stderr)
        return 2
    result = inspect_path(args.dump)
    print(f"file={result['path']}")
    print(f"size={result['size']}")
    print(f"sha256={result['sha256']}")
    if result["looks_like_nand"]:
        print("note=this looks like a full NAND image; extract boot1 before treating constants as boot1 evidence")
    print(f"probe_0d8b4200_offsets={result['probe_0d8b4200']}")
    print(f"probe_80003118_offsets={result['probe_80003118']}")
    print(f"ascii_hits={result['ascii_hits']}")
    both = bool(result["probe_0d8b4200"] and result["probe_80003118"])
    print(f"dual_rank_probe_constants={'present' if both else 'absent'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
