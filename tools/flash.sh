#!/usr/bin/env bash
# Flash the Luckfox (SPI NAND) partition by partition.
#
#   sudo tools/flash.sh [image_dir]   # default: <SDK>/output/image
#
# Board must be in MaskROM (hold BOOT, plug USB-C). Same steps as the SDK's
# rkdownload.sh, plus sizes for the UBI partitions. Needed because
# `upgrade_tool uf update.img` (v2.17) segfaults on this host while parsing the
# image, before it touches USB; `db`/`wl`/`rd` work.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK="${LUCKFOX_SDK:-$REPO/../luckfox-pico}"   # default: SDK next to this repo
IMG="${1:-$SDK/output/image}"
UT="$SDK/tools/linux/Linux_Upgrade_Tool/upgrade_tool"

DRY="${DRY:-0}"   # DRY=1: print the upgrade_tool commands only
# userdata holds the link key (/userdata/wfb/drone.key) and local config: kept by default.
# FLASH_USERDATA=1 for a blank board (then push the key again: tools/push-key.sh).
FLASH_USERDATA="${FLASH_USERDATA:-0}"
[ "$DRY" = 1 ] || [ "$(id -u)" = 0 ] || { echo "run as root (USB device is root-only)" >&2; exit 1; }
[ -f "$IMG/env.img" ] && [ -f "$IMG/download.bin" ] || { echo "no images in $IMG" >&2; exit 1; }

# partition table from env.img, e.g. 256K(env),256K@256K(idblock),...,85M(rootfs)
PARTS=$(strings "$IMG/env.img" | grep -m1 -o 'mtdparts=spi-nand0:[^ ]*' | cut -d: -f2)
[ -n "$PARTS" ] || { echo "no mtdparts in env.img" >&2; exit 1; }
echo "partitions: $PARTS"

to_bytes() { # 256K / 4M / 0x...
	local v=$1
	case "$v" in
	*K|*k) echo $(( ${v%?} * 1024 )) ;;
	*M|*m) echo $(( ${v%?} * 1024 * 1024 )) ;;
	*G|*g) echo $(( ${v%?} * 1024 * 1024 * 1024 )) ;;
	*)     echo $(( v )) ;;
	esac
}

run() {
	echo "+ upgrade_tool $*"
	[ "$DRY" = 1 ] && return 0
	local out rc=0
	out=$("$UT" "$@" 2>&1 | tr '\r' '\n') || rc=$?
	printf '%s\n' "$out" | grep -v -E '^\s*$|\(([0-9]|[1-9][0-9])%\)' || true
	if [ $rc -ne 0 ] || printf '%s' "$out" | grep -qi 'fail'; then
		echo "!!! upgrade_tool $1 failed (rc=$rc); board can be put back into MaskROM and reflashed" >&2
		exit 1
	fi
}

run db "$IMG/download.bin"
[ "$DRY" = 1 ] || sleep 1

off=0
IFS=, read -ra LIST <<<"$PARTS"
for p in "${LIST[@]}"; do
	size=${p%%(*}; name=${p#*(}; name=${name%)}
	if [[ $size == *@* ]]; then off=$(to_bytes "${size#*@}"); size=${size%@*}; fi
	sz=$(to_bytes "$size")
	soff=$(printf '0x%X' $((off / 512))); ssz=$(printf '0x%X' $((sz / 512)))
	f="$IMG/$name.img"
	if [ "$name" = userdata ] && [ "$FLASH_USERDATA" != 1 ]; then
		echo "keep userdata (key, local config); FLASH_USERDATA=1 to overwrite"
	elif [ -f "$f" ]; then
		if head -c 4 "$f" | grep -q 'UBI#'; then
			run wl "$soff" "$ssz" "$f"       # UBI: give the partition size
		else
			run wl "$soff" "$f"
		fi
	else
		echo "skip $name (no $f)"
	fi
	off=$((off + sz))
done

run rd
echo "done; the board reboots. Console: UART2 115200"
