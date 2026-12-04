#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# The RAM reader owns the mounted card, the writer lock and the staged assets.

set -eu
umask 077

. "${0%/*}/card-progress.sh"
. "${0%/*}/card-install-verify.sh"

fail() {
	printf '%s\n' "$*" >&2
	exit 1
}

valid_sha256() {
	case "$1" in
	'' | *[!0-9a-f]*) return 1 ;;
	esac
	[ "${#1}" -eq 64 ]
}

check_digest() {
	[ -f "$1" ] && [ ! -L "$1" ] &&
		digest=$(busybox sha256sum "$1") && [ "${digest%% *}" = "$2" ]
}

flush_card() {
	busybox sync -f "$card" || fail "Cannot flush the system card"
}

slots() {
	slot_action=$1
	shift
	sh "${0%/*}/card-slots.sh" "$card" "$device" "$target" "$slot_action" "$build_id" "$@"
}

verify_board() {
	check_digest "$staging/board.sha256" "$board_checksums_sha" ||
		fail "The board file checksums failed verification"
	filtered=$staging/board-immutable.sha256
	if verify_file_checksums "$1" "$staging/board.sha256" "$2" "" "$filtered"; then
		if [ "$2" = after-apk ]; then
			busybox rm -f "$filtered" || fail "Cannot remove temporary board checksums"
		fi
	else
		if [ "$2" = after-apk ]; then
			busybox rm -f "$filtered" || :
		fi
		fail "The prepared board files failed verification"
	fi
}

verify_release_version() {
	busybox awk -v expected="$release_version" '
		/^VERSION_ID=/ { value = substr($0, 12); count++ }
		END { exit count != 1 || value != expected }
	' "$1/etc/os-release" || fail "The prepared system has a different release version"
}

stock_mount=
stock_writer=

cleanup() {
	if [ -n "$stock_writer" ]; then
		kill "$stock_writer" 2>/dev/null || :
		wait "$stock_writer" 2>/dev/null || :
		stock_writer=
	fi
	if [ -n "$stock_mount" ]; then
		if busybox mountpoint -q "$stock_mount"; then
			busybox umount "$stock_mount" || fail "Cannot unmount the stock filesystem"
		fi
		busybox rmdir "$stock_mount"
	fi
}

copy_stock_root() {
	stock_image=$staging/stock.ext4
	stock_checksums=$staging/stock.sha256
	trap cleanup EXIT
	trap 'exit 129' HUP
	trap 'exit 130' INT
	trap 'exit 143' TERM
	: >"$stock_image"
	busybox xzcat "$staging/root.ext4.xz" >"$stock_image" &
	stock_writer=$!
	last_size=-1
	while kill -0 "$stock_writer" 2>/dev/null; do
		stock_size=$(busybox stat -c %s "$stock_image") ||
			fail "Cannot measure the stock system image"
		[ "$stock_size" -le "$stock_bytes" ] || fail "The stock system image is too large"
		if [ "$stock_size" != "$last_size" ]; then
			card_progress card-writing "$stock_size" "$stock_bytes"
			last_size=$stock_size
		fi
		busybox sleep 1
	done
	if wait "$stock_writer"; then
		stock_writer=
	else
		stock_writer=
		fail "Cannot unpack the stock ext4 image onto the card"
	fi
	[ "$(busybox stat -c %s "$stock_image")" -eq "$stock_bytes" ] ||
		fail "The stock system image has the wrong size"
	card_progress card-writing "$stock_bytes" "$stock_bytes"
	flush_card
	card_progress card-verifying
	check_digest "$stock_image" "$root_sha" || fail "The stock ext4 image failed verification"

	stock_mount=$(busybox mktemp -d /run/fplinux-stock.XXXXXXXX)
	busybox mount -t ext4 -o loop,ro,noload,nosuid,nodev,noexec "$stock_image" "$stock_mount" ||
		fail "Cannot mount the stock ext4 image"
	stock_root=$stock_mount/system/a/root
	busybox cp -a "$stock_root" "$1" || fail "Cannot copy the stock system root"
	(
		cd "$stock_root"
		busybox find . -type f -exec busybox sha256sum '{}' +
	) >"$stock_checksums" || fail "Cannot read the stock system files"
	flush_card
	(cd "$1" && busybox sha256sum -cs "$stock_checksums") ||
		fail "The copied system files differ from the stock ext4 image"

	cleanup
	stock_mount=
	busybox rm -f "${stock_image:?}" "${stock_checksums:?}"
}

[ "$#" -ge 6 ] || fail "Invalid system card update arguments"
action=$1
card=$2
device=$3
target=$4
build_id=$5
fit_sha=$6
valid_sha256 "$fit_sha" || fail "Invalid personalized FIT digest"
case "$action:$#" in
inspect:6) ;;
prepare:12)
	root_sha=$7
	board_sha=$8
	board_checksums_sha=$9
	manifest_sha=${10}
	release_version=${11}
	stock_bytes=${12}
	valid_sha256 "$root_sha" && valid_sha256 "$board_sha" && valid_sha256 "$board_checksums_sha" && valid_sha256 "$manifest_sha" ||
		fail "Invalid stock image or board digest"
	case "$stock_bytes" in
	'' | 0* | *[!0-9]*) fail "Invalid stock image size" ;;
	esac
	;;
publish:9)
	board_checksums_sha=$7
	manifest_sha=$8
	release_version=$9
	valid_sha256 "$board_checksums_sha" && valid_sha256 "$manifest_sha" || fail "Invalid board checksums digest"
	;;
*) fail "Invalid system card update arguments" ;;
esac

selection=$(slots plan-update) || exit 1
case "$selection" in
'active a' | 'active b')
	check_digest "$card/system/${selection##* }/FPLINUX.ITB" "$fit_sha" ||
		fail "The active build has a different personalized FIT"
	if [ "$action" = inspect ]; then
		printf '%s\n' "$selection"
	else
		flush_card
	fi
	exit 0
	;;
'inactive a') previous=b ;;
'inactive b') previous=a ;;
*) fail "Invalid system card update slot" ;;
esac
if [ "$action" = inspect ]; then
	printf '%s\n' "$selection"
	exit 0
fi

staging=$card/system/.update
[ -d "$staging" ] && [ ! -L "$staging" ] || fail "The system card has no update staging directory"
pair=$staging/pair

if [ "$action" = prepare ]; then
	check_digest "$staging/fit.itb" "$fit_sha" || fail "The personalized FIT failed verification"
	check_digest "$staging/personal.manifest" "$manifest_sha" || fail "The phone data manifest failed verification"
	check_digest "$staging/board.tar" "$board_sha" || fail "The board archive failed verification"
	[ -f "$staging/root.ext4.xz" ] && [ ! -L "$staging/root.ext4.xz" ] ||
		fail "The stock ext4 image is missing"

	incoming=$staging/pair.new
	busybox rm -rf -- "${incoming:?}" "${pair:?}"
	busybox mkdir -m 0755 "$incoming"
	copy_stock_root "$incoming/root"
	verify_release_version "$incoming/root"
	(
		# The board layer can create leading rootfs directories.
		umask 022
		busybox tar --numeric-owner -xpf "$staging/board.tar" -C "$incoming/root" &&
			busybox tar --numeric-owner -xkpf "$staging/personal.tar" -C "$incoming/root"
	) || fail "Cannot prepare the board and phone files on the system card"
	busybox install -m 0644 "$incoming/root/etc/apk/world" "$incoming/base-world" ||
		fail "Cannot save the stock package selection"
	busybox cp "$staging/fit.itb" "$incoming/FPLINUX.ITB"
	busybox cp "$staging/personal.manifest" "$incoming/personal.manifest"
	flush_card
	verify_board "$incoming/root" full
	check_digest "$incoming/FPLINUX.ITB" "$fit_sha" || fail "The prepared FIT failed verification"
	busybox mv -T "$incoming" "$pair"
else
	[ -f "$pair/base-world" ] && [ ! -L "$pair/base-world" ] ||
		fail "The prepared system has no stock package selection"
	# APK updates world and the package database, which can be supplied by the board layer.
	verify_board "$pair/root" full
	sh "${0%/*}/card-apk-world.sh" restore "$card/system/$previous" "$pair/root" "$staging/apks"
	flush_card
	verify_board "$pair/root" after-apk
	verify_release_version "$pair/root"
	check_digest "$pair/FPLINUX.ITB" "$fit_sha" || fail "The prepared FIT failed verification"
	check_digest "$pair/personal.manifest" "$manifest_sha" || fail "The prepared phone data manifest failed verification"
	card_progress card-selecting
	slots activate "$pair"
fi
