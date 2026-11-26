#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu
real_busybox=${CARD_TEST_BUSYBOX:?}

case "${CARD_TEST_FAILURE-}:$1" in
sync:sync) exit 1 ;;
torn-record:dd)
	case "$2" in
	if=*/fplinux-boot-record.*)
		sector=${5#seek=}
		"$real_busybox" dd "$2" "$3" bs=1 seek="$((sector * 512))" count=64 conv=notrunc,fsync status=none
		exit 1
		;;
	esac
	;;
readback:dd)
	case "$2" in
	if=*/FPLINUX.ITB) exit 0 ;;
	esac
	;;
esac
exec "$real_busybox" "$@"
