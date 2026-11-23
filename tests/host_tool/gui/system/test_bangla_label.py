# SPDX-License-Identifier: GPL-2.0-only
"""Measure and render Bengali clusters through an actual LVGL label."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_bangla_label_keeps_clusters_intact(tmp_path: Path, text_shaping_library: Path) -> None:
    lvgl = tmp_path / "lvgl"
    run_process(
        [
            "sh",
            str(ROOT / "tests/host_tool/gui/screens/build-ui-lvgl.sh"),
            str(lvgl),
            str(text_shaping_library),
        ],
        name="build native LVGL with the production Bangla backend",
        timeout=180,
        check=True,
    )
    executable = tmp_path / "bangla-label"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-isystem",
            str(lvgl / "source/include"),
            f"-I{text_shaping_library / 'include'}",
            "-DLV_KCONFIG_IGNORE",
            "-DLV_LVGL_H_INCLUDE_SYSTEM",
            f'-DLV_CONF_PATH="{ROOT / "alpine/aports/fplinux-lvgl/lv_conf.h"}"',
            str(ROOT / "tests/host_tool/gui/system/bangla-label.c"),
            str(lvgl / "build/liblvgl.a"),
            str(text_shaping_library / "libfplinux-text-shaping.so.1"),
            f"-Wl,-rpath,{text_shaping_library}",
            "-lm",
        ],
        name="compile the LVGL text consumer",
    )
    result = run_process([str(executable)], name="render Bangla labels", timeout=10, check=True)
    assert result.stdout == "Bangla LVGL label: OK\n"
