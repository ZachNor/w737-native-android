#!/usr/bin/env bash
# build-vendor-aidl.sh - AIDL vendor layer: NDK stubs as static archives, the binder shim, and
# the HWC3 compat libraries built in the aospless container.
# Output: LAYER_DIR/{aidl-gen/include,aospless-inc,libw737_*.a} for the HAL build and
# LAYER_DIR/stage (vendor tree).
# Usage (via build-vendor-layer.sh): bash tools/phase2a/build-vendor-aidl.sh <NDK_ROOT> <API_LEVEL> <SOURCES_DIR> <LAYER_DIR> <WORK_DIR>

set -euo pipefail
export LC_ALL=C

# shellcheck source=vendor-env.sh
. "$(dirname -- "${BASH_SOURCE[0]}")/vendor-env.sh"

[ "$#" -eq 5 ] || die "expected 5 arguments, got $#"
set_toolchain "$1" "$2"
LAYER_DIR="$4"
WORK_DIR="$5"
STAGE_DIR="$LAYER_DIR/stage"

require_tools docker patchelf
mkdir -p "$STAGE_DIR/lib64"

printf '=== [components 8/8] Generating AIDL NDK stubs & HWC3 compat libraries ===\n'
AIDL_GEN="$LAYER_DIR/aidl-gen"
AIDL_HWC3="$WORK_DIR/aidl-gen-hwc3"
rm -rf "$AIDL_GEN" "$AIDL_HWC3"
mkdir -p "$AIDL_GEN/include" "$AIDL_GEN/src" "$AIDL_HWC3/include" "$AIDL_HWC3/src"

HOST_AIDL="$(find /usr/local/lib/android/sdk/build-tools -maxdepth 2 -name aidl -type f 2>/dev/null | sort -V | tail -n 1 || true)"
if [ -x "$HOST_AIDL" ] && "$HOST_AIDL" --help 2>&1 | grep -q 'ndk'; then
	printf 'Using host Android SDK AIDL compiler: %s\n' "$HOST_AIDL"
	HELP_TXT="$("$HOST_AIDL" --help 2>&1 || true)"
	MIN_SDK_FLAG=""
	if printf '%s\n' "$HELP_TXT" | grep -q -- '--min_sdk_version'; then
		MIN_SDK_FLAG="--min_sdk_version=35"
	fi
	HDR_FLAG="-h"
	if printf '%s\n' "$HELP_TXT" | grep -q -- '--header_out'; then
		HDR_FLAG="--header_out"
	fi
	HAS_HASH_FLAG=0
	if printf '%s\n' "$HELP_TXT" | grep -q -- '--hash'; then
		HAS_HASH_FLAG=1
	fi
	gen_pkg_host() {
		local out_root="$1"
		local pkg="$2"
		local ver="$3"
		local hash_val="${4:-}"
		local hash_arg=""
		if [ -n "$hash_val" ] && [ "$HAS_HASH_FLAG" -eq 1 ]; then
			hash_arg="--hash=$hash_val"
		fi
		local files=()
		while IFS= read -r f; do files+=("$f"); done < <(find "$DEV_DIR/hardware/aidl/$pkg" -maxdepth 1 -name '*.aidl' | sort)
		[ "${#files[@]}" -gt 0 ] || die "No .aidl files in $pkg"
		"$HOST_AIDL" \
			--lang=ndk \
			--structured \
			--stability=vintf \
			--version="$ver" \
			${hash_arg:+$hash_arg} \
			${MIN_SDK_FLAG:+$MIN_SDK_FLAG} \
			-I"$DEV_DIR/hardware/aidl" \
			"$HDR_FLAG" "$out_root/include" \
			-o "$out_root/src" \
			"${files[@]}"
	}
	gen_pkg_host "$AIDL_GEN" android/hardware/common 2
	gen_pkg_host "$AIDL_GEN" android/hardware/graphics/common 5
	gen_pkg_host "$AIDL_GEN" android/hardware/graphics/allocator 2
	gen_pkg_host "$AIDL_GEN" android/hardware/security/secureclock 1
	gen_pkg_host "$AIDL_GEN" android/hardware/security/sharedsecret 1
	gen_pkg_host "$AIDL_GEN" android/hardware/security/keymint 4
	gen_pkg_host "$AIDL_GEN" android/hardware/gatekeeper 1
	gen_pkg_host "$AIDL_GEN" android/hardware/health 3 3bab6273a5491102b29c9d7a1f0efa749533f46d
	gen_pkg_host "$AIDL_GEN" android/hardware/light 2 c8b1e8ebb88c57dcb2c350a8d9b722e77dd864c8
	gen_pkg_host "$AIDL_GEN" android/hardware/bluetooth 1 f0eb2eb6d3b970cef8fb1b6e22c4ec39a4da5119
	gen_pkg_host "$AIDL_GEN" android/hardware/sensors 3 b051523be857524c99057b69f253a7d0bd295400
	gen_pkg_host "$AIDL_GEN" android/hardware/wifi/common 2 44fb0463d3472a4652918312515607dca49fce56
	gen_pkg_host "$AIDL_GEN" android/hardware/wifi 3 3b3e31a62743eb034a5332d3bea9839eef301be1
	gen_pkg_host "$AIDL_GEN" android/hardware/wifi/supplicant 4 b6b6f91847316363ec67aa204f584aa141692277
	gen_pkg_host "$AIDL_GEN" android/hardware/wifi/hostapd 3 fb2f4630a3d927bb12642fc2fc2b85307963dbc5
	gen_pkg_host "$AIDL_GEN" android/hardware/common/fmq 1
	gen_pkg_host "$AIDL_GEN" android/hardware/camera/common 1 d1a423213d80e15de2b10e54d908ac5c29644fef
	gen_pkg_host "$AIDL_GEN" android/hardware/camera/metadata 1 070719d32c4dd88360ee5ccc25f70280374a0a89
	gen_pkg_host "$AIDL_GEN" android/hardware/camera/device 1 ef5889d8da1473ff5dfc481b9ce32a3f173ea048
	gen_pkg_host "$AIDL_GEN" android/hardware/camera/provider 1 5904a53ea55472ca9b45b731cb148c65d1090ba5
	gen_pkg_host "$AIDL_GEN" android/hardware/media/bufferpool2 2 c12818c51418fbfc76f1b81eba6678d75cf526c1
	gen_pkg_host "$AIDL_GEN" android/hardware/media/c2 1 d4c3897135ef9475dee2021ac39a41ae79c7690e
	gen_pkg_host "$AIDL_GEN" android/media/audio/common 4 af71e6ae2c6861fc2b09bb477e7285e6777cd41c
	gen_pkg_host "$AIDL_GEN" android/media/audio/eraser 1 d0f24b98624bc07be92c5dc38302f967c522ff14
	gen_pkg_host "$AIDL_GEN" android/hardware/audio/common 4 0ee71d2de1a8f272238a96f6da793744e6dd3e60
	gen_pkg_host "$AIDL_GEN" android/hardware/bluetooth/audio 5 3ac4a1539dc76abf25f2ade699ee17ba036d7729
	gen_pkg_host "$AIDL_GEN" android/hardware/audio/core/sounddose 3 afe48eb8c7a7bb735723924a74ed31e0368f57bd
	gen_pkg_host "$AIDL_GEN" android/hardware/audio/effect 3 bfeb16c941085370dc6b68bcd7aec2dbb9435f49
	gen_pkg_host "$AIDL_GEN" android/hardware/audio/core 3 eb5f1f5af402830af56b50eb66bdd60fd8cc774e

	gen_pkg_host "$AIDL_HWC3" android/hardware/common 2 c32ddfdeb69c6e4a8a45519e6f9a39c4b66fd99f
	gen_pkg_host "$AIDL_HWC3" android/hardware/drm 1
	gen_pkg_host "$AIDL_HWC3" android/hardware/graphics/common 7
	gen_pkg_host "$AIDL_HWC3" android/hardware/graphics/composer3 4 aba56b3f763c2762a7929fe39b8c6b386b0ccb94
else
	printf 'Host SDK aidl (%s) lacks --lang=ndk; probing aospless container...\n' "${HOST_AIDL:-none}"
	HOST_UID="$(id -u)"
	HOST_GID="$(id -g)"
	docker run --rm \
		-v "$DEV_DIR/hardware/aidl:/work/aidl:ro" \
		-v "$AIDL_GEN:/work/gen" \
		"$AOSPLESS_IMAGE" \
		bash -lc '
			set -euo pipefail
			AIDL_BIN="$(command -v aidl || find / -xdev \( -name aidl -o -name aidl-cpp \) -type f -executable 2>/dev/null | head -n 1 || true)"
			if [ -z "$AIDL_BIN" ]; then
				echo "ERROR: aidl binary not found inside aospless container or host SDK (--lang=ndk)" >&2
				echo "Container /aospless_arm64 contents:" >&2
				find /aospless_arm64 -maxdepth 3 >&2 || true
				exit 1
			fi
			echo "Using container AIDL compiler: $AIDL_BIN"
			MIN_SDK_FLAG=""
			if "$AIDL_BIN" --help 2>&1 | grep -q -- "--min_sdk_version"; then
				MIN_SDK_FLAG="--min_sdk_version=35"
			fi
			gen_pkg() {
				local pkg="$1"
				local ver="$2"
				mapfile -t files < <(find "/work/aidl/$pkg" -maxdepth 1 -name "*.aidl" | sort)
				[ "${#files[@]}" -gt 0 ] || { echo "No .aidl files in $pkg" >&2; exit 1; }
				"$AIDL_BIN" \
					--lang=ndk \
					--structured \
					--stability=vintf \
					--version="$ver" \
					${MIN_SDK_FLAG:+$MIN_SDK_FLAG} \
					-I/work/aidl \
					-h /work/gen/include \
					-o /work/gen/src \
					"${files[@]}"
			}
			gen_pkg android/hardware/common 2
			gen_pkg android/hardware/graphics/common 5
			gen_pkg android/hardware/graphics/allocator 2
			gen_pkg android/hardware/security/secureclock 1
			gen_pkg android/hardware/security/sharedsecret 1
			gen_pkg android/hardware/security/keymint 4
			gen_pkg android/hardware/gatekeeper 1
			gen_pkg android/hardware/health 3
			gen_pkg android/hardware/light 2
			gen_pkg android/hardware/bluetooth 1
			gen_pkg android/hardware/sensors 3
			gen_pkg android/hardware/media/bufferpool2 2
			gen_pkg android/hardware/media/c2 1
			gen_pkg android/hardware/wifi/common 2
			gen_pkg android/hardware/wifi 3
			gen_pkg android/hardware/wifi/supplicant 4
			gen_pkg android/hardware/wifi/hostapd 3
			gen_pkg android/hardware/common/fmq 1
			gen_pkg android/hardware/camera/common 1
			gen_pkg android/hardware/camera/metadata 1
			gen_pkg android/hardware/camera/device 1
			gen_pkg android/hardware/camera/provider 1
			gen_pkg android/media/audio/common 4
			gen_pkg android/media/audio/eraser 1
			gen_pkg android/hardware/audio/common 4
			gen_pkg android/hardware/bluetooth/audio 5
			gen_pkg android/hardware/audio/core/sounddose 3
			gen_pkg android/hardware/audio/effect 3
			gen_pkg android/hardware/audio/core 3
			chown -R '"${HOST_UID}:${HOST_GID}"' /work/gen
		'
fi

find "$AIDL_GEN/src" -name '*.cpp' | sort | wc -l | xargs -I{} printf 'Generated %s AIDL NDK .cpp translation units\n' "{}"

# Extract header-only C++ libbinder_ndk headers (binder_interface_utils.h, etc.) from aospless A16 container
HOST_UID="${HOST_UID:-$(id -u)}"
HOST_GID="${HOST_GID:-$(id -g)}"
AOSPLESS_INC="$LAYER_DIR/aospless-inc"
rm -rf "$AOSPLESS_INC"
mkdir -p "$AOSPLESS_INC/android"
docker run --rm \
	-v "$AOSPLESS_INC:/work/inc" \
	"$AOSPLESS_IMAGE" \
	bash -lc '
		set -euo pipefail
		found_any=0
		while IFS= read -r hf; do
			[ -n "$hf" ] || continue
			cp -f "$hf" /work/inc/android/
			found_any=1
		done < <(find /aospless* /usr -xdev -name "binder_*.h" -type f 2>/dev/null | sort)
		[ "$found_any" -eq 1 ] || { echo "ERROR: binder_*.h headers not found in aospless container" >&2; exit 1; }
		echo "Staged C++ libbinder_ndk headers:"
		ls -1 /work/inc/android/
		chown -R '"${HOST_UID}:${HOST_GID}"' /work/inc
	'

# Build static LL-NDK binder shim archive (only resolves symbols missing from NDK stub)
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-c "$DEV_DIR/hardware/common/w737_binder_shim.cpp" \
	-o "$WORK_DIR/w737_binder_shim.o"
"$AR" rcs "$LAYER_DIR/libw737_binder_shim.a" "$WORK_DIR/w737_binder_shim.o"

# Precompile generated AIDL stubs into static archives (without -Werror on external codegen)
build_aidl_lib() {
	local out_a="$1"
	local obj_dir="$2"
	shift 2
	mkdir -p "$obj_dir"
	local objs=()
	local pids=()
	local src obj pid
	for src in "$@"; do
		obj="$obj_dir/$(basename "$src" .cpp)_$((${#objs[@]})).o"
		"$CXX64" -std=c++20 -O2 -Wall -Wno-unused-parameter -fPIE \
			-I"$DEV_DIR/hardware/include" \
			-I"$AOSPLESS_INC" \
			-I"$AIDL_GEN/include" \
			-c "$src" -o "$obj" &
		pids+=("$!")
		objs+=("$obj")
		if [ "${#pids[@]}" -ge "$NPROC" ]; then
			for pid in "${pids[@]}"; do
				wait "$pid"
			done
			pids=()
		fi
	done
	for pid in "${pids[@]}"; do
		wait "$pid"
	done
	"$AR" rcs "$out_a" "${objs[@]}"
}

COMMON_AIDL_SRCS=()
while IFS= read -r f; do COMMON_AIDL_SRCS+=("$f"); done < <(find "$AIDL_GEN/src/android/hardware/common" -name '*.cpp' | sort)
KEYMINT_AIDL_SRCS=()
while IFS= read -r f; do KEYMINT_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/security/secureclock" \
	"$AIDL_GEN/src/android/hardware/security/sharedsecret" \
	"$AIDL_GEN/src/android/hardware/security/keymint" \
	"$AIDL_GEN/src/android/hardware/gatekeeper" \
	-name '*.cpp' | sort)
GRAPHICS_AIDL_SRCS=()
while IFS= read -r f; do GRAPHICS_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/graphics/common" \
	"$AIDL_GEN/src/android/hardware/graphics/allocator" \
	-name '*.cpp' | sort)
HEALTH_AIDL_SRCS=()
while IFS= read -r f; do HEALTH_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/health" \
	-name '*.cpp' | sort)
LIGHT_AIDL_SRCS=()
while IFS= read -r f; do LIGHT_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/light" \
	-name '*.cpp' | sort)
BLUETOOTH_AIDL_SRCS=()
while IFS= read -r f; do BLUETOOTH_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/bluetooth" \
	-maxdepth 1 -name '*.cpp' | sort)
# android/hardware/common includes common/fmq
SENSORS_AIDL_SRCS=()
while IFS= read -r f; do SENSORS_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/common" \
	"$AIDL_GEN/src/android/hardware/sensors" \
	-name '*.cpp' | sort)
CODEC2_AIDL_SRCS=()
while IFS= read -r f; do CODEC2_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/common" \
	"$AIDL_GEN/src/android/hardware/media" \
	-name '*.cpp' | sort)
AUDIO_AIDL_SRCS=()
while IFS= read -r f; do AUDIO_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/common" \
	"$AIDL_GEN/src/android/media/audio/common" \
	"$AIDL_GEN/src/android/media/audio/eraser" \
	"$AIDL_GEN/src/android/hardware/audio" \
	"$AIDL_GEN/src/android/hardware/bluetooth/audio" \
	-name '*.cpp' | sort)
CAMERA_AIDL_SRCS=()
while IFS= read -r f; do CAMERA_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/common" \
	"$AIDL_GEN/src/android/hardware/graphics/common" \
	"$AIDL_GEN/src/android/hardware/camera" \
	-name '*.cpp' | sort)
WIFI_AIDL_SRCS=()
while IFS= read -r f; do WIFI_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/wifi" \
	-name '*.cpp' | sort)

build_aidl_lib "$LAYER_DIR/libw737_keymint_aidl.a" "$WORK_DIR/obj-km-aidl" "${KEYMINT_AIDL_SRCS[@]}"
build_aidl_lib "$LAYER_DIR/libw737_gfx_aidl.a" "$WORK_DIR/obj-gfx-aidl" "${COMMON_AIDL_SRCS[@]}" "${GRAPHICS_AIDL_SRCS[@]}"
build_aidl_lib "$LAYER_DIR/libw737_health_aidl.a" "$WORK_DIR/obj-health-aidl" "${HEALTH_AIDL_SRCS[@]}"
build_aidl_lib "$LAYER_DIR/libw737_light_aidl.a" "$WORK_DIR/obj-light-aidl" "${LIGHT_AIDL_SRCS[@]}"
build_aidl_lib "$LAYER_DIR/libw737_bluetooth_aidl.a" "$WORK_DIR/obj-bluetooth-aidl" "${BLUETOOTH_AIDL_SRCS[@]}"
build_aidl_lib "$LAYER_DIR/libw737_sensors_aidl.a" "$WORK_DIR/obj-sensors-aidl" "${SENSORS_AIDL_SRCS[@]}"
build_aidl_lib "$LAYER_DIR/libw737_codec2_aidl.a" "$WORK_DIR/obj-codec2-aidl" "${CODEC2_AIDL_SRCS[@]}"
build_aidl_lib "$LAYER_DIR/libw737_audio_aidl.a" "$WORK_DIR/obj-audio-aidl" "${AUDIO_AIDL_SRCS[@]}"
build_aidl_lib "$LAYER_DIR/libw737_camera_aidl.a" "$WORK_DIR/obj-camera-aidl" "${CAMERA_AIDL_SRCS[@]}"
build_aidl_lib "$LAYER_DIR/libw737_wifi_aidl.a" "$WORK_DIR/obj-wifi-aidl" "${WIFI_AIDL_SRCS[@]}"

# Vendor runtime shims for drm_hwcomposer HWC3 (AOSP std::__1 ABI)
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIC -shared -static-libstdc++ \
	-Wl,-soname,libcutils.so -Wl,--as-needed \
	"$DEV_DIR/hardware/compat/w737_cutils.cpp" \
	-o "$STAGE_DIR/lib64/libcutils.so"
strip_and_fix_soname "$STAGE_DIR/lib64/libcutils.so" "libcutils.so"
normalize_needed_versions "$STAGE_DIR/lib64/libcutils.so"

HWC3_COMPAT_OUT="$WORK_DIR/hwc3-compat-out"
rm -rf "$HWC3_COMPAT_OUT"
mkdir -p "$HWC3_COMPAT_OUT"
HOST_UID="${HOST_UID:-$(id -u)}"
HOST_GID="${HOST_GID:-$(id -g)}"
docker run --rm \
	-v "$DEV_DIR/hardware:/work/hw:ro" \
	-v "$AIDL_HWC3:/work/hwc3-aidl:ro" \
	-v "$STAGE_DIR/lib64/libcutils.so:/work/libcutils.so:ro" \
	-v "$HWC3_COMPAT_OUT:/work/out" \
	"$AOSPLESS_IMAGE" \
	bash -lc '
		set -euo pipefail
		echo "=== Inspecting /aospless_arm64 objects & link_args ==="
		ls -la /aospless_arm64/objs /aospless_arm64/toolchain_wrapper || true

		resolve_so() {
			local want="$1"
			local cand soname
			# 1. Exact filename or versioned .so match (exclude .toc)
			for cand in $(find /aospless_arm64 -xdev \( -name "$want" -o -name "${want}.*" \) ! -name "*.toc" \( -type f -o -type l \) 2>/dev/null | sort); do
				echo "$cand"
				return 0
			done
			# 2. DT_SONAME match across all ELF .so files in /aospless_arm64
			while IFS= read -r cand; do
				[ -n "$cand" ] || continue
				soname="$(readelf -d "$cand" 2>/dev/null | sed -n "s/.*Library soname: \[\(.*\)\]/\1/p" | head -n1 || true)"
				if [ "$soname" = "$want" ]; then
					echo "$cand"
					return 0
				fi
			done < <(find /aospless_arm64 -xdev \( -name "*.so" -o -name "*.so.*" \) ! -name "*.toc" \( -type f -o -type l \) 2>/dev/null | sort)
			return 1
		}

		CXX="$(cat /aospless_arm64/toolchain_wrapper/sharedlib.cxx)"
		if ! command -v "$CXX" >/dev/null 2>&1; then
			CXX="$(command -v clang++ || command -v clang++-19 || true)"
		fi
		[ -n "$CXX" ] || { echo "ERROR: C++ compiler not found in aospless container" >&2; exit 1; }

		CPPFLAGS="$(cat /aospless_arm64/toolchain_wrapper/sharedlib.cppflags)"
		CPPFLAGS="${CPPFLAGS//\[BASE_DIR\]/\/aospless_arm64}"
		RAW_LINK="$(cat /aospless_arm64/toolchain_wrapper/sharedlib.link_args)"
		RAW_LINK="${RAW_LINK//\[BASE_DIR\]/\/aospless_arm64}"

		echo "sharedlib.link_args tokens matching .so:"
		for tok in $RAW_LINK; do
			case "$tok" in
			*.so | *.so.*) echo "  link_arg: $tok" ;;
			esac
		done

		BASE_LINK=""
		for tok in $RAW_LINK; do
			case "$tok" in
			*.so | *.so.*) ;;
			*) BASE_LINK="$BASE_LINK $tok" ;;
			esac
		done

		LIBCPP_SRC="$(resolve_so libc++.so || true)"
		[ -n "$LIBCPP_SRC" ] && [ -f "$LIBCPP_SRC" ] || { echo "ERROR: libc++.so not found anywhere in /aospless_arm64" >&2; find /aospless_arm64 -maxdepth 3 >&2; exit 1; }
		LIBC_SRC="$(resolve_so libc.so || true)"
		LIBM_SRC="$(resolve_so libm.so || true)"
		LIBDL_SRC="$(resolve_so libdl.so || true)"
		LIBLOG_SRC="$(resolve_so liblog.so || true)"
		LIBBINDER_NDK_SRC="$(resolve_so libbinder_ndk.so || true)"
		echo "Resolved AOSP libs:"
		echo "  libc++.so       = $LIBCPP_SRC"
		echo "  libc.so         = ${LIBC_SRC:-MISSING}"
		echo "  libm.so         = ${LIBM_SRC:-MISSING}"
		echo "  libdl.so        = ${LIBDL_SRC:-none}"
		echo "  liblog.so       = ${LIBLOG_SRC:-MISSING}"
		echo "  libbinder_ndk   = ${LIBBINDER_NDK_SRC:-MISSING}"
		[ -f "$LIBC_SRC" ] && [ -f "$LIBM_SRC" ] && [ -f "$LIBLOG_SRC" ] && [ -f "$LIBBINDER_NDK_SRC" ] || { echo "ERROR: missing required AOSP link lib" >&2; exit 1; }

		TEXT_HEX="$(readelf -S -W "$LIBCPP_SRC" 2>/dev/null | awk "\$2 == \".text\" {print \$6}" | head -n1 || true)"
		TEXT_SZ="$((16#${TEXT_HEX:-0}))"
		echo "Resolved $LIBCPP_SRC .text size = $TEXT_SZ bytes"
		nm -D --defined-only "$LIBCPP_SRC" >/tmp/libcpp.syms
		if [ "$TEXT_SZ" -le 0 ] || ! grep -q "_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED2Ev" /tmp/libcpp.syms; then
			echo "ERROR: $LIBCPP_SRC appears to be a stub rather than a real AOSP libc++.so" >&2
			head -n 30 /tmp/libcpp.syms >&2 || true
			exit 1
		fi
		cp -f "$LIBCPP_SRC" /work/out/libc++.so

		# shellcheck disable=SC2086
		$CXX $CPPFLAGS -std=gnu++23 -O2 -Wall -Wextra -Werror -fPIC \
			-c /work/hw/compat/w737_hwc3_base.cpp -o /tmp/w737_hwc3_base.o
		# shellcheck disable=SC2086
		$CXX -shared -fPIC -Wl,--as-needed -Wl,-soname,libbase.so \
			/tmp/w737_hwc3_base.o \
			$BASE_LINK \
			"$LIBCPP_SRC" \
			"$LIBC_SRC" \
			"$LIBM_SRC" \
			${LIBDL_SRC:+"$LIBDL_SRC"} \
			-o /work/out/libbase.so

		# shellcheck disable=SC2086
		$CXX $CPPFLAGS -I/work/hw/gralloc -I/work/hwc3-aidl/include \
			-std=gnu++23 -O2 -Wall -Wextra -Werror -fPIC \
			-c /work/hw/compat/w737_hwc3_ui.cpp -o /tmp/w737_hwc3_ui.o
		# shellcheck disable=SC2086
		$CXX $CPPFLAGS -std=gnu++23 -O2 -fPIC \
			-c /work/hw/compat/ColorSpace.cpp -o /tmp/ColorSpace.o
		# shellcheck disable=SC2086
		$CXX -shared -fPIC -Wl,--as-needed -Wl,-soname,libui.so \
			/tmp/w737_hwc3_ui.o /tmp/ColorSpace.o \
			$BASE_LINK \
			/work/libcutils.so \
			"$LIBLOG_SRC" \
			"$LIBCPP_SRC" \
			"$LIBC_SRC" \
			"$LIBM_SRC" \
			${LIBDL_SRC:+"$LIBDL_SRC"} \
			-o /work/out/libui.so

		mkdir -p /tmp/c3-objs
		C3_OBJS=()
		pids=()
		idx=0
		while IFS= read -r src; do
			obj="/tmp/c3-objs/u_${idx}.o"
			# shellcheck disable=SC2086
			$CXX $CPPFLAGS -I/work/hwc3-aidl/include -std=gnu++23 -O2 -Wall -Wno-unused-parameter -fPIC \
				-c "$src" -o "$obj" &
			pids+=("$!")
			C3_OBJS+=("$obj")
			idx=$((idx + 1))
			if [ "${#pids[@]}" -ge "$(nproc)" ]; then
				for pid in "${pids[@]}"; do wait "$pid"; done
				pids=()
			fi
		done < <(find /work/hwc3-aidl/src -name "*.cpp" | sort)
		for pid in "${pids[@]}"; do wait "$pid"; done
		echo "Compiled ${#C3_OBJS[@]} composer3-V4-ndk translation units"
		# shellcheck disable=SC2086
		$CXX -shared -fPIC -Wl,--as-needed -Wl,-soname,android.hardware.graphics.composer3-V4-ndk.so \
			"${C3_OBJS[@]}" \
			$BASE_LINK \
			"$LIBBINDER_NDK_SRC" \
			"$LIBCPP_SRC" \
			"$LIBC_SRC" \
			"$LIBM_SRC" \
			${LIBDL_SRC:+"$LIBDL_SRC"} \
			-o /work/out/android.hardware.graphics.composer3-V4-ndk.so

		for s in libc++.so libbase.so libui.so android.hardware.graphics.composer3-V4-ndk.so; do
			echo "=== /work/out/$s DT_NEEDED ==="
			readelf -d "/work/out/$s" | grep -E "NEEDED|SONAME" || true
		done
		chown -R '"${HOST_UID}:${HOST_GID}"' /work/out
	'

for clib in libc++.so libbase.so libui.so android.hardware.graphics.composer3-V4-ndk.so; do
	[ -f "$HWC3_COMPAT_OUT/$clib" ] || die "Missing built HWC3 compat library: $clib"
	install -m 0644 "$HWC3_COMPAT_OUT/$clib" "$STAGE_DIR/lib64/$clib"
	strip_and_fix_soname "$STAGE_DIR/lib64/$clib" "$clib"
	normalize_needed_versions "$STAGE_DIR/lib64/$clib"
done

# Only the generated headers are needed after this point.
rm -rf "$AIDL_GEN/src"
