# SPDX-License-Identifier: GPL-2.0-only
"""Service root package selection."""

from fplinux_cli.alpine.selection import service_ram_packages


def test_service_root_selects_usb_transport_and_offline_writer_without_gui_or_radio() -> None:
    packages = set(service_ram_packages())

    assert {
        "fplinux-base",
        "fplinux-apk-tools",
        "fplinux-session-preparation",
        "fplinux-ssh",
        "fplinux-usb-gadget",
    } <= packages
    assert not packages & {
        "fplinux-session",
        "fplinux-libweston",
        "fplinux-launcher",
        "fplinux-audio",
        "fplinux-audiod",
        "fplinux-wifi",
        "fplinux-bluetooth",
        "fplinux-fm",
    }
