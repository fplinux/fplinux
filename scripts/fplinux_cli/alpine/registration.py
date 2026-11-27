# SPDX-License-Identifier: GPL-2.0-only
"""Current package producers, build dependencies and shared project sources."""

from .lock import _package_id

UTF8_SOURCES = (
    "lib/fplinux/fplinux-utf8.c",
    "include/fplinux/fplinux-utf8.h",
)
LANGUAGE_SOURCES = (
    "lib/fplinux/fplinux-language.c",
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
)
AUDIO_CLIENT_SOURCES = (
    "lib/fplinux/fplinux-audio-client.c",
    "include/fplinux/fplinux-audio-client-internal.h",
    *AUDIO_PROTOCOL_SOURCES,
)
AUDIO_CONTROL_SOURCES = (
    "lib/fplinux-shared/fplinux-audio-control.c",
    "include/fplinux/fplinux-audio-control.h",
)
AUDIO_STATUS_SOURCES = (
    "lib/fplinux-shared/fplinux-audio-status.c",
    "include/fplinux/fplinux-audio-status.h",
)
AUDIO_RADIO_SOURCES = (
    "lib/fplinux-shared/fplinux-audio-radio.c",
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
    "lib/fplinux-shared/fplinux-clock-wire.c",
    "include/fplinux/fplinux-clock-wire.h",
)
CLOCK_FACE_SOURCES = (
    "lib/fplinux-shared/clock-face.c",
    "include/fplinux/clock-face.h",
)
SHARED_APORT_SOURCES = {
    "fplinux-audiod": (
        *CLI_SOURCES,
        *AUDIO_CONTROL_SOURCES,
        *AUDIO_STATUS_SOURCES,
        *AUDIO_RADIO_SOURCES,
        *AUDIO_PROTOCOL_SOURCES,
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
    "fplinux-language-bn": ("alpine/aports/fplinux-language/bn",),
    "fplinux-language-en": ("alpine/aports/fplinux-language/en",),
    "fplinux-language-ru": ("alpine/aports/fplinux-language/ru",),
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
        *CLI_SOURCES,
        *UTF8_SOURCES,
        *FONT_SOURCES,
        *KEYPAD_CODE_SOURCES,
        *TEXT_INPUT_SOURCES,
        "LICENSE",
        "LICENSES/0BSD.txt",
    ),
    "fplinux-mesa-gbm": (
        "alpine/aports/fplinux-mesa/neon-clang.patch",
        "alpine/aports/fplinux-mesa/NOTICE",
    ),
    "fplinux-notes": CLI_SOURCES,
    "fplinux-phoneme": (*CLI_SOURCES, *UTF8_SOURCES),
    "fplinux-present": (
        *DRM_SESSION_SOURCES,
        *CLI_SOURCES,
    ),
    "fplinux-rotate": (*DRM_SESSION_SOURCES, *CLI_SOURCES),
    "fplinux-text-shaping": UTF8_SOURCES,
    "fplinux-session": (
        *BLUEZ_ADAPTER_SOURCES,
        *BLUETOOTH_START_SOURCES,
        *UTF8_SOURCES,
        *CLOCK_SOURCES,
        *AUDIO_CLIENT_SOURCES,
        *AUDIO_CONTROL_SOURCES,
        *AUDIO_STATUS_SOURCES,
        "include/fplinux/fplinux-bluetooth-receive.h",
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
        "include/fplinux/fplinux-ui-prefs.h",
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
        "lib/fplinux/fplinux-ui-style.c",
        "include/fplinux/fplinux-ui.h",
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
        "include/fplinux/fplinux-ui-recent.h",
        "lib/fplinux/fplinux-ui-view-settings.c",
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
        "include/fplinux/fplinux-ui-prefs.h",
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
    "fplinux-ncurses",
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
LOCAL_BUILD_DEPENDENCIES = {
    "fplinux-apk-tools": ("fplinux-mbedtls-static-dev",),
    "fplinux-uclient": ("fplinux-mbedtls-static-dev",),
    "fplinux-audio": ("fplinux-alsa-lib",),
    "fplinux-audiod": ("fplinux-alsa-lib",),
    "fplinux-bluealsa": (
        "fplinux-alsa-lib",
        "fplinux-bluez",
        "fplinux-glib",
        "fplinux-sbc",
    ),
    "fplinux-bash": ("fplinux-ncurses", "fplinux-readline"),
    "fplinux-bluez": ("fplinux-bluez-glib", "fplinux-ncurses", "fplinux-readline"),
    "fplinux-calculator": ("fplinux-ui",),
    "fplinux-clocks": ("fplinux-ui",),
    "fplinux-debug-tools": ("fplinux-libdrm", "fplinux-mesa-headers"),
    "fplinux-example-apidemo": ("fplinux-ui",),
    "fplinux-files": ("fplinux-ui",),
    "fplinux-gpu-probe": ("fplinux-mesa", "fplinux-libdrm"),
    "fplinux-launcher": ("fplinux-ui",),
    "fplinux-lvgl": ("fplinux-text-shaping",),
    "fplinux-mesa": ("fplinux-expat-dev", "fplinux-libdrm", "fplinux-mesa-gbm"),
    "fplinux-mesa-gbm": ("fplinux-libdrm",),
    "fplinux-media": ("fplinux-amr-nb-dev", "fplinux-mpg123"),
    "fplinux-mre": (
        "fplinux-ui",
        "fplinux-font-terminus",
        "fplinux-mbedtls-static-dev",
        "fplinux-mre-curl-dev",
        "fplinux-runtime-media",
    ),
    "fplinux-music": ("fplinux-ui", "fplinux-media", "fplinux-midi"),
    "fplinux-libweston": (
        "fplinux-wayland",
        "fplinux-libdrm",
        "fplinux-libxkbcommon",
        "fplinux-mesa-gbm",
    ),
    "fplinux-libweston-gl": (
        "fplinux-libweston",
        "fplinux-wayland",
        "fplinux-libdrm",
        "fplinux-libxkbcommon",
        "fplinux-mesa",
        "fplinux-mesa-gbm",
    ),
    "fplinux-notes": ("fplinux-ui",),
    "fplinux-phoneme": (
        "fplinux-ui",
        "fplinux-mbedtls-static-dev",
        "fplinux-runtime-media",
        "fplinux-text-shaping",
    ),
    "fplinux-readline": ("fplinux-ncurses",),
    "fplinux-present": ("fplinux-libdrm",),
    "fplinux-qin1splus-config": ("fplinux-audio", "fplinux-mesa"),
    "fplinux-rotate": ("fplinux-libdrm",),
    "fplinux-runtime-media": ("fplinux-ui", "fplinux-media", "fplinux-midi"),
    "fplinux-session": ("fplinux-libweston", "fplinux-text-shaping"),
    "fplinux-settings": ("fplinux-ui",),
    "fplinux-showcase": ("fplinux-ui", "fplinux-libdrm", "fplinux-mesa-headers"),
    "fplinux-snake": ("fplinux-ui",),
    "fplinux-terminal": (
        "fplinux-ui",
        "fplinux-libtsm",
        "fplinux-libxkbcommon",
    ),
    "fplinux-ui": (
        "fplinux-lvgl",
        "fplinux-wayland",
        "fplinux-icons",
    ),
}
SUBPACKAGE_APORTS = {
    "fplinux-alsa-lib-card-profiles": "fplinux-alsa-lib",
    "fplinux-amr-nb-dev": "fplinux-amr-nb",
    "fplinux-audiod-openrc": "fplinux-audiod",
    "fplinux-bash-loadables": "fplinux-bash",
    "fplinux-bluez-libs": "fplinux-bluez",
    "fplinux-glib-static-dev": "fplinux-glib",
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
    "fplinux-runtime-media-dev": "fplinux-runtime-media",
    "fplinux-ncurses-curses": "fplinux-ncurses",
    "fplinux-session-openrc": "fplinux-session",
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
