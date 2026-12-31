#!/bin/sh
# Build robotlink for the host and run the integration test against the fake base.
set -e
cd "$(dirname "$0")/.."
out="${TMPDIR:-/tmp}/robotlink.$$"
cc -std=gnu11 -O2 -Wall -Wextra -o "$out" robotlink.c ../fcbridge/uart.c
python3 -I sim/test_robot.py "$out"; rc=$?
rm -f "$out"
exit $rc
