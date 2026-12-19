#!/usr/bin/env bash
# verify-gb2-equivalence.sh - Prove Layer A tree matches pristine gb2-hw_1.1.9+valadis6
# and GalaxyBook2-Linux@9e2d524 (excluding DKMS artifacts in kernel/gb2-artifacts.list).
#
# Usage: bash tools/kernel/verify-gb2-equivalence.sh <KERNEL_SRC_DIR> <SOURCES_DIR>

set -euo pipefail
export LC_ALL=C

KDIR="${1:-}"
SDIR="${2:-}"

die() {
	printf 'verify-gb2: ERROR: %s\n' "$*" >&2
	exit 1
}

if [ -z "$KDIR" ] || [ ! -d "$KDIR" ]; then
	die "missing KERNEL_SRC_DIR"
fi
if [ -z "$SDIR" ] || [ ! -d "$SDIR/gb2-hw/root/usr/src" ]; then
	die "missing extracted gb2-hw tree under $SDIR"
fi

GB2="$SDIR/gb2-hw/root/usr/src"

cmp_file() {
	local left="$1" right="$2" label="$3"
	[ -f "$left" ] || die "missing kernel file ($label): $left"
	[ -f "$right" ] || die "missing gb2 source file ($label): $right"
	if ! diff -u --strip-trailing-cr "$right" "$left"; then
		die "Layer A mismatch ($label): $left != $right"
	fi
}

cmp_tree() {
	local left_dir="$1" right_dir="$2" label="$3"
	shift 3
	local -a excludes=()
	local pat
	for pat in "$@"; do
		excludes+=("-x" "$pat")
	done
	if ! diff -ru --strip-trailing-cr "${excludes[@]}" "$right_dir" "$left_dir"; then
		die "Layer A tree mismatch ($label)"
	fi
}

printf 'verify-gb2: [1/7] Checking drivers/gpu/drm/msm (259 files minus DKMS artifacts)...\n'
cmp_tree \
	"$KDIR/drivers/gpu/drm/msm" \
	"$GB2/gb2-display-1.0/drm/msm" \
	"gb2-display drm/msm" \
	".gitignore" "msm.ko.xz" "msm_atomic_trace.h" "msm_gpu_trace.h"

printf 'verify-gb2: [2/7] Checking ti-sn65dsi86 + w737-aux-backlight + panel-w737...\n'
cmp_file "$KDIR/drivers/gpu/drm/bridge/ti-sn65dsi86.c" "$GB2/gb2-display-1.0/sn65/ti-sn65dsi86.c" "ti-sn65dsi86.c"
cmp_file "$KDIR/drivers/gpu/drm/bridge/w737-aux-backlight.h" "$GB2/gb2-display-1.0/sn65/w737-aux-backlight.h" "w737-aux-backlight.h"
cmp_file "$KDIR/drivers/gpu/drm/bridge/panel-w737-tables.h" "$GB2/gb2-display-1.0/sn65/panel-w737-tables.h" "sn65/panel-w737-tables.h"
cmp_file "$KDIR/drivers/gpu/drm/panel/panel-w737.c" "$GB2/gb2-display-1.0/panel/panel-w737.c" "panel-w737.c"
cmp_file "$KDIR/drivers/gpu/drm/panel/panel-w737-tables.h" "$GB2/gb2-display-1.0/panel/panel-w737-tables.h" "panel/panel-w737-tables.h"

printf 'verify-gb2: [3/7] Checking drivers/media/platform/qcom/venus...\n'
cmp_tree \
	"$KDIR/drivers/media/platform/qcom/venus" \
	"$GB2/gb2-venus-1.0/venus" \
	"gb2-venus" \
	"Kconfig"

printf 'verify-gb2: [4/7] Checking drivers/net/wireless/ath (ath10k/snoc.c + regd.c)...\n'
cmp_file "$KDIR/drivers/net/wireless/ath/ath10k/snoc.c" "$GB2/gb2-wifi-1.0/ath/ath10k/snoc.c" "ath10k/snoc.c"
cmp_file "$KDIR/drivers/net/wireless/ath/regd.c" "$GB2/gb2-wifi-1.0/ath/regd.c" "ath/regd.c"

printf 'verify-gb2: [5/7] Checking sound/soc/qcom (q6afe.c, q6asm-dai.c, sdm845.c)...\n'
cmp_file "$KDIR/sound/soc/qcom/qdsp6/q6afe.c" "$GB2/gb2-audio-1.0/qcom/qdsp6/q6afe.c" "q6afe.c"
cmp_file "$KDIR/sound/soc/qcom/qdsp6/q6asm-dai.c" "$GB2/gb2-audio-1.0/qcom/qdsp6/q6asm-dai.c" "q6asm-dai.c"
cmp_file "$KDIR/sound/soc/qcom/sdm845.c" "$GB2/gb2-audio-1.0/qcom/sdm845-audio.c" "sdm845.c"

printf 'verify-gb2: [6/7] Checking gb2_usbc.c & gb2-charger.c (@9e2d524)...\n'
cmp_file "$KDIR/drivers/usb/typec/gb2_usbc.c" "$SDIR/gb2_usbc.c" "gb2_usbc.c@9e2d524"
cmp_file "$KDIR/drivers/power/supply/gb2-charger.c" "$SDIR/gb2-charger.c" "gb2-charger.c@9e2d524"

printf 'verify-gb2: [7/7] Checking drivers/media/i2c (s5k4h5yc, s5k5e3yx, dw9807-vcm)...\n'
cmp_file "$KDIR/drivers/media/i2c/s5k4h5yc.c" "$GB2/gb2-camera-1.0/s5k4h5yc.c" "s5k4h5yc.c"
cmp_file "$KDIR/drivers/media/i2c/s5k5e3yx.c" "$GB2/gb2-camera-1.0/s5k5e3yx.c" "s5k5e3yx.c"
cmp_file "$KDIR/drivers/media/i2c/dw9807-vcm.c" "$GB2/gb2-camera-1.0/dw9807-vcm.c" "dw9807-vcm.c"

printf 'verify-gb2: OK (Layer A matches pristine gb2-hw_1.1.9+valadis6 + 9e2d524 with 0 diff lines)\n'
