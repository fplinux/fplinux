#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

root=$1
work=$2
screens=$root/tests/host_tool/gui/screens
fixtures=$root/tests/host_tool/mre/fixtures
shared=$root/tests/host_tool/guest_runtime/fixtures
aport=$root/alpine/aports/fplinux-mre
# shellcheck source=tests/host_tool/gui/screens/ui-host-build.sh
. "$screens/ui-host-build.sh"
ui_host_prepare "$root" "$work" "$3"

mkdir -p "$work/locale/ru/LC_MESSAGES"
msgfmt --check --output-file="$work/locale/ru/LC_MESSAGES/org.fplinux.mre.mo" "$aport/ru.po"
msgfmt --check --output-file="$work/locale/ru/LC_MESSAGES/fplinux-ui.mo" "$root/alpine/aports/fplinux-ui/ru.po"

# shellcheck disable=SC2046
ui_host_build_application -I"$aport" -I"$shared" -I"$ui_host_shared" \
	"$aport/fplinux-mre.c" "$aport/mre-selector-files.c" \
	"$aport/ipc/mre-control.c" "$aport/ipc/mre-socket.c" "$aport/ipc/mre-http.c" "$aport/ipc/mre-shared.c" \
	"$aport/runtime-paths.c" "$aport/brokers/vfs-broker.c" "$aport/brokers/vfs-path.c" \
	"$aport/brokers/socket-broker.c" "$aport/brokers/socket-tls.c" \
	"$aport/brokers/network-interface.c" \
	"$aport/text-codec.c" "$aport/brokers/http-broker.c" "$fixtures/adapter.c" \
	"$fixtures/audio-boundary.c" \
	"$shared/ui-observer.c" "$shared/commit-layout.c" "$screens/native-glyph-resources.c" \
	-Wl,--wrap=open -Wl,--wrap=fsync \
	-Wl,--wrap=execl -Wl,--wrap=fplinux_language_list -Wl,--wrap=fplinux_language_load \
	-Wl,--wrap=libintl_bindtextdomain \
	-Wl,--wrap=fplinux_ui_open -Wl,--wrap=lv_timer_create \
	-Wl,--wrap=lv_timer_pause -Wl,--wrap=lv_timer_resume \
	-Wl,--wrap=lv_display_flush_ready \
	$(pkg-config --cflags --libs libcurl) -lcares -lmbedtls -lmbedx509 \
	$(pkg-config --cflags --libs mbedcrypto tinycbor) -o "$work/mre"
# The real engine address-space limit cannot contain ASan's shadow mapping.
# pkg-config emits separate compiler and linker argument words.
# shellcheck disable=SC2046
ui_host_compile -fno-sanitize=all -I"$aport" "$fixtures/engine-peer.c" \
	"$aport/ipc/mre-shared.c" "$aport/text-codec.c" \
	$(pkg-config --cflags --libs tinycbor) -o "$work/engine-peer"
# shellcheck disable=SC2046
ui_host_compile_session_peer -I"$root/include/fplinux" -I"$ui_host_inputs" -I"$screens" \
	$(pkg-config --cflags wayland-server xkbcommon json-c) \
	"$fixtures/screens.c" "$screens/ui-frame-peer.c" \
	"$ui_host_ui/fplinux-ui-session.c" "$ui_host_ui/fplinux-ui-profile.c" \
	"$ui_host_ui/fplinux-utf8.c" \
	"$ui_host_inputs/xdg-shell-protocol.c" \
	$(pkg-config --libs wayland-server xkbcommon json-c) -o "$work/mre-screens"
sh "$shared/build-menu-screens.sh" "$root" "$work" "$3"
