"""Run IDs, stamped launches, recording control, and live captions.

Environment (or KEY=VALUE lines in benchmarks/.audit/runstamp.env):
  WII_IP               console address (falls back to .audit/wii_target.env)
  WII_RECORDER_URL         base URL of the capture recorder
  WII_RECORDER_TOKEN_FILE  file holding the bearer token (or WII_RECORDER_TOKEN)
"""
import argparse, hashlib, http.client, queue, json, shutil, os, re, secrets, subprocess, sys, threading, time, unicodedata
import urllib.error, urllib.request
from datetime import datetime, timezone
from pathlib import Path

HERE = Path(__file__).resolve().parent
AUDIT = HERE.parent / ".audit"
WIILOAD = "/opt/devkitpro/tools/bin/wiiload"
STAMP_PORT = 4311
CAPTION_MAX = 110  # fits two console rows with the author
INDEX = HERE / "runs"


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def git_state():
    def g(*a):
        return subprocess.run(["git", "-C", str(HERE), *a], capture_output=True, text=True).stdout.strip()
    return {"commit": g("rev-parse", "HEAD"), "dirty": bool(g("status", "--porcelain"))}


def _env():
    cfg = {}
    for name in ("wii_target.env", "runstamp.env"):
        f = AUDIT / name
        if f.exists():
            for line in f.read_text().splitlines():
                if "=" in line and not line.startswith("#"):
                    k, v = line.split("=", 1)
                    cfg[k.strip()] = v.strip()
    cfg.update({k: v for k, v in os.environ.items() if k.startswith("WII_")})
    return cfg


clock_offset = 0.0  # seconds to add to the local clock, measured against the recorder


def now():
    return time.time() + clock_offset


def now_ms():
    return int(now() * 1000)


def utc():
    return datetime.fromtimestamp(now(), timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def sync_from(rec):
    """Adopt the recorder's clock when it reports being NTP-synced. Returns the offset in seconds."""
    global clock_offset
    best = None
    for _ in range(3):
        t0 = time.time()
        h = rec.call("GET", "/api/health", timeout=4)
        t1 = time.time()
        if not h.get("clock_synced") or "server_utc_ms" not in h:
            return None
        if best is None or t1 - t0 < best[0]:
            best = (t1 - t0, h["server_utc_ms"] / 1000 - (t0 + t1) / 2)
    clock_offset = best[1]
    return clock_offset


def ascii_line(s, n):
    s = unicodedata.normalize("NFKD", str(s)).encode("ascii", "ignore").decode()
    return " ".join(s.split())[:n]


def new_run_id(task):
    slug = re.sub(r"[^a-z0-9]+", "", task.lower())[:6] or "run"
    return f"{datetime.fromtimestamp(now(), timezone.utc):%y%m%d-%H%M}-{slug}-{secrets.token_hex(2)}"  # <= 23 chars


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *a):  # never forward the token elsewhere
        return None


class Recorder:
    def __init__(self, url, token):
        self.url, self.token, self.denied = url.rstrip("/"), token, False
        self._open = urllib.request.build_opener(_NoRedirect).open

    def raw(self, method, path, body=None, timeout=8):
        if self.denied:  # repeated bad tokens lock the client out
            raise urllib.error.HTTPError(path, 401, "token rejected", None, None)
        req = urllib.request.Request(self.url + path, method=method,
                                     data=None if body is None else json.dumps(body).encode(),
                                     headers={"Content-Type": "application/json",
                                              "Authorization": f"Bearer {self.token}"})
        try:
            with self._open(req, timeout=timeout) as r:
                return r.read()
        except urllib.error.HTTPError as e:
            self.denied = e.code == 401
            raise

    def call(self, method, path, body=None, timeout=8):
        return json.loads(self.raw(method, path, body, timeout) or b"{}")

    def frame(self, run_id, t, copy="stamped"):
        return self.raw("GET", f"/api/recordings/{run_id}/frame.jpg?t={t:.2f}&copy={copy}", timeout=30)


def recorder_from_env():
    c = _env()
    token = c.get("WII_RECORDER_TOKEN")
    f = c.get("WII_RECORDER_TOKEN_FILE")
    if f and Path(f).expanduser().is_file():
        token = Path(f).expanduser().read_text().strip()
    if c.get("WII_RECORDER_URL") and token:
        return Recorder(c["WII_RECORDER_URL"], token)
    return None


def send_to_wii(ip, line, port=STAMP_PORT):
    import socket
    with socket.create_connection((ip, port), 5) as s:
        s.settimeout(5)
        s.sendall(line.encode() + b"\n")
        return s.recv(16).strip() == b"OK"


def caption_cmd(author, text, ttl=8):
    return f"C|{int(ttl * 1000)}|{ascii_line(author, 15).replace('|', '/')}|{ascii_line(text, CAPTION_MAX)}"


class Run:
    """Context manager for one recorded run.

    with Run("net-bench") as run:
        run.launch("netbench.dol")
        run.phase("base_1")
        run.caption("Starting the load phase")
    """

    def __init__(self, task, recorder="env", log_dir=None, require_recording=False, wii_sink=None, console_captions=None):
        self.task = ascii_line(task, 31)
        self.rec = recorder_from_env() if recorder == "env" else recorder
        self.offset = None
        if self.rec:
            try:
                self.offset = sync_from(self.rec)
            except (OSError, ValueError, http.client.HTTPException):
                pass
        self.id = new_run_id(task)
        self._q = queue.Queue()
        self._worker = None
        self._seq = 0
        self.require = require_recording
        self.dir = Path(log_dir or AUDIT / "runs") / self.id
        self.dir.mkdir(parents=True, exist_ok=True)
        self.sink = wii_sink
        self.console_captions = bool(wii_sink) if console_captions is None else console_captions
        self.recording = False
        self.manifest = None
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._seen = None
        self.retry_wait = 2
        self.t0 = time.monotonic()

    def log(self, kind, **kw):
        ev = {"utc": utc(), "t": round(time.monotonic() - self.t0, 3), "run_id": self.id, "kind": kind, **kw}
        with self._lock, open(self.dir / "events.jsonl", "a") as f:
            f.write(json.dumps(ev) + "\n")
        return ev

    def _rec(self, method, path, body=None, timeout=8, tries=1):
        """Call the recorder. Only idempotent calls should pass tries > 1."""
        if not self.rec:
            return None
        for i in range(tries):
            try:
                return self.rec.call(method, path, body, timeout)
            except (OSError, ValueError, http.client.HTTPException) as e:
                code = getattr(e, "code", None)
                self.log("recorder_error", path=path, error=f"{type(e).__name__} {code or ''}".strip())
                if code and code < 500 and code != 429:
                    return None
                if i + 1 < tries:
                    time.sleep(self.retry_wait)
        return None

    def _wii(self, line):
        if not self.sink:
            return
        try:
            self.sink(line)
        except OSError as e:
            self.log("wii_error", error=type(e).__name__)

    def __enter__(self):
        self.log("start", task=self.task, clock_offset_s=self.offset)
        r = self._rec("POST", "/api/recordings", {"run_id": self.id, "task": self.task, "project": "WAI",
                                                  "lease_s": 90, "console_captions": self.console_captions}, tries=3)
        self.recording = bool(r)
        if r:
            self.log("recording_started", started_utc=r.get("started_utc"))
        else:
            # A lost response may hide a started recording, so try to release it.
            if self._rec("POST", f"/api/recordings/{self.id}/stop", {}, timeout=30):
                self.log("orphan_recording_stopped")
            if self.require:
                self.log("stop", ok=False, recorded=False)
                raise RuntimeError("recording required but the recorder is unavailable")
            print(f"[{self.id}] warning: running without video recording", file=sys.stderr)
        if self.rec:
            self._worker = threading.Thread(target=self._send_loop, daemon=True)
            self._worker.start()
            self.poll_captions()
            threading.Thread(target=self._relay, daemon=True).start()
        return self

    def _later(self, path, body):
        """Queue a recorder call so a slow recorder never stalls the test."""
        if self._worker:
            self._seq += 1
            self._q.put((path, {**body, "client_id": f"{self.id}-{self._seq}", "client_utc_ms": now_ms()}))

    def _send_loop(self):
        while (item := self._q.get()) is not None:
            self._rec("POST", *item, timeout=5, tries=3)

    def __exit__(self, et, ev, tb):
        self._stop.set()
        if self._worker:
            self._q.put(None)
            self._worker.join(30)
        if self.recording:
            self.manifest = self._finish()
            if self.manifest:
                (self.dir / "recording.json").write_text(json.dumps(self.manifest, indent=1))
        reason = (self.manifest or {}).get("stop_reason")
        self.log("stop", ok=et is None, recorded=reason == "requested", stop_reason=reason)
        if self.recording and reason != "requested":
            print(f"[{self.id}] warning: recording incomplete ({reason or 'no manifest'})", file=sys.stderr)

    def _finish(self, limit=600):
        m = self._rec("POST", f"/api/recordings/{self.id}/stop", {}, timeout=60, tries=3)
        end = time.monotonic() + limit
        while m and m.get("state") == "finalizing" and time.monotonic() < end:
            time.sleep(self.retry_wait)
            m = self._rec("GET", f"/api/recordings/{self.id}", tries=3)
        return None if m and m.get("state") == "finalizing" else m

    def sync_clock(self):
        self._wii(f"T|{now_ms()}")

    def keep_provenance(self, dol, extra=()):
        """Store the launched binary, its build record, and host sources with the run."""
        dol = Path(dol)
        prov = self.dir / "provenance"
        prov.mkdir(exist_ok=True)
        digest = sha256(dol)
        shutil.copy2(dol, prov / dol.name)
        rec = {"dol": dol.name, "dol_sha256": digest, "git_at_launch": git_state(), "host_sources": {}}
        build = dol.with_suffix(".build.json")
        if build.exists():
            b = json.loads(build.read_text())
            if b.get("dol_sha256") != digest:
                raise RuntimeError("build record does not match the binary; rebuild")
            rec["build"] = b
            src = dol.with_suffix(".src.tar")
            if src.exists():
                shutil.copy2(src, prov / src.name)
        for f in [Path(__file__), *map(Path, extra)]:
            shutil.copy2(f, prov / f.name)
            rec["host_sources"][f.name] = sha256(f)
        (self.dir / "provenance.json").write_text(json.dumps(rec, indent=1))
        return rec

    def check_results(self, path):
        """Confirm collected results carry this run's ID."""
        ok = f"run={self.id}" in Path(path).read_text(errors="replace")
        self.log("results", file=Path(path).name, sha256=sha256(path), run_id_match=ok)
        if not ok:
            raise RuntimeError("results do not carry this run ID")

    def args(self):
        return [f"--run={self.id}", f"--task={self.task.replace(' ', '_')}", f"--utc={now_ms()}"]

    def launch(self, dol, tries=6, extra=()):
        ip = _env()["WII_IP"]
        prov = self.keep_provenance(dol, extra)
        env = {**os.environ, "WIILOAD": "tcp:" + ip}
        for _ in range(tries):
            try:
                r = subprocess.run([WIILOAD, str(dol), *self.args()], env=env, capture_output=True, timeout=90)
            except subprocess.TimeoutExpired:
                continue
            if r.returncode == 0:
                self.log("launched", dol=Path(dol).name, sha256=prov["dol_sha256"])
                self.mark("program_start")
                return
            time.sleep(5)
        raise RuntimeError("wiiload failed")

    def mark(self, title):
        if self.recording:
            self._later(f"/api/recordings/{self.id}/chapters", {"title": title})

    def phase(self, name):
        name = ascii_line(name, 31)
        self.log("phase", name=name)
        self.mark(name)
        self._wii(f"P|{name}")

    def caption(self, text, author="agent", ttl=8):
        text = ascii_line(text, CAPTION_MAX)
        self.log("caption", author=author, text=text)
        self._later("/api/captions", {"text": text, "author": ascii_line(author, 15), "ttl_s": ttl,
                                      "source": self.id, "run_id": self.id})
        self._wii(caption_cmd(author, text, ttl))

    def poll_captions(self):
        """Relay captions typed by people on the recorder page to the Wii."""
        if self._seen is None:
            # The first successful fetch only sets the cursor, so old captions never replay.
            r = self._rec("GET", "/api/captions?since=latest")
            if r is not None:
                self._seen = r.get("last", 0)
            return
        r = self._rec("GET", f"/api/captions?since={self._seen}")
        for c in (r or {}).get("captions", []):
            self._seen = max(self._seen, c["id"])
            if c.get("source") == self.id or c.get("run_id") != self.id:
                continue
            self.log("caption", author=c.get("author", "user"), text=c["text"], via="recorder")
            self._wii(caption_cmd(c.get("author", "user"), c["text"], c.get("ttl_s", 8)))

    def _relay(self):
        beat = time.monotonic()
        while not self._stop.wait(1):
            self.poll_captions()
            if self.recording and time.monotonic() - beat > 30:
                beat = time.monotonic()
                self._rec("POST", f"/api/recordings/{self.id}/heartbeat", {})


def export(run_id, log_dir=None, index=INDEX):
    """Copy a run's citable record into the tracked index. The owner reviews it before committing."""
    src = Path(log_dir or AUDIT / "runs") / run_id
    if not re.fullmatch(r"[a-z0-9-]{1,40}", run_id) or not src.is_dir():
        raise SystemExit(f"unknown run {run_id}")
    dst = Path(index) / run_id
    dst.mkdir(parents=True, exist_ok=False)
    for f in src.iterdir():
        if f.is_file() and f.suffix != ".yuyv":
            shutil.copy2(f, dst / f.name)
    return dst


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("say", help="show a caption")
    c.add_argument("text")
    c.add_argument("--author", default="agent")
    c.add_argument("--ttl", type=float, default=8)
    c.add_argument("--wii", action="store_true", help="also send to a listening Wii program")
    r = sub.add_parser("run", help="record a stamped launch of a .dol")
    r.add_argument("dol")
    r.add_argument("--task", required=True)
    r.add_argument("--seconds", type=float, default=60)
    r.add_argument("--listen", action="store_true", help="relay captions to the Wii listener")
    sub.add_parser("health", help="check the recorder")
    n = sub.add_parser("note", help="read notes, or post one")
    n.add_argument("text", nargs="?")
    e = sub.add_parser("export", help="copy a reviewed run record into benchmarks/runstamp/runs/")
    e.add_argument("run_id")
    a = ap.parse_args()
    if a.cmd in ("health", "note"):
        rec = recorder_from_env() or sys.exit("recorder URL or token missing")
        if a.cmd == "health":
            print(json.dumps(rec.call("GET", "/api/health")))
        elif a.text:
            rec.call("POST", "/api/notes", {"author": "wai-agent", "text": a.text[:2000]})
        else:
            print(json.dumps(rec.call("GET", "/api/notes?since=0"), indent=1))
        return
    if a.cmd == "export":
        print(export(a.run_id))
        return
    if a.cmd == "say":
        rec, sent = recorder_from_env(), False
        if rec:
            rec.call("POST", "/api/captions", {"text": ascii_line(a.text, CAPTION_MAX), "author": a.author, "ttl_s": a.ttl})
            sent = True
        if a.wii:
            sent = send_to_wii(_env()["WII_IP"], caption_cmd(a.author, a.text, a.ttl)) or sent
        if not sent:
            sys.exit("no recorder configured; use --wii to send to the console")
    else:
        sink = (lambda l: send_to_wii(_env()["WII_IP"], l)) if a.listen else None
        with Run(a.task, wii_sink=sink) as run:
            print(run.id)
            run.launch(a.dol)
            time.sleep(a.seconds)


if __name__ == "__main__":
    main()
