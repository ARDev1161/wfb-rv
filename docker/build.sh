#!/usr/bin/env bash
# Run things inside the Ubuntu 22.04 build container.
#
#   docker/build.sh               # full SDK build (./build.sh)
#   docker/build.sh kernel        # any SDK build.sh arguments
#   docker/build.sh shell         # interactive shell in the SDK
#   docker/build.sh run CMD...    # run CMD in /work (this repo)
#
# Mounts: the SDK's parent dir at /home (SDK at /home/luckfox-pico, as in the
# original luckfox-buildroot container), this repo at /work.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(dirname "$HERE")"
SDK="${LUCKFOX_SDK:-$REPO/../luckfox-pico}"   # default: SDK checkout next to this repo
[ -d "$SDK" ] || { echo "no luckfox-pico SDK at $SDK (set LUCKFOX_SDK)" >&2; exit 1; }
SDK="$(cd "$SDK" && pwd)"
[ "$(basename "$SDK")" = luckfox-pico ] || { echo "SDK dir must be named luckfox-pico: $SDK" >&2; exit 1; }
IMAGE=luckfox-build:22.04

if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
	docker build -t "$IMAGE" --build-arg UID="$(id -u)" --build-arg GID="$(id -g)" "$HERE"
fi

ARGS=(--rm -v "$(dirname "$SDK")":/home -v "$REPO":/work -e SDK=/home/luckfox-pico)
[ -t 0 ] && ARGS+=(-it)

case "${1:-}" in
shell) exec docker run "${ARGS[@]}" "$IMAGE" bash ;;
run)   shift; exec docker run "${ARGS[@]}" -w /work "$IMAGE" "$@" ;;
*)     exec docker run "${ARGS[@]}" "$IMAGE" ./build.sh "$@" ;;
esac
