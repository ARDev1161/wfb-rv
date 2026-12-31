"""Integration test: robotlink (host build) against the fake base on a pty.

    python3 test_robot.py path/to/robotlink
"""
import os
import socket
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fakebase import FakeBase  # noqa: E402

fails = 0


def check(name, ok, info=""):
    global fails
    print("%-4s %s%s" % ("ok" if ok else "FAIL", name, ("  (%s)" % info) if info else ""))
    if not ok:
        fails += 1


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def main():
    exe = sys.argv[1]
    fb = FakeBase()
    pp, ap = free_port(), free_port()
    tm = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    tm.bind(("127.0.0.1", 0))
    tm.setblocking(False)
    tmp = tm.getsockname()[1]
    proc = subprocess.Popen([exe, "-d", fb.path, "-u", "127.0.0.1:%d" % pp, "-a", "127.0.0.1:%d" % ap,
                             "-t", "127.0.0.1:%d" % tmp], stderr=subprocess.PIPE, text=True)
    tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    pilot = lambda b: tx.sendto(b, ("127.0.0.1", pp))   # noqa: E731
    ai = lambda b: tx.sendto(b, ("127.0.0.1", ap))      # noqa: E731
    got = []

    def drain():
        while True:
            try:
                got.append(tm.recv(2048).decode())
            except BlockingIOError:
                return

    def run(seconds, every=0.05, fn=None):
        t_end = time.monotonic() + seconds
        while time.monotonic() < t_end:
            if fn:
                fn()
            drain()
            time.sleep(every)

    def base_lines(since):
        with fb.lock:
            return [l for t, l in fb.lines if t >= since]

    try:
        time.sleep(0.3)
        # 1. pilot drives at 20 Hz, the base follows and telemetry comes back
        t = time.monotonic()
        run(1.0, fn=lambda: pilot(b"V 0.20 0.00\n"))
        lines = base_lines(t)
        check("pilot lines reach the base", len(lines) >= 17 and all(l == "V 0.20 0.00" for l in lines),
              "%d lines" % len(lines))
        with fb.lock:
            check("base runs at the commanded speed", abs(fb.target[0] - 0.2) < 1e-6)
        tl = [g for g in got if g.startswith("T ")]
        check("base telemetry forwarded", len(tl) >= 15 and tl[-1].split()[4] == "200", "%d T lines" % len(tl))
        check("status lines", any(g.startswith("rl src=pilot") for g in got))

        # 2. silence -> the base stops by itself (link-loss failsafe lives in the base)
        run(0.5)
        with fb.lock:
            check("silence stops the base", fb.target == (0.0, 0.0) and fb.timeouts >= 1)

        # 3. junk and over-long lines are dropped, not forwarded
        t = time.monotonic()
        pilot(b"RESET\n" + b"V " + b"1" * 60 + b"\n" + b"\x01\x02\n")
        run(0.3)
        check("junk not forwarded", base_lines(t) == [])

        # 4. AI is ignored unless the pilot allowed it
        t = time.monotonic()
        run(0.5, fn=lambda: ai(b"V 0.10 0.50\n"))
        check("AI ignored without #ai 1", base_lines(t) == [])

        # 5. pilot allows AI and keeps the heartbeat: AI drives
        t = time.monotonic()
        run(1.0, fn=lambda: (pilot(b"#ai 1\n"), ai(b"V 0.10 0.50\n")))
        lines = base_lines(t)
        check("AI drives with #ai 1", len(lines) >= 15 and all(l == "V 0.10 0.50" for l in lines),
              "%d lines" % len(lines))

        # 6. pilot command overrides AI immediately
        t = time.monotonic()
        run(0.5, fn=lambda: (pilot(b"V -0.15 0.00\n"), ai(b"V 0.10 0.50\n")))
        lines = base_lines(t)
        check("pilot overrides AI", lines and all(l == "V -0.15 0.00" for l in lines[1:]),
              "%s" % sorted(set(lines)))

        # 7. pilot heartbeat lost -> AI no longer forwarded
        run(0.4, fn=lambda: pilot(b"#ai 1\n"))
        t = time.monotonic() + 0.6
        run(1.2, fn=lambda: ai(b"V 0.10 0.50\n"))
        check("AI stops when the pilot link drops", base_lines(t) == [])

        # 8. #ai 0 revokes AI
        run(0.3, fn=lambda: pilot(b"#ai 1\n"))
        t = time.monotonic() + 0.1
        run(0.6, fn=lambda: (pilot(b"#ai 0\n"), ai(b"V 0.10 0.50\n")))
        check("#ai 0 revokes AI", base_lines(t) == [])

        # 9. STOP from the pilot passes (clears a base fault)
        with fb.lock:
            fb.fault = True
        t = time.monotonic()
        pilot(b"STOP\n")
        run(0.3)
        lines = base_lines(t)
        with fb.lock:
            fault = fb.fault
        check("STOP forwarded and clears fault", lines == ["STOP"] and not fault)

        # 10. STOP from AI (not allowed to drive) stops but does not clear a fault
        with fb.lock:
            fb.fault = True
        t = time.monotonic()
        ai(b"STOP\n")
        run(0.3)
        lines = base_lines(t)
        with fb.lock:
            fault = fb.fault
            fb.fault = False
        check("AI STOP -> V 0 0, fault kept", lines == ["V 0 0"] and fault, "%s" % lines)

        # 11. several lines in one datagram, CRLF
        t = time.monotonic()
        pilot(b"V 0.05 0.00\r\nV 0.06 0.00\n")
        run(0.2)
        check("multi-line datagram, CRLF", base_lines(t) == ["V 0.05 0.00", "V 0.06 0.00"])
    finally:
        proc.terminate()
        _, err = proc.communicate(timeout=3)
        fb.stop()
    check("clean exit", "robotlink: exit" in err, err.strip().splitlines()[-1] if err.strip() else "")
    print("robotlink sim: %s" % ("all OK" if not fails else "%d FAILED" % fails))
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
