#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

card_progress() {
	card_stage=$1
	shift
	if [ "$#" -eq 2 ]; then
		printf 'FPLINUX_CARD_PROGRESS %s %s %s\n' "$card_stage" "$1" "$2" >&2
		/usr/libexec/fplinux/preparation --stage "$card_stage" \
			--completed "$1" --total "$2" /run/fplinux-preparation-status 2>/dev/null || :
	else
		printf 'FPLINUX_CARD_PROGRESS %s\n' "$card_stage" >&2
		/usr/libexec/fplinux/preparation --stage "$card_stage" \
			/run/fplinux-preparation-status 2>/dev/null || :
	fi
}
