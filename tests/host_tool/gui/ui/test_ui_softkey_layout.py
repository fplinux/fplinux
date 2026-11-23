# SPDX-License-Identifier: GPL-2.0-only
"""Fixed Left, OK and Right slots in the soft-key bar."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture
def softkey_layout(tmp_path: Path) -> Path:
    """Link the production geometry without a display or LVGL drawing."""
    executable = tmp_path / "softkey-layout"
    run_process(
        [
            "cc",
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-I",
            str(ROOT / "include/fplinux"),
            str(ROOT / "tests/host_tool/gui/ui/fplinux-ui-softkey-layout.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-softkey-layout.c"),
            "-o",
            str(executable),
        ],
        name="compile soft-key layout",
        timeout=30,
        check=True,
    )
    return executable


def test_softkey_slots_keep_ok_centred_at_every_bar_width(softkey_layout: Path) -> None:
    """The slots fit inside the bar with symmetric margins, widths and gaps."""
    run_process(
        [str(softkey_layout), "layout"],
        name="run soft-key layout",
        timeout=10,
        check=True,
    )
