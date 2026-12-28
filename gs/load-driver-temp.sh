#!/usr/bin/env bash
# Temporarily switch the RTL8812AU from the in-kernel rtw88 driver to svpcom 88XXau_wfb,
# WITHOUT installing anything: no DKMS, no files in /lib/modules or /etc, no blacklist.
# A reboot (or `sudo gs/load-driver-temp.sh --revert`) brings back the stock state.
# Only the RTL8812AU is affected; the PC's own Wi-Fi (rtl8821ae, PCIe) is a different driver.
#
#   sudo gs/load-driver-temp.sh            # build/gs-driver/88XXau_wfb.ko (built by gs/build-driver.sh)
#   sudo gs/load-driver-temp.sh --revert
#
# Safest order: run this with the adapter UNPLUGGED, then plug it in (our driver is already
# registered and claims it before udev loads rtw88). If rtw88 is stuck probing a faulty
# adapter (log: "write ... failed: -110", "failed to download firmware"), `modprobe -r` blocks
# in the kernel together with the USB hub worker, and only a reboot clears it.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
KO="$REPO/build/gs-driver/88XXau_wfb.ko"
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }

if [ "${1:-}" = --revert ]; then
	rmmod 88XXau_wfb 2>/dev/null || true
	modprobe rtw88_8812au
	echo "back on rtw88_8812au"
	exit 0
fi

[ -f "$KO" ] || { echo "no $KO (gs/build-driver.sh)" >&2; exit 1; }
want=$(modinfo -F vermagic "$KO" | cut -d' ' -f1)
[ "$want" = "$(uname -r)" ] || { echo "$KO is for $want, running $(uname -r): rebuild" >&2; exit 1; }

[ -d /sys/module/rtw88_8812au ] && modprobe -r rtw88_8812au
# reload so an already-loaded copy probes the adapter freed from rtw88
[ -d /sys/module/88XXau_wfb ] && rmmod 88XXau_wfb
insmod "$KO"
sleep 3
for n in /sys/class/net/*; do
	m=$(readlink "$n/device/driver/module" 2>/dev/null || true)
	case "$m" in *88XXau_wfb) echo "ok: $(basename "$n") on 88XXau_wfb"; exit 0 ;; esac
done
echo "driver loaded but no interface: replug the adapter" >&2
exit 1
