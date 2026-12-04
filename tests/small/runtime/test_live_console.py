# SPDX-License-Identifier: GPL-2.0-only
"""Selection and remote-action policy for retained phone connections."""

from __future__ import annotations

import json
import subprocess
from pathlib import Path
from types import SimpleNamespace
from typing import Any

import pytest
from fplinux_cli.runtime import boot, live, operations
from fplinux_cli.runtime.bundle import ValidatedBundle
from fplinux_cli.runtime.connection import ConnectionLostError
from fplinux_cli.runtime.operations import (
    FileTransfer,
    LiveRequest,
    SelectedConnection,
    execute_operation,
)
from fplinux_cli.runtime.ssh import transport as ssh_transport
from fplinux_cli.runtime.state import exclusive_lock

from tests.ssh_transport_support import create_ready_session


class Phone:
    """Controlled USB and SSH boundary for a saved session."""

    def __init__(self, *, present: bool = True) -> None:
        """Choose whether this saved USB endpoint is present."""
        self.present = present
        self.authenticated: list[str | None] = []
        self.commands: list[str] = []
        self.shells = 0

    def usb_present(self, _session: dict[str, Any]) -> bool:
        """Expose the controlled USB state."""
        return self.present

    def reacquire_bound_session(
        self, session: dict[str, Any], *, expected_device_identity: str | None
    ) -> dict[str, Any]:
        """Retain the identity used to authenticate the selected session."""
        self.authenticated.append(expected_device_identity)
        return session

    def run_remote(
        self, _session: dict[str, Any], command: str, **_options: object
    ) -> subprocess.CompletedProcess[str]:
        """Return metadata and simulate a failed one-shot action."""
        self.commands.append(command)
        if command.startswith("uname -r;"):
            return subprocess.CompletedProcess(command, 0, "6.18.42-old\nold-build\n", "")
        return subprocess.CompletedProcess(command, 255)

    def run_shell(self, _session: dict[str, Any]) -> int:
        """Simulate one USB interruption followed by a normal shell exit."""
        self.shells += 1
        if self.shells == 1:
            raise ConnectionLostError
        return 0


def test_select_connection_uses_only_connected_usb_and_rejects_ambiguity() -> None:
    disconnected, connected, other = Phone(present=False), Phone(), Phone()
    first = (disconnected, {"target": "old-phone"})
    second = (connected, {"target": "phone"})
    third = (other, {"target": "other"})

    assert live.select_connection([first, second]) == second
    with pytest.raises(SystemExit, match="No known live phone"):
        live.select_connection([first])
    with pytest.raises(SystemExit, match="other, phone"):
        live.select_connection([first, second, third])


def test_diagnostic_reconnect_rejects_another_ram_session(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = create_ready_session(tmp_path / "session")
    monkeypatch.setattr(ssh_transport, "_usb_devices", lambda *_args, **_kwargs: [Path("/usb")])
    monkeypatch.setattr(ssh_transport, "_ncm_interface", lambda *_args: "usb0")
    monkeypatch.setattr(ssh_transport, "_network_ready", lambda *_args: True)
    monkeypatch.setattr(ssh_transport, "ssh_argv", lambda *_args, **_kwargs: ["ssh"])
    monkeypatch.setattr(
        subprocess,
        "run",
        lambda *_args, **_kwargs: subprocess.CompletedProcess([], 0, "different-session\n", ""),
    )

    with pytest.raises(SystemExit, match="different RAM session identity"):
        ssh_transport.reacquire_bound_session(session, expected_device_identity=None)


def test_diagnostic_command_runs_once_and_reports_actual_build(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    phone = Phone()
    result = live.console_connection(
        (phone, {"target": "phone"}),
        tmp_path / "data",
        tmp_path / "logs",
        admitted=None,
        exec_command="printf sent",
    )

    assert result == 255
    assert phone.authenticated == [None]
    assert phone.commands == [
        "uname -r; sed -n 's/^BUILD_ID=//p' /etc/os-release",
        "printf sent",
    ]
    output = capsys.readouterr()
    assert output.out == ""
    assert "phone; kernel: 6.18.42-old; BUILD_ID: old-build" in output.err
    run_dir = next((tmp_path / "logs").iterdir())
    assert json.loads((run_dir / "run.json").read_text())["status"] == "failed"


@pytest.mark.parametrize("returncode", [129, 130, 143])
@pytest.mark.parametrize("action", ["exec", "shell"])
def test_remote_signal_status_is_not_reported_as_host_cancellation(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, returncode: int, action: str
) -> None:
    phone = Phone()
    if action == "exec":
        original_run = phone.run_remote

        def run_remote(
            session: dict[str, Any], command: str, **options: object
        ) -> subprocess.CompletedProcess[str]:
            if command.startswith("uname -r;"):
                return original_run(session, command, **options)
            return subprocess.CompletedProcess(command, returncode)

        monkeypatch.setattr(phone, "run_remote", run_remote)
    else:
        monkeypatch.setattr(phone, "run_shell", lambda _session: returncode)
    result = live.console_connection(
        (phone, {"target": "phone"}),
        tmp_path / "data",
        tmp_path / "logs",
        admitted=None,
        exec_command="false" if action == "exec" else None,
    )

    assert result == returncode
    run_dir = next((tmp_path / "logs").iterdir())
    assert json.loads((run_dir / "run.json").read_text())["status"] == "failed"
    assert "Cancelled." not in (run_dir / "runtime.log").read_text()


def test_local_interrupt_is_reported_as_cancellation(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    phone = Phone()

    def interrupt(_session: dict[str, Any]) -> int:
        raise KeyboardInterrupt

    monkeypatch.setattr(phone, "run_shell", interrupt)
    assert (
        live.console_connection(
            (phone, {"target": "phone"}), tmp_path / "data", tmp_path / "logs", admitted=None
        )
        == 130
    )
    run_dir = next((tmp_path / "logs").iterdir())
    assert json.loads((run_dir / "run.json").read_text())["status"] == "interrupted"
    assert "Cancelled." in (run_dir / "runtime.log").read_text()


def test_shell_requires_launcher_lock_but_one_shot_command_does_not(tmp_path: Path) -> None:
    data = tmp_path / "data"
    data.mkdir(mode=0o700)
    phone = Phone()
    connection = (phone, {"target": "phone"})
    with exclusive_lock(data / ".launcher.lock", message="already open"):
        shell_status = live.console_connection(
            connection, data, tmp_path / "shell-logs", admitted=None
        )
        command_status = live.console_connection(
            connection, data, tmp_path / "command-logs", admitted=None, exec_command="false"
        )

    assert shell_status == 1
    assert command_status == 255
    assert phone.shells == 0
    assert phone.authenticated == [None]


def test_programmatic_transfer_uses_the_authenticated_selected_session(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    phone = Phone()
    session = {"target": "phone"}
    local = tmp_path / "download with spaces.bin"

    def pull(binding: dict[str, Any], remote: str, destination: str) -> None:
        assert phone.authenticated == [None]
        assert binding is session
        assert remote == "/phone/source.bin"
        Path(destination).write_bytes(b"selected file")

    monkeypatch.setattr(phone, "pull", pull, raising=False)
    request = LiveRequest(
        allow_other_build=True,
        transfer=FileTransfer(direction="pull", local=local, remote="/phone/source.bin"),
    )
    paths = SelectedConnection((phone, session), tmp_path / "data", tmp_path / "logs", None)

    assert execute_operation(request, paths) == 0
    assert local.read_bytes() == b"selected file"
    assert phone.shells == 0


def test_unqualified_windows_console_transfer_is_rejected_before_authentication(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    monkeypatch.setattr(operations, "os", SimpleNamespace(name="nt"))
    phone = Phone()
    local = tmp_path / "download.bin"
    paths = SelectedConnection(
        (phone, {"target": "phone"}), tmp_path / "data", tmp_path / "logs", None
    )
    request = LiveRequest(
        allow_other_build=True,
        transfer=FileTransfer(direction="pull", local=local, remote="/phone/source.bin"),
    )

    assert execute_operation(request, paths) == 1
    assert "File transfer is available from a Linux host" in capsys.readouterr().err
    assert phone.authenticated == []
    assert not local.exists()


def test_archive_manifest_read_error_is_reported_without_traceback(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    monkeypatch.setattr(live, "host_preflight", lambda: None)

    def unreadable(_path: Path) -> dict[str, Any]:
        message = "manifest unavailable: /private/bundle sha256=secret"
        raise OSError(message)

    monkeypatch.setattr(live, "load_runtime_manifest", unreadable)
    result = live.console_bundle(tmp_path, tmp_path / "data", tmp_path / "logs")

    assert result == 1
    output = capsys.readouterr()
    assert "Could not prepare or verify the selected runtime" in output.err
    assert "/private/bundle" not in output.err
    assert "sha256=secret" not in output.err
    assert "Traceback" not in output.err
    run_dir = next((tmp_path / "logs").iterdir())
    assert (
        "manifest unavailable: /private/bundle sha256=secret"
        in (run_dir / "runtime.log").read_text()
    )
    assert json.loads((run_dir / "run.json").read_text())["status"] == "failed"
    assert not (tmp_path / "runtime.log").exists()


def test_strict_console_reports_rejected_build_without_running_any_remote_command(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    phone = Phone()
    admitted = ValidatedBundle(
        tmp_path,
        {
            "target": "phone",
            "device_data": None,
            "identity": {"target": {"display_name": "Phone"}},
            "release_id": "123456789abc",
        },
        "a" * 64,
        "b" * 64,
        None,
    )
    monkeypatch.setattr(live, "_prepared_identity", lambda *_args: (None, 15))

    def reject(*_args: object, **_kwargs: object) -> None:
        message = "different build"
        raise SystemExit(message)

    monkeypatch.setattr(boot, "reconnect_saved_connection", reject)
    result = live.console_connection(
        (phone, {"target": "phone"}),
        tmp_path / "data",
        tmp_path / "logs",
        admitted=admitted,
        exec_command="printf sent",
    )

    assert result == 1
    assert "FPLinux: different build" in capsys.readouterr().err
    assert phone.commands == []


def test_strict_shell_rechecks_source_and_phone_data_before_replug(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    phone = Phone()
    admitted = ValidatedBundle(
        tmp_path,
        {
            "target": "phone",
            "device_data": None,
            "identity": {"target": {"display_name": "Phone"}},
            "release_id": "123456789abc",
        },
        "a" * 64,
        "b" * 64,
        None,
    )
    identities = iter([("old-data", 15), ("changed-data", 15)])
    revalidations: list[str] = []
    monkeypatch.setattr(live, "_prepared_identity", lambda *_args: next(identities))
    monkeypatch.setattr(
        boot, "reconnect_saved_connection", lambda _admitted, connection, **_kwargs: connection
    )
    result = live.console_connection(
        (phone, {"target": "phone"}),
        tmp_path / "data",
        tmp_path / "logs",
        admitted=admitted,
        revalidate=lambda: revalidations.append("checked"),
    )

    assert result == 1
    assert revalidations == ["checked", "checked"]
    assert phone.shells == 1
    assert phone.commands == ["uname -r; sed -n 's/^BUILD_ID=//p' /etc/os-release"]


@pytest.mark.parametrize(
    ("powered_status", "usb_present"),
    [
        (0, True),
        (0, False),
        (255, False),
    ],
    ids=["usb-still-present", "usb-gone", "lost-poweroff-reply"],
)
def test_shutdown_reports_the_read_only_receipt_poweroff_reply_and_usb_observation(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
    *,
    powered_status: int,
    usb_present: bool,
) -> None:
    phone = Phone(present=usb_present)
    admitted = ValidatedBundle(
        tmp_path,
        {
            "target": "phone",
            "profile": "microsd-uboot",
            "release_id": "012345abcdef",
            "identity": {"target": {"display_name": "Phone"}},
        },
        "a" * 64,
        "b" * 64,
        None,
    )
    monkeypatch.setattr(live, "_prepared_identity", lambda *_args: (None, 0))
    metadata = (
        "uname -r; sed -n 's/^BUILD_ID=//p' /etc/os-release"
        " && /usr/libexec/fplinux/card-boot inspect"
    )
    prepare = "/usr/libexec/fplinux/microsd-grow prepare-poweroff"
    request = "/usr/libexec/fplinux/microsd-grow poweroff"
    replies = {
        metadata: (0, "6.18.42-card\n012345abcdef\nslot=b\n"),
        prepare: (0, "readonly /run/fplinux-card\n"),
        request: (powered_status, ""),
    }

    def run_remote(
        session: dict[str, Any], command: str, **_options: object
    ) -> subprocess.CompletedProcess[str]:
        assert session["generation"] == admitted.generation
        assert phone.authenticated == [None, admitted.device_identity]
        phone.commands.append(command)
        status, output = replies[command]
        return subprocess.CompletedProcess(command, status, output, "")

    monkeypatch.setattr(phone, "run_remote", run_remote)
    status = live.console_connection(
        (phone, {"target": "phone", "generation": "a" * 64, "prepared_data_sha256": None}),
        tmp_path / "data",
        tmp_path / "logs",
        admitted=admitted,
        shutdown=True,
    )

    diagnostics = capsys.readouterr().err
    observation = "still detected" if usb_present else "no longer detected"
    assert "confirmed read-only at /run/fplinux-card." in diagnostics
    assert f"USB connection is {observation}." in diagnostics
    assert ("accepted the power-off request" in diagnostics) is (powered_status == 0)
    assert ("SSH could not confirm" in diagnostics) is (powered_status == 255)
    assert status == (0 if powered_status == 0 else 1)
    assert phone.commands == [metadata, prepare, request]


@pytest.mark.parametrize(
    ("returncode", "receipt", "detail"),
    [
        (1, "", "Cannot remount the system card read-only"),
        (0, "readonly /\n", "did not confirm a synchronized, read-only system card"),
        (
            0,
            "readonly /run/fplinux-card\nunexpected extra record\n",
            "did not confirm a synchronized, read-only system card",
        ),
    ],
    ids=["busy-card", "wrong-mountpoint", "extra-output"],
)
def test_shutdown_never_requests_poweroff_without_the_expected_read_only_receipt(  # noqa: PLR0913 -- fixtures and transport responses.
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
    *,
    returncode: int,
    receipt: str,
    detail: str,
) -> None:
    phone = Phone()
    admitted = ValidatedBundle(
        tmp_path,
        {
            "target": "phone",
            "profile": "microsd-uboot",
            "release_id": "012345abcdef",
            "identity": {"target": {"display_name": "Phone"}},
        },
        "a" * 64,
        "b" * 64,
        None,
    )
    prepare = "/usr/libexec/fplinux/microsd-grow prepare-poweroff"

    def run_remote(
        _session: dict[str, Any], command: str, **_options: object
    ) -> subprocess.CompletedProcess[str]:
        if command.startswith("uname -r;"):
            return subprocess.CompletedProcess(
                command, 0, "6.18.42-card\n012345abcdef\nslot=b\n", ""
            )
        assert command == prepare
        return subprocess.CompletedProcess(
            command, returncode, receipt, detail if returncode else ""
        )

    monkeypatch.setattr(phone, "run_remote", run_remote)
    status = live.console_connection(
        (phone, {"target": "phone", "generation": "a" * 64, "prepared_data_sha256": None}),
        tmp_path / "data",
        tmp_path / "logs",
        admitted=admitted,
        shutdown=True,
    )

    assert status == 1
    diagnostics = capsys.readouterr().err
    assert detail in diagnostics
    assert "confirmed read-only" not in diagnostics


@pytest.mark.parametrize(
    ("profile", "expected"),
    [
        pytest.param(None, "requires a selected microSD system build", id="ram"),
        pytest.param("microsd-root", "requires a selected microSD system build", id="removed"),
        pytest.param("microsd-uboot", "different build", id="wrong-generation"),
    ],
)
def test_shutdown_rejects_an_unsupported_or_mismatched_build_before_remote_commands(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
    profile: str | None,
    expected: str,
) -> None:
    phone = Phone()
    admitted = ValidatedBundle(
        tmp_path,
        {
            "target": "phone",
            "profile": profile,
            "release_id": "012345abcdef",
            "identity": {"target": {"display_name": "Phone"}},
        },
        "a" * 64,
        "b" * 64,
        None,
    )
    monkeypatch.setattr(live, "_prepared_identity", lambda *_args: (None, 0))
    status = live.console_connection(
        (phone, {"target": "phone", "generation": "c" * 64, "prepared_data_sha256": None}),
        tmp_path / "data",
        tmp_path / "logs",
        admitted=admitted,
        shutdown=True,
    )

    assert status == 1
    assert not phone.commands
    assert expected in capsys.readouterr().err
