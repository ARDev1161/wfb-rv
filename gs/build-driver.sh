#!/usr/bin/env bash
# Build the svpcom RTL8812AU driver for the running kernel as a normal user (no root,
# nothing installed). Output: build/gs-driver/88XXau_wfb.ko, used by gs/load-driver-temp.sh.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="$REPO/third_party/rtl8812au"
OUT="$REPO/build/gs-driver"
WORK="$OUT/src"

[ -d "$SRC" ] || { echo "no $SRC (air/fetch.sh)" >&2; exit 1; }
rm -rf "$WORK"; mkdir -p "$WORK"
rsync -a --exclude .git --exclude '*.ko' --exclude '*.o' "$SRC/" "$WORK/"
make -C "$WORK" -j"$(nproc)" KSRC="/lib/modules/$(uname -r)/build"
cp "$WORK/88XXau_wfb.ko" "$OUT/"
strip --strip-debug "$OUT/88XXau_wfb.ko"
rm -rf "$WORK"
echo "built $OUT/88XXau_wfb.ko for $(uname -r)"
