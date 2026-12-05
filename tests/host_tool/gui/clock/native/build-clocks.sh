#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build the actual Clock and its native capture peer in the pinned environment.
set -eu

if [ "$#" -ne 1 ] && [ "$#" -ne 2 ]; then
	echo "usage: $0 BUILD-DIRECTORY [PREPARED-INPUTS-DIRECTORY]" >&2
	exit 2
fi

screens_dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH='' cd -- "$screens_dir/../../../../.." && pwd)
common=$root/tests/host_tool/gui/screens
clocks=$root/alpine/aports/fplinux-clocks
session=$root/alpine/aports/fplinux-session
ui=$root/lib/fplinux
work=$1
# shellcheck source=tests/host_tool/gui/screens/ui-host-build.sh
. "$common/ui-host-build.sh"
ui_host_prepare "$root" "$work" "${2-}"

mkdir -p "$work/locale/ru/LC_MESSAGES"
msgfmt --check --output-file="$work/locale/ru/LC_MESSAGES/org.fplinux.clock.mo" "$clocks/ru.po"
msgfmt --check --output-file="$work/locale/ru/LC_MESSAGES/fplinux-ui.mo" "$root/alpine/aports/fplinux-ui/ru.po"

ui_host_build_application -I"$common" -I"$clocks" \
	"$clocks/fplinux-clocks.c" "$clocks/clock-client.c" \
	"$ui_host_shared/clock-face.c" \
	"$clocks/clock-presentation.c" \
	"$screens_dir/clocks-observer.c" \
	"$common/list-values-observer.c" \
	"$common/native-glyph-resources.c" \
	-Wl,--wrap=open \
	-Wl,--wrap=fplinux_ui_open \
	-Wl,--wrap=libintl_bindtextdomain \
	-Wl,--wrap=fplinux_language_load \
	-Wl,--wrap=lv_timer_create \
	-Wl,--wrap=lv_timer_set_period \
	-Wl,--wrap=lv_timer_delete \
	-Wl,--wrap=lv_display_flush_ready \
	-Wl,--wrap=fplinux_ui_form_new \
	-Wl,--wrap=fplinux_ui_form_delete_all \
	-Wl,--wrap=fplinux_ui_form_append_date \
	-Wl,--wrap=fplinux_ui_form_append_duration -o "$work/clocks"

# shellcheck disable=SC2046
ui_host_compile -I"$common" -I"$root/include/fplinux" -I"$clocks" -I"$session" -I"$ui_host_inputs" \
	$(pkg-config --cflags wayland-server xkbcommon json-c) \
	"$screens_dir/clocks-screens.c" \
	"$ui_host_shared/fplinux-clock-model.c" \
	"$session/session-clock.c" "$ui/fplinux-ui-prefs.c" \
	"$ui/fplinux-utf8.c" \
	"$common/ui-frame-peer.c" "$common/screen-frame.c" \
	"$ui/fplinux-ui-session.c" "$ui/fplinux-ui-profile.c" \
	"$ui/fplinux-ui-session-documents.c" "$ui/fplinux-ui-session-scene.c" \
	"$ui/fplinux-ui-session-settings-wire.c" "$ui/fplinux-ui-session-tasks-wire.c" \
	"$ui/fplinux-ui-session-wifi.c" "$ui_host_shared/fplinux-clock-cbor.c" \
	"$ui_host_inputs/xdg-shell-protocol.c" \
	$(pkg-config --libs wayland-server xkbcommon json-c) \
	-Wl,--wrap=fsync -lm -ltinycbor -o "$work/clocks-screens"
