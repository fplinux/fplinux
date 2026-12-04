#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

if [ "$#" -eq 0 ]; then
	cat menu.txt
	read -r choice
	[ "$choice" = 0 ]
	exit 0
fi

[ "$1" = run ]
target=$2
if [ "$target" = nokia-ta1618 ]; then
	"${FPLINUX_TEST_PYTHON:?fixture Python is required}" -B phone-store.py "$target"
fi
scope="${FPLINUX_DATA_DIR:?}/runtime/archives"
scope=$(find "$scope" -type d -path "*/targets/$target" -print)
attempt=$(find "$scope/logs" -mindepth 1 -maxdepth 1 -type d | wc -l)
launch="smoke-events-$((attempt + 1))"
log_directory="$scope/logs/$launch"
mkdir "$log_directory"
trap 'printf "stopped\n" >"$log_directory/stopped"; exit 0' TERM
printf 'launcher initialized\n' >"$log_directory/runtime.log"
printf 'Connect %s now\n' "$target"

while :; do
	sleep 1
done
