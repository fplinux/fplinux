# SPDX-License-Identifier: GPL-2.0-only
"""Selected panel sender effects with host-mapped SPI registers."""

from __future__ import annotations

import tomllib
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.build.display import render_bootstrap_display
from fplinux_cli.manifests.display import load_display

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


@pytest.mark.parametrize(
    ("board", "panel", "expected"),
    [
        (
            "nokia-110-4g",
            "id7735-spi-128x160",
            "memory 7ea3 0 7ea3 2c\ndata 7fa3 0 7ea3 55 1\n",
        ),
        (
            "uniwa-v1000-4g",
            "id7735-spi-128x160",
            "memory 7ea3 0 7ea3 2c\ndata 7fa3 0 7ea3 55 1\n",
        ),
        (
            "nokia-110-4g",
            "id9342-spi-320x240",
            "memory f0a3 2c 0 0\ndata f1a3 55 0 0 0\n",
        ),
        (
            "uniwa-v1000-4g",
            "id9342-spi-320x240",
            "memory f0a3 2c 0 0\ndata f1a3 55 0 0 0\n",
        ),
        (
            "nokia-110-4g",
            "st7789p3-spi-240x320",
            "memory ffff 0 ffff 2c\ndata ffff 0 ffff 55 1\n",
        ),
    ],
)
def test_boards_use_selected_panel_sender(
    tmp_path: Path, board: str, panel: str, expected: str
) -> None:
    target = tomllib.loads((ROOT / "targets" / board / "target.toml").read_text())
    target["display"]["panel"] = f"platforms/ums9117/panels/{panel}.toml"
    display = load_display(board, target["display"], platform="ums9117")
    pins = {"control_base": 0xB0, "control": [[0, 0, 0]]}
    header = render_bootstrap_display(display, platform="ums9117", pins=pins)
    assert header is not None
    (tmp_path / "fplinux-panel-data.h").write_bytes(header)
    executable = tmp_path / "display-transport"
    compile_c(
        executable,
        [
            "-std=c99",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{tmp_path}",
            f"-I{ROOT / 'platforms/ums9117/bootstrap/src'}",
            f"-I{ROOT / 'targets' / board / 'bootstrap'}",
            str(ROOT / "tests/host_tool/ums9117/bootstrap/display-transport.c"),
        ],
        name="compile selected bootstrap display sender",
    )
    result = run_process([str(executable)], name="observe SPI sender", timeout=5, check=True)
    assert result.stdout == expected
