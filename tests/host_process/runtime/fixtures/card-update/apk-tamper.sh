#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

case " $* " in
*" query --installed "*)
	"${FPLINUX_TEST_APK:?}" "$@" || exit $?
	printf '%s\n' "changed after APK" >"${FPLINUX_TEST_BOARD:?}"
	;;
*) exec "${FPLINUX_TEST_APK:?}" "$@" ;;
esac
