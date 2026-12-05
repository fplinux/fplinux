#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

printf 'resolvconf %s\n' "$*" >>"${IP_TRACE:?}"
