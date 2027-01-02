"""Run IDs, stamped launches, recording control, and live captions.

Environment (or KEY=VALUE lines in benchmarks/.audit/runstamp.env):
  WII_IP               console address (falls back to .audit/wii_target.env)
  WII_RECORDER_URL     base URL of the capture recorder, e.g. http://host:8765
  WII_RECORDER_TOKEN   bearer token for recorder write calls
"""
import argparse, json, os, re, secrets, subprocess, sys, threading, time, unicodedata
import urllib.error, urllib.request
from datetime import datetime, timezone
from pathlib import Path

HERE = Path(__file__).resolve().parent
AUDIT = HERE.parent / ".audit"
WIILOAD = "/opt/devkitpro/tools/bin/wiiload"
STAMP_PORT = 4311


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


def utc():
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def ascii_line(s, n):
    s = unicodedata.normalize("NFKD", str(s)).encode("ascii", "ignore").decode()
    return " ".join(s.split())[:n]


def new_run_id(task):
    slug = re.sub(r"[^a-z0-9]+", "", task.lower())[:6] or "run"
    return f"{datetime.now(timezone.utc):%y%m%d-%H%M}-{slug}-{secrets.token_hex(2)}"  # <= 23 chars


class Recorder:
    def __init__(self, url, token):
        self.url, self.token = url.rstrip("/"), token

    def call(self, method, path, body=None, timeout=8):
        req = urllib.request.Request(self.url + path, method=method,
                                     data=None if body is None else json.dumps(body).encode(),
                                     headers={"Content-Type": "application/json",
                                              "Authorization": f"Bearer {self.token}"})
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return json.loads(r.read() or b"{}")


def recorder_from_env():
    c = _env()
    if c.get("WII_RECORDER_URL") and c.get("WII_RECORDER_TOKEN"):
        return Recorder(c["WII_RECORDER_URL"], c["WII_RECORDER_TOKEN"])
    return None


def send_to_wii(ip, line, port=STAMP_PORT):
    import socket
    with socket.create_connection((ip, port), 5) as s:
        s.settimeout(5)
        s.sendall(line.encode() + b"\n")
        return s.recv(16).strip() == b"OK"


def caption_cmd(author, text, ttl=8):
    return f"C|{int(ttl * 1000)}|{ascii_line(author, 15).replace('|', '/')}|{ascii_line(text, 140)}"


class Run:
    """Context manager for one recorded run.

    with Run("net-bench") as run:
        run.launch("netbench.dol")
        run.phase("base_1")
        run.caption("Starting the load phase")
    """

    def __init__(self, task, recorder="env", log_dir=None, require_recording=False, wii_sink=None):
        self.task = ascii_line(task, 31)
        self.id = new_run_id(task)
        self.rec = recorder_from_env() if recorder == "env" else recorder
        self.require = require_recording
        self.dir = Path(log_dir or AUDIT / "runs") / self.id
        self.dir.mkdir(parents=True, exist_ok=True)
        self.sink = wii_sink
        self.recording = False
        self.manifest = None
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._seen = 0
        self.t0 = time.monotonic()

    def log(self, kind, **kw):
        ev = {"utc": utc(), "t": round(time.monotonic() - self.t0, 3), "run_id": self.id, "kind": kind, **kw}
        with self._lock, open(self.dir / "events.jsonl", "a") as f:
            f.write(json.dumps(ev) + "\n")
        return ev

    def _rec(self, method, path, body=None, timeout=8):
        if not self.rec:
            return None
        try:
            return self.rec.call(method, path, body, timeout)
        except (OSError, ValueError) as e:
            self.log("recorder_error", path=path, error=type(e).__name__ + " " + str(getattr(e, "code", "")))
            return None

    def _wii(self, line):
        if not self.sink:
            return
        try:
            self.sink(line)
        except OSError as e:
            self.log("wii_error", error=type(e).__name__)

    def __enter__(self):
        self.log("start", task=self.task)
        r = self._rec("POST", "/api/recordings", {"run_id": self.id, "task": self.task, "project": "WAI"})
        self.recording = bool(r)
        if r:
            self.log("recording_started", started_utc=r.get("started_utc"))
        elif self.require:
            raise RuntimeError("recording required but the recorder is unavailable")
        else:
            print(f"[{self.id}] warning: running without video recording", file=sys.stderr)
        if self.rec:
            r = self._rec("GET", "/api/captions?since=0")
            if r:
                self._seen = r.get("last", 0)
            threading.Thread(target=self._relay, daemon=True).start()
        return self

    def __exit__(self, et, ev, tb):
        self._stop.set()
        if self.recording:
            self.manifest = self._rec("POST", f"/api/recordings/{self.id}/stop", {}, timeout=120)
            if self.manifest:
                (self.dir / "recording.json").write_text(json.dumps(self.manifest, indent=1))
        self.log("stop", ok=et is None, recorded=bool(self.manifest))

    def args(self):
        return [f"--run={self.id}", f"--task={self.task.replace(' ', '_')}", f"--utc={int(time.time() * 1000)}"]

    def launch(self, dol, tries=6):
        ip = _env()["WII_IP"]
        env = {**os.environ, "WIILOAD": "tcp:" + ip}
        for _ in range(tries):
            r = subprocess.run([WIILOAD, str(dol), *self.args()], env=env, capture_output=True, timeout=90)
            if r.returncode == 0:
                self.log("launched", dol=Path(dol).name)
                return
            time.sleep(5)
        raise RuntimeError("wiiload failed")

    def phase(self, name):
        name = ascii_line(name, 31)
        self.log("phase", name=name)
        if self.recording:
            self._rec("POST", f"/api/recordings/{self.id}/chapters", {"title": name})
        self._wii(f"P|{name}")

    def caption(self, text, author="agent", ttl=8):
        text = ascii_line(text, 140)
        self.log("caption", author=author, text=text)
        self._rec("POST", "/api/captions", {"text": text, "author": author, "ttl_s": ttl, "source": self.id})
        self._wii(caption_cmd(author, text, ttl))

    def poll_captions(self):
        """Relay captions typed by people on the recorder page to the Wii."""
        r = self._rec("GET", f"/api/captions?since={self._seen}")
        for c in (r or {}).get("captions", []):
            self._seen = max(self._seen, c["id"])
            if c.get("source") == self.id:
                continue
            self.log("caption", author=c.get("author", "user"), text=c["text"], via="recorder")
            self._wii(caption_cmd(c.get("author", "user"), c["text"], c.get("ttl_s", 8)))

    def _relay(self):
        while not self._stop.wait(1):
            self.poll_captions()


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
    a = ap.parse_args()
    if a.cmd == "say":
        rec, sent = recorder_from_env(), False
        if rec:
            rec.call("POST", "/api/captions", {"text": ascii_line(a.text, 140), "author": a.author, "ttl_s": a.ttl})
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
