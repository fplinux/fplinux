#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

set -eu

# Regular directories replace ConfigFS. The peer creates its automatic children.
/bin/mkdir "$@"
case "$1" in
*/functions/rndis.usb0) /bin/mkdir -p "$1/os_desc/interface.rndis" ;;
esac
