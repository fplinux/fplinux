#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

set -eu
# The caller supplies the implementation under test.
# shellcheck disable=SC1090
. "$1"
verify_installed_files "$2" "$3" "$4" "$5"
