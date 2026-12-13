# SPDX-License-Identifier: GPL-2.0-only
"""Remote-name inventory snapshots versus live resolver and Name results."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_inventory_snapshot_replaces_stale_cache_but_not_live_name(
    tmp_path: Path,
) -> None:
    port = ROOT / "alpine/aports/fplinux-phoneme"
    harness = ROOT / "tests/host_tool/phoneme/bluetooth"
    executable = tmp_path / "name-operation"
    compile_c(
        executable,
        [
            "-std=gnu99",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{port / 'port/bluetooth'}",
            str(harness / "core/name_operation_test.c"),
            str(port / "port/bluetooth/fplinux-name-operation.c"),
            str(port / "port/bluetooth/fplinux-remote-name.c"),
        ],
        name="compile phoneME remote-name operation",
    )
    result = run_process(
        [str(executable)],
        name="inventory snapshot cache provenance",
        timeout=10,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    assert result.stdout == "REMOTE-NAME-OPERATION PASS\n"
    assert result.stderr == ""
