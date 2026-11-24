# SPDX-License-Identifier: GPL-2.0-only
"""Terminus font selection for the supported phone targets."""

from __future__ import annotations

import pytest
from fplinux_cli.alpine import selection
from fplinux_cli.manifests import platforms, targets


@pytest.mark.parametrize(
    ("target", "expected", "optional_font"),
    [
        ("inoi-240-modern-4g", "fplinux-font-terminus-6x12", "fplinux-font-terminus-8x16"),
        ("inoi-244-modern-4g", "fplinux-font-terminus-8x16", None),
        ("nokia-ta1618", "fplinux-font-terminus-8x16", None),
    ],
    ids=["inoi-240-modern-4g", "inoi-244-modern-4g", "nokia-ta1618"],
)
def test_phone_package_selection_keeps_guest_font_optional_when_not_preinstalled(
    target: str, expected: str, optional_font: str | None
) -> None:
    """Small phones retain their 6x12 rootfs while MRE receives its required 8x16 APK."""
    font_packages = {"fplinux-font-terminus-6x12", "fplinux-font-terminus-8x16"}
    config = targets.load_target(target)
    platform = platforms.load_platform(config["platform"])
    selected = selection.selected_packages(platform, config)
    bundle = selection.bundle_packages(platform, config, selected)

    assert set(selected) & font_packages == {expected}
    assert set(bundle) & font_packages == ({optional_font} if optional_font else set())
