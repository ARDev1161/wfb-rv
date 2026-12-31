#!/usr/bin/env bash
# Build air-unit components for the Luckfox (run inside the build container):
#
#   docker/build.sh run air/build.sh
#
# Produces build/air/:
#   lib/modules/8812au.ko         RTL8812AU driver (svpcom fork, monitor/injection)
#   bin/wfb_tx wfb_rx wfb_tun wfb_tx_cmd
#
# Needs a built SDK (kernel objs + buildroot staging with libpcap/libsodium/libevent).
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK="${SDK:-/home/luckfox-pico}"
KOBJ="$SDK/sysdrv/source/objs_kernel"
BR="$SDK/sysdrv/source/buildroot/buildroot-2023.02.6/output"
CROSS="$BR/host/bin/arm-rockchip830-linux-uclibcgnueabihf-"   # buildroot wrapper: adds --sysroot
KCROSS="$SDK/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin/arm-rockchip830-linux-uclibcgnueabihf-"
OUT="$REPO/build/air"
JOBS="$(nproc)"

[ -f "$KOBJ/Module.symvers" ] || { echo "kernel not built: $KOBJ" >&2; exit 1; }
[ -x "${CROSS}gcc" ] || { echo "buildroot toolchain wrapper missing: ${CROSS}gcc" >&2; exit 1; }

rm -rf "$OUT"
mkdir -p "$OUT/lib/modules" "$OUT/bin"

echo "=== 88XXau.ko"
DRV="$REPO/third_party/rtl8812au"
make -C "$DRV" clean >/dev/null 2>&1 || true
make -C "$DRV" -j"$JOBS" \
	ARCH=arm CROSS_COMPILE="$KCROSS" KSRC="$KOBJ" \
	CONFIG_PLATFORM_I386_PC=n CONFIG_PLATFORM_ARM_RPI=y \
	CONFIG_RTL8812A=y CONFIG_RTL8821A=n CONFIG_RTL8814A=n
# module is named 8812au.ko when only RTL8812A is enabled (88XXau.ko otherwise)
"${KCROSS}strip" --strip-unneeded -o "$OUT/lib/modules/8812au.ko" "$DRV/8812au.ko"

echo "=== wfb-ng"
WFB="$REPO/third_party/wfb-ng"
WFB_COMMIT="$(git -C "$WFB" rev-parse HEAD 2>/dev/null || echo release)"
WFB_EPOCH="$(git -C "$WFB" show -s --format=%ct HEAD 2>/dev/null || date +%s)"
make -C "$WFB" clean >/dev/null
make -C "$WFB" -j"$JOBS" wfb_tx wfb_rx wfb_tun wfb_tx_cmd \
	CC="${CROSS}gcc" CXX="${CROSS}g++" \
	CFLAGS="-mcpu=cortex-a7 -mfpu=neon-vfpv4" \
	RELEASE=wfb-ng-26.11 VERSION=26.11 COMMIT="$WFB_COMMIT" SOURCE_DATE_EPOCH="$WFB_EPOCH"
for b in wfb_tx wfb_rx wfb_tun wfb_tx_cmd; do
	"${CROSS}strip" -o "$OUT/bin/$b" "$WFB/$b"
done
make -C "$WFB" clean >/dev/null

echo "=== wfb_video"
M="$SDK/media/out"
RKAIQ_INC=""
for d in "" uAPI2 common xcore algos iq_parser iq_parser_v2 smartIr; do RKAIQ_INC+=" -I$M/include/rkaiq/$d"; done
"${KCROSS}gcc" -O2 -Wall -Wno-unused-function -DRV1106_RV1103 -DUAPI2 -DRKAIQ \
	-I"$M/include" $RKAIQ_INC \
	-I"$WFB/src" \
	-o "$OUT/bin/wfb_video" "$REPO/air/video/wfb_video.c" "$REPO/air/video/abr.c" "$REPO/air/video/abr_io.c" \
	-L"$M/lib" -Wl,-rpath-link,"$M/lib" \
	-lrockit -lrkaiq -lrockchip_mpp -lrga -lpthread -lm -lstdc++ -Wl,--as-needed
"${KCROSS}strip" "$OUT/bin/wfb_video"

echo "=== fcbridge"
"${KCROSS}gcc" -O2 -Wall -Wextra -o "$OUT/bin/fcbridge" \
	"$REPO"/air/fcbridge/{fcbridge,crsf,msp,mux,uart}.c -lm
"${KCROSS}strip" "$OUT/bin/fcbridge"

echo "=== robotlink"
"${KCROSS}gcc" -O2 -Wall -Wextra -o "$OUT/bin/robotlink" \
	"$REPO"/air/robot/robotlink.c "$REPO"/air/fcbridge/uart.c
"${KCROSS}strip" "$OUT/bin/robotlink"

echo "=== result"
ls -la "$OUT/lib/modules" "$OUT/bin"
file "$OUT/bin/wfb_tx" "$OUT/lib/modules/8812au.ko"
