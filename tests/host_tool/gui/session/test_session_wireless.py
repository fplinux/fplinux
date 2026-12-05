# SPDX-License-Identifier: GPL-2.0-only
"""Session wireless policy with a controlled Linux network boundary."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_wireless_state_requests_and_external_changes(tmp_path: Path) -> None:
    executable = tmp_path / "session-wireless"
    session = ROOT / "alpine/aports/fplinux-session"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pthread",
            '-DFPLINUX_RADIO_SERVICE_EXECUTABLE="./radio-service"',
            f"-I{session}",
            f"-I{ROOT / 'include/fplinux'}",
            str(ROOT / "tests/host_tool/gui/session/session-wireless-test.c"),
            str(session / "session-wireless.c"),
            str(session / "session-ssh.c"),
            str(ROOT / "lib/fplinux-shared/fplinux-wifi-ssh-wire.c"),
            "-Wl,--wrap=access",
            "-Wl,--wrap=if_nameindex",
            "-Wl,--wrap=if_freenameindex",
            "-Wl,--wrap=stat",
            "-Wl,--wrap=ioctl",
            "-Wl,--wrap=socket",
            "-Wl,--wrap=bind",
            "-Wl,--wrap=fplinux_session_ssh_stop",
            "-Wl,--wrap=fplinux_session_ssh_update",
            "-ltinycbor",
        ],
        name="compile session wireless backend peer",
    )
    (tmp_path / "radio-service").symlink_to(executable)
    result = run_process(
        [str(executable)],
        name="wireless administrative state and asynchronous requests",
        timeout=15,
        cwd=tmp_path,
        check=True,
    )
    assert result.stdout == "session wireless: OK\n"
