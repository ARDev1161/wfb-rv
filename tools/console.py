#!/usr/bin/env python3
"""Run shell commands on the Luckfox over the UART2 debug console.

    tools/console.py 'uname -a' 'free'          # each arg is one command
    tools/console.py -t 30 '/etc/init.d/S95wfb restart'

Logs in with the SDK's default test credentials (overlay-luckfox-buildroot-shadow)
if a login prompt shows up. Override with LUCKFOX_USER / LUCKFOX_PASS.
"""
import argparse
import os
import re
import sys
import time
import uuid

import serial

PROMPT_RE = re.compile(rb"[#$] $")


def read_until(ser, patterns, timeout):
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        chunk = ser.read(4096)
        if chunk:
            buf += chunk
            for p in patterns:
                if re.search(p, buf):
                    return buf, p
    return buf, None


def shell_alive(ser):
    _, rc = run(ser, "true", 3)
    return rc == 0


def ensure_shell(ser, user, password):
    # rkipc and the kernel print to this console too, so prompts are not at the end
    # of the buffer; look for them anywhere and confirm the shell with a marker command.
    for _ in range(3):
        if shell_alive(ser):
            break
        ser.reset_input_buffer()
        ser.write(b"\r")
        buf, hit = read_until(ser, [rb"login:", rb"[Pp]assword:"], 4)
        if hit == rb"login:":
            ser.write(user.encode() + b"\r")
            buf, hit = read_until(ser, [rb"[Pp]assword:"], 4)
        if hit == rb"[Pp]assword:":
            ser.write(password.encode() + b"\r")
            time.sleep(3)
    else:
        sys.exit("no shell on the console")
    # keep kernel messages off the console while we work
    run(ser, "dmesg -n 1 2>/dev/null; stty -echo 2>/dev/null; true", 5)


def run(ser, cmd, timeout):
    tag = uuid.uuid4().hex[:8]
    ser.reset_input_buffer()
    ser.write(f"{cmd}; echo __END_{tag}_$?\r".encode())
    buf, hit = read_until(ser, [rf"__END_{tag}_(\d+)".encode()], timeout)
    text = buf.decode(errors="replace").replace("\r", "")
    m = re.search(rf"__END_{tag}_(\d+)", text)
    out = text[: m.start()] if m else text
    # drop the echoed command line if echo was still on
    lines = [l for l in out.split("\n") if f"__END_{tag}_" not in l]
    rc = int(m.group(1)) if m else None
    return "\n".join(lines).strip("\n"), rc


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-p", "--port", default="/dev/ttyUSB0")
    ap.add_argument("-b", "--baud", type=int, default=115200)
    ap.add_argument("-t", "--timeout", type=float, default=15)
    ap.add_argument("cmds", nargs="+")
    a = ap.parse_args()
    with serial.Serial(a.port, a.baud, timeout=0.1) as ser:
        ensure_shell(ser, os.environ.get("LUCKFOX_USER", "root"),
                     os.environ.get("LUCKFOX_PASS", "luckfox"))
        worst = 0
        for c in a.cmds:
            out, rc = run(ser, c, a.timeout)
            print(f"### {c}  [rc={rc}]")
            if out:
                print(out)
            worst = worst or (rc if rc else (0 if rc == 0 else 124))
        sys.exit(worst)


if __name__ == "__main__":
    main()
