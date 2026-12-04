#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Manage ext4 system pairs and their whole-card boot records.

set -eu
umask 077

fail() {
	printf '%s\n' "$*" >&2
	exit 1
}

real_file() {
	[ -f "$1" ] && [ ! -L "$1" ]
}

real_directory() {
	[ -d "$1" ] && [ ! -L "$1" ]
}

valid_build_id() {
	case "$1" in
	'' | *[!0-9a-f]*) return 1 ;;
	esac
	[ "${#1}" -eq 12 ]
}

pair_build_id() {
	pair=$1
	real_directory "$pair" && real_file "$pair/FPLINUX.ITB" &&
		[ -s "$pair/FPLINUX.ITB" ] && real_directory "$pair/root" &&
		real_directory "$pair/root/etc" && real_file "$pair/root/etc/os-release" ||
		fail "$2 lacks its FIT or root"
	build_id=$(busybox awk -F= '
		$1 == "BUILD_ID" { id = substr($0, 10); count++ }
		END { if (count != 1) exit 1; print id }
	' "$pair/root/etc/os-release") && valid_build_id "$build_id" ||
		fail "$2 lacks a build identity"
	printf '%s\n' "$build_id"
}

slot_build_id() {
	pair_build_id "$system/$1" "System card slot $1"
}

record_lba() {
	case "$1:$2" in
	a:primary) printf '%s\n' 2048 ;;
	a:secondary) printf '%s\n' 3072 ;;
	b:primary) printf '%s\n' 4096 ;;
	b:secondary) printf '%s\n' 5120 ;;
	esac
}

fit_lba() {
	case "$1" in
	a) printf '%s\n' 8192 ;;
	b) printf '%s\n' 32768 ;;
	esac
}

record_header() {
	printf 'FPLBOOT1 %010u %08u %s\n' "$1" "$2" "$3"
}

record_bytes() (
	checksum=$(record_header "$@" | busybox sha256sum) || return 1
	record_header "$@" && printf '%s\n' "${checksum%% *}" &&
		busybox dd if=/dev/zero bs=353 count=1 status=none
)

read_record() (
	busybox dd if="$device" bs=512 skip="$1" count=1 status=none >"$boot_sector" || return 1
	fields=$(busybox head -c 94 "$boot_sector" | LC_ALL=C busybox awk -v capacity="$fit_capacity" '
		NF == 4 && $1 == "FPLBOOT1" && length($2) == 10 && $2 ~ /^[0-9]+$/ &&
		length($3) == 8 && $3 ~ /^[0-9]+$/ && length($4) == 64 && $4 ~ /^[0-9a-f]+$/ &&
		$2 + 0 > 0 && $2 + 0 <= 4294967295 && $3 + 0 > 0 && $3 + 0 <= capacity {
			printf "%.0f %.0f %s\n", $2 + 0, $3 + 0, $4
		}
	') || return 1
	[ -n "$fields" ] || return 1
	# shellcheck disable=SC2086 # The parser emits three validated fields without embedded whitespace.
	record_bytes $fields | busybox cmp -s "$boot_sector" - || return 1
	printf '%s\n' "$fields"
)

load_slot_records() {
	primary_lba=$(record_lba "$1" primary)
	secondary_lba=$(record_lba "$1" secondary)
	primary_record=$(read_record "$primary_lba") || primary_record=
	secondary_record=$(read_record "$secondary_lba") || secondary_record=
	primary_generation=${primary_record%% *}
	secondary_generation=${secondary_record%% *}
	primary_generation=${primary_generation:-0}
	secondary_generation=${secondary_generation:-0}
	if [ "$primary_generation" -eq "$secondary_generation" ] && [ "$primary_record" != "$secondary_record" ]; then
		fail "The system card boot record copies disagree for slot $1"
	fi
	if [ "$primary_generation" -ge "$secondary_generation" ]; then
		slot_record=$primary_record slot_generation=$primary_generation slot_promotion_lba=$secondary_lba
	else
		slot_record=$secondary_record slot_generation=$secondary_generation slot_promotion_lba=$primary_lba
	fi
}

valid_raw_fit() (
	[ -n "$2" ] || return 1
	lba=$(fit_lba "$1")
	fields=${2#* }
	size=${fields%% *}
	digest=$(busybox dd if="$device" bs=512 skip="$lba" count="$(((size + 511) / 512))" status=none |
		busybox head -c "$size" | busybox sha256sum) || return 1
	[ "${digest%% *}" = "${fields##* }" ]
)

select_active() {
	if [ "$generation_a" -ge "$generation_b" ]; then
		newer=a older=b newest_record=$record_a oldest_record=$record_b
	else
		newer=b older=a newest_record=$record_b oldest_record=$record_a
	fi
	[ -n "$newest_record" ] ||
		fail "The system card has no intact boot record and FIT"
	active=$newer other=$older active_record=$newest_record other_record=$oldest_record
	if [ "$action" != rollback ] && [ "$action" != plan-rollback ]; then
		valid_raw_fit "$active" "$active_record" ||
			fail "The system card has no intact boot record and FIT"
	fi
	case "$other" in
	a) other_promotion_lba=$promotion_a ;;
	b) other_promotion_lba=$promotion_b ;;
	esac
}

matching_record() {
	real_file "$1" && printf '%s\n' "$2" | busybox cmp -s "$1" -
}

pair_fit_fields() (
	size=$(busybox stat -c %s "$1") && [ "$size" -gt 0 ] && [ "$size" -le "$fit_capacity" ] ||
		fail "The system card FIT exceeds its slot or is empty"
	digest=$(busybox sha256sum "$1") || return 1
	printf '%s %s\n' "$size" "${digest%% *}"
)

matching_fit() {
	[ -n "$2" ] && fields=$(pair_fit_fields "$system/$1/FPLINUX.ITB") && [ "$fields" = "${2#* }" ]
}

confirmed_build() (
	build_id=$(slot_build_id "$1") && [ "$build_id" = "$2" ] &&
		matching_fit "$1" "$3" && matching_record "$system/$1/ready" "$build_id ${3##* }"
)

pending=

cleanup() {
	if [ -n "$pending" ]; then
		busybox rm -f -- "${pending:?}"
	fi
	if [ -n "$boot_sector" ]; then
		busybox rm -f -- "${boot_sector:?}"
	fi
}

flush_card() {
	busybox sync -f "$system" || fail "Cannot flush the system card"
}

publish() {
	# The caller owns the card lock and has completed staging before publication.
	if [ -e "$1" ] || [ -L "$1" ]; then
		real_file "$1" || fail "The system card record is invalid: ${1##*/}"
	fi
	pending=$(busybox mktemp "$system/.record.XXXXXXXX")
	printf '%s\n' "$2" >"$pending"
	flush_card
	busybox mv -f "$pending" "$1" || fail "Cannot publish the system card record: ${1##*/}"
	pending=
	flush_card
}

flush_device() {
	if [ -b "$device" ]; then
		busybox blockdev --flushbufs "$device" || fail "Cannot flush the system card before readback"
	fi
}

write_boot_sector() {
	busybox dd if="$boot_sector" of="$device" bs=512 seek="$1" count=1 conv=notrunc,fsync status=none ||
		fail "Cannot write the system card boot record"
	flush_device
	busybox dd if="$device" bs=512 skip="$1" count=1 status=none | busybox cmp -s "$boot_sector" - ||
		fail "The system card boot record failed readback verification"
}

retire_boot_records() {
	retire_primary_lba=$(record_lba "$1" primary)
	retire_secondary_lba=$(record_lba "$1" secondary)
	busybox dd if=/dev/zero bs=512 count=1 status=none >"$boot_sector" || exit 1
	# Keep the newest copy usable until the older copy has been cleared.
	if [ "$2" -eq "$retire_primary_lba" ]; then
		write_boot_sector "$retire_primary_lba"
		write_boot_sector "$retire_secondary_lba"
	else
		write_boot_sector "$retire_secondary_lba"
		write_boot_sector "$retire_primary_lba"
	fi
}

publish_boot_record() {
	# shellcheck disable=SC2086 # FIT fields contain a decimal byte count and a lowercase digest.
	record_bytes "$2" $3 >"$boot_sector" || fail "Cannot prepare the system card boot record"
	write_boot_sector "$1"
}

write_raw_fit() {
	fit_sector=$(fit_lba "$1")
	busybox dd if="$system/$1/FPLINUX.ITB" of="$device" bs=512 seek="$fit_sector" conv=notrunc,fsync status=none ||
		fail "Cannot write the system card FIT"
	flush_device
	valid_raw_fit "$1" "0 $2" || fail "The system card FIT failed readback verification"
}

next_generation() {
	if [ "$generation_a" -gt "$generation_b" ]; then
		latest=$generation_a
	else
		latest=$generation_b
	fi
	[ "$latest" -lt 4294967295 ] || fail "The system card boot record generation is exhausted"
	printf '%s\n' "$((latest + 1))"
}

[ "$#" -ge 4 ] || fail "Invalid system card record arguments"
system=$1/system
device=$2
target=$3
action=$4
requested=${5-}
case "$action:$#" in
inspect:4 | initialize:5 | plan-update:5 | rollback:5 | plan-rollback:5 | activate:6 | confirm:6 | status:6) ;;
*) fail "Invalid system card record arguments" ;;
esac
case "$target" in
'' | [!a-z0-9]* | *[!a-z0-9-]*) fail "Invalid system card target" ;;
esac
if [ "$action" != inspect ]; then
	valid_build_id "$requested" || fail "Invalid system card build identity"
fi
real_directory "$system" || fail "The selected card has no FPLinux system directory"
[ -b "$device" ] || real_file "$device" || fail "Cannot open the whole system card device"

fit_capacity=12582912
boot_sector=
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
boot_sector=$(busybox mktemp /tmp/fplinux-boot-record.XXXXXXXX)

load_slot_records a
record_a=$slot_record generation_a=$slot_generation promotion_a=$slot_promotion_lba
load_slot_records b
record_b=$slot_record generation_b=$slot_generation promotion_b=$slot_promotion_lba

if [ "$action" = initialize ]; then
	[ "$generation_a" -eq 0 ] && [ "$generation_b" -eq 0 ] ||
		fail "The system card already has a boot record"
	[ "$(slot_build_id a)" = "$requested" ] || fail "The initial slot belongs to another build"
	fit_fields=$(pair_fit_fields "$system/a/FPLINUX.ITB") || exit 1
	if [ -e "$system/target" ] || [ -L "$system/target" ]; then
		matching_record "$system/target" "$target" || fail "The system card belongs to another target"
	else
		publish "$system/target" "$target"
	fi
	flush_card
	write_raw_fit a "$fit_fields"
	publish_boot_record "$(record_lba a primary)" 1 "$fit_fields"
	exit 0
fi

matching_record "$system/target" "$target" || fail "The system card belongs to another target"
[ "$generation_a" -eq 0 ] || [ "$generation_a" -ne "$generation_b" ] ||
	fail "The system card boot record generations are ambiguous"
select_active

case "$action" in
inspect)
	current=$(slot_build_id "$active") || exit 1
	matching_fit "$active" "$active_record" || fail "The active FIT does not match its boot record"
	if confirmed_build "$active" "$current" "$active_record"; then
		state=confirmed
	elif [ ! -e "$system/$active/ready" ] && [ ! -L "$system/$active/ready" ]; then
		state=pending
	else
		fail "The active pair differs from its confirmed boot"
	fi
	printf 'Selected slot: %s; build: %s; FIT: verified; ready: %s\n' "$active" "$current" "$state"
	;;
status)
	[ "$active" = "$6" ] || fail "The running slot is not active on this system card"
	current=$(slot_build_id "$active") || exit 1
	[ "$current" = "$requested" ] || fail "The running build is not active on this system card"
	matching_fit "$active" "$active_record" || fail "The active FIT does not match its boot record"
	if confirmed_build "$active" "$current" "$active_record"; then
		printf '%s\n' confirmed
	elif [ ! -e "$system/$active/ready" ] && [ ! -L "$system/$active/ready" ]; then
		printf '%s\n' pending
	else
		fail "The active pair differs from its confirmed boot"
	fi
	;;
plan-update)
	current=$(slot_build_id "$active") || exit 1
	if [ "$current" = "$requested" ]; then
		matching_fit "$active" "$active_record" || fail "The active FIT does not match its boot record"
		printf 'active %s\n' "$active"
	else
		confirmed_build "$active" "$current" "$active_record" ||
			fail "Confirm that the active system boots before updating again"
		printf 'inactive %s\n' "$other"
	fi
	;;
rollback | plan-rollback)
	if confirmed_build "$active" "$requested" "$active_record" 2>/dev/null &&
		valid_raw_fit "$active" "$active_record"; then
		:
	elif [ -e "$system/$active/ready" ] || [ -L "$system/$active/ready" ]; then
		fail "The active system has already been confirmed; rollback is not supported"
	elif confirmed_build "$other" "$requested" "$other_record" 2>/dev/null && valid_raw_fit "$other" "$other_record"; then
		if [ "$action" = rollback ]; then
			generation=$(next_generation) || exit 1
			flush_card
			publish_boot_record "$other_promotion_lba" "$generation" "${other_record#* }"
		fi
	else
		fail "The requested system has no intact confirmed boot"
	fi
	;;
confirm)
	[ "$active" = "$6" ] || fail "The running slot is not active on this system card"
	current=$(slot_build_id "$active") || exit 1
	[ "$current" = "$requested" ] || fail "The running build is not active on this system card"
	matching_fit "$active" "$active_record" || fail "The active FIT does not match its boot record"
	record="$current ${active_record##* }"
	ready=$system/$active/ready
	if [ -e "$ready" ] || [ -L "$ready" ]; then
		matching_record "$ready" "$record" || fail "The active pair differs from its confirmed boot"
		flush_card
	else
		publish "$ready" "$record"
	fi
	;;
activate)
	current=$(slot_build_id "$active") || exit 1
	if [ "$current" = "$requested" ]; then
		matching_fit "$active" "$active_record" || fail "The active FIT does not match its boot record"
		flush_card
	else
		confirmed_build "$active" "$current" "$active_record" ||
			fail "Confirm that the active system boots before updating again"
		generation=$(next_generation) || exit 1
		prepared=$6
		[ "$(pair_build_id "$prepared" "The prepared system")" = "$requested" ] ||
			fail "The prepared pair belongs to another build"
		fit_fields=$(pair_fit_fields "$prepared/FPLINUX.ITB") || exit 1
		# Retire both copies before the inactive ext4 pair or raw FIT can change.
		retire_boot_records "$other" "$other_promotion_lba"
		busybox rm -rf -- "$system/$other" || fail "Cannot remove the previous inactive slot"
		busybox mv -T "$prepared" "$system/$other" || fail "Cannot install the prepared system pair"
		flush_card
		write_raw_fit "$other" "$fit_fields"
		publish_boot_record "$(record_lba "$other" primary)" "$generation" "$fit_fields"
	fi
	;;
esac
