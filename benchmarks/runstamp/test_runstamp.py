"""Self-test against an in-process mock of the recorder contract in RECORDER_SPEC.md."""
import json, subprocess, time, tempfile, threading, unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
import runstamp as rs


class Mock(BaseHTTPRequestHandler):
    calls, caps, fail, reason, skew, slow = [], [], {}, "requested", None, False

    def log_message(self, *a):
        pass

    def reply(self, o, code=200):
        b = json.dumps(o).encode()
        self.send_response(code); self.send_header("Content-Length", str(len(b))); self.end_headers(); self.wfile.write(b)

    def handle_any(self):
        if self.headers.get("Authorization") != "Bearer t":
            return self.reply({}, 401)
        n = int(self.headers.get("Content-Length") or 0)
        body = json.loads(self.rfile.read(n)) if n else None
        Mock.calls.append((self.path, body))
        for k, n in Mock.fail.items():
            if k in self.path and n:
                Mock.fail[k] -= 1
                return self.reply({}, 503)
        if self.path.startswith("/api/captions"):
            if body:
                Mock.caps.append({**body, "id": len(Mock.caps) + 1})
                return self.reply(Mock.caps[-1])
            q = self.path.split("=")[1]
            since = len(Mock.caps) if q == "latest" else int(q)
            return self.reply({"captions": [c for c in Mock.caps if c["id"] > since], "last": len(Mock.caps)})
        if self.path == "/api/health":
            return self.reply({"clock_synced": Mock.skew is not None, "server_utc_ms": (time.time() + (Mock.skew or 0)) * 1000})
        if self.path.endswith("/stop") and Mock.slow:
            return self.reply({"state": "finalizing"}, 202)
        if self.path.endswith("/stop") or (self.command == "GET" and "/api/recordings/" in self.path):
            return self.reply({"stop_reason": Mock.reason, "files": [{"name": "clean.mp4", "sha256": "0" * 64}]})
        return self.reply({"started_utc": rs.utc()})

    do_GET = do_POST = handle_any


class T(unittest.TestCase):
    def setUp(self):
        Mock.calls, Mock.caps, Mock.fail, Mock.reason, Mock.skew, Mock.slow = [], [], {}, "requested", None, False
        self.srv = HTTPServer(("127.0.0.1", 0), Mock)
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        self.rec = rs.Recorder(f"http://127.0.0.1:{self.srv.server_port}", "t")
        self.tmp = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.srv.shutdown(); self.srv.server_close(); self.tmp.cleanup()

    def test_run(self):
        sent = []
        Mock.caps.append({"id": 1, "text": "old"})
        with rs.Run("net bench", recorder=self.rec, log_dir=self.tmp.name, wii_sink=sent.append) as r:
            r._stop.set()
            self.assertLessEqual(len(r.id), 24)
            r.phase("load")
            r.caption("hello\nworld")
            for _ in range(100):
                if len(Mock.caps) > 1: break
                time.sleep(0.02)
            Mock.caps.append({"id": 3, "text": "from user", "author": "me", "ttl_s": 5, "run_id": r.id})
            Mock.caps.append({"id": 4, "text": "other run", "run_id": "zzz"})
            r.poll_captions()
        self.assertEqual(sent, ["P|load", "C|8000|agent|hello world", "C|5000|me|from user"])
        paths = [p for p, _ in Mock.calls]
        self.assertIn(f"/api/recordings/{r.id}/chapters", paths)
        self.assertIn(f"/api/recordings/{r.id}/stop", paths)
        self.assertTrue((r.dir / "recording.json").exists())

    def events(self, r):
        return [json.loads(l) for l in (r.dir / "events.jsonl").read_text().splitlines()]

    def make(self, **kw):
        r = rs.Run("t", recorder=self.rec, log_dir=self.tmp.name, **kw)
        r.retry_wait = 0
        return r

    def test_retry_and_partial(self):
        Mock.fail, Mock.reason = {"/stop": 1}, "disk_low"
        with self.make() as r:
            pass
        self.assertEqual(self.events(r)[-1]["recorded"], False)
        self.assertEqual(self.events(r)[-1]["stop_reason"], "disk_low")

    def test_clock_and_slow_finalize(self):
        Mock.skew, Mock.slow = 80, True
        try:
            with self.make() as r:
                self.assertAlmostEqual(r.offset, 80, delta=1)
                r.phase("a")
            self.assertTrue(self.events(r)[-1]["recorded"])
            ch = [b for p, b in Mock.calls if p.endswith("/chapters")][0]
            self.assertIn("client_id", ch)
        finally:
            rs.clock_offset = 0.0

    def test_bad_token_stops(self):
        bad = rs.Recorder(self.rec.url, "wrong")
        for _ in range(3):
            with self.assertRaises(OSError):
                bad.call("GET", "/api/health")
        self.assertTrue(bad.denied)

    def test_orphan_cleanup(self):
        r = self.make()
        orig = self.rec.call
        def call(m, p, b=None, t=8):
            if p == "/api/recordings":
                raise OSError("lost")
            return orig(m, p, b, t)
        self.rec.call = call
        with r:
            pass
        self.assertIn("orphan_recording_stopped", [e["kind"] for e in self.events(r)])

    def test_no_replay_after_failed_fetch(self):
        sent = []
        Mock.fail = {"/api/captions": 1}
        with self.make(wii_sink=sent.append) as r:
            r._stop.set()
            Mock.caps.append({"id": 1, "text": "old", "run_id": r.id})
            r.poll_captions()
            r.poll_captions()
        self.assertEqual(sent, [])

    def test_provenance_and_export(self):
        d = Path(self.tmp.name)
        dol = d / "a.dol"; dol.write_bytes(b"bin")
        (d / "a.build.json").write_text(json.dumps({"dol_sha256": rs.sha256(dol)}))
        r = rs.Run("t", recorder=None, log_dir=d / "runs")
        r.keep_provenance(dol)
        res = r.dir / "wii.txt"; res.write_text("run=other\n")
        with self.assertRaises(RuntimeError):
            r.check_results(res)
        res.write_text(f"run={r.id}\n")
        r.check_results(res)
        out = rs.export(r.id, d / "runs", d / "idx")
        self.assertTrue((out / "provenance.json").exists())
        dol.write_bytes(b"changed")
        with self.assertRaises(RuntimeError):
            r.keep_provenance(dol)

    def test_no_recorder(self):
        with rs.Run("x", recorder=None, log_dir=self.tmp.name) as r:
            r.phase("a")
        kinds = [json.loads(l)["kind"] for l in (r.dir / "events.jsonl").read_text().splitlines()]
        self.assertEqual(kinds, ["start", "phase", "stop"])
        with self.assertRaises(RuntimeError):
            with rs.Run("x", recorder=None, log_dir=self.tmp.name, require_recording=True):
                pass

    def test_stamp(self):
        exe = Path(self.tmp.name) / "p"
        subprocess.run(["gcc", "-Wall", "-Werror", "-fsanitize=address,undefined", "stamp.c", "stamp_preview.c", "-o", exe],
                       cwd=rs.HERE, check=True)
        ok = subprocess.run([exe, "--run=" + "r" * 99, "--utc=1798880000000", "P|phase", "C|5000|me|" + "x" * 500], capture_output=True)
        self.assertEqual(ok.returncode, 0, ok.stderr)
        a = subprocess.run([exe, "--run=aaa", "--utc=1798880000000"], capture_output=True).stdout
        b = subprocess.run([exe, "x.dol", "--run=aaa", "--utc=1798880000000"], capture_output=True).stdout
        self.assertEqual(a, b)
        self.assertEqual(subprocess.run([exe, "C|bad"], capture_output=True).returncode, 1)


if __name__ == "__main__":
    unittest.main()
