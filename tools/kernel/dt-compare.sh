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
DP_DTB="$DTB_DIR/sdm850-samsung-w737-v2-dp.dtb"

for f in "$GB2_DTB" "$STOCK119_DTB" "$HOTPLUG_DTB" "$V2_DTB" "$DP_DTB"; do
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

printf 'dt-compare: [1/4] Comparing sdm850-samsung-w737-hotplug.dtb against %s...\n' "$REF_DTS"
dtc -q -I dts -O dtb -o "$TMP_DIR/ref.dtb" "$REF_DTS"
dtc -q -I dtb -O dts -s "$TMP_DIR/ref.dtb" | strip_chosen_runtime >"$TMP_DIR/ref.norm.dts"
dtc -q -I dtb -O dts -s "$HOTPLUG_DTB" | strip_chosen_runtime >"$TMP_DIR/hotplug.norm.dts"

if ! diff -u "$TMP_DIR/ref.norm.dts" "$TMP_DIR/hotplug.norm.dts"; then
	die "sdm850-samsung-w737-hotplug.dtb differs from docs/reference/v1-running.dts!"
fi
printf 'dt-compare: hotplug.dtb == v1-running.dts (0 diff lines outside /chosen runtime)\n'

printf 'dt-compare: [2/4] Verifying stock119 vs gb2 base delta (VBUSINJ)...\n'
dtc -q -I dtb -O dts -s "$GB2_DTB" >"$TMP_DIR/gb2.dts"
dtc -q -I dtb -O dts -s "$STOCK119_DTB" >"$TMP_DIR/stock119.dts"
DIFF_LINES="$(diff -u "$TMP_DIR/gb2.dts" "$TMP_DIR/stock119.dts" | grep -E '^[+-][^+-]' || true)"
if [ "$DIFF_LINES" != $'+\t\tregulator-boot-on;' ]; then
	printf 'Unexpected stock119 diff:\n%s\n' "$DIFF_LINES" >&2
	die "stock119 delta must be solely regulator-boot-on on regulator-vbus-port1"
fi

printf 'dt-compare: [3/4] Verifying Layer C invariants in sdm850-samsung-w737-v2.dtb...\n'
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
	'pmsg-size = <0x00>;' \
	'console-size = <0x80000>;' \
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

MAPS="$(grep -cE 'cooling-device = <0x(19|1d) ' "$TMP_DIR/v2.dts" || true)"
[ "$MAPS" -eq 8 ] || die "expected 8 CPU cooling maps in v2.dtb, got $MAPS"

# v2-dp is v2 plus these three lines and minus one "disabled", nothing else
dtc -q -I dtb -O dts -s "$DP_DTB" >"$TMP_DIR/v2-dp.dts"
DP_DIFF="$(diff "$TMP_DIR/v2.dts" "$TMP_DIR/v2-dp.dts" | grep -E '^[<>]' | sed -E 's/^([<>])[[:space:]]+/\1 /' | LC_ALL=C sort || true)"
DP_WANT="$(printf '%s\n' '< status = "disabled";' '> data-lanes = <0x00 0x01>;' '> samsung,displayport;' '> status = "okay";')"
if [ "$DP_DIFF" != "$DP_WANT" ]; then
	printf 'Unexpected v2-dp diff:\n%s\n' "$DP_DIFF" >&2
	die "v2-dp.dtb must differ from v2.dtb only by the DisplayPort properties"
fi

printf 'dt-compare: [4/4] Verifying unsorted regulators-0 child order (smps3/smps5 before always-on LDOs)...\n'
check_regulators_order() {
	local dtb="$1"
	local base unsorted
	base="$(basename "$dtb")"
	unsorted="$TMP_DIR/${base}.unsorted.dts"
	dtc -q -I dtb -O dts -o "$unsorted" "$dtb"

	local order_info
	order_info="$(awk '
		/^[[:space:]]*regulators-0[[:space:]]*\{/ && !in_reg {
			in_reg=1
			depth=1
			next
		}
		in_reg {
			if (depth == 1) {
				if ($1 ~ /^(smps[0-9]+|ldo[0-9]+|lvs[0-9]+|bob)$/ && $2 == "{") {
					pos[$1] = NR
				}
			}
			line = $0
			opens = gsub(/\{/, "{", line)
			closes = gsub(/\}/, "}", line)
			depth += opens - closes
			if (depth <= 0) {
				in_reg=0
			}
		}
		END {
			printf "%d %d %d %d %d %d\n",
				pos["smps3"] + 0,
				pos["smps5"] + 0,
				pos["ldo2"] + 0,
				pos["ldo7"] + 0,
				pos["ldo14"] + 0,
				pos["ldo17"] + 0
		}
	' "$unsorted")"

	local l_smps3 l_smps5 l_ldo2 l_ldo7 l_ldo14 l_ldo17
	read -r l_smps3 l_smps5 l_ldo2 l_ldo7 l_ldo14 l_ldo17 <<<"$order_info"

	if [ "$l_smps3" -le 0 ] || [ "$l_smps5" -le 0 ] || [ "$l_ldo14" -le 0 ] || [ "$l_ldo2" -le 0 ] || [ "$l_ldo7" -le 0 ] || [ "$l_ldo17" -le 0 ]; then
		die "missing expected regulators-0 child node in $base ($order_info)"
	fi
	if [ "$l_smps3" -ge "$l_ldo14" ] || [ "$l_smps5" -ge "$l_ldo14" ]; then
		die "regulators-0 node order broken in $base: smps3=L$l_smps3 smps5=L$l_smps5 must precede ldo14=L$l_ldo14"
	fi
	if [ "$l_smps3" -ge "$l_ldo2" ] || [ "$l_smps3" -ge "$l_ldo17" ] || [ "$l_smps5" -ge "$l_ldo7" ]; then
		die "regulators-0 supply order broken in $base: smps3=L$l_smps3 smps5=L$l_smps5 vs ldo2=L$l_ldo2 ldo7=L$l_ldo7 ldo17=L$l_ldo17"
	fi
	printf 'dt-compare: regulators-0 order OK (%s: smps3=L%d smps5=L%d < ldo14=L%d)\n' \
		"$base" "$l_smps3" "$l_smps5" "$l_ldo14"
}

for dtb in "$V2_DTB" "$HOTPLUG_DTB" "$STOCK119_DTB" "$GB2_DTB"; do
	check_regulators_order "$dtb"
done

printf 'dt-compare: OK (all 4 W737 DTBs verified)\n'
