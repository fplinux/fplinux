#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

case "$1" in
mount | umount | blockdev)
	printf '%s\n' "$*" >>/run/trial-calls
	if [ ! -f /run/fplinux-card/system/b/ready ]; then
		printf '%s\n' "trial mounts released before confirmation" >&2
		exit 1
	fi
	if [ "$1:$2" = blockdev:--getro ]; then
		printf '0\n'
	fi
	exit 0
	;;
mountpoint)
	exit 1
	;;
sync)
	printf '%s\n' "$*" >>/run/trial-calls
	if [ -f /run/fail-confirm-sync ]; then
		if [ -f /run/first-confirm-sync ]; then
			exit 1
		fi
		: >/run/first-confirm-sync
	fi
	exit 0
	;;
esac
exec /libexec/busybox "$@"
