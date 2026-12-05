# SPDX-License-Identifier: GPL-2.0-only
"""PCM availability observed through the private BlueALSA D-Bus peer."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.host_tool.gui.support.private_bus import dbus_flags, private_bus
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_bluealsa_playback_pcm_availability_tracks_the_owner(tmp_path: Path) -> None:
    session = ROOT / "alpine/aports/fplinux-session"
    executable = tmp_path / "session-bluealsa"
    cflags, libs = dbus_flags()
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{session}",
            f"-I{ROOT / 'include/fplinux'}",
            *cflags,
            str(session / "session-bluealsa.c"),
            str(ROOT / "lib/fplinux-shared/fplinux-audio-control.c"),
            str(ROOT / "tests/host_tool/gui/session/session-bluealsa-test.c"),
            *libs,
            "-ltinycbor",
        ],
        name="compile Session PCM monitor and private BlueALSA peer",
    )
    with private_bus() as bus:
        result = run_process(
            [str(executable)],
            name="query and update playback PCM availability across BlueALSA owners",
            timeout=15,
            env=bus.environment(),
            check=True,
        )
    assert result.stdout == "session bluealsa: OK\n"
