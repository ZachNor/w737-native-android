#!/usr/bin/env bash
# build-vendor-layer.sh - Hash or build one cacheable layer of the vendor.img build.
#
# A layer is reused only if its stamp equals the hash of everything it is built from, so a stale
# or incomplete directory is never used.
#   aidl        built again when stale. CI always builds it from the commit and never caches it.
#   thirdparty  locked by vendor-thirdparty.lock: a missing or stale layer is an error. To make a new
#               baseline on purpose, set VENDOR_THIRDPARTY_REBUILD=1.
#
# Usage:
#   bash tools/phase2a/build-vendor-layer.sh hash   <thirdparty|aidl>  # print the input hash
#   bash tools/phase2a/build-vendor-layer.sh ensure <thirdparty|aidl>  # build it unless up to date

set -euo pipefail
shopt -s inherit_errexit
export LC_ALL=C

# shellcheck source=vendor-env.sh
. "$(dirname -- "${BASH_SOURCE[0]}")/vendor-env.sh"

[ "$#" -eq 2 ] || die "usage: build-vendor-layer.sh <hash|ensure> <thirdparty|aidl>"
ACTION="$1"
LAYER="$2"

find_ndk >&2

layer_hash() {
	local inputs=(tools/phase2a/vendor-env.sh "tools/phase2a/build-vendor-$LAYER.sh")
	case "$LAYER" in
	thirdparty) inputs+=(sources-vendor.lock) ;;
	aidl)
		# common = binder shim, compat = HWC3/cutils shims, gralloc = handle layout used by compat
		inputs+=(device/samsung/w737/hardware/{aidl,include,common,compat,gralloc})
		;;
	*) die "unknown layer: $LAYER" ;;
	esac
	(
		cd "$REPO_ROOT"
		printf 'ndk %s api %s\n' "$(sed -n 's/^Pkg.Revision *= *//p' "$NDK_ROOT/source.properties")" "$NDK_API"
		case "$LAYER" in
		thirdparty) sha256sum </usr/include/misc/fastrpc.h ;;
		aidl) find /usr/local/lib/android/sdk/build-tools -mindepth 1 -maxdepth 1 -printf '%f\n' 2>/dev/null | sort -V | tail -n 1 ;;
		esac
		find "${inputs[@]}" -type f -print0 | sort -z | xargs -0 sha256sum
	) | sha256sum | cut -d' ' -f1
}

HASH="$(layer_hash)"
[[ "$HASH" =~ ^[0-9a-f]{64}$ ]] || die "could not hash layer $LAYER"

case "$ACTION" in
hash) printf '%s\n' "$HASH" ;;
ensure)
	DIR="$LAYERS_DIR/$LAYER"
	if [ -f "$DIR/.layer-hash" ] && [ "$(cat "$DIR/.layer-hash")" = "$HASH" ]; then
		printf '=== [layer %s] REUSED (%s) ===\n' "$LAYER" "$HASH"
		exit 0
	fi
	if [ "$LAYER" = thirdparty ] && [ "${VENDOR_THIRDPARTY_REBUILD:-0}" != 1 ]; then
		die "the thirdparty layer is locked by vendor-thirdparty.lock, but it is missing or stale (inputs $HASH)"
	fi
	printf '=== [layer %s] BUILDING (%s) ===\n' "$LAYER" "$HASH"
	SOURCES_DIR="${VENDOR_SOURCES_DIR:-$REPO_ROOT/build/vendor-sources}"
	rm -rf "$DIR"
	mkdir -p "$DIR"
	TMP_WORK="$(mktemp -d "${RUNNER_TEMP:-/tmp}/w737-layer.XXXXXX")"
	trap 'rm -rf -- "$TMP_WORK"' EXIT
	bash "$SCRIPT_DIR/build-vendor-$LAYER.sh" "$NDK_ROOT" "$NDK_API" "$SOURCES_DIR" "$DIR" "$TMP_WORK"
	printf '{"commit": "%s", "run_attempt": %d, "run_id": %d}\n' \
		"${GITHUB_SHA:-local}" "${GITHUB_RUN_ATTEMPT:-0}" "${GITHUB_RUN_ID:-0}" >"$DIR/.layer-origin"
	# Written last: a layer without a stamp is treated as incomplete.
	printf '%s\n' "$HASH" >"$DIR/.layer-hash"
	du -sh "$DIR"
	;;
*) die "unknown action: $ACTION" ;;
esac
