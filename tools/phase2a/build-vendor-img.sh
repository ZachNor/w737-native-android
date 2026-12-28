#!/usr/bin/env bash
# build-vendor-img.sh - Cross-compile W737 Native Android 16 ARM64/ARM32 HALs,
# Mesa freedreno/turnip, drm_hwcomposer, libcamera HAL v3, qrtr/rmtfs/tqftpserv,
# and hexagonrpcd, then package a 4096-byte block-aligned blob-free vendor.img
# on ubuntu-24.04 (x86_64).
#
# Usage: bash tools/phase2a/build-vendor-img.sh [OUT_DIR]

set -euo pipefail
export LC_ALL=C

# shellcheck source=vendor-env.sh
. "$(dirname -- "${BASH_SOURCE[0]}")/vendor-env.sh"

OUT_DIR="${1:-$REPO_ROOT/out/phase2a-vendor}"
VENDOR_SOURCES_DIR="${VENDOR_SOURCES_DIR:-$REPO_ROOT/build/vendor-sources}"
VENDOR_IMG_SIZE_MB="${VENDOR_IMG_SIZE_MB:-}"

mkdir -p "$OUT_DIR"
WORK="$(mktemp -d "${RUNNER_TEMP:-/tmp}/w737-vendor.XXXXXX")"
trap 'rm -rf -- "$WORK"' EXIT

STAGE="$WORK/vendor"
mkdir -p \
	"$STAGE/bin/hw" \
	"$STAGE/lib/hw" \
	"$STAGE/lib64/egl" \
	"$STAGE/lib64/hw" \
	"$STAGE/lib64/libcamera/ipa" \
	"$STAGE/libexec/libcamera" \
	"$STAGE/etc/init" \
	"$STAGE/etc/permissions" \
	"$STAGE/etc/selinux" \
	"$STAGE/etc/vintf/manifest" \
	"$STAGE/etc/wifi" \
	"$STAGE/etc/camera" \
	"$STAGE/etc/libcamera/ipa/simple" \
	"$STAGE/usr/idc" \
	"$STAGE/overlay" \
	"$STAGE/firmware"

printf '=== [1/8] Locating Android NDK toolchain (x86_64 -> aarch64/arm32 Bionic) ===\n'
find_ndk

printf '=== [2/8] Running host x86_64 C++17 --self-test unit suite on HAL sources ===\n'
g++ -std=c++17 -O2 -Wall -Wextra -Werror "$DEV_DIR/hardware/light/w737_light_service.cpp" -o "$WORK/host-light-test"
g++ -std=c++17 -O2 -Wall -Wextra -Werror "$DEV_DIR/hardware/camera/w737_camera_vcm_ctl.cpp" -o "$WORK/host-vcm-test"
g++ -std=c++17 -O2 -Wall -Wextra -Werror "$DEV_DIR/hardware/audio/w737_volume_groups_test.cpp" -o "$WORK/host-volume-groups-test"
g++ -std=c++17 -O2 -Wall -Wextra -Werror "$DEV_DIR/hardware/audio/w737_playback_test.cpp" -o "$WORK/host-playback-test"
g++ -std=c++17 -O2 -Wall -Wextra -Werror "$DEV_DIR/hardware/audio/w737_output_route_test.cpp" -o "$WORK/host-output-route-test"
g++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread "$DEV_DIR/hardware/audio/w737_capture_test.cpp" -o "$WORK/host-capture-test"
g++ -std=c++17 -O2 -Wall -Wextra -Werror "$DEV_DIR/hardware/health/w737_health_test.cpp" -o "$WORK/host-health-test"
g++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$DEV_DIR/hardware/wifi/w737_wifi_test.cpp" -o "$WORK/host-wifi-test"
g++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$DEV_DIR/hardware/power/w737_sleep_test.cpp" -o "$WORK/host-sleep-test"
g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$DEV_DIR/hardware/input/w737_double_tap_test.cpp" -o "$WORK/host-double-tap-test"
g++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$DEV_DIR/hardware/input/w737_pen_eraser_test.cpp" -o "$WORK/host-pen-eraser-test"
g++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$DEV_DIR/hardware/gnss/w737_gps_test.cpp" -o "$WORK/host-gps-test"
g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	"$DEV_DIR/hardware/composer/w737_flicker_guard_test.cpp" -o "$WORK/host-flicker-guard-test"
# The AOSP Codec2 headers need Clang. They take addresses of members of null objects, which null and object-size report.
HOST_CLANG="$(command -v clang++-18 || command -v clang++ || true)"
[ -n "$HOST_CLANG" ] || die "clang++ not found (needed for the Codec2 host test)"
for sanitizer in address,undefined thread; do
	g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -pthread -fsanitize="$sanitizer" -fno-sanitize-recover=all \
		"$DEV_DIR/hardware/bluetooth/w737_bluetooth_test.cpp" -o "$WORK/host-bluetooth-test-${sanitizer%%,*}"
	g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -pthread -fsanitize="$sanitizer" -fno-sanitize-recover=all \
		"$DEV_DIR/hardware/audio/w737_bt_session_test.cpp" -o "$WORK/host-bt-session-test-${sanitizer%%,*}"
	g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -pthread -fsanitize="$sanitizer" -fno-sanitize-recover=all \
		"$DEV_DIR/hardware/common/w737_sco_test.cpp" -o "$WORK/host-sco-test-${sanitizer%%,*}"
	g++ -std=c++17 -O1 -g -Wall -Wextra -Werror -pthread -fsanitize="$sanitizer" -fno-sanitize-recover=all \
		"$DEV_DIR/hardware/audio/w737_submix_test.cpp" -o "$WORK/host-submix-test-${sanitizer%%,*}"
	g++ -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread -fsanitize="$sanitizer" -fno-sanitize-recover=all \
		"$DEV_DIR/hardware/sensors/w737_sensors_test.cpp" -o "$WORK/host-sensors-test-${sanitizer%%,*}"
	"$HOST_CLANG" -std=c++20 -O1 -g -Wall -Wextra -Werror -pthread \
		-fsanitize="$sanitizer" -fno-sanitize-recover=all -fno-sanitize=null,object-size \
		-isystem "$DEV_DIR/hardware/codec2/aosp_c2_headers" \
		"$DEV_DIR/hardware/codec2/w737_codec2_test.cpp" -o "$WORK/host-codec2-test-${sanitizer%%,*}"
done
"$WORK/host-light-test" --self-test
"$WORK/host-vcm-test" --self-test
"$WORK/host-volume-groups-test"
"$WORK/host-playback-test" "$DEV_DIR/etc/mixer_paths_w737.xml"
"$WORK/host-output-route-test" "$DEV_DIR/etc/mixer_paths_w737.xml"
"$WORK/host-capture-test" "$DEV_DIR/etc/mixer_paths_w737.xml"
"$WORK/host-health-test"
"$WORK/host-double-tap-test"
"$WORK/host-pen-eraser-test"
"$WORK/host-gps-test"
"$WORK/host-flicker-guard-test"
"$WORK/host-wifi-test"
"$WORK/host-sleep-test"
"$WORK/host-bluetooth-test-address" 5
"$WORK/host-bt-session-test-address"
"$WORK/host-sco-test-address"
"$WORK/host-submix-test-address"
"$WORK/host-sensors-test-address"
python3 "$SCRIPT_DIR/gen-venus-vectors.py" --check
"$WORK/host-codec2-test-address"
# ThreadSanitizer cannot run with the address layout randomization of newer kernels.
setarch "$(uname -m)" -R "$WORK/host-bluetooth-test-thread" 5
setarch "$(uname -m)" -R "$WORK/host-bt-session-test-thread"
setarch "$(uname -m)" -R "$WORK/host-sco-test-thread"
setarch "$(uname -m)" -R "$WORK/host-submix-test-thread"
setarch "$(uname -m)" -R "$WORK/host-sensors-test-thread"
setarch "$(uname -m)" -R "$WORK/host-codec2-test-thread"

printf '=== [3/8] Cross-compiling W737 native ARM64/ARM32 Bionic HALs ===\n'
make -C "$DEV_DIR/hardware" \
	CXX64="$CXX64" \
	CXX32="$CXX32" \
	OUT_DIR="$STAGE" \
	all

printf '=== [4/8] Fetching & cross-compiling open-source Android 16 vendor stack ===\n'
VENDOR_SOURCES_DIR="$VENDOR_SOURCES_DIR" bash "$REPO_ROOT/tools/fetch-sources.sh" vendor
bash "$SCRIPT_DIR/build-vendor-components.sh" "$NDK_ROOT" "$NDK_API" "$VENDOR_SOURCES_DIR" "$STAGE" "$WORK"

printf '=== [5/8] Verifying ELF machine architectures & strict Bionic DT_NEEDED audit ===\n'
for bin64 in \
	"$STAGE/bin/hw/android.hardware.lights-service.w737" \
	"$STAGE/bin/hw/android.hardware.lights-aidl-service.w737" \
	"$STAGE/bin/hw/android.hardware.health-service.w737" \
	"$STAGE/bin/hw/android.hardware.audio-service.w737" \
	"$STAGE/bin/hw/android.hardware.bluetooth-service.w737" \
	"$STAGE/bin/hw/android.hardware.sensors-service.w737" \
	"$STAGE/bin/hw/android.hardware.wifi-service.w737" \
	"$STAGE/bin/hw/android.hardware.media.c2-service.w737" \
	"$STAGE/bin/hw/android.hardware.camera.provider-service.w737" \
	"$STAGE/bin/hw/android.hardware.security.keymint-service.w737" \
	"$STAGE/bin/hw/android.hardware.graphics.allocator-service.w737" \
	"$STAGE/bin/hw/w737-camera-vcm-ctl" \
	"$STAGE/bin/hw/w737-dt2w-service" \
	"$STAGE/bin/hw/w737-pen-service" \
	"$STAGE/bin/hw/w737-gps-probe" \
	"$STAGE/bin/hw/w737-sleep-service" \
	"$STAGE/lib64/hw/mapper.w737.so" \
	"$STAGE/lib64/libminigbm_gralloc_w737_fix.so" \
	"$STAGE/lib64/libdrm.so" \
	"$STAGE/lib64/libdrm_freedreno.so" \
	"$STAGE/lib64/egl/libEGL_mesa.so" \
	"$STAGE/lib64/egl/libGLESv1_CM_mesa.so" \
	"$STAGE/lib64/egl/libGLESv2_mesa.so" \
	"$STAGE/lib64/libgbm.so" \
	"$STAGE/lib64/hw/vulkan.freedreno.so" \
	"$STAGE/bin/hw/android.hardware.composer.hwc3-service.drm" \
	"$STAGE/lib64/libcutils.so" \
	"$STAGE/lib64/libhardware.so" \
	"$STAGE/lib64/libbase.so" \
	"$STAGE/lib64/libui.so" \
	"$STAGE/lib64/libc++.so" \
	"$STAGE/lib64/libz.so" \
	"$STAGE/lib64/android.hardware.graphics.composer3-V4-ndk.so" \
	"$STAGE/lib64/libcamera.so" \
	"$STAGE/lib64/libcamera-base.so" \
	"$STAGE/lib64/libc++_shared.so" \
	"$STAGE/lib64/hw/camera.libcamera.so" \
	"$STAGE/lib64/libcamera/ipa/ipa_soft_simple.so" \
	"$STAGE/lib64/libqrtr.so" \
	"$STAGE/bin/qrtr-ns" \
	"$STAGE/bin/rmtfs" \
	"$STAGE/bin/tqftpserv" \
	"$STAGE/bin/hw/wpa_supplicant" \
	"$STAGE/bin/hw/hostapd" \
	"$STAGE/lib64/libhexagonrpc.so" \
	"$STAGE/bin/hexagonrpcd"; do
	[ -f "$bin64" ] || die "Expected AArch64 ELF missing: $bin64"
	readelf -h "$bin64" | grep -q 'AArch64' || die "expected AArch64 ELF: $bin64"
done
readelf -h "$STAGE/lib/libminigbm_gralloc_w737_fix.so" | grep -q 'ARM' || die "expected 32-bit ARM ELF: lib/libminigbm_gralloc_w737_fix.so"
readelf -h "$STAGE/lib/hw/mapper.w737.so" | grep -q 'ARM' || die "expected 32-bit ARM ELF: lib/hw/mapper.w737.so"
readelf -h "$STAGE/lib/libcutils.so" | grep -q 'ARM' || die "expected 32-bit ARM ELF: lib/libcutils.so"
readelf -h "$STAGE/lib/libhardware.so" | grep -q 'ARM' || die "expected 32-bit ARM ELF: lib/libhardware.so"
readelf -h "$STAGE/lib/libz.so" | grep -q 'ARM' || die "expected 32-bit ARM ELF: lib/libz.so"

# Strict LL-NDK isolation + symbol export check on SP-HAL mapper.w737.so (64+32-bit)
for mlib in "$STAGE/lib64/hw/mapper.w737.so" "$STAGE/lib/hw/mapper.w737.so"; do
	readelf -W --dyn-syms "$mlib" >"$WORK/mapper-syms.txt"
	grep -Eq '[[:space:]]AIMapper_loadIMapper([[:space:]]|$)' "$WORK/mapper-syms.txt" || die "AIMapper_loadIMapper symbol missing from $mlib"
	grep -Eq '[[:space:]]ANDROID_HAL_STABLEC_VERSION([[:space:]]|$)' "$WORK/mapper-syms.txt" || die "ANDROID_HAL_STABLEC_VERSION symbol missing from $mlib"
	mneed="$(readelf -d "$mlib" 2>/dev/null | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' | tr '\n' ' ' || true)"
	for forbidden in libcutils.so libbinder_ndk.so libc++_shared.so; do
		case " $mneed " in
		*" $forbidden "*) die "forbidden SP-HAL DT_NEEDED '$forbidden' in $mlib" ;;
		esac
	done
done

ELF_COUNT=0
while IFS= read -r -d '' elf; do
	head -c 4 "$elf" | grep -q $'\x7fELF' || continue
	ELF_COUNT=$((ELF_COUNT + 1))
	rel="${elf#"$STAGE"/}"
	needed_list="$(readelf -d "$elf" 2>/dev/null | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' | tr '\n' ' ' || true)"
	printf '  [ELF] %-56s -> %s\n' "$rel" "${needed_list:-<static/none>}"
	for bad_glibc in libc.so.6 libm.so.6 libpthread.so.0 libstdc++.so.6 ld-linux-aarch64.so.1; do
		case " $needed_list " in
		*" $bad_glibc "*)
			die "glibc dependency '$bad_glibc' leaked into Android ELF: $rel"
			;;
		esac
	done
done < <(find "$STAGE" -type f -print0 | sort -z)
printf 'Verified %d staged ELFs pass AArch64/ARM32 and strict Bionic DT_NEEDED checks.\n' "$ELF_COUNT"

# Strict Android 16 Treble DT_NEEDED transitive closure + symbol-resolution gate
python3 - "$STAGE" <<'PYDEPS'
from pathlib import Path
import re
import subprocess
import sys

stage = Path(sys.argv[1])
allowed_system_llndk = {
    "libc.so",
    "libm.so",
    "libdl.so",
    "liblog.so",
    "libnativewindow.so",
    "libsync.so",
    "libbinder_ndk.so",
    "libEGL.so",
    "libGLESv1_CM.so",
    "libGLESv2.so",
    "libGLESv3.so",
    "libvulkan.so",
    "libselinux.so",
    "libvndksupport.so",
    "libvendorsupport.so",
    "libcgrouprc.so",
}

lib64_set = {p.name for p in stage.joinpath("lib64").rglob("*.so")}
lib32_set = {p.name for p in stage.joinpath("lib").rglob("*.so")}

missing_deps = []
for p in sorted(stage.rglob("*")):
    if not p.is_file():
        continue
    if p.read_bytes()[:4] != b"\x7fELF":
        continue
    hdr = subprocess.check_output(["readelf", "-h", str(p)], text=True)
    is_64 = "ELF64" in hdr
    dyn = subprocess.check_output(["readelf", "-d", str(p)], text=True, stderr=subprocess.DEVNULL)
    needed = re.findall(r"Shared library:\s+\[([^\]]+)\]", dyn)
    rel = p.relative_to(stage)
    pool = lib64_set if is_64 else lib32_set
    for lib in needed:
        if lib in allowed_system_llndk:
            continue
        if lib not in pool:
            missing_deps.append(f"{rel} -> missing {lib} (64bit={is_64})")

if missing_deps:
    for line in missing_deps:
        print(f"MISSING DT_NEEDED: {line}", file=sys.stderr)
    raise SystemExit(1)
print("[DEPS OK] Strict Android 16 Treble DT_NEEDED transitive closure verified for all ELFs")

# Verify undefined symbols in HWC3 & Mesa libs whose DT_NEEDED lives in /vendor/lib64 are exported
def dyn_exports(so_path: Path) -> set[str]:
    out = subprocess.check_output(["nm", "-D", "--defined-only", str(so_path)], text=True)
    syms = set()
    for ln in out.splitlines():
        parts = ln.split()
        if parts:
            syms.add(parts[-1].split("@")[0])
    return syms

vendor_libs_by_name = {p.name: p for p in stage.joinpath("lib64").rglob("*.so")}
export_cache = {}
check_targets = [
    stage / "bin/hw/android.hardware.composer.hwc3-service.drm",
    stage / "lib64/egl/libEGL_mesa.so",
    stage / "lib64/libgallium_dri.so",
    stage / "lib64/libgbm_mesa.so",
    stage / "lib64/hw/vulkan.freedreno.so",
    stage / "lib64/libui.so",
    stage / "lib64/libbase.so",
    stage / "lib64/android.hardware.graphics.composer3-V4-ndk.so",
]
unres_errors = []
for tgt in check_targets:
    dyn = subprocess.check_output(["readelf", "-d", str(tgt)], text=True, stderr=subprocess.DEVNULL)
    needed = re.findall(r"Shared library:\s+\[([^\]]+)\]", dyn)
    # Only run strict symbol audit when all non-system deps are vendor-provided (ignore symbols from LL-NDK)
    vendor_deps = [n for n in needed if n in vendor_libs_by_name]
    all_needed_in_vendor = all(n in vendor_libs_by_name or n in allowed_system_llndk for n in needed)
    assert all_needed_in_vendor, f"{tgt} has disallowed dep in {needed}"
    # If binary ONLY depends on LL-NDK + vendor libs, verify libcutils/libhardware/libbase/libui/composer3/libc++ symbols
    exported_vendor = set()
    for vd in vendor_deps:
        if vd not in export_cache:
            export_cache[vd] = dyn_exports(vendor_libs_by_name[vd])
        exported_vendor |= export_cache[vd]
    # Check key vendor namespace symbol prefixes explicitly against vendor_deps exports
    undef_out = subprocess.check_output(["nm", "-D", "--undefined-only", str(tgt)], text=True)
    for ln in undef_out.splitlines():
        sym = ln.split()[-1].split("@")[0] if ln.split() else ""
        if not sym:
            continue
        must_resolve_vendor = sym.startswith((
            "property_", "native_handle_", "atrace_", "hw_get_module",
            "_ZN7android4base", "_ZN7android19GraphicBufferMapper", "_ZN7android9Singleton",
            "_ZN7android10ColorSpace", "_ZN7android19ColorSpaceConnector",
            "_ZN4aidl7android8hardware8graphics9composer3",
            "drmMode", "drmIoctl", "drmOpen", "drmClose", "drmGet", "drmSet", "drmFree", "drmPrime",
            "mesa_", "dri", "inflate", "deflate", "crc32",
        ))
        if must_resolve_vendor and sym not in exported_vendor:
            unres_errors.append(f"{tgt.relative_to(stage)} missing symbol from vendor libs: {sym}")

if unres_errors:
    for e in unres_errors:
        print(f"SYMBOL ERROR: {e}", file=sys.stderr)
    raise SystemExit(1)
print("[SYMS OK] HWC3 + Mesa + libui + libbase + composer3 vendor symbol resolution verified")
PYDEPS

printf '=== [6/8] Staging configs, IDCs, VINTF, init.w737.rc & building W737ApertureOverlay RRO ===\n'
install -m 0644 "$DEV_DIR/build.prop" "$STAGE/build.prop"
install -m 0644 "$DEV_DIR/ramdisk/first_stage_ramdisk/fstab.w737" "$STAGE/etc/fstab.w737"
install -m 0644 "$DEV_DIR/etc/ueventd.rc" "$STAGE/etc/ueventd.rc"
install -m 0644 "$DEV_DIR/etc/init/init.w737.rc" "$STAGE/etc/init/init.w737.rc"
install -m 0644 "$DEV_DIR/etc/init/w737-keymint.rc" "$STAGE/etc/init/w737-keymint.rc"
install -m 0644 "$DEV_DIR/etc/init/w737-allocator.rc" "$STAGE/etc/init/w737-allocator.rc"
install -m 0644 "$DEV_DIR/etc/init/w737-bluetooth.rc" "$STAGE/etc/init/w737-bluetooth.rc"
install -m 0644 "$DEV_DIR/etc/init/w737-dt2w.rc" "$STAGE/etc/init/w737-dt2w.rc"
install -m 0644 "$DEV_DIR/etc/init/w737-gps.rc" "$STAGE/etc/init/w737-gps.rc"
install -m 0644 "$DEV_DIR/etc/init/w737-pen.rc" "$STAGE/etc/init/w737-pen.rc"
install -m 0644 "$DEV_DIR/etc/init/w737-wifi.rc" "$STAGE/etc/init/w737-wifi.rc"
install -m 0644 "$DEV_DIR/etc/init/w737-sleep.rc" "$STAGE/etc/init/w737-sleep.rc"
install -m 0644 "$DEV_DIR/etc/init/w737-camera.rc" "$STAGE/etc/init/w737-camera.rc"
install -m 0755 "$DEV_DIR/bin/w737-boot-tune.sh" "$STAGE/bin/w737-boot-tune.sh"
install -m 0755 "$DEV_DIR/bin/w737-boot-choice.sh" "$STAGE/bin/w737-boot-choice.sh"
install -m 0644 "$DEV_DIR/etc/init/w737-boot-choice.rc" "$STAGE/etc/init/w737-boot-choice.rc"
install -m 0755 "$DEV_DIR/bin/w737-net-guard.sh" "$STAGE/bin/w737-net-guard.sh"
install -m 0644 "$DEV_DIR/etc/vintf/manifest.xml" "$STAGE/etc/vintf/manifest.xml"
install -m 0644 "$DEV_DIR/etc/vintf/manifest/w737-keymint.xml" "$STAGE/etc/vintf/manifest/w737-keymint.xml"
install -m 0644 "$DEV_DIR/etc/vintf/manifest/w737-bluetooth.xml" "$STAGE/etc/vintf/manifest/w737-bluetooth.xml"
install -m 0644 "$DEV_DIR/etc/vintf/manifest/w737-sensors.xml" "$STAGE/etc/vintf/manifest/w737-sensors.xml"
install -m 0644 "$DEV_DIR/etc/vintf/manifest/w737-codec2.xml" "$STAGE/etc/vintf/manifest/w737-codec2.xml"
install -m 0644 "$DEV_DIR/etc/vintf/manifest/w737-wifi.xml" "$STAGE/etc/vintf/manifest/w737-wifi.xml"
install -m 0644 "$DEV_DIR/etc/vintf/manifest/w737-camera.xml" "$STAGE/etc/vintf/manifest/w737-camera.xml"
install -m 0644 "$DEV_DIR/etc/libcamera/configuration.yaml" "$STAGE/etc/libcamera/configuration.yaml"
install -m 0644 "$DEV_DIR/etc/media_codecs.xml" "$STAGE/etc/media_codecs.xml"
install -m 0644 "$DEV_DIR/etc/media_codecs_v4l2_c2_video.xml" "$STAGE/etc/media_codecs_v4l2_c2_video.xml"
install -m 0644 "$DEV_DIR/etc/mixer_paths_w737.xml" "$STAGE/etc/mixer_paths_w737.xml"
install -m 0644 "$DEV_DIR/etc/audio_policy_configuration.xml" "$STAGE/etc/audio_policy_configuration.xml"
install -m 0644 "$DEV_DIR/etc/audio_policy_volumes.xml" "$STAGE/etc/audio_policy_volumes.xml"
install -m 0644 "$DEV_DIR/etc/usb_audio_policy_configuration.xml" "$STAGE/etc/usb_audio_policy_configuration.xml"
for sef in \
	plat_sepolicy_vers.txt \
	plat_pub_versioned.cil \
	vendor_sepolicy.cil \
	vendor_file_contexts \
	vendor_property_contexts \
	vendor_hwservice_contexts \
	vendor_service_contexts \
	vendor_seapp_contexts \
	vendor_mac_permissions.xml; do
	install -m 0644 "$DEV_DIR/etc/selinux/$sef" "$STAGE/etc/selinux/$sef"
done
# The composer comes with the label of the time before there was a policy
sed -i 's/u:r:vendor_init:s0/u:r:w737_composer:s0/' "$STAGE/etc/init/hwc3-drm.rc"
grep -q 'seclabel u:r:w737_composer:s0' "$STAGE/etc/init/hwc3-drm.rc" || die "hwc3-drm.rc has no label"
install -m 0644 "$DEV_DIR/etc/wifi/wpa_supplicant.conf" "$STAGE/etc/wifi/wpa_supplicant.conf"
install -m 0644 "$DEV_DIR/etc/wifi/wpa_supplicant_overlay.conf" "$STAGE/etc/wifi/wpa_supplicant_overlay.conf"
for perm_xml in "$DEV_DIR"/etc/permissions/*.xml; do
	[ -f "$perm_xml" ] || die "No permission XML files found under $DEV_DIR/etc/permissions"
	install -m 0644 "$perm_xml" "$STAGE/etc/permissions/$(basename "$perm_xml")"
done
install -m 0644 "$DEV_DIR/etc/camera/camera_hal.yaml" "$STAGE/etc/camera/camera_hal.yaml"
install -m 0644 "$DEV_DIR/etc/camera/camera_hal.yaml" "$STAGE/etc/libcamera/camera_hal.yaml"
install -m 0644 "$DEV_DIR/etc/libcamera/ipa/simple/s5k4h5yc.yaml" "$STAGE/etc/libcamera/ipa/simple/s5k4h5yc.yaml"
install -m 0644 "$DEV_DIR/etc/libcamera/ipa/simple/s5k5e3yx.yaml" "$STAGE/etc/libcamera/ipa/simple/s5k5e3yx.yaml"
install -m 0644 "$DEV_DIR/usr/idc/Vendor_06cb_Product_5810.idc" "$STAGE/usr/idc/Vendor_06cb_Product_5810.idc"
install -m 0644 "$DEV_DIR/usr/idc/Vendor_2d1f_Product_005d.idc" "$STAGE/usr/idc/Vendor_2d1f_Product_005d.idc"

# Build W737ApertureOverlay.apk using Android SDK aapt2 if available on runner
AAPT2="$(find /usr/local/lib/android/sdk/build-tools -maxdepth 2 -name aapt2 2>/dev/null | sort -V | tail -n 1 || true)"
ANDROID_JAR="$(find /usr/local/lib/android/sdk/platforms -maxdepth 2 -name android.jar 2>/dev/null | sort -V | tail -n 1 || true)"
if [ -x "$AAPT2" ] && [ -f "$ANDROID_JAR" ]; then
	mkdir -p "$WORK/rro-compiled"
	"$AAPT2" compile --dir "$DEV_DIR/overlays/W737ApertureOverlay/res" -o "$WORK/rro-compiled/res.zip"
	"$AAPT2" link \
		-I "$ANDROID_JAR" \
		--manifest "$DEV_DIR/overlays/W737ApertureOverlay/AndroidManifest.xml" \
		-o "$STAGE/overlay/W737ApertureOverlay.apk" \
		"$WORK/rro-compiled/res.zip"
	chmod 0644 "$STAGE/overlay/W737ApertureOverlay.apk"
	printf 'Built W737ApertureOverlay.apk with %s\n' "$AAPT2"
else
	printf 'WARN: aapt2/android.jar not found; staging raw RRO manifest under vendor/overlay/W737ApertureOverlay/\n' >&2
	cp -a "$DEV_DIR/overlays/W737ApertureOverlay" "$STAGE/overlay/"
fi

# Build and sign the other two overlays. Unlike the overlay above they must work: without W737FrameworkOverlay Android
# never sees the headphone jack. Android ignores overlays without a signature, and needs an uncompressed, 4-byte aligned
# resources.arsc.
if [ ! -x "$AAPT2" ] || [ ! -f "$ANDROID_JAR" ]; then die "aapt2/android.jar not found"; fi
SDK_TOOLS="$(dirname "$AAPT2")"
build_overlay() { # <name>: sets OVERLAY_WORK, with resources.txt in it
	OVERLAY_SRC="$DEV_DIR/overlays/$1"
	OVERLAY_APK="$STAGE/overlay/$1.apk"
	OVERLAY_WORK="$WORK/$1"
	mkdir -p "$OVERLAY_WORK"
	"$AAPT2" compile --dir "$OVERLAY_SRC/res" -o "$OVERLAY_WORK/res.zip"
	"$AAPT2" link -I "$ANDROID_JAR" --manifest "$OVERLAY_SRC/AndroidManifest.xml" \
		--min-sdk-version 36 --target-sdk-version 36 -0 arsc \
		-o "$OVERLAY_WORK/unaligned.apk" "$OVERLAY_WORK/res.zip"
	"$SDK_TOOLS/zipalign" -f 4 "$OVERLAY_WORK/unaligned.apk" "$OVERLAY_WORK/unsigned.apk"
	"$SDK_TOOLS/apksigner" sign \
		--key "$VENDOR_SOURCES_DIR/aosp-testkey.pk8" --cert "$VENDOR_SOURCES_DIR/aosp-testkey.x509.pem" \
		--v2-signing-enabled true --v3-signing-enabled true --v4-signing-enabled false \
		--out "$OVERLAY_APK" "$OVERLAY_WORK/unsigned.apk"
	chmod 0644 "$OVERLAY_APK"
	"$SDK_TOOLS/zipalign" -c 4 "$OVERLAY_APK" || die "$OVERLAY_APK is not aligned"
	"$SDK_TOOLS/apksigner" verify --verbose --min-sdk-version 36 "$OVERLAY_APK" >"$OVERLAY_WORK/verify.txt" ||
		die "$OVERLAY_APK does not verify"
	grep -E '^Verified using v[23] scheme.*true' "$OVERLAY_WORK/verify.txt" || die "$OVERLAY_APK has no v2/v3 signature"
	"$AAPT2" dump resources "$OVERLAY_APK" >"$OVERLAY_WORK/resources.txt"
	python3 - "$OVERLAY_APK" <<'PYAPK'
import sys, zipfile
info = zipfile.ZipFile(sys.argv[1]).getinfo("resources.arsc")
assert info.compress_type == zipfile.ZIP_STORED, "resources.arsc must not be compressed"
PYAPK
	printf 'Built %s, sha256 %s\n' "$1.apk" "$(sha256sum "$OVERLAY_APK" | cut -d' ' -f1)"
}
build_overlay W737WifiOverlay
grep -A1 'bool/config_wifiSaeUpgradeEnabled' "$OVERLAY_WORK/resources.txt" | grep -q 'false' ||
	die "$OVERLAY_APK does not switch the WPA3 upgrade off"
build_overlay W737FrameworkOverlay
grep -A1 'bool/config_useDevInputEventForAudioJack' "$OVERLAY_WORK/resources.txt" | grep -q 'true' ||
	die "$OVERLAY_APK does not enable the headphone jack"
for spot in pointer_spot_hover_vector pointer_spot_touch_vector; do
	grep -q "drawable/$spot" "$OVERLAY_WORK/resources.txt" || die "$OVERLAY_APK has no $spot"
done

# W737BootTiles.apk: the quick settings tiles
TILES_SRC="$DEV_DIR/apps/W737BootTiles"
TILES_APK="$STAGE/priv-app/W737BootTiles/W737BootTiles.apk"
TILES_WORK="$WORK/boot-tiles"
mkdir -p "$TILES_WORK/gen" "$TILES_WORK/classes" "$TILES_WORK/dex" "$(dirname "$TILES_APK")"
"$AAPT2" compile --dir "$TILES_SRC/res" -o "$TILES_WORK/res.zip"
"$AAPT2" link -I "$ANDROID_JAR" --manifest "$TILES_SRC/AndroidManifest.xml" --java "$TILES_WORK/gen" \
	--min-sdk-version 36 --target-sdk-version 36 -0 arsc -o "$TILES_WORK/unaligned.apk" "$TILES_WORK/res.zip"
find "$TILES_SRC/src" "$TILES_WORK/gen" -name '*.java' -print0 | sort -z |
	xargs -0 javac --release 17 -encoding UTF-8 -classpath "$ANDROID_JAR" -d "$TILES_WORK/classes"
find "$TILES_WORK/classes" -name '*.class' -print0 | sort -z |
	xargs -0 "$SDK_TOOLS/d8" --release --min-api 36 --lib "$ANDROID_JAR" --output "$TILES_WORK/dex"
python3 - "$TILES_WORK/unaligned.apk" "$TILES_WORK/dex/classes.dex" <<'PYDEX'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1], "a") as apk:
    apk.write(sys.argv[2], "classes.dex", zipfile.ZIP_STORED)
PYDEX
"$SDK_TOOLS/zipalign" -f 4 "$TILES_WORK/unaligned.apk" "$TILES_WORK/unsigned.apk"
"$SDK_TOOLS/apksigner" sign \
	--key "$VENDOR_SOURCES_DIR/aosp-testkey.pk8" --cert "$VENDOR_SOURCES_DIR/aosp-testkey.x509.pem" \
	--v2-signing-enabled true --v3-signing-enabled true --v4-signing-enabled false \
	--out "$TILES_APK" "$TILES_WORK/unsigned.apk"
chmod 0644 "$TILES_APK"
"$SDK_TOOLS/apksigner" verify --min-sdk-version 36 "$TILES_APK" || die "$TILES_APK does not verify"
printf 'Built W737BootTiles.apk, %s bytes\n' "$(stat -c %s "$TILES_APK")"

printf '=== [7/8] Validating XMLs, Codec2 rules, Native S Pen IDCs & zero-blob gate ===\n'
python3 - "$STAGE" "$DEV_DIR" "$OUT_DIR/gralloc-handle-binaries.txt" <<'PYVALIDATE'
from pathlib import Path
import hashlib
import re
import sys
import xml.etree.ElementTree as ET

stage = Path(sys.argv[1])
perm_xmls = sorted(stage.joinpath("etc/permissions").glob("*.xml"))
assert len(perm_xmls) >= 1, "No permission XML files staged under /vendor/etc/permissions"
xml_files = [
    stage / "etc/vintf/manifest.xml",
    stage / "etc/vintf/manifest/w737-keymint.xml",
    stage / "etc/vintf/manifest/w737-bluetooth.xml",
    stage / "etc/vintf/manifest/w737-sensors.xml",
    stage / "etc/vintf/manifest/w737-codec2.xml",
    stage / "etc/vintf/manifest/w737-wifi.xml",
    stage / "etc/vintf/manifest/w737-camera.xml",
    stage / "etc/vintf/manifest/hwc3-drm.xml",
    stage / "etc/media_codecs.xml",
    stage / "etc/media_codecs_v4l2_c2_video.xml",
    stage / "etc/mixer_paths_w737.xml",
    stage / "etc/audio_policy_configuration.xml",
    stage / "etc/audio_policy_volumes.xml",
    stage / "etc/usb_audio_policy_configuration.xml",
    stage / "etc/selinux/vendor_mac_permissions.xml",
    *perm_xmls,
]
for xf in xml_files:
    tree = ET.parse(xf)
    print(f"  [XML OK] {xf.relative_to(stage)}")
    if xf.name == "manifest.xml" and xf.parent.name == "vintf":
        native_mappers = [
            hal for hal in tree.getroot().findall("hal")
            if hal.get("format") == "native" and hal.findtext("name") == "mapper"
        ]
        assert len(native_mappers) == 1, "manifest.xml must declare exactly one native mapper HAL"
        mhal = native_mappers[0]
        assert mhal.findtext("version") == "5.0", "native mapper HAL must be version 5.0"
        ifaces = mhal.findall("interface")
        assert len(ifaces) == 1, "native mapper HAL must have one <interface>"
        assert ifaces[0].find("name") is None, "native mapper <interface> must NOT contain <name>"
        instances = [el.text for el in ifaces[0].findall("instance")]
        assert "w737" in instances, "native mapper <interface> must declare <instance>w737</instance>"

se_vers = (stage / "etc/selinux/plat_sepolicy_vers.txt").read_text(encoding="utf-8").strip()
assert se_vers == "202504", f"Unexpected plat_sepolicy_vers.txt: {se_vers!r}"
for se_req in ("plat_pub_versioned.cil", "vendor_sepolicy.cil", "vendor_file_contexts", "vendor_property_contexts", "vendor_hwservice_contexts", "vendor_service_contexts", "vendor_seapp_contexts"):
    assert (stage / "etc/selinux" / se_req).is_file(), f"Missing /vendor/etc/selinux/{se_req}"
print(f"  [SELINUX OK] Treble split-SELinux vendor policy files staged (plat_sepolicy_vers={se_vers})")

v4l2_xml = (stage / "etc/media_codecs_v4l2_c2_video.xml").read_text(encoding="utf-8")
assert "adaptive-playback" not in v4l2_xml, "adaptive-playback must NOT be in media_codecs_v4l2_c2_video.xml"

mc_xml = (stage / "etc/media_codecs.xml").read_text(encoding="utf-8")
assert 'name="c2.android.av1-dav1d.decoder"' in mc_xml and 'max="1280x720"' in mc_xml, "AV1 720p cap missing"
mc_root = ET.fromstring(mc_xml.encode("utf-8"))
for inc in mc_root.iter("Include"):
    href = inc.get("href")
    assert (stage / "etc" / href).is_file(), f"media_codecs.xml includes {href}, which is not staged"
for codec in mc_root.iter("MediaCodec"):
    if codec.get("name").startswith("c2.android."):
        assert codec.get("update") == "true", f"{codec.get('name')}: without update=true Android refuses the entry"
assert [i.get("href") for i in mc_root.iter("Include")] == ["media_codecs_v4l2_c2_video.xml"]
venus = list(ET.fromstring(v4l2_xml.encode("utf-8")).iter("MediaCodec"))
assert [c.get("name") for c in venus] == [f"c2.v4l2.{c}.decoder" for c in ("avc", "hevc", "vp9")] + [
    f"c2.v4l2.{c}.encoder" for c in ("avc", "hevc")], "Venus decoders and encoders"
for codec in venus:
    limits = {limit.get("name"): limit for limit in codec.findall("Limit")}
    assert codec.get("rank") == "100", f"{codec.get('name')} must come before the software decoders"
    # The same numbers as kMaxSessions and kMaxEncoderSessions in w737_codec2_service.cpp
    instances, largest = ("2", "2560x2560") if codec.get("name").endswith(".encoder") else ("4", "4096x4096")
    assert limits["concurrent-instances"].get("max") == instances, f"{codec.get('name')}: concurrent instances"
    assert (limits["size"].get("min"), limits["size"].get("max")) == ("96x96", largest)

# The declaration, the init service and the binary belong together: Android waits for a declared codec service.
codec2 = ET.parse(stage / "etc/vintf/manifest/w737-codec2.xml").getroot().findall("hal")
assert len(codec2) == 1 and codec2[0].get("format") == "aidl", "w737-codec2.xml must declare one AIDL HAL"
assert codec2[0].findtext("name") == "android.hardware.media.c2" and codec2[0].findtext("version") == "1"
assert codec2[0].findtext("fqname") == "IComponentStore/default", "codec2 must declare IComponentStore/default"
c2_bin = (stage / "bin/hw/android.hardware.media.c2-service.w737").read_bytes()
for package, digest in (("c2 V1", b"d4c3897135ef9475dee2021ac39a41ae79c7690e"),
                        ("bufferpool2 V2", b"c12818c51418fbfc76f1b81eba6678d75cf526c1")):
    assert digest in c2_bin, f"the Codec2 service lacks the frozen hash of {package}"
codec2_rc = (stage / "etc/init/init.w737.rc").read_text(encoding="utf-8").split("service vendor.w737-codec2 ", 1)[1]
codec2_rc = codec2_rc.split("\n\n", 1)[0]
for req in ("interface aidl android.hardware.media.c2.IComponentStore/default", "class hal", "user mediacodec",
            "group camera mediacodec"):
    assert req in codec2_rc, f"vendor.w737-codec2: missing '{req}'"
assert "oneshot" not in codec2_rc and "disabled" not in codec2_rc, "vendor.w737-codec2 must start and restart"
props = (stage / "build.prop").read_text(encoding="utf-8").splitlines()
assert "debug.stagefright.c2-poolmask=0x50000" in props, "the Codec2 service needs c2-poolmask 0x50000"
assert "debug.stagefright.c2inputsurface=-1" in props, "encoders with an input surface crash without c2inputsurface -1"

camera = ET.parse(stage / "etc/vintf/manifest/w737-camera.xml").getroot().findall("hal")
assert len(camera) == 1 and camera[0].get("format") == "aidl", "w737-camera.xml must declare one AIDL HAL"
assert camera[0].findtext("name") == "android.hardware.camera.provider" and camera[0].findtext("version") == "1"
assert camera[0].findtext("fqname") == "ICameraProvider/internal/0"
camera_bin = (stage / "bin/hw/android.hardware.camera.provider-service.w737").read_bytes()
for package, digest in (("device V1", b"ef5889d8da1473ff5dfc481b9ce32a3f173ea048"),
                        ("provider V1", b"5904a53ea55472ca9b45b731cb148c65d1090ba5")):
    assert digest in camera_bin, f"the camera service lacks the frozen hash of {package}"
camera_rc = (stage / "etc/init/w737-camera.rc").read_text(encoding="utf-8")
assert not re.search(r"^\s+critical", camera_rc, re.M) and "interface aidl android.hardware.camera.provider.ICameraProvider/internal/0" in camera_rc
known = {"BlackLevel", "Awb", "Ccm", "Adjust", "Agc"}  # libcamera 0.7.2; another name stops the camera with -EINVAL
for tuning in sorted((stage / "etc/libcamera/ipa/simple").glob("*.yaml")):
    used = re.findall(r"^  - (\w+):", tuning.read_text(encoding="utf-8"), re.M)
    assert used and set(used) <= known, f"{tuning.name}: algorithms {used}"

# All users of the gralloc buffer handle must come from one build: a library with another idea of the
# handle refuses every buffer, and the screen stays black.
handle_header = (Path(sys.argv[2]) / "hardware/gralloc/w737_gralloc_handle.h").read_text(encoding="utf-8")
abi_tag = re.search(r'kW737HandleAbiTag\[\] = "([^"]+)"', handle_header).group(1).encode()
handle_users = [
    "bin/hw/android.hardware.graphics.allocator-service.w737",
    "bin/hw/android.hardware.media.c2-service.w737",
    "bin/hw/android.hardware.camera.provider-service.w737",
    "lib64/hw/mapper.w737.so",
    "lib/hw/mapper.w737.so",
    "lib64/libhardware.so",
    "lib/libhardware.so",
    "lib64/libui.so",
]
handle_list = [abi_tag.decode()]
for rel in handle_users:
    data = (stage / rel).read_bytes()
    assert abi_tag + b"\0" in data, f"{rel} was not built with the current gralloc handle ({abi_tag.decode()})"
    assert data.count(b"w737-gralloc-handle:") == data.count(abi_tag + b"\0"), f"{rel} mixes two gralloc handles"
    handle_list.append(f"{hashlib.sha256(data).hexdigest()} {rel}")
    print(f"  [HANDLE] {handle_list[-1]}")
Path(sys.argv[3]).write_text("\n".join(handle_list) + "\n", encoding="utf-8")
assert not list(stage.rglob("*gralloc-test*")), "the gralloc test program must not be in vendor.img"
print(f"  [HANDLE OK] {len(handle_users)} binaries carry {abi_tag.decode()}")

ueventd = (stage / "etc/ueventd.rc").read_text(encoding="utf-8")
for node in ("/dev/video12", "/dev/video13"):
    assert node not in ueventd, f"ueventd.rc: {node} is a camera node here; Venus nodes are found by QUERYCAP"
probe_rc = (stage / "etc/init/init.w737.rc").read_text(encoding="utf-8").split("service vendor.w737-venus-probe ", 1)[1]
probe_rc = probe_rc.split("\n\n", 1)[0]
for req in ("--probe", "user mediacodec", "group camera mediacodec", "disabled", "oneshot"):
    assert req in probe_rc, f"vendor.w737-venus-probe: missing '{req}'"
print("  [CODEC OK] Codec2 V1 binary, init services, VINTF entry, codec XMLs, pool mask and ueventd.rc agree")

for idc_name in ("Vendor_06cb_Product_5810.idc", "Vendor_2d1f_Product_005d.idc"):
    idc_txt = (stage / "usr/idc" / idc_name).read_text(encoding="utf-8")
    for req in ("device.internal = 1", "touch.deviceType = touchScreen", "touch.orientationAware = 1"):
        assert req in idc_txt, f"Missing '{req}' in {idc_name}"
print("  [IDC OK] Both touch (06CB:5810) and Wacom W9013 (2D1F:005D) enforce Native Android 16 Palm Rejection")

supp = [
    hal for hal in ET.parse(stage / "etc/vintf/manifest.xml").getroot().findall("hal")
    if hal.findtext("name") == "android.hardware.wifi.supplicant"
]
assert len(supp) == 1 and supp[0].get("format") == "aidl", "manifest.xml must declare one AIDL wifi.supplicant HAL"
assert supp[0].findtext("version") == "4", "wifi.supplicant must be declared as V4 (the version it is compiled against)"
assert supp[0].findtext("fqname") == "ISupplicant/default", "wifi.supplicant must declare ISupplicant/default"
wpa_bin = (stage / "bin/hw/wpa_supplicant").read_bytes()
assert b"b6b6f91847316363ec67aa204f584aa141692277" in wpa_bin, "wpa_supplicant lacks the frozen ISupplicant V4 hash"
assert "interface aidl android.hardware.wifi.supplicant.ISupplicant/default" in (
    stage / "etc/init/init.w737.rc"
).read_text(encoding="utf-8"), "init.w737.rc must register the wpa_supplicant AIDL interface"
for wconf in ("wpa_supplicant.conf", "wpa_supplicant_overlay.conf"):
    assert (stage / "etc/wifi" / wconf).is_file(), f"Missing /vendor/etc/wifi/{wconf}"
assert "wowlan_triggers=disconnect magic_pkt" in (
    stage / "etc/wifi/wpa_supplicant_overlay.conf"
).read_text(encoding="utf-8").splitlines(), "without WoWLAN the kernel leaves the network before every deep sleep"
print("  [WIFI OK] wpa_supplicant ISupplicant V4 binary, configs, init service and VINTF entry agree")

hapd = [
    hal for hal in ET.parse(stage / "etc/vintf/manifest.xml").getroot().findall("hal")
    if hal.findtext("name") == "android.hardware.wifi.hostapd"
]
assert len(hapd) == 1 and hapd[0].get("format") == "aidl", "manifest.xml must declare one AIDL wifi.hostapd HAL"
assert hapd[0].findtext("version") == "3", "wifi.hostapd must be declared as V3 (the version it is compiled against)"
assert hapd[0].findtext("fqname") == "IHostapd/default", "wifi.hostapd must declare IHostapd/default"
assert b"fb2f4630a3d927bb12642fc2fc2b85307963dbc5" in (stage / "bin/hw/hostapd").read_bytes(), (
    "hostapd lacks the frozen IHostapd V3 hash"
)
assert "interface aidl android.hardware.wifi.hostapd.IHostapd/default" in (
    stage / "etc/init/init.w737.rc"
).read_text(encoding="utf-8"), "init.w737.rc must register the hostapd AIDL interface"
print("  [HOTSPOT OK] hostapd IHostapd V3 binary, init service and VINTF entry agree")

vwifi = ET.parse(stage / "etc/vintf/manifest/w737-wifi.xml").getroot().findall("hal")
assert len(vwifi) == 1 and vwifi[0].get("format") == "aidl", "w737-wifi.xml must declare one AIDL HAL"
assert vwifi[0].findtext("name") == "android.hardware.wifi" and vwifi[0].findtext("version") == "3"
assert vwifi[0].findtext("fqname") == "IWifi/default", "wifi must declare IWifi/default"
assert b"3b3e31a62743eb034a5332d3bea9839eef301be1" in (
    stage / "bin/hw/android.hardware.wifi-service.w737"
).read_bytes(), "the Wi-Fi HAL lacks the frozen IWifi V3 hash"
vwifi_rc = (stage / "etc/init/w737-wifi.rc").read_text(encoding="utf-8")
for req in ("interface aidl android.hardware.wifi.IWifi/default", "user wifi", "capabilities NET_ADMIN"):
    assert req in vwifi_rc, f"Missing '{req}' in w737-wifi.rc"
print("  [WIFI HAL OK] IWifi V3 binary, init service and VINTF entry agree")

# The lock must be taken at boot and carry the same name everywhere, or the tablet sleeps when it must not
sleep_lock = "w737_no_deep_suspend"
sleep_rc = (stage / "etc/init/w737-sleep.rc").read_text(encoding="utf-8")
for req in ("capabilities BLOCK_SUSPEND WAKE_ALARM", "group system wakelock",
            f"onrestart write /sys/power/wake_lock {sleep_lock}"):
    assert req in sleep_rc, f"Missing '{req}' in w737-sleep.rc"
assert f"write /sys/power/wake_lock {sleep_lock}" in (
    stage / "etc/init/init.w737.rc"
).read_text(encoding="utf-8"), "init.w737.rc must take the wake lock at boot"
assert sleep_lock.encode() in (stage / "bin/hw/w737-sleep-service").read_bytes()
print("  [SLEEP OK] wake lock at boot, policy service and init entry agree")

bt = ET.parse(stage / "etc/vintf/manifest/w737-bluetooth.xml").getroot().findall("hal")
assert len(bt) == 1 and bt[0].get("format") == "aidl", "w737-bluetooth.xml must declare one AIDL HAL"
assert bt[0].findtext("name") == "android.hardware.bluetooth" and bt[0].findtext("version") == "1"
assert bt[0].findtext("fqname") == "IBluetoothHci/default", "bluetooth must declare IBluetoothHci/default"
assert b"f0eb2eb6d3b970cef8fb1b6e22c4ec39a4da5119" in (
    stage / "bin/hw/android.hardware.bluetooth-service.w737"
).read_bytes(), "the Bluetooth HAL lacks the frozen IBluetoothHci V1 hash"
bt_rc = (stage / "etc/init/w737-bluetooth.rc").read_text(encoding="utf-8")
for req in ("capabilities NET_ADMIN", "mkdir /mnt/vendor/persist/bluetooth 0770 bluetooth bluetooth"):
    assert req in bt_rc, f"Missing '{req}' in w737-bluetooth.rc"
print("  [BT OK] IBluetoothHci V1 binary, init service and VINTF entry agree")

declared = {
    (hal.findtext("name"), hal.findtext("version")): [f.text for f in hal.findall("fqname")]
    for hal in ET.parse(stage / "etc/vintf/manifest.xml").getroot().findall("hal")
}
assert declared.get(("android.hardware.bluetooth.audio", "5")) == ["IBluetoothAudioProviderFactory/default"]
assert declared[("android.hardware.audio.core", "3")] == ["IConfig/default", "IModule/default", "IModule/bluetooth", "IModule/r_submix"]
audio_bin = (stage / "bin/hw/android.hardware.audio-service.w737").read_bytes()
for req in (b"3ac4a1539dc76abf25f2ade699ee17ba036d7729", b"IBluetoothAudioProviderFactory/default", b"IModule/bluetooth", b"IModule/r_submix"):
    assert req in audio_bin, f"the audio HAL lacks {req.decode()}"
assert "persist.bluetooth.system_audio_hal.enabled=false" in (stage / "build.prop").read_text(encoding="utf-8")
assert "setprop persist.bluetooth.system_audio_hal.enabled false" in bt_rc
print("  [BT AUDIO OK] Bluetooth audio V5 binary, IModule/bluetooth, VINTF entries and properties agree")

sensors = ET.parse(stage / "etc/vintf/manifest/w737-sensors.xml").getroot().findall("hal")
assert len(sensors) == 1 and sensors[0].get("format") == "aidl", "w737-sensors.xml must declare one AIDL HAL"
assert sensors[0].findtext("name") == "android.hardware.sensors" and sensors[0].findtext("version") == "3"
assert sensors[0].findtext("fqname") == "ISensors/default", "sensors must declare ISensors/default"
assert b"b051523be857524c99057b69f253a7d0bd295400" in (
    stage / "bin/hw/android.hardware.sensors-service.w737"
).read_bytes(), "the Sensors HAL lacks the frozen ISensors V3 hash"
assert "interface aidl android.hardware.sensors.ISensors/default" in (
    stage / "etc/init/init.w737.rc"
).read_text(encoding="utf-8"), "init.w737.rc must register the ISensors AIDL interface"
for sensor in ("accelerometer", "gyroscope", "compass"):
    sensor_perm = stage / f"etc/permissions/android.hardware.sensor.{sensor}.xml"
    assert f'<feature name="android.hardware.sensor.{sensor}" />' in sensor_perm.read_text(encoding="utf-8"), (
        f"{sensor_perm.name} must declare the feature"
    )
print("  [SENSORS OK] ISensors V3 binary, init service, VINTF entry and sensor features agree")

wifi_perm = stage / "etc/permissions/android.hardware.wifi.xml"
assert wifi_perm.is_file(), "Missing /vendor/etc/permissions/android.hardware.wifi.xml"
assert '<feature name="android.hardware.wifi" />' in wifi_perm.read_text(encoding="utf-8"), (
    "android.hardware.wifi.xml must declare android.hardware.wifi"
)
tablet_perm = stage / "etc/permissions/tablet_core_hardware.xml"
assert tablet_perm.is_file(), "Missing /vendor/etc/permissions/tablet_core_hardware.xml"
assert '<feature name="android.software.app_widgets" />' in tablet_perm.read_text(encoding="utf-8"), (
    "tablet_core_hardware.xml must declare android.software.app_widgets"
)
print(f"  [PERMS OK] {len(perm_xmls)} vendor hardware/software feature XMLs validated (android.hardware.wifi + android.software.app_widgets present)")
PYVALIDATE

# Assert zero proprietary firmware blobs inside staged vendor tree
# (hexagonrpcd is compiled cleanly from open-source linux-msm/hexagonrpc)
BAD_BLOBS="$(find "$STAGE" -type f \( -name '*.mbn' -o -name '*.mdt' -o -name 'ipa_fws.elf' -o -name 'msadp' -o -name 'a630_*' -o -name '*widevine*' -o -name 'sns_reg_config' -o -name '*.acdb' \) 2>/dev/null || true)"
[ -z "$BAD_BLOBS" ] || die "proprietary blob found in vendor stage: $BAD_BLOBS"

STAGED_MB="$(du -sm "$STAGE" | awk '{print $1}')"
if [ -z "$VENDOR_IMG_SIZE_MB" ]; then
	VENDOR_IMG_SIZE_MB=$(( ((STAGED_MB + 48 + 15) / 16) * 16 ))
	if [ "$VENDOR_IMG_SIZE_MB" -lt 128 ]; then
		VENDOR_IMG_SIZE_MB=128
	fi
fi

printf '=== [8/8] Packaging 4096-byte block-aligned vendor.img (%d MiB ext4 for %d MiB payload) ===\n' "$VENDOR_IMG_SIZE_MB" "$STAGED_MB"
VENDOR_IMG="$OUT_DIR/vendor.img"
rm -f "$VENDOR_IMG" "$VENDOR_IMG.zst"
mke2fs -t ext4 -b 4096 -L vendor -O ^has_journal -d "$STAGE" "$VENDOR_IMG" "${VENDOR_IMG_SIZE_MB}M"

# Verify 4096B block size strictly (UFS KLUDG4U1EA 4Kn invariant)
BLK_SZ="$(dumpe2fs -h "$VENDOR_IMG" 2>/dev/null | awk -F: '/^Block size:/ {gsub(/[[:space:]]/, "", $2); print $2}')"
if [ "$BLK_SZ" != "4096" ]; then
	die "vendor.img block size is '$BLK_SZ' (expected 4096)"
fi
printf 'Verified vendor.img ext4 Block size = %s bytes\n' "$BLK_SZ"

python3 "$SCRIPT_DIR/label-vendor.py" "$VENDOR_IMG" "$STAGE" "$DEV_DIR/etc/selinux/vendor_file_contexts"
e2fsck -fn "$VENDOR_IMG"

# Save manifest listing all staged vendor files & symlinks
(cd "$STAGE" && find . \( -type f -o -type l \) | sort) >"$OUT_DIR/vendor-files.manifest"

VENDOR_RAW_BYTES="$(stat -c '%s' "$VENDOR_IMG")"
zstd -T0 -9 -k -f "$VENDOR_IMG" -o "$VENDOR_IMG.zst"
(cd "$OUT_DIR" && sha256sum vendor.img | tee vendor.img.sha256)
VENDOR_ZST_BYTES="$(stat -c '%s' "$VENDOR_IMG.zst")"
rm -f "$VENDOR_IMG"

{
	printf 'staged_payload_mib=%s\n' "$STAGED_MB"
	printf 'vendor_img_size_mb=%s\n' "$VENDOR_IMG_SIZE_MB"
	printf 'vendor_img_bytes=%s\n' "$VENDOR_RAW_BYTES"
	printf 'vendor_img_zst_bytes=%s\n' "$VENDOR_ZST_BYTES"
	printf 'elf_count=%s\n' "$ELF_COUNT"
	printf 'block_size=%s\n' "$BLK_SZ"
	printf 'ndk_revision=%s\n' "$(sed -n 's/^Pkg.Revision *= *//p' "$NDK_ROOT/source.properties")"
} >"$OUT_DIR/vendor-build-summary.txt"

# Diagnostic program for the QEMU smoke test, next to the image and not in it
install -m 0755 "$WORK/w737-gralloc-test" "$OUT_DIR/w737-gralloc-test"

(
	cd "$OUT_DIR"
	sha256sum vendor.img.zst vendor.img.sha256 w737-gralloc-test gralloc-handle-binaries.txt \
		vendor-files.manifest vendor-build-summary.txt >SHA256SUMS
)
ls -lh "$OUT_DIR"
cat "$OUT_DIR/vendor-build-summary.txt"
cat "$OUT_DIR/SHA256SUMS"
printf 'build-vendor-img: OK\n'
