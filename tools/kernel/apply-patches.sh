#!/usr/bin/env bash
# apply-patches.sh - Apply the ordered 3-layer W737 patch series with zero fuzz.
#
# Usage: bash tools/kernel/apply-patches.sh <KERNEL_SRC_DIR> [GB2_SOURCES_DIR]
#   Applies layer-a patches via `git am --no-3way`, runs verify-gb2-equivalence.sh
#   at the Layer A boundary (if GB2_SOURCES_DIR is given), then applies layer-b
#   and layer-c patches.

set -euo pipefail
export LC_ALL=C

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd -P)"
PATCH_DIR="$REPO_ROOT/kernel/patches"
SERIES_FILE="$PATCH_DIR/series"

KDIR="${1:-}"
SOURCES_DIR="${2:-}"

die() {
	printf 'apply-patches: ERROR: %s\n' "$*" >&2
	exit 1
}

if [ -z "$KDIR" ] || [ ! -d "$KDIR/.git" ]; then
	die "usage: $0 <KERNEL_GIT_DIR> [SOURCES_DIR]"
fi
[ -f "$SERIES_FILE" ] || die "series file not found: $SERIES_FILE"

declare -a LAYER_A=()
declare -a LAYER_BC=()

while IFS= read -r line || [ -n "$line" ]; do
	case "$line" in
	'' | \#*) continue ;;
	esac
	p="$PATCH_DIR/$line"
	[ -f "$p" ] || die "missing patch in series: $p"
	grep -q '^Origin: ' "$p" || die "missing Origin: trailer in $line"
	case "$line" in
	layer-a/*) LAYER_A+=("$p") ;;
	layer-b/* | layer-c/*) LAYER_BC+=("$p") ;;
	*) die "unexpected patch path outside layer-{a,b,c}/: $line" ;;
	esac
done <"$SERIES_FILE"

[ "${#LAYER_A[@]}" -gt 0 ] || die "no Layer A patches found in $SERIES_FILE"
[ "${#LAYER_BC[@]}" -gt 0 ] || die "no Layer B/C patches found in $SERIES_FILE"

apply_one() {
	local p="$1"
	printf 'apply-patches: applying %s\n' "${p#"$PATCH_DIR/"}"
	git -C "$KDIR" apply --check --whitespace=nowarn "$p" ||
		die "strict git apply --check failed for $p"
	git -C "$KDIR" am --no-3way --whitespace=nowarn "$p" ||
		die "git am --no-3way failed for $p"
}

export GIT_COMMITTER_NAME="W737 CI Builder"
export GIT_COMMITTER_EMAIL="w737-ci@users.noreply.github.com"

printf '=== Applying Layer A (%d patches) ===\n' "${#LAYER_A[@]}"
for p in "${LAYER_A[@]}"; do
	apply_one "$p"
done

if [ -n "$SOURCES_DIR" ]; then
	printf '=== Verifying Layer A equivalence against pristine gb2-hw + 9e2d524 ===\n'
	bash "$SCRIPT_DIR/verify-gb2-equivalence.sh" "$KDIR" "$SOURCES_DIR"
fi

printf '=== Applying Layer B & Layer C (%d patches) ===\n' "${#LAYER_BC[@]}"
for p in "${LAYER_BC[@]}"; do
	apply_one "$p"
done

printf 'apply-patches: OK (%d patches applied with zero fuzz)\n' "$((${#LAYER_A[@]} + ${#LAYER_BC[@]}))"
