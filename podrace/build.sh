#!/usr/bin/env bash
# Builds the app as it goes on an SD card: OUT/apps/podrace. Uses podman or docker, and the compilers
# in Containerfile, which a first run fetches.
#
#   podrace/build.sh [OUT]    OUT defaults to podrace/out
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/out}
if command -v podman >/dev/null; then engine=podman; else engine=docker; fi
image=podrace-wii-toolchain
"$engine" image inspect "$image" >/dev/null 2>&1 || "$engine" build -t "$image" -f "$here/Containerfile" "$here"
volume="$here/..:/work"
if [[ $engine == podman ]]; then volume+=:Z; fi
"$engine" run --rm --network none -v "$volume" "$image" sh -c 'make && make -C podrace/test'
mkdir -p "$out/apps/podrace"
cp "$here/../loader/loader.dol" "$out/apps/podrace/boot.dol"
cp "$here/app/meta.xml" "$here/app/icon.png" "$out/apps/podrace/"
echo "$out/apps/podrace"
