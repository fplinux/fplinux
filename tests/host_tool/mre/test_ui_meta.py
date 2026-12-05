# SPDX-License-Identifier: GPL-2.0-only
"""MRE startup, modal UI and document metadata."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.process import run_process

if TYPE_CHECKING:
    import pytest


def test_ui_metadata(tmp_path_factory: pytest.TempPathFactory) -> None:
    aport = ROOT / "alpine/aports/fplinux-mre"
    with c_build_directory(tmp_path_factory, "mre-ui-meta") as directory:
        executable = directory / "ui-meta"
        compile_c(
            executable,
            [
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{aport}",
                str(ROOT / "tests/host_tool/mre/ui-meta.c"),
                str(aport / "ipc/mre-shared.c"),
                str(aport / "text-codec.c"),
                "-ltinycbor",
            ],
            name="compile MRE UI metadata harness",
        )
        run_process([str(executable)], name="MRE UI metadata", timeout=10, check=True)
