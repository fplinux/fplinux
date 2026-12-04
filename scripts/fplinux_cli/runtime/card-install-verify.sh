#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

verify_private_root_file() {
	[ -f "$1" ] && [ ! -L "$1" ] && [ "$(busybox stat -c %a:%u:%g "$1")" = 600:0:0 ]
}

verify_file_checksums() (
	root=$1 checksums=$2 phase=$3 prefix=$4 filtered=$5
	cd "$root" || exit 1
	if [ "$phase" = after-apk ]; then
		# APK owns these two files after the transaction; all other records remain binding.
		busybox awk -v prefix="$prefix" '
			{
				path = substr($0, 67)
				if (path != prefix "etc/apk/world" &&
				    path != prefix "./etc/apk/world" &&
				    path != prefix "lib/apk/db/installed" &&
				    path != prefix "./lib/apk/db/installed")
					print
			}
		' "$checksums" >"$filtered" || exit 1
		checksums=$filtered
	fi
	if [ -s "$checksums" ]; then
		busybox sha256sum -cs "$checksums" || exit 1
	fi
)

verify_installed_files() (
	mounted=$1 staging=$2 work=$3 phase=$4
	cd "$mounted" || exit 1
	verify_file_checksums "$mounted" "$staging/installed.sha256" "$phase" \
		"system/a/root/" "$work/result" || exit 1
	busybox tar -tf "$staging/personal.tar" >"$work/result" || exit 1
	while IFS= read -r path; do
		verify_private_root_file "system/a/root/$path" || exit 1
	done <"$work/result"
)
