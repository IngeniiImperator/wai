"""Launch quick.dol, grab capture frames, and collect results."""
import os, re, socket, subprocess, sys, time, urllib.request
from pathlib import Path

here = Path(__file__).parent
ip = os.environ.get("WII_IP") or re.search(r"(\d+\.){3}\d+", (here.parents[1] / ".audit" / "wii_target.env").read_text()).group()
cap = os.environ.get("WII_CAPTURE_URL", "")
run = here / time.strftime("run_%H%M%S")
run.mkdir()

def log(*a):
    print(time.strftime("%H:%M:%S"), *(str(x).replace(ip, "<WII_LAN_IP>") for x in a), flush=True)

def grab(name):
    if not cap:
        return
    try:
        (run / f"{name}.jpg").write_bytes(urllib.request.urlopen(cap, timeout=5).read())
    except Exception as e:
        log("capture failed", e)

env = {**os.environ, "WIILOAD": "tcp:" + ip}
for attempt in range(6):
    r = subprocess.run(["/opt/devkitpro/tools/bin/wiiload", str(here / "quick.dol")],
                       env=env, capture_output=True, text=True, timeout=90)
    if r.returncode == 0:
        log("launched")
        break
    log("wiiload failed", (r.stdout + r.stderr)[-120:].strip())
    time.sleep(5)
else:
    sys.exit(1)

t0 = time.time()
shots = [(20, "agon80"), (95, "agon160"), (170, "flat"), (245, "waves"), (306, "results")]
for at, name in shots:
    time.sleep(max(0, at - (time.time() - t0)))
    grab(name)
    log("grabbed", name)

deadline = time.time() + 240
while time.time() < deadline:
    try:
        with socket.create_connection((ip, 4311), 5) as s:
            s.settimeout(10)
            data = b""
            while not data.endswith(b"END\n"):
                chunk = s.recv(4096)
                if not chunk:
                    break
                data += chunk
            if data.endswith(b"END\n"):
                (run / "wii.txt").write_bytes(data)
                grab("results2")
                s.sendall(b"Q")
                time.sleep(1)
                log("collected")
                print(data.decode())
                time.sleep(15)
                grab("after")
                sys.exit(0)
    except OSError:
        pass
    time.sleep(3)
grab("timeout")
log("no results")
sys.exit(2)
