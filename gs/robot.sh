#!/usr/bin/env bash
# Robot ground console in one command: the ground station (gs/wfb-gs.sh, via sudo), the video
# window (gs/view.sh) and the drive console (gs/robot_drive.py) in this terminal. Quitting the
# console (Q) stops the video and the ground station again.
#
#   gs/robot.sh                 # keyboard
#   gs/robot.sh --spnav         # SpaceMouse; any gs/robot_drive.py option is passed through
#   CODEC=h264 gs/robot.sh      # if the air unit sends H.264 (default h265)
#
# Run it as your user, not with sudo: it asks for the sudo password itself (for wfb-gs.sh only).
# If a ground station is already running (wfb_rx found), it is used and left running.
# Logs: /tmp/robot-gs.log (ground station), /tmp/robot-video.log (video).
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
CODEC="${CODEC:-h265}"
VIDEO_PORT="${VIDEO_PORT:-5600}"
GS_LOG="${GS_LOG:-/tmp/robot-gs.log}"
VIDEO_LOG="${VIDEO_LOG:-/tmp/robot-video.log}"
GS_PIDF=/tmp/robot-gs.pid
GS_PGID=
VIDEO_PID=

[ "$(id -u)" != 0 ] || { echo "run as your user (it calls sudo for the ground station itself)" >&2; exit 1; }

cleanup() {
	trap - EXIT INT TERM
	if [ -n "$VIDEO_PID" ]; then
		kill "$VIDEO_PID" 2>/dev/null
		wait "$VIDEO_PID" 2>/dev/null
	fi
	if [ -n "$GS_PGID" ]; then
		echo "stopping the ground station"
		sudo kill -TERM -- "-$GS_PGID" 2>/dev/null
		sleep 1
		sudo kill -KILL -- "-$GS_PGID" 2>/dev/null
		sudo rm -f "$GS_PIDF"
	fi
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# --- ground station
if pgrep -x wfb_rx >/dev/null; then
	echo "ground station already running, using it"
else
	sudo -v || exit 1
	sudo rm -f "$GS_PIDF"
	# own session, so the whole group (wfb_rx/wfb_tx/wfb_tun/abr_feedback) can be stopped at once
	sudo setsid bash -c 'echo $$ >"$1"; exec "$2"' _ "$GS_PIDF" "$HERE/wfb-gs.sh" >"$GS_LOG" 2>&1 </dev/null &
	for _ in $(seq 50); do
		[ -s "$GS_PIDF" ] && break
		sleep 0.1
	done
	GS_PGID="$(cat "$GS_PIDF" 2>/dev/null)"
	echo -n "starting the ground station "
	for _ in $(seq 100); do
		grep -q "^fc link:" "$GS_LOG" 2>/dev/null && break
		if [ -z "$GS_PGID" ] || ! sudo kill -0 "$GS_PGID" 2>/dev/null; then
			echo; echo "the ground station did not start:" >&2
			tail -n 5 "$GS_LOG" >&2
			grep -q "no RTL8812AU" "$GS_LOG" && echo "-> sudo gs/load-driver-temp.sh, replug the adapter, try again" >&2
			GS_PGID=
			exit 1
		fi
		echo -n .
		sleep 0.1
	done
	grep -q "^fc link:" "$GS_LOG" || echo -n " (no 'fc link' line - GS_FC_ENABLE=1 in gs/gs.conf?)"
	echo " ok (log $GS_LOG)"
fi

# --- video
if ss -Hlun "sport = :$VIDEO_PORT" 2>/dev/null | grep -q .; then
	echo "UDP $VIDEO_PORT is already taken (another view.sh, AmurCore?), no video window:" >&2
	ss -Hlunp "sport = :$VIDEO_PORT" >&2 2>/dev/null
	echo "driving starts in 3 s" >&2
	sleep 3
else
	"$HERE/view.sh" "$CODEC" "$VIDEO_PORT" >"$VIDEO_LOG" 2>&1 &
	VIDEO_PID=$!
fi

# --- drive console
python3 "$HERE/robot_drive.py" "$@"
RC=$?
if [ -n "$VIDEO_PID" ] && ! kill -0 "$VIDEO_PID" 2>/dev/null; then
	echo "the video had stopped; last lines of $VIDEO_LOG:" >&2
	tail -n 5 "$VIDEO_LOG" >&2
fi
exit $RC
