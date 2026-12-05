# SPDX-License-Identifier: GPL-2.0-only
"""The selected component drives loader options without enabling a headless board."""

from __future__ import annotations

import pytest
from fplinux_cli.manifests.display import load_display
from fplinux_cli.manifests.platform_code import load_platform_module, platform_module_path
from fplinux_cli.manifests.platforms import load_platform_definition
from fplinux_cli.manifests.targets import load_target

from tests import ROOT

ADAPTER = load_platform_module(ROOT / "platforms/ums9117/host/adapter.py")
RECIPE = load_platform_module(platform_module_path(ROOT, "ums9117", "recipe"))
DISPLAY = load_platform_module(platform_module_path(ROOT, "ums9117", "display"))


@pytest.mark.parametrize(
    ("target", "mode"),
    [
        ("bq-2830l-tank-connect-max", 1),
        ("nokia-ta1618", 1),
        ("nokia-110-4g", 3),
        ("uniwa-v1000-4g", 3),
        ("maxvi-k15n-4g", 0),
        ("konrow-senior-280-plus", 0),
        ("inoi-244-modern-4g", 3),
        ("inoi-240-modern-4g", 3),
        ("itel-neo-r60-plus", None),
    ],
)
@pytest.mark.parametrize("profile", ["default", "microsd-uboot"])
def test_target_runtime_and_bootstrap_select_panel_loader_mode(
    target: str, mode: int | None, profile: str
) -> None:
    config = load_target(target, profile)
    adapter = ADAPTER.adapter_config(config["runtime"]["adapter"])
    options = ADAPTER.fpdoom_options(adapter)
    if mode is None:
        assert options == ["--headless"]
        assert RECIPE.bootstrap_display(config) == {"width": 0, "height": 0}
    else:
        assert options[options.index("--spi_mode") + 1] == str(mode)
        assert RECIPE.bootstrap_display(config)["width"] == config["display"]["width"]
    if profile == "microsd-uboot":
        for option in options:
            assert (
                option.encode()
                in RECIPE.generated_bootstrap_files(
                    config, {"bootstrap": {"output_destination": "unused"}}
                )["generated/fplinux-bootstrap-options.h"]
            )


@pytest.mark.parametrize("board", ["nokia-110-4g", "uniwa-v1000-4g"])
@pytest.mark.parametrize(
    ("panel", "mode", "lcd"),
    [("id7735-spi-128x160", "3", "0x7735"), ("st7789p3-spi-240x320", "1", "0x8888b6")],
)
def test_switching_panel_changes_loader_mode_and_id(
    board: str, panel: str, mode: str, lcd: str
) -> None:
    config = load_target(board)
    config["display"] = load_display(
        board,
        {"panel": f"platforms/ums9117/panels/{panel}.toml", "boot_font": "6x8"},
        platform="ums9117",
    )
    platform, manifest = load_platform_definition("ums9117")
    _, runtime = manifest.resolve_runtime(config, platform["runtime"], system_card=False)
    options = ADAPTER.fpdoom_options(ADAPTER.adapter_config(runtime["adapter"]))
    assert options[options.index("--spi_mode") + 1] == mode
    assert options[options.index("--lcd") + 1] == lcd


@pytest.mark.parametrize("value", [False, 17, "fplinux," + "a" * 120])
def test_ums_panel_compatible_rejects_wrong_types_and_oversize(value: object) -> None:
    with pytest.raises(SystemExit, match="target display compatible"):
        DISPLAY.normalize_panel_compatible(value)
