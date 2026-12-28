#!/usr/bin/env bash
# Show the RTP video that wfb_rx forwards to UDP 5600.
#
#   gs/view.sh [h265|h264] [port]
#
# Uses NVIDIA nvh265dec/nvh264dec when present, else libav (avdec_*).
set -euo pipefail

CODEC="${1:-h265}"
PORT="${2:-5600}"
# Jitter buffer: must cover wfb-ng FEC recovery. A packet rebuilt from parity leaves wfb_rx only
# when its FEC block (k=8 packets, ~25-40 ms at this rate) is complete, so a 20 ms buffer dropped
# exactly the recovered packets -> missing slices -> ghost blocks until the next IDR.
LATENCY="${LATENCY:-100}"
case "$CODEC" in
h265) ENC=H265; DEPAY=rtph265depay; PARSE=h265parse ;;
h264) ENC=H264; DEPAY=rtph264depay; PARSE=h264parse ;;
*) echo "codec: h265 | h264" >&2; exit 1 ;;
esac

DEC="nv${CODEC}dec"
gst-inspect-1.0 "$DEC" >/dev/null 2>&1 || DEC="avdec_${CODEC}"

exec gst-launch-1.0 -v \
	udpsrc port="$PORT" caps="application/x-rtp,media=video,clock-rate=90000,encoding-name=$ENC" \
	! rtpjitterbuffer latency="$LATENCY" \
	! "$DEPAY" ! "$PARSE" ! "$DEC" \
	! videoconvert ! fpsdisplaysink sync=false text-overlay=true
