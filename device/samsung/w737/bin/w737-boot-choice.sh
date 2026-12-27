#!/system/bin/sh
# w737-boot-choice.sh - The quick settings tiles "Windows" and "Debian" (apps/W737BootTiles) set vendor.w737.boot_choice.
# This stores the choice in the environment block that GRUB reads and clears on partition 7, then restarts.
# The block is overwritten in place: GRUB does not replay the ext4 journal, so its file must never move.
# BOOT_CHOICE_FILE and BOOT_CHOICE are for a test without a tablet: then nothing restarts.

set -u
FILE="${BOOT_CHOICE_FILE:-/mnt/vendor/persist/w737-boot/grubenv}"
CHOICE="${BOOT_CHOICE:-$(getprop vendor.w737.boot_choice)}"
TMP="${TMPDIR:-/dev}/w737-grubenv.$$"

say() { log -t w737_boot "$*" 2>/dev/null || echo "$*"; }
fail() {
	say "ERROR: $*"
	rm -f "$TMP"
	exit 1
}

case "$CHOICE" in
windows | debian) ;;
*) exit 0 ;;
esac

HEAD="# GRUB Environment Block
w737_tile=$CHOICE
"
{
	printf '%s' "$HEAD"
	head -c $((1024 - ${#HEAD})) /dev/zero | tr '\0' '#'
} >"$TMP"
[ "$(stat -c %s "$TMP")" = 1024 ] || fail "wrong size of the new block"
[ "$(stat -c %s "$FILE" 2>/dev/null)" = 1024 ] || fail "$FILE is not there or not 1024 bytes"
dd if="$TMP" of="$FILE" bs=1024 count=1 conv=notrunc,fsync 2>/dev/null || fail "cannot write $FILE"
sync
cmp "$TMP" "$FILE" >/dev/null 2>&1 || fail "$FILE reads back differently"
rm -f "$TMP"
say "next start: $CHOICE"
[ -n "${BOOT_CHOICE_FILE:-}" ] || setprop sys.powerctl reboot
