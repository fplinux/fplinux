#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

set -eu
umask 077

fail() {
	refusal_reason=$*
	printf '%s\n' "$*" >&2
	exit 1
}

real_file() {
	[ -f "$1" ] && [ ! -L "$1" ]
}

real_directory() {
	[ -d "$1" ] && [ ! -L "$1" ]
}

decimal() {
	case "$1" in
	0) ;;
	'' | 0* | *[!0-9]*) return 1 ;;
	esac
	[ "${#1}" -le 12 ]
}

block_number() {
	[ -b "$1" ] || return 1
	device_hex=$(busybox stat -Lc '%t:%T' "$1") || return 1
	printf '%d:%d\n' "0x${device_hex%:*}" "0x${device_hex#*:}"
}

check_unused() {
	# Filesystem device numbers also catch aliases and bind mounts of ext4.
	busybox awk -v disk="$disk_number" -v boot="$boot_number" -v root="$root_number" '
		$3 == disk || $3 == boot || $3 == root { busy = 1 }
		END { exit busy }
	' /proc/self/mountinfo || fail "Unmount the SD card and release its swap before continuing"
	while read -r source type _; do
		[ "$type" = partition ] || continue
		swap=$(block_number "$(printf '%b' "$source")") || continue
		case "$swap" in
		"$disk_number" | "$boot_number" | "$root_number")
			fail "Unmount the SD card and release its swap before continuing"
			;;
		esac
	done </proc/swaps
}

check_mbr() {
	mbr=$(busybox od -An -v -j 440 -N 72 -tu1 "$device") || fail "Cannot read the SD card partition table"
	printf '%s\n' "$mbr" | busybox awk \
		-v signature="$disk_signature" -v boot_start="$boot_start" -v boot_size="$boot_size" \
		-v root_start="$root_start" -v root_size="$root_size" '
		function u32(at) {
			return byte[at] + 256 * byte[at + 1] + 65536 * byte[at + 2] + 16777216 * byte[at + 3]
		}
		{ for (i = 1; i <= NF; i++) byte[++count] = $i }
		END {
			if (count != 72 || byte[71] != 85 || byte[72] != 170 || u32(1) != signature ||
			    byte[7] != 0 || byte[11] != 12 || u32(15) != boot_start || u32(19) != boot_size ||
			    byte[23] != 0 || byte[27] != 131 || u32(31) != root_start || u32(35) != root_size)
				exit 1
			for (i = 39; i <= 70; i++) if (byte[i] != 0) exit 1
		}
	' || fail "The SD card MBR does not match the system card layout"
}

check_card() {
	[ -b "$device" ] && [ "$(busybox cat "$slot/device/type")" = SD ] ||
		fail "The selected SD card is no longer present"
	[ "$(busybox cat "$slot/ro")" = 0 ] && [ "$(busybox cat "$root_slot/ro")" = 0 ] ||
		fail "The selected SD card is read-only"
	[ "$(busybox cat "$slot/queue/logical_block_size")" = 512 ] ||
		fail "The card must use 512-byte sectors"
	[ -b "$boot_partition" ] && [ -b "$root_partition" ] || fail "The SD card has no system partitions"
	for partition in "$slot"/"${device##*/}"p*; do
		case "$partition" in
		"$boot_slot" | "$root_slot") ;;
		*) fail "The SD card has unexpected partitions" ;;
		esac
	done
	root_size=$(busybox cat "$root_slot/size")
	disk_size=$(busybox cat "$slot/size")
	decimal "$root_size" && decimal "$disk_size" &&
		[ "$root_size" -ge "$minimum_root_size" ] && [ "$((root_start + root_size))" -le "$disk_size" ] &&
		[ "$(busybox cat "$boot_slot/start")" = "$boot_start" ] &&
		[ "$(busybox cat "$boot_slot/size")" = "$boot_size" ] &&
		[ "$(busybox cat "$root_slot/start")" = "$root_start" ] ||
		fail "The SD card partition geometry does not match the system card layout"
	disk_number=$(busybox cat "$slot/dev")
	boot_number=$(busybox cat "$boot_slot/dev")
	root_number=$(busybox cat "$root_slot/dev")
	[ "$(block_number "$device")" = "$disk_number" ] &&
		[ "$(block_number "$boot_partition")" = "$boot_number" ] &&
		[ "$(block_number "$root_partition")" = "$root_number" ] ||
		fail "The SD card device nodes changed"
	check_unused
	check_mbr
}

mount_card() {
	busybox mount -t ext4 -o "$1,nosuid,nodev" "$root_partition" "$mount_dir" ||
		fail "Cannot mount the system card ext4 partition"
	mounted=1
}

unmount_card() {
	unmount_status=0
	if [ "$writable" -eq 1 ] && ! busybox sync -f "$mount_dir"; then
		printf '%s\n' 'Cannot sync the system card; keep the phone powered' >&2
		unmount_status=1
	fi
	if busybox umount "$mount_dir"; then
		mounted=0
	else
		printf '%s\n' 'Cannot unmount the system card; keep the phone powered' >&2
		unmount_status=1
	fi
	return "$unmount_status"
}

check_system() {
	real_directory "$system" && real_file "$system/target" &&
		printf '%s\n' "$target" | busybox cmp -s "$system/target" - ||
		fail "The SD card is not a stable FPLinux system card for this target"
}

mount_writable_card() {
	unmount_card
	check_card
	# APK lifecycle hooks run inside the verified candidate root.
	writable=1
	mount_card rw
	check_system
}

free_bytes() {
	statistics=$(busybox stat -f -c '%a %S' "$mount_dir") || fail "Cannot check system card space"
	# shellcheck disable=SC2086 # stat reports two decimal integers separated by a space.
	set -- $statistics
	[ "$#" -eq 2 ] && decimal "$1" && decimal "$2" || fail "Cannot check system card space"
	printf '%s\n' "$(($1 * $2))"
}

check_staging() {
	if [ -e "$staging" ] || [ -L "$staging" ]; then
		real_directory "$staging" || fail "The system card update directory is invalid"
	fi
}

journal_needs_recovery() {
	# The low byte of s_feature_incompat at 1024 + 96 contains INCOMPAT_RECOVER.
	features=$(busybox od -An -j 1120 -N 1 -tu1 "$root_partition") ||
		fail "Cannot check the system card ext4 journal"
	[ -n "$features" ] || fail "Cannot check the system card ext4 journal"
	[ "$((features & 4))" -ne 0 ]
}

check_package_selection() {
	busybox mkdir -p "$preflight/root"
	busybox tar -xf "$work/apk-preflight.tar" -C "$preflight" &&
		busybox tar -xf "$preflight/apk-state.tar" -C "$preflight/root" ||
		fail "Cannot read the release APK preflight data"
	real_file "$preflight/Packages.adb" && real_file "$preflight/fplinux-build.rsa.pub" ||
		fail "The release APK preflight data has no index or public key"
	preflight_result=$(sh "$work/card-apk-world.sh" preflight "$system/$active" "$preflight/root" "$preflight" 2>&1) ||
		fail "$preflight_result"
	[ -z "$preflight_result" ] || printf '%s\n' "$preflight_result" >&2
}

cleanup() {
	status=$?
	cleanup_failed=0
	trap - EXIT
	trap '' HUP INT TERM
	if [ "$mounted" -eq 1 ] && ! unmount_card; then
		cleanup_failed=1
		[ "$status" -ne 0 ] || status=1
	fi
	busybox rm -f -- "$work/card-update-reader.sh" "$work/card-slots.sh" \
		"$work/update-card.sh" "$work/card-apk-world.sh" "$work/card-progress.sh" \
		"$work/card-install-verify.sh" "$work/transfer.sha256" \
		"$work/apk-preflight.tar" "$work/personal.manifest" || :
	busybox rm -rf -- "${work:?}/apk-preflight" || :
	busybox rmdir -- "$mount_dir" "$work" 2>/dev/null || :
	if [ "$status" -eq 0 ]; then
		case "$outcome" in
		'updated '*) card_progress card-pending ;;
		esac
		printf '%s\n' "$outcome"
	elif [ "$cleanup_failed" -eq 0 ] && [ "$writable" -eq 0 ] && [ -n "$refusal_reason" ]; then
		encoded=$(printf '%s' "$refusal_reason" | busybox base64 | busybox tr -d '\n')
		printf 'refused %s\n' "$encoded"
		status=42
	fi
	exit "$status"
}

case "$0" in
/tmp/fplinux-card-update.*/card-update-reader.sh) work=${0%/*} ;;
*) fail "Invalid system card reader work directory" ;;
esac
. "$work/card-progress.sh"
mount_dir=$work/mount
system=$mount_dir/system
staging=$system/.update
preflight=$work/apk-preflight
mounted=0
writable=0
outcome=
refusal_reason=
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

[ "$#" -eq 9 ] || [ "$#" -eq 16 ] || [ "$#" -eq 21 ] ||
	fail "Invalid system card reader arguments"
action=$1 device=$2 target=$3 build=$4
disk_signature=$5 boot_start=$6 boot_size=$7 root_start=$8 minimum_root_size=$9
case "$device" in
/dev/mmcblk[0-9] | /dev/mmcblk[0-9][0-9]) ;;
*) fail "Expected a whole SD card device" ;;
esac
case "$target" in
'' | [!a-z0-9]* | *[!a-z0-9-]*) fail "Invalid system card target" ;;
esac
case "$build" in
'' | *[!0-9a-f]*) fail "Invalid system card build identity" ;;
esac
[ "${#build}" -eq 12 ] || fail "Invalid system card build identity"
for number in "$disk_signature" "$boot_start" "$boot_size" "$root_start" "$minimum_root_size"; do
	decimal "$number" || fail "Invalid system card layout"
done
[ "$disk_signature" -le 4294967295 ] && [ "$boot_start" -eq 65536 ] && [ "$boot_size" -gt 0 ] &&
	[ "$((boot_start + boot_size))" -eq "$root_start" ] && [ "$minimum_root_size" -gt 0 ] ||
	fail "Invalid system card layout"
case "$action:$#" in
preview:16 | update:21)
	required=${10} fit_hash=${11} root_hash=${12} board_hash=${13} checksums_hash=${14} manifest_hash=${15}
	release_version=${16}
	decimal "$required" && [ "$required" -gt 0 ] || fail "Invalid system card space requirement"
	if [ "$action" = update ]; then
		expected_slot=${17} expected_build=${18} expected_fit=${19} expected_manifest=${20} consent=${21}
		case "$expected_slot:$consent" in
		a:allow-loss | b:allow-loss | a:preserve | b:preserve) ;;
		*) fail "Invalid system card update consent" ;;
		esac
	fi
	;;
rollback:9) ;;
*) fail "Unknown system card reader action" ;;
esac

busybox od -An -v -tu1 /proc/device-tree/fplinux-session/fplinux,boot-purpose |
	busybox awk '{ for (i = 1; i <= NF; i++) byte[++count] = $i }
		END { exit count != 4 || byte[1] != 0 || byte[2] != 0 || byte[3] != 0 || byte[4] != 1 }' &&
	awk '
	$5 == "/" { for (i = 7; i <= NF; i++) if ($i == "-" && $(i + 1) == "overlay") ram = 1 }
	END { exit !ram }
' /proc/self/mountinfo || fail "Boot the FPLinux RAM reader before using the system card"

slot=/sys/block/${device##*/}
boot_partition=${device}p1
root_partition=${device}p2
boot_slot=$slot/${boot_partition##*/}
root_slot=$slot/${root_partition##*/}

# Installation and updates must never own the card concurrently, even across SSH clients.
exec 9>/run/fplinux-card-install.lock
busybox flock -n 9 || fail "Another system card operation is still active; keep the phone powered"
check_card
busybox mkdir "$mount_dir"
mount_card ro,noload,noexec
check_system

if journal_needs_recovery; then
	[ "$action" = rollback ] ||
		fail "The system card journal needs recovery before its contents can be inspected"
	# Recovery has an explicit build selection. Inspect the durable
	# state only after replay, never the stale noload view.
	unmount_card
	check_card
	writable=1
	mount_card ro,noexec
	check_system
fi

if [ "$action" = rollback ]; then
	if [ "$writable" -eq 0 ]; then
		rollback_error=$(sh "$work/card-slots.sh" "$mount_dir" "$device" "$target" plan-rollback "$build" 2>&1) ||
			fail "$rollback_error"
	fi
	writable=1
	sh "$work/card-slots.sh" "$mount_dir" "$device" "$target" rollback "$build" >&2
	outcome="rolled-back $build"
	exit 0
fi

manifest_digest=$(busybox sha256sum "$work/personal.manifest") ||
	fail "Cannot read the candidate phone data manifest"
[ "${manifest_digest%% *}" = "$manifest_hash" ] || fail "The candidate phone data manifest failed verification"
slot_state=$(sh "$work/update-card.sh" inspect "$mount_dir" "$device" "$target" "$build" "$fit_hash" 2>&1) ||
	fail "$slot_state"
case "$slot_state" in
'active a' | 'active b')
	[ "$action" = preview ] || fail "The selected system changed after the update preview"
	active=${slot_state##* }
	real_file "$system/$active/personal.manifest" &&
		busybox cmp -s "$work/personal.manifest" "$system/$active/personal.manifest" ||
		fail "The active build has different phone data"
	ready_state=$(sh "$work/card-slots.sh" "$mount_dir" "$device" "$target" status "$build" "$active" 2>&1) ||
		fail "$ready_state"
	case "$ready_state" in
	pending) outcome="pending $build" ;;
	confirmed) outcome="active $build" ;;
	*) fail "The selected system has an invalid ready state" ;;
	esac
	exit 0
	;;
'inactive a') active=b ;;
'inactive b') active=a ;;
*) fail "Cannot identify an inactive system card slot" ;;
esac
busybox awk -v candidate="$release_version" '
	function valid(value, parts, count, i) {
		count = split(value, parts, ".")
		if (count != 3) return 0
		for (i = 1; i <= 3; i++)
			if (parts[i] !~ /^(0|[1-9][0-9]*)$/) return 0
		return 1
	}
	/^VERSION_ID=/ { current = substr($0, 12); count++ }
	END {
		if (count != 1 || !valid(current, old) || !valid(candidate, new)) exit 1
		for (i = 1; i <= 3; i++) {
			if (length(new[i]) != length(old[i])) exit length(new[i]) > length(old[i]) ? 0 : 1
			if (("x" new[i]) != ("x" old[i])) exit ("x" new[i]) > ("x" old[i]) ? 0 : 1
		}
		exit 1
	}
' "$system/$active/root/etc/os-release" || fail "The update must be a strictly newer release"
real_file "$system/$active/personal.manifest" || fail "The active system has no phone data manifest"
old_features=$(busybox sed -n '1s/^features=//p' "$system/$active/personal.manifest")
new_features=$(busybox sed -n '1s/^features=//p' "$work/personal.manifest")
decimal "$old_features" && decimal "$new_features" &&
	[ "$old_features" -le 15 ] && [ "$new_features" -le 15 ] ||
	fail "The system card phone data manifest has invalid features"
active_build=$(busybox awk -F= '$1 == "BUILD_ID" { value = substr($0, 10); count++ }
	END { if (count != 1) exit 1; print value }' "$system/$active/root/etc/os-release") ||
	fail "The active system has no build identity"
active_fit=$(busybox sha256sum "$system/$active/FPLINUX.ITB") ||
	fail "Cannot read the active system FIT"
active_fit=${active_fit%% *}
active_manifest=$(busybox sha256sum "$system/$active/personal.manifest") ||
	fail "Cannot read the active phone data manifest"
active_manifest=${active_manifest%% *}
if [ "$action" = preview ]; then
	encoded=$(busybox base64 "$system/$active/personal.manifest" | busybox tr -d '\n') ||
		fail "Cannot read the active phone data manifest"
	outcome="preview $build $active $active_build $active_fit $encoded"
	exit 0
fi
[ "$active" = "$expected_slot" ] && [ "$active_build" = "$expected_build" ] &&
	[ "$active_fit" = "$expected_fit" ] && [ "$active_manifest" = "$expected_manifest" ] ||
	fail "The selected system changed after the update preview"
if [ "$((old_features & ~new_features))" -ne 0 ] && [ "$consent" != allow-loss ]; then
	fail "The update would remove an available feature; separate consent is required"
fi
check_staging
available=$(free_bytes)
if [ -d "$staging" ]; then
	blocks=$(busybox du -sk "$staging") || fail "Cannot check existing update staging size"
	blocks=${blocks%%[[:space:]]*}
	decimal "$blocks" || fail "Cannot check existing update staging size"
	available=$((available + blocks * 1024))
fi
[ "$available" -ge "$required" ] || fail "The system card does not have enough free space for the update"
check_package_selection

mount_writable_card
card_progress card-writing
busybox rm -rf -- "${staging:?}"
[ "$(free_bytes)" -ge "$required" ] || fail "The system card does not have enough free space for the update"
busybox mkdir -p "$staging/apks"
busybox cp -- "$preflight/Packages.adb" "$preflight/fplinux-build.rsa.pub" "$staging/apks/" ||
	fail "Cannot prepare the release APK index on the system card"
busybox tar -xf - -C "$staging" || fail "The system card update transfer was interrupted"
busybox sync -f "$staging" || fail "Cannot sync the transferred system card files"
(
	cd "$staging"
	busybox sha256sum -cs "$work/transfer.sha256"
) || fail "The transferred system card files failed verification"
sh "$work/update-card.sh" prepare "$mount_dir" "$device" "$target" "$build" "$fit_hash" "$root_hash" "$board_hash" "$checksums_hash" "$manifest_hash" "$release_version" "$((minimum_root_size * 512))" >&2
sh "$work/update-card.sh" publish "$mount_dir" "$device" "$target" "$build" "$fit_hash" "$checksums_hash" "$manifest_hash" "$release_version" >&2
busybox rm -rf -- "${staging:?}"
card_progress card-syncing
outcome="updated $build"
