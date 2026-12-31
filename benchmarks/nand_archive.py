#!/usr/bin/env python3
"""Copy-only BootMii NAND archive helper for mounted Wii SD and USB volumes.

Copies nand.bin and keys.bin into SD:/wai/nand-archive/ and/or USB:/wai/nand-archive/.
Never opens console NAND, OTP, or SEEPROM. Stdlib only.

Usage:
  python3 nand_archive.py --selftest
  python3 nand_archive.py status --sd /path/to/sd [--usb /path/to/usb]
  python3 nand_archive.py archive --sd /path/to/sd [--usb /path/to/usb] [--to sd|usb|both] [--label 4.3U]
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


def pair_present(root: str) -> bool:
    nand_path, keys_path = pair_paths(root)
    return os.path.isfile(nand_path) and os.path.isfile(keys_path)


def find_source(sd_root: str | None, usb_root: str | None) -> str:
    if sd_root and pair_present(sd_root):
        return os.path.abspath(sd_root)
    if usb_root and pair_present(usb_root):
        return os.path.abspath(usb_root)
    raise ArchiveError("missing nand.bin and keys.bin on SD and USB")


def parse_dests(to: str | None, usb_root: str | None) -> list[str]:
    choice = (to or ("both" if usb_root else "sd")).strip().lower()
    if choice not in ("sd", "usb", "both"):
        raise ArchiveError("destination must be sd, usb, or both")
    dests = []
    if choice in ("sd", "both"):
        dests.append("sd")
    if choice in ("usb", "both"):
        dests.append("usb")
    return dests


def archive_to(
    src_root: str,
    dest_root: str,
    label: str | None = None,
    fixture: bool = False,
    min_free: int = MIN_FREE_BYTES,
    today: str | None = None,
    disk_usage: DiskUsage = shutil.disk_usage,
) -> dict[str, str]:
    src_root = os.path.abspath(src_root)
    dest_root = os.path.abspath(dest_root)
    nand_path, keys_path, nand_size, keys_size = require_pair(src_root, fixture)
    dest = next_archive_dir(dest_root, label, today or date.today().isoformat())
    if os.path.basename(dest) == GOLDEN and golden_ready(dest_root):
        raise ArchiveError("golden/ already exists and is immutable")
    needed = max(min_free, nand_size + keys_size)
    require_free(dest_root, needed, disk_usage)
    hashes = copy_pair(src_root, dest, fixture)
    return {
        "action": "archive",
        "dest": dest,
        "source_nand": nand_path,
        "source_keys": keys_path,
        **hashes,
    }


def archive_sd(
    sd_root: str,
    label: str | None = None,
    usb_root: str | None = None,
    fixture: bool = False,
    min_free: int = MIN_FREE_BYTES,
    today: str | None = None,
    disk_usage: DiskUsage = shutil.disk_usage,
    to: str | None = None,
    src_root: str | None = None,
) -> dict[str, str]:
    sd_root = os.path.abspath(sd_root)
    usb_abs = os.path.abspath(usb_root) if usb_root else None
    source = os.path.abspath(src_root) if src_root else find_source(sd_root, usb_abs)
    nand_path, keys_path, nand_size, keys_size = require_pair(source, fixture)
    needed = max(min_free, nand_size + keys_size)
    day = today or date.today().isoformat()
    dests = ["sd"] if to is None else parse_dests(to, usb_abs)

    plan: list[tuple[str, str, str]] = []
    if "sd" in dests:
        if not os.path.isdir(sd_root):
            raise ArchiveError(f"SD root is not mounted: {sd_root}")
        sd_dest = next_archive_dir(sd_root, label, day)
        if os.path.basename(sd_dest) == GOLDEN and golden_ready(sd_root):
            raise ArchiveError("golden/ already exists and is immutable")
        require_free(sd_root, needed, disk_usage)
        plan.append(("sd", sd_root, sd_dest))
    if "usb" in dests:
        if not usb_abs:
            raise ArchiveError("USB destination selected but --usb is missing")
        if not os.path.isdir(usb_abs):
            raise ArchiveError(f"USB root is not mounted: {usb_abs}")
        if "sd" in dests and usb_abs == sd_root:
            raise ArchiveError("SD and USB roots must be distinct")
        usb_dest = next_archive_dir(usb_abs, label, day)
        if os.path.basename(usb_dest) == GOLDEN and golden_ready(usb_abs):
            raise ArchiveError("USB golden/ already exists and is immutable")
        require_free(usb_abs, needed, disk_usage)
        plan.append(("usb", usb_abs, usb_dest))
    if to is None and usb_abs:
        if not os.path.isdir(usb_abs):
            raise ArchiveError(f"USB root is not mounted: {usb_abs}")
        require_free(usb_abs, needed, disk_usage)

    result: dict[str, str] = {
        "action": "archive",
        "source": source,
        "source_nand": nand_path,
        "source_keys": keys_path,
    }
    written = []
    for kind, _root, dest_dir in plan:
        hashes = copy_pair(source, dest_dir, fixture)
        result.update(hashes)
        if kind == "usb":
            result["usb_dest"] = dest_dir
        written.append(dest_dir)
    if to is None and usb_abs:
        usb_info = usb_copy(sd_root, usb_abs, fixture, min_free, disk_usage)
        result["usb_dest"] = usb_info["dest"]
    result["dest"] = " | ".join(written) if written else result.get("dest", "")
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


def _list_archives(root: str) -> list[str]:
    archives = []
    base = archive_root(root)
    if os.path.isdir(base):
        for name in sorted(os.listdir(base)):
            folder = os.path.join(base, name)
            if os.path.isdir(folder) and not name.startswith("."):
                archives.append(name)
    return archives


def status_sd(
    sd_root: str,
    disk_usage: DiskUsage = shutil.disk_usage,
    usb_root: str | None = None,
) -> dict[str, object]:
    sd_root = os.path.abspath(sd_root)
    nand_path, keys_path = pair_paths(sd_root)
    out: dict[str, object] = {
        "sd": sd_root,
        "nand_present": os.path.isfile(nand_path),
        "keys_present": os.path.isfile(keys_path),
        "golden_present": golden_ready(sd_root),
        "archives": _list_archives(sd_root),
        "free_bytes": free_bytes(sd_root, disk_usage) if os.path.exists(sd_root) else 0,
        "min_free_bytes": MIN_FREE_BYTES,
    }
    if usb_root:
        usb_abs = os.path.abspath(usb_root)
        usb_nand, usb_keys = pair_paths(usb_abs)
        out.update(
            {
                "usb": usb_abs,
                "usb_nand_present": os.path.isfile(usb_nand),
                "usb_keys_present": os.path.isfile(usb_keys),
                "usb_golden_present": golden_ready(usb_abs),
                "usb_archives": _list_archives(usb_abs),
                "usb_free_bytes": free_bytes(usb_abs, disk_usage) if os.path.exists(usb_abs) else 0,
            }
        )
    return out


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

        write_fixture_pair(sd_root, b"NAND-DUMP-FOUR", b"KEYS-ONE-PADDED!!")
        both = archive_sd(
            sd_root,
            label="both",
            usb_root=usb_root,
            fixture=True,
            min_free=1,
            today="2026-12-31",
            to="both",
        )
        check("nand-archive" in both["dest"] and "usb_dest" in both, "both destinations keep two backups")
        check(os.path.isfile(os.path.join(usb_root, ARCHIVE_REL, "2026-12-31-both", NAND_NAME)),
              "USB destination stores its own dated archive")
        usb_only_root = os.path.join(tmp, "usb-only")
        os.makedirs(usb_only_root)
        usb_only = archive_sd(
            sd_root,
            label="usb-only",
            usb_root=usb_only_root,
            fixture=True,
            min_free=1,
            today="2026-12-31",
            to="usb",
        )
        check(usb_only["usb_dest"].endswith(os.path.join(ARCHIVE_REL, GOLDEN)),
              "USB-only archive can land in USB golden/")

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

        def usb_no_space(path: str) -> shutil._ntuple_diskusage:
            if os.path.abspath(path).startswith(os.path.abspath(usb_root)):
                return shutil._ntuple_diskusage(total=100, used=100, free=0)
            return shutil._ntuple_diskusage(total=10**10, used=0, free=10**10)

        try:
            archive_sd(
                sd_root,
                label="atomic-both",
                usb_root=usb_root,
                fixture=True,
                min_free=530 * 1024 * 1024,
                today="2026-12-31",
                disk_usage=usb_no_space,
                to="both",
            )
            check(False, "preflight fails closed before writing SD when USB is full")
        except ArchiveError as exc:
            check(
                "free space" in str(exc)
                and not os.path.exists(os.path.join(sd_root, ARCHIVE_REL, "2026-12-31-atomic-both")),
                "preflight fails closed before writing SD when USB is full",
            )

        missing = os.path.join(tmp, "empty-sd")
        os.makedirs(missing)
        try:
            archive_sd(missing, fixture=True, min_free=1)
            check(False, "fail closed when SD-root pair is missing")
        except ArchiveError as exc:
            check("missing" in str(exc), "fail closed when SD-root pair is missing")

        info = status_sd(sd_root, usb_root=usb_root)
        check(info["golden_present"] is True, "status reports golden/")
        check("golden" in info["archives"], "status lists archive folders")
        check(info["usb_golden_present"] is True and "golden" in info["usb_archives"], "status reports USB vault")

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
    status.add_argument("--usb")

    archive = sub.add_parser("archive")
    archive.add_argument("--sd", required=True)
    archive.add_argument("--label")
    archive.add_argument("--usb")
    archive.add_argument("--to", choices=("sd", "usb", "both"))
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
            print_result(status_sd(args.sd, usb_root=args.usb))
        elif args.cmd == "archive":
            print_result(
                archive_sd(
                    args.sd,
                    label=args.label,
                    usb_root=args.usb,
                    fixture=args.fixture,
                    min_free=1 if args.fixture else MIN_FREE_BYTES,
                    to=args.to,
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
