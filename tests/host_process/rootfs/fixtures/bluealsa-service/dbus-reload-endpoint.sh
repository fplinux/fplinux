#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

if [ "$#" -ne 6 ] ||
	[ "$1" != "--system" ] ||
	[ "$2" != "--type=method_call" ] ||
	[ "$3" != "--print-reply" ] ||
	[ "$4" != "--dest=org.freedesktop.DBus" ] ||
	[ "$5" != "/org/freedesktop/DBus" ] ||
	[ "$6" != "org.freedesktop.DBus.ReloadConfig" ]; then
	echo "unsupported policy reload request" >&2
	exit 2
fi
if [ "${FPLINUX_TEST_RELOAD_FAILURE:-0}" = 1 ]; then
	echo "policy reload rejected" >&2
	exit 42
fi
printf 'ReloadConfig\n' >"${FPLINUX_TEST_RELOAD_ACCEPTED:?}"
echo "method return"
