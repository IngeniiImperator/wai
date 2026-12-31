#!/usr/bin/env python3
"""Copy-only BootMii NAND archive helper for a mounted Wii SD card.

Copies SD-root nand.bin and keys.bin into SD:/wai/nand-archive/. Never opens
console NAND, OTP, or SEEPROM. Stdlib only.

Usage:
  python3 nand_archive.py --selftest
  python3 nand_archive.py status --sd /path/to/sd
  python3 nand_archive.py archive --sd /path/to/sd [--label 4.3U] [--usb /path/to/usb]
  python3 nand_archive.py restore --sd /path/to/sd --from golden
  python3 nand_archive.py usb-copy --sd /path/to/sd --usb /path/to/usb
"""
from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import sys
import tempfile
from datetime import date
from typing import Callable

NAND_NAME = "nand.bin"
KEYS_NAME = "keys.bin"
ARCHIVE_REL = os.path.join("wai", "nand-archive")
GOLDEN = "golden"
NAND_SIZE = 0x21000000
NAND_SIZE_WITH_KEYS = NAND_SIZE + 0x400
KEYS_SIZE = 1024
MIN_FREE_BYTES = 530 * 1024 * 1024
LABEL_RE = re.compile(r"^[A-Za-z0-9._-]{1,32}$")
CHUNK = 1024 * 1024

DiskUsage = Callable[[str], shutil._ntuple_diskusage]


class ArchiveError(Exception):
    """Fail-closed archive or restore error."""


def sha256_file(path: str) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        while True:
            chunk = handle.read(CHUNK)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def copy_file(src: str, dst: str) -> None:
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    with open(src, "rb") as incoming, open(dst, "wb") as outgoing:
        while True:
            chunk = incoming.read(CHUNK)
            if not chunk:
                break
            outgoing.write(chunk)
        outgoing.flush()
        os.fsync(outgoing.fileno())


def pair_paths(root: str) -> tuple[str, str]:
    return os.path.join(root, NAND_NAME), os.path.join(root, KEYS_NAME)


def archive_root(sd_root: str) -> str:
    return os.path.join(sd_root, ARCHIVE_REL)


def require_pair(root: str, fixture: bool) -> tuple[str, str, int, int]:
    nand_path, keys_path = pair_paths(root)
    if not os.path.isfile(nand_path):
        raise ArchiveError(f"missing {nand_path}")
    if not os.path.isfile(keys_path):
        raise ArchiveError(f"missing {keys_path}")
    nand_size = os.path.getsize(nand_path)
    keys_size = os.path.getsize(keys_path)
    if fixture:
        if nand_size <= 0 or keys_size <= 0:
            raise ArchiveError("fixture nand.bin and keys.bin must be non-empty")
        return nand_path, keys_path, nand_size, keys_size
    if nand_size not in (NAND_SIZE, NAND_SIZE_WITH_KEYS):
        raise ArchiveError(
            f"{nand_path} is {nand_size} B; expected {NAND_SIZE} or {NAND_SIZE_WITH_KEYS}"
        )
    if keys_size != KEYS_SIZE:
        raise ArchiveError(f"{keys_path} is {keys_size} B; expected {KEYS_SIZE}")
    return nand_path, keys_path, nand_size, keys_size


def free_bytes(path: str, disk_usage: DiskUsage) -> int:
    probe = path
    while probe and not os.path.exists(probe):
        parent = os.path.dirname(probe)
        if parent == probe:
            break
        probe = parent
    return int(disk_usage(probe or path).free)


def require_free(path: str, needed: int, disk_usage: DiskUsage) -> None:
    available = free_bytes(path, disk_usage)
    if available < needed:
        raise ArchiveError(
            f"free space {available} B is below required {needed} B at {path}"
        )


def sanitize_label(label: str | None) -> str:
    if not label:
        return ""
    if not LABEL_RE.match(label):
        raise ArchiveError("label must be 1-32 chars of A-Z, a-z, 0-9, ., _, or -")
    return label


def golden_ready(sd_root: str) -> bool:
    folder = os.path.join(archive_root(sd_root), GOLDEN)
    nand_path, keys_path = pair_paths(folder)
    return os.path.isfile(nand_path) and os.path.isfile(keys_path)


def next_archive_dir(sd_root: str, label: str | None, today: str) -> str:
    base = archive_root(sd_root)
    if not golden_ready(sd_root):
        return os.path.join(base, GOLDEN)
    clean = sanitize_label(label)
    stem = f"{today}-{clean}" if clean else today
    candidate = os.path.join(base, stem)
    if not os.path.exists(candidate):
        return candidate
    index = 2
    while True:
        candidate = os.path.join(base, f"{stem}-{index}")
        if not os.path.exists(candidate):
            return candidate
        index += 1


def verify_copy(src: str, dst: str) -> str:
    src_hash = sha256_file(src)
    dst_hash = sha256_file(dst)
    if src_hash != dst_hash:
        raise ArchiveError(f"SHA-256 mismatch after copy: {src} -> {dst}")
    if os.path.getsize(src) != os.path.getsize(dst):
        raise ArchiveError(f"size mismatch after copy: {src} -> {dst}")
    return src_hash


def copy_pair(src_root: str, dst_root: str, fixture: bool) -> dict[str, str]:
    src_nand, src_keys, _, _ = require_pair(src_root, fixture)
    os.makedirs(dst_root, exist_ok=True)
    dst_nand, dst_keys = pair_paths(dst_root)
    copy_file(src_nand, dst_nand)
    copy_file(src_keys, dst_keys)
    return {
        "nand_sha256": verify_copy(src_nand, dst_nand),
        "keys_sha256": verify_copy(src_keys, dst_keys),
        "nand_bytes": str(os.path.getsize(dst_nand)),
        "keys_bytes": str(os.path.getsize(dst_keys)),
    }


def archive_sd(
    sd_root: str,
    label: str | None = None,
    usb_root: str | None = None,
    fixture: bool = False,
    min_free: int = MIN_FREE_BYTES,
    today: str | None = None,
    disk_usage: DiskUsage = shutil.disk_usage,
) -> dict[str, str]:
    sd_root = os.path.abspath(sd_root)
    nand_path, keys_path, nand_size, keys_size = require_pair(sd_root, fixture)
    dest = next_archive_dir(sd_root, label, today or date.today().isoformat())
    if os.path.basename(dest) == GOLDEN and golden_ready(sd_root):
        raise ArchiveError("golden/ already exists and is immutable")
    needed = max(min_free, nand_size + keys_size)
    require_free(sd_root, needed, disk_usage)
    hashes = copy_pair(sd_root, dest, fixture)
    result = {
        "action": "archive",
        "dest": dest,
        "source_nand": nand_path,
        "source_keys": keys_path,
        **hashes,
    }
    if usb_root:
        usb_info = usb_copy(sd_root, usb_root, fixture, min_free, disk_usage)
        result["usb_dest"] = usb_info["dest"]
    return result


def restore_sd(
    sd_root: str,
    source_name: str,
    fixture: bool = False,
    min_free: int = MIN_FREE_BYTES,
    today: str | None = None,
    disk_usage: DiskUsage = shutil.disk_usage,
) -> dict[str, str]:
    sd_root = os.path.abspath(sd_root)
    source_name = source_name.strip().strip("/")
    if not source_name or "/" in source_name or source_name in (".", ".."):
        raise ArchiveError("restore source must be a single archive folder name")
    src_root = os.path.join(archive_root(sd_root), source_name)
    require_pair(src_root, fixture)
    archived_current = ""
    root_nand, root_keys = pair_paths(sd_root)
    if os.path.isfile(root_nand) and os.path.isfile(root_keys):
        current = archive_sd(
            sd_root,
            label="pre-restore",
            fixture=fixture,
            min_free=min_free,
            today=today,
            disk_usage=disk_usage,
        )
        archived_current = current["dest"]
    nand_size = os.path.getsize(os.path.join(src_root, NAND_NAME))
    keys_size = os.path.getsize(os.path.join(src_root, KEYS_NAME))
    require_free(sd_root, max(min_free, nand_size + keys_size), disk_usage)
    staging = os.path.join(archive_root(sd_root), ".restore-staging")
    if os.path.isdir(staging):
        shutil.rmtree(staging)
    hashes = copy_pair(src_root, staging, fixture)
    os.replace(os.path.join(staging, NAND_NAME), root_nand)
    os.replace(os.path.join(staging, KEYS_NAME), root_keys)
    shutil.rmtree(staging, ignore_errors=True)
    verify_copy(os.path.join(src_root, NAND_NAME), root_nand)
    verify_copy(os.path.join(src_root, KEYS_NAME), root_keys)
    return {
        "action": "restore",
        "from": src_root,
        "archived_current": archived_current,
        **hashes,
    }


def usb_copy(
    sd_root: str,
    usb_root: str,
    fixture: bool = False,
    min_free: int = MIN_FREE_BYTES,
    disk_usage: DiskUsage = shutil.disk_usage,
) -> dict[str, str]:
    sd_root = os.path.abspath(sd_root)
    usb_root = os.path.abspath(usb_root)
    src = archive_root(sd_root)
    if not os.path.isdir(src):
        raise ArchiveError(f"missing archive tree {src}")
    dest = archive_root(usb_root)
    total = 0
    for dirpath, _, filenames in os.walk(src):
        for name in filenames:
            total += os.path.getsize(os.path.join(dirpath, name))
    require_free(usb_root, max(min_free if not fixture else total, total), disk_usage)
    if os.path.isdir(dest):
        shutil.rmtree(dest)
    shutil.copytree(src, dest)
    for dirpath, _, filenames in os.walk(src):
        rel = os.path.relpath(dirpath, src)
        for name in filenames:
            src_file = os.path.join(dirpath, name)
            dst_file = os.path.join(dest, rel, name) if rel != "." else os.path.join(dest, name)
            verify_copy(src_file, dst_file)
    return {"action": "usb-copy", "dest": dest, "bytes": str(total)}


def status_sd(sd_root: str, disk_usage: DiskUsage = shutil.disk_usage) -> dict[str, object]:
    sd_root = os.path.abspath(sd_root)
    nand_path, keys_path = pair_paths(sd_root)
    archives = []
    base = archive_root(sd_root)
    if os.path.isdir(base):
        for name in sorted(os.listdir(base)):
            folder = os.path.join(base, name)
            if os.path.isdir(folder) and not name.startswith("."):
                archives.append(name)
    return {
        "sd": sd_root,
        "nand_present": os.path.isfile(nand_path),
        "keys_present": os.path.isfile(keys_path),
        "golden_present": golden_ready(sd_root),
        "archives": archives,
        "free_bytes": free_bytes(sd_root, disk_usage),
        "min_free_bytes": MIN_FREE_BYTES,
    }


def write_fixture_pair(root: str, nand_payload: bytes, keys_payload: bytes) -> None:
    os.makedirs(root, exist_ok=True)
    with open(os.path.join(root, NAND_NAME), "wb") as handle:
        handle.write(nand_payload)
    with open(os.path.join(root, KEYS_NAME), "wb") as handle:
        handle.write(keys_payload)


def run_selftest() -> int:
    failures = 0

    def check(ok: bool, message: str) -> None:
        nonlocal failures
        if ok:
            print(f"PASS {message}")
        else:
            failures += 1
            print(f"FAIL {message}")

    with tempfile.TemporaryDirectory(prefix="nand-archive-") as tmp:
        sd_root = os.path.join(tmp, "sd")
        usb_root = os.path.join(tmp, "usb")
        os.makedirs(sd_root)
        os.makedirs(usb_root)
        write_fixture_pair(sd_root, b"NAND-DUMP-ONE", b"KEYS-ONE-PADDED!!")

        first = archive_sd(sd_root, label="4.3U", fixture=True, min_free=1, today="2026-12-31")
        check(first["dest"].endswith(os.path.join(ARCHIVE_REL, GOLDEN)), "first archive lands in golden/")
        golden_nand = os.path.join(sd_root, ARCHIVE_REL, GOLDEN, NAND_NAME)
        golden_hash = sha256_file(golden_nand)

        write_fixture_pair(sd_root, b"NAND-DUMP-TWO", b"KEYS-ONE-PADDED!!")
        second = archive_sd(sd_root, label="4.3U", fixture=True, min_free=1, today="2026-12-31")
        check(
            second["dest"].endswith(os.path.join(ARCHIVE_REL, "2026-12-31-4.3U")),
            "second archive uses dated folder",
        )
        check(sha256_file(golden_nand) == golden_hash, "golden/ survives a later root dump")

        write_fixture_pair(sd_root, b"NAND-DUMP-THREE", b"KEYS-ONE-PADDED!!")
        restored = restore_sd(
            sd_root, GOLDEN, fixture=True, min_free=1, today="2026-12-31"
        )
        with open(os.path.join(sd_root, NAND_NAME), "rb") as handle:
            root_nand = handle.read()
        check(root_nand == b"NAND-DUMP-ONE", "restore staging copies golden/ back to SD root")
        check(bool(restored["archived_current"]), "restore archives the current root pair first")
        check(sha256_file(golden_nand) == golden_hash, "golden/ stays unchanged after restore")

        usb = usb_copy(sd_root, usb_root, fixture=True, min_free=1)
        usb_golden = os.path.join(usb_root, ARCHIVE_REL, GOLDEN, NAND_NAME)
        check(os.path.isfile(usb_golden), "USB overflow copies archive folders")
        check(sha256_file(usb_golden) == golden_hash, "USB golden/ hash matches SD golden/")
        check(os.path.isdir(os.path.join(sd_root, "wai")), "live SD catalog root stays on SD")

        def no_space(_path: str) -> shutil._ntuple_diskusage:
            return shutil._ntuple_diskusage(total=100, used=100, free=0)

        try:
            archive_sd(
                sd_root,
                label="full",
                fixture=True,
                min_free=530 * 1024 * 1024,
                today="2026-12-31",
                disk_usage=no_space,
            )
            check(False, "fail closed when free space is below the minimum")
        except ArchiveError as exc:
            check("free space" in str(exc), "fail closed when free space is below the minimum")

        missing = os.path.join(tmp, "empty-sd")
        os.makedirs(missing)
        try:
            archive_sd(missing, fixture=True, min_free=1)
            check(False, "fail closed when SD-root pair is missing")
        except ArchiveError as exc:
            check("missing" in str(exc), "fail closed when SD-root pair is missing")

        info = status_sd(sd_root)
        check(info["golden_present"] is True, "status reports golden/")
        check("golden" in info["archives"], "status lists archive folders")

    if failures:
        print(f"SELFTEST FAIL {failures}")
        return 1
    print("SELFTEST PASS")
    return 0


def print_result(result: dict[str, object]) -> None:
    for key, value in result.items():
        print(f"{key}={value}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Copy-only BootMii NAND archive helper")
    parser.add_argument("--selftest", action="store_true")
    sub = parser.add_subparsers(dest="cmd")

    status = sub.add_parser("status")
    status.add_argument("--sd", required=True)

    archive = sub.add_parser("archive")
    archive.add_argument("--sd", required=True)
    archive.add_argument("--label")
    archive.add_argument("--usb")
    archive.add_argument("--fixture", action="store_true")

    restore = sub.add_parser("restore")
    restore.add_argument("--sd", required=True)
    restore.add_argument("--from", dest="source_name", required=True)
    restore.add_argument("--fixture", action="store_true")

    usb = sub.add_parser("usb-copy")
    usb.add_argument("--sd", required=True)
    usb.add_argument("--usb", required=True)
    usb.add_argument("--fixture", action="store_true")

    args = parser.parse_args()
    if args.selftest:
        return run_selftest()
    if not args.cmd:
        parser.error("command required unless --selftest is set")
    try:
        if args.cmd == "status":
            print_result(status_sd(args.sd))
        elif args.cmd == "archive":
            print_result(
                archive_sd(
                    args.sd,
                    label=args.label,
                    usb_root=args.usb,
                    fixture=args.fixture,
                    min_free=1 if args.fixture else MIN_FREE_BYTES,
                )
            )
        elif args.cmd == "restore":
            print_result(
                restore_sd(
                    args.sd,
                    args.source_name,
                    fixture=args.fixture,
                    min_free=1 if args.fixture else MIN_FREE_BYTES,
                )
            )
        elif args.cmd == "usb-copy":
            print_result(
                usb_copy(
                    args.sd,
                    args.usb,
                    fixture=args.fixture,
                    min_free=1 if args.fixture else MIN_FREE_BYTES,
                )
            )
    except ArchiveError as exc:
        print(f"ERROR {exc}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
