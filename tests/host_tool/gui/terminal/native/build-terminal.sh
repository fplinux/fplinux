#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build the application and its native PTY and Wayland test peers.
set -eu

if [ "$#" -lt 1 ] || [ "$#" -gt 2 ]; then
	echo "usage: $0 BUILD-DIRECTORY [PREPARED-INPUTS-DIRECTORY]" >&2
	exit 2
fi

screens_dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH='' cd -- "$screens_dir/../../../../.." && pwd)
common=$root/tests/host_tool/gui/screens
terminal=$root/alpine/aports/fplinux-terminal
ui=$root/lib/fplinux
mkdir -p -- "$1"
build=$(CDPATH='' cd -- "$1" && pwd)
# shellcheck source=tests/host_tool/gui/screens/ui-host-build.sh
. "$common/ui-host-build.sh"

ui_host_prepare "$root" "$build" "${2-}"
mkdir -p -- "$build/locale/ru/LC_MESSAGES"
msgfmt --check --output-file "$build/locale/ru/LC_MESSAGES/org.fplinux.terminal.mo" \
	"$terminal/ru.po"
msgfmt --check --output-file "$build/locale/ru/LC_MESSAGES/fplinux-ui.mo" \
	"$root/alpine/aports/fplinux-ui/ru.po"
ui_host_compile "$screens_dir/terminal-shell-peer.c" -o "$build/terminal-shell-peer"
ui_host_compile "$terminal/terminal-pty-supervisor.c" "$terminal/terminal-pty-wire.c" \
	-ltinycbor -o "$build/terminal-pty-supervisor"
# pkg-config emits compiler/linker arguments for the pinned libraries.
# shellcheck disable=SC2046
ui_host_build_application -I"$common" -I"$terminal" \
	-DFPLINUX_TERMINAL_PTY_HELPER_PATH="\"$build/terminal-pty-supervisor\"" \
	-DFPLINUX_SCREEN_SHELL_PATH="\"$build/terminal-shell-peer\"" \
	-DTERMINAL_FONT_DIRECTORY='"/opt/quality/fonts"' \
	$(pkg-config --cflags libtsm) \
	"$terminal/fplinux-terminal.c" "$terminal/terminal-engine.c" \
	"$terminal/terminal-help.c" "$terminal/terminal-input.c" \
	"$terminal/terminal-pty.c" "$terminal/terminal-pty-wire.c" "$terminal/terminal-render.c" \
	"$terminal/terminal-session.c" "$screens_dir/terminal-pty-peer.c" \
	"$screens_dir/terminal-observer.c" \
	"$ui_host_shared/fplinux-font.c" \
	$(pkg-config --libs libtsm) -ltinycbor -Wl,--wrap=fplinux_terminal_pty_open \
	-Wl,--wrap=fplinux_language_list -Wl,--wrap=fplinux_language_load \
	-Wl,--wrap=fplinux_ui_canvas_new -Wl,--wrap=fplinux_ui_close \
	-Wl,--wrap=libintl_bindtextdomain \
	-Wl,--wrap=fplinux_ui_list_new \
	-Wl,--wrap=fplinux_ui_watch_fd -Wl,--wrap=fplinux_ui_unwatch_fd -Wl,--wrap=fplinux_terminal_pty_close \
	-Wl,--wrap=fplinux_terminal_render \
	-Wl,--wrap=fplinux_terminal_tick -Wl,--wrap=poll \
	-Wl,--wrap=wl_display_flush \
	-o "$build/terminal"
# shellcheck disable=SC2046
ui_host_compile_session_peer -I"$common" -I"$root/include" -I"$root/include/fplinux" -I"$ui_host_inputs" \
	$(pkg-config --cflags wayland-server xkbcommon json-c) \
	"$screens_dir/terminal-screens.c" "$common/ui-frame-peer.c" \
	"$common/screen-frame.c" "$ui/fplinux-ui-session.c" \
	"$ui/fplinux-utf8.c" \
	"$ui/fplinux-ui-profile.c" "$ui_host_inputs/xdg-shell-protocol.c" \
	$(pkg-config --libs wayland-server xkbcommon json-c) \
	-o "$build/terminal-screens"
