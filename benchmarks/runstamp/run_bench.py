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


def to_png(raw):
    """Convert a 640-wide YUYV readback to PNG when Pillow is available."""
    try:
        from PIL import Image
    except ImportError:
        return
    b = raw.read_bytes()
    px = bytearray()
    for i in range(0, len(b), 4):
        y0, u, y1, v = b[i] - 16, b[i + 1] - 128, b[i + 2] - 16, b[i + 3] - 128
        for y in (y0, y1):
            px += bytes(max(0, min(255, int(c))) for c in (1.164 * y + 1.596 * v, 1.164 * y - 0.392 * u - 0.813 * v, 1.164 * y + 2.017 * u))
    Image.frombytes("RGB", (640, len(b) // 1280), bytes(px)).save(raw.with_suffix(".png"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bench", choices=["demo", "quick", "gx", "net"])
    ap.add_argument("--scale", default="1")
    ap.add_argument("--require-recording", action="store_true")
    ap.add_argument("--shots", action="store_true", help="read back console frames (net only)")
    a = ap.parse_args()
    ip = rs._env()["WII_IP"]
    with rs.Run(a.bench + "-bench", require_recording=a.require_recording,
                console_captions=a.bench in ("demo", "net")) as run:
        print("run", run.id, flush=True)
        if a.bench == "demo":
            run.launch(B / "demo.dol")
            run.sink = lambda l: rs.send_to_wii(ip, l)
            for _ in range(30):
                try:
                    rs.send_to_wii(ip, f"T|{rs.now_ms()}")
                    break
                except OSError:
                    time.sleep(1)
            else:
                raise TimeoutError("demo listener did not answer")
            run.phase("live captions")
            run.caption("Hello from the agent", ttl=20)
            time.sleep(25)
        elif a.bench == "net":
            sys.path.insert(0, str(rs.HERE.parent / "courtyard_wii" / "net_bench"))
            import host
            run.sink = host.outbox.put
            host.clock_ms = rs.now_ms
            run.launch(B / "netbench.dol", extra=[host.__file__, __file__])
            run.caption("Networked courtyard test starting")
            args = ["--host", ip, "--scale", a.scale, "--out", str(run.dir / "result.json")] + (["--shots"] if a.shots else [])
            try:
                host.main(run, args)
            except BaseException:
                try:  # return the console to the Homebrew Channel
                    link = host.connect((ip, 4311), 10)
                    link.send(host.QUIT)
                    time.sleep(1)
                except OSError:
                    pass
                raise
            run.check_results(run.dir / "result.json")
            for raw in run.dir.glob("*.yuyv"):
                to_png(raw)
        else:
            dol, wait = ("quick.dol", 300) if a.bench == "quick" else ("gxbench.dol", 120)
            run.launch(B / dol, extra=[__file__])
            run.phase("running")
            time.sleep(wait)
            (run.dir / "wii.txt").write_bytes(collect(ip, 400))
            run.check_results(run.dir / "wii.txt")
        run.mark("program_end")
        print("saved", run.dir)


if __name__ == "__main__":
    main()
