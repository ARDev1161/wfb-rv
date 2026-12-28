#!/usr/bin/env bash
# Build wfb-ng (same version as the board) natively into build/gs/.
# Needs: gcc/g++, libsodium, libpcap, libevent (+ headers).
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
W="$REPO/third_party/wfb-ng"
SRC="$REPO/build/gs-src"
OUT="$REPO/build/gs"

case "$(uname -m)" in
x86_64)          CF="-mssse3" ;;
aarch64|armv7l)  CF="" ;;          # zfex picks NEON from the compiler defaults
*)               CF="" ;;
esac

rm -rf "$SRC"; mkdir -p "$OUT"
rsync -a --exclude .git "$W/" "$SRC/"
make -C "$SRC" -j"$(nproc)" wfb_rx wfb_tx wfb_tun wfb_tx_cmd wfb_keygen \
	CFLAGS="$CF" RELEASE=wfb-ng-26.11 VERSION=26.11 \
	COMMIT="$(git -C "$W" rev-parse HEAD)" SOURCE_DATE_EPOCH="$(git -C "$W" show -s --format=%ct HEAD)"
cp "$SRC"/{wfb_rx,wfb_tx,wfb_tun,wfb_tx_cmd,wfb_keygen} "$OUT/"
"$OUT/wfb_rx" 2>&1 | grep -i 'version' || true
