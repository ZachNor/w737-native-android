#!/usr/bin/env bash
# build-vendor-components.sh - Cross-compile open-source Android 16 ARM64 (Bionic)
# graphics, display, camera, QRTR/modem, and FastRPC userspace components for W737:
#   - libdrm 2.4.134 + Mesa 25.3.6 (freedreno GLES/EGL/GBM + turnip Vulkan)
#   - drm_hwcomposer (Android 16 HWC3 AIDL V4 via Freedesktop aospless container)
#   - libcamera 0.7.2 Android Camera HAL v3 (simple + softISP + static deps)
#   - linux-msm qrtr 1.2 + rmtfs 1.3 + tqftpserv 1.3
#   - linux-msm hexagonrpc 0.5.0 (libhexagonrpc + hexagonrpcd)
#   - wpa_supplicant (LineageOS 23.2, AIDL ISupplicant V4) via build-wpa-supplicant.sh
#
# Usage:
#   bash tools/phase2a/build-vendor-components.sh <NDK_ROOT> <API_LEVEL> <SOURCES_DIR> <STAGE_DIR> <WORK_DIR>

set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"
DEV_DIR="$REPO_ROOT/device/samsung/w737"

NDK_ROOT="${1:-}"
API_LEVEL="${2:-}"
SOURCES_DIR="${3:-}"
STAGE_DIR="${4:-}"
WORK_DIR="${5:-}"

die() {
	printf 'build-vendor-components: ERROR: %s\n' "$*" >&2
	exit 1
}

[ -d "$NDK_ROOT" ] || die "NDK_ROOT not found: $NDK_ROOT"
[ -n "$API_LEVEL" ] || die "API_LEVEL is required"
[ -d "$SOURCES_DIR" ] || die "SOURCES_DIR not found: $SOURCES_DIR"
[ -d "$STAGE_DIR" ] || die "STAGE_DIR not found: $STAGE_DIR"
[ -d "$WORK_DIR" ] || die "WORK_DIR not found: $WORK_DIR"

NDK_BIN="$NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin"
SYSROOT_LIB="$NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android"
CC64="$NDK_BIN/aarch64-linux-android${API_LEVEL}-clang"
CXX64="$NDK_BIN/aarch64-linux-android${API_LEVEL}-clang++"
CC32="$NDK_BIN/armv7a-linux-androideabi${API_LEVEL}-clang"
CXX32="$NDK_BIN/armv7a-linux-androideabi${API_LEVEL}-clang++"
AR="$NDK_BIN/llvm-ar"
RANLIB="$NDK_BIN/llvm-ranlib"
STRIP="$NDK_BIN/llvm-strip"
NPROC="$(nproc)"

[ -x "$CC64" ] || die "Missing NDK C compiler: $CC64"
[ -x "$CXX64" ] || die "Missing NDK C++ compiler: $CXX64"
[ -x "$CC32" ] || die "Missing NDK 32-bit C compiler: $CC32"
[ -x "$CXX32" ] || die "Missing NDK 32-bit C++ compiler: $CXX32"
[ -f "$SYSROOT_LIB/libc++_shared.so" ] || die "Missing NDK libc++_shared.so: $SYSROOT_LIB/libc++_shared.so"

for tool in cmake docker make ninja patchelf python3 tar xz; do
	command -v "$tool" >/dev/null 2>&1 || die "Required host tool not found: $tool"
done

AOSPLESS_IMAGE="registry.freedesktop.org/drm-hwcomposer/drm-hwcomposer/ubuntu/x86_64_aospless:20250815_a16--aec7a6ce7bb38902c70641526f6611e27141784a"

CROSS_PREFIX="$WORK_DIR/cross-prefix"
mkdir -p \
	"$CROSS_PREFIX/bin" \
	"$CROSS_PREFIX/include" \
	"$CROSS_PREFIX/lib/pkgconfig" \
	"$CROSS_PREFIX/lib64/pkgconfig" \
	"$CROSS_PREFIX/share/pkgconfig" \
	"$STAGE_DIR/bin/hw" \
	"$STAGE_DIR/etc/init" \
	"$STAGE_DIR/etc/vintf/manifest" \
	"$STAGE_DIR/lib/hw" \
	"$STAGE_DIR/lib64/egl" \
	"$STAGE_DIR/lib64/hw" \
	"$STAGE_DIR/lib64/libcamera/ipa" \
	"$STAGE_DIR/libexec/libcamera"

printf '=== [components 0/8] Setting up isolated Meson/Python toolchain & cross-files ===\n'
PYVENV="$WORK_DIR/pyvenv"
python3 -m venv "$PYVENV"
"$PYVENV/bin/pip" install --quiet --upgrade pip
"$PYVENV/bin/pip" install --quiet "meson==1.12.1" mako pyyaml jinja2 ply packaging
export PATH="$PYVENV/bin:$PATH"
printf 'Using Meson %s\n' "$(meson --version)"

PKG_WRAPPER="$WORK_DIR/cross-pkg-config"
cat >"$PKG_WRAPPER" <<EOF
#!/bin/sh
export PKG_CONFIG_LIBDIR="${CROSS_PREFIX}/lib/pkgconfig:${CROSS_PREFIX}/lib64/pkgconfig:${CROSS_PREFIX}/share/pkgconfig"
unset PKG_CONFIG_PATH PKG_CONFIG_SYSROOT_DIR
exec /usr/bin/pkg-config "\$@"
EOF
chmod 0755 "$PKG_WRAPPER"

CROSS_FILE="$WORK_DIR/android-aarch64.ini"
cat >"$CROSS_FILE" <<EOF
[binaries]
c = '$CC64'
cpp = '$CXX64'
ar = '$AR'
ranlib = '$RANLIB'
strip = '$STRIP'
pkg-config = '$PKG_WRAPPER'
c_ld = 'lld'
cpp_ld = 'lld'

[built-in options]
c_args = ['-I${CROSS_PREFIX}/include']
cpp_args = ['-I${CROSS_PREFIX}/include']
c_link_args = ['-L${CROSS_PREFIX}/lib', '-L${CROSS_PREFIX}/lib64']
cpp_link_args = ['-L${CROSS_PREFIX}/lib', '-L${CROSS_PREFIX}/lib64']

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'
EOF

MESA_CROSS_FILE="$WORK_DIR/android-aarch64-mesa.ini"
cat >"$MESA_CROSS_FILE" <<EOF
[binaries]
c = '$CC64'
cpp = '$CXX64'
ar = '$AR'
ranlib = '$RANLIB'
strip = '$STRIP'
pkg-config = '$PKG_WRAPPER'
c_ld = 'lld'
cpp_ld = 'lld'

[built-in options]
c_args = ['-I${CROSS_PREFIX}/include']
cpp_args = ['-I${CROSS_PREFIX}/include', '-fno-exceptions', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables']
c_link_args = ['-L${CROSS_PREFIX}/lib', '-L${CROSS_PREFIX}/lib64']
cpp_link_args = ['-L${CROSS_PREFIX}/lib', '-L${CROSS_PREFIX}/lib64', '-static-libstdc++']

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'
EOF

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

# ------------------------------------------------------------------------------
# [0/6] zlib 1.3.1 (ARM64 + ARM32 /vendor/lib[64]/libz.so for sphal Mesa/Vulkan)
# ------------------------------------------------------------------------------
printf '=== [components 0/6] Cross-compiling zlib 1.3.1 (ARM64 + ARM32 libz.so) ===\n'
SRC="$WORK_DIR/src-zlib"
extract_tar "$SOURCES_DIR/zlib-1.3.1.tar.gz" "$SRC"
ZLIB_SRCS=(
	"$SRC/adler32.c" "$SRC/compress.c" "$SRC/crc32.c" "$SRC/deflate.c"
	"$SRC/gzclose.c" "$SRC/gzlib.c" "$SRC/gzread.c" "$SRC/gzwrite.c"
	"$SRC/infback.c" "$SRC/inffast.c" "$SRC/inflate.c" "$SRC/inftrees.c"
	"$SRC/trees.c" "$SRC/uncompr.c" "$SRC/zutil.c"
)
"$CC64" -O2 -fPIC -DHAVE_HIDDEN -DHAVE_UNISTD_H -DHAVE_STDARG_H -D_LARGEFILE64_SOURCE=1 \
	-shared -Wl,-soname,libz.so -Wl,--as-needed \
	-I"$SRC" "${ZLIB_SRCS[@]}" \
	-o "$STAGE_DIR/lib64/libz.so"
strip_and_fix_soname "$STAGE_DIR/lib64/libz.so" "libz.so"
normalize_needed_versions "$STAGE_DIR/lib64/libz.so"
"$CC32" -O2 -fPIC -DHAVE_HIDDEN -DHAVE_UNISTD_H -DHAVE_STDARG_H -D_LARGEFILE64_SOURCE=1 \
	-shared -Wl,-soname,libz.so -Wl,--as-needed \
	-I"$SRC" "${ZLIB_SRCS[@]}" \
	-o "$STAGE_DIR/lib/libz.so"
strip_and_fix_soname "$STAGE_DIR/lib/libz.so" "libz.so"
normalize_needed_versions "$STAGE_DIR/lib/libz.so"
rm -rf "$SRC"

# ------------------------------------------------------------------------------
# [1/6] libdrm 2.4.134
# ------------------------------------------------------------------------------
printf '=== [components 1/6] Cross-compiling libdrm 2.4.134 (freedreno) ===\n'
SRC="$WORK_DIR/src-libdrm"
BLD="$WORK_DIR/bld-libdrm"
extract_tar "$SOURCES_DIR/libdrm-2.4.134.tar.xz" "$SRC"
meson setup "$BLD" "$SRC" \
	--cross-file "$CROSS_FILE" \
	-Dbuildtype=release \
	-Dfreedreno=enabled \
	-Dfreedreno-kgsl=false \
	-Dintel=disabled \
	-Dradeon=disabled \
	-Damdgpu=disabled \
	-Dnouveau=disabled \
	-Dvmwgfx=disabled \
	-Dvc4=disabled \
	-Detnaviv=disabled \
	-Dvalgrind=disabled \
	-Dman-pages=disabled \
	-Dcairo-tests=disabled \
	-Dtests=false \
	-Dudev=false \
	-Dprefix="$CROSS_PREFIX" \
	-Dlibdir=lib
meson compile -C "$BLD" -j"$NPROC"
meson install -C "$BLD"

# Normalize SONAMEs to unversioned .so for Android Bionic before Mesa links against them
cp -L "$CROSS_PREFIX/lib/libdrm.so" "$CROSS_PREFIX/lib/libdrm.so.real"
mv -f "$CROSS_PREFIX/lib/libdrm.so.real" "$CROSS_PREFIX/lib/libdrm.so"
patchelf --set-soname libdrm.so "$CROSS_PREFIX/lib/libdrm.so"

cp -L "$CROSS_PREFIX/lib/libdrm_freedreno.so" "$CROSS_PREFIX/lib/libdrm_freedreno.so.real"
mv -f "$CROSS_PREFIX/lib/libdrm_freedreno.so.real" "$CROSS_PREFIX/lib/libdrm_freedreno.so"
patchelf --set-soname libdrm_freedreno.so "$CROSS_PREFIX/lib/libdrm_freedreno.so"
normalize_needed_versions "$CROSS_PREFIX/lib/libdrm_freedreno.so"

install -m 0644 "$CROSS_PREFIX/lib/libdrm.so" "$STAGE_DIR/lib64/libdrm.so"
install -m 0644 "$CROSS_PREFIX/lib/libdrm_freedreno.so" "$STAGE_DIR/lib64/libdrm_freedreno.so"
strip_and_fix_soname "$STAGE_DIR/lib64/libdrm.so" libdrm.so
strip_and_fix_soname "$STAGE_DIR/lib64/libdrm_freedreno.so" libdrm_freedreno.so
rm -rf "$SRC" "$BLD"

# ------------------------------------------------------------------------------
# [2/6] Mesa 25.3.6 (freedreno GLES/EGL/GBM + turnip Vulkan)
# ------------------------------------------------------------------------------
printf '=== [components 2/6] Cross-compiling Mesa 25.3.6 (freedreno + turnip) ===\n'
SRC="$WORK_DIR/src-mesa"
BLD="$WORK_DIR/bld-mesa"
INST="$WORK_DIR/inst-mesa"
extract_tar "$SOURCES_DIR/mesa-25.3.6.tar.xz" "$SRC"
meson setup "$BLD" "$SRC" \
	--cross-file "$MESA_CROSS_FILE" \
	-Dbuildtype=release \
	-Dplatforms=android \
	-Dplatform-sdk-version="$API_LEVEL" \
	-Dandroid-stub=true \
	-Dandroid-libbacktrace=disabled \
	-Dgallium-drivers=freedreno \
	-Dvulkan-drivers=freedreno \
	-Dfreedreno-kmds=msm \
	-Degl=enabled \
	-Dgles1=enabled \
	-Dgles2=enabled \
	-Dgbm=enabled \
	-Degl-lib-suffix=_mesa \
	-Dglx=disabled \
	-Dglvnd=disabled \
	-Dllvm=disabled \
	-Dzstd=disabled \
	-Dxmlconfig=disabled \
	-Dvalgrind=disabled \
	-Dlibunwind=disabled \
	-Dbuild-tests=false \
	-Dprefix=/vendor \
	-Dlibdir=lib64
meson compile -C "$BLD" -j"$NPROC"
rm -rf "$INST"
DESTDIR="$INST" meson install -C "$BLD"

printf 'Installed Mesa files:\n'
find "$INST" -maxdepth 5 \( -type f -o -type l \) | sort

stage_mesa_egl() {
	local out_base="$1"
	local cand
	shift
	local found=""
	for cand in "$@"; do
		found="$(find "$INST" \( -type f -o -type l \) -name "${cand}.so*" | sort | head -n 1 || true)"
		if [ -n "$found" ]; then
			break
		fi
	done
	[ -n "$found" ] || die "Mesa output missing: ${out_base}.so"
	cp -L "$found" "$STAGE_DIR/lib64/egl/${out_base}.so"
	strip_and_fix_soname "$STAGE_DIR/lib64/egl/${out_base}.so" "${out_base}.so"
	normalize_needed_versions "$STAGE_DIR/lib64/egl/${out_base}.so"
}

stage_mesa_egl "libEGL_mesa" "libEGL_mesa" "libEGL"
stage_mesa_egl "libGLESv1_CM_mesa" "libGLESv1_CM_mesa" "libGLESv1_CM"
stage_mesa_egl "libGLESv2_mesa" "libGLESv2_mesa" "libGLESv2"

# Stage libgbm_mesa.so / libgbm.so and gbm/dri_gbm.so
GBM_MESA_FOUND="$(find "$INST" \( -type f -o -type l \) -name 'libgbm_mesa.so*' | sort | head -n 1 || true)"
GBM_FOUND="$(find "$INST" \( -type f -o -type l \) -name 'libgbm.so*' | sort | head -n 1 || true)"
if [ -n "$GBM_MESA_FOUND" ]; then
	cp -L "$GBM_MESA_FOUND" "$STAGE_DIR/lib64/libgbm_mesa.so"
	strip_and_fix_soname "$STAGE_DIR/lib64/libgbm_mesa.so" "libgbm_mesa.so"
	normalize_needed_versions "$STAGE_DIR/lib64/libgbm_mesa.so"
	if [ -n "$GBM_FOUND" ]; then
		cp -L "$GBM_FOUND" "$STAGE_DIR/lib64/libgbm.so"
		strip_and_fix_soname "$STAGE_DIR/lib64/libgbm.so" "libgbm.so"
		normalize_needed_versions "$STAGE_DIR/lib64/libgbm.so"
	else
		ln -sf libgbm_mesa.so "$STAGE_DIR/lib64/libgbm.so"
	fi
elif [ -n "$GBM_FOUND" ]; then
	cp -L "$GBM_FOUND" "$STAGE_DIR/lib64/libgbm.so"
	strip_and_fix_soname "$STAGE_DIR/lib64/libgbm.so" "libgbm.so"
	normalize_needed_versions "$STAGE_DIR/lib64/libgbm.so"
else
	die "Mesa output missing: libgbm_mesa.so / libgbm.so"
fi

if [ -d "$INST/vendor/lib64/gbm" ]; then
	mkdir -p "$STAGE_DIR/lib64/gbm"
	while IFS= read -r gbm_mod; do
		[ -n "$gbm_mod" ] || continue
		gmname="$(basename "$gbm_mod")"
		cp -L "$gbm_mod" "$STAGE_DIR/lib64/gbm/$gmname"
		strip_and_fix_soname "$STAGE_DIR/lib64/gbm/$gmname" "$gmname"
		normalize_needed_versions "$STAGE_DIR/lib64/gbm/$gmname"
	done < <(find "$INST/vendor/lib64/gbm" \( -type f -o -type l \) -name '*.so*' | sort)
fi

GLAPI_FOUND="$(find "$INST" \( -type f -o -type l \) -name 'libglapi.so*' | sort | head -n 1 || true)"
if [ -n "$GLAPI_FOUND" ]; then
	cp -L "$GLAPI_FOUND" "$STAGE_DIR/lib64/libglapi.so"
	strip_and_fix_soname "$STAGE_DIR/lib64/libglapi.so" "libglapi.so"
	normalize_needed_versions "$STAGE_DIR/lib64/libglapi.so"
fi

while IFS= read -r gal; do
	[ -n "$gal" ] || continue
	gname="$(basename "$gal")"
	cp -L "$gal" "$STAGE_DIR/lib64/$gname"
	strip_and_fix_soname "$STAGE_DIR/lib64/$gname" "$gname"
	normalize_needed_versions "$STAGE_DIR/lib64/$gname"
done < <(find "$INST" \( -type f -o -type l \) -name 'libgallium*.so*' | sort)

if [ -d "$INST/vendor/lib64/dri" ]; then
	mkdir -p "$STAGE_DIR/lib64/dri"
	while IFS= read -r dri; do
		[ -n "$dri" ] || continue
		dname="$(basename "$dri")"
		cp -L "$dri" "$STAGE_DIR/lib64/dri/$dname"
		strip_and_fix_soname "$STAGE_DIR/lib64/dri/$dname"
		normalize_needed_versions "$STAGE_DIR/lib64/dri/$dname"
	done < <(find "$INST/vendor/lib64/dri" \( -type f -o -type l \) -name '*.so*' | sort)
fi

VULKAN_FD="$(find "$INST" \( -type f -o -type l \) -name 'libvulkan_freedreno.so*' | sort | head -n 1 || true)"
[ -n "$VULKAN_FD" ] || die "Mesa Turnip output missing: libvulkan_freedreno.so"
cp -L "$VULKAN_FD" "$STAGE_DIR/lib64/hw/vulkan.freedreno.so"
strip_and_fix_soname "$STAGE_DIR/lib64/hw/vulkan.freedreno.so" "vulkan.freedreno.so"
normalize_needed_versions "$STAGE_DIR/lib64/hw/vulkan.freedreno.so"

# Stage any Mesa subproject runtime libraries (e.g. libxml2.so) actually referenced in DT_NEEDED
for extra_lib in libxml2.so libarchive.so; do
	if find "$STAGE_DIR/lib64" -type f -name '*.so' -print0 | xargs -0 -r patchelf --print-needed 2>/dev/null | grep -q "^${extra_lib}"; then
		EXTRA_FOUND="$(find "$INST/vendor/lib64" \( -type f -o -type l \) -name "${extra_lib}*" | sort | head -n 1 || true)"
		if [ -n "$EXTRA_FOUND" ]; then
			cp -L "$EXTRA_FOUND" "$STAGE_DIR/lib64/${extra_lib}"
			strip_and_fix_soname "$STAGE_DIR/lib64/${extra_lib}" "${extra_lib}"
			normalize_needed_versions "$STAGE_DIR/lib64/${extra_lib}"
		fi
	fi
done

# Re-normalize staged Mesa libs in case any EGL/GLES lib references libgbm/libglapi
for f in "$STAGE_DIR"/lib64/*.so "$STAGE_DIR"/lib64/egl/*.so "$STAGE_DIR"/lib64/hw/*.so; do
	if [ ! -f "$f" ] || [ -L "$f" ]; then
		continue
	fi
	normalize_needed_versions "$f"
done

rm -rf "$SRC" "$BLD" "$INST"

# ------------------------------------------------------------------------------
# [3/6] drm_hwcomposer (Android 16 HWC3 AIDL V4 via Freedesktop aospless container)
# ------------------------------------------------------------------------------
printf '=== [components 3/6] Building drm_hwcomposer HWC3 (Android 16 aospless ARM64) ===\n'
SRC="$WORK_DIR/src-drmhwc"
OUT="$WORK_DIR/out-drmhwc"
extract_tar "$SOURCES_DIR/drm-hwcomposer-3fc5c3d4bd.tar.gz" "$SRC"
mkdir -p "$OUT"
HOST_UID="$(id -u)"
HOST_GID="$(id -g)"
docker run --rm \
	-v "$SRC:/work/src:ro" \
	-v "$OUT:/work/out" \
	"$AOSPLESS_IMAGE" \
	bash -lc "set -euo pipefail; rm -rf /aospless_arm64/src; ln -s /work/src /aospless_arm64/src; make -C /aospless_arm64 install STD=gnu++23; cp -a /aospless_arm64/install/. /work/out/; chown -R ${HOST_UID}:${HOST_GID} /work/out"

printf 'Installed drm_hwcomposer files:\n'
find "$OUT" -type f | sort

HWC_BIN="$(find "$OUT" -type f -name 'android.hardware.composer.hwc3-service.drm' | head -n 1 || true)"
HWC_RC="$(find "$OUT" -type f -name 'hwc3-drm.rc' | head -n 1 || true)"
HWC_XML="$(find "$OUT" -type f -name 'hwc3-drm.xml' | head -n 1 || true)"
[ -n "$HWC_BIN" ] || die "drm_hwcomposer binary missing after aospless build"
[ -n "$HWC_RC" ] || die "hwc3-drm.rc missing after aospless build"
[ -n "$HWC_XML" ] || die "hwc3-drm.xml missing after aospless build"

install -m 0755 "$HWC_BIN" "$STAGE_DIR/bin/hw/android.hardware.composer.hwc3-service.drm"
install -m 0644 "$HWC_RC" "$STAGE_DIR/etc/init/hwc3-drm.rc"
if ! grep -q '^[[:space:]]*seclabel[[:space:]]' "$STAGE_DIR/etc/init/hwc3-drm.rc"; then
	printf '    seclabel u:r:vendor_init:s0\n' >>"$STAGE_DIR/etc/init/hwc3-drm.rc"
fi
install -m 0644 "$HWC_XML" "$STAGE_DIR/etc/vintf/manifest/hwc3-drm.xml"
printf 'drm_hwcomposer dynamic dependencies:\n'
readelf -d "$STAGE_DIR/bin/hw/android.hardware.composer.hwc3-service.drm" | grep -E 'NEEDED|RUNPATH|RPATH' || true
rm -rf "$SRC" "$OUT"

# ------------------------------------------------------------------------------
# [4/6] libcamera 0.7.2 Android Camera HAL v3 + static deps (yaml, exif, jpeg, yuv)
# ------------------------------------------------------------------------------
printf '=== [components 4/6] Cross-compiling libcamera 0.7.2 Android HAL v3 + static deps ===\n'

# 4a. libyaml 0.2.5 (static -fPIC)
SRC="$WORK_DIR/src-yaml"
extract_tar "$SOURCES_DIR/yaml-0.2.5.tar.gz" "$SRC"
(
	cd "$SRC"
	./configure \
		--host=aarch64-linux-android \
		--prefix="$CROSS_PREFIX" \
		--disable-shared \
		--enable-static \
		CC="$CC64" \
		AR="$AR" \
		RANLIB="$RANLIB" \
		CFLAGS="-O2 -fPIC"
	make -j"$NPROC"
	make install
)
rm -rf "$SRC"

# 4b. libexif 0.6.26 (static -fPIC)
SRC="$WORK_DIR/src-exif"
extract_tar "$SOURCES_DIR/libexif-0.6.26.tar.xz" "$SRC"
(
	cd "$SRC"
	./configure \
		--host=aarch64-linux-android \
		--prefix="$CROSS_PREFIX" \
		--disable-shared \
		--enable-static \
		--disable-docs \
		--disable-nls \
		CC="$CC64" \
		AR="$AR" \
		RANLIB="$RANLIB" \
		CFLAGS="-O2 -fPIC"
	make -j"$NPROC"
	make install
)
rm -rf "$SRC"

# 4c. libjpeg-turbo 3.1.0 (static -fPIC)
SRC="$WORK_DIR/src-jpeg"
BLD="$WORK_DIR/bld-jpeg"
extract_tar "$SOURCES_DIR/libjpeg-turbo-3.1.0.tar.gz" "$SRC"
cmake -S "$SRC" -B "$BLD" -G Ninja \
	-DCMAKE_TOOLCHAIN_FILE="$NDK_ROOT/build/cmake/android.toolchain.cmake" \
	-DANDROID_ABI=arm64-v8a \
	-DANDROID_PLATFORM="android-${API_LEVEL}" \
	-DCMAKE_INSTALL_PREFIX="$CROSS_PREFIX" \
	-DCMAKE_INSTALL_LIBDIR=lib \
	-DENABLE_SHARED=OFF \
	-DENABLE_STATIC=ON \
	-DCMAKE_POSITION_INDEPENDENT_CODE=ON \
	-DWITH_TURBOJPEG=OFF
cmake --build "$BLD" -j"$NPROC"
cmake --install "$BLD"
rm -rf "$SRC" "$BLD"

# 4d. libyuv (static -fPIC + pkg-config)
SRC="$WORK_DIR/src-yuv"
BLD="$WORK_DIR/bld-yuv"
extract_tar "$SOURCES_DIR/libyuv-500f45652c.tar.gz" "$SRC"
cmake -S "$SRC" -B "$BLD" -G Ninja \
	-DCMAKE_TOOLCHAIN_FILE="$NDK_ROOT/build/cmake/android.toolchain.cmake" \
	-DANDROID_ABI=arm64-v8a \
	-DANDROID_PLATFORM="android-${API_LEVEL}" \
	-DCMAKE_POSITION_INDEPENDENT_CODE=ON \
	-DCMAKE_BUILD_TYPE=Release
cmake --build "$BLD" --target yuv -j"$NPROC"
cp -a "$SRC/include/." "$CROSS_PREFIX/include/"
install -m 0644 "$BLD/libyuv.a" "$CROSS_PREFIX/lib/libyuv.a"
cat >"$CROSS_PREFIX/lib/pkgconfig/libyuv.pc" <<EOF
prefix=${CROSS_PREFIX}
exec_prefix=\${prefix}
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: libyuv
Description: YUV scaling and conversion library
Version: 1900
Libs: -L\${libdir} -lyuv -ljpeg -lc++_shared
Cflags: -I\${includedir}
EOF
rm -rf "$SRC" "$BLD"

# 4e. libcamera 0.7.2 (Android HAL v3 + simple pipeline + softISP IPA)
SRC="$WORK_DIR/src-libcamera"
BLD="$WORK_DIR/bld-libcamera"
INST="$WORK_DIR/inst-libcamera"
extract_tar "$SOURCES_DIR/libcamera-0.7.2.tar.gz" "$SRC"
meson setup "$BLD" "$SRC" \
	--cross-file "$CROSS_FILE" \
	-Dbuildtype=release \
	-Dwerror=false \
	-Dandroid=enabled \
	-Dandroid_platform=generic \
	-Dpipelines=simple \
	-Dipas=simple \
	-Dudev=disabled \
	-Dv4l2=disabled \
	-Dcam=disabled \
	-Dqcam=disabled \
	-Dgstreamer=disabled \
	-Dpycamera=disabled \
	-Ddocumentation=disabled \
	-Dtest=false \
	-Dtracing=disabled \
	-Dlc-compliance=disabled \
	-Dlibdw=disabled \
	-Dlibunwind=disabled \
	-Dsoftisp-gpu=disabled \
	-Dprefix=/vendor \
	-Dlibdir=lib64 \
	-Dsysconfdir=/vendor/etc \
	-Ddatadir=/vendor/share
meson compile -C "$BLD" -j"$NPROC"
rm -rf "$INST"
DESTDIR="$INST" meson install -C "$BLD"

printf 'Installed libcamera files:\n'
find "$INST" -maxdepth 6 \( -type f -o -type l \) | sort

LIBCAM_SO="$(find "$INST" \( -type f -o -type l \) -name 'libcamera.so*' | sort | head -n 1 || true)"
LIBCAM_BASE_SO="$(find "$INST" \( -type f -o -type l \) -name 'libcamera-base.so*' | sort | head -n 1 || true)"
LIBCAM_HAL_SO="$(find "$INST" \( -type f -o -type l \) -name 'libcamera-hal.so*' | sort | head -n 1 || true)"
IPA_SOFT_SO="$(find "$INST" \( -type f -o -type l \) -name 'ipa_soft_simple.so*' | sort | head -n 1 || true)"
IPA_PROXY_BIN="$(find "$INST" -type f -name 'simple_ipa_proxy' | sort | head -n 1 || true)"

[ -n "$LIBCAM_SO" ] || die "libcamera.so missing"
[ -n "$LIBCAM_BASE_SO" ] || die "libcamera-base.so missing"
[ -n "$LIBCAM_HAL_SO" ] || die "libcamera-hal.so missing"
[ -n "$IPA_SOFT_SO" ] || die "ipa_soft_simple.so missing"

cp -L "$LIBCAM_BASE_SO" "$STAGE_DIR/lib64/libcamera-base.so"
strip_and_fix_soname "$STAGE_DIR/lib64/libcamera-base.so" "libcamera-base.so"

cp -L "$LIBCAM_SO" "$STAGE_DIR/lib64/libcamera.so"
strip_and_fix_soname "$STAGE_DIR/lib64/libcamera.so" "libcamera.so"
normalize_needed_versions "$STAGE_DIR/lib64/libcamera.so"

cp -L "$LIBCAM_HAL_SO" "$STAGE_DIR/lib64/hw/camera.libcamera.so"
strip_and_fix_soname "$STAGE_DIR/lib64/hw/camera.libcamera.so" "camera.libcamera.so"
normalize_needed_versions "$STAGE_DIR/lib64/hw/camera.libcamera.so"
ln -sf hw/camera.libcamera.so "$STAGE_DIR/lib64/libcamera-hal.so"

cp -L "$IPA_SOFT_SO" "$STAGE_DIR/lib64/libcamera/ipa/ipa_soft_simple.so"
strip_and_fix_soname "$STAGE_DIR/lib64/libcamera/ipa/ipa_soft_simple.so" "ipa_soft_simple.so"
normalize_needed_versions "$STAGE_DIR/lib64/libcamera/ipa/ipa_soft_simple.so"

if [ -n "$IPA_PROXY_BIN" ]; then
	install -m 0755 "$IPA_PROXY_BIN" "$STAGE_DIR/libexec/libcamera/simple_ipa_proxy"
	"$STRIP" --strip-unneeded "$STAGE_DIR/libexec/libcamera/simple_ipa_proxy" 2>/dev/null || true
	normalize_needed_versions "$STAGE_DIR/libexec/libcamera/simple_ipa_proxy"
fi

# Bundle NDK libc++_shared.so for libcamera + libyuv C++ runtime
install -m 0644 "$SYSROOT_LIB/libc++_shared.so" "$STAGE_DIR/lib64/libc++_shared.so"
strip_and_fix_soname "$STAGE_DIR/lib64/libc++_shared.so" "libc++_shared.so"
rm -rf "$SRC" "$BLD" "$INST"

# ------------------------------------------------------------------------------
# [5/6] qrtr 1.2 + tqftpserv 1.3 + rmtfs 1.3
# ------------------------------------------------------------------------------
printf '=== [components 5/6] Cross-compiling qrtr 1.2, tqftpserv 1.3, and rmtfs 1.3 ===\n'

# 5a. qrtr 1.2
SRC="$WORK_DIR/src-qrtr"
BLD="$WORK_DIR/bld-qrtr"
extract_tar "$SOURCES_DIR/qrtr-1.2.tar.gz" "$SRC"
meson setup "$BLD" "$SRC" \
	--cross-file "$CROSS_FILE" \
	-Dbuildtype=release \
	-Dsystemd-service=disabled \
	-Dqrtr-ns=enabled \
	-Dprefix="$CROSS_PREFIX" \
	-Dlibdir=lib
meson compile -C "$BLD" -j"$NPROC"
meson install -C "$BLD"

cp -L "$CROSS_PREFIX/lib/libqrtr.so" "$CROSS_PREFIX/lib/libqrtr.so.real"
mv -f "$CROSS_PREFIX/lib/libqrtr.so.real" "$CROSS_PREFIX/lib/libqrtr.so"
patchelf --set-soname libqrtr.so "$CROSS_PREFIX/lib/libqrtr.so"

install -m 0644 "$CROSS_PREFIX/lib/libqrtr.so" "$STAGE_DIR/lib64/libqrtr.so"
strip_and_fix_soname "$STAGE_DIR/lib64/libqrtr.so" "libqrtr.so"
for qbin in qrtr-ns qrtr-lookup qrtr-cfg; do
	if [ -x "$CROSS_PREFIX/bin/$qbin" ]; then
		install -m 0755 "$CROSS_PREFIX/bin/$qbin" "$STAGE_DIR/bin/$qbin"
		"$STRIP" --strip-unneeded "$STAGE_DIR/bin/$qbin" 2>/dev/null || true
		normalize_needed_versions "$STAGE_DIR/bin/$qbin"
	fi
done
rm -rf "$SRC" "$BLD"

# 5b. tqftpserv 1.3
SRC="$WORK_DIR/src-tqftpserv"
BLD="$WORK_DIR/bld-tqftpserv"
extract_tar "$SOURCES_DIR/tqftpserv-1.3.tar.gz" "$SRC"
meson setup "$BLD" "$SRC" \
	--cross-file "$CROSS_FILE" \
	-Dbuildtype=release \
	-Dprefix=/vendor
meson compile -C "$BLD" -j"$NPROC"
[ -x "$BLD/tqftpserv" ] || die "tqftpserv binary missing"
install -m 0755 "$BLD/tqftpserv" "$STAGE_DIR/bin/tqftpserv"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/tqftpserv" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/tqftpserv"
rm -rf "$SRC" "$BLD"

# 5c. rmtfs 1.3 (compiled with -DANDROID matching upstream Android.bp, zero libudev)
SRC="$WORK_DIR/src-rmtfs"
extract_tar "$SOURCES_DIR/rmtfs-1.3.tar.gz" "$SRC"
"$CC64" -DANDROID -O2 -Wall -Wextra -fPIE -pie \
	-I"$CROSS_PREFIX/include" \
	"$SRC/qmi_rmtfs.c" \
	"$SRC/rmtfs.c" \
	"$SRC/rproc.c" \
	"$SRC/sharedmem.c" \
	"$SRC/storage.c" \
	"$SRC/util.c" \
	-L"$CROSS_PREFIX/lib" -lqrtr \
	-o "$STAGE_DIR/bin/rmtfs"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/rmtfs" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/rmtfs"
rm -rf "$SRC"

# ------------------------------------------------------------------------------
# [6/6] hexagonrpc 0.5.0 (libhexagonrpc + hexagonrpcd)
# ------------------------------------------------------------------------------
printf '=== [components 6/6] Cross-compiling hexagonrpc 0.5.0 (libhexagonrpc + hexagonrpcd) ===\n'
[ -f /usr/include/misc/fastrpc.h ] || die "Missing host Linux UAPI header /usr/include/misc/fastrpc.h"
mkdir -p "$CROSS_PREFIX/include/misc"
cp -f /usr/include/misc/fastrpc.h "$CROSS_PREFIX/include/misc/fastrpc.h"

SRC="$WORK_DIR/src-hexagonrpc"
BLD="$WORK_DIR/bld-hexagonrpc"
extract_tar "$SOURCES_DIR/hexagonrpc-0.5.0.tar.gz" "$SRC"
meson setup "$BLD" "$SRC" \
	--cross-file "$CROSS_FILE" \
	-Dbuildtype=release \
	-Dprefix=/vendor \
	-Dlibdir=lib64
meson compile -C "$BLD" -j"$NPROC" hexagonrpcd/hexagonrpcd

HEX_SO="$(find "$BLD/libhexagonrpc" -maxdepth 1 \( -type f -o -type l \) -name 'libhexagonrpc.so*' | sort | head -n 1 || true)"
[ -n "$HEX_SO" ] || die "libhexagonrpc.so missing"
[ -x "$BLD/hexagonrpcd/hexagonrpcd" ] || die "hexagonrpcd binary missing"

cp -L "$HEX_SO" "$STAGE_DIR/lib64/libhexagonrpc.so"
strip_and_fix_soname "$STAGE_DIR/lib64/libhexagonrpc.so" "libhexagonrpc.so"

install -m 0755 "$BLD/hexagonrpcd/hexagonrpcd" "$STAGE_DIR/bin/hexagonrpcd"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hexagonrpcd" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hexagonrpcd"
rm -rf "$SRC" "$BLD"

# ------------------------------------------------------------------------------
# [7/8] OpenSSL 3.5.0 static libcrypto.a (ARM64 Bionic for Software KeyMint)
# ------------------------------------------------------------------------------
printf '=== [components 7/8] Cross-compiling OpenSSL 3.5.0 static libcrypto.a (ARM64) ===\n'
SRC="$WORK_DIR/src-openssl"
extract_tar "$SOURCES_DIR/openssl-3.5.0.tar.gz" "$SRC"
(
	cd "$SRC"
	export ANDROID_NDK_ROOT="$NDK_ROOT"
	export PATH="$NDK_BIN:$PATH"
	./Configure android-arm64 \
		"-D__ANDROID_API__=${API_LEVEL}" \
		no-shared no-apps no-docs no-tests no-ssl3 no-comp \
		--prefix="$CROSS_PREFIX" \
		--libdir=lib
	make -j"$NPROC" build_libs
	make install_dev
)
[ -f "$CROSS_PREFIX/lib/libcrypto.a" ] || die "OpenSSL libcrypto.a missing"
[ -f "$CROSS_PREFIX/include/openssl/evp.h" ] || die "OpenSSL headers missing"
rm -rf "$SRC"

# ------------------------------------------------------------------------------
# [8/8] AIDL NDK Codegen & Compilation (KeyMint/Gatekeeper + Allocator V2 + IMapper V5)
# ------------------------------------------------------------------------------
printf '=== [components 8/8] Generating AIDL NDK stubs & compiling W737 KeyMint + Gralloc HALs ===\n'
AIDL_GEN="$WORK_DIR/aidl-gen"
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
	gen_pkg_host "$AIDL_GEN" android/hardware/wifi/common 2 44fb0463d3472a4652918312515607dca49fce56
	gen_pkg_host "$AIDL_GEN" android/hardware/wifi/supplicant 4 b6b6f91847316363ec67aa204f584aa141692277
	gen_pkg_host "$AIDL_GEN" android/hardware/common/fmq 1
	gen_pkg_host "$AIDL_GEN" android/media/audio/common 4 af71e6ae2c6861fc2b09bb477e7285e6777cd41c
	gen_pkg_host "$AIDL_GEN" android/media/audio/eraser 1 d0f24b98624bc07be92c5dc38302f967c522ff14
	gen_pkg_host "$AIDL_GEN" android/hardware/audio/common 4 0ee71d2de1a8f272238a96f6da793744e6dd3e60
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
			gen_pkg android/hardware/wifi/common 2
			gen_pkg android/hardware/wifi/supplicant 4
			gen_pkg android/hardware/common/fmq 1
			gen_pkg android/media/audio/common 4
			gen_pkg android/media/audio/eraser 1
			gen_pkg android/hardware/audio/common 4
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
AOSPLESS_INC="$WORK_DIR/aospless-inc"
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
"$AR" rcs "$WORK_DIR/libw737_binder_shim.a" "$WORK_DIR/w737_binder_shim.o"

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
AUDIO_AIDL_SRCS=()
while IFS= read -r f; do AUDIO_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/common" \
	"$AIDL_GEN/src/android/media/audio/common" \
	"$AIDL_GEN/src/android/media/audio/eraser" \
	"$AIDL_GEN/src/android/hardware/audio" \
	-name '*.cpp' | sort)
WIFI_AIDL_SRCS=()
while IFS= read -r f; do WIFI_AIDL_SRCS+=("$f"); done < <(find \
	"$AIDL_GEN/src/android/hardware/wifi" \
	-name '*.cpp' | sort)

build_aidl_lib "$WORK_DIR/libw737_keymint_aidl.a" "$WORK_DIR/obj-km-aidl" "${KEYMINT_AIDL_SRCS[@]}"
build_aidl_lib "$WORK_DIR/libw737_gfx_aidl.a" "$WORK_DIR/obj-gfx-aidl" "${COMMON_AIDL_SRCS[@]}" "${GRAPHICS_AIDL_SRCS[@]}"
build_aidl_lib "$WORK_DIR/libw737_health_aidl.a" "$WORK_DIR/obj-health-aidl" "${HEALTH_AIDL_SRCS[@]}"
build_aidl_lib "$WORK_DIR/libw737_light_aidl.a" "$WORK_DIR/obj-light-aidl" "${LIGHT_AIDL_SRCS[@]}"
build_aidl_lib "$WORK_DIR/libw737_audio_aidl.a" "$WORK_DIR/obj-audio-aidl" "${AUDIO_AIDL_SRCS[@]}"
build_aidl_lib "$WORK_DIR/libw737_wifi_aidl.a" "$WORK_DIR/obj-wifi-aidl" "${WIFI_AIDL_SRCS[@]}"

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

# 8b3. Native AIDL Audio Core V3 + Effect V3 Service
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIE -pie -static-libstdc++ \
	-I"$DEV_DIR/hardware/include" \
	-I"$AOSPLESS_INC" \
	-I"$AIDL_GEN/include" \
	"$DEV_DIR/hardware/audio/w737_audio_service.cpp" \
	"$WORK_DIR/libw737_audio_aidl.a" \
	-lbinder_ndk \
	"$WORK_DIR/libw737_binder_shim.a" \
	-llog -ldl \
	-o "$STAGE_DIR/bin/hw/android.hardware.audio-service.w737"
"$STRIP" --strip-unneeded "$STAGE_DIR/bin/hw/android.hardware.audio-service.w737" 2>/dev/null || true
normalize_needed_versions "$STAGE_DIR/bin/hw/android.hardware.audio-service.w737"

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

# 8d. Vendor runtime shims for Mesa 25.3.6 (sphal) & drm_hwcomposer HWC3 (AOSP std::__1 ABI)
"$CXX64" -std=c++20 -O2 -Wall -Wextra -Werror -fPIC -shared -static-libstdc++ \
	-Wl,-soname,libcutils.so -Wl,--as-needed \
	"$DEV_DIR/hardware/compat/w737_cutils.cpp" \
	-o "$STAGE_DIR/lib64/libcutils.so"
strip_and_fix_soname "$STAGE_DIR/lib64/libcutils.so" "libcutils.so"
normalize_needed_versions "$STAGE_DIR/lib64/libcutils.so"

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
		idx=0
		while IFS= read -r src; do
			obj="/tmp/c3-objs/u_${idx}.o"
			# shellcheck disable=SC2086
			$CXX $CPPFLAGS -I/work/hwc3-aidl/include -std=gnu++23 -O2 -Wall -Wno-unused-parameter -fPIC \
				-c "$src" -o "$obj"
			C3_OBJS+=("$obj")
			idx=$((idx + 1))
		done < <(find /work/hwc3-aidl/src -name "*.cpp" | sort)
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

rm -rf "$AIDL_GEN" "$AIDL_HWC3" "$HWC3_COMPAT_OUT" "$AOSPLESS_INC" \
	"$WORK_DIR/obj-km-aidl" "$WORK_DIR/obj-gfx-aidl" "$WORK_DIR/obj-health-aidl" "$WORK_DIR/obj-light-aidl" "$WORK_DIR/obj-audio-aidl" "$WORK_DIR/obj-wifi-aidl" \
	"$WORK_DIR/libw737_keymint_aidl.a" "$WORK_DIR/libw737_gfx_aidl.a" \
	"$WORK_DIR/libw737_health_aidl.a" "$WORK_DIR/libw737_light_aidl.a" "$WORK_DIR/libw737_audio_aidl.a" "$WORK_DIR/libw737_wifi_aidl.a" \
	"$WORK_DIR/w737_binder_shim.o" "$WORK_DIR/libw737_binder_shim.a"

printf 'build-vendor-components: OK\n'
