#!/usr/bin/env bash
# Fetch pinned third-party sources into third_party/.
# The PC must run the same wfb-ng version (WFB_REF).
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WFB_REF=wfb-ng-26.11
DRV_REF=v5.2.20

fetch() { # url ref dir
	if [ -d "$3/.git" ]; then
		echo "$3: present ($(git -C "$3" describe --tags --always 2>/dev/null))"
	else
		git clone --depth 1 -b "$2" "$1" "$3"
	fi
}

mkdir -p "$REPO/third_party"
fetch https://github.com/svpcom/wfb-ng.git   "$WFB_REF" "$REPO/third_party/wfb-ng"
fetch https://github.com/svpcom/rtl8812au.git "$DRV_REF" "$REPO/third_party/rtl8812au"
