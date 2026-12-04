# SPDX-License-Identifier: GPL-2.0-only
"""Heap range selection for the UMS9117 bootstrap display."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_framebuffer_is_outside_detected_ram_heap(tmp_path: Path) -> None:
    """Cap the allocator before the framebuffer and reject unusable ranges."""
    executable = tmp_path / "display-heap"
    compile_c(
        executable,
        [
            "-std=c99",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{ROOT / 'platforms/ums9117/bootstrap/src'}",
            str(ROOT / "tests/host_tool/ums9117/bootstrap/display-heap.c"),
        ],
        name="compile bootstrap display heap",
    )
    run_process([str(executable)], name="exercise bootstrap display heap", timeout=5, check=True)
