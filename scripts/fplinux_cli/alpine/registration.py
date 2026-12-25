# SPDX-License-Identifier: GPL-2.0-only
"""Current package producers, build dependencies and shared project sources."""

from dataclasses import dataclass

from .lock import _package_id

UTF8_SOURCES = (
    "lib/fplinux/fplinux-utf8.c",
    "include/fplinux/fplinux-utf8.h",
)
LANGUAGE_SOURCES = (
    "lib/fplinux/fplinux-language.c",
    "lib/fplinux/fplinux-language.cddl",
    "include/fplinux/fplinux-language.h",
)
SETTINGS_VALUES_SOURCES = (
    "lib/fplinux-shared/fplinux-settings-values.c",
    "include/fplinux/fplinux-settings-values.h",
)
SYSTEM_INFO_SOURCES = (
    "lib/fplinux-shared/fplinux-system-info.c",
    "include/fplinux/fplinux-system-info.h",
)
MULTITAP_SOURCES = (
    "lib/fplinux/fplinux-multitap.c",
    "include/fplinux/fplinux-multitap.h",
    *LANGUAGE_SOURCES,
)
TEXT_INPUT_SOURCES = (
    "lib/fplinux/fplinux-text-input.c",
    "include/fplinux/fplinux-text-input.h",
    *MULTITAP_SOURCES,
)
UI_PROFILE_SOURCES = (
    "lib/fplinux/fplinux-ui-profile.c",
    "include/fplinux/fplinux-ui-profile.h",
)
UI_SOFTKEY_LAYOUT_SOURCES = (
    "lib/fplinux/fplinux-ui-softkey-layout.c",
    "include/fplinux/fplinux-ui-softkey-layout.h",
)
DESKTOP_ENTRY_SOURCES = (
    "lib/fplinux-shared/fplinux-desktop-entry.c",
    "include/fplinux/fplinux-desktop-entry.h",
    "include/fplinux/fplinux-ui-session.h",
    "include/fplinux/fplinux-system-levels.h",
    "include/fplinux/fplinux-ui-vibration.h",
    "include/fplinux/fplinux-ui-lights.h",
    "include/fplinux/fplinux-ui-document.h",
    "include/fplinux/fplinux-volumes.h",
)
DRM_SESSION_SOURCES = (
    "lib/fplinux-shared/fplinux-drm-session.c",
    "include/fplinux/fplinux-drm-session.h",
)
GPU_SOURCES = (
    "lib/fplinux-shared/fplinux-gpu.c",
    "include/fplinux/fplinux-gpu.h",
)
GPU_OUTPUT_SOURCES = (
    *GPU_SOURCES,
    "lib/fplinux-shared/fplinux-gpu-output.c",
    "include/fplinux/fplinux-gpu-output.h",
)
CLI_SOURCES = (
    "lib/fplinux-shared/fplinux-cli.c",
    "include/fplinux/fplinux-cli.h",
)
AUDIO_PROTOCOL_SOURCES = (
    "include/fplinux/fplinux-audio-protocol.h",
    "include/fplinux/fplinux-audio-route.h",
    "lib/fplinux-shared/fplinux-audio-cbor.h",
)
AUDIO_CLIENT_SOURCES = (
    "lib/fplinux/fplinux-audio-client.c",
    "include/fplinux/fplinux-audio-client-internal.h",
    "lib/fplinux-shared/fplinux-audio-stream-wire.c",
    "lib/fplinux-shared/fplinux-audio-stream-wire.cddl",
    *AUDIO_PROTOCOL_SOURCES,
)
AUDIO_CONTROL_SOURCES = (
    "lib/fplinux-shared/fplinux-audio-control.c",
    "lib/fplinux-shared/fplinux-audio-control.cddl",
    "include/fplinux/fplinux-audio-control.h",
)
AUDIO_STATUS_SOURCES = (
    "lib/fplinux-shared/fplinux-audio-status.c",
    "lib/fplinux-shared/fplinux-audio-status.cddl",
    "include/fplinux/fplinux-audio-status.h",
)
AUDIO_RADIO_SOURCES = (
    "lib/fplinux-shared/fplinux-audio-radio.c",
    "lib/fplinux-shared/fplinux-audio-radio.cddl",
    "include/fplinux/fplinux-audio-radio.h",
)
FONT_SOURCES = (
    "lib/fplinux-shared/fplinux-font.c",
    "include/fplinux/fplinux-font.h",
)
ACTIVITY_SOURCES = (
    "lib/fplinux-shared/fplinux-activity.c",
    "include/fplinux/fplinux-activity.h",
    "scripts/fplinux_activity.py",
)
STATUS_SCREEN_SOURCES = (
    *ACTIVITY_SOURCES,
    "lib/fplinux-shared/fplinux-status-screen.c",
    "include/fplinux/fplinux-status-screen.h",
    "include/fplinux/fplinux-status-font.h",
    "lib/fplinux/fplinux-ui-profile.json",
    "scripts/fplinux_ui_fonts.py",
    "scripts/fplinux_ui_profile.py",
    "scripts/fplinux_status_assets.py",
)
BRIGHTNESS_CLIENT_SOURCES = (
    "lib/fplinux-shared/fplinux-brightness-client.c",
    "include/fplinux/fplinux-brightness-client.h",
    "lib/fplinux-shared/fplinux-brightness-wire.c",
    "include/fplinux/fplinux-brightness-wire.h",
)
BLUEZ_ADAPTER_SOURCES = (
    "lib/fplinux-shared/fplinux-bluez-adapter.c",
    "include/fplinux/fplinux-bluez-adapter.h",
)
BLUEZ_FAKE_SOURCES = (
    "tests/host_tool/gui/support/bluez-fake.c",
    "tests/host_tool/gui/support/bluez-fake.h",
)
BLUETOOTH_START_SOURCES = (
    "lib/fplinux-shared/fplinux-bluetooth-start.c",
    "include/fplinux/fplinux-bluetooth-start.h",
)
BLUETOOTH_OPP_SOURCES = (
    "lib/fplinux-shared/fplinux-bluetooth-common.c",
    "include/fplinux/fplinux-bluetooth-common.h",
    "lib/fplinux-shared/fplinux-bluetooth-opp.c",
    "include/fplinux/fplinux-bluetooth-opp.h",
)
KEYPAD_CODE_SOURCES = ("include/fplinux/fplinux-keypad.h",)
KEYPAD_LIGHT_SOURCES = (
    "lib/fplinux-shared/fplinux-keypad-light.c",
    "include/fplinux/fplinux-keypad-light.h",
)
CLOCK_SOURCES = (
    "include/fplinux/fplinux-storage.h",
    "lib/fplinux-shared/fplinux-clock-model.c",
    "include/fplinux/fplinux-clock-model.h",
    "include/fplinux/fplinux-clock-wire.h",
)
CLOCK_FACE_SOURCES = (
    "lib/fplinux-shared/clock-face.c",
    "include/fplinux/clock-face.h",
)
SESSION_CBOR_SOURCES = (
    "lib/fplinux-shared/fplinux-clock-cbor.c",
    "include/fplinux/fplinux-clock-cbor.h",
    "lib/fplinux-shared/fplinux-clock-cbor.cddl",
    "lib/fplinux/fplinux-ui-session.cddl",
    "lib/fplinux/fplinux-ui-session-documents.c",
    "include/fplinux/fplinux-ui-session-documents.h",
    "lib/fplinux/fplinux-ui-session-documents.cddl",
    "lib/fplinux/fplinux-ui-session-scene.c",
    "include/fplinux/fplinux-ui-session-scene.h",
    "lib/fplinux/fplinux-ui-session-scene.cddl",
    "lib/fplinux/fplinux-ui-session-settings-wire.c",
    "include/fplinux/fplinux-ui-session-settings-wire.h",
    "lib/fplinux/fplinux-ui-session-settings-wire.cddl",
    "lib/fplinux/fplinux-ui-session-tasks-wire.c",
    "include/fplinux/fplinux-ui-session-tasks-wire.h",
    "lib/fplinux/fplinux-ui-session-tasks-wire.cddl",
    "lib/fplinux/fplinux-ui-session-wifi.c",
    "include/fplinux/fplinux-ui-session-wifi.h",
    "lib/fplinux/fplinux-ui-session-wifi.cddl",
)
WIFI_SSH_SOURCES = (
    "lib/fplinux-shared/fplinux-wifi-ssh-wire.c",
    "include/fplinux/fplinux-wifi-ssh-wire.h",
    "lib/fplinux-shared/fplinux-wifi-ssh.cddl",
)
SHARED_APORT_SOURCES = {
    "fplinux-audiod": (
        *CLI_SOURCES,
        *AUDIO_CONTROL_SOURCES,
        *AUDIO_STATUS_SOURCES,
        *AUDIO_RADIO_SOURCES,
        *AUDIO_PROTOCOL_SOURCES,
        "lib/fplinux-shared/fplinux-audio-stream-wire.c",
        "lib/fplinux-shared/fplinux-audio-stream-wire.cddl",
    ),
    "fplinux-base": (
        *CLI_SOURCES,
        *BRIGHTNESS_CLIENT_SOURCES,
    ),
    "fplinux-bluetooth": (
        *CLI_SOURCES,
        *BLUEZ_ADAPTER_SOURCES,
        *BLUETOOTH_OPP_SOURCES,
        *BLUETOOTH_START_SOURCES,
        "include/fplinux/fplinux-bluetooth-receive.h",
        "lib/fplinux-shared/fplinux-bluetooth-receive-wire.c",
        "lib/fplinux-shared/fplinux-bluetooth-receive-wire.cddl",
    ),
    "fplinux-brand": (
        "alpine/aports/fplinux-icons/svgraster.py",
        "lib/fplinux/fplinux-ui-profile.json",
        "LICENSES/GPL-2.0-only.txt",
    ),
    "fplinux-calculator": CLI_SOURCES,
    "fplinux-charge": CLI_SOURCES,
    "fplinux-clocks": (*CLI_SOURCES, *UTF8_SOURCES, *CLOCK_SOURCES, *CLOCK_FACE_SOURCES),
    "fplinux-cpuclock": CLI_SOURCES,
    "fplinux-debug-tools": (*DRM_SESSION_SOURCES, *CLI_SOURCES, *GPU_OUTPUT_SOURCES),
    "fplinux-dropbear": WIFI_SSH_SOURCES,
    "fplinux-example-apidemo": CLI_SOURCES,
    "fplinux-files": (*CLI_SOURCES, *DESKTOP_ENTRY_SOURCES, "include/fplinux/fplinux-storage.h"),
    "fplinux-fm": (
        *CLI_SOURCES,
        *AUDIO_RADIO_SOURCES,
        *AUDIO_PROTOCOL_SOURCES,
    ),
    "fplinux-gpu-probe": (*CLI_SOURCES, *GPU_SOURCES),
    "fplinux-icons": (
        "lib/fplinux/fplinux-ui-profile.json",
        "LICENSES/GPL-2.0-only.txt",
    ),
    "fplinux-jpeg": CLI_SOURCES,
    "fplinux-language-bn": (
        "alpine/aports/fplinux-language/bn",
        "alpine/aports/fplinux-language/build-language.py",
        "lib/fplinux/fplinux-language.cddl",
    ),
    "fplinux-language-en": (
        "alpine/aports/fplinux-language/en",
        "alpine/aports/fplinux-language/build-language.py",
        "lib/fplinux/fplinux-language.cddl",
    ),
    "fplinux-language-ru": (
        "alpine/aports/fplinux-language/ru",
        "alpine/aports/fplinux-language/build-language.py",
        "lib/fplinux/fplinux-language.cddl",
    ),
    "fplinux-launcher": (
        *UTF8_SOURCES,
        *CLOCK_SOURCES,
        *CLOCK_FACE_SOURCES,
        *CLI_SOURCES,
        *DESKTOP_ENTRY_SOURCES,
        *UI_PROFILE_SOURCES,
        "include/fplinux/fplinux-settings-values.h",
    ),
    "fplinux-libweston": (
        "include/fplinux/fplinux-pixman-buffer.h",
        "include/fplinux/fplinux-weston-presentation.h",
        "LICENSE",
    ),
    "fplinux-libweston-gl": (
        "alpine/aports/fplinux-libweston/minimal-cairo.patch",
        "alpine/aports/fplinux-libweston/internal-pixels.patch",
        "alpine/aports/fplinux-libweston/presentation-completion.patch",
        "alpine/aports/fplinux-libweston/yuv-plane-color.patch",
        "alpine/aports/fplinux-libweston/drm-gbm-renderer.patch",
        "alpine/aports/fplinux-libweston/renderer-gl-install.patch",
        "alpine/aports/fplinux-libweston/pixel-format-gl-metadata.patch",
        "include/fplinux/fplinux-pixman-buffer.h",
        "include/fplinux/fplinux-weston-presentation.h",
        "LICENSE",
    ),
    "fplinux-lvgl": ("LICENSE",),
    "fplinux-media": (
        *UTF8_SOURCES,
        "lib/fplinux-media/fplinux-media.c",
        "lib/fplinux-media/fplinux-media-amr-nb.c",
        "lib/fplinux-media/fplinux-media-amr-nb.h",
        "include/fplinux/fplinux-media.h",
    ),
    "fplinux-microsd-root": ("scripts/fplinux_cli/runtime/card-slots.sh",),
    "fplinux-midi": (
        "lib/fplinux-midi/fplinux-midi.c",
        "lib/fplinux-midi/fplinux-midi-smf.c",
        "lib/fplinux-midi/fplinux-midi-tone.c",
        "lib/fplinux-midi/fplinux-midi-synth.c",
        "lib/fplinux-midi/fplinux-midi-internal.h",
        "include/fplinux/fplinux-midi.h",
        "lib/fplinux-midi/fplinux-midi.pc",
        "lib/fplinux-midi/fplinux-midi.map",
    ),
    "fplinux-music": CLI_SOURCES,
    "fplinux-runtime-media": (
        "lib/fplinux-runtime-media/fplinux-runtime-media.c",
        "lib/fplinux-runtime-media/fplinux-runtime-media.pc",
        "lib/fplinux-runtime-media/fplinux-runtime-media.map",
        "include/fplinux/fplinux-runtime-media.h",
    ),
    "fplinux-mre": (
        "lib/fplinux-shared/build-tinycbor-static.sh",
        *CLI_SOURCES,
        *UTF8_SOURCES,
        *FONT_SOURCES,
        *KEYPAD_CODE_SOURCES,
        *TEXT_INPUT_SOURCES,
        "lib/fplinux-shared/fplinux-tls-fd.h",
        "LICENSE",
        "LICENSES/0BSD.txt",
    ),
    "fplinux-mesa-gbm": (
        "alpine/aports/fplinux-mesa/neon-clang.patch",
        "alpine/aports/fplinux-mesa/NOTICE",
    ),
    "fplinux-notes": CLI_SOURCES,
    "fplinux-contacts": CLI_SOURCES,
    "fplinux-phoneme": (
        *CLI_SOURCES,
        *UTF8_SOURCES,
        *BLUEZ_ADAPTER_SOURCES,
        *BLUEZ_FAKE_SOURCES,
        "lib/fplinux-shared/fplinux-tls-fd.h",
    ),
    "fplinux-present": (
        *DRM_SESSION_SOURCES,
        *CLI_SOURCES,
    ),
    "fplinux-rotate": (*DRM_SESSION_SOURCES, *CLI_SOURCES),
    "fplinux-text-shaping": UTF8_SOURCES,
    "fplinux-session": (
        *SESSION_CBOR_SOURCES,
        *WIFI_SSH_SOURCES,
        *BLUEZ_ADAPTER_SOURCES,
        *BLUETOOTH_START_SOURCES,
        *UTF8_SOURCES,
        *CLOCK_SOURCES,
        *AUDIO_CLIENT_SOURCES,
        *AUDIO_CONTROL_SOURCES,
        *AUDIO_STATUS_SOURCES,
        "include/fplinux/fplinux-bluetooth-receive.h",
        "lib/fplinux-shared/fplinux-bluetooth-receive-wire.c",
        "lib/fplinux-shared/fplinux-bluetooth-receive-wire.cddl",
        *DRM_SESSION_SOURCES,
        *STATUS_SCREEN_SOURCES,
        *CLI_SOURCES,
        *SETTINGS_VALUES_SOURCES,
        *BRIGHTNESS_CLIENT_SOURCES,
        *KEYPAD_LIGHT_SOURCES,
        *KEYPAD_CODE_SOURCES,
        *DESKTOP_ENTRY_SOURCES,
        *UI_PROFILE_SOURCES,
        *LANGUAGE_SOURCES,
        "alpine/aports/fplinux-icons/generate-icons.py",
        "alpine/aports/fplinux-icons/svgraster.py",
        "alpine/aports/fplinux-icons/icons.json",
        "lib/fplinux/fplinux-ui-session.c",
        "include/fplinux/fplinux-ui-session-internal.h",
        "lib/fplinux/fplinux-ui-prefs.c",
        "lib/fplinux/fplinux-ui-prefs.cddl",
        "include/fplinux/fplinux-ui-prefs.h",
        "include/fplinux/fplinux-ui-prefs-internal.h",
        "include/fplinux/fplinux-pixman-buffer.h",
        "include/fplinux/fplinux-weston-presentation.h",
    ),
    "fplinux-settings": (
        *UTF8_SOURCES,
        *MULTITAP_SOURCES,
        *CLI_SOURCES,
        *BLUEZ_ADAPTER_SOURCES,
        *BLUETOOTH_OPP_SOURCES,
        *SETTINGS_VALUES_SOURCES,
        *SYSTEM_INFO_SOURCES,
        *UI_PROFILE_SOURCES,
    ),
    "fplinux-showcase": (
        *GPU_SOURCES,
        "lib/fplinux-shared/fplinux-gpu-frame.c",
        "include/fplinux/fplinux-gpu-frame.h",
        *CLI_SOURCES,
        *SYSTEM_INFO_SOURCES,
    ),
    "fplinux-snake": CLI_SOURCES,
    "fplinux-soundfont": ("LICENSES/GPL-2.0-only.txt",),
    "fplinux-terminal": (
        "lib/fplinux-shared/build-tinycbor-static.sh",
        *UTF8_SOURCES,
        *CLI_SOURCES,
        *FONT_SOURCES,
        *KEYPAD_CODE_SOURCES,
        *TEXT_INPUT_SOURCES,
        *UI_PROFILE_SOURCES,
        "include/fplinux/fplinux-ui-session.h",
        "include/fplinux/fplinux-audio-route.h",
        "include/fplinux/fplinux-system-levels.h",
        "include/fplinux/fplinux-ui-vibration.h",
        "include/fplinux/fplinux-ui-lights.h",
        "include/fplinux/fplinux-ui-document.h",
        "include/fplinux/fplinux-volumes.h",
        "include/fplinux/fplinux-storage.h",
    ),
    "fplinux-ui": (
        *SESSION_CBOR_SOURCES,
        "lib/fplinux-shared/fplinux-clock-model.c",
        "include/fplinux/fplinux-clock-model.h",
        "include/fplinux/fplinux-clock-wire.h",
        *UTF8_SOURCES,
        "include/fplinux/fplinux-activity.h",
        "scripts/fplinux_activity.py",
        "include/fplinux/fplinux-storage.h",
        *AUDIO_CLIENT_SOURCES,
        *TEXT_INPUT_SOURCES,
        *UI_PROFILE_SOURCES,
        *UI_SOFTKEY_LAYOUT_SOURCES,
        "lib/fplinux/fplinux-ui.c",
        "lib/fplinux/fplinux-ui-marquee.c",
        "lib/fplinux/fplinux-ui-marquee.h",
        "lib/fplinux/fplinux-ui-ambient.c",
        "lib/fplinux/fplinux-ui-style.c",
        "include/fplinux/fplinux-ui.h",
        "include/fplinux/fplinux-ui-ambient.h",
        "include/fplinux/fplinux-gettext.h",
        "include/fplinux/fplinux-ui-document.h",
        "include/fplinux/fplinux-ui-storage.h",
        "include/fplinux/fplinux-volumes.h",
        "include/fplinux/fplinux-ui-audio.h",
        "include/fplinux/fplinux-ui-system.h",
        "include/fplinux/fplinux-system-levels.h",
        "include/fplinux/fplinux-ui-vibration.h",
        "include/fplinux/fplinux-ui-lights.h",
        "lib/fplinux/fplinux-ui-frame.c",
        "include/fplinux/fplinux-ui-frame.h",
        "include/fplinux/fplinux-ui-frame-private.h",
        "lib/fplinux/fplinux-rgb565.c",
        "include/fplinux/fplinux-rgb565.h",
        "lib/fplinux/fplinux-files-browse.c",
        "include/fplinux/fplinux-files-browse.h",
        "lib/fplinux/fplinux-ui-file-picker.c",
        "include/fplinux/fplinux-ui-file-picker.h",
        "lib/fplinux/fplinux-ui-recent.c",
        "lib/fplinux/fplinux-ui-recent.cddl",
        "include/fplinux/fplinux-ui-recent.h",
        "lib/fplinux/fplinux-ui-view-settings.c",
        "lib/fplinux/fplinux-ui-view-settings.cddl",
        "include/fplinux/fplinux-ui-view-settings.h",
        "lib/fplinux/fplinux-ui-program-settings.c",
        "include/fplinux/fplinux-ui-program-settings.h",
        "lib/fplinux/fplinux-ui-session.c",
        "include/fplinux/fplinux-ui-session.h",
        "include/fplinux/fplinux-ui-session-internal.h",
        "lib/fplinux/fplinux-ui-text.c",
        "include/fplinux/fplinux-ui-text.h",
        "lib/fplinux/fplinux-ui-text-model.c",
        "include/fplinux/fplinux-ui-text-model.h",
        "lib/fplinux/fplinux-ui-symbol-picker.c",
        "include/fplinux/fplinux-ui-symbol-picker.h",
        "lib/fplinux/fplinux-ui-listview.c",
        "include/fplinux/fplinux-ui-listview.h",
        "lib/fplinux/fplinux-ui-menu.c",
        "include/fplinux/fplinux-ui-menu.h",
        "lib/fplinux/fplinux-ui-prefs.c",
        "lib/fplinux/fplinux-ui-prefs.cddl",
        "include/fplinux/fplinux-ui-prefs.h",
        "include/fplinux/fplinux-ui-prefs-internal.h",
        "lib/fplinux/fplinux-ui-image.c",
        "lib/fplinux/screen/fplinux-ui-screen.c",
        "lib/fplinux/screen/fplinux-ui-form.c",
        "lib/fplinux/screen/fplinux-ui-screen-private.h",
        "include/fplinux/fplinux-ui-screen.h",
        "lib/fplinux/fplinux-ui-screen-model.c",
        "include/fplinux/fplinux-ui-screen-model.h",
        "lib/fplinux/fplinux-ui-locale.c",
        "include/fplinux/fplinux-ui-locale.h",
        "include/fplinux/fplinux-ui-fonts.h",
        "include/fplinux/fplinux-ui-internal.h",
        "lib/fplinux/fplinux-ui-profile.json",
        "scripts/fplinux_ui_profile.py",
        "scripts/fplinux_ui_fonts.py",
        "LICENSES/LGPL-2.1-or-later.txt",
        "LICENSES/GPL-2.0-only.txt",
    ),
}
COMMON_PACKAGES = (
    "fplinux-audio",
    "fplinux-audiod",
    "fplinux-base",
    "fplinux-brand",
    "fplinux-busybox",
    "fplinux-icons",
    "fplinux-language-bn",
    "fplinux-language-en",
    "fplinux-language-ru",
    "fplinux-launcher",
    "fplinux-libcontacts",
    "fplinux-ncurses",
    "fplinux-contacts",
    "fplinux-openrc",
    "fplinux-readline",
    "fplinux-session",
    "fplinux-settings",
    "fplinux-text-shaping",
    "fplinux-ui",
    "fplinux-libdrm",
    "fplinux-libudev",
    "fplinux-libweston",
    "fplinux-wayland",
)


@dataclass(frozen=True)
class AvailableAport:
    """A producer required in the repository, but not directly in the build sysroot."""

    package: str


LOCAL_BUILD_DEPENDENCIES: dict[str, tuple[str | AvailableAport, ...]] = {
    "fplinux-apk-tools": ("fplinux-mbedtls-static-dev",),
    "fplinux-uclient": ("fplinux-mbedtls-static-dev",),
    "fplinux-audio": ("fplinux-alsa-lib-dev",),
    "fplinux-audiod": ("fplinux-alsa-lib-dev",),
    "fplinux-bluealsa": (
        "fplinux-alsa-lib-dev",
        "fplinux-bluez-dev",
        "fplinux-glib-static-dev",
        "fplinux-sbc-dev",
    ),
    "fplinux-bash": ("fplinux-ncurses-dev", "fplinux-readline-dev"),
    "fplinux-bluez": ("fplinux-bluez-glib-dev", "fplinux-readline-dev"),
    "fplinux-calculator": ("fplinux-ui-dev",),
    "fplinux-clocks": ("fplinux-ui-dev",),
    "fplinux-debug-tools": ("fplinux-libdrm-dev", "fplinux-mesa-headers"),
    "fplinux-example-apidemo": ("fplinux-ui-dev",),
    "fplinux-files": ("fplinux-ui-dev",),
    "fplinux-fm": ("fplinux-ui-dev",),
    "fplinux-gpu-probe": ("fplinux-mesa-dev", "fplinux-libdrm-dev"),
    "fplinux-launcher": ("fplinux-ui-dev",),
    "fplinux-lvgl": ("fplinux-text-shaping-dev",),
    "fplinux-mesa": ("fplinux-expat-dev", "fplinux-libdrm-dev", "fplinux-mesa-gbm-dev"),
    "fplinux-mesa-gbm": ("fplinux-libdrm-dev",),
    "fplinux-media": ("fplinux-amr-nb-dev", "fplinux-mpg123-dev"),
    "fplinux-mre": (
        "fplinux-ui-dev",
        AvailableAport("fplinux-font-terminus"),
        "fplinux-mbedtls-static-dev",
        "fplinux-mre-curl-dev",
        "fplinux-runtime-media-dev",
    ),
    "fplinux-mre-curl-dev": ("fplinux-mbedtls-static-dev",),
    "fplinux-music": ("fplinux-ui-dev", "fplinux-media-dev", "fplinux-midi-dev"),
    "fplinux-libweston": (
        "fplinux-wayland-dev",
        "fplinux-libdrm-dev",
        "fplinux-libxkbcommon-dev",
        "fplinux-mesa-gbm-dev",
        "fplinux-mesa-headers",
    ),
    "fplinux-libweston-gl": (
        "fplinux-libweston-dev",
        "fplinux-wayland-dev",
        "fplinux-libdrm-dev",
        "fplinux-libxkbcommon-dev",
        "fplinux-mesa-dev",
        "fplinux-mesa-gbm-dev",
    ),
    "fplinux-notes": ("fplinux-ui-dev",),
    "fplinux-contacts": ("fplinux-ui-dev", "fplinux-libcontacts-dev"),
    "fplinux-phoneme": (
        "fplinux-ui-dev",
        "fplinux-mbedtls-static-dev",
        "fplinux-runtime-media-dev",
        "fplinux-text-shaping-dev",
        "fplinux-bluez-dev",
    ),
    "fplinux-readline": ("fplinux-ncurses-dev",),
    "fplinux-present": ("fplinux-libdrm-dev",),
    "fplinux-qin1splus-config": (
        AvailableAport("fplinux-audio"),
        AvailableAport("fplinux-mesa"),
    ),
    "fplinux-rotate": ("fplinux-libdrm-dev",),
    "fplinux-runtime-media": ("fplinux-ui-dev", "fplinux-media-dev", "fplinux-midi-dev"),
    "fplinux-session": (
        "fplinux-libweston-dev",
        "fplinux-libdrm-dev",
        "fplinux-text-shaping-dev",
    ),
    "fplinux-settings": ("fplinux-ui-dev",),
    "fplinux-showcase": ("fplinux-ui-dev", "fplinux-libdrm-dev", "fplinux-mesa-headers"),
    "fplinux-snake": ("fplinux-ui-dev",),
    "fplinux-terminal": (
        "fplinux-ui-dev",
        "fplinux-libtsm-dev",
        "fplinux-libxkbcommon-dev",
    ),
    "fplinux-ui": (
        "fplinux-lvgl-dev",
        "fplinux-wayland-dev",
        AvailableAport("fplinux-icons"),
    ),
}
SUBPACKAGE_APORTS = {
    "fplinux-alsa-lib-card-profiles": "fplinux-alsa-lib",
    "fplinux-alsa-lib-dev": "fplinux-alsa-lib",
    "fplinux-amr-nb-dev": "fplinux-amr-nb",
    "fplinux-audiod-openrc": "fplinux-audiod",
    "fplinux-bash-loadables": "fplinux-bash",
    "fplinux-bluez-dev": "fplinux-bluez",
    "fplinux-bluez-glib-dev": "fplinux-bluez-glib",
    "fplinux-bluez-libs": "fplinux-bluez",
    "fplinux-glib-static-dev": "fplinux-glib",
    "fplinux-libdrm-dev": "fplinux-libdrm",
    "fplinux-libcontacts-dev": "fplinux-libcontacts",
    "fplinux-libtsm-dev": "fplinux-libtsm",
    "fplinux-libweston-dev": "fplinux-libweston",
    "fplinux-libxkbcommon-dev": "fplinux-libxkbcommon",
    "fplinux-libxkbcommon-static": "fplinux-libxkbcommon",
    "fplinux-lvgl-dev": "fplinux-lvgl",
    "fplinux-mesa-dev": "fplinux-mesa",
    "fplinux-mesa-gbm-dev": "fplinux-mesa-gbm",
    "fplinux-mesa-headers": "fplinux-mesa-gbm",
    "fplinux-media-dev": "fplinux-media",
    "fplinux-midi-dev": "fplinux-midi",
    "fplinux-mpg123-dev": "fplinux-mpg123",
    "fplinux-ncurses-curses": "fplinux-ncurses",
    "fplinux-ncurses-dev": "fplinux-ncurses",
    "fplinux-readline-dev": "fplinux-readline",
    "fplinux-runtime-media-dev": "fplinux-runtime-media",
    "fplinux-sbc-dev": "fplinux-sbc",
    "fplinux-session-openrc": "fplinux-session",
    "fplinux-session-preparation": "fplinux-session",
    "fplinux-showcase-gpu": "fplinux-showcase",
    "fplinux-text-shaping-dev": "fplinux-text-shaping",
    "fplinux-ui-dev": "fplinux-ui",
    "fplinux-wayland-cursor": "fplinux-wayland",
    "fplinux-wayland-dev": "fplinux-wayland",
    "fplinux-font-terminus-6x12": "fplinux-font-terminus",
    "fplinux-font-terminus-8x16": "fplinux-font-terminus",
    "libnl3": "fplinux-libnl",
}

SHARED_APORT_SOURCE_PATHS = frozenset(
    path for paths in SHARED_APORT_SOURCES.values() for path in paths
)


def aport_producer(package: str) -> str:
    """Resolve the current child APK names to the aport that builds them."""
    name = _package_id(package, "FPLinux package")
    return SUBPACKAGE_APORTS.get(name, name)
