# SPDX-License-Identifier: GPL-2.0-only
"""Board brightness selector shared by build and prune."""

from __future__ import annotations

from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli import common
from fplinux_cli.build.kernel.display import display_brightness_recipe
from fplinux_cli.manifests.platform_code import platform_module_path

from tests import ROOT

if TYPE_CHECKING:
    from pathlib import Path


def test_brightness_selector_ignores_other_sources_and_profile(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    adapter = platform_module_path(tmp_path, "ums9117", "display")
    adapter.parent.mkdir(parents=True)
    adapter.write_bytes(platform_module_path(ROOT, "ums9117", "display").read_bytes())
    monkeypatch.setattr(common, "ROOT", tmp_path)
    paths = (
        "platforms/sc9820e/linux/overlay/arch/arm/boot/dts/unisoc/sc9820e-sc2721.dtsi",
        "platforms/shared/linux/overlay/include/dt-bindings/clock/example.h",
        "platforms/shared/linux/patches/clocksource.patch",
    )
    for name in paths:
        path = tmp_path / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("original\n")
    config: dict[str, Any] = {
        "platform": "ums9117",
        "display": {"panel": {"renderer": "ums9117"}},
        "linux": {"dtb": "unisoc/nokia.dtb", "root": {"kind": "initramfs"}},
    }
    original = display_brightness_recipe("nokia", config)
    assert original is not None

    for name in paths:
        (tmp_path / name).write_text("changed\n")
        assert display_brightness_recipe("nokia", config) == original
    config["linux"]["root"] = {"kind": "external"}
    assert display_brightness_recipe("nokia", config) == original
    assert display_brightness_recipe("other", config) != original
    config["linux"]["dtb"] = "unisoc/other.dtb"
    assert display_brightness_recipe("nokia", config) != original


@pytest.mark.parametrize(
    ("platform", "panel"),
    [
        ("sc9820e", {"renderer": "sc9820e"}),
        ("ums9117", None),
        ("ums9117", {"renderer": "other"}),
    ],
)
def test_non_ums_display_has_no_projected_brightness_selector(
    platform: str, panel: dict[str, str] | None
) -> None:
    config = {"platform": platform, "display": {"panel": panel}}
    assert display_brightness_recipe("board", config) is None
