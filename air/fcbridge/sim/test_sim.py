#!/usr/bin/env python3
"""Integration test: the real fcbridge binary against fakefc.py on a pty.

    air/fcbridge/sim/run.sh            # builds fcbridge for the host and runs this

Mode A (MSP companion) and mode B (CRSF receiver): pilot and AI packets over UDP, telemetry and
OSD back, arbitration and failsafe timing as seen by the "flight controller".
"""
import os
import socket
import struct
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fakefc import FakeFC  # noqa: E402

BIN = sys.argv[1] if len(sys.argv) > 1 else "fcbridge"
fails = 0


def check(cond, msg):
    global fails
    print(("ok    " if cond else "FAIL  ") + msg)
    if not cond:
        fails += 1


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def rc_packet(ch, seq=0):
    return b"RC" + bytes([1, 0]) + struct.pack("<H16H", seq & 0xFFFF, *ch)


class Sender:
    """Sends RC packets at a fixed rate in the background until stopped."""

    def __init__(self, port, ch, hz=50):
        self.port, self.ch, self.hz = port, list(ch), hz
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.run = True
        self.th = threading.Thread(target=self._loop, daemon=True)
        self.th.start()

    def _loop(self):
        seq = 0
        while self.run:
            self.sock.sendto(rc_packet(self.ch, seq), ("127.0.0.1", self.port))
            seq += 1
            time.sleep(1.0 / self.hz)

    def stop(self):
        self.run = False
        self.th.join(1)


class Downlink:
    """Collects telemetry lines and OSD packets fcbridge sends to the 'wfb-ng downlink'."""

    def __init__(self, port):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", port))
        self.sock.settimeout(0.1)
        self.tm, self.osd = [], []
        self.run = True
        self.th = threading.Thread(target=self._loop, daemon=True)
        self.th.start()

    def _loop(self):
        while self.run:
            try:
                d = self.sock.recv(2048)
            except socket.timeout:
                continue
            if d.startswith(b"tm "):
                self.tm.append(dict(kv.split("=", 1) for kv in d.decode().split()[1:]))
            elif d.startswith(b"OSD"):
                self.osd.append(d[3:])

    def stop(self):
        self.run = False
        self.th.join(1)


def start(mode, fc, extra):
    ports = dict(pilot=free_port(), ai=free_port(), down=free_port())
    args = [BIN, "-m", mode, "-d", fc.path, "-u", "127.0.0.1:%d" % ports["pilot"],
            "-a", "127.0.0.1:%d" % ports["ai"], "-t", "127.0.0.1:%d" % ports["down"]] + extra
    p = subprocess.Popen(args, stderr=subprocess.PIPE, text=True)
    time.sleep(0.3)
    return p, ports


def recent(lst, lock, since):
    with lock:
        return [c for (t, c) in lst if t >= since]


def test_msp():
    print("== mode A: MSP companion")
    fc = FakeFC("msp")
    fc.own_rc[6] = 1000                                     # AI switch (ch7) off on the ELRS radio
    p, ports = start("msp", fc, ["-s", "7", "-r", "50"])
    down = Downlink(ports["down"])
    try:
        time.sleep(1.0)
        check(fc.requests.get(105, 0) > 10, "polls MSP_RC (%d)" % fc.requests.get(105, 0))
        check(not recent(fc.set_raw_rc, fc.lock, 0), "no sources -> no MSP_SET_RAW_RC")
        last = down.tm[-1] if down.tm else {}
        check(last.get("armed") == "1" and abs(float(last.get("vbat", 0)) - 16.8) < 0.01 and
              last.get("roll") == "-12.3" and last.get("pitch") == "45.6" and last.get("alt") == "12.34",
              "telemetry decoded: %s" % {k: last.get(k) for k in ("armed", "vbat", "roll", "pitch", "alt")})
        check(last.get("rc", "").startswith("1500,1500,1500,1500,1900"), "FC receiver channels in telemetry")
        check(last.get("lat") == "500000000" and last.get("sats") == "9", "GPS in telemetry")
        osd = b"".join(down.osd)
        check(b"BAT 16.8V" in osd and osd.count(b"$M>") >= 9, "OSD DisplayPort frames forwarded (%d)" % osd.count(b"$M>"))

        pilot = Sender(ports["pilot"], [1400] * 4 + [1900] + [1500] * 11)
        t0 = time.monotonic()
        time.sleep(1.0)
        got = recent(fc.set_raw_rc, fc.lock, t0 + 0.1)
        check(35 <= len(got) <= 60 and all(c[0] == 1400 and c[4] == 1900 for c in got),
              "pilot -> MSP_SET_RAW_RC ~50 Hz with pilot channels (%d)" % len(got))
        pilot.stop()
        time.sleep(0.4)
        t1 = time.monotonic()
        time.sleep(0.5)
        check(not recent(fc.set_raw_rc, fc.lock, t1), "pilot stops -> MSP_SET_RAW_RC stops")

        ai = Sender(ports["ai"], [1800] * 16)
        time.sleep(0.5)
        t2 = time.monotonic()
        time.sleep(0.5)
        check(not recent(fc.set_raw_rc, fc.lock, t2), "AI alive, switch off -> nothing")
        fc.own_rc[6] = 1800                                 # pilot flips the AI switch on the ELRS radio
        time.sleep(0.3)
        t3 = time.monotonic()
        time.sleep(0.6)
        got = recent(fc.set_raw_rc, fc.lock, t3)
        ok = got and all(c[0] == 1800 and c[1] == 1800 and c[3] == 1800 and c[2] == 1500 and c[4] == 1900
                         and c[6] == 1800 for c in got)
        check(bool(ok), "switch on -> AI on roll/pitch/yaw, throttle+arm from the FC receiver (%s)" %
              (got[-1][:8] if got else None))
        last = down.tm[-1]
        check(last.get("src") == "fc" and last.get("ai") == "1", "telemetry shows src=fc ai=1")
        ai.stop()
        t4 = time.monotonic()
        time.sleep(0.6)
        late = recent(fc.set_raw_rc, fc.lock, t4 + 0.3)
        check(not late, "AI stops -> MSP_SET_RAW_RC stops within 300 ms (%d late)" % len(late))
    finally:
        down.stop()
        p.terminate()
        log = p.communicate(timeout=3)[1]
        fc.stop()
    check("mode msp" in log, "startup log line")
    return log


def test_crsf():
    print("== mode B: CRSF receiver")
    fc = FakeFC("crsf")
    p, ports = start("crsf", fc, ["-s", "7", "-r", "100"])
    down = Downlink(ports["down"])
    try:
        time.sleep(0.6)
        check(not recent(fc.crsf_rc, fc.lock, 0), "no pilot -> no CRSF frames (FC failsafe)")
        ch = [1300, 1600, 1100, 1500, 1900, 1500, 1000] + [1500] * 9
        pilot = Sender(ports["pilot"], ch)
        t0 = time.monotonic()
        time.sleep(1.0)
        got = recent(fc.crsf_rc, fc.lock, t0 + 0.1)
        check(70 <= len(got) <= 110 and all(c == ch for c in got),
              "pilot -> CRSF RC ~100 Hz, channels exact after Betaflight decode (%d)" % len(got))
        check(fc.crsf_link_stats >= 3, "link statistics frames (%d)" % fc.crsf_link_stats)
        time.sleep(0.5)
        last = down.tm[-1] if down.tm else {}
        check(abs(float(last.get("vbat", 0)) - 16.8) < 0.01 and last.get("fm") == "ANGLE" and
              abs(float(last.get("pitch", 0)) - 22.9) < 0.1, "CRSF telemetry decoded: %s" %
              {k: last.get(k) for k in ("vbat", "fm", "pitch")})

        ai = Sender(ports["ai"], [1750] * 16)
        pilot.ch[6] = 1900                                  # AI switch on (pilot radio over wfb)
        time.sleep(0.3)
        t1 = time.monotonic()
        time.sleep(0.5)
        got = recent(fc.crsf_rc, fc.lock, t1)
        check(got and all(c[0] == 1750 and c[1] == 1750 and c[3] == 1750 and c[2] == 1100 and c[4] == 1900
                          for c in got), "AI overlay on roll/pitch/yaw, throttle+arm from the pilot")
        pilot.stop()
        t2 = time.monotonic()
        time.sleep(0.6)
        late = recent(fc.crsf_rc, fc.lock, t2 + 0.3)
        check(not late, "pilot lost -> CRSF frames stop within 300 ms even with AI alive (%d late)" % len(late))
        ai.stop()
    finally:
        down.stop()
        p.terminate()
        p.communicate(timeout=3)
        fc.stop()

    print("== mode B with -H (AI keeps flying on pilot loss)")
    fc = FakeFC("crsf")
    p, ports = start("crsf", fc, ["-s", "7", "-H"])
    try:
        pilot = Sender(ports["pilot"], [1500] * 4 + [1900, 1500, 1900] + [1500] * 9)
        ai = Sender(ports["ai"], [1650] * 16)
        time.sleep(0.6)
        pilot.stop()
        time.sleep(0.4)
        t0 = time.monotonic()
        time.sleep(0.5)
        got = recent(fc.crsf_rc, fc.lock, t0)
        check(got and all(c[0] == 1650 and c[4] == 1900 for c in got), "hold: AI flies, arm held")
        ai.stop()
        t1 = time.monotonic()
        time.sleep(0.6)
        check(not recent(fc.crsf_rc, fc.lock, t1 + 0.3), "hold: AI stops too -> frames stop")
    finally:
        p.terminate()
        p.communicate(timeout=3)
        fc.stop()


if __name__ == "__main__":
    log = test_msp()
    test_crsf()
    print("--- fcbridge log (mode A):\n" + "\n".join(log.strip().splitlines()[-3:]))
    print("fcbridge sim: %s" % ("all OK" if not fails else "%d FAILED" % fails))
    sys.exit(1 if fails else 0)
