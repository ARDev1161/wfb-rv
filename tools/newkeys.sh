#!/usr/bin/env bash
# Make a fresh, random wfb-ng key pair and link id for this rig (no password: libsodium RNG).
#
#   tools/newkeys.sh            # refuses if keys/ already has keys
#   tools/newkeys.sh --force    # old ones move to keys/old-<timestamp>/
#
# keys/drone.key -> board only (/userdata/wfb, tools/push-key.sh), never into the firmware image
# keys/gs.key    -> ground station (gs/gs.conf GS_KEY)
# keys/link.conf -> LINK_ID: random 24-bit id, so other wfb-ng rigs on the channel are ignored
#                   (not secret; the keys are what protect the link)
# Then: tools/push-key.sh, restart gs/wfb-gs.sh.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
KEYGEN="$REPO/build/gs/wfb_keygen"
K="$REPO/keys"
[ -x "$KEYGEN" ] || { echo "no $KEYGEN (gs/build.sh)" >&2; exit 1; }

umask 077
mkdir -p "$K"
if [ -f "$K/drone.key" ] || [ -f "$K/gs.key" ]; then
	[ "${1:-}" = --force ] || { echo "keys/ already has keys; --force to replace (old ones are kept)" >&2; exit 1; }
	old="$K/old-$(date +%Y%m%d-%H%M%S)"
	mkdir -p "$old"
	mv -f "$K"/drone.key "$K"/gs.key "$old"/ 2>/dev/null || true
	[ -f "$K/link.conf" ] && mv -f "$K/link.conf" "$old"/
	echo "old keys -> ${old#"$REPO"/}"
fi

(cd "$K" && "$KEYGEN" >/dev/null)
id=$(od -An -tx1 -N3 /dev/urandom | tr -d ' \n')
echo "LINK_ID=0x$id" >"$K/link.conf"
chmod 600 "$K"/drone.key "$K"/gs.key "$K"/link.conf
echo "new keys: keys/drone.key keys/gs.key, link id 0x$id"
echo "next: tools/push-key.sh, then restart gs/wfb-gs.sh"
