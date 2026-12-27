#!/usr/bin/env bash
# build-vendor-components.sh - Assemble the Android 16 vendor userspace for W737: overlay the
# two prebuilt layers, then compile the W737 HALs and wpa_supplicant, which are never cached.
#   - thirdparty layer (build-vendor-thirdparty.sh): zlib, libdrm, Mesa, drm_hwcomposer,
#     libcamera, qrtr/rmtfs/tqftpserv, hexagonrpc, OpenSSL
#   - aidl layer (build-vendor-aidl.sh): AIDL NDK stubs, binder shim, HWC3 compat libraries
#
# Usage:
#   bash tools/phase2a/build-vendor-components.sh <NDK_ROOT> <API_LEVEL> <SOURCES_DIR> <STAGE_DIR> <WORK_DIR>

set -euo pipefail
export LC_ALL=C

# shellcheck source=vendor-env.sh
. "$(dirname -- "${BASH_SOURCE[0]}")/vendor-env.sh"

[ "$#" -eq 5 ] || die "expected 5 arguments, got $#"
set_toolchain "$1" "$2"
SOURCES_DIR="$3"
STAGE_DIR="$4"
WORK_DIR="$5"
[ -d "$SOURCES_DIR" ] || die "SOURCES_DIR not found: $SOURCES_DIR"
[ -d "$STAGE_DIR" ] || die "STAGE_DIR not found: $STAGE_DIR"
[ -d "$WORK_DIR" ] || die "WORK_DIR not found: $WORK_DIR"
require_tools g++ gcc make patch patchelf tar

for layer in thirdparty aidl; do
	bash "$SCRIPT_DIR/build-vendor-layer.sh" ensure "$layer"
	cp -a "$LAYERS_DIR/$layer/stage/." "$STAGE_DIR/"
done

# build-wpa-supplicant.sh and the HAL commands below look these up in WORK_DIR.
CROSS_PREFIX="$WORK_DIR/cross-prefix"
AIDL_GEN="$WORK_DIR/aidl-gen"
AOSPLESS_INC="$WORK_DIR/aospless-inc"
ln -s "$LAYERS_DIR/thirdparty/prefix" "$CROSS_PREFIX"
ln -s "$LAYERS_DIR/aidl/aidl-gen" "$AIDL_GEN"
ln -s "$LAYERS_DIR/aidl/aospless-inc" "$AOSPLESS_INC"
ln -s "$LAYERS_DIR"/aidl/libw737_*.a "$WORK_DIR/"

printf '=== [components] Compiling W737 HALs ===\n'

# 8a. Software AIDL KeyMint V4 + SecureClock V1 + SharedSecret V1 + Gatekeeper V1
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	-I"$CROSS_PREFIX/include" \
	"$DEV_DIR/hardware/keymint/w737_keymint_service.cpp" \
	"$WORK_DIR/libw737_keymint_aidl.a" \
	"$CROSS_PREFIX/lib/libcrypto.a" \
	-lbinder_ndk \
	"$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl \
	-o "$STAGE_DIR/bin/hw/android.hardware.security.keymint-service.w737"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/android.hardware.security.keymint-service.w737" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/android.hardware.security.keymint-service.w737"

# 8b0. Test of the gralloc handle, allocation code, mapper and libhardware module in one program. On this host a memfd
# stands in for the DMA-BUF and failures are injected; needs Clang for the _Nonnull AIDL headers.
HOST_CLANG="$(command -v clang++-18 || command -v clang++ || true)"
[ -n "$HOST_CLANG" ] || die "clang++ not found (needed for the gralloc host test)"
mkdir -p "$WORK_DIR/host-ndk"
ln -s "$NDK_BIN/../sysroot/usr/include/android" "$WORK_DIR/host-ndk/android"
GRALLOC_TEST_INC=(
	-isystem "$DEV_DIR/hardware/include"
	-isystem "$AOSPLESS_INC"
	-isystem "$AIDL_GEN/include"
)
GRALLOC_WRAP=(-DW737_FAULTS)
for sym in memfd_create ftruncate64 fallocate64 mmap64 fstat64 fcntl64 malloc; do
	GRALLOC_WRAP+=("-Wl,--wrap=$sym")
done
for sanitizer in address,undefined thread; do
	"$HOST_CLANG" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread -D_FILE_OFFSET_BITS=64 \
		-fsanitize="$sanitizer" -fno-sanitize-recover=all \
		-include "$DEV_DIR/hardware/gralloc/w737_host_ndk.h" \
		"${GRALLOC_TEST_INC[@]}" -idirafter "$WORK_DIR/host-ndk" "${GRALLOC_WRAP[@]}" \
		"$DEV_DIR/hardware/gralloc/w737_gralloc_test.cpp" -o "$WORK_DIR/host-gralloc-test-${sanitizer%%,*}"
done
"$WORK_DIR/host-gralloc-test-address" --memfd 1000
setarch "$(uname -m)" -R "$WORK_DIR/host-gralloc-test-thread" --memfd 100
# The same for the QEMU smoke test, with the real DMA-BUF heap. Static: the stub system.img there has
# no Android linker. Never staged into vendor.img.
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -static \
	"${GRALLOC_TEST_INC[@]}" \
	"$DEV_DIR/hardware/gralloc/w737_gralloc_test.cpp" -ldl -o "$WORK_DIR/w737-gralloc-test"
"$STRIP" "$WORK_DIR/w737-gralloc-test"

# 8b. Native AIDL Graphics Allocator V2 Service
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	"$DEV_DIR/hardware/gralloc/w737_allocator_service.cpp" \
	"$WORK_DIR/libw737_gfx_aidl.a" \
	-lbinder_ndk \
	"$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl \
	-o "$STAGE_DIR/bin/hw/android.hardware.graphics.allocator-service.w737"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/android.hardware.graphics.allocator-service.w737" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/android.hardware.graphics.allocator-service.w737"

# 8b2. Native AIDL Health V3 & Lights V2 Services
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	"$DEV_DIR/hardware/health/w737_health_service.cpp" \
	"$WORK_DIR/libw737_health_aidl.a" \
	-lbinder_ndk \
	"$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl \
	-o "$STAGE_DIR/bin/hw/android.hardware.health-service.w737"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/android.hardware.health-service.w737" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/android.hardware.health-service.w737"

"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	"$DEV_DIR/hardware/light/w737_lights_aidl_service.cpp" \
	"$WORK_DIR/libw737_light_aidl.a" \
	-lbinder_ndk \
	"$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl \
	-o "$STAGE_DIR/bin/hw/android.hardware.lights-aidl-service.w737"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/android.hardware.lights-aidl-service.w737" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/android.hardware.lights-aidl-service.w737"

# 8b2a. Double tap to wake (evdev in, uinput out; no AIDL)
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	"$DEV_DIR/hardware/input/w737_dt2w_service.cpp" \
	-llog \
	-o "$STAGE_DIR/bin/hw/w737-dt2w-service"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/w737-dt2w-service" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/w737-dt2w-service"

# 8b2a1. The side button of the pen as an eraser (evdev in, uinput out; no AIDL)
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	"$DEV_DIR/hardware/input/w737_pen_service.cpp" \
	-llog \
	-o "$STAGE_DIR/bin/hw/w737-pen-service"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/w737-pen-service" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/w737-pen-service"

# 8b2a1b. GPS test for outdoors (QMI over QRTR; no AIDL)
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	"$DEV_DIR/hardware/gnss/w737_gps_probe.cpp" \
	-llog \
	-o "$STAGE_DIR/bin/hw/w737-gps-probe"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/w737-gps-probe" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/w737-gps-probe"

# 8b2a2. Deep sleep policy (lets go of the wake lock that init takes; no AIDL)
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	"$DEV_DIR/hardware/power/w737_sleep_service.cpp" \
	-llog \
	-o "$STAGE_DIR/bin/hw/w737-sleep-service"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/w737-sleep-service" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/w737-sleep-service"

# 8b2b. Native AIDL Bluetooth HCI V1 Service
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	"$DEV_DIR/hardware/bluetooth/w737_bluetooth_service.cpp" \
	"$WORK_DIR/libw737_bluetooth_aidl.a" \
	-lbinder_ndk \
	"$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl \
	-o "$STAGE_DIR/bin/hw/android.hardware.bluetooth-service.w737"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/android.hardware.bluetooth-service.w737" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/android.hardware.bluetooth-service.w737"

# 8b2c. Native AIDL Sensors V3 Service
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	"$DEV_DIR/hardware/sensors/w737_sensors_service.cpp" \
	"$WORK_DIR/libw737_sensors_aidl.a" \
	-lbinder_ndk \
	"$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl \
	-o "$STAGE_DIR/bin/hw/android.hardware.sensors-service.w737"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/android.hardware.sensors-service.w737" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/android.hardware.sensors-service.w737"

# 8b2c2. Native AIDL Wi-Fi V3 Service (interface bookkeeping; the radio belongs to ath10k and wpa_supplicant)
# char16_t in IWifiStaIface pulls in the deprecated std::wstring_convert of binder_to_string.h, as for audio below.
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -fPIE -pie -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	"$DEV_DIR/hardware/wifi/w737_wifi_service.cpp" \
	"$WORK_DIR/libw737_wifi_aidl.a" \
	-lbinder_ndk \
	"$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl \
	-o "$STAGE_DIR/bin/hw/android.hardware.wifi-service.w737"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/android.hardware.wifi-service.w737" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/android.hardware.wifi-service.w737"

# 8b2d. Native AIDL Codec2 V1 Service (Venus hardware video decoders)
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	-isystem "$DEV_DIR/hardware/codec2/aosp_c2_headers" \
	"$DEV_DIR/hardware/codec2/w737_codec2_service.cpp" \
	"$WORK_DIR/libw737_codec2_aidl.a" \
	-lbinder_ndk \
	"$WORK_DIR/libw737_binder_shim.a" \
	-lnativewindow -llog -ldl \
	-o "$STAGE_DIR/bin/hw/android.hardware.media.c2-service.w737"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/android.hardware.media.c2-service.w737" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/android.hardware.media.c2-service.w737"

# 8b3. Native AIDL Audio Core V3 + Effect V3 Service, with TinyALSA linked in statically
# (the platform's libtinyalsa.so is not visible to vendor processes). Hardware PCMs only: plugins stay
# disabled, but pcm_close() still references snd_card_plugin.c.
extract_tar "$SOURCES_DIR/tinyalsa-2.0.0.tar.gz" "$WORK_DIR/tinyalsa"
patch -d "$WORK_DIR/tinyalsa" -p1 --forward --fuzz=0 <"$SCRIPT_DIR/patches/tinyalsa-2.0.0-pcm-state.patch"
# Run the patched PCM code on the build host against a simulated kernel.
for src in limits pcm snd_card_plugin; do
	gcc -O2 -I"$WORK_DIR/tinyalsa/include" -c "$WORK_DIR/tinyalsa/src/$src.c" -o "$WORK_DIR/tinyalsa/host-$src.o"
done
g++ -std=c++17 -O2 -Wall -Wextra -Werror -I"$WORK_DIR/tinyalsa/include" -I"$WORK_DIR/tinyalsa/src" \
	"$DEV_DIR/hardware/audio/w737_tinyalsa_pcm_test.cpp" "$WORK_DIR"/tinyalsa/host-{limits,pcm,snd_card_plugin}.o \
	-ldl -o "$WORK_DIR/host-tinyalsa-pcm-test"
"$WORK_DIR/host-tinyalsa-pcm-test"
TINYALSA_OBJS=()
for src in limits mixer mixer_hw pcm pcm_hw snd_card_plugin; do
	"$CC64" -O2 -Wall -fPIE -I"$WORK_DIR/tinyalsa/include" \
		-c "$WORK_DIR/tinyalsa/src/$src.c" -o "$WORK_DIR/tinyalsa/$src.o"
	TINYALSA_OBJS+=("$WORK_DIR/tinyalsa/$src.o")
done
"$AR" rcs "$WORK_DIR/libtinyalsa.a" "${TINYALSA_OBJS[@]}"
# binder_to_string.h of AOSP uses std::wstring_convert, which C++17 deprecates; the Bluetooth audio types need it.
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -fPIE -pie -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	-I"$WORK_DIR/tinyalsa/include" \
	"$DEV_DIR/hardware/audio/w737_audio_service.cpp" \
	"$WORK_DIR/libw737_audio_aidl.a" \
	"$WORK_DIR/libtinyalsa.a" \
	-lbinder_ndk \
	"$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl \
	-o "$STAGE_DIR/bin/hw/android.hardware.audio-service.w737"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/android.hardware.audio-service.w737" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/android.hardware.audio-service.w737"

# 8b3b. Native AIDL camera provider V1 on libcamera. Its pure parts are tested on this host first. The service uses
# the same shared C++ runtime as libcamera.so, because C++ objects cross between the two.
# No -L to the stage: the libc++.so there is the one of AOSP (std::__1) and would be taken instead of the NDK's.
CAMERA_META="$WORK_DIR/camera_metadata"
cp -a "$CROSS_PREFIX/share/camera_metadata" "$CAMERA_META"
patch -d "$CAMERA_META" -p1 --forward --fuzz=0 <"$SCRIPT_DIR/patches/camera_metadata-newer-tags.patch"
for cc in gcc "$CC64"; do
	"$cc" -O2 -fPIC -w -I"$CAMERA_META" -c "$CAMERA_META/camera_metadata.c" \
		-o "$WORK_DIR/camera_metadata-$(basename "$cc").o"
done
g++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-isystem "$CAMERA_META" \
	"$DEV_DIR/hardware/camera/w737_camera_test.cpp" "$WORK_DIR/camera_metadata-gcc.o" \
	-o "$WORK_DIR/host-camera-test"
"$WORK_DIR/host-camera-test"
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations -fPIE -pie \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	-isystem "$CAMERA_META" \
	-isystem "$CROSS_PREFIX/include/libcamera" \
	-isystem "$CROSS_PREFIX/include" \
	"$DEV_DIR/hardware/camera/w737_camera_service.cpp" \
	"$WORK_DIR/camera_metadata-$(basename "$CC64").o" \
	"$WORK_DIR/libw737_camera_aidl.a" \
	"$CROSS_PREFIX/lib/libyuv.a" \
	"$CROSS_PREFIX/lib/libjpeg.a" \
	"$STAGE_DIR/lib64/libcamera.so" "$STAGE_DIR/lib64/libcamera-base.so" -Wl,--allow-shlib-undefined \
	-lbinder_ndk \
	"$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl -lm \
	-o "$STAGE_DIR/bin/hw/android.hardware.camera.provider-service.w737"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/android.hardware.camera.provider-service.w737" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/android.hardware.camera.provider-service.w737"

# 8b4. wpa_supplicant with the AIDL ISupplicant V4 control interface
bash "$SCRIPT_DIR/build-wpa-supplicant.sh" "$NDK_BIN" "$API_LEVEL" "$SOURCES_DIR" "$STAGE_DIR" "$WORK_DIR"

# 8c. Native Stable-C IMapper V5 SP-HAL (64-bit & 32-bit, zero binder/cutils deps)
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIC -shared -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	"$DEV_DIR/hardware/gralloc/w737_mapper_v5.cpp" \
	-llog \
	-o "$STAGE_DIR/lib64/hw/mapper.w737.so"
strip_and_fix_soname "$STAGE_DIR/lib64/hw/mapper.w737.so" "mapper.w737.so"
normalize_needed_versions "$STAGE_DIR/lib64/hw/mapper.w737.so"

"$CXX32" -std=c++20 -O2 -Wall -Wextra -Werror -fPIC -shared -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	"$DEV_DIR/hardware/gralloc/w737_mapper_v5.cpp" \
	-llog \
	-o "$STAGE_DIR/lib/hw/mapper.w737.so"
strip_and_fix_soname "$STAGE_DIR/lib/hw/mapper.w737.so" "mapper.w737.so"
normalize_needed_versions "$STAGE_DIR/lib/hw/mapper.w737.so"

# 8d. Vendor runtime shims for Mesa 25.3.6 (sphal); 64-bit libcutils.so comes from the aidl layer
"$CXX32" -std=c++20 -O2 -Wall -Wextra -Werror -fPIC -shared -static-libstdc++ \
	-Wl,-soname,libcutils.so -Wl,--as-needed \
	"$DEV_DIR/hardware/compat/w737_cutils.cpp" \
	-o "$STAGE_DIR/lib/libcutils.so"
strip_and_fix_soname "$STAGE_DIR/lib/libcutils.so" "libcutils.so"
normalize_needed_versions "$STAGE_DIR/lib/libcutils.so"

"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIC -shared -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	-Wl,-soname,libhardware.so -Wl,--as-needed \
	"$DEV_DIR/hardware/compat/w737_hardware.cpp" \
	-ldl \
	-o "$STAGE_DIR/lib64/libhardware.so"
strip_and_fix_soname "$STAGE_DIR/lib64/libhardware.so" "libhardware.so"
normalize_needed_versions "$STAGE_DIR/lib64/libhardware.so"

"$CXX32" -std=c++20 -O2 -Wall -Wextra -Werror -fPIC -shared -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	-Wl,-soname,libhardware.so -Wl,--as-needed \
	"$DEV_DIR/hardware/compat/w737_hardware.cpp" \
	-ldl \
	-o "$STAGE_DIR/lib/libhardware.so"
strip_and_fix_soname "$STAGE_DIR/lib/libhardware.so" "libhardware.so"
normalize_needed_versions "$STAGE_DIR/lib/libhardware.so"

printf 'build-vendor-components: OK\n'
