#!/usr/bin/env bash
# WFB-ng ground station without the python stack: monitor mode + wfb_rx for video,
# plus (GS_ABR_ENABLE=1) link-quality reports back to the air unit for the adaptive link.
#
#   sudo gs/wfb-gs.sh [wlanX]     # interface auto-detected (88XXau / 8812au driver) if omitted
#   then in another terminal: gs/view.sh
#
# Settings: gs/gs.conf (must match the board's wfb.conf).
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$REPO/gs/gs.conf"
BIN="${WFB_BIN:-$REPO/build/gs}"

[ "$(id -u)" = 0 ] || { echo "run as root (monitor mode + raw sockets)" >&2; exit 1; }
[ -x "$BIN/wfb_rx" ] || { echo "no $BIN/wfb_rx, run gs/build.sh" >&2; exit 1; }
[ -f "$GS_KEY" ] || { echo "no key $GS_KEY" >&2; exit 1; }

find_wlan() {
	for n in /sys/class/net/*; do
		m=$(readlink "$n/device/driver/module" 2>/dev/null || true)
		case "$m" in *88XXau*|*8812au*) basename "$n"; return 0 ;; esac
	done
	return 1
}

WLAN="${1:-$(find_wlan || true)}"
[ -n "$WLAN" ] || { echo "no RTL8812AU interface with the svpcom driver (gs/install-driver.sh?)" >&2; exit 1; }

case "$GS_BANDWIDTH" in 40) HT=HT40+ ;; *) HT=HT20 ;; esac

# keep NetworkManager / wpa_supplicant off this card
# (unmanaging is asynchronous: NM resets the MAC and can flip the card back to managed
# right after we set monitor, so wait for it and verify the link type afterwards)
if command -v nmcli >/dev/null; then
	nmcli device set "$WLAN" managed no 2>/dev/null || true
	sleep 2
fi

for try in 1 2 3; do
	ip link set "$WLAN" down
	iw dev "$WLAN" set monitor otherbss
	ip link set "$WLAN" up
	iw dev "$WLAN" set channel "$GS_CHANNEL" "$HT"
	iw dev "$WLAN" set txpower fixed "-$((GS_TXPOWER_IDX * 100))" || true
	sleep 1
	[ "$(cat "/sys/class/net/$WLAN/type")" = 803 ] && break   # 803 = radiotap (monitor)
	echo "$WLAN: not in monitor mode yet, retrying" >&2
done
[ "$(cat "/sys/class/net/$WLAN/type")" = 803 ] || { echo "$WLAN: failed to enter monitor mode" >&2; exit 1; }
echo "$WLAN: monitor, channel $GS_CHANNEL $HT"

echo "video: stream $GS_VIDEO_STREAM -> udp $GS_VIDEO_HOST:$GS_VIDEO_PORT (Ctrl-C to stop)"
if [ "${GS_ABR_ENABLE:-0}" != 1 ]; then
	exec "$BIN/wfb_rx" -p "$GS_VIDEO_STREAM" -c "$GS_VIDEO_HOST" -u "$GS_VIDEO_PORT" \
		-K "$GS_KEY" -i "$((GS_LINK_ID))" -l 1000 "$WLAN"
fi

# Adaptive link: return-stream wfb_tx (reports -> air), wfb_rx stats -> abr_feedback.py.
# FEC 1/n: every report goes out n times; a lost report is fine (the air waits 1 s before failsafe).
trap 'kill $(jobs -p) 2>/dev/null' EXIT
trap 'exit 130' INT TERM
TXLOG=/tmp/wfb-gs-abr-tx.log
"$BIN/wfb_tx" -p "$((GS_ABR_STREAM))" -u "$GS_ABR_PORT" -K "$GS_KEY" \
	-B "$GS_BANDWIDTH" -G long -S 1 -L 1 -M "$GS_ABR_MCS" -k 1 -n "${GS_ABR_FEC_N:-2}" \
	-F "${GS_ABR_FEC_DELAY_US:-0}" -i "$((GS_LINK_ID))" -l 1000 "$WLAN" >"$TXLOG" 2>&1 &
echo "abr: reports -> stream $GS_ABR_STREAM every $GS_ABR_INTERVAL_MS ms (wfb_tx log $TXLOG)"

# IP tunnel: wfb_tun <-> wfb_tx (gs->drone) / wfb_rx (drone->gs); ssh root@10.5.0.2
if [ "${GS_TUN_ENABLE:-0}" = 1 ]; then
	TUNLOG=/tmp/wfb-gs-tun.log
	: >"$TUNLOG"
	"$BIN/wfb_tx" -p "$((GS_TUN_STREAM_TX))" -u 5801 -K "$GS_KEY" \
		-B "$GS_BANDWIDTH" -G long -S 1 -L 1 -M "$GS_TUN_MCS" -k 1 -n "${GS_TUN_FEC_N:-2}" \
		-F "${GS_TUN_FEC_DELAY_US:-0}" -i "$((GS_LINK_ID))" -l 1000 "$WLAN" >>"$TUNLOG" 2>&1 &
	"$BIN/wfb_rx" -p "$((GS_TUN_STREAM_RX))" -c 127.0.0.1 -u 5800 -K "$GS_KEY" \
		-i "$((GS_LINK_ID))" -l 1000 "$WLAN" >/dev/null 2>>"$TUNLOG" &
	"$BIN/wfb_tun" -t "$GS_TUN_IF" -a "$GS_TUN_ADDR" -c 127.0.0.1 -u 5801 -l 5800 -T 5 >>"$TUNLOG" 2>&1 &
	echo "tunnel: $GS_TUN_IF $GS_TUN_ADDR -> ssh root@${GS_TUN_ADDR%.*}.2 (log $TUNLOG)"
fi

# flight controller link: pilot RC up (gs/fc_rc.py -> udp GS_FC_RC_PORT), telemetry/OSD down
if [ "${GS_FC_ENABLE:-0}" = 1 ]; then
	FCLOG=/tmp/wfb-gs-fc.log
	: >"$FCLOG"
	"$BIN/wfb_tx" -p "$((GS_FC_STREAM_UP))" -u "$GS_FC_RC_PORT" -K "$GS_KEY" \
		-B "$GS_BANDWIDTH" -G long -S 1 -L 1 -M "$GS_FC_MCS" -k 1 -n "${GS_FC_FEC_N:-2}" \
		-F "${GS_FC_FEC_DELAY_US:-0}" -i "$((GS_LINK_ID))" -l 1000 "$WLAN" >>"$FCLOG" 2>&1 &
	"$BIN/wfb_rx" -p "$((GS_FC_STREAM_DOWN))" -c 127.0.0.1 -u "$GS_FC_TM_PORT" -K "$GS_KEY" \
		-i "$((GS_LINK_ID))" -l 1000 "$WLAN" >/dev/null 2>>"$FCLOG" &
	echo "fc link: RC udp :$GS_FC_RC_PORT -> $GS_FC_STREAM_UP, $GS_FC_STREAM_DOWN -> udp :$GS_FC_TM_PORT (gs/fc_rc.py, gs/fc_telem.py)"
fi
"$BIN/wfb_rx" -p "$GS_VIDEO_STREAM" -c "$GS_VIDEO_HOST" -u "$GS_VIDEO_PORT" \
	-K "$GS_KEY" -i "$((GS_LINK_ID))" -l "$GS_ABR_INTERVAL_MS" "$WLAN" |
	python3 -u "$REPO/gs/abr_feedback.py" --port "$GS_ABR_PORT"
