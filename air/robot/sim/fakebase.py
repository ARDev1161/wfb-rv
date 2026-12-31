"""A fake robot base controller on a pty, for testing robotlink without hardware.

Speaks the same line protocol as the RP2040 + L298N base sketch (docs/robot.md):
  in:  "V v w" (m/s, rad/s), "STOP" (halts and clears a fault); anything else halts
  out: "T ms ticksL ticksR speedL speedR pwmL pwmR fault" every 50 ms
Without a command for 250 ms the wheels stop. Speeds follow the target instantly (no physics).

    python3 fakebase.py      -> prints the pty path, then a status line per second
"""
import os
import threading
import time
import tty

TRACK_M = 0.135
MAX_SPEED = 1.00


class FakeBase:
    def __init__(self):
        self.master, slave = os.openpty()
        tty.setraw(slave)
        self.path = os.ttyname(slave)
        self._slave = slave
        self.lock = threading.Lock()
        self.lines = []            # (time, line) of every line received
        self.target = (0.0, 0.0)   # wheel speeds, m/s
        self.last_cmd = 0.0
        self.fault = False
        self.halts = 0
        self.timeouts = 0
        self.ticks = [0.0, 0.0]
        self._stop = False
        threading.Thread(target=self._rx, daemon=True).start()
        threading.Thread(target=self._tx, daemon=True).start()

    def stop(self):
        self._stop = True

    def _halt(self):
        self.target = (0.0, 0.0)
        self.halts += 1

    def _command(self, line):
        self.lines.append((time.monotonic(), line))
        if line == "STOP":
            self._halt()
            self.fault = False
            return
        parts = line.split()
        if self.fault or len(parts) != 3 or parts[0] != "V":
            self._halt()
            return
        try:
            v, w = float(parts[1]), float(parts[2])
        except ValueError:
            self._halt()
            return
        if abs(v) > 1 or abs(w) > 8:
            self._halt()
            return
        l, r = v - w * TRACK_M / 2, v + w * TRACK_M / 2
        scale = MAX_SPEED / max(MAX_SPEED, abs(l), abs(r))
        self.target = (l * scale, r * scale)
        self.last_cmd = time.monotonic()

    def _rx(self):
        buf = b""
        while not self._stop:
            try:
                d = os.read(self.master, 256)
            except OSError:
                return
            buf += d
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                with self.lock:
                    self._command(raw.rstrip(b"\r").decode(errors="replace"))

    def _tx(self):
        t0 = time.monotonic()
        while not self._stop:
            time.sleep(0.05)
            now = time.monotonic()
            with self.lock:
                if self.target != (0.0, 0.0) and now - self.last_cmd >= 0.25:
                    self._halt()
                    self.timeouts += 1
                l, r = self.target
                self.ticks[0] += abs(l) * 0.05 / (3.14159265 * 0.068 / 20)
                self.ticks[1] += abs(r) * 0.05 / (3.14159265 * 0.068 / 20)
                pl = int(110 + 310 * abs(l)) * (1 if l > 0 else -1) if l else 0
                pr = int(110 + 310 * abs(r)) * (1 if r > 0 else -1) if r else 0
                line = "T %d %d %d %d %d %d %d %d\n" % (
                    int((now - t0) * 1000), int(self.ticks[0]), int(self.ticks[1]),
                    round(abs(l) * 1000), round(abs(r) * 1000), pl, pr, int(self.fault))
            try:
                os.write(self.master, line.encode())
            except OSError:
                return


if __name__ == "__main__":
    fb = FakeBase()
    print(fb.path, flush=True)
    last = 0
    try:
        while True:
            time.sleep(1)
            with fb.lock:
                n = len(fb.lines)
                tail = fb.lines[-1][1] if fb.lines else None
                print("fakebase: lines %d (+%d/s) last %r target %.3f/%.3f timeouts %d" % (
                    n, n - last, tail, fb.target[0], fb.target[1], fb.timeouts), flush=True)
            last = n
    except KeyboardInterrupt:
        fb.stop()
