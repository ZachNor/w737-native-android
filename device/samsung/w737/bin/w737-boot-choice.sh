#!/system/bin/sh
# w737-boot-choice.sh - What the tablet starts next. One environment block of 1024 bytes on partition 7, which GRUB
# reads (grub.cfg on the ESP), shared by Android, Debian (/usr/local/sbin/w737-boot) and GRUB:
#   w737_tile=windows|debian|android  the next start only. GRUB clears it and obeys only if that worked.
#   android_ok=1                      Android ran well: the next start is Android again. GRUB clears it in the same way,
#                                     so an Android that hangs is followed by Debian.
#   w737_auto=on                      the switch for android_ok; anything else means off.
#   w737_stay=1                       the user has chosen Debian, so Debian does not go back to Android by itself.
#   w737_back=<n>                     how often Debian went back to Android by itself since Android last ran well
# GRUB has neither touch nor the hardware keys, so nobody can choose in its menu without a keyboard.
#
# Usage: w737-boot-choice.sh [windows|debian|android|ok|ok-now|auto-on|auto-off|status], default vendor.w737.boot_choice.
# Only on Debian: "seen" and "back" (go back to Android, at most twice), see tools/install/w737-debian-back.sh.
# The block is overwritten in place: GRUB does not replay the ext4 journal, so its file must never move.
# BOOT_CHOICE_FILE is for Debian and for tests: then nothing restarts here.

set -u
FILE="${BOOT_CHOICE_FILE:-/mnt/vendor/persist/w737-boot/grubenv}"
CHOICE="${1:-$(getprop vendor.w737.boot_choice)}"
TMP="${TMPDIR:-/dev}/w737-grubenv.$$"

say() { log -t w737_boot "$*" 2>/dev/null || echo "$*"; }
fail() {
	say "ERROR: $*"
	rm -f "$TMP"
	exit 1
}
value() { sed -n "s/^$1=//p" "$FILE" | head -n 1; }

case "$CHOICE" in
windows | debian | android | auto-on | auto-off | status) ;;
back | seen) [ -n "${BOOT_CHOICE_FILE:-}" ] || exit 1 ;;
ok-now)
	# An orderly shutdown or restart of a finished Android: whoever did that could use it. Test boots with the network
	# guard have to end in Debian.
	case "$(cat /proc/cmdline)" in *w737.net_guard=*) exit 0 ;; esac
	;;
ok)
	# "Ran well": 60 s after the end of the boot the same system_server is still there.
	first="$(pidof system_server)"
	sleep "${BOOT_OK_DELAY:-60}"
	if [ -z "$first" ] || [ "$(pidof system_server)" != "$first" ]; then fail "system_server restarted, no android_ok"; fi
	;;
*) exit 0 ;;
esac

[ "$(stat -c %s "$FILE" 2>/dev/null)" = 1024 ] || fail "$FILE is not there or not 1024 bytes"
if command -v flock >/dev/null 2>&1; then
	exec 9<"$FILE"
	flock 9
fi
tile="$(value w737_tile)"
good="$(value android_ok)"
auto="$(value w737_auto)"
stay="$(value w737_stay)"
back="$(value w737_back)"
case "$back" in [0-9]) ;; *) back="" ;; esac
case "$CHOICE" in
status)
	echo "next start only: ${tile:-nothing}, android_ok: ${good:-no}, auto: ${auto:-off}, stay in Debian: ${stay:-no}, went back: ${back:-0}"
	exit 0
	;;
windows | android) tile="$CHOICE" stay="" ;;
debian) tile=debian good="" stay=1 ;; # and stay there until something else is chosen
back)
	[ "$auto" = on ] || fail "auto is off"
	[ -z "$stay" ] || fail "Debian was chosen"
	[ "${back:-0}" -lt 2 ] || fail "went back twice already"
	tile=android back=$((${back:-0} + 1))
	;;
ok)
	[ "$auto" = on ] || exit 0
	good=1 stay="" back=""
	;;
ok-now)
	if [ "$auto" != on ] || [ -n "$stay" ]; then exit 0; fi # stay: on the way to Debian
	good=1 back=""
	;;
seen) # Debian has read "stay": it counts for one start
	[ -n "$stay" ] || exit 0
	stay=""
	;;
auto-on)
	auto=on
	# Switched on in an Android that runs already: its "ok" is over, so do that here
	if [ -z "${BOOT_CHOICE_FILE:-}" ] && [ "$(cut -d. -f1 /proc/uptime)" -gt 150 ]; then good=1; fi
	;;
auto-off) auto=off good="" ;;
esac

HEAD="# GRUB Environment Block
w737_tile=$tile
android_ok=$good
w737_auto=$auto
w737_stay=$stay
w737_back=$back
"
{
	printf '%s' "$HEAD"
	head -c $((1024 - ${#HEAD})) /dev/zero | tr '\0' '#'
} >"$TMP"
[ "$(stat -c %s "$TMP")" = 1024 ] || fail "wrong size of the new block"
dd if="$TMP" of="$FILE" bs=1024 count=1 conv=notrunc,fsync 2>/dev/null || fail "cannot write $FILE"
sync
cmp "$TMP" "$FILE" >/dev/null 2>&1 || fail "$FILE reads back differently"
rm -f "$TMP"
say "$CHOICE: next start ${tile:-by itself}, android_ok ${good:-no}, auto ${auto:-off}"
case "$CHOICE" in
windows | debian | android) [ -n "${BOOT_CHOICE_FILE:-}" ] || setprop sys.powerctl reboot ;;
esac
