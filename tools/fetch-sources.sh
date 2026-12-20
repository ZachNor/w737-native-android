#!/usr/bin/env bash
# fetch-sources.sh - Download and verify pinned external sources listed in sources.lock.
#
# Usage:
#   bash tools/fetch-sources.sh --check-lock          # offline syntax/format check (runs in CI lint)
#   bash tools/fetch-sources.sh --verify              # verify already-downloaded files in OUT_DIR
#   bash tools/fetch-sources.sh [all|gb2|kernel|NAME] # fetch & verify into OUT_DIR (default: build/sources)
#   bash tools/fetch-sources.sh vendor                # fetch & verify sources-vendor.lock into VENDOR_SOURCES_DIR

set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/.." && pwd -P)"
LOCK_FILE="${LOCK_FILE:-$REPO_ROOT/sources.lock}"
VENDOR_LOCK_FILE="${VENDOR_LOCK_FILE:-$REPO_ROOT/sources-vendor.lock}"
OUT_DIR="${OUT_DIR:-$REPO_ROOT/build/sources}"
VENDOR_SOURCES_DIR="${VENDOR_SOURCES_DIR:-$REPO_ROOT/build/vendor-sources}"
GB2_DEB_NAME="gb2-hw_1.1.9+valadis6_arm64.deb"
GB2_DEB_SHA256="0cf738080eae38644bb8202d7a5fe59fdf19e0f38255fc48a72766ed5b560185"

die() {
	printf 'fetch-sources: ERROR: %s\n' "$*" >&2
	exit 1
}

[ -f "$LOCK_FILE" ] || die "lock file not found: $LOCK_FILE"

declare -a NAMES=()
declare -A SHAS=()
declare -A URLS=()

parse_lock() {
	local lock_path="${1:-$LOCK_FILE}"
	local min_entries="${2:-4}"
	local line_no=0 line name sha url extra
	[ -f "$lock_path" ] || die "lock file not found: $lock_path"
	NAMES=()
	SHAS=()
	URLS=()
	while IFS= read -r line || [ -n "$line" ]; do
		line_no=$((line_no + 1))
		case "$line" in
		'' | \#*) continue ;;
		esac
		extra=""
		read -r name sha url extra <<<"$line"
		if [ -z "$name" ] || [ -z "$sha" ] || [ -z "$url" ] || [ -n "$extra" ]; then
			die "$lock_path:$line_no: expected '<name> <sha256> <url>'"
		fi
		[[ "$name" =~ ^[A-Za-z0-9._-]+$ ]] ||
			die "$lock_path:$line_no: invalid source name '$name'"
		[[ "$sha" =~ ^[0-9a-f]{64}$ ]] ||
			die "$lock_path:$line_no: invalid lowercase 64-hex sha256 '$sha'"
		[[ "$url" =~ ^https:// ]] ||
			die "$lock_path:$line_no: URL must use https:// ($url)"
		if [ -n "${SHAS[$name]+x}" ]; then
			die "$lock_path:$line_no: duplicate entry '$name'"
		fi
		NAMES+=("$name")
		SHAS["$name"]="$sha"
		URLS["$name"]="$url"
	done <"$lock_path"

	[ "${#NAMES[@]}" -ge "$min_entries" ] || die "expected at least $min_entries entries in $lock_path, got ${#NAMES[@]}"
}

verify_file() {
	local path="$1" expected="$2" actual
	[ -f "$path" ] || die "missing file: $path"
	actual="$(sha256sum "$path" | awk '{print $1}')"
	if [ "$actual" != "$expected" ]; then
		die "SHA-256 mismatch for $path (expected=$expected actual=$actual)"
	fi
}

fetch_one() {
	local name="$1" dest="$OUT_DIR/$1" tmp="$OUT_DIR/.$1.part"
	mkdir -p -- "$OUT_DIR"
	if [ -f "$dest" ]; then
		local cur
		cur="$(sha256sum "$dest" | awk '{print $1}')"
		if [ "$cur" = "${SHAS[$name]}" ]; then
			printf 'fetch-sources: cached OK %s\n' "$name"
			return 0
		fi
		rm -f -- "$dest"
	fi
	printf 'fetch-sources: downloading %s ...\n' "$name"
	curl -fsSL --retry 3 --retry-delay 2 -o "$tmp" "${URLS[$name]}"
	verify_file "$tmp" "${SHAS[$name]}"
	mv -f -- "$tmp" "$dest"
	printf 'fetch-sources: verified OK %s\n' "$name"

	if [ "$name" = "gb2-hw.zip" ]; then
		command -v unzip >/dev/null 2>&1 || die "unzip required to extract gb2-hw.zip"
		mkdir -p -- "$OUT_DIR/gb2-hw"
		unzip -oq "$dest" -d "$OUT_DIR/gb2-hw"
		verify_file "$OUT_DIR/gb2-hw/$GB2_DEB_NAME" "$GB2_DEB_SHA256"
		printf 'fetch-sources: verified inner deb OK %s\n' "$GB2_DEB_NAME"
		if command -v dpkg-deb >/dev/null 2>&1; then
			rm -rf -- "$OUT_DIR/gb2-hw/root"
			mkdir -p -- "$OUT_DIR/gb2-hw/root"
			dpkg-deb -x "$OUT_DIR/gb2-hw/$GB2_DEB_NAME" "$OUT_DIR/gb2-hw/root"
		fi
	fi
}

MODE="${1:-all}"
case "$MODE" in
--check-lock)
	parse_lock "$LOCK_FILE" 4
	printf 'fetch-sources: lock OK (%d entries in %s)\n' "${#NAMES[@]}" "$LOCK_FILE"
	if [ -f "$VENDOR_LOCK_FILE" ]; then
		parse_lock "$VENDOR_LOCK_FILE" 1
		printf 'fetch-sources: lock OK (%d entries in %s)\n' "${#NAMES[@]}" "$VENDOR_LOCK_FILE"
	fi
	exit 0
	;;
--verify)
	parse_lock "$LOCK_FILE" 4
	for n in "${NAMES[@]}"; do
		verify_file "$OUT_DIR/$n" "${SHAS[$n]}"
		printf 'fetch-sources: verified OK %s\n' "$n"
	done
	exit 0
	;;
vendor)
	parse_lock "$VENDOR_LOCK_FILE" 1
	OUT_DIR="$VENDOR_SOURCES_DIR"
	for n in "${NAMES[@]}"; do fetch_one "$n"; done
	exit 0
	;;
all)
	parse_lock "$LOCK_FILE" 4
	for n in "${NAMES[@]}"; do fetch_one "$n"; done
	;;
gb2)
	parse_lock "$LOCK_FILE" 4
	for n in gb2-hw.zip gb2_usbc.c gb2-charger.c; do fetch_one "$n"; done
	;;
kernel)
	parse_lock "$LOCK_FILE" 4
	fetch_one linux-6.12.107.tar.xz
	;;
*)
	parse_lock "$LOCK_FILE" 4
	[ -n "${SHAS[$MODE]+x}" ] || die "unknown target '$MODE' (use --check-lock, --verify, vendor, all, gb2, kernel, or an entry name)"
	fetch_one "$MODE"
	;;
esac
