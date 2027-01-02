"""Run a stamped, recorded benchmark: python3 run_bench.py {demo,quick,gx,net} [--scale 0.2]"""
import argparse, socket, sys, time
from pathlib import Path
import runstamp as rs

B = rs.HERE / "build"


def collect(ip, limit):
    end = time.monotonic() + limit
    while time.monotonic() < end:
        try:
            with socket.create_connection((ip, 4311), 3) as s:
                s.settimeout(15)
                data = b""
                while not data.endswith(b"END\n"):
                    d = s.recv(4096)
                    if not d:
                        break
                    data += d
                if data.endswith(b"END\n"):
                    s.sendall(b"Q")
                    time.sleep(1)
                    return data
        except OSError:
            pass
        time.sleep(3)
    raise TimeoutError("no results from the Wii")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bench", choices=["demo", "quick", "gx", "net"])
    ap.add_argument("--scale", default="1")
    ap.add_argument("--require-recording", action="store_true")
    a = ap.parse_args()
    ip = rs._env()["WII_IP"]
    with rs.Run(a.bench + "-bench", require_recording=a.require_recording) as run:
        print("run", run.id, flush=True)
        if a.bench == "demo":
            run.launch(B / "demo.dol")
            run.sink = lambda l: rs.send_to_wii(ip, l)
            for _ in range(30):
                try:
                    rs.send_to_wii(ip, f"T|{int(time.time() * 1000)}")
                    break
                except OSError:
                    time.sleep(1)
            run.phase("live captions")
            run.caption("Hello from the agent", ttl=20)
            time.sleep(25)
        elif a.bench == "net":
            sys.path.insert(0, str(rs.HERE.parent / "courtyard_wii" / "net_bench"))
            import host
            run.sink = host.outbox.put
            run.launch(B / "netbench.dol")
            run.caption("Networked courtyard test starting")
            host.main(run, ["--host", ip, "--scale", a.scale, "--out", str(run.dir / "result.json")])
        else:
            dol, wait = ("quick.dol", 300) if a.bench == "quick" else ("gxbench.dol", 120)
            run.launch(B / dol)
            run.phase("running")
            time.sleep(wait)
            (run.dir / "wii.txt").write_bytes(collect(ip, 400))
        print("saved", run.dir)


if __name__ == "__main__":
    main()
