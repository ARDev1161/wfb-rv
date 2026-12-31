#!/usr/bin/env python3
"""Drive a robot base over wfb-ng (air unit with FC_LINK=robot, air/robot/robotlink.c).

    gs/robot_drive.py                       # keyboard
    gs/robot_drive.py --joy /dev/input/js0  # joystick / radio in USB joystick mode
    gs/robot_drive.py --spnav               # 3Dconnexion SpaceMouse through spacenavd

Sends "V <v m/s> <w rad/s>" 20 times a second to the uplink wfb_tx (127.0.0.1:5630, started by
gs/wfb-gs.sh) and shows the base telemetry ("T ..." lines) and robotlink's status from udp 5631.
Don't run gs/fc_telem.py at the same time (same port).

Keyboard: W/S or Up/Down = speed +/- one step, A/D or Left/Right = turn left/right one step,
Space = stop (V 0 0), X = STOP (also clears a latched fault on the base), I = allow/forbid AI
control on the air unit, Q = quit. Joystick: --axis-v / --axis-w pick the axes (stick up = forward,
stick right = turn right), the keyboard keys still work.
SpaceMouse (--spnav, read from the spacenavd socket, spacenavd keeps running): push the cap
forward/back (device Y) = speed, twist it (around device Z) = turn, let go = stop; button 1 = stop,
button 2 = STOP. The console shows the raw spnav axes. Defaults measured on a SpaceMouse Wireless
(BT): forward = y +176, twist left = rz +176. spacenavd can swap/invert axes in its config, so if
yours differ, read them off the console and pass --spnav-v / --spnav-w (x y z rx ry rz, "-" in front
reverses one, written with =: --spnav-v=-z) and --spnav-scale.

If the link drops, the base stops by itself 250 ms after the last command it got.
Standard library only.
"""
import argparse
import curses
import os
import socket
import struct
import threading
import time

JS_EVENT = struct.Struct("<IhBB")


class Joystick:
    def __init__(self, dev):
        self.axes = {}
        self.fd = os.open(dev, os.O_RDONLY)
        threading.Thread(target=self._run, daemon=True).start()

    def _run(self):
        while True:
            d = os.read(self.fd, JS_EVENT.size)
            if len(d) < JS_EVENT.size:
                return
            _, value, typ, num = JS_EVENT.unpack(d)
            if typ & 0x02:
                self.axes[num] = value / 32767.0


SPNAV_EVENT = struct.Struct("<8i")  # spacenavd protocol 0: type, x y z rx ry rz period | type, button


class SpaceNav:
    """SpaceMouse through spacenavd's unix socket (protocol 0: 32-byte events)."""

    AXES = ("x", "y", "z", "rx", "ry", "rz")

    @classmethod
    def axis(cls, spec):
        """'x' / '-ry' -> (index, sign)"""
        sign = -1 if spec.startswith("-") else 1
        name = spec.lstrip("+-")
        if name not in cls.AXES:
            raise ValueError("spnav axis must be one of %s (optionally with -), got %r" % (" ".join(cls.AXES), spec))
        return cls.AXES.index(name), sign

    def __init__(self, path, scale, timeout, v_axis="y", w_axis="rz"):
        self.v_axis = self.axis(v_axis)
        self.w_axis = self.axis(w_axis)
        self.scale = scale
        self.timeout = timeout
        self.motion = (0,) * 6
        self.last = (0,) * 6
        self.at = 0.0
        self.buttons = []
        self.ok = True
        self.lock = threading.Lock()
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.connect(path)
        threading.Thread(target=self._run, daemon=True).start()

    def _run(self):
        buf = b""
        while True:
            d = self.sock.recv(4096)
            if not d:
                self.ok = False
                return
            buf += d
            while len(buf) >= SPNAV_EVENT.size:
                e = SPNAV_EVENT.unpack(buf[:SPNAV_EVENT.size])
                buf = buf[SPNAV_EVENT.size:]
                with self.lock:
                    if e[0] == 0:
                        self.motion, self.at = e[1:7], time.monotonic()
                    elif e[0] == 1:
                        self.buttons.append(e[1])

    def read(self):
        """(v, w) in -1..1 (forward, turn left) and the buttons pressed since the last call."""
        with self.lock:
            m, at, b, self.buttons = self.motion, self.at, self.buttons, []
        self.last = m if self.ok and time.monotonic() - at <= self.timeout else (0,) * 6
        if not self.ok or time.monotonic() - at > self.timeout:
            return 0.0, 0.0, b
        clip = lambda x: max(-1.0, min(1.0, x / self.scale))
        (vi, vs), (wi, ws) = self.v_axis, self.w_axis
        return clip(vs * m[vi]), clip(ws * m[wi]), b


def parse_t(line):
    p = line.split()
    if len(p) != 9:
        return None
    try:
        return dict(ms=int(p[1]), tl=int(p[2]), tr=int(p[3]), sl=int(p[4]), sr=int(p[5]),
                    pl=int(p[6]), pr=int(p[7]), fault=int(p[8]))
    except ValueError:
        return None


def main(scr, a):
    curses.curs_set(0)
    scr.nodelay(True)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("0.0.0.0", a.tm_port))
    sock.setblocking(False)
    dest = (a.host, a.port)
    joy = Joystick(a.joy) if a.joy else None
    spn = SpaceNav(a.spnav_sock, a.spnav_scale, a.spnav_timeout, a.spnav_v, a.spnav_w) if a.spnav else None
    v = w = 0.0
    ai = False
    t = None
    t_at = rl_at = 0.0
    rl = ""
    n_t = 0
    rate_t = 0
    rate_at = time.monotonic()
    next_send = time.monotonic()
    msg = ""
    while True:
        k = scr.getch()
        while k != -1:
            if k in (ord("q"), ord("Q")):
                for _ in range(3):
                    sock.sendto(b"#ai 0\nV 0 0\n", dest)
                return
            if k in (ord("w"), ord("W"), curses.KEY_UP):
                v = min(a.vmax, v + a.vstep)
            elif k in (ord("s"), ord("S"), curses.KEY_DOWN):
                v = max(-a.vmax, v - a.vstep)
            elif k in (ord("a"), ord("A"), curses.KEY_LEFT):
                w = min(a.wmax, w + a.wstep)
            elif k in (ord("d"), ord("D"), curses.KEY_RIGHT):
                w = max(-a.wmax, w - a.wstep)
            elif k == ord(" "):
                v = w = 0.0
            elif k in (ord("x"), ord("X")):
                v = w = 0.0
                sock.sendto(b"STOP\n", dest)
                msg = "STOP sent (fault cleared)"
            elif k in (ord("i"), ord("I")):
                ai = not ai
                v = w = 0.0
                msg = "AI allowed" if ai else "AI forbidden"
            k = scr.getch()
        jv = jw = None
        if joy:
            jv = -joy.axes.get(a.axis_v, 0.0)
            jw = -joy.axes.get(a.axis_w, 0.0)
        elif spn:
            jv, jw, pressed = spn.read()
            for b in pressed:
                if b == 0:
                    v = w = 0.0
                    msg = "stop (SpaceMouse button)"
                elif b == 1:
                    v = w = 0.0
                    sock.sendto(b"STOP\n", dest)
                    msg = "STOP sent (fault cleared)"
            if not spn.ok:
                msg = "spacenavd closed the connection"
        if jv is not None:
            if a.invert_v:
                jv = -jv
            if a.invert_w:
                jw = -jw
            jv = 0.0 if abs(jv) < a.deadband else jv
            jw = 0.0 if abs(jw) < a.deadband else jw
            if jv or jw or not a.joy_keys:
                v, w = jv * a.vmax, jw * a.wmax

        while True:
            try:
                d = sock.recv(2048).decode(errors="replace")
            except BlockingIOError:
                break
            for line in d.splitlines():
                if line.startswith("T "):
                    p = parse_t(line)
                    if p:
                        t, t_at = p, time.monotonic()
                        n_t += 1
                elif line.startswith("rl "):
                    rl, rl_at = line[3:], time.monotonic()

        now = time.monotonic()
        if now >= next_send:
            next_send = max(next_send + 1.0 / a.rate, now)
            if ai:
                sock.sendto(b"#ai 1\n", dest)
            else:
                sock.sendto(("#ai 0\nV %.3f %.3f\n" % (v, w)).encode(), dest)
        if now - rate_at >= 1.0:
            rate_t, n_t, rate_at = n_t, 0, now

        scr.erase()
        scr.addstr(0, 0, "robot_drive -> %s:%d   telemetry :%d   (q quit)" % (a.host, a.port, a.tm_port))
        mode = "AI (pilot idle)" if ai else ("joystick" if joy else "SpaceMouse" if spn else "keyboard")
        scr.addstr(2, 0, "command : v %+.2f m/s   w %+.2f rad/s   [%s]" % (v, w, mode))
        if t and now - t_at < 1.0:
            scr.addstr(4, 0, "wheels  : L %4d mm/s  pwm %+4d   R %4d mm/s  pwm %+4d" % (t["sl"], t["pl"], t["sr"], t["pr"]))
            scr.addstr(5, 0, "ticks   : L %d  R %d     telemetry %d/s" % (t["tl"], t["tr"], rate_t))
            if t["fault"]:
                scr.addstr(6, 0, "FAULT   : encoder stopped (wheel stuck / sensor) - press X to clear",
                           curses.A_BOLD | curses.A_REVERSE)
        else:
            scr.addstr(4, 0, "wheels  : no telemetry from the base", curses.A_BOLD)
        if rl and now - rl_at < 3.0:
            scr.addstr(8, 0, "air unit: " + rl)
        else:
            scr.addstr(8, 0, "air unit: NO LINK (wfb-gs.sh running? FC_LINK=robot on the board?)",
                       curses.A_BOLD | curses.A_REVERSE)
        scr.addstr(10, 0, "W/S speed  A/D turn  Space stop  X STOP+clear fault  I AI on/off")
        if spn:
            scr.addstr(12, 0, "spnav   : " + "  ".join("%s %+4d" % (n, x) for n, x in zip(SpaceNav.AXES, spn.last))
                       + "   (speed %s, turn %s)" % (a.spnav_v, a.spnav_w))
        if msg:
            scr.addstr(11, 0, msg)
        scr.refresh()
        time.sleep(0.01)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=5630, help="uplink (GS_FC_RC_PORT)")
    ap.add_argument("--tm-port", type=int, default=5631, help="downlink (GS_FC_TM_PORT)")
    ap.add_argument("--rate", type=float, default=20.0, help="commands per second (base needs 20-50)")
    ap.add_argument("--vmax", type=float, default=1.0, help="m/s at full stick (default 1.0)")
    ap.add_argument("--wmax", type=float, default=6.283, help="rad/s at full stick (default 6.283: one turn per second)")
    ap.add_argument("--vstep", type=float, default=0.10, help="keyboard speed step, m/s")
    ap.add_argument("--wstep", type=float, default=0.785, help="keyboard turn step, rad/s (1/8 turn)")
    ap.add_argument("--joy", help="joystick device, e.g. /dev/input/js0")
    ap.add_argument("--axis-v", type=int, default=1, help="joystick axis for speed (default 1: left stick Y)")
    ap.add_argument("--axis-w", type=int, default=0, help="joystick axis for turning (default 0: left stick X)")
    ap.add_argument("--invert-v", action="store_true")
    ap.add_argument("--invert-w", action="store_true")
    ap.add_argument("--deadband", type=float, default=0.05)
    ap.add_argument("--joy-keys", action="store_true", help="keyboard steps stay when the stick is centred")
    ap.add_argument("--spnav", action="store_true", help="drive with a SpaceMouse through spacenavd")
    ap.add_argument("--spnav-sock", default="/run/spnav.sock")
    ap.add_argument("--spnav-v", default="y", help="spnav axis for speed (default y: push the cap forward)")
    ap.add_argument("--spnav-w", default="rz", help="spnav axis for turning (default rz: twist left = turn left)")
    ap.add_argument("--spnav-scale", type=float, default=176.0, help="spnav value for full speed / full turn (default 176)")
    ap.add_argument("--spnav-timeout", type=float, default=1.0,
                    help="stop if spacenavd sends no motion for this many seconds (default 1)")
    a = ap.parse_args()
    if a.joy and a.spnav:
        ap.error("--joy and --spnav are exclusive")
    try:
        SpaceNav.axis(a.spnav_v), SpaceNav.axis(a.spnav_w)
    except ValueError as e:
        ap.error(str(e))
    try:
        curses.wrapper(main, a)
    except KeyboardInterrupt:
        pass
