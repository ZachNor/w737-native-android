#!/usr/bin/env bash
# preflight.sh - Runner resource preflight gate (disk/RAM/arch) required by AGENTS.md section 3.
#
# Usage: bash tools/ci/preflight.sh [MIN_FREE_GB]

set -euo pipefail
export LC_ALL=C

MIN_GB="${1:-5}"
[[ "$MIN_GB" =~ ^[0-9]+$ ]] || {
	printf 'preflight: invalid MIN_GB=%s\n' "$MIN_GB" >&2
	exit 2
}

printf '=== Runner Preflight (require >= %s GiB free) ===\n' "$MIN_GB"
uname -a
printf 'CPUs: %s\n' "$(nproc)"
free -h
df -h

check_dir_gb() {
	local dir="$1" avail_kb avail_gb
	[ -d "$dir" ] || return 0
	avail_kb="$(df -Pk "$dir" | awk 'NR==2 {print $4}')"
	avail_gb=$((avail_kb / 1048576))
	printf 'preflight: %s available = %d GiB (min %d GiB)\n' "$dir" "$avail_gb" "$MIN_GB"
	if [ "$avail_gb" -lt "$MIN_GB" ]; then
		printf 'preflight: ERROR: %s has only %d GiB free (< %d GiB)\n' "$dir" "$avail_gb" "$MIN_GB" >&2
		exit 1
	fi
}

check_dir_gb "."
if [ -n "${RUNNER_TEMP:-}" ]; then
	check_dir_gb "$RUNNER_TEMP"
else
	check_dir_gb "/tmp"
fi

printf 'preflight: OK\n'
