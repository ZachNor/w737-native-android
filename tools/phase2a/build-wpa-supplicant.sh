#!/usr/bin/env bash
# build-wpa-supplicant.sh - Cross-compile LineageOS 23.2 wpa_supplicant (nl80211 + AIDL
# ISupplicant V4) and hostapd (AIDL IHostapd V3) from the same source tree as self-contained ARM64
# Bionic binaries. libnl and OpenSSL are linked statically.
#
# Called by build-vendor-components.sh once OpenSSL and the AIDL archives have been built.
# Usage:
#   bash tools/phase2a/build-wpa-supplicant.sh <NDK_BIN> <API_LEVEL> <SOURCES_DIR> <STAGE_DIR> <WORK_DIR>
# Expects in WORK_DIR: cross-prefix/, aidl-gen/, aospless-inc/, libw737_wifi_aidl.a,
# libw737_binder_shim.a

set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"
HW_DIR="$REPO_ROOT/device/samsung/w737/hardware"

die() {
	printf 'build-wpa-supplicant: ERROR: %s\n' "$*" >&2
	exit 1
}

[ "$#" -eq 5 ] || die "expected 5 arguments, got $#"
NDK_BIN="$1"
API_LEVEL="$2"
SOURCES_DIR="$3"
STAGE_DIR="$4"
WORK_DIR="$5"

CC64="$NDK_BIN/aarch64-linux-android${API_LEVEL}-clang"
CXX64="$NDK_BIN/aarch64-linux-android${API_LEVEL}-clang++"
CROSS_PREFIX="$WORK_DIR/cross-prefix"
NPROC="$(nproc)"

for req in \
	"$CROSS_PREFIX/lib/libssl.a" \
	"$CROSS_PREFIX/lib/libcrypto.a" \
	"$WORK_DIR/libw737_wifi_aidl.a" \
	"$WORK_DIR/libw737_binder_shim.a"; do
	[ -f "$req" ] || die "missing prerequisite: $req"
done

extract_tar() {
	rm -rf "$2"
	mkdir -p "$2"
	tar --no-same-owner -xf "$1" -C "$2" --strip-components=1
}

# Keep compiling after an error and fail before linking, so that one CI run reports everything.
compile_rc=0

printf '=== [wpa_supplicant 1/4] libnl 3.11.0 (static, nl + genl only) ===\n'
NL_SRC="$WORK_DIR/src-libnl"
extract_tar "$SOURCES_DIR/libnl-3.11.0.tar.gz" "$NL_SRC"
# Bionic implements pthreads in libc and the NDK ships no libpthread, but libnl's configure
# insists on -lpthread. An empty archive satisfies it without disabling libnl's locking.
mkdir -p "$NL_SRC/stub-lib"
"$NDK_BIN/llvm-ar" rc "$NL_SRC/stub-lib/libpthread.a"
# libnl's private copy of linux/in.h shadows the one Bionic's netinet/in.h relies on for
# in_addr_t (bits/in_addr.h). Use the NDK's header instead.
rm "$NL_SRC/include/linux-private/linux/in.h"
(
	cd "$NL_SRC"
	CC="$CC64" AR="$NDK_BIN/llvm-ar" RANLIB="$NDK_BIN/llvm-ranlib" STRIP="$NDK_BIN/llvm-strip" \
		CFLAGS="-O2 -fPIC" LDFLAGS="-L$NL_SRC/stub-lib" \
		./configure --host=aarch64-linux-android --prefix=/usr \
		--disable-shared --enable-static --disable-cli --disable-debug
)
make -C "$NL_SRC" -k -j"$NPROC" --output-sync=target lib/libnl-3.la lib/libnl-genl-3.la || compile_rc=1
NL_LIB="$NL_SRC/lib/.libs"

printf '=== [wpa_supplicant 2/4] Preparing sources ===\n'
SRC="$WORK_DIR/src-wpa"
OBJ="$WORK_DIR/obj-wpa"
extract_tar "$SOURCES_DIR/wpa_supplicant_8-bf7826dac3.tar.gz" "$SRC"
patch -d "$SRC" -p1 --fuzz=0 <"$SCRIPT_DIR/patches/wpa_supplicant-aidl-v4.patch"
WPA="$SRC/wpa_supplicant"
install -m 0644 "$HW_DIR/wifi/certificate_utils.h" "$WPA/aidl/vendor/certificate_utils.h"
install -m 0644 "$HW_DIR/wifi/certificate_utils.cpp" "$WPA/aidl/vendor/certificate_utils.cpp"
rm -rf "$OBJ"
mkdir -p "$OBJ"

# A compiler response file keeps the quoting of string-valued defines intact.
make -s -f "$SCRIPT_DIR/wpa-supplicant-vars.mk" WPA_DIR="$SRC" print-cflags >"$OBJ/defines.rsp"
grep -q -- '-DCONFIG_CTRL_IFACE_AIDL' "$OBJ/defines.rsp" || die "AIDL control interface is not enabled"
grep -q -- '-DCONFIG_DRIVER_NL80211' "$OBJ/defines.rsp" || die "nl80211 driver is not enabled"
grep -q -- '-DCONFIG_SAE' "$OBJ/defines.rsp" || die "SAE (WPA3) is not enabled"
read -r -a C_SRCS < <(make -s -f "$SCRIPT_DIR/wpa-supplicant-vars.mk" WPA_DIR="$SRC" print-sources)
[ "${#C_SRCS[@]}" -gt 100 ] || die "unexpected source count: ${#C_SRCS[@]}"

INCS=("-I$HW_DIR/wifi/compat" "-I$WPA" "-I$WPA/src")
for d in common drivers eap_common eapol_supp eap_peer eap_server l2_packet radius rsn_supp tls utils wps pasn; do
	INCS+=("-I$WPA/src/$d")
done
INCS+=("-I$NL_SRC/include" "-I$CROSS_PREFIX/include")
COMMON=(-O2 -fPIE -DANDROID "@$OBJ/defines.rsp" "${INCS[@]}")

printf '=== [wpa_supplicant 3/4] Compiling %d C files + AIDL control interface ===\n' "${#C_SRCS[@]}"
(
	cd "$WPA"
	export CC64
	# shellcheck disable=SC2016 # expanded by the inner bash
	printf '%s\0' "${C_SRCS[@]}" |
		xargs -0 -P "$NPROC" -I{} bash -c '
			src="$1"
			obj="$2/$(printf "%s" "${src%.c}" | tr "/" "_").o"
			shift 2
			"$CC64" "$@" -c "$src" -o "$obj"
		' _ {} "$OBJ" "${COMMON[@]}"
) || compile_rc=1
(
	cd "$WPA"
	export CXX64
	# shellcheck disable=SC2016 # expanded by the inner bash
	printf '%s\0' aidl/vendor/*.cpp |
		xargs -0 -P "$NPROC" -I{} bash -c '
			src="$1"
			obj="$2/aidl_$(basename "$src" .cpp).o"
			shift 2
			"$CXX64" "$@" -c "$src" -o "$obj"
		' _ {} "$OBJ" -std=c++20 "${COMMON[@]}" \
			-I"$WPA/aidl/vendor" \
			-I"$HW_DIR/include" \
			-I"$WORK_DIR/aospless-inc" \
			-I"$WORK_DIR/aidl-gen/include"
) || compile_rc=1
[ "$compile_rc" -eq 0 ] || die "libnl or wpa_supplicant compilation failed (see errors above)"
[ -f "$NL_LIB/libnl-3.a" ] || die "libnl-3.a missing"
[ -f "$NL_LIB/libnl-genl-3.a" ] || die "libnl-genl-3.a missing"

OUT="$STAGE_DIR/bin/hw/wpa_supplicant"
"$CXX64" -pie -static-libstdc++ -o "$OUT" \
	"$OBJ"/*.o \
	"$WORK_DIR/libw737_wifi_aidl.a" \
	"$NL_LIB/libnl-genl-3.a" "$NL_LIB/libnl-3.a" \
	"$CROSS_PREFIX/lib/libssl.a" "$CROSS_PREFIX/lib/libcrypto.a" \
	-lbinder_ndk "$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl -lm
"$NDK_BIN/llvm-strip" --strip-unneeded "$OUT"
chmod 0755 "$OUT"
printf 'build-wpa-supplicant: OK (%s bytes)\n' "$(stat -c %s "$OUT")"

HAPD="$SRC/hostapd"
HAPD_OBJ="$WORK_DIR/obj-hostapd"
rm -rf "$HAPD_OBJ"
mkdir -p "$HAPD_OBJ"
make -s -f "$SCRIPT_DIR/wpa-supplicant-vars.mk" WPA_DIR="$SRC" MODULE=hostapd print-cflags >"$HAPD_OBJ/defines.rsp"
grep -q -- '-DCONFIG_CTRL_IFACE_AIDL' "$HAPD_OBJ/defines.rsp" || die "hostapd: AIDL control interface is not enabled"
grep -q -- '-DCONFIG_DRIVER_NL80211' "$HAPD_OBJ/defines.rsp" || die "hostapd: nl80211 driver is not enabled"
grep -q -- '-DCONFIG_SAE' "$HAPD_OBJ/defines.rsp" || die "hostapd: SAE (WPA3) is not enabled"
read -r -a HAPD_SRCS < <(make -s -f "$SCRIPT_DIR/wpa-supplicant-vars.mk" WPA_DIR="$SRC" MODULE=hostapd print-sources)
[ "${#HAPD_SRCS[@]}" -gt 60 ] || die "hostapd: unexpected source count: ${#HAPD_SRCS[@]}"
HAPD_FLAGS=(-O2 -fPIE -DANDROID "@$HAPD_OBJ/defines.rsp" "-I$HW_DIR/wifi/compat"
	"-I$HAPD" "-I$HAPD/src" "-I$HAPD/src/utils" "-I$NL_SRC/include" "-I$CROSS_PREFIX/include")

printf '=== [wpa_supplicant 4/4] Compiling hostapd: %d C files + AIDL control interface ===\n' "${#HAPD_SRCS[@]}"
(
	cd "$HAPD"
	export CC64
	# shellcheck disable=SC2016 # expanded by the inner bash
	printf '%s\0' "${HAPD_SRCS[@]}" |
		xargs -0 -P "$NPROC" -I{} bash -c '
			src="$1"
			obj="$2/$(printf "%s" "${src%.c}" | tr "/" "_").o"
			shift 2
			"$CC64" "$@" -c "$src" -o "$obj"
		' _ {} "$HAPD_OBJ" "${HAPD_FLAGS[@]}"
) || compile_rc=1
(
	cd "$HAPD"
	for src in aidl/aidl.cpp aidl/hostapd.cpp; do
		"$CXX64" -std=c++20 "${HAPD_FLAGS[@]}" \
			-I"$HAPD/aidl" \
			-I"$HW_DIR/include" \
			-I"$WORK_DIR/aospless-inc" \
			-I"$WORK_DIR/aidl-gen/include" \
			-c "$src" -o "$HAPD_OBJ/aidl_$(basename "$src" .cpp).o" || exit 1
	done
) || compile_rc=1
[ "$compile_rc" -eq 0 ] || die "hostapd compilation failed (see errors above)"

OUT="$STAGE_DIR/bin/hw/hostapd"
"$CXX64" -pie -static-libstdc++ -o "$OUT" \
	"$HAPD_OBJ"/*.o \
	"$WORK_DIR/libw737_wifi_aidl.a" \
	"$NL_LIB/libnl-genl-3.a" "$NL_LIB/libnl-3.a" \
	"$CROSS_PREFIX/lib/libssl.a" "$CROSS_PREFIX/lib/libcrypto.a" \
	-lbinder_ndk "$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl -lm
"$NDK_BIN/llvm-strip" --strip-unneeded "$OUT"
chmod 0755 "$OUT"
rm -rf "$SRC" "$NL_SRC" "$OBJ" "$HAPD_OBJ"
printf 'build-wpa-supplicant: hostapd OK (%s bytes)\n' "$(stat -c %s "$OUT")"
