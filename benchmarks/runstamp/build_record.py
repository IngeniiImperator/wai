"""Record what went into a binary at build time.

build_record.py info OUT.dol SRC...            writes OUT.build_info.h before compiling
build_record.py record OUT.dol "FLAGS" SRC...  writes the build record after compiling
"""
import hashlib, json, re, subprocess, sys, tarfile
from pathlib import Path
from runstamp import HERE, git_state, sha256, utc


def git(*a):
    return subprocess.run(["git", "-C", str(HERE), *a], capture_output=True, text=True).stdout.strip()


def build_id(srcs):
    h = hashlib.sha256()
    for s in sorted(srcs):
        h.update(s.encode() + b"\0" + sha256(s).encode())
    return h.hexdigest()[:8]


def repo_name():
    url = git("remote", "get-url", "origin")
    return re.sub(r"\.git$", "", url.rstrip("/").rsplit("/", 1)[-1]) or "local"


mode, dol, rest = sys.argv[1], Path(sys.argv[2]), sys.argv[3:]
hdr = dol.parent / f"{dol.stem}_info" / "build_info.h"

if mode == "info":
    g = git_state()
    version = (HERE / "VERSION").read_text().strip()
    bid = build_id(rest)
    built = utc()[:16].replace("T", " ") + "Z"
    branch = git("rev-parse", "--abbrev-ref", "HEAD").rsplit("/", 1)[-1]
    line = f"{version} {repo_name()}@{g['commit'][:7]}{'+' if g['dirty'] else ''} #{bid} {built} {branch}"
    line = re.sub(r"[^ -~]|[\"\\]", "?", line)[:76]
    hdr.parent.mkdir(parents=True, exist_ok=True)
    hdr.write_text(f'#define STAMP_BUILD "{line}"\n')
    sys.exit()

flags, srcs = rest[0], rest[1:]
tar = dol.with_suffix(".src.tar")
with tarfile.open(tar, "w") as t:
    for s in srcs:
        t.add(s, arcname=str(Path(s)).replace("../", ""))
    t.add(hdr, arcname="build_info.h")
cc = subprocess.run(["powerpc-eabi-gcc", "--version"], capture_output=True, text=True).stdout.splitlines()[0]
rec = {"built_utc": utc(), "build_id": build_id(srcs), "stamp_line": hdr.read_text().split('"')[1],
       "version": (HERE / "VERSION").read_text().strip(), "repo": repo_name(),
       "branch": git("rev-parse", "--abbrev-ref", "HEAD"),
       "dol_sha256": sha256(dol), "src_tar_sha256": sha256(tar), "compiler": cc,
       "flags": flags, "git_at_build": git_state(), "sources": {s: sha256(s) for s in srcs}}
dol.with_suffix(".build.json").write_text(json.dumps(rec, indent=1))
