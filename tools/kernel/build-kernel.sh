#!/usr/bin/env bash
# build-kernel.sh - Deterministic, blob-free ARM64 Linux 6.12.107 kernel build for SM-W737PZ.
#
# Runs on ubuntu-24.04-arm in GitHub Actions (after tools/fetch-sources.sh all):
#   1. Unpacks linux-6.12.107.tar.xz and commits clean baseline.
#   2. Applies 3-layer patch series with zero fuzz + Layer A gb2 equivalence gate.
#   3. Merges defconfig + w737.fragment + android16.fragment + check-config.sh gate.
#   4. Compiles Image, modules, and W737 DTBs with LLVM=1 + ccache.
#   5. Runs dt-compare.sh against docs/reference/v1-running.dts.
#   6. Patches PE64 header via tools/pe/w737-pe-patch.py and runs mandatory check gate.
#   7. Packages stripped modules, DTBs, thin smoke initramfs, config, SOURCE.txt, SHA256SUMS.
#   8. Scans output artifact directory to guarantee zero proprietary blobs.

set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"

# shellcheck source=../../kernel/BASE
source "$REPO_ROOT/kernel/BASE"

SOURCES_DIR="${SOURCES_DIR:-$REPO_ROOT/build/sources}"
WORK_DIR="${WORK_DIR:-${RUNNER_TEMP:-$REPO_ROOT/build}/work-kernel}"
OUT_DIR="${OUT_DIR:-$REPO_ROOT/out/kernel-dist}"
LOCALVERSION_SUFFIX="${LOCALVERSION_SUFFIX:--w737-v2}"
JOBS="${JOBS:-$(nproc)}"

die() {
	printf 'build-kernel: ERROR: %s\n' "$*" >&2
	exit 1
}

TARBALL="$SOURCES_DIR/$KERNEL_TARBALL"
[ -f "$TARBALL" ] || die "missing kernel tarball $TARBALL (run tools/fetch-sources.sh all first)"
[ -d "$SOURCES_DIR/gb2-hw/root/usr/src" ] || die "missing extracted gb2-hw tree under $SOURCES_DIR"

export KBUILD_BUILD_TIMESTAMP=""
export KBUILD_BUILD_USER="w737"
export KBUILD_BUILD_HOST="github-actions"
export ARCH="arm64"

if command -v ccache >/dev/null 2>&1; then
	export CCACHE_DIR="${CCACHE_DIR:-$HOME/.cache/ccache}"
	export CCACHE_MAXSIZE="${CCACHE_MAXSIZE:-2G}"
	export CCACHE_COMPRESS="1"
	mkdir -p "$CCACHE_DIR"
	CC_ARG="ccache clang"
else
	CC_ARG="clang"
fi

rm -rf -- "$WORK_DIR" "$OUT_DIR"
mkdir -p -- "$WORK_DIR" "$OUT_DIR/dtbs"

printf '=== [1/8] Extracting %s ===\n' "$KERNEL_TARBALL"
tar -xf "$TARBALL" -C "$WORK_DIR"
KDIR="$WORK_DIR/linux-$KERNEL_VERSION"
[ -d "$KDIR" ] || die "expected extracted directory $KDIR"

printf '=== [2/8] Initializing baseline Git tree & applying 3-layer patch series ===\n'
git -C "$KDIR" init -q -b main
git -C "$KDIR" config user.name "W737 CI Builder"
git -C "$KDIR" config user.email "w737-ci@users.noreply.github.com"
git -C "$KDIR" config core.autocrlf false
git -C "$KDIR" add -A
git -C "$KDIR" commit -q -m "base: Linux $KERNEL_TAG"

bash "$SCRIPT_DIR/apply-patches.sh" "$KDIR" "$SOURCES_DIR"

printf '=== [3/8] Generating & gating kernel .config ===\n'
make -C "$KDIR" LLVM=1 CC="$CC_ARG" defconfig
(
	cd "$KDIR"
	ARCH=arm64 ./scripts/kconfig/merge_config.sh -m .config \
		"$REPO_ROOT/kernel/configs/w737.fragment" \
		"$REPO_ROOT/kernel/configs/android16.fragment"
)
make -C "$KDIR" LLVM=1 CC="$CC_ARG" olddefconfig
bash "$SCRIPT_DIR/check-config.sh" "$KDIR/.config"

printf '=== [4/8] Compiling Image, modules, and W737 DTBs (-j%s, LLVM=1) ===\n' "$JOBS"
make -C "$KDIR" -j"$JOBS" LLVM=1 CC="$CC_ARG" LOCALVERSION="$LOCALVERSION_SUFFIX" \
	Image \
	modules \
	qcom/sdm850-samsung-w737-gb2.dtb \
	qcom/sdm850-samsung-w737-stock119.dtb \
	qcom/sdm850-samsung-w737-hotplug.dtb \
	qcom/sdm850-samsung-w737-v2.dtb \
	qcom/sdm850-samsung-w737-v2-dp.dtb

KREL="$(make -s -C "$KDIR" LLVM=1 CC="$CC_ARG" LOCALVERSION="$LOCALVERSION_SUFFIX" kernelrelease)"
printf 'build-kernel: kernelrelease = %s\n' "$KREL"

printf '=== [5/8] Verifying compiled DTBs against docs/reference/v1-running.dts ===\n'
bash "$SCRIPT_DIR/dt-compare.sh" "$KDIR/arch/arm64/boot/dts/qcom"

printf '=== [6/8] Patching & gate-checking PE64 header (mandatory for UEFI P02AHF.005) ===\n'
python3 "$REPO_ROOT/tools/pe/w737-pe-patch.py" patch \
	"$KDIR/arch/arm64/boot/Image" \
	"$OUT_DIR/Image.efi"
python3 "$REPO_ROOT/tools/pe/w737-pe-patch.py" check "$OUT_DIR/Image.efi"
python3 "$REPO_ROOT/tools/pe/w737-pe-patch.py" dump "$OUT_DIR/Image.efi" >"$OUT_DIR/Image.efi.pe.json"

printf '=== [7/8] Packaging DTBs, stripped modules, and thin smoke initramfs ===\n'
cp -f "$KDIR/.config" "$OUT_DIR/kernel.config"
for dtb in \
	sdm850-samsung-w737-gb2.dtb \
	sdm850-samsung-w737-stock119.dtb \
	sdm850-samsung-w737-hotplug.dtb \
	sdm850-samsung-w737-v2.dtb \
	sdm850-samsung-w737-v2-dp.dtb
do
	cp -f "$KDIR/arch/arm64/boot/dts/qcom/$dtb" "$OUT_DIR/dtbs/$dtb"
done

MOD_STAGE="$WORK_DIR/mod-stage"
mkdir -p "$MOD_STAGE"
make -C "$KDIR" LLVM=1 CC="$CC_ARG" LOCALVERSION="$LOCALVERSION_SUFFIX" \
	INSTALL_MOD_PATH="$MOD_STAGE" INSTALL_MOD_STRIP=1 modules_install
rm -f "$MOD_STAGE/lib/modules/$KREL/build" "$MOD_STAGE/lib/modules/$KREL/source"
tar -C "$MOD_STAGE" -I "zstd -19 -T0" -cf "$OUT_DIR/modules.tar.zst" "lib/modules/$KREL"

bash "$SCRIPT_DIR/build-smoke-initramfs.sh" \
	"$MOD_STAGE" \
	"$KREL" \
	"$OUT_DIR/initramfs-phase1-test.cpio.gz"

printf '=== [8/8] Auditing output artifact for zero proprietary blobs & writing manifests ===\n'
BAD_BLOBS="$(find "$OUT_DIR" -type f \( \
	-name '*.mbn' -o -name '*.mdt' -o -name '*.elf' -o -name '*.tlv' -o \
	-name '*.fw' -o -name '*.acdb' -o -name 'msadp' -o -name 'a630_*' -o \
	-name '*widevine*' -o -name '*Widevine*' \
\) || true)"
if [ -n "$BAD_BLOBS" ]; then
	die "proprietary blob leaked into artifact directory:\n$BAD_BLOBS"
fi

{
	printf 'REPO_COMMIT=%s\n' "$(git -C "$REPO_ROOT" rev-parse HEAD 2>/dev/null || echo dirty)"
	printf 'KERNEL_VERSION=%s\n' "$KERNEL_VERSION"
	printf 'KERNEL_TAG=%s\n' "$KERNEL_TAG"
	printf 'KERNEL_RELEASE=%s\n' "$KREL"
	printf 'KERNEL_TARBALL_SHA256=%s\n' "$KERNEL_TARBALL_SHA256"
	printf 'PATCH_COUNT=%s\n' "$(grep -cvE '^[[:space:]]*(#|$)' "$REPO_ROOT/kernel/patches/series")"
} >"$OUT_DIR/SOURCE.txt"

(
	cd "$OUT_DIR"
	find . -maxdepth 2 -type f ! -name 'SHA256SUMS' | sed 's|^\./||' | LC_ALL=C sort | xargs sha256sum >SHA256SUMS
)
cat "$OUT_DIR/SOURCE.txt"
cat "$OUT_DIR/SHA256SUMS"
printf 'build-kernel: OK -> %s\n' "$OUT_DIR"
