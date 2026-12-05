#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

printf '%s\n' "$*" >>"${IP_TRACE:?}"
case "$*" in
"-4 route add "*)
	[ "$6" != "${IP_REJECT_GATEWAY:-}" ]
	;;
"-4 route del "*)
	if [ "${IP_DEVICE_MISSING:-}" = 1 ]; then
		printf '%s\n' "ip: can't find device 'wlan-test'" >&2
		exit 1
	fi
	if [ "${IP_REJECT_DELETE:-}" = route ] ||
		[ "$6" = "${IP_REJECT_DELETE_GATEWAY:-}" ]; then
		if [ -n "${IP_DELETE_ERROR:-}" ]; then
			printf '%s\n' "$IP_DELETE_ERROR" >&2
		elif [ "${IP_ROUTE_MISSING:-}" = 1 ]; then
			printf '%s\n' 'ip: RTNETLINK answers: No such process' >&2
		else
			printf '%s\n' 'ip: RTNETLINK answers: Operation not permitted' >&2
		fi
		exit 2
	fi
	;;
"-4 addr del "*)
	if [ "${IP_DEVICE_MISSING:-}" = 1 ]; then
		printf '%s\n' "ip: can't find device 'wlan-test'" >&2
		exit 1
	fi
	if [ "${IP_REJECT_DELETE:-}" = address ]; then
		if [ -n "${IP_DELETE_ERROR:-}" ]; then
			printf '%s\n' "$IP_DELETE_ERROR" >&2
		elif [ "${IP_ADDRESS_MISSING:-}" = 1 ]; then
			printf '%s\n' 'ip: RTNETLINK answers: Address not available' >&2
		else
			printf '%s\n' 'ip: RTNETLINK answers: Operation not permitted' >&2
		fi
		exit 2
	fi
	;;
"-o link show")
	[ "${IP_SHOW_ERROR:-}" != link ] || exit 2
	printf '%s\n' '1: lo: <LOOPBACK>'
	if [ "${IP_DEVICE_MISSING:-}" != 1 ]; then
		printf '%s\n' '2: wlan-test: <BROADCAST>'
	fi
	;;
esac
