#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

test "$1" = -T
mode=$2
pid_file=$3
printf '%s\n' "$$" >"$pid_file"
printf '%s\n' 'FPLINUX_CARD_PROGRESS card-writing 1048576 4194304' >&2

if [ "$mode" = interrupt ]; then
	IFS= read -r line || :
	exit 0
fi

if [ "$mode" = reject ]; then
	printf '%s\n' 'writer refused input' >&2
	printf '%s\n' 'writer-rejected'
	exit 7
fi

printf '%s\n' 'FPLINUX_CARD_PROGRESS card-writing 5 4' >&2
printf '%s\n' 'FPLINUX_CARD_PROGRESS card-writing 1 0' >&2
printf '%s\n' 'FPLINUX_CARD_PROGRESS unknown 1 2' >&2
printf '%s\n' 'FPLINUX_CARD_PROGRESS card-ready 1 2' >&2
printf '%s\n' 'FPLINUX_CARD_PROGRESS card-writing 1 18446744073709551616' >&2
printf '%s\n' 'FPLINUX_CARD_PROGRESS card-writing 2' >&2
printf '%s' 'FPLINUX_CARD_PROGRESS card-writing ' >&2
index=0
while [ "$index" -lt 300 ]; do
	printf 9 >&2
	index=$((index + 1))
done
printf '%s\n' ' 2' >&2
index=0
while [ "$index" -lt 3000 ]; do
	printf '%s\n' 'raw diagnostic: this must remain in the log' >&2
	index=$((index + 1))
done
IFS= read -r line
test "$line" = payload
printf '%s\n' 'FPLINUX_CARD_PROGRESS card-syncing' >&2
printf '%s\n' 'writer-result'
