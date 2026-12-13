# SPDX-License-Identifier: GPL-2.0-only
"""BCC and Bluetooth event pumps sharing a blocked-thread snapshot."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_bcc_waits_for_decision_while_sdp_progresses(tmp_path: Path) -> None:
    port = ROOT / "alpine/aports/fplinux-phoneme"
    harness = ROOT / "tests/host_tool/phoneme/bluetooth"
    executable = tmp_path / "bcc-pump"
    compile_c(
        executable,
        [
            "-std=gnu99",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-ffunction-sections",
            "-fdata-sections",
            "-Wl,--gc-sections",
            f"-I{harness / 'bcc/pump-compat'}",
            f"-I{port}",
            f"-I{port / 'midp/port'}",
            f"-I{port / 'port/bluetooth'}",
            f"-I{port / 'port/bluetooth-bcc'}",
            f"-I{ROOT / 'include/fplinux'}",
            str(port / "port/bluetooth/fplinux-pm-bluetooth.c"),
            str(port / "port/bluetooth-bcc/fplinux-pm-bcc-kni.c"),
            str(port / "port/bluetooth-bcc/fplinux-pm-bcc.c"),
            str(harness / "bcc/bcc_pump_test.c"),
        ],
        name="compile Bluetooth and BCC pumps",
    )
    result = run_process([str(executable)], name="BCC and SDP wakeups", timeout=10)
    assert result.returncode == 0, result.stdout + result.stderr
    assert result.stdout == "BCC-PUMP pass\n"
