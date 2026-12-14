# SPDX-License-Identifier: GPL-2.0-only
"""Package composition for radios in the shipped board profiles."""

from __future__ import annotations

from dataclasses import dataclass

import pytest
from fplinux_cli.alpine import lock, selection, sources
from fplinux_cli.alpine.registration import aport_producer
from fplinux_cli.alpine.rootfs import shared_card_packages, shared_ram_packages
from fplinux_cli.manifests import platforms, targets

from tests import ROOT

BLUETOOTH = {"fplinux-bluetooth", "fplinux-bluez", "fplinux-bluez-glib"}
BLUETOOTH_AUDIO = {"fplinux-bluealsa", "fplinux-bluez-libs", "fplinux-sbc"}
AUDIO = {"fplinux-bluealsa", "fplinux-sbc"}
WIFI = {"fplinux-hostapd", "fplinux-iw", "fplinux-wifi", "fplinux-wpa-supplicant"}


@dataclass(frozen=True, kw_only=True)
class RadioSupport:
    """Expected radio and system-card audio package selection."""

    bluetooth: bool
    fm: bool
    wifi: bool
    card_audio: bool


@pytest.mark.parametrize(
    ("target", "profile", "radio_support"),
    [
        (
            "konrow-senior-280-plus",
            "default",
            RadioSupport(bluetooth=False, fm=False, wifi=False, card_audio=False),
        ),
        (
            "nokia-ta1618",
            "default",
            RadioSupport(bluetooth=True, fm=True, wifi=False, card_audio=False),
        ),
        (
            "itel-neo-r60-plus",
            "default",
            RadioSupport(bluetooth=True, fm=True, wifi=True, card_audio=False),
        ),
        (
            "itel-neo-r60-plus",
            "microsd-uboot",
            RadioSupport(bluetooth=True, fm=True, wifi=True, card_audio=True),
        ),
        (
            "bq-2830l-tank-connect-max",
            "default",
            RadioSupport(bluetooth=True, fm=True, wifi=True, card_audio=False),
        ),
        (
            "bq-2830l-tank-connect-max",
            "microsd-uboot",
            RadioSupport(bluetooth=True, fm=True, wifi=True, card_audio=True),
        ),
        (
            "xiaomi-qin-1s-plus",
            "microsd-uboot",
            RadioSupport(bluetooth=False, fm=False, wifi=False, card_audio=False),
        ),
    ],
)
def test_board_delivery_matches_radio_support(
    target: str, profile: str, radio_support: RadioSupport
) -> None:
    bluetooth = radio_support.bluetooth
    fm = radio_support.fm
    wifi = radio_support.wifi
    card_audio = radio_support.card_audio
    config = targets.load_target(target, profile)
    platform = platforms.load_platform(config["platform"])
    base = selection.selected_base_packages(platform, config)
    applications = selection.selected_applications(config)
    installed = selection.local_runtime_closure((*base, *applications))
    catalogue = set(selection.bundle_packages(platform, config, base))

    assert installed & BLUETOOTH == (BLUETOOTH if bluetooth or card_audio else set())
    assert set(base) & WIFI == (WIFI if wifi else set())
    assert installed & WIFI == (WIFI if wifi else set())
    assert ("fplinux-fm" in installed) is fm
    assert (BLUETOOTH | {"fplinux-fm"}).isdisjoint(catalogue)
    assert ("fplinux-phoneme" in installed) is (profile == "microsd-uboot")
    assert "fplinux-phoneme" in catalogue
    assert installed & AUDIO == (AUDIO if card_audio else set())
    assert ("fplinux-bluez-libs" in installed) is (card_audio or profile == "microsd-uboot")
    assert catalogue & AUDIO == (AUDIO if bluetooth and not card_audio else set())
    assert ("fplinux-bluez-libs" in catalogue) is (
        not card_audio and (bluetooth or "fplinux-phoneme" in catalogue)
    )


@pytest.mark.parametrize(
    ("target", "has_cpuclock", "has_bluetooth"),
    [("itel-neo-r60-plus", True, True), ("xiaomi-qin-1s-plus", False, False)],
)
def test_shared_system_card_uses_platform_package_policy(
    target: str, *, has_cpuclock: bool, has_bluetooth: bool
) -> None:
    config = targets.load_target(target, "microsd-uboot")
    platform = platforms.load_platform(config["platform"])
    shared = shared_card_packages(platform, config)

    assert shared is not None
    assert set(shared) & (BLUETOOTH | BLUETOOTH_AUDIO) == (
        BLUETOOTH | BLUETOOTH_AUDIO if has_bluetooth else set()
    )
    assert ("fplinux-cpuclock" in shared) is has_cpuclock
    assert (WIFI | {"fplinux-fm"}).isdisjoint(shared)
    runtime = lock.runtime_package_names(lock.load_alpine_lock(), shared)
    assert any(name.startswith("dbus-daemon-launch-helper-") for name in runtime) is has_bluetooth
    assert any(name.startswith("dbus-openrc-") for name in runtime) is has_bluetooth


@pytest.mark.parametrize("target", ["xiaomi-qin-1s-plus", "itel-neo-r60-plus"])
def test_shared_system_card_builds_session_audio_dependency(target: str) -> None:
    """The common card world and its local APK build set contain session audio tools."""
    config = targets.load_target(target, "microsd-uboot")
    platform = platforms.load_platform(config["platform"])
    shared = shared_card_packages(platform, config)

    assert shared is not None
    assert "fplinux-audio" in sources.aport_runtime_dependencies(ROOT, "fplinux-session")
    assert "fplinux-session" in shared
    assert "fplinux-audio" in shared
    build_packages = selection.aport_build_order(shared)
    assert "fplinux-session" in build_packages
    assert "fplinux-audio" in build_packages
    local_dependencies = selection.local_runtime_closure(shared)
    assert {aport_producer(name) for name in local_dependencies} <= set(build_packages)


@pytest.mark.parametrize(
    ("target", "shared"),
    [("itel-neo-r60-plus", True), ("xiaomi-qin-1s-plus", False)],
)
def test_default_ram_root_sharing_follows_platform_policy(target: str, *, shared: bool) -> None:
    config = targets.load_target(target, "default")
    platform = platforms.load_platform(config["platform"])
    packages = shared_ram_packages(platform, config)

    assert (packages is not None) is shared
    if packages is not None:
        assert (BLUETOOTH | BLUETOOTH_AUDIO | WIFI | {"fplinux-fm"}).isdisjoint(packages)


@pytest.mark.parametrize(
    ("firmware_group", "groups", "expected"),
    [
        ("radio-config", {"radio-config": []}, True),
        ("radio-config", {"wcn-firmware": []}, False),
        (None, {"wcn-firmware": []}, False),
        (None, {"bluetooth": []}, True),
    ],
)
def test_bluetooth_selection_uses_declared_group_not_platform_name(
    firmware_group: str | None, groups: dict[str, list[object]], *, expected: bool
) -> None:
    config = targets.load_target("nokia-ta1618", "default")
    platform = platforms.load_platform(config["platform"])
    config["platform"] = "another-platform"
    config["device_data"] = {"groups": groups}
    if firmware_group is None:
        platform["rootfs"].pop("bluetooth_firmware_group")
    else:
        platform["rootfs"]["bluetooth_firmware_group"] = firmware_group

    packages = selection.selected_base_packages(platform, config)

    assert (set(packages) & BLUETOOTH) == (BLUETOOTH if expected else set())
