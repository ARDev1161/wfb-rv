#!/usr/bin/env python3
"""Pilot RC over wfb-ng: a radio connected to the PC as a USB joystick -> RC packets -> the air unit.

    gs/fc_rc.py --show                       # print raw axes/buttons to work out the mapping
    gs/fc_rc.py [--dev /dev/input/js0] [--map 0,1,2,3,4,5,6,7] [--invert 1] [--buttons 9:5,10:6]
    gs/fc_rc.py --center                     # no joystick: send centered sticks (bench tests)

EdgeTX radios in USB "Joystick" mode expose their channels as joystick axes. --map lists, for
channel 1, 2, ..., the axis number that carries it (default: axis N -> channel N+1); --invert
takes 1-based channel numbers; --buttons maps button numbers to channels (pressed = 2000 us).
Channel order is whatever the FC expects (Betaflight default AETR: roll, pitch, throttle, yaw,
then AUX1..). Unmapped channels stay at 1500 us, except that unmapped throttle (ch3) is 988.

Packets ("RC" v1, see air/fcbridge/fc_wire.h) go at --rate Hz to the local input of the
uplink wfb_tx (default 127.0.0.1:5630, started by gs/wfb-gs.sh). Standard library only.
"""
import argparse
import os
import select
import socket
import struct
import sys
import time

JS_EVENT = struct.Struct("<IhBB")   # time, value, type, number
JS_BUTTON, JS_AXIS, JS_INIT = 0x01, 0x02, 0x80


def rc_packet(ch, seq):
    return b"RC" + bytes([1, 0]) + struct.pack("<H16H", seq & 0xFFFF, *ch)


def axis_to_us(v):
    return max(988, min(2012, 1500 + round(v * 512 / 32767)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dev", default="/dev/input/js0")
    ap.add_argument("--map", default="", help="axis number for channel 1,2,...")
    ap.add_argument("--invert", default="", help="1-based channels to invert")
    ap.add_argument("--buttons", default="", help="button:channel pairs, e.g. 0:5,1:6")
    ap.add_argument("--dest", default="127.0.0.1:5630")
    ap.add_argument("--rate", type=float, default=50)
    ap.add_argument("--show", action="store_true", help="print raw axes/buttons")
    ap.add_argument("--center", action="store_true", help="no joystick, centered sticks")
    a = ap.parse_args()

    host, port = a.dest.rsplit(":", 1)
    dest = (host, int(port))
    axis_map = [int(x) for x in a.map.split(",") if x != ""] or list(range(8))
    invert = {int(x) - 1 for x in a.invert.split(",") if x}
    buttons = {}
    for pair in filter(None, a.buttons.split(",")):
        b, ch = pair.split(":")
        buttons[int(b)] = int(ch) - 1

    axes, btns = {}, {}
    fd = None
    if not a.center:
        try:
            fd = os.open(a.dev, os.O_RDONLY | os.O_NONBLOCK)
        except OSError as e:
            sys.exit("cannot open %s: %s (radio in USB Joystick mode? or use --center)" % (a.dev, e))

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    period = 1.0 / a.rate
    seq, next_t, last_print = 0, time.monotonic(), 0.0
    print("fc_rc: %s -> %s:%d at %.0f Hz" % ("centered" if a.center else a.dev, dest[0], dest[1], a.rate))
    while True:
        if fd is not None:
            r, _, _ = select.select([fd], [], [], max(0.0, next_t - time.monotonic()))
            if r:
                try:
                    data = os.read(fd, JS_EVENT.size * 64)
                except BlockingIOError:
                    data = b""
                except OSError as e:
                    sys.exit("joystick lost: %s" % e)
                for i in range(0, len(data) - JS_EVENT.size + 1, JS_EVENT.size):
                    _, value, etype, num = JS_EVENT.unpack_from(data, i)
                    if etype & JS_AXIS:
                        axes[num] = value
                    elif etype & JS_BUTTON:
                        btns[num] = value
        else:
            time.sleep(max(0.0, next_t - time.monotonic()))
        now = time.monotonic()
        if now < next_t:
            continue
        next_t += period
        if next_t < now:
            next_t = now + period

        ch = [1500] * 16
        ch[2] = 988
        for c, ax in enumerate(axis_map[:16]):
            if ax in axes:
                v = -axes[ax] if c in invert else axes[ax]
                ch[c] = axis_to_us(v)
        for b, c in buttons.items():
            if 0 <= c < 16:
                ch[c] = 2000 if btns.get(b) else 1000
        sock.sendto(rc_packet(ch, seq), dest)
        seq += 1

        if a.show and now - last_print > 0.2:
            last_print = now
            print("axes " + " ".join("%d:%6d" % kv for kv in sorted(axes.items())) +
                  "  buttons " + "".join(str(btns[k]) for k in sorted(btns)) +
                  "  -> ch " + ",".join(str(x) for x in ch[:8]), flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
