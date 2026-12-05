# SPDX-License-Identifier: GPL-2.0-only
"""Common program settings edits using separate scopes and real preference files."""

from __future__ import annotations

import shlex
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture(scope="module")
def program_settings(
    tmp_path_factory: pytest.TempPathFactory, lvgl_library: tuple[Path, Path]
) -> Path:
    headers, _ = lvgl_library
    flags = run_process(
        ["pkg-config", "--cflags", "--libs", "json-c"],
        name="resolve program settings JSON dependency",
        timeout=10,
        check=True,
    )
    executable = tmp_path_factory.mktemp("program-settings") / "program-settings"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-ffunction-sections",
            "-fdata-sections",
            "-isystem",
            str(headers),
            "-DLV_KCONFIG_IGNORE",
            "-DLV_LVGL_H_INCLUDE_SYSTEM",
            f'-DLV_CONF_PATH="{ROOT / "alpine/aports/fplinux-lvgl/lv_conf.h"}"',
            f"-I{ROOT / 'include/fplinux'}",
            str(ROOT / "tests/host_tool/gui/ui/program-settings.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-program-settings.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-view-settings.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-prefs.c"),
            str(ROOT / "lib/fplinux/fplinux-utf8.c"),
            "-Wl,--gc-sections",
            "-Wl,--wrap=fsync",
            "-Wl,--wrap=rename",
            *shlex.split(flags.stdout),
        ],
        name="link common program settings save harness",
        libraries=("tinycbor",),
    )
    return executable


def test_program_value_equal_to_global_stays_pinned_until_inherited(
    program_settings: Path, tmp_path: Path
) -> None:
    run_process(
        [str(program_settings), "scope-inherit", str(tmp_path)],
        name="pin a value and resume inheritance without changing other fields or scopes",
        timeout=10,
        check=True,
    )


def test_program_reset_replaces_only_owned_overrides_in_one_save(
    program_settings: Path, tmp_path: Path
) -> None:
    run_process(
        [str(program_settings), "atomic-reset", str(tmp_path)],
        name="reset the common and runtime-specific program overrides together",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("scenario", ["unpublished-reset", "unsynced-reset"])
def test_program_reset_remains_applied_and_retries_storage(
    program_settings: Path, tmp_path: Path, scenario: str
) -> None:
    run_process(
        [str(program_settings), scenario, str(tmp_path)],
        name=f"retain and retry a {scenario} program settings edit",
        timeout=10,
        check=True,
    )
