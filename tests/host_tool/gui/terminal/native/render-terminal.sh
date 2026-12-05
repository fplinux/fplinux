#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Capture the actual Terminal with a controlled shell over its real PTY.
set -eu

usage() {
	printf '%s\n' "usage: $0 OUTPUT-DIRECTORY [PREPARED-INPUTS-DIRECTORY]" \
		"       $0 --capture BUILD-DIRECTORY OUTPUT-DIRECTORY" \
		"       $0 --idle BUILD-DIRECTORY" >&2
	exit 2
}

[ "$#" -gt 0 ] || usage

screens_dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH='' cd -- "$screens_dir/../../../../.." && pwd)
common=$root/tests/host_tool/gui/screens
work=$(mktemp -d)
# shellcheck source=tests/host_tool/gui/screens/screen-captures.sh
. "$common/screen-captures.sh"
cleanup() {
	screen_captures_stop
	rm -rf -- "${work:?}"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

mkdir "$work/languages"
for code in en ru bn; do
	python3 "$root/alpine/aports/fplinux-language/build-language.py" \
		"$root/alpine/aports/fplinux-language/$code" "$work/languages/$code"
done

# Start one session: WIDTH HEIGHT LOCALE THEME RUN-DIRECTORY [--idle].
run_terminal() {
	run_width=$1
	run_height=$2
	run_locale=$3
	run_theme=$4
	run_directory=$5
	shift 5
	mkdir -- "$run_directory"
	"$build/terminal-screens" "$run_width" "$run_height" "$build/terminal" \
		"$common/keypad.xkb" "$run_directory.sock" "$run_directory" \
		"$root/alpine/aports/fplinux-base/issue" \
		"$root/alpine/aports/fplinux-base/hostname" \
		"$work/languages" "$run_theme" "$run_locale" "$build/locale" "$@"
}

# Capture one task: WIDTH HEIGHT LOCALE THEME [OUTPUT-SUFFIX].
capture() {
	read -r width height locale theme suffix <<EOF
$1
EOF
	frames=$work/$width"x"$height-$locale-$theme
	run_terminal "$width" "$height" "$locale" "$theme" "$frames"
	read -r frame_width frame_height <"$frames/frame-size"
	python3 "$root/tests/host_tool/gui/support/rgb565_png.py" "$frame_width" "$frame_height" \
		"$frames" "$output" --suffix="$suffix"
	for frame in "$frames"/*.rgb565; do
		state=${frame##*/}
		state=${state%.rgb565}
		cp -- "$frames/$state.json" "$output/$state$suffix.json"
	done
}

add_profile() {
	for locale in en ru; do
		for theme in dark light; do
			echo "$1 $2 $locale $theme $3" >>"$work/captures"
		done
	done
}

case $1 in
--capture)
	[ "$#" -eq 3 ] || usage
	build=$2
	output=$3
	mkdir -p -- "$output"
	;;
--idle)
	[ "$#" -eq 2 ] || usage
	build=$2
	run_terminal 240 320 en dark "$work/idle" --idle
	exit 0
	;;
*)
	[ "$#" -le 2 ] || usage
	output=$1
	mkdir -p -- "$output"
	build=$work/build
	sh "$screens_dir/build-terminal.sh" "$build" "${2-}"
	;;
esac

# Integrated surfaces exclude the manager's status and soft-key bars.
add_profile 128 128 -128x128
add_profile 128 160 -128x160
add_profile 176 220 -176x220
add_profile 240 320 ''
add_profile 320 240 -320x240
screen_captures_run capture "$work/captures" "$work/capture-logs"
