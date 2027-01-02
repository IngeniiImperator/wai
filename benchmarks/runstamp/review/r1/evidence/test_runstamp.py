"""Self-test against an in-process mock of the recorder contract in RECORDER_SPEC.md."""
import json, subprocess, tempfile, threading, unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
import runstamp as rs


class Mock(BaseHTTPRequestHandler):
    calls, caps = [], []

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
        if self.path.startswith("/api/captions"):
            if body:
                Mock.caps.append({**body, "id": len(Mock.caps) + 1})
                return self.reply(Mock.caps[-1])
            since = int(self.path.split("=")[1])
            return self.reply({"captions": [c for c in Mock.caps if c["id"] > since], "last": len(Mock.caps)})
        if self.path.endswith("/stop"):
            return self.reply({"files": [{"name": "clean.mp4", "sha256": "0" * 64}]})
        return self.reply({"started_utc": rs.utc()})

    do_GET = do_POST = handle_any


class T(unittest.TestCase):
    def setUp(self):
        Mock.calls, Mock.caps = [], []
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
            Mock.caps.append({"id": 3, "text": "from user", "author": "me", "ttl_s": 5})
            r.poll_captions()
        self.assertEqual(sent, ["P|load", "C|8000|agent|hello world", "C|5000|me|from user"])
        paths = [p for p, _ in Mock.calls]
        self.assertIn(f"/api/recordings/{r.id}/chapters", paths)
        self.assertIn(f"/api/recordings/{r.id}/stop", paths)
        self.assertTrue((r.dir / "recording.json").exists())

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
