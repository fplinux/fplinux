# SPDX-License-Identifier: GPL-2.0-only
"""Exercise Wi-Fi SSH listener eligibility at the controller boundary."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_trial_delays_wifi_ssh_until_release_on_the_same_interface(tmp_path: Path) -> None:
    executable = tmp_path / "session-ssh-test"
    session = ROOT / "alpine/aports/fplinux-session"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            '-DFPLINUX_WIFI_SSH_EXECUTABLE="./wifi-ssh"',
            f"-I{session}",
            f"-I{ROOT / 'include/fplinux'}",
            str(ROOT / "tests/host_tool/gui/session/session-ssh-trial-test.c"),
            str(session / "session-ssh.c"),
            str(ROOT / "lib/fplinux-shared/fplinux-wifi-ssh-wire.c"),
            "-Wl,--wrap=access",
            "-ltinycbor",
        ],
        name="compile the Wi-Fi SSH controller and listener peer",
    )
    (tmp_path / "wifi-ssh").symlink_to(executable)
    result = run_process(
        [str(executable)],
        name="release the trial while Wi-Fi stays connected",
        cwd=tmp_path,
        timeout=5,
        check=True,
    )
    assert result.stdout == "session SSH trial: OK\n"


def test_wifi_ssh_policy_and_snapshot_wire_format(tmp_path: Path) -> None:
    executable = tmp_path / "wifi-ssh-wire-test"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{ROOT / 'include/fplinux'}",
            str(ROOT / "tests/host_tool/gui/session/wifi-ssh-wire-test.c"),
            str(ROOT / "lib/fplinux-shared/fplinux-wifi-ssh-wire.c"),
            "-ltinycbor",
        ],
        name="compile Wi-Fi SSH CBOR boundary",
    )
    result = run_process(
        [str(executable)],
        name="check Wi-Fi SSH policy and snapshot",
        timeout=5,
        check=True,
    )
    assert result.stdout == "Wi-Fi SSH CBOR: OK\n"
