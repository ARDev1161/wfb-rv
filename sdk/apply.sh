#!/usr/bin/env bash
# Install the WFB-ng air-unit configuration into a luckfox-pico SDK checkout
# and select it as the active board (same as ./build.sh lunch would do).
#
#   ./apply.sh [path/to/luckfox-pico]
#
# Safe to re-run: files are overwritten, the base buildroot defconfig is
# re-read every time so SDK updates propagate.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SDK="${1:-${LUCKFOX_SDK:-$(dirname "$HERE")/../luckfox-pico}}"   # default: SDK next to this repo
[ -d "$SDK" ] || { echo "no luckfox-pico SDK at $SDK (arg 1 or LUCKFOX_SDK)" >&2; exit 1; }
SDK="$(cd "$SDK" && pwd)"

KERNEL="$SDK/sysdrv/source/kernel"
BR_DIR="$SDK/sysdrv/source/buildroot/buildroot-2023.02.6"
BR_BASE="$SDK/sysdrv/tools/board/buildroot/luckfox_pico_defconfig"
BOARD=BoardConfig-SPI_NAND-Buildroot-RV1103_Luckfox_Pico_Mini_WFB-IPC.mk

[ -x "$SDK/build.sh" ] || { echo "not a luckfox-pico SDK: $SDK" >&2; exit 1; }

install -m 0644 -v "$HERE/kernel/arch/arm/boot/dts/rv1103g-luckfox-pico-mini-wfb.dts" \
	"$KERNEL/arch/arm/boot/dts/"
install -m 0644 -v "$HERE/kernel/arch/arm/configs/rv1103-wfb.config" \
	"$KERNEL/arch/arm/configs/"
install -m 0755 -v "$HERE/project/cfg/BoardConfig_IPC/$BOARD" \
	"$SDK/project/cfg/BoardConfig_IPC/"

# buildroot defconfig = Luckfox base + our additions.
# Keep a copy next to the base (sysdrv re-copies configs from there when
# buildroot is re-extracted) and in the extracted tree (used by the build).
gen_br() { cat "$BR_BASE" "$HERE/buildroot/wfb.fragment" > "$1/luckfox_pico_wfb_defconfig"; echo "generated $1/luckfox_pico_wfb_defconfig"; }
gen_br "$SDK/sysdrv/tools/board/buildroot"
if [ -d "$BR_DIR/configs" ]; then
	gen_br "$BR_DIR/configs"
else
	echo "note: $BR_DIR not extracted yet; copy luckfox_pico_wfb_defconfig into its configs/ after the first build" >&2
fi

# rootfs overlay: scripts/config from sdk/overlay, binaries from build/air.
# No key in the image: drone.key lives only in /userdata/wfb (tools/push-key.sh), so a copy of
# the firmware image does not decrypt the link.
REPO="$(dirname "$HERE")"
OVL="$SDK/project/cfg/BoardConfig_IPC/overlay/overlay-wfb"
rm -rf "$OVL"
cp -a "$HERE/overlay/overlay-wfb" "$OVL"
if [ -d "$REPO/build/air" ]; then
	install -d "$OVL/usr/bin" "$OVL/usr/lib/wfb"
	install -m 0755 "$REPO"/build/air/bin/* "$OVL/usr/bin/"
	install -m 0644 "$REPO/build/air/lib/modules/8812au.ko" "$OVL/usr/lib/wfb/"
	echo "overlay-wfb: + build/air (wfb_*, 8812au.ko)"
else
	echo "warning: build/air missing, run: docker/build.sh run air/build.sh" >&2
fi
rm -f "$OVL/etc/wfb/drone.key"

ln -rfs "$SDK/project/cfg/BoardConfig_IPC/$BOARD" "$SDK/.BoardConfig.mk"
echo "active board: $(readlink -f "$SDK/.BoardConfig.mk")"
