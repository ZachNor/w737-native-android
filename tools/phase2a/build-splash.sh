#!/usr/bin/env bash
# build-splash.sh - Builds the boot picture of the initramfs as one static arm64 program and tests it.
#
# Usage: bash tools/phase2a/build-splash.sh <OUT_DIR>    (on an arm64 Linux machine: GitHub Actions)

set -euo pipefail
export LC_ALL=C

REPO_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)"
OUT="${1:?usage: $0 <OUT_DIR>}"
SRC="$REPO_ROOT/device/samsung/w737/ramdisk/splash/w737_splash.c"

[ "$(uname -m)" = aarch64 ] || {
	printf 'build-splash: needs an arm64 machine\n' >&2
	exit 1
}
mkdir -p "$OUT"
FLAGS=(-std=gnu11 -Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion -Wno-float-conversion -Werror)
gcc "${FLAGS[@]}" -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all "$SRC" -o "$OUT/w737-splash-asan" -lm
"$OUT/w737-splash-asan" --self-test
rm -f "$OUT/w737-splash-asan"
gcc "${FLAGS[@]}" -O2 -static -s "$SRC" -o "$OUT/w737-splash" -lm
"$OUT/w737-splash" --self-test
if readelf -l "$OUT/w737-splash" | grep -q INTERP; then
	printf 'build-splash: not static\n' >&2
	exit 1
fi
(cd "$OUT" && sha256sum w737-splash | tee SHA256SUMS)
