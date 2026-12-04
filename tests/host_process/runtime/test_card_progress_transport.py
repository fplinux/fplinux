# SPDX-License-Identifier: GPL-2.0-only
"""Live writer progress through a real SSH input process boundary."""

from __future__ import annotations

import os
import threading
from shutil import copyfile
from typing import TYPE_CHECKING, Any
from unittest.mock import Mock

import pytest
from fplinux_cli.runtime.ssh import transport
from fplinux_cli.runtime.windows.host import WindowsHost
from fplinux_cli.runtime.windows.transport import WindowsTransport

from tests import ROOT

if TYPE_CHECKING:
    from collections.abc import Callable
    from pathlib import Path
    from typing import IO


@pytest.fixture
def peer(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Callable[[str], dict[str, Any]]:
    executable = tmp_path / "ssh"
    copyfile(ROOT / "tests/fixtures/ssh_transport/card-progress-peer.sh", executable)
    executable.chmod(0o700)
    monkeypatch.setattr(transport, "validate_session", lambda session: session)
    monkeypatch.setattr(
        transport,
        "ssh_argv",
        lambda session, _command: [str(executable), session["mode"], str(tmp_path / "pid")],
    )
    return lambda mode: {"mode": mode}


def test_writer_progress_arrives_before_input_and_preserves_both_streams(
    peer: Callable[[str], dict[str, Any]],
) -> None:
    observed = threading.Event()
    updates: list[tuple[str, int | None, int | None]] = []

    def progress(stage: str, completed: int | None, total: int | None) -> None:
        updates.append((stage, completed, total))
        observed.set()

    def write(stream: IO[bytes]) -> None:
        assert observed.wait(5), "writer progress did not arrive before input"
        stream.write(b"payload\n")

    result = transport.send_remote(peer("success"), "write card", write, progress=progress)
    assert result.returncode == 0
    assert result.stdout == "writer-result\n"
    assert updates == [("card-writing", 1048576, 4194304), ("card-syncing", None, None)]
    assert result.stderr.count("raw diagnostic: this must remain in the log\n") == 3000
    assert "FPLINUX_CARD_PROGRESS card-writing 5 4\n" in result.stderr
    assert "FPLINUX_CARD_PROGRESS card-writing 1048576 4194304\n" in result.stderr


def test_interruption_stops_the_owned_writer(
    peer: Callable[[str], dict[str, Any]], tmp_path: Path
) -> None:
    observed = threading.Event()

    def progress(_stage: str, _completed: int | None, _total: int | None) -> None:
        observed.set()

    def interrupt(_stream: IO[bytes]) -> None:
        assert observed.wait(5), "writer did not start"
        raise KeyboardInterrupt

    with pytest.raises(KeyboardInterrupt):
        transport.send_remote(peer("interrupt"), "write card", interrupt, progress=progress)
    pid = int((tmp_path / "pid").read_text())
    with pytest.raises(ProcessLookupError):
        os.kill(pid, 0)


def test_callback_failure_stops_writer_and_preserves_the_error(
    peer: Callable[[str], dict[str, Any]], tmp_path: Path
) -> None:
    observed = threading.Event()

    def progress(_stage: str, _completed: int | None, _total: int | None) -> None:
        observed.set()
        message = "progress consumer stopped"
        raise ValueError(message)

    def write(_stream: IO[bytes]) -> None:
        assert observed.wait(5), "writer did not start"

    with pytest.raises(ValueError, match="progress consumer stopped"):
        transport.send_remote(peer("interrupt"), "write card", write, progress=progress)
    pid = int((tmp_path / "pid").read_text())
    with pytest.raises(ProcessLookupError):
        os.kill(pid, 0)


def test_rejected_input_returns_writer_failure_and_diagnostics(
    peer: Callable[[str], dict[str, Any]],
) -> None:
    observed = threading.Event()

    def progress(_stage: str, _completed: int | None, _total: int | None) -> None:
        observed.set()

    def write(stream: IO[bytes]) -> None:
        assert observed.wait(5), "writer did not start"
        while True:
            stream.write(b"x" * 65536)

    result = transport.send_remote(peer("reject"), "write card", write, progress=progress)
    assert result.returncode == 7
    assert result.stdout == "writer-rejected\n"
    assert "writer refused input\n" in result.stderr


def test_windows_transport_forwards_live_writer_progress(
    peer: Callable[[str], dict[str, Any]], tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = peer("success")
    windows = WindowsTransport(Mock(spec=WindowsHost), {}, wait_seconds=5)
    monkeypatch.setattr(windows, "_require_bound", lambda _session: None)
    monkeypatch.setattr(
        windows,
        "_ssh_arguments",
        lambda selected, _command: [
            str(tmp_path / "ssh"),
            selected["mode"],
            str(tmp_path / "pid"),
        ],
    )
    observed = threading.Event()
    updates: list[tuple[str, int | None, int | None]] = []

    def progress(stage: str, completed: int | None, total: int | None) -> None:
        updates.append((stage, completed, total))
        observed.set()

    def write(stream: IO[bytes]) -> None:
        assert observed.wait(5), "writer progress did not arrive before input"
        stream.write(b"payload\n")

    result = windows.send_remote(session, "write card", write, progress=progress)
    assert result.returncode == 0
    assert result.stdout == "writer-result\n"
    assert updates == [("card-writing", 1048576, 4194304), ("card-syncing", None, None)]
