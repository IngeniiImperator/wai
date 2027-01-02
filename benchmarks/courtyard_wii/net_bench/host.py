"""Authoritative host for the networked courtyard test."""
import argparse, json, queue, math, select, socket, struct, time
from pathlib import Path

HDR = struct.Struct(">IHHIII")
MAGIC = 0x574D5348
STATE, RECV, SHOWN, INPUT, STATS, QUIT, STAMP, SHOT = range(0x100, 0x108)
outbox = queue.Queue()  # stamp commands from other threads
clock_ms = lambda: int(time.time() * 1000)
CHECK, AUTO = 1, 2
HZ = 30


class World:
    def __init__(self):
        self.tick = 0
        self.ack = 0
        self.p = [-3000, 0, 5000]

    def step(self):
        self.tick += 1

    def move(self, i, dx, dz):
        if abs(dx) > 1 or abs(dz) > 1 or i <= self.ack:
            return
        self.p[0] = max(-9000, min(9000, self.p[0] + dx * 400))
        self.p[2] = max(-9000, min(9000, self.p[2] + dz * 400))
        self.ack = i

    def pos(self):
        t = self.tick / HZ
        ph = (t % 12) / 12
        x = int(-6000 + 12000 * (1 - abs(2 * ph - 1)))
        z = int(1500 * math.sin(t * 0.7))
        return [x, 0, z, *self.p, x - 1100, 0, z]


class Link:
    def __init__(self, addr):
        self.s = socket.create_connection(addr, 5)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.buf = b""

    def send(self, op, flags=0, req=0, seq=0, data=b""):
        self.s.sendall(HDR.pack(MAGIC, op, flags, req, seq, len(data)) + data)

    def poll(self, timeout):
        out = []
        if select.select([self.s], [], [], max(0, timeout))[0]:
            d = self.s.recv(65536)
            if not d:
                raise ConnectionError("closed")
            self.buf += d
            while len(self.buf) >= 20:
                m, op, fl, req, seq, n = HDR.unpack_from(self.buf)
                assert m == MAGIC
                if len(self.buf) < 20 + n:
                    break
                out.append((op, req, seq, self.buf[20:20 + n]))
                self.buf = self.buf[20 + n:]
        return out

    def shot(self):
        """Read back the console framebuffer (stamped builds only) as raw YUYV."""
        rows, y, h = {}, 0, 480
        while y < h:
            self.send(SHOT, seq=y)
            done, end = False, time.monotonic() + 20
            while not done:
                if time.monotonic() > end:
                    raise TimeoutError("shot")
                for op, _, seq, d in self.poll(0.5):
                    if op == SHOT:
                        if d:
                            rows[seq] = rows.get(seq, b"") + d
                        else:
                            h, done = seq, True
            y += 16
        return b"".join(rows[i] for i in range(h))

    def stats(self, reset=True):
        self.send(STATS, 1 if reset else 0)
        end = time.monotonic() + 10
        while time.monotonic() < end:
            for op, _, _, d in self.poll(0.5):
                if op == STATS:
                    lines = d.decode().splitlines()
                    r = {"info": lines[0]}
                    kv = lambda l: {k: int(v) for k, v in (x.split("=") for x in l.split())}
                    r.update(kv(lines[1]))
                    for l in lines[2:]:
                        k, rest = l.split(" ", 1)
                        r[k] = kv(rest)
                    return r
        raise TimeoutError("stats")


def connect(addr, wait=60):
    end = time.monotonic() + wait
    while True:
        try:
            return Link(addr)
        except OSError:
            if time.monotonic() > end:
                raise
            time.sleep(1)


def summary(v):
    if not v:
        return {}
    v = sorted(v)
    q = lambda p: round(v[max(0, math.ceil(len(v) * p) - 1)], 2)
    return {"n": len(v), "p50": q(.5), "p95": q(.95), "p99": q(.99), "max": q(1)}


class Run:
    def __init__(self, addr, immediate):
        self.addr, self.w, self.immediate = addr, World(), immediate
        self.link = connect(addr)
        self.t0 = time.monotonic()

    def advance(self):
        target = int((time.monotonic() - self.t0) * HZ)
        while self.w.tick < target:
            self.w.step()
        return self.t0 + (self.w.tick + 1) / HZ - time.monotonic()

    def phase(self, secs, load=0, checks=20, auto=True, drop_at=None, drop_for=5):
        self.link.stats()
        start = time.monotonic()
        sent, expect, rtt = {}, {}, []
        ok = bad = 0
        every = max(2, int(secs * HZ / max(checks, 1)) // 2 * 2)
        last_sent = -1
        pending = False
        dropped = recovered = None
        first_after = None
        self.advance()
        base = self.w.tick
        while time.monotonic() - start < secs:
            wait = self.advance()
            while self.link and not outbox.empty():
                cmd = outbox.get()
                if cmd.startswith("T|"):  # stamp the clock at send time
                    cmd = f"T|{clock_ms()}"
                self.link.send(STAMP, data=cmd.encode()[:255])
            el = time.monotonic() - start
            if drop_at is not None and dropped is None and el >= drop_at:
                self.link.s.close()
                self.link = None
                dropped = el
            if self.link is None:
                if el < dropped + drop_for:
                    time.sleep(0.02)
                    continue
                rc = time.monotonic()
                self.link = connect(self.addr, 15)
                self.advance()
                first_after = self.w.tick
                pending = True
            tick = self.w.tick
            if tick != last_sent and (tick % 2 == 0 or pending or tick - last_sent > 2):
                pos = self.w.pos()
                fl = AUTO if auto else 0
                rel = tick - base
                if (rel // every > (last_sent - base) // every and len(expect) < checks and el < secs - 0.5) or tick == first_after:
                    fl |= CHECK
                    expect[tick] = pos
                self.link.send(STATE, fl, 0, tick, struct.pack(">II9i", self.w.ack, load, *pos))
                sent[tick] = time.monotonic()
                last_sent, pending = tick, False
            for op, req, seq, d in self.link.poll(wait):
                now = time.monotonic()
                if op == RECV and seq in sent:
                    rtt.append((now - sent.pop(seq)) * 1000)
                elif op == SHOWN:
                    if list(struct.unpack(">9i", d)) == expect.get(seq):
                        ok += 1
                    else:
                        bad += 1
                    if seq == first_after:
                        recovered = round((now - rc) * 1000, 1)
                elif op == INPUT:
                    self.w.move(req, *struct.unpack(">ii", d))
                    pending = pending or self.immediate
        end = time.monotonic() + 0.3
        while time.monotonic() < end and ok + bad < len(expect):
            for op, req, seq, d in self.link.poll(0.05):
                if op == SHOWN:
                    if list(struct.unpack(">9i", d)) == expect.get(seq):
                        ok += 1
                    else:
                        bad += 1
                elif op == INPUT:
                    self.w.move(req, *struct.unpack(">ii", d))
        st = self.link.stats()
        return {"secs": secs, "load": load, "immediate": self.immediate, "rtt_ms": summary(rtt),
                "checks_sent": len(expect), "checks_ok": ok, "checks_bad": bad,
                "recover_ms": recovered, "client": st}


def main(run=None, argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=4311)
    ap.add_argument("--scale", type=float, default=1.0)
    ap.add_argument("--out", default="result.json")
    ap.add_argument("--manual", type=float, default=0)
    ap.add_argument("--shots", action="store_true")
    a = ap.parse_args(argv)
    r = Run((a.host, a.port), True)
    k = a.scale
    plan = [("warmup", dict(secs=5 * k), True),
            ("base_1", dict(secs=60 * k), True),
            ("fixed_15hz", dict(secs=45 * k), False),
            ("load_4000", dict(secs=60 * k, load=4000), True),
            ("disconnect", dict(secs=max(40 * k, 12), drop_at=max(15 * k, 3)), True),
            ("base_2", dict(secs=60 * k), True)]
    if a.manual:
        plan = [("manual", dict(secs=a.manual, auto=False), True)]
    res = {}
    for name, kw, imm in plan:
        r.immediate = imm
        if run:
            run.sync_clock()
            run.phase(name)
        res[name] = r.phase(**kw)
        print(time.strftime("%H:%M:%S"), name, json.dumps(res[name]), flush=True)
        Path(a.out).write_text(json.dumps(res, indent=1))
    if a.shots:  # after all phases, so readback cannot disturb measurements
        if run:
            run.caption("Final frame read back from the console", ttl=60)
        for name, load in (("base", 0), ("load_4000", 4000)):
            if run:
                run.phase("shot " + name)
            for _ in range(3):
                try:
                    r.phase(1, load=load, checks=0, auto=False)
                    Path(a.out).with_name(f"console_{name}.yuyv").write_bytes(r.link.shot())
                    break
                except (OSError, AssertionError) as e:  # readback is optional
                    print("readback failed:", type(e).__name__, flush=True)
                    r.link.s.close()
                    r.link = connect(r.addr, 15)
    r.link.send(QUIT)
    time.sleep(0.5)


if __name__ == "__main__":
    main()
