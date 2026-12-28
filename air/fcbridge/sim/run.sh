#!/bin/sh
# Build fcbridge for the host and run the integration test against the fake FC.
set -e
cd "$(dirname "$0")/.."
out="${TMPDIR:-/tmp}/fcbridge.$$"
cc -std=gnu11 -O2 -Wall -Wextra -o "$out" fcbridge.c crsf.c msp.c mux.c uart.c -lm
python3 -I sim/test_sim.py "$out"; rc=$?
rm -f "$out"
exit $rc
