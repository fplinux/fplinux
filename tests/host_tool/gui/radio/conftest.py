# SPDX-License-Identifier: GPL-2.0-only
"""Build the actual FM Radio app and its native peers once per module."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.c_harness import c_build_directory
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path

NATIVE = ROOT / "tests/host_tool/gui/radio/native"


@pytest.fixture(scope="module")
def radio_native(tmp_path_factory: pytest.TempPathFactory, ui_host_inputs: Path) -> Iterator[Path]:
    """Return a directory with the real app, the state peer and capture peer."""
    with c_build_directory(tmp_path_factory, "radio-native") as directory:
        run_process(
            ["sh", str(NATIVE / "build.sh"), str(ROOT), str(directory), str(ui_host_inputs)],
            name="build FM Radio and its native state and capture peers",
            timeout=240,
            check=True,
        )
        yield directory
