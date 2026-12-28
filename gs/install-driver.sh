#!/usr/bin/env bash
# Install the svpcom RTL8812AU driver (wfb-ng fork) via DKMS so it survives kernel updates,
# and keep the in-kernel rtw88_8812au away from the card.
#
#   sudo gs/install-driver.sh
#
# Module: 88XXau_wfb. Revert: sudo dkms remove realtek-rtl88xxau/<ver> --all;
#         rm /etc/modprobe.d/wfb-rtl8812au.conf
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="$REPO/third_party/rtl8812au"
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
[ -f "$SRC/dkms.conf" ] || { echo "no $SRC (air/fetch.sh)" >&2; exit 1; }

NAME=$(sed -n 's/^PACKAGE_NAME="\(.*\)"/\1/p' "$SRC/dkms.conf")
VER=$(sed -n 's/^PACKAGE_VERSION="\(.*\)"/\1/p' "$SRC/dkms.conf")
DST="/usr/src/$NAME-$VER"

if dkms status -m "$NAME" -v "$VER" | grep -q .; then
	dkms remove -m "$NAME" -v "$VER" --all || true
fi
rm -rf "$DST"
rsync -a --exclude .git "$SRC/" "$DST/"
dkms add -m "$NAME" -v "$VER"
dkms build -m "$NAME" -v "$VER"
dkms install -m "$NAME" -v "$VER"

cat >/etc/modprobe.d/wfb-rtl8812au.conf <<'EOF'
# WFB-ng: use the svpcom 88XXau_wfb driver for RTL8812AU, not the in-kernel rtw88
blacklist rtw88_8812au
EOF

if lsmod | grep -q '^rtw88_8812au'; then
	modprobe -r rtw88_8812au || echo "unplug/replug the adapter or reboot to switch drivers"
fi
modprobe 88XXau_wfb
echo "installed $NAME/$VER; replug the adapter if it is not bound: lsusb -t"
