#!/usr/bin/env python3
"""Stdlib FTP deployment, SHA-256 readback verifier, and loopback self-test.

Uses Python stdlib socket/hashlib/subprocess only over the single authenticated
TCP 2121 session (USER/PASS + MKD + framed SITE PUT / SITE PUTAT / SITE GET / SITE SHA256
+ SITE EXIT), eliminating multi-listener IOS/NAT quirks while verifying every uploaded
file via on-console RFC 6234 SHA-256 or full SD readback.
"""

import argparse
import hashlib
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(262144)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


class SinglePortFTP:
    """Binary-safe single-socket FTP client using one BufferedReader + raw sendall."""

    def __init__(self, host: str, port: int, timeout: float = 60.0):
        self.host = host
        self.port = port
        self.timeout_s = timeout
        self._user = "wii"
        self._password = ""
        self.sock = None
        self.rfile = None
        self._open_socket()

    def _open_socket(self) -> None:
        self.close()
        self.sock = socket.create_connection((self.host, self.port), timeout=self.timeout_s)
        self.sock.settimeout(self.timeout_s)
        self.rfile = self.sock.makefile("rb", buffering=65536)
        code, msg = self._read_reply()
        if code != 220:
            raise RuntimeError(f"Unexpected greeting: {code} {msg}")

    def reconnect(self) -> None:
        last_err = None
        for _ in range(15):
            try:
                self._open_socket()
                self.login(self._user, self._password)
                return
            except PermissionError:
                raise
            except (ConnectionRefusedError, TimeoutError, OSError, EOFError) as exc:
                last_err = exc
                time.sleep(1.5)
        raise last_err

    def _read_reply(self) -> tuple[int, str]:
        line = self.rfile.readline()
        if not line:
            raise EOFError("Connection closed waiting for FTP reply")
        text = line.decode("ascii", errors="replace").rstrip("\r\n")
        return int(text[:3]), text[4:] if len(text) > 4 else ""

    def cmd(self, command: str) -> tuple[int, str]:
        self.sock.sendall((command + "\r\n").encode("ascii"))
        return self._read_reply()

    def login(self, user: str, password: str) -> None:
        self._user = user
        self._password = password
        c1, m1 = self.cmd(f"USER {user}")
        if c1 not in (230, 331):
            raise PermissionError(f"USER rejected: {c1} {m1}")
        c2, m2 = self.cmd(f"PASS {password}")
        if c2 != 230:
            raise PermissionError(f"PASS rejected: {c2} {m2}")

    def ensure_dirs(self, remote_dir: str) -> None:
        parts = [p for p in remote_dir.strip("/").split("/") if p]
        cur = ""
        for p in parts:
            cur = f"{cur}/{p}"
            code, msg = self.cmd(f"MKD {cur}")
            if code not in (257, 250, 550):
                raise RuntimeError(f"MKD {cur} failed: {code} {msg}")

    def put_stream(self, local_path: str, remote_path: str) -> tuple[int, str, float]:
        nbytes = os.path.getsize(local_path)
        rdir = os.path.dirname(remote_path)
        if rdir and rdir != "/":
            self.ensure_dirs(rdir)

        chunk_cap = 2 * 1024 * 1024
        if nbytes <= 262144:
            code, msg = self.cmd(f"SITE PUT {nbytes} {remote_path}")
            if code != 150:
                raise RuntimeError(f"SITE PUT {remote_path} rejected: {code} {msg}")
            h = hashlib.sha256()
            t0 = time.monotonic()
            with open(local_path, "rb") as f:
                while True:
                    buf = f.read(32768)
                    if not buf:
                        break
                    h.update(buf)
                    self.sock.sendall(buf)
            c2, m2 = self._read_reply()
            dt = time.monotonic() - t0
            if c2 != 226:
                raise RuntimeError(f"SITE PUT {remote_path} failed: {c2} {m2}")
            return nbytes, h.hexdigest(), dt

        # MEM2-staged chunked upload with per-chunk progress and automatic reconnect/resume
        total_chunks = (nbytes + chunk_cap - 1) // chunk_cap
        h = hashlib.sha256()
        t0 = time.monotonic()
        with open(local_path, "rb") as f:
            offset = 0
            idx = 0
            while offset < nbytes:
                idx += 1
                data = f.read(chunk_cap)
                if not data:
                    break
                h.update(data)
                clen = len(data)
                sent_ok = False
                last_exc = None
                for attempt in range(5):
                    try:
                        tc = time.monotonic()
                        code, msg = self.cmd(f"SITE PUTAT {offset} {clen} {remote_path}")
                        if code != 150:
                            raise RuntimeError(f"SITE PUTAT rejected: {code} {msg}")
                        mv = memoryview(data)
                        pos = 0
                        while pos < clen:
                            end = pos + 32768 if pos + 32768 < clen else clen
                            self.sock.sendall(mv[pos:end])
                            pos = end
                        c2, m2 = self._read_reply()
                        if c2 != 226:
                            raise RuntimeError(f"SITE PUTAT failed: {c2} {m2}")
                        cdt = time.monotonic() - tc
                        rate_kbs = (clen / 1024.0) / max(cdt, 0.001)
                        print(
                            f"  [{idx}/{total_chunks}] {remote_path}: "
                            f"{(offset + clen) / 1048576.0:.2f}/{nbytes / 1048576.0:.2f} MiB "
                            f"({cdt:.2f}s, {rate_kbs:.1f} KiB/s)",
                            flush=True,
                        )
                        sent_ok = True
                        break
                    except (ConnectionResetError, BrokenPipeError, TimeoutError, EOFError, OSError) as exc:
                        last_exc = exc
                        print(f"  [retry {attempt + 1}/5 at offset {offset}: {exc}]", flush=True)
                        self.reconnect()
                if not sent_ok:
                    raise last_exc
                offset += clen
        dt = time.monotonic() - t0
        return nbytes, h.hexdigest(), dt

    def get_stream(self, remote_path: str, out_path: str | None = None) -> tuple[int, str, float]:
        code, msg = self.cmd(f"SITE GET {remote_path}")
        if code != 150 or not msg.startswith("SIZE "):
            raise RuntimeError(f"SITE GET {remote_path} rejected: {code} {msg}")
        expected = int(msg.split()[1])
        h = hashlib.sha256()
        rem = expected
        t0 = time.monotonic()
        out_f = None
        if out_path is not None:
            os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
            out_f = open(out_path, "wb")
        try:
            while rem > 0:
                want = 65536 if rem > 65536 else rem
                chunk = self.rfile.read(want)
                if not chunk:
                    raise EOFError(f"Premature EOF during SITE GET {remote_path} ({rem} B left)")
                h.update(chunk)
                if out_f is not None:
                    out_f.write(chunk)
                rem -= len(chunk)
        finally:
            if out_f is not None:
                out_f.close()
        c2, m2 = self._read_reply()
        dt = time.monotonic() - t0
        if c2 != 226:
            raise RuntimeError(f"SITE GET {remote_path} completion failed: {c2} {m2}")
        return expected, h.hexdigest(), dt

    def remote_sha256(self, remote_path: str) -> tuple[int, str] | None:
        code, msg = self.cmd(f"SITE SHA256 {remote_path}")
        if code != 213:
            return None
        parts = msg.split()
        if len(parts) != 2:
            return None
        return int(parts[0]), parts[1].lower()

    def upload_and_verify(self, local_path: str, remote_path: str) -> dict:
        expected_bytes = os.path.getsize(local_path)
        expected_sha = sha256_file(local_path)

        t_chk = time.monotonic()
        existing = self.remote_sha256(remote_path)
        if existing is not None and existing == (expected_bytes, expected_sha):
            up_s = 0.0
            down_s = time.monotonic() - t_chk
            if expected_bytes <= 524288:
                t_g = time.monotonic()
                gb, gsha, _ = self.get_stream(remote_path, None)
                down_s += time.monotonic() - t_g
                if gb != expected_bytes or gsha != expected_sha:
                    raise RuntimeError(f"Stream readback mismatch on existing {remote_path}")
            return {
                "remote_path": remote_path,
                "bytes": expected_bytes,
                "sha256": expected_sha,
                "upload_s": 0.0,
                "readback_s": round(down_s, 3),
                "verified": True,
            }

        up_bytes, put_sha, up_s = self.put_stream(local_path, remote_path)
        assert up_bytes == expected_bytes and put_sha == expected_sha

        t_v = time.monotonic()
        on_sd = self.remote_sha256(remote_path)
        if on_sd is None or on_sd != (expected_bytes, expected_sha):
            raise RuntimeError(
                f"SD SHA256 mismatch for {remote_path}: expected {expected_bytes}B/{expected_sha}, got {on_sd}"
            )
        if expected_bytes <= 2500000:
            got_bytes, got_sha, _ = self.get_stream(remote_path, None)
            if got_bytes != expected_bytes or got_sha != expected_sha:
                raise RuntimeError(
                    f"Readback mismatch for {remote_path}: expected {expected_bytes}B/{expected_sha}, "
                    f"got {got_bytes}B/{got_sha}"
                )
        down_s = time.monotonic() - t_v
        return {
            "remote_path": remote_path,
            "bytes": up_bytes,
            "sha256": expected_sha,
            "upload_s": round(up_s, 3),
            "readback_s": round(down_s, 3),
            "verified": True,
        }

    def close(self) -> None:
        try:
            self.rfile.close()
        except Exception:
            pass
        try:
            self.sock.close()
        except Exception:
            pass


def connect_with_retry(host: str, port: int, password: str, timeout: float = 60.0) -> SinglePortFTP:
    deadline = time.monotonic() + 75.0
    last_err = None
    while True:
        cli = None
        try:
            cli = SinglePortFTP(host, port, timeout=timeout)
            cli.login("wii", password)
            return cli
        except PermissionError:
            if cli is not None:
                cli.close()
            raise
        except (ConnectionRefusedError, TimeoutError, OSError, EOFError) as exc:
            if cli is not None:
                cli.close()
            last_err = exc
            if time.monotonic() >= deadline:
                raise last_err
            time.sleep(1.0)


def run_selftest(server_bin: str) -> int:
    tmp = tempfile.mkdtemp(prefix="ftpii_sd_selftest_")
    sd_root = os.path.join(tmp, "sd")
    src_dir = os.path.join(tmp, "src")
    out_dir = os.path.join(tmp, "out")
    os.makedirs(sd_root)
    os.makedirs(src_dir)
    os.makedirs(out_dir)
    secret = "TestPass_9f3a7c2e1b8d"
    port = 21219

    sample1 = os.path.join(src_dir, "payload1.bin")
    sample2 = os.path.join(src_dir, "payload2.bin")
    with open(sample1, "wb") as f:
        f.write(b"\r\n0\x00\xff" * 1000 + os.urandom(300000))
    with open(sample2, "wb") as f:
        f.write(os.urandom(77777))

    proc = subprocess.Popen(
        [server_bin, secret, sd_root, "127.0.0.1", str(port)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    try:
        time.sleep(0.25)
        # 1. Wrong password must fail
        bad_rejected = False
        try:
            connect_with_retry("127.0.0.1", port, "wrong_password_1234", timeout=5.0)
        except PermissionError:
            bad_rejected = True
        assert bad_rejected, "Expected wrong password to be rejected"

        # 2. Valid login, path-traversal block, back-to-back binary framing + SHA-256 readback, SITE EXIT
        cli = connect_with_retry("127.0.0.1", port, secret, timeout=10.0)
        c_trav, _ = cli.cmd("CWD /../etc")
        assert c_trav == 550, f"Expected 550 on traversal, got {c_trav}"
        c_put_trav, _ = cli.cmd("SITE PUT 4 /../escape.bin")
        assert c_put_trav == 550, f"Expected 550 on SITE PUT traversal, got {c_put_trav}"

        res1 = cli.upload_and_verify(sample1, "/apps/wiillama/payload1.bin")
        res2 = cli.upload_and_verify(sample2, "/apps/wiillama/payload2.bin")
        got_b, got_sha, _ = cli.get_stream("/apps/wiillama/payload1.bin", os.path.join(out_dir, "pulled1.bin"))
        assert got_b == res1["bytes"] and got_sha == res1["sha256"]
        assert sha256_file(sample2) == res2["sha256"]

        c_exit, m_exit = cli.cmd("SITE EXIT")
        assert c_exit == 200, f"{c_exit} {m_exit}"
        cli.close()
        rc = proc.wait(timeout=5)
        assert rc == 0, f"Server exited with {rc}"
        print(
            f"SELFTEST PASS: auth_reject=ok traversal_block=ok "
            f"multi_put_get_sha256={res1['sha256'][:16]}... site_exit=ok"
        )
        return 0
    finally:
        if proc.poll() is None:
            proc.terminate()
        shutil.rmtree(tmp, ignore_errors=True)


def main() -> int:
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)

    st = sub.add_parser("selftest")
    st.add_argument("server_bin")

    up = sub.add_parser("put")
    up.add_argument("--host", required=True)
    up.add_argument("--port", type=int, default=2121)
    up.add_argument("--password", required=True)
    up.add_argument("--exit-after", action="store_true")
    up.add_argument("pairs", nargs="+", help="local_path:remote_path")

    dn = sub.add_parser("get")
    dn.add_argument("--host", required=True)
    dn.add_argument("--port", type=int, default=2121)
    dn.add_argument("--password", required=True)
    dn.add_argument("--exit-after", action="store_true")
    dn.add_argument("pairs", nargs="+", help="remote_path:local_path")

    args = ap.parse_args()
    if args.cmd == "selftest":
        return run_selftest(args.server_bin)

    cli = connect_with_retry(args.host, args.port, args.password)
    try:
        for pair in args.pairs:
            lhs, rhs = pair.split(":", 1)
            if args.cmd == "put":
                info = cli.upload_and_verify(lhs, rhs)
                print(
                    f"VERIFIED PUT {rhs}: {info['bytes']} B sha256={info['sha256']} "
                    f"(up {info['upload_s']}s, verify {info['readback_s']}s)",
                    flush=True,
                )
            else:
                got_b, got_sha, dt = cli.get_stream(lhs, rhs)
                print(
                    f"PULLED {lhs} -> {rhs}: {got_b} B sha256={got_sha} ({round(dt, 3)}s)",
                    flush=True,
                )
        if args.exit_after:
            code, msg = cli.cmd("SITE EXIT")
            print(f"{code} {msg}", flush=True)
    finally:
        cli.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
