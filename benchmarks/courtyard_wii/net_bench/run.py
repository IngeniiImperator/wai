import os, re, subprocess, sys, threading, time, urllib.request
from pathlib import Path
here = Path(__file__).parent
ip = os.environ.get("WII_IP") or re.search(r"(\d+\.){3}\d+", (here.parents[1] / ".audit" / "wii_target.env").read_text()).group()
cap = os.environ.get("WII_CAPTURE_URL", "")
run = here / time.strftime("run_%H%M%S"); run.mkdir()
stop = threading.Event()
def grab():
    t0 = time.time()
    if not cap:
        return
    while not stop.is_set():
        try:
            (run / f"f{int(time.time()-t0):03d}.jpg").write_bytes(urllib.request.urlopen(cap, timeout=5).read())
        except Exception: pass
        stop.wait(2)
env = {**os.environ, "WIILOAD": "tcp:" + ip}
for _ in range(6):
    if subprocess.run(["/opt/devkitpro/tools/bin/wiiload", str(here / "netbench.dol")], env=env, capture_output=True, timeout=90).returncode == 0:
        break
    time.sleep(5)
else: sys.exit("wiiload failed")
print("launched", flush=True)
threading.Thread(target=grab, daemon=True).start()
p = subprocess.Popen([sys.executable, "-u", str(here / "host.py"), "--host", ip, "--out", str(run / "result.json"), *sys.argv[1:]], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
for l in p.stdout: print(l.replace(ip, "<WII_LAN_IP>"), end="", flush=True)
rc = p.wait(); time.sleep(15); stop.set(); sys.exit(rc)
