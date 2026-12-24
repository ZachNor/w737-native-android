#!/usr/bin/env bash
# vendor-env.sh - Shared toolchain setup and helpers for the vendor.img build scripts.
# Sourced, not executed. Its content is part of every vendor layer hash (build-vendor-layer.sh).
# shellcheck disable=SC2034 # variables are used by the scripts that source this file

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"
DEV_DIR="$REPO_ROOT/device/samsung/w737"
LAYERS_DIR="${LAYERS_DIR:-$REPO_ROOT/build/vendor-layers}"
NPROC="$(nproc)"
AOSPLESS_IMAGE="registry.freedesktop.org/drm-hwcomposer/drm-hwcomposer/ubuntu/x86_64_aospless:20250815_a16--aec7a6ce7bb38902c70641526f6611e27141784a"

die() {
	printf '%s: ERROR: %s\n' "$(basename "$0" .sh)" "$*" >&2
	exit 1
}

# Locate the runner's Android NDK: sets NDK_ROOT, NDK_BIN, NDK_API, CXX64 and CXX32.
find_ndk() {
	local cand api
	NDK_ROOT=""
	NDK_BIN=""
	for cand in \
		"${ANDROID_NDK_LATEST_HOME:-}" \
		"${ANDROID_NDK_HOME:-}" \
		"${ANDROID_NDK_ROOT:-}" \
		/usr/local/lib/android/sdk/ndk/*; do
		if [ -n "$cand" ] && [ -d "$cand/toolchains/llvm/prebuilt/linux-x86_64/bin" ]; then
			NDK_ROOT="$cand"
			NDK_BIN="$cand/toolchains/llvm/prebuilt/linux-x86_64/bin"
		fi
	done

	if [ -n "$NDK_BIN" ]; then
		# Prefer Android 16 (API 36) / Android 15 (API 35) so ELFs stay 100% compatible with A16 QPR2 GSIs
		NDK_API=""
		CXX64=""
		CXX32=""
		for api in 36 35 34; do
			if [ -x "$NDK_BIN/aarch64-linux-android${api}-clang++" ] && [ -x "$NDK_BIN/armv7a-linux-androideabi${api}-clang++" ]; then
				NDK_API="$api"
				CXX64="$NDK_BIN/aarch64-linux-android${api}-clang++"
				CXX32="$NDK_BIN/armv7a-linux-androideabi${api}-clang++"
				break
			fi
		done
		if [ -z "$CXX64" ]; then
			CXX64="$(find "$NDK_BIN" -maxdepth 1 -name 'aarch64-linux-android*-clang++' | sort -V | tail -n 1 || true)"
			CXX32="$(find "$NDK_BIN" -maxdepth 1 -name 'armv7a-linux-androideabi*-clang++' | sort -V | tail -n 1 || true)"
			NDK_API="$(basename "$CXX64" | sed -n 's/^aarch64-linux-android\([0-9]*\)-clang++$/\1/p')"
		fi
		if [ ! -x "$CXX64" ] || [ ! -x "$CXX32" ] || [ -z "$NDK_API" ]; then
			die "NDK clang++ wrappers missing in $NDK_BIN"
		fi
		printf 'Using Android NDK %s (API %s):\n  64-bit: %s\n  32-bit: %s\n' "$NDK_ROOT" "$NDK_API" "$CXX64" "$CXX32"
	else
		die "Android NDK not found on runner (expected under /usr/local/lib/android/sdk/ndk/*)"
	fi
}

# set_toolchain <NDK_ROOT> <API_LEVEL>
set_toolchain() {
	NDK_ROOT="$1"
	API_LEVEL="$2"
	[ -d "$NDK_ROOT" ] || die "NDK_ROOT not found: $NDK_ROOT"
	[ -n "$API_LEVEL" ] || die "API_LEVEL is required"
	NDK_BIN="$NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin"
	SYSROOT_LIB="$NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android"
	CC64="$NDK_BIN/aarch64-linux-android${API_LEVEL}-clang"
	CXX64="$NDK_BIN/aarch64-linux-android${API_LEVEL}-clang++"
	CC32="$NDK_BIN/armv7a-linux-androideabi${API_LEVEL}-clang"
	CXX32="$NDK_BIN/armv7a-linux-androideabi${API_LEVEL}-clang++"
	AR="$NDK_BIN/llvm-ar"
	RANLIB="$NDK_BIN/llvm-ranlib"
	STRIP="$NDK_BIN/llvm-strip"
	local tool
	for tool in "$CC64" "$CXX64" "$CC32" "$CXX32"; do
		[ -x "$tool" ] || die "Missing NDK compiler: $tool"
	done
	[ -f "$SYSROOT_LIB/libc++_shared.so" ] || die "Missing NDK libc++_shared.so: $SYSROOT_LIB/libc++_shared.so"
}

require_tools() {
	local tool
	for tool in "$@"; do
		command -v "$tool" >/dev/null 2>&1 || die "Required host tool not found: $tool"
	done
}

strip_and_fix_soname() {
	local file="$1"
	local soname="${2:-}"
	[ -f "$file" ] || die "Expected ELF file missing: $file"
	chmod 0755 "$file" || true
	"$STRIP" --strip-unneeded "$file" 2>/dev/null || "$STRIP" "$file" 2>/dev/null || true
	if [ -n "$soname" ]; then
		patchelf --set-soname "$soname" "$file"
	fi
}

normalize_needed_versions() {
	local elf="$1"
	local needed base_so
	[ -f "$elf" ] || return 0
	while IFS= read -r needed; do
		[ -n "$needed" ] || continue
		case "$needed" in
		libdrm.so.* | libdrm_freedreno.so.* | libgbm.so.* | libgbm_mesa.so.* | libglapi.so.* | \
			libxml2.so.* | libarchive.so.* | libcamera.so.* | libcamera-base.so.* | \
			libqrtr.so.* | libhexagonrpc.so.*)
			base_so="${needed%%.so.*}.so"
			patchelf --replace-needed "$needed" "$base_so" "$elf"
			;;
		esac
	done < <(patchelf --print-needed "$elf" 2>/dev/null || true)
}

extract_tar() {
	local archive="$1"
	local dest="$2"
	rm -rf "$dest"
	mkdir -p "$dest"
	tar --no-same-owner -xf "$archive" -C "$dest" --strip-components=1
}
