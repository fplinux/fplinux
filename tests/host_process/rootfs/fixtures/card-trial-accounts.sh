#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

[ -f /run/fplinux-card/system/b/ready ] &&
	[ ! -e /run/fplinux-card-trial/released ] || exit 1
printf 'accounts\n' >>/run/trial-calls
[ ! -f /run/fail-card-accounts ]
