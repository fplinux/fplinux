# SPDX-License-Identifier: GPL-2.0-only
"""Platform-owned display schema and captured source selection."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest
from fplinux_cli.manifests.display import load_display

if TYPE_CHECKING:
    from pathlib import Path


def test_platform_panel_uses_captured_adapter_and_its_renderer(tmp_path: Path) -> None:
    adapter = tmp_path / "platforms/demo/build/display.py"
    adapter.parent.mkdir(parents=True)
    adapter.write_text('raise RuntimeError("checkout adapter must not be loaded")\n')
    captured = {
        "platforms/demo/panels/panel.toml": (b'renderer = "demo-wire"\nwidth = 12\nheight = 34\n'),
        "platforms/demo/build/display.py": (
            b"def normalize_panel(raw):\n"
            b'    assert raw["renderer"] == "demo-wire"\n'
            b'    return {**raw, "renderer": "demo"}\n'
        ),
    }

    display = load_display(
        "demo",
        {"panel": "platforms/demo/panels/panel.toml", "boot_font": "6x8"},
        platform="demo",
        root=tmp_path,
        captured=captured,
    )

    assert display["panel"] == {"width": 12, "height": 34, "renderer": "demo"}
    assert (display["width"], display["height"]) == (12, 34)


def test_platform_panel_rejects_missing_captured_adapter(tmp_path: Path) -> None:
    with pytest.raises(
        SystemExit, match="platform display adapter is missing from captured sources"
    ):
        load_display(
            "demo",
            {"panel": "platforms/demo/panels/panel.toml", "boot_font": "6x8"},
            platform="demo",
            root=tmp_path,
            captured={"platforms/demo/panels/panel.toml": b"width = 12\nheight = 34\n"},
        )
