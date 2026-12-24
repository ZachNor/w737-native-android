#!/usr/bin/env bash
# fetch-kernel-dist.sh - Download, verify and unpack the kernel build pinned in kernel-dist.lock.
#
# Usage:
#   bash tools/fetch-kernel-dist.sh DEST_DIR      # DEST_DIR must not exist or be empty
#   bash tools/fetch-kernel-dist.sh --check-lock  # offline format check
#
# The release is public, so no GitHub login is needed. DEST_DIR is filled only after every check.

set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
LOCK_FILE="${KERNEL_DIST_LOCK:-$SCRIPT_DIR/../kernel-dist.lock}"

die() {
	printf 'fetch-kernel-dist: ERROR: %s\n' "$*" >&2
	exit 1
}

# Prints the value of a key that must appear exactly once.
lock_value() {
	local values
	values="$(sed -n "s/^$1=//p" "$LOCK_FILE")"
	if [ -z "$values" ] || [ "$(wc -l <<<"$values")" -ne 1 ]; then
		die "$LOCK_FILE: expected one $1= line"
	fi
	printf '%s\n' "$values"
}

[ -f "$LOCK_FILE" ] || die "lock file not found: $LOCK_FILE"
KERNEL_RELEASE="$(lock_value KERNEL_RELEASE)"
SHA256="$(lock_value SHA256)"
URL="$(lock_value URL)"
[[ "$KERNEL_RELEASE" =~ ^[A-Za-z0-9._-]+$ ]] || die "invalid KERNEL_RELEASE '$KERNEL_RELEASE'"
[[ "$SHA256" =~ ^[0-9a-f]{64}$ ]] || die "invalid lowercase 64-hex SHA256 '$SHA256'"
[[ "$URL" =~ ^https://[^[:space:]]+\.zip$ ]] || die "URL must be an https:// link to a .zip ($URL)"

if [ "${1:-}" = "--check-lock" ]; then
	printf 'fetch-kernel-dist: lock OK (%s)\n' "$KERNEL_RELEASE"
	exit 0
fi

if [ "$#" -ne 1 ] || [ -z "$1" ]; then
	die "usage: fetch-kernel-dist.sh DEST_DIR | --check-lock"
fi
DEST="$1"
if [ -e "$DEST" ] && [ -n "$(ls -A -- "$DEST")" ]; then
	die "$DEST is not empty"
fi
command -v unzip >/dev/null 2>&1 || die "unzip is not installed"

PARENT="$(dirname -- "$DEST")"
mkdir -p -- "$PARENT"
WORK="$(mktemp -d -- "$PARENT/.kernel-dist.XXXXXX")"
trap 'rm -rf -- "$WORK"' EXIT

printf 'fetch-kernel-dist: downloading %s\n' "$URL"
curl -fsSL --proto '=https' --retry 3 --retry-delay 2 -o "$WORK/dist.zip" "$URL"
ACTUAL="$(sha256sum <"$WORK/dist.zip" | cut -d' ' -f1)"
[ "$ACTUAL" = "$SHA256" ] || die "SHA-256 mismatch for the zip (expected=$SHA256 actual=$ACTUAL)"

unzip -q "$WORK/dist.zip" -d "$WORK/dist"
for f in SHA256SUMS SOURCE.txt Image.efi modules.tar.zst; do
	[ -f "$WORK/dist/$f" ] || die "the zip has no $f"
done
(cd -- "$WORK/dist" && sha256sum --check --strict --quiet SHA256SUMS) || die "SHA256SUMS inside the zip does not match"
grep -qxF "KERNEL_RELEASE=$KERNEL_RELEASE" "$WORK/dist/SOURCE.txt" || die "the zip is not kernel $KERNEL_RELEASE"

if [ -d "$DEST" ]; then
	rmdir -- "$DEST"
fi
mv -- "$WORK/dist" "$DEST"
printf 'fetch-kernel-dist: verified OK %s -> %s\n' "$KERNEL_RELEASE" "$DEST"
