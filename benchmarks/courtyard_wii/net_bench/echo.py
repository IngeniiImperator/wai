import os, re, socket, struct, subprocess, threading, time, json, sys
from pathlib import Path
from host import summary
here = Path(__file__).parent
ip = os.environ.get("WII_IP") or re.search(r"(\d+\.){3}\d+", (here.parents[1] / ".audit" / "wii_target.env").read_text()).group()
env = {**os.environ, "WIILOAD": "tcp:" + ip}
for _ in range(0 if "noload" in sys.argv else 6):
    if subprocess.run(["/opt/devkitpro/tools/bin/wiiload", str(here / "echo.dol")], env=env, capture_output=True, timeout=90).returncode == 0: break
    time.sleep(5)
else:
    if "noload" not in sys.argv: sys.exit("launch failed")

def conn():
    for _ in range(60):
        try:
            s = socket.create_connection((ip, 4311), 5); s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1); return s
        except OSError: time.sleep(1)
    sys.exit("no conn")

def probe(kind, secs, hz=15):
    if kind == "tcp":
        s = conn()
    else:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.connect((ip, 4312))
    sent, got = {}, {}
    def rx():
        buf = b""
        s.settimeout(0.5)
        while not fin.is_set():
            try: d = s.recv(4096)
            except socket.timeout: continue
            except OSError: return
            if not d: return
            buf += d; t = time.perf_counter()
            while len(buf) >= 64:
                i = struct.unpack_from(">I", buf, 4)[0]; buf = buf[64:]; got[i] = t
    fin = threading.Event(); th = threading.Thread(target=rx); th.start()
    t0 = time.perf_counter(); n = int(secs * hz)
    for i in range(n):
        time.sleep(max(0, t0 + i / hz - time.perf_counter()))
        sent[i] = time.perf_counter(); s.send(b"PING" + struct.pack(">I", i) + bytes(56))
    time.sleep(3); fin.set(); th.join(); s.close()
    r = [(got[i] - sent[i]) * 1000 for i in got]
    # longest gap between arrivals
    arr = sorted(got.values()); gaps = [(b - a) * 1000 for a, b in zip(arr, arr[1:])]
    out = {"kind": kind, "sent": n, "lost": n - len(got), "rtt": summary(r), "over200": sum(x > 200 for x in r), "over500": sum(x > 500 for x in r), "gap": summary(gaps)}
    print(time.strftime("%H:%M:%S"), json.dumps(out), flush=True)
    return out

conn().close()
res = [probe(k, 30) for k in ("tcp", "udp", "tcp", "udp")]
Path(here / time.strftime("echo_%H%M%S.json")).write_text(json.dumps(res, indent=1))
s = conn(); s.send(b"Q"); time.sleep(0.5)
