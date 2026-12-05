# SPDX-License-Identifier: GPL-2.0-only
"""Shared resources and frame assertions for API Demos tests."""

from __future__ import annotations

import struct
from typing import TYPE_CHECKING

from tests import ROOT

if TYPE_CHECKING:
    from pathlib import Path
    from types import ModuleType

KEYPAD = ROOT / "tests/host_tool/gui/screens/keypad.xkb"


def assert_rendered_frame(
    output: Path, name: str, width: int, height: int, rgb565_png: ModuleType
) -> None:
    frame = output / f"{name}.rgb565"
    pixels = frame.read_bytes()
    assert len(pixels) == width * height * 2, name
    colors = struct.iter_unpack("<H", pixels)
    first = next(colors)
    assert any(color != first for color in colors), name
    rgb565_png.convert(width, height, frame, output / f"{name}.png")
