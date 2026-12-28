#!/bin/bash
# w737-debian-back.sh - Debian that nobody chose goes back to Android. Runs once per start as w737-debian-back.service.
#
# Android that was cut off before it had run for a minute is followed by Debian, and away from home the user cannot do
# anything there. So: 3 minutes after the start, if Debian was not chosen (tile, w737-boot), nobody has logged in and no
# keyboard is there, choose Android and restart. At most twice in a row (counted next to the choice), then Debian stays.
# Off with "w737-boot auto-off", or for one start with: touch /run/w737-debian-stay
set -uo pipefail
export PATH=/usr/local/sbin:/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C
LIB=/usr/local/lib/w737-boot-choice.sh
FILE=android/persist/w737-boot/grubenv
STAY=/run/w737-debian-stay
WAIT="${W737_BACK_WAIT:-180}"

say() { echo "w737-debian-back: $*" | tee /dev/kmsg; }
choice() { # <action>: runs the script on partition 7, mounted only for that
	local part dir rc=0
	part="$(readlink -f /dev/disk/by-label/W737_A16)"
	[ "$(cat "/sys/class/block/$(basename "$part")/partition" 2>/dev/null)" = 7 ] || { say "partition 7 not found"; return 1; }
	if findmnt -rn -S "$part" >/dev/null || [ -n "$(losetup -j "$part")" ]; then say "partition 7 is in use"; return 1; fi
	dir="$(mktemp -d /dev/shm/w737back.XXXX)" || return 1
	if mount "$part" "$dir"; then
		if [ "$1" = read ]; then
			grep -a '^w737_\|^android_ok' "$dir/$FILE" || rc=1
		else
			BOOT_CHOICE_FILE="$dir/$FILE" TMPDIR=/dev/shm bash "$LIB" "$1" || rc=1
		fi
		umount "$dir" || rc=1
	else
		rc=1
	fi
	rmdir "$dir"
	return "$rc"
}
keyboard() { # a real one has the letter keys: KEY_Q to KEY_P are bits 16 to 25 of the last word
	local line word
	while read -r line; do
		word="${line##* }"
		if (((16#$word & 0x3ff0000) == 0x3ff0000)); then return 0; fi
	done < <(sed -n 's/^B: KEY=//p' /proc/bus/input/devices)
	return 1
}
somebody() {
	[ ! -e "$STAY" ] || { echo "asked to stay"; return 0; }
	[ -z "$(ss -Htn state established '( sport = :22 )')" ] || { echo "somebody is connected"; return 0; }
	if journalctl -b -u ssh.service --no-pager -q | grep -q 'Accepted '; then echo "somebody has logged in"; return 0; fi
	if keyboard; then echo "there is a keyboard"; return 0; fi
	return 1
}

NOW="$(choice read)" || { say "cannot read the choice, Debian stays"; exit 0; }
if grep -q '^w737_stay=1' <<<"$NOW"; then
	touch "$STAY"
	choice seen
	say "Debian was chosen, it stays"
	exit 0
fi
if ! grep -q '^w737_auto=on' <<<"$NOW"; then say "auto is off, Debian stays"; exit 0; fi
say "nobody chose Debian ($(tr '\n' ' ' <<<"$NOW")), back to Android in $WAIT s"
while [ "$(cut -d. -f1 /proc/uptime)" -lt "$WAIT" ]; do
	if WHY="$(somebody)"; then say "$WHY, Debian stays"; exit 0; fi
	sleep 5
done
if WHY="$(somebody)"; then say "$WHY, Debian stays"; exit 0; fi
if ! choice back; then say "Debian stays"; exit 0; fi
say "restarting into Android"
sync
systemctl reboot
