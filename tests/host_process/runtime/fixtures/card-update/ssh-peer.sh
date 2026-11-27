#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

set -eu
[ "$1" = -T ]
scenario=$2
work=$3
printf '%s\n' "$4" >"$work/command"
case "$scenario" in
transfer)
	mkdir "$work/preflight"
	tar -xf "$work/apk-preflight.tar" -C "$work/preflight"
	mkdir "$work/received"
	cd "$work/received"
	tar -xvf - >../bulk
	cp ../preflight/Packages.adb ../preflight/fplinux-build.rsa.pub apks/
	sha256sum -c ../transfer.sha256 >/dev/null
	printf 'updated 222222222222\n'
	;;
already-active)
	printf 'active 222222222222\n'
	;;
wrong-update-build)
	printf 'updated 111111111111\n'
	;;
wrong-update-action)
	printf 'rolled-back 222222222222\n'
	;;
extra-output)
	printf 'updated 222222222222\nready\n'
	;;
rollback)
	printf 'rolled-back 111111111111\n'
	;;
wrong-rollback-action)
	printf 'active 111111111111\n'
	;;
disconnect)
	head -c 4096 >/dev/null
	printf 'connection lost during input\n' >&2
	exit 255
	;;
signal-after-apk | loss-after-apk | killed-after-apk)
	cat >/dev/null
	printf '  Preparing packages\nOK: 40.3 MiB in 102 packages\n\n' >&2
	if [ "$scenario" = signal-after-apk ]; then
		exit 143
	fi
	if [ "$scenario" = killed-after-apk ]; then
		kill -TERM "$$"
	fi
	exit 255
	;;
preflight-rejected)
	printf 'card update: third-party: no APK in the new release\n' >&2
	exit 1
	;;
*) exit 1 ;;
esac
