#!/usr/bin/env python3
"""Flight-controller telemetry and OSD from the air unit (fcbridge) over wfb-ng.

    gs/fc_telem.py [--port 5631] [--osd-forward 127.0.0.1:5632] [--raw]

OSD packets go to gs/view_osd.py (default 127.0.0.1:5632); --osd-forward '' turns that off.

Receives what the downlink wfb_rx forwards (gs/wfb-gs.sh): "tm ..." telemetry lines and "OSD" +
MSP DisplayPort packets. Prints a compact status line per second (or every line with --raw) and
can forward the OSD packets unchanged to an OSD renderer. Standard library only.
"""
import argparse
import socket
import time


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=5631)
    ap.add_argument("--osd-forward", default="127.0.0.1:5632",
                    help="host:port to forward OSD packets to (gs/view_osd.py), empty = off")
    ap.add_argument("--raw", action="store_true", help="print every telemetry line")
    a = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("0.0.0.0", a.port))
    sock.settimeout(1.0)
    fwd = None
    if a.osd_forward:
        h, p = a.osd_forward.rsplit(":", 1)
        fwd = (h, int(p))
    last, n_tm, n_osd, t0 = {}, 0, 0, time.monotonic()
    print("fc_telem: listening on udp :%d%s" % (a.port, ", OSD -> %s:%d" % fwd if fwd else ""))
    while True:
        try:
            d = sock.recv(4096)
        except socket.timeout:
            d = b""
        if d.startswith(b"tm "):
            n_tm += 1
            line = d.decode(errors="replace").strip()
            last = dict(kv.split("=", 1) for kv in line.split()[1:] if "=" in kv)
            if a.raw:
                print(line, flush=True)
        elif d.startswith(b"OSD"):
            n_osd += 1
            if fwd:
                sock.sendto(d, fwd)
        now = time.monotonic()
        if not a.raw and now - t0 >= 1.0:
            if last:
                parts = ["src=%s ai=%s" % (last.get("src", "?"), last.get("ai", "?"))]
                if "armed" in last:
                    parts.append("ARMED" if last["armed"] == "1" else "disarmed")
                if "fm" in last:
                    parts.append(last["fm"])
                if "vbat" in last:
                    parts.append("%sV %sA %smAh" % (last["vbat"], last.get("cur", "?"), last.get("mah", "?")))
                if "roll" in last:
                    parts.append("r/p/y %s/%s/%s" % (last["roll"], last["pitch"], last["yaw"]))
                if "alt" in last:
                    parts.append("alt %sm" % last["alt"])
                if "sats" in last:
                    parts.append("gps %s sats" % last["sats"])
                if "rc" in last:
                    parts.append("rc " + last["rc"])
                print("fc: " + "  ".join(parts) + "  (tm %d/s, osd %d/s)" % (n_tm, n_osd), flush=True)
            else:
                print("fc: no telemetry (fcbridge running? FC_LINK set on the board?)", flush=True)
            n_tm = n_osd = 0
            t0 = now


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
