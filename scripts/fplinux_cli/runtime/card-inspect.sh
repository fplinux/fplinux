#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

set -eu
[ "$#" -eq 2 ] || exit 1
device=$1
target=$2
busybox od -An -v -tu1 /proc/device-tree/fplinux-session/fplinux,boot-purpose |
	busybox awk '{ for (i = 1; i <= NF; i++) byte[++count] = $i }
		END { exit count != 4 || byte[1] != 0 || byte[2] != 0 || byte[3] != 0 || byte[4] != 1 }' &&
	busybox awk '$5 == "/" { for (i = 7; i <= NF; i++) if ($i == "-" && $(i + 1) == "overlay") ram = 1 }
		END { exit !ram }' /proc/self/mountinfo || exit 1
case "$device" in
/dev/mmcblk[0-9] | /dev/mmcblk[0-9][0-9]) ;;
*) exit 1 ;;
esac
slot=/sys/block/${device##*/}
root=${device}p2
busybox test -b "$device" && [ "$(busybox cat "$slot/device/type")" = SD ] || exit 1

exec 9>/run/fplinux-card-install.lock
if busybox flock -n 9; then
	locked=0
	printf '%s\n' 'Writer lock: available'
else
	locked=1
	printf '%s\n' 'Writer lock: busy'
fi

busy=0
for entry in "$slot" "$slot"/"${device##*/}"p*; do
	[ -f "$entry/dev" ] || continue
	number=$(busybox cat "$entry/dev")
	mounts=$(busybox awk -v number="$number" '$3 == number { print $5 }' /proc/self/mountinfo)
	if [ -n "$mounts" ]; then
		printf 'Mounted %s: %s\n' "${entry##*/}" "$mounts"
		busy=1
	fi
done
while read -r source type _; do
	[ "$type" = partition ] || continue
	source=$(printf '%b' "$source")
	busybox test -b "$source" || continue
	hex=$(busybox stat -Lc '%t:%T' "$source") || continue
	number=$(printf '%d:%d' "0x${hex%:*}" "0x${hex#*:}")
	for entry in "$slot" "$slot"/"${device##*/}"p*; do
		[ -f "$entry/dev" ] || continue
		if [ "$(busybox cat "$entry/dev")" = "$number" ]; then
			printf 'Swap: %s\n' "$source"
			busy=1
		fi
	done
done </proc/swaps
[ "$busy" -eq 1 ] || printf '%s\n' 'Mounts and swap: none observed'
printf '%s\n' 'Inspection does not establish completion or safe power removal.'
if [ "$locked" -eq 1 ] || [ "$busy" -eq 1 ] || ! busybox test -b "$root"; then
	printf '%s\n' 'System contents: not inspected'
	exit 0
fi
case $(busybox blkid "$root" 2>/dev/null) in
*" TYPE=\"ext4\""*) ;;
*)
	printf '%s\n' 'ext4 partition: unavailable; system contents not inspected'
	exit 0
	;;
esac
features=$(busybox od -An -j 1120 -N 1 -tu1 "$root") || exit 1
case "$features" in
*' '* | '') features=$(printf '%s' "$features" | busybox tr -d '[:space:]') ;;
esac
case "$features" in
'' | *[!0-9]*) exit 1 ;;
esac
if [ "$((features & 4))" -ne 0 ]; then
	printf '%s\n' 'ext4 journal: recovery needed; system contents not inspected'
	exit 0
fi
printf '%s\n' 'ext4 journal: recovery flag not set'
mount_dir=${0%/*}/mount
busybox mkdir "$mount_dir"
mount_attempted=0
cleanup() {
	status=$?
	trap - EXIT
	trap '' HUP INT TERM
	if [ "$mount_attempted" -eq 1 ]; then
		if ! busybox umount "$mount_dir"; then
			printf '%s\n' 'Cannot unmount the inspected card; keep the phone powered' >&2
			status=1
		fi
	fi
	busybox rmdir "$mount_dir" || :
	exit "$status"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
mount_attempted=1
busybox mount -t ext4 -o ro,noload,nosuid,nodev,noexec "$root" "$mount_dir" || exit 1
sh "${0%/*}/card-slots.sh" "$mount_dir" "$device" "$target" inspect ||
	printf '%s\n' 'Selected slot, FIT and ready state: unavailable for this phone'
