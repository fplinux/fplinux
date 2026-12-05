# SPDX-License-Identifier: GPL-2.0-only
"""Literal arithmetic and editing outcomes through the production Calculator core."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_calculator_arithmetic_editing_and_saved_continuation(tmp_path: Path) -> None:
    """Saved partial operands and results continue to independently known answers."""
    aport = ROOT / "alpine/aports/fplinux-calculator"
    executable = tmp_path / "calculator-model"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{aport}",
            str(ROOT / "tests/host_tool/gui/calculator/calculator-model.c"),
            str(aport / "calculator.c"),
            "-lm",
        ],
        name="compile the Calculator core with literal behavior checks",
        libraries=("tinycbor",),
    )
    result = run_process(
        [str(executable)], name="run Calculator core behavior", timeout=10, check=True
    )
    assert result.stdout == "calculator-model: arithmetic, editing and saved continuation passed\n"
    assert result.stderr == ""


def test_calculator_typed_state_and_multiline_text_survive_reopen(tmp_path: Path) -> None:
    aport = ROOT / "alpine/aports/fplinux-calculator"
    executable = tmp_path / "calculator-storage"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{aport}",
            f"-I{ROOT / 'include/fplinux'}",
            str(ROOT / "tests/host_tool/gui/calculator/calculator-storage.c"),
            str(aport / "calculator.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-prefs.c"),
            str(ROOT / "lib/fplinux/fplinux-utf8.c"),
            "-lm",
        ],
        name="link Calculator and real preferences",
        libraries=("tinycbor",),
    )
    state = tmp_path / "state"
    state.mkdir(mode=0o700)
    run_process(
        [str(executable), str(state)], name="reopen Calculator state", timeout=10, check=True
    )
