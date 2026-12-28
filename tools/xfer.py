#!/usr/bin/env python3
"""Copy files to/from the Luckfox over the UART2 console (base64, ~8-10 KB/s).

    tools/xfer.py push build/air/bin/wfb_video /tmp/wfb_video [--mode 755]
    tools/xfer.py pull /tmp/test.h265 build/test.h265
"""
import argparse
import base64
import hashlib
import os
import sys
import time

import serial

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from console import ensure_shell, run  # noqa: E402

CHUNK = 768  # bytes per echo line (-> 1024 base64 chars)


def remote_md5(ser, path):
    out, rc = run(ser, f"md5sum {path} 2>/dev/null | cut -d' ' -f1", 60)
    return out.strip().split("\n")[-1] if rc == 0 else None


def push(ser, src, dst, mode):
    data = open(src, "rb").read()
    tmp = dst + ".b64"
    run(ser, f"rm -f {tmp} {dst}", 5)
    t0 = time.time()
    for i in range(0, len(data), CHUNK):
        b = base64.b64encode(data[i:i + CHUNK]).decode()
        _, rc = run(ser, f"echo {b} >> {tmp}", 10)
        if rc != 0:
            sys.exit(f"write failed at {i}")
        if (i // CHUNK) % 20 == 0:
            print(f"\r{i * 100 // max(1, len(data))}%", end="", flush=True)
    _, rc = run(ser, f"base64 -d {tmp} > {dst} && rm -f {tmp} && chmod {mode} {dst}", 30)
    want = hashlib.md5(data).hexdigest()
    got = remote_md5(ser, dst)
    print(f"\rpushed {len(data)} B in {time.time() - t0:.0f}s, md5 {'OK' if got == want else 'MISMATCH ' + str(got)}")
    if got != want:
        sys.exit(1)


PULL_BLK = 4096


def pull(ser, src, dst):
    # The UART has no flow control and other processes print to the console, so read the
    # file in blocks, each with its own md5, and retry a block until it matches.
    out, rc = run(ser, f"wc -c < {src}", 10)
    if rc != 0:
        sys.exit(f"cannot read {src}: {out}")
    size = int(out.strip().split("\n")[-1])
    data = bytearray()
    t0 = time.time()
    nblk = (size + PULL_BLK - 1) // PULL_BLK
    for i in range(nblk):
        for attempt in range(5):
            out, rc = run(ser, f"dd if={src} bs={PULL_BLK} skip={i} count=1 2>/dev/null | "
                               f"tee /tmp/.xb | md5sum | cut -c1-32; base64 /tmp/.xb", 30)
            lines = [l.strip() for l in out.split("\n") if l.strip()]
            md5 = next((l for l in lines if len(l) == 32 and all(c in "0123456789abcdef" for c in l)), None)
            b64 = "".join(l for l in lines if l != md5 and all(c.isalnum() or c in "+/=" for c in l))
            try:
                blk = base64.b64decode(b64, validate=True)
            except Exception:
                continue
            if md5 and hashlib.md5(blk).hexdigest() == md5:
                data += blk
                break
        else:
            sys.exit(f"block {i} failed 5 times")
        if i % 8 == 0:
            print(f"\r{i * 100 // max(1, nblk)}%", end="", flush=True)
    run(ser, "rm -f /tmp/.xb", 5)
    open(dst, "wb").write(data)
    want = remote_md5(ser, src)
    got = hashlib.md5(data).hexdigest()
    print(f"\rpulled {len(data)} B in {time.time() - t0:.0f}s, md5 {'OK' if got == want else 'MISMATCH'}")
    if got != want:
        sys.exit(1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-p", "--port", default="/dev/ttyUSB0")
    ap.add_argument("op", choices=["push", "pull"])
    ap.add_argument("src")
    ap.add_argument("dst")
    ap.add_argument("--mode", default="755")
    a = ap.parse_args()
    with serial.Serial(a.port, 115200, timeout=0.1) as ser:
        ensure_shell(ser, os.environ.get("LUCKFOX_USER", "root"), os.environ.get("LUCKFOX_PASS", "luckfox"))
        if a.op == "push":
            push(ser, a.src, a.dst, a.mode)
        else:
            pull(ser, a.src, a.dst)


if __name__ == "__main__":
    main()
