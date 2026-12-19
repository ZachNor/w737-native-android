#!/usr/bin/env bash
# check-no-blobs.sh - Public-repo gate blocking proprietary blobs, binaries, CRLF, and device identifiers.
#
# Checks both currently tracked files (git ls-files) and full Git history (git log --all / rev-list).

set -euo pipefail
export LC_ALL=C

MAX_BLOB_BYTES=1048576 # 1 MiB ceiling per Git blob object
FAIL=0

err() {
	printf 'check-no-blobs: FAIL: %s\n' "$*" >&2
	FAIL=1
}

is_forbidden_path() {
	local p="$1" base="${1##*/}"
	case "$p" in
	out/* | dl/* | build/* | sources/* | w737-probe-* | w737-winprobe-* | w737-backup-* | pstore-* | */w737-probe-* | */w737-winprobe-* | */w737-backup-* | */pstore-*)
		return 0
		;;
	esac
	case "$base" in
	*.mbn | *.mdt | *.b[0-9][0-9] | *.elf | *.tlv | *.jsn | *.fw | *.bin | *.zap | \
		msadp | a630_* | *.so | *.so.* | hexagonrpcd | sns_reg_config | *.acdb | \
		*widevine* | *Widevine* | *.ko | *.ko.* | *.deb | *.zip | *.img | *.img.* | \
		*.efi | *.dtb | *.dtbo | *.cpio | *.cpio.* | Image | Image.gz | vmlinu[xz]*)
		return 0
		;;
	esac
	return 1
}

printf '=== [1/4] Checking tracked files and full Git history for forbidden paths ===\n'
while IFS= read -r path; do
	[ -n "$path" ] || continue
	if is_forbidden_path "$path"; then
		err "forbidden path in repository/history: $path"
	fi
done < <(
	{
		git ls-files
		git log --all --name-only --pretty=format:
	} | sort -u
)

printf '=== [2/4] Checking all Git blob sizes across full history (<= %d bytes) ===\n' "$MAX_BLOB_BYTES"
while read -r obj_type obj_size obj_path; do
	[ "$obj_type" = "blob" ] || continue
	if [ "$obj_size" -gt "$MAX_BLOB_BYTES" ]; then
		err "oversized blob in Git history (${obj_size} bytes > ${MAX_BLOB_BYTES}): ${obj_path:-<unnamed>}"
	fi
done < <(git rev-list --objects --all | git cat-file --batch-check='%(objecttype) %(objectsize) %(rest)')

printf '=== [3/4] Checking tracked files are text-only (no NUL) and LF-only (no CR) ===\n'
while IFS= read -r -d '' f; do
	[ -f "$f" ] || continue
	if LC_ALL=C grep -q $'\r' "$f"; then
		err "CRLF / CR byte detected in tracked file: $f"
	fi
	if ! grep -Iq . "$f" && [ -s "$f" ]; then
		err "binary / NUL-containing tracked file detected: $f"
	fi
done < <(git ls-files -z)

printf '=== [4/4] Checking tracked files for private keys, real MACs, or real UUIDs ===\n'
if git grep -nE 'BEGIN [A-Z ]*PRIVATE KEY' -- ':!tools/ci/check-no-blobs.sh' >/tmp/.w737-keyscan.$$ 2>/dev/null; then
	while IFS= read -r line; do
		err "private key pattern matched: $line"
	done </tmp/.w737-keyscan.$$
fi
rm -f /tmp/.w737-keyscan.$$

if git grep -niE 'uuid=[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}' -- ':!tools/ci/check-no-blobs.sh' >/tmp/.w737-uuidscan.$$ 2>/dev/null; then
	while IFS= read -r line; do
		case "$line" in
		*UUID=00000000-0000-0000-0000-000000000000* | *uuid=00000000-0000-0000-0000-000000000000*) ;;
		*) err "non-redacted UUID in tracked file: $line" ;;
		esac
	done </tmp/.w737-uuidscan.$$
fi
rm -f /tmp/.w737-uuidscan.$$

if git grep -niE '\b([0-9a-f]{2}:){5}[0-9a-f]{2}\b' -- ':!tools/ci/check-no-blobs.sh' >/tmp/.w737-macscan.$$ 2>/dev/null; then
	while IFS= read -r line; do
		case "$line" in
		*00:00:00:00:00:00*) ;;
		*) err "non-redacted MAC address in tracked file: $line" ;;
		esac
	done </tmp/.w737-macscan.$$
fi
rm -f /tmp/.w737-macscan.$$

if [ "$FAIL" -ne 0 ]; then
	printf 'check-no-blobs: FAILED\n' >&2
	exit 1
fi

printf 'check-no-blobs: OK (clean index and history)\n'
