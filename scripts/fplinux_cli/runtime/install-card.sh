#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

set -eu
umask 077

fail() {
	refusal_reason=$*
	printf '%s\n' "$*" >&2
	exit 1
}

card_host_public_key() {
	key_details=$(/usr/bin/dropbearkey -y -f "$1" 2>/dev/null) || return 1
	printf '%s\n' "$key_details" | busybox awk '$1 == "ssh-ed25519" { print $2 }'
}

if [ "$#" -eq 2 ] && [ "$1" = prepare-access ]; then
	[ "$2" = "${0%/*}" ] || fail "Invalid system card staging directory"
	/usr/bin/dropbearkey -t ed25519 -f "$2/host-key" >/dev/null 2>&1 ||
		fail "Cannot generate a system card SSH host key"
	chmod 0600 "$2/host-key"
	card_host_public_key "$2/host-key" || fail "Cannot read the system card SSH host key"
	exit 0
fi

. "${0%/*}/card-progress.sh"
. "${0%/*}/card-install-verify.sh"

[ "$#" -eq 19 ] || fail "Invalid release card writer arguments"
device=$1
staging=$2
boot_start=$3
boot_mib=$4
root_start=$5
root_mib=$6
boot_prefix_mib=$7
boot_hash=$8
root_hash=$9
target=${10}
build_id=${11}
board_hash=${12}
personal_hash=${13}
checksums_hash=${14}
fit_hash=${15}
manifest_hash=${16}
defaults_hash=${17}
apk_checksums_hash=${18}
host_key_body=${19}

case "$device" in
/dev/mmcblk[0-9] | /dev/mmcblk[0-9][0-9]) ;;
*) fail "Expected a whole SD card device" ;;
esac
for mib in "$boot_start" "$boot_mib" "$root_start" "$root_mib" "$boot_prefix_mib"; do
	case "$mib" in
	'' | 0* | *[!0-9]*) fail "Invalid release card layout" ;;
	esac
	[ "${#mib}" -le 4 ] || fail "Invalid release card layout"
done
[ "$boot_start" -eq 32 ] && [ "$((boot_start + boot_mib))" -eq "$root_start" ] &&
	[ "$boot_prefix_mib" -gt "$boot_start" ] && [ "$boot_prefix_mib" -le "$root_start" ] &&
	[ "$((root_start + root_mib))" -le 4096 ] || fail "Invalid release card layout"
case "$target" in
'' | [!a-z0-9]* | *[!a-z0-9-]*) fail "Invalid system card target" ;;
esac
case "$build_id" in
'' | *[!0-9a-f]*) fail "Invalid system card build identity" ;;
esac
[ "${#build_id}" -eq 12 ] || fail "Invalid system card build identity"

slot=/sys/block/${device##*/}
boot_partition=${device}p1
root_partition=${device}p2
minimum_sectors=$(((root_start + root_mib) * 2048))
write_mib=$((boot_prefix_mib + root_mib))

check_card() {
	busybox od -An -v -tu1 /proc/device-tree/fplinux-session/fplinux,boot-purpose |
		busybox awk '{ for (i = 1; i <= NF; i++) byte[++count] = $i }
			END { exit count != 4 || byte[1] != 0 || byte[2] != 0 || byte[3] != 0 || byte[4] != 1 }' &&
		[ "$(awk '$2 == "/" { print $3 }' /proc/mounts)" = overlay ] ||
		fail "Boot the FPLinux RAM reader before installing to the card"
	# MMC disks appear and disappear as a whole, so the card type identifies microSD.
	[ -b "$device" ] && [ "$(cat "$slot/device/type")" = SD ] ||
		fail "The selected SD card is no longer present"
	[ "$(cat "$slot/ro")" = 0 ] || fail "The selected SD card is read-only"
	[ "$(cat "$slot/queue/logical_block_size")" = 512 ] ||
		fail "The card must use 512-byte sectors"
	[ "$(cat "$slot/size")" -ge "$minimum_sectors" ] || fail "The selected card is too small"
	awk -v device="$device" '
		$1 == device || index($1, device "p") == 1 { busy = 1 }
		END { exit busy }
	' /proc/mounts /proc/swaps || fail "Unmount the SD card and release its swap before installation"
}

check_partitions() {
	check_card
	check_partition "$boot_partition" "$boot_start" "$boot_mib"
	check_partition "$root_partition" "$root_start" "$root_mib"
}

check_partition() {
	partition_slot=$slot/${1##*/}
	[ -b "$1" ] && [ "$(cat "$partition_slot/start")" = "$(($2 * 2048))" ] &&
		[ "$(cat "$partition_slot/size")" = "$(($3 * 2048))" ] ||
		fail "The SD card partition layout does not match the release"
}

stream_source=
stream_sink=
mounted=
work=
apk_work=
card_writing=0
refusal_reason=

remove_apk_repository() {
	busybox rm -rf -- "${apk_work:?}" || return 1
	apk_work=
}

cleanup() {
	status=$?
	cleanup_failed=0
	trap - EXIT
	trap '' HUP INT TERM
	for child in "$stream_sink" "$stream_source"; do
		if [ -n "$child" ]; then
			kill "$child" 2>/dev/null || :
			wait "$child" 2>/dev/null || :
		fi
	done
	if [ -n "$apk_work" ]; then
		remove_apk_repository || printf '%s\n' "Cannot remove the temporary APK repository" >&2
	fi
	if [ "$card_writing" -eq 1 ]; then
		busybox sync || printf '%s\n' "Cannot sync the SD card" >&2
	fi
	if [ -n "$mounted" ] && busybox mountpoint -q "$mounted"; then
		if ! busybox umount "$mounted"; then
			printf '%s\n' "Cannot unmount the SD card; keep the phone on" >&2
			cleanup_failed=1
		fi
	fi
	if [ -n "$work" ]; then
		rm -f "$work/stream" "$work/result" || :
		rmdir "$work/mount" "$work" 2>/dev/null || :
	fi
	if [ "$status" -ne 0 ] && [ "$cleanup_failed" -eq 0 ] && [ "$card_writing" -eq 0 ] && [ -n "$refusal_reason" ]; then
		encoded=$(printf '%s' "$refusal_reason" | busybox base64 | busybox tr -d '\n')
		printf 'refused %s\n' "$encoded"
		status=42
	fi
	exit "$status"
}

start_stream() {
	"$@" >"$work/stream" &
	stream_source=$!
}

consume_stream() {
	"$@" <"$work/stream" >"$work/result" &
	stream_sink=$!
	if wait "$stream_sink"; then
		stream_sink=
	else
		stream_sink=
		return 1
	fi
	if wait "$stream_source"; then
		stream_source=
	else
		stream_source=
		return 1
	fi
}

write_card_chunks() {
	offset=$1 remaining=$2 completed=$3
	exec 3<"$work/stream"
	while [ "$remaining" -gt 0 ]; do
		chunk=16
		[ "$remaining" -ge "$chunk" ] || chunk=$remaining
		busybox dd of="$device" bs=1048576 seek="$offset" count="$chunk" \
			iflag=fullblock conv=notrunc status=none <&3 >"$work/result" &
		stream_sink=$!
		if ! wait "$stream_sink"; then
			stream_sink=
			exec 3<&-
			return 1
		fi
		stream_sink=
		offset=$((offset + chunk))
		remaining=$((remaining - chunk))
		completed=$((completed + chunk))
		card_progress card-writing "$((completed * 1048576))" "$((write_mib * 1048576))"
	done
	exec 3<&-
	if wait "$stream_source"; then
		stream_source=
	else
		stream_source=
		return 1
	fi
}

read_card_chunks() (
	read_chunk=
	trap 'if [ -n "$read_chunk" ]; then kill "$read_chunk" 2>/dev/null || :; wait "$read_chunk" 2>/dev/null || :; fi; exit 1' HUP INT TERM
	offset=$1 remaining=$2 completed=$3
	while [ "$remaining" -gt 0 ]; do
		chunk=16
		[ "$remaining" -ge "$chunk" ] || chunk=$remaining
		busybox dd if="$device" bs=1048576 skip="$offset" count="$chunk" status=none &
		read_chunk=$!
		if ! wait "$read_chunk"; then
			read_chunk=
			exit 1
		fi
		read_chunk=
		offset=$((offset + chunk))
		remaining=$((remaining - chunk))
		completed=$((completed + chunk))
		card_progress card-verifying "$((completed * 1048576))" "$((write_mib * 1048576))"
	done
)

check_digest() {
	digest_line=$(busybox sha256sum "$1") && [ "${digest_line%% *}" = "$2" ]
}

check_stream_digest() {
	consume_stream busybox sha256sum && read -r digest_line <"$work/result" &&
		[ "${digest_line%% *}" = "$1" ]
}

mount_root() {
	mounted=$work/mount
	busybox mount -t ext4 -o "$1,nosuid,nodev" "$root_partition" "$mounted" ||
		fail "Cannot mount the system card partition"
}

verify_shared_directory() {
	mounted=$work/mount
	busybox mount -t vfat -o ro,nosuid,nodev,noexec "$boot_partition" "$mounted" ||
		fail "Cannot mount the SD card boot partition for verification"
	[ -d "$mounted/Shared" ] || fail "The SD card lacks the Shared directory"
	unmount_partition
}

unmount_partition() {
	busybox umount "$mounted" || fail "Cannot unmount the SD card; keep the phone on"
	mounted=
}

install_card_access() {
	for access_file in device-id usb-network client-key host-key; do
		busybox cp "$staging/$access_file" "$access_dir/$access_file"
		chmod 0600 "$access_dir/$access_file"
	done
}

verify_card_access() {
	[ -d "$access_dir" ] && [ ! -L "$access_dir" ] &&
		[ "$(busybox stat -c %a:%u:%g "$access_dir")" = 700:0:0 ] || return 1
	for access_file in device-id usb-network client-key host-key; do
		verify_private_root_file "$access_dir/$access_file" &&
			busybox cmp -s "$staging/$access_file" "$access_dir/$access_file" || return 1
	done
}

install_default_apps() {
	apk_work=$(busybox mktemp -d "$mounted/system/.install-apks.XXXXXXXX") ||
		fail "Cannot stage the release APKs on the SD card"
	busybox tar -xf - -C "$apk_work" || fail "The release APK transfer was interrupted"
	(
		cd "$apk_work"
		busybox sha256sum -cs "$staging/apks.sha256"
	) || fail "The transferred release APKs failed verification"
	sh "$staging/card-apk-world.sh" install "$staging/default-apps" "$slot_root" "$apk_work"
	remove_apk_repository || fail "Cannot remove the temporary APK repository"
}

exec 9>/run/fplinux-card-install.lock
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
busybox flock -n 9 || fail "Another system card installation is running in this reader"
check_card
work=$(mktemp -d "$staging/work.XXXXXXXX")
mkdir "$work/mount"
mkfifo "$work/stream"

check_digest "$staging/board.tar" "$board_hash" || fail "The board archive failed verification"
check_digest "$staging/personal.tar" "$personal_hash" || fail "The personal archive failed verification"
check_digest "$staging/installed.sha256" "$checksums_hash" || fail "The installed file checksums failed verification"
check_digest "$staging/fit.itb" "$fit_hash" || fail "The personalized FIT failed verification"
check_digest "$staging/personal.manifest" "$manifest_hash" || fail "The phone data manifest failed verification"
fit_size=$(busybox stat -c %s "$staging/fit.itb")
[ "$fit_size" -gt 0 ] && [ "$fit_size" -le 12582912 ] || fail "The personalized FIT exceeds its slot or is empty"
check_digest "$staging/default-apps" "$defaults_hash" || fail "The default APK selections failed verification"
check_digest "$staging/apks.sha256" "$apk_checksums_hash" || fail "The release APK checksums failed verification"
[ "$(wc -c <"$staging/device-id")" -eq 32 ] &&
	[ "$(wc -c <"$staging/usb-network")" -eq 256 ] &&
	[ "$(wc -c <"$staging/client-key")" -eq 68 ] || fail "Invalid system card access files"
verify_private_root_file "$staging/host-key" && [ "${#host_key_body}" -eq 68 ] &&
	[ "$(card_host_public_key "$staging/host-key")" = "$host_key_body" ] || fail "The card SSH host key failed verification"
start_stream busybox xzcat "$staging/boot.xz"
check_stream_digest "$boot_hash" || fail "The boot image failed verification"
start_stream busybox xzcat "$staging/root.ext4.xz"
check_stream_digest "$root_hash" || fail "The ext4 image failed verification"

check_card
card_writing=1
card_progress card-writing 0 "$((write_mib * 1048576))"
start_stream busybox xzcat "$staging/boot.xz"
write_card_chunks 0 "$boot_prefix_mib" 0 ||
	fail "Cannot write the boot image to the SD card"
check_card
start_stream busybox xzcat "$staging/root.ext4.xz"
write_card_chunks "$root_start" "$root_mib" "$boot_prefix_mib" ||
	fail "Cannot write the ext4 image to the SD card"
card_progress card-syncing
busybox sync || fail "Cannot sync the SD card before readback"
check_card
busybox blockdev --flushbufs "$device" || fail "Cannot flush the SD card before readback"
card_progress card-verifying 0 "$((write_mib * 1048576))"
start_stream read_card_chunks 0 "$boot_prefix_mib" 0
check_stream_digest "$boot_hash" || fail "The SD card boot bytes do not match the release"
start_stream read_card_chunks "$root_start" "$root_mib" "$boot_prefix_mib"
check_stream_digest "$root_hash" || fail "The SD card ext4 bytes do not match the release"

busybox blockdev --rereadpt "$device" || fail "Cannot reread the SD card partition table"
check_partitions
verify_shared_directory
check_partitions
mount_root rw,noexec
slot_root=$mounted/system/a/root
slot_fit=$mounted/system/a/FPLINUX.ITB
access_dir=$mounted/data/etc/fplinux/card-access
[ -d "$slot_root" ] && [ -d "$access_dir" ] && [ ! -L "$access_dir" ] ||
	fail "The release ext4 image lacks the initial system and data directories"
for path in "$mounted/system/target" "$slot_fit"; do
	[ ! -e "$path" ] && [ ! -L "$path" ] ||
		fail "The release ext4 image already contains a system card record or FIT"
done
(
	# Tar can create leading directories. Use the normal rootfs directory mode.
	umask 022
	busybox tar --numeric-owner -xpf "$staging/board.tar" -C "$slot_root" ||
		fail "Cannot install the board files on the SD card"
	busybox tar --numeric-owner -xkpf "$staging/personal.tar" -C "$slot_root" ||
		fail "Cannot install this phone's firmware on the SD card"
)
busybox cp "$staging/fit.itb" "$slot_fit" || fail "Cannot write the FIT to the SD card"
busybox cp "$staging/personal.manifest" "$mounted/system/a/personal.manifest" ||
	fail "Cannot write the phone data manifest to the SD card"
world=$slot_root/etc/apk/world
base_world=$mounted/system/a/base-world
[ -f "$world" ] && [ ! -L "$world" ] || fail "The system card root has no base package selections"
busybox cp "$world" "$base_world" || fail "Cannot record the system card base package selections"
chmod 0644 "$base_world"
install_card_access
busybox sync || fail "Cannot sync the installed system files"
unmount_partition
check_partitions
busybox blockdev --flushbufs "$root_partition" || fail "Cannot flush the SD card root filesystem"
mount_root ro,noload,noexec
verify_installed_files "$mounted" "$staging" "$work" full ||
	fail "The SD card root files or firmware permissions do not match"
verify_card_access || fail "The SD card SSH access files or permissions do not match"
check_digest "$slot_fit" "$fit_hash" || fail "The SD card FIT does not match the phone's FIT"
check_digest "$mounted/system/a/personal.manifest" "$manifest_hash" ||
	fail "The SD card phone data manifest does not match"
busybox cmp -s "$base_world" "$world" || fail "The system card base package selections differ"
unmount_partition

check_partitions
# APK lifecycle hooks run inside the verified root before the slot is selected.
mount_root rw
install_default_apps
busybox sync -f "$mounted" || fail "Cannot sync the prepared system card"
verify_installed_files "$mounted" "$staging" "$work" after-apk ||
	fail "The prepared system files or firmware permissions do not match"
check_digest "$slot_fit" "$fit_hash" || fail "The prepared system FIT does not match"
check_digest "$mounted/system/a/personal.manifest" "$manifest_hash" ||
	fail "The prepared system phone data manifest does not match"
card_progress card-selecting
sh "$staging/card-slots.sh" "$mounted" "$device" "$target" initialize "$build_id"
card_progress card-syncing
unmount_partition
check_card
card_writing=0
