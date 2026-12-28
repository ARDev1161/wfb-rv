#!/usr/bin/env bash
# End-to-end WFB-ng self-test on two virtual radios (mac80211_hwsim), no hardware needed:
# wfb_tx (drone.key, air settings) on radio A  ->  wfb_rx (gs.key) on radio B.
#
#   sudo gs/selftest-hwsim.sh
#
# Checks keys, link_id, stream id and FEC/session handling. Removes hwsim afterwards.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$REPO/gs/gs.conf"
B="$REPO/build/gs"
LID=$((GS_LINK_ID))
N=400
TMP=$(mktemp -d)

[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
if lsmod | grep -q '^mac80211_hwsim'; then
	echo "mac80211_hwsim already loaded, not touching it" >&2; exit 1
fi

cleanup() {
	kill "${PIDS[@]}" 2>/dev/null || true
	wait 2>/dev/null || true
	modprobe -r mac80211_hwsim 2>/dev/null || true
	rm -rf "$TMP"
}
PIDS=()
trap cleanup EXIT

BEFORE=$(ls /sys/class/net)
modprobe mac80211_hwsim radios=2
sleep 1
# new wireless interfaces that appeared with the module (hwsim0 is a non-wireless tap, skip it)
mapfile -t IFS_HW < <(comm -13 <(echo "$BEFORE" | sort) <(ls /sys/class/net | sort) |
	while read -r n; do [ -d "/sys/class/net/$n/phy80211" ] && echo "$n"; done)
[ "${#IFS_HW[@]}" -ge 2 ] || { echo "hwsim interfaces not found" >&2; exit 1; }
A=${IFS_HW[0]}; R=${IFS_HW[1]}
echo "tx: $A  rx: $R"

for w in "$A" "$R"; do
	command -v nmcli >/dev/null && nmcli device set "$w" managed no 2>/dev/null || true
	ip link set "$w" down
	iw dev "$w" set monitor otherbss
	ip link set "$w" up
	iw dev "$w" set channel "$GS_CHANNEL" HT20
done

"$B/wfb_rx" -p "$GS_VIDEO_STREAM" -c 127.0.0.1 -u 25600 -K "$GS_KEY" -i "$LID" -l 1000 "$R" >"$TMP/rx.log" 2>&1 &
PIDS+=($!)
python3 -c "
import socket
s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); s.bind(('127.0.0.1',25600)); s.settimeout(3)
n=0
try:
    while True: s.recvfrom(2000); n+=1
except socket.timeout: pass
open('$TMP/count','w').write(str(n))
" &
PY=$!
sleep 0.5
"$B/wfb_tx" -f data -p "$GS_VIDEO_STREAM" -u 25602 -K "$REPO/keys/drone.key" -B 20 -G long -S 1 -L 1 -M 1 \
	-k 8 -n 12 -i "$LID" -l 1000 "$A" >"$TMP/tx.log" 2>&1 &
PIDS+=($!)
sleep 1
python3 -c "
import socket,time
s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
for i in range($N): s.sendto(bytes([i%256])*1200,('127.0.0.1',25602)); time.sleep(0.002)
"
wait "$PY"
GOT=$(cat "$TMP/count")
echo "--- rx PKT (all:bytes:dec_err:session:data:uniq:fec_rec:lost:bad:out:out_bytes:frags:frags_lost)"
grep PKT "$TMP/rx.log" | tail -3 || true
echo "received $GOT / $N"
[ "$GOT" -ge $((N * 9 / 10)) ] && echo "SELFTEST OK" || { echo "SELFTEST FAILED"; cat "$TMP/rx.log" "$TMP/tx.log" | tail -20; exit 1; }
