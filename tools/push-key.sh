#!/usr/bin/env bash
# Install keys/drone.key, the link id and the ssh public key on the board over the UART console,
# then restart wfb and sshd.
#
#   tools/push-key.sh                       # ssh key: $SSH_PUBKEY or ~/.ssh/id_ed25519.pub
#
# Board side: /userdata/wfb/drone.key (mode 600), WFB_LINK_ID in /userdata/wfb/wfb.conf,
# /userdata/ssh/authorized_keys (ssh root@10.5.0.2 over the radio tunnel).
# userdata survives tools/flash.sh (unless FLASH_USERDATA=1). Removes any old /etc/wfb/drone.key
# left in the rootfs by earlier firmware.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
K="$REPO/keys"
[ -s "$K/drone.key" ] || { echo "no keys/drone.key (tools/newkeys.sh)" >&2; exit 1; }
[ -s "$K/link.conf" ] || { echo "no keys/link.conf (tools/newkeys.sh)" >&2; exit 1; }
. "$K/link.conf"
[[ $LINK_ID =~ ^0x[0-9a-f]{6}$ ]] || { echo "bad LINK_ID in keys/link.conf" >&2; exit 1; }

PUB="${SSH_PUBKEY:-$HOME/.ssh/id_ed25519.pub}"
python3 -u "$REPO/tools/xfer.py" push "$K/drone.key" /tmp/drone.key --mode 600
ssh_cmd="true"
if [ -s "$PUB" ]; then
	grep -qE '^(ssh-|ecdsa-)' "$PUB" || { echo "$PUB is not an ssh public key" >&2; exit 1; }
	python3 -u "$REPO/tools/xfer.py" push "$PUB" /tmp/authorized_keys --mode 600
	ssh_cmd="mkdir -p /userdata/ssh && chmod 700 /userdata/ssh && mv /tmp/authorized_keys /userdata/ssh/authorized_keys && /etc/init.d/S50sshd restart"
else
	echo "no ssh public key ($PUB): ssh over the tunnel will refuse everyone" >&2
fi
python3 -u "$REPO/tools/console.py" -t 60 \
	"mkdir -p /userdata/wfb && mv /tmp/drone.key /userdata/wfb/drone.key && chmod 600 /userdata/wfb/drone.key" \
	"touch /userdata/wfb/wfb.conf && sed -i '/^WFB_LINK_ID=/d' /userdata/wfb/wfb.conf && echo WFB_LINK_ID=$LINK_ID >>/userdata/wfb/wfb.conf" \
	"rm -f /etc/wfb/drone.key; sync" \
	"$ssh_cmd" \
	"/etc/init.d/S96video stop; /etc/init.d/S95wfb restart && /etc/init.d/S96video start" \
	"ls -l /userdata/wfb; md5sum /userdata/wfb/drone.key"
echo "PC: $(md5sum "$K/drone.key" | cut -d' ' -f1)  (must match the board's md5 above)"
