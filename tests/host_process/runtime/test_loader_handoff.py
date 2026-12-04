# SPDX-License-Identifier: GPL-2.0-only
"""Loader event and shell lifetime with local RAM-tool, USB and SSH doubles."""

from __future__ import annotations

import json
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.process import python_environment, run_process

if TYPE_CHECKING:
    import subprocess
    from collections.abc import Iterator


@dataclass(frozen=True)
class LoaderHandoff:
    """Bundle, callback observations and private session files for one invocation."""

    root: Path

    def run_loader(self, mode: str) -> subprocess.CompletedProcess[str]:
        """Run the fixture through production runner and adapter entry points."""
        return run_process(
            [
                sys.executable,
                "-m",
                "tests.host_process.runtime.loader_handoff_peer",
                str(self.root),
                mode,
            ],
            name="loader handoff process",
            cwd=ROOT,
            env=python_environment(),
            timeout=15,
        )

    def stages(self) -> list[str]:
        """Read the test observer's internal callback stages."""
        return (self.root / "loader-stages").read_text(encoding="utf-8").splitlines()

    def commands(self) -> list[str]:
        """Read commands seen by the separate SSH executable."""
        path = self.root / "ssh-commands.txt"
        if not path.exists():
            return []
        return [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]


@pytest.fixture
def loader_handoff() -> Iterator[LoaderHandoff]:
    """Keep every invocation's bundle and session tree private until teardown."""
    with tempfile.TemporaryDirectory() as directory:
        yield LoaderHandoff(Path(directory))


class LoaderHandoffProcessTests:
    """Exercise child SSH lifetime without qualifying a phone or SSH server."""

    def test_interactive_shell_observes_complete_and_returns_its_exit_status(
        self, loader_handoff: LoaderHandoff
    ) -> None:
        """The parent survives the SSH child and preserves loader events and SSH status."""
        result = loader_handoff.run_loader("interactive")
        assert (result.returncode) == (23), result.stderr
        shell = json.loads((loader_handoff.root / "shell.json").read_text(encoding="utf-8"))
        assert (shell["pid"]) != (
            int((loader_handoff.root / "runner.pid").read_text(encoding="ascii"))
        )
        assert shell["stages"] == (
            [
                "waiting-for-device",
                "device-found",
                "ram-loader-start",
                "ram-loader-complete",
                "bootstrap-handoff",
                "linux-start",
                "linux-transition",
                "linux-usb",
                "ssh-ready",
                "complete",
            ]
        )
        assert loader_handoff.stages() == shell["stages"]
        assert loader_handoff.commands()[0].startswith("uname -r && ")
        assert loader_handoff.commands()[1] == (
            "set -e\n"
            "od -An -tx1 /proc/device-tree/fplinux-session/fplinux,features\n"
            "od -An -tx1 /proc/device-tree/fplinux-session/fplinux,boot-purpose"
        )
        assert (loader_handoff.commands()[2]) == ("root@10.23.45.2")
        assert (
            len(list(loader_handoff.root.glob("runtime/fplinux/sessions/*/client_ed25519")))
        ) == (1)
        assert (list(loader_handoff.root.glob("runtime/fplinux/sessions/*/ramboot.bin"))) == ([])

    def test_noninteractive_handoff_completes_once_without_starting_shell(
        self, loader_handoff: LoaderHandoff
    ) -> None:
        """The ready session credentials remain after the loader returns normally."""
        result = loader_handoff.run_loader("noninteractive")
        assert (result.returncode) == (0), result.stderr
        names = loader_handoff.stages()
        assert (names[-2:]) == (["ssh-ready", "complete"])
        assert (names.count("complete")) == (1)
        assert not ((loader_handoff.root / "shell.json").exists())
        assert len(loader_handoff.commands()) == 2
        assert loader_handoff.commands()[1] == (
            "set -e\n"
            "od -An -tx1 /proc/device-tree/fplinux-session/fplinux,features\n"
            "od -An -tx1 /proc/device-tree/fplinux-session/fplinux,boot-purpose"
        )
        assert ("No interactive terminal is attached") in (result.stdout)
        assert (
            len(list(loader_handoff.root.glob("runtime/fplinux/sessions/*/client_ed25519")))
        ) == (1)

    @pytest.mark.parametrize(
        "mode",
        ["authentication-failure", "identity-failure"],
        ids=["authentication-failure", "identity-failure"],
    )
    def test_unverified_identity_never_completes_or_opens_shell(
        self, loader_handoff: LoaderHandoff, mode: str
    ) -> None:
        """Authentication or kernel identity failure cannot become a successful load."""
        result = loader_handoff.run_loader(mode)
        assert (result.returncode) == (1), result.stderr
        stages = loader_handoff.stages()
        assert stages[-1] == "linux-usb"
        assert "complete" not in stages
        assert "ssh-ready" not in stages
        assert not ((loader_handoff.root / "shell.json").exists())
        commands = loader_handoff.commands()
        if mode == "authentication-failure":
            assert commands == []
        else:
            assert len(commands) == 1
            assert commands[0].startswith("uname -r && ")
