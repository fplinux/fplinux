#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

root=$1
work=$2
screens=$root/tests/host_tool/gui/screens
peer=$root/tests/host_tool/gui/radio/native
aport=$root/alpine/aports/fplinux-fm
# shellcheck source=tests/host_tool/gui/screens/ui-host-build.sh
. "$screens/ui-host-build.sh"
ui_host_prepare "$root" "$work" "$3"

mkdir -p "$work/locale/ru/LC_MESSAGES"
msgfmt --check --output-file="$work/locale/ru/LC_MESSAGES/org.fplinux.radio.mo" \
	"$aport/ru.po"
msgfmt --check --output-file="$work/locale/ru/LC_MESSAGES/fplinux-ui.mo" \
	"$root/alpine/aports/fplinux-ui/ru.po"

ui_host_build_application \
	-I"$peer" \
	"$aport/fplinux-fm-radio.c" "$aport/fm-stations.c" \
	"$ui_host_shared/fplinux-audio-radio.c" "$peer/radio-socket-path.c" \
	"$peer/radio-observer.c" \
	-Wl,--wrap=connect -Wl,--wrap=libintl_bindtextdomain \
	-Wl,--wrap=fplinux_ui_prefs_save -Wl,--wrap=fplinux_language_load \
	-Wl,--wrap=fplinux_ui_run -Wl,--wrap=poll -o "$work/fplinux-fm-radio"

# pkg-config emits compiler and linker arguments for the pinned libraries.
# shellcheck disable=SC2046
ui_host_compile_lvgl_session_peer -I"$root/include/fplinux" -I"$ui_host_inputs" \
	-I"$screens" -I"$peer" \
	$(pkg-config --cflags wayland-server xkbcommon json-c) \
	"$peer/radio-state-peer.c" "$screens/ui-frame-peer.c" \
	"$screens/screen-frame.c" \
	"$ui_host_ui/fplinux-ui-session.c" "$ui_host_ui/fplinux-ui-profile.c" \
	"$ui_host_ui/fplinux-utf8.c" \
	"$ui_host_inputs/xdg-shell-protocol.c" \
	$(pkg-config --libs wayland-server xkbcommon json-c) -ltinycbor \
	-o "$work/radio-state-peer"

# shellcheck disable=SC2046
ui_host_compile_lvgl_session_peer -I"$root/include/fplinux" -I"$ui_host_inputs" \
	-I"$screens" -I"$peer" \
	$(pkg-config --cflags wayland-server xkbcommon json-c) \
	"$peer/radio-screens.c" "$screens/ui-frame-peer.c" \
	"$screens/screen-frame.c" \
	"$ui_host_ui/fplinux-ui-session.c" "$ui_host_ui/fplinux-ui-profile.c" \
	"$ui_host_ui/fplinux-utf8.c" \
	"$ui_host_inputs/xdg-shell-protocol.c" \
	$(pkg-config --libs wayland-server xkbcommon json-c) -lm -ltinycbor \
	-o "$work/radio-screens"
