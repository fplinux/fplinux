#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

case "$1:$2" in
test:-b)
	[ -f "$3" ]
	exit $?
	;;
flock:-n)
	exit 0
	;;
blkid:*)
	/libexec/busybox cat /run/blkid-result
	exit 0
	;;
od:-An)
	case "$*" in
	*"/dev/mmcblk0p2"*) printf '%s\n' journal-read >>/run/inspect-calls ;;
	esac
	;;
mount:*)
	printf '%s\n' "$*" >>/run/inspect-calls
	exit 0
	;;
umount:*)
	printf '%s\n' "$*" >>/run/inspect-calls
	[ ! -f /run/umount-fail ]
	exit $?
	;;
esac
exec /libexec/busybox "$@"
