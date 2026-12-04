#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

case "$1" in
test)
	case "$2:$3" in
	-b:/dev/mmcblk0 | -b:/dev/mmcblk0p1 | -b:/dev/mmcblk0p2)
		[ -f "$3" ]
		exit $?
		;;
	esac
	;;
mkdir)
	if [ "$*" = "mkdir -m 0700 /run/fplinux-card" ]; then
		exit 0
	fi
	;;
mount | umount | blockdev)
	printf '%s\n' "$*" >>/run/card-init-calls
	if [ "$1:$2" = blockdev:--getro ]; then
		printf '1\n'
	fi
	exit 0
	;;
blkid)
	printf '%s\n' '/dev/mmcblk0p2: UUID="fixture-uuid" TYPE="ext4"'
	exit 0
	;;
dd)
	case " $* " in
	*" if=/dev/mmcblk0 "*)
		printf 'XLPF'
		exit 0
		;;
	esac
	;;
switch_root)
	printf 'switch_root\n' >>/run/card-init-calls
	exit 0
	;;
sleep)
	exit 1
	;;
esac
exec /libexec/busybox "$@"
