#!/bin/sh
# Build and run the flight-controller link unit tests on the host.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/fcbridge_test.$$"
cc -std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -o "$out" fcbridge_test.c crsf.c msp.c mux.c -lm
"$out"; rc=$?
rm -f "$out"
exit $rc
