#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

set -eu
[ "$1" = -T ]
scenario=$2
work=$3
printf '%s\n' "$4" >"$work/command"
. "$work/card-progress.sh"
command -v card_progress >/dev/null
case "$4" in
*" preview "*)
	case "$scenario" in
	already-active | already-pending | invalid-ready)
		set -- $4
		shift 12
		actual=$(sha256sum "$work/active.fit")
		[ "${actual%% *}" = "$1" ] &&
			cmp -s "$work/active.manifest" "$work/personal.manifest" || {
			printf 'The active FIT or phone data differs\n' >&2
			exit 1
		}
		case "$scenario" in
		already-active) printf 'active 222222222222\n' ;;
		already-pending) printf 'pending 222222222222\n' ;;
		invalid-ready)
			printf 'The active pair differs from its confirmed boot\n' >&2
			exit 1
			;;
		esac
		exit 0
		;;
	esac
	case "$scenario" in
	lost-feature | changed-after-consent) features=1 ;;
	*) features=0 ;;
	esac
	fit=$(printf 'old FIT' | sha256sum)
	fit=${fit%% *}
	zero=0000000000000000000000000000000000000000000000000000000000000000
	manifest=$(printf 'features=%s\n{"archive_sha256":"%s","fit_sha256":"%s","groups":{}}\n' \
		"$features" "$zero" "$fit" | base64 | tr -d '\n')
	printf 'preview 222222222222 a 111111111111 %s %s\n' "$fit" "$manifest"
	exit 0
	;;
esac
case "$scenario" in
transfer | lost-feature)
	mkdir "$work/preflight"
	tar -xf "$work/apk-preflight.tar" -C "$work/preflight"
	mkdir "$work/received"
	cd "$work/received"
	tar -xvf - >../bulk
	printf 'FPLINUX_CARD_PROGRESS card-writing 4 8\n' >&2
	printf 'FPLINUX_CARD_PROGRESS card-writing 8 8\n' >&2
	printf 'FPLINUX_CARD_PROGRESS card-syncing\n' >&2
	cp ../preflight/Packages.adb ../preflight/fplinux-build.rsa.pub apks/
	sha256sum -c ../transfer.sha256 >/dev/null
	printf 'updated 222222222222\n'
	;;
changed-after-consent)
	reason='The selected system changed after the update preview'
	printf '%s\n' "$reason" >&2
	printf 'refused %s\n' "$(printf '%s' "$reason" | base64 | tr -d '\n')"
	exit 42
	;;
writer-failed)
	printf 'card writer failed after entry\n' >&2
	exit 2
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
	reason='card update: third-party: no APK in the new release'
	printf '%s\n' "$reason" >&2
	printf 'refused %s\n' "$(printf '%s' "$reason" | base64 | tr -d '\n')"
	exit 42
	;;
*) exit 1 ;;
esac
