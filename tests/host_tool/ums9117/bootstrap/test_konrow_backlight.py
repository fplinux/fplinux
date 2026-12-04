# SPDX-License-Identifier: GPL-2.0-only
"""Host ADI effects of the Konrow bootstrap white PWM backlight."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_white_pwm_preserves_other_channels_and_stops(tmp_path: Path) -> None:
    """The selected white current and duty leave RGB and neighboring fields intact."""
    (tmp_path / "fplinux-panel-data.h").write_text("")
    executable = tmp_path / "konrow-backlight"
    compile_c(
        executable,
        [
            "-std=c99",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{tmp_path}",
            f"-I{ROOT / 'targets/konrow-senior-280-plus/bootstrap'}",
            str(ROOT / "tests/host_tool/ums9117/bootstrap/konrow-backlight.c"),
        ],
        name="compile Konrow bootstrap backlight",
    )
    run_process(
        [str(executable)], name="exercise Konrow bootstrap backlight", timeout=5, check=True
    )
