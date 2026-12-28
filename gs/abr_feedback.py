#!/usr/bin/env python3
"""Ground side of the adaptive link: wfb_rx stats -> link reports -> air unit.

    wfb_rx ... -l 200 wlanX | gs/abr_feedback.py --port 5612

Reads wfb_rx IPC lines from stdin (RX_ANT per antenna, then PKT per stats interval), sends one
text report per interval as UDP to 127.0.0.1:<port>, where the return-stream wfb_tx picks it up:

    fb seq=N ms=200 pkts=.. frags=.. flost=.. lost=.. fec=.. snr=.. snrmin=.. rssi=..

(parsed by air/video/abr.c; snr=-1: no per-antenna stats in that interval, the air keeps its
estimate). Prints a one-line summary per second instead of the raw stats.
Standard library only.
"""
import argparse
import socket
import sys
import time


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, required=True, help="UDP port of the return-stream wfb_tx")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--quiet", action="store_true", help="no per-second summary")
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    seq = 0
    last_ts = None
    ants = {}           # antenna id -> (count, rssi_avg, snr_min, snr_avg)
    acc = dict(pkts=0, frags=0, flost=0, lost=0, fec=0, n=0, snr=0, rssi=0)
    last_print = time.monotonic()

    for line in sys.stdin:
        f = line.rstrip("\n").split("\t")
        if len(f) < 3:
            continue
        kind = f[1]
        if kind == "RX_ANT" and len(f) >= 5:
            # ts RX_ANT freq:mcs:bw ant_id count:rssi_min:rssi_avg:rssi_max:snr_min:snr_avg:snr_max
            try:
                c, _rmin, ravg, _rmax, smin, savg, _smax = (int(x) for x in f[4].split(":"))
            except ValueError:
                continue
            ants[f[3]] = (c, ravg, smin, savg)
        elif kind == "PKT":
            try:
                v = [int(x) for x in f[2].split(":")]
            except ValueError:
                continue
            if len(v) < 13:
                continue
            # all, all_bytes, dec_err, session, data, uniq, fec_rec, lost, bad, out, out_bytes, frags, frags_lost
            ts = int(f[0])
            ms = ts - last_ts if last_ts is not None else 0
            last_ts = ts
            pkts, fec, lost, frags, flost = v[0], v[6], v[7], v[11], v[12]
            if ants:
                best = max(ants.values(), key=lambda a: a[3])     # best antenna by avg SNR
                _, rssi, snrmin, snr = best
            else:   # no per-antenna line this interval: SNR unknown, not zero
                rssi, snrmin, snr = -100, -1, -1
            ants = {}
            seq += 1
            msg = (f"fb seq={seq} ms={ms} pkts={pkts} frags={frags} flost={flost} lost={lost} "
                   f"fec={fec} snr={snr} snrmin={snrmin} rssi={rssi}")
            try:
                sock.sendto(msg.encode(), (args.host, args.port))
            except OSError as e:
                print(f"abr: send failed: {e}", file=sys.stderr)

            acc["pkts"] += pkts
            acc["frags"] += frags
            acc["flost"] += flost
            acc["lost"] += lost
            acc["fec"] += fec
            acc["n"] += 1
            if snr >= 0:
                acc["snr"], acc["rssi"] = snr, rssi
            now = time.monotonic()
            if not args.quiet and now - last_print >= 1.0:
                dt = now - last_print
                loss = 100.0 * acc["flost"] / acc["frags"] if acc["frags"] else 0.0
                print(f"rx: {acc['pkts'] / dt:5.0f} pkt/s  loss {loss:4.1f}%  fec {acc['fec']:3d}  "
                      f"lost {acc['lost']:3d}  snr {acc['snr']:3d} dB  rssi {acc['rssi']:4d} dBm  "
                      f"(fb {acc['n']} sent)", flush=True)
                acc = dict(pkts=0, frags=0, flost=0, lost=0, fec=0, n=0, snr=acc["snr"], rssi=acc["rssi"])
                last_print = now
        elif kind == "SESSION":
            print(f"session: {f[2]}", flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
