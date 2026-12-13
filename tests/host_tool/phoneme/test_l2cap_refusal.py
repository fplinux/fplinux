# SPDX-License-Identifier: GPL-2.0-only
"""L2CAP connect refusal: begin/finish reason and diagnostic errno."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_l2cap_refusal_reasons(tmp_path: Path) -> None:
    port = ROOT / "alpine/aports/fplinux-phoneme"
    harness = ROOT / "tests/host_tool/phoneme/bluetooth"
    executable = tmp_path / "l2cap-refusal"
    compile_c(
        executable,
        [
            "-std=c11",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wl,--wrap=socket",
            "-Wl,--wrap=connect",
            "-Wl,--wrap=getsockopt",
            "-Wl,--wrap=setsockopt",
            "-Wl,--wrap=bind",
            "-Wl,--wrap=listen",
            "-Wl,--wrap=getsockname",
            "-Wl,--wrap=poll",
            "-Wl,--wrap=close",
            f"-I{port / 'port/bluetooth-transport'}",
            str(harness / "transport/l2cap_transport_refusal_test.c"),
            str(port / "port/bluetooth-transport/l2cap_transport.c"),
        ],
        name="compile phoneME L2CAP refusal transport",
    )
    result = run_process(
        [str(executable)],
        name="L2CAP begin/finish refusal reasons",
        timeout=10,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    assert result.stdout == "L2CAP-REFUSAL-BEGIN-FINISH pass=131 fail=0\n"
    assert result.stderr == ""
