#!/usr/bin/env python3
"""Host client for wii-eth-bench.dol (TCP 4311, UDP 4312).

Measures MEM2 ping RTT and 512 B to 64 KB TCP/UDP echo throughput.
Raw telemetry belongs in gitignored benchmarks/.audit/.

Usage:
  python3 benchmarks/wii_eth_bench_host.py --selftest
  python3 benchmarks/wii_eth_bench_host.py --host <WII_LAN_IP>
"""
from __future__ import annotations

import argparse
import json
import socket
import statistics
import struct
import sys
import threading
import time
from pathlib import Path

MAGIC = 0x574D5348
OP_HELLO = 1
OP_PING = 6
TCP_PORT = 4311
UDP_PORT = 4312
HDR = struct.Struct(">IHHIII")
SIZES = (512, 1024, 4096, 16384, 65536)


def pack_hdr(op: int, req_id: int, payload_len: int, seq_pos: int = 0, flags: int = 0) -> bytes:
    return HDR.pack(MAGIC, op, flags, req_id, seq_pos, payload_len)


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("socket closed")
        buf.extend(chunk)
    return bytes(buf)


def tcp_hello(host: str, timeout: float) -> dict:
    with socket.create_connection((host, TCP_PORT), timeout=timeout) as s:
        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        s.sendall(pack_hdr(OP_HELLO, 1, 0))
        hdr = recv_exact(s, 20)
        magic, op, flags, req_id, seq_pos, plen = HDR.unpack(hdr)
        if magic != MAGIC or op != OP_HELLO or plen < 16:
            raise RuntimeError(f"bad HELLO header magic={magic:#x} op={op} plen={plen}")
        payload = recv_exact(s, plen)
        proto, nic, ip_be, mem2_free = struct.unpack(">IIII", payload[:16])
        return {
            "proto": proto,
            "nic_mode": nic,
            "nic_name": {1: "wifi", 2: "ax88772"}.get(nic, f"nic_{nic}"),
            "mem2_free": mem2_free,
            "req_id": req_id,
            "flags": flags,
            "seq_pos": seq_pos,
            "ip_be": ip_be,
        }


def tcp_ping_rtt(host: str, payload_len: int, count: int, timeout: float) -> dict:
    payload = bytes((i * 17) & 0xFF for i in range(payload_len))
    rtts = []
    with socket.create_connection((host, TCP_PORT), timeout=timeout) as s:
        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        for i in range(count):
            t0 = time.perf_counter()
            s.sendall(pack_hdr(OP_PING, i + 1, payload_len) + payload)
            hdr = recv_exact(s, 20)
            magic, op, flags, req_id, seq_pos, plen = HDR.unpack(hdr)
            body = recv_exact(s, plen) if plen else b""
            dt = (time.perf_counter() - t0) * 1000.0
            if magic != MAGIC or op != OP_PING or plen != payload_len or body != payload:
                raise RuntimeError("TCP ping echo mismatch")
            rtts.append(dt)
    return {
        "bytes": payload_len,
        "count": count,
        "rtt_ms_p50": statistics.median(rtts),
        "rtt_ms_min": min(rtts),
        "rtt_ms_max": max(rtts),
    }


def tcp_throughput(host: str, payload_len: int, frames: int, timeout: float) -> dict:
    payload = bytes((i * 13) & 0xFF for i in range(payload_len))
    frame = pack_hdr(OP_PING, 1, payload_len) + payload
    nbytes = 0
    with socket.create_connection((host, TCP_PORT), timeout=timeout) as s:
        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        t0 = time.perf_counter()
        for i in range(frames):
            s.sendall(pack_hdr(OP_PING, i + 1, payload_len) + payload)
            hdr = recv_exact(s, 20)
            magic, op, flags, req_id, seq_pos, plen = HDR.unpack(hdr)
            body = recv_exact(s, plen) if plen else b""
            if magic != MAGIC or op != OP_PING or body != payload:
                raise RuntimeError("TCP throughput echo mismatch")
            nbytes += len(frame) + 20 + plen
        dt = max(time.perf_counter() - t0, 1e-9)
    mib_s = (nbytes / dt) / (1024.0 * 1024.0)
    return {
        "payload": payload_len,
        "frames": frames,
        "bytes": nbytes,
        "seconds": dt,
        "mib_s": mib_s,
        "mb_s": (nbytes / dt) / 1e6,
    }


def udp_throughput(host: str, payload_len: int, frames: int, timeout: float) -> dict:
    payload = bytes((i * 7) & 0xFF for i in range(payload_len))
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(timeout)
    ok = 0
    lost = 0
    nbytes = 0
    t0 = time.perf_counter()
    try:
        for i in range(frames):
            pkt = pack_hdr(OP_PING, i + 1, payload_len, seq_pos=i) + payload
            sock.sendto(pkt, (host, UDP_PORT))
            try:
                data, _ = sock.recvfrom(20 + payload_len + 64)
            except socket.timeout:
                lost += 1
                continue
            if len(data) != 20 + payload_len or data[20:] != payload:
                lost += 1
                continue
            ok += 1
            nbytes += len(pkt) * 2
    finally:
        sock.close()
    dt = max(time.perf_counter() - t0, 1e-9)
    return {
        "payload": payload_len,
        "frames": frames,
        "ok": ok,
        "lost": lost,
        "seconds": dt,
        "mib_s": ((nbytes / dt) / (1024.0 * 1024.0)) if ok else 0.0,
        "mb_s": ((nbytes / dt) / 1e6) if ok else 0.0,
    }


class MockBench(threading.Thread):
    def __init__(self) -> None:
        super().__init__(daemon=True)
        self.tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.tcp.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.tcp.bind(("127.0.0.1", TCP_PORT))
        self.tcp.listen(4)
        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp.bind(("127.0.0.1", UDP_PORT))
        self.stop = threading.Event()

    def run(self) -> None:
        self.tcp.settimeout(0.2)
        self.udp.settimeout(0.2)
        while not self.stop.is_set():
            try:
                conn, _ = self.tcp.accept()
            except socket.timeout:
                conn = None
            except OSError:
                break
            if conn is not None:
                threading.Thread(target=self._tcp_client, args=(conn,), daemon=True).start()
            try:
                data, addr = self.udp.recvfrom(70000)
                self.udp.sendto(data, addr)
            except socket.timeout:
                pass
            except OSError:
                break

    def _tcp_client(self, conn: socket.socket) -> None:
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        try:
            while True:
                hdr = recv_exact(conn, 20)
                magic, op, flags, req_id, seq_pos, plen = HDR.unpack(hdr)
                body = recv_exact(conn, plen) if plen else b""
                if op == OP_HELLO:
                    payload = struct.pack(">IIII", 1, 1, 0x7F000001, 123456)
                    conn.sendall(pack_hdr(OP_HELLO, req_id, 16) + payload)
                elif op == OP_PING:
                    conn.sendall(hdr + body)
                else:
                    conn.sendall(pack_hdr(op, req_id, 0, flags=0x8000))
        except (EOFError, OSError):
            pass
        finally:
            conn.close()

    def close(self) -> None:
        self.stop.set()
        try:
            self.tcp.close()
        except OSError:
            pass
        try:
            self.udp.close()
        except OSError:
            pass


def run_suite(host: str, timeout: float, quick: bool) -> dict:
    hello = tcp_hello(host, timeout)
    ping_n = 8 if quick else 32
    frames = 16 if quick else 64
    tcp_rtt = [tcp_ping_rtt(host, n, ping_n, timeout) for n in SIZES]
    tcp_tp = [tcp_throughput(host, n, frames, timeout) for n in SIZES]
    udp_sizes = [n for n in SIZES if n <= 8192]
    udp_tp = [udp_throughput(host, n, frames, timeout) for n in udp_sizes]
    best_tcp = max(tcp_tp, key=lambda r: r["mb_s"])
    return {
        "hello": {k: v for k, v in hello.items() if k != "ip_be"},
        "tcp_rtt": tcp_rtt,
        "tcp_throughput": tcp_tp,
        "udp_throughput": udp_tp,
        "best_tcp_mb_s": best_tcp["mb_s"],
        "best_tcp_payload": best_tcp["payload"],
    }


def selftest() -> int:
    mock = MockBench()
    mock.start()
    time.sleep(0.05)
    try:
        result = run_suite("127.0.0.1", timeout=2.0, quick=True)
    finally:
        mock.close()
        mock.join(1.0)
    if result["hello"]["nic_name"] != "wifi":
        print("SELFTEST FAIL: hello nic", result["hello"])
        return 1
    if result["best_tcp_mb_s"] <= 0:
        print("SELFTEST FAIL: zero throughput")
        return 1
    if any(r["lost"] for r in result["udp_throughput"]):
        print("SELFTEST FAIL: UDP loss on loopback", result["udp_throughput"])
        return 1
    print("SELFTEST PASS")
    print(json.dumps({"best_tcp_mb_s": result["best_tcp_mb_s"], "nic": result["hello"]["nic_name"]}))
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Host client for wii-eth-bench.dol")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--host", help="Wii LAN address (redact in logs)")
    ap.add_argument("--timeout", type=float, default=5.0)
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--out", help="write JSON telemetry (use gitignored .audit/)")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    if not args.host:
        ap.error("--host is required unless --selftest")
    result = run_suite(args.host, timeout=args.timeout, quick=args.quick)
    text = json.dumps(result, indent=2)
    print(text)
    print(f"RAW_SOCKET_MB_S {result['best_tcp_mb_s']:.4f} nic={result['hello']['nic_name']}")
    if args.out:
        path = Path(args.out)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
