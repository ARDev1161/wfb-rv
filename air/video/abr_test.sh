#!/bin/sh
# Build and run the ABR decision-logic unit test on the host.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/abr_test.$$"
cc -std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -o "$out" abr_test.c abr.c
"$out"; rc=$?
rm -f "$out"
exit $rc
