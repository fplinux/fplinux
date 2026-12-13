# SPDX-License-Identifier: GPL-2.0-only
"""L2CAP KNI boundary: non-blocking send and endpoint ownership."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_l2cap_send_does_not_wait_after_eagain(tmp_path: Path) -> None:
    port = ROOT / "alpine/aports/fplinux-phoneme"
    harness = ROOT / "tests/host_tool/phoneme/bluetooth"
    executable = tmp_path / "l2cap-kni"
    compile_c(
        executable,
        [
            "-std=gnu99",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-DFPLINUX_PM_L2CAP_TEST",
            "-Dgetsockopt=test_getsockopt",
            "-Dsetsockopt=test_setsockopt",
            f"-I{harness / 'compat'}",
            f"-I{port / 'port/bluetooth-transport'}",
            f"-I{port / 'port/bluetooth'}",
            f"-I{port}",
            f"-I{port / 'midp/port'}",
            str(port / "port/bluetooth-transport/fplinux-pm-l2cap.c"),
            str(port / "port/bluetooth/fplinux-pm-live-security.c"),
            str(port / "port/bluetooth-transport/fplinux-pm-l2cap-close.c"),
            str(harness / "transport/l2cap_kni_test.c"),
        ],
        name="compile phoneME L2CAP KNI boundary",
    )
    result = run_process(
        [str(executable)],
        name="L2CAP EAGAIN, SDU bounds and deferred close ownership",
        timeout=10,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    assert result.stdout == "L2CAP-KNI-TESTS pass=220 fail=0\n"
    assert result.stderr == ""
