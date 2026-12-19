#!/usr/bin/env bash
# dt-compare.sh - Verify compiled W737 DTBs against live hardware reference DTS
# and assert Layer C DT invariants.
#
# Usage: bash tools/kernel/dt-compare.sh <DTB_DIR> [REF_DTS]

set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"

DTB_DIR="${1:-}"
REF_DTS="${2:-$REPO_ROOT/docs/reference/v1-running.dts}"

die() {
	printf 'dt-compare: ERROR: %s\n' "$*" >&2
	exit 1
}

if [ -z "$DTB_DIR" ] || [ ! -d "$DTB_DIR" ]; then
	die "usage: $0 <DTB_DIR> [REF_DTS]"
fi
[ -f "$REF_DTS" ] || die "reference DTS not found: $REF_DTS"
command -v dtc >/dev/null 2>&1 || die "dtc not installed"

HOTPLUG_DTB="$DTB_DIR/sdm850-samsung-w737-hotplug.dtb"
STOCK119_DTB="$DTB_DIR/sdm850-samsung-w737-stock119.dtb"
GB2_DTB="$DTB_DIR/sdm850-samsung-w737-gb2.dtb"
V2_DTB="$DTB_DIR/sdm850-samsung-w737-v2.dtb"

for f in "$GB2_DTB" "$STOCK119_DTB" "$HOTPLUG_DTB" "$V2_DTB"; do
	[ -f "$f" ] || die "missing compiled DTB: $f"
done

TMP_DIR="$(mktemp -d)"
trap 'rm -rf -- "$TMP_DIR"' EXIT

# Normalize runtime-injected properties inside /chosen so static DTB matches /sys/firmware/fdt.
strip_chosen_runtime() {
	awk '
	/^\tchosen \{$/ { in_chosen=1; print; next }
	in_chosen && /^\t\};$/ { in_chosen=0; print; next }
	in_chosen && /^\t\t(bootargs|kaslr-seed|linux,uefi-|linux,initrd-)/ { next }
	{ print }
	'
}

printf 'dt-compare: [1/3] Comparing sdm850-samsung-w737-hotplug.dtb against %s...\n' "$REF_DTS"
dtc -q -I dts -O dtb -o "$TMP_DIR/ref.dtb" "$REF_DTS"
dtc -q -I dtb -O dts -s "$TMP_DIR/ref.dtb" | strip_chosen_runtime >"$TMP_DIR/ref.norm.dts"
dtc -q -I dtb -O dts -s "$HOTPLUG_DTB" | strip_chosen_runtime >"$TMP_DIR/hotplug.norm.dts"

if ! diff -u "$TMP_DIR/ref.norm.dts" "$TMP_DIR/hotplug.norm.dts"; then
	die "sdm850-samsung-w737-hotplug.dtb differs from docs/reference/v1-running.dts!"
fi
printf 'dt-compare: hotplug.dtb == v1-running.dts (0 diff lines outside /chosen runtime)\n'

printf 'dt-compare: [2/3] Verifying stock119 vs gb2 base delta (VBUSINJ)...\n'
dtc -q -I dtb -O dts -s "$GB2_DTB" >"$TMP_DIR/gb2.dts"
dtc -q -I dtb -O dts -s "$STOCK119_DTB" >"$TMP_DIR/stock119.dts"
DIFF_LINES="$(diff -u "$TMP_DIR/gb2.dts" "$TMP_DIR/stock119.dts" | grep -E '^[+-][^+-]' || true)"
if [ "$DIFF_LINES" != $'+\t\tregulator-boot-on;' ]; then
	printf 'Unexpected stock119 diff:\n%s\n' "$DIFF_LINES" >&2
	die "stock119 delta must be solely regulator-boot-on on regulator-vbus-port1"
fi

printf 'dt-compare: [3/3] Verifying Layer C invariants in sdm850-samsung-w737-v2.dtb...\n'
dtc -q -I dtb -O dts -s "$V2_DTB" >"$TMP_DIR/v2.dts"

for pat in \
	'gpio-keys {' \
	'key-volume-up {' \
	'gpios = <0xeb 0x06 0x01>;' \
	'linux,code = <0x73>;' \
	'vol-up-n-state {' \
	'pins = "gpio6";' \
	'allow-set-time;' \
	'ramoops@bfe00000 {' \
	'pmsg-size = <0x40000>;' \
	'regulator-touch-vdd {' \
	'native-bridge-1p2 {'
do
	grep -Fq "$pat" "$TMP_DIR/v2.dts" || die "missing expected Layer C DT snippet in v2.dtb: $pat"
done

for forbidden in \
	'local-mac-address' \
	'local-bd-address'
do
	if grep -Fq "$forbidden" "$TMP_DIR/v2.dts"; then
		die "forbidden hardcoded MAC property still present in v2.dtb: $forbidden"
	fi
done

printf 'dt-compare: OK (all 4 W737 DTBs verified)\n'
