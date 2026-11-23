# SPDX-License-Identifier: GPL-2.0-only
"""Check Indic clusters and ink through the shared library ABI."""

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_indic_clusters_advances_and_ink_at_phone_sizes(
    tmp_path: Path, text_shaping_library: Path
) -> None:
    executable = tmp_path / "text-shaping"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{text_shaping_library / 'include'}",
            str(ROOT / "tests/host_tool/gui/ui/fplinux-bangla.c"),
            str(text_shaping_library / "libfplinux-text-shaping.so.1"),
            f"-Wl,-rpath,{text_shaping_library}",
        ],
        name="link the shared text-shaping ABI into a native consumer",
    )
    run_process(
        [str(executable)], name="measure Indic clusters and masks", timeout=10, check=True
    )
