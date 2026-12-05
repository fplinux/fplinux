#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

if [ "$#" -ne 3 ]; then
	echo "usage: $0 SOURCE-ROOT BUILD-DIRECTORY PREPARED-INPUTS-DIRECTORY" >&2
	exit 2
fi

root=$1
work=$2
screens=$root/tests/host_tool/gui/screens
peer=$root/tests/host_tool/files/native
aport=$root/alpine/aports/fplinux-files
# shellcheck source=tests/host_tool/gui/screens/ui-host-build.sh
. "$screens/ui-host-build.sh"
ui_host_prepare "$root" "$work" "$3"

mkdir -p "$work/locale/ru/LC_MESSAGES"
msgfmt --check --output-file="$work/locale/ru/LC_MESSAGES/org.fplinux.files.mo" "$aport/ru.po"
msgfmt --check --output-file="$work/locale/ru/LC_MESSAGES/fplinux-ui.mo" "$root/alpine/aports/fplinux-ui/ru.po"
ui_host_build_application -pthread -I"$aport" -I"$root/include/fplinux" \
	"$aport/fplinux-files.c" "$aport/files-core.c" "$aport/files-job.c" \
	"$aport/files-preview.c" "$aport/files-preview-catalog.c" \
	"$root/lib/fplinux-shared/fplinux-desktop-entry.c" \
	"$peer/observer.c" "$screens/native-glyph-resources.c" \
	-Wl,--wrap=fplinux_ui_open -Wl,--wrap=fplinux_ui_menu_open \
	-Wl,--wrap=fplinux_language_load -Wl,--wrap=libintl_bindtextdomain \
	-Wl,--wrap=lv_display_flush_ready -Wl,--wrap=write -Wl,--wrap=open \
	-Wl,--wrap=fdopendir -o "$work/files"

ui_host_build_application -pthread \
	"$peer/picker-app.c" \
	"$peer/observer.c" "$screens/native-glyph-resources.c" \
	-Wl,--wrap=fplinux_ui_open -Wl,--wrap=fplinux_ui_menu_open \
	-Wl,--wrap=fplinux_language_load -Wl,--wrap=libintl_bindtextdomain \
	-Wl,--wrap=lv_display_flush_ready -Wl,--wrap=write -Wl,--wrap=open \
	-Wl,--wrap=fdopendir -o "$work/picker-app"

# pkg-config emits compiler and linker arguments for the pinned peer libraries.
# shellcheck disable=SC2046
ui_host_compile_session_peer -I"$root/include/fplinux" -I"$ui_host_inputs" -I"$screens" \
	$(pkg-config --cflags wayland-server xkbcommon json-c) \
	"$peer/screens.c" "$screens/ui-frame-peer.c" "$screens/screen-frame.c" \
	"$ui_host_ui/fplinux-ui-session.c" "$ui_host_ui/fplinux-ui-profile.c" \
	"$ui_host_ui/fplinux-utf8.c" \
	"$ui_host_inputs/xdg-shell-protocol.c" \
	$(pkg-config --libs wayland-server xkbcommon json-c) -o "$work/files-screens"
