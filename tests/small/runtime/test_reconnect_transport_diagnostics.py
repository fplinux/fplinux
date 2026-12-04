# SPDX-License-Identifier: GPL-2.0-only
"""Reconnect observations and enrolled-card authentication at the transport boundary."""

from __future__ import annotations

import copy
import subprocess
from functools import partial
from pathlib import Path
from typing import Any
from unittest.mock import Mock

import pytest
from fplinux_cli.runtime import workflow
from fplinux_cli.runtime.connection import ReconnectFailure, ReconnectObservation, ReconnectTimeout
from fplinux_cli.runtime.events import RunLog
from fplinux_cli.runtime.ssh import transport as linux
from fplinux_cli.runtime.windows import transport as windows

from tests.windows_host_support import StubWindowsHost, endpoint_session, endpoint_snapshot


class Clock:
    """Advance the deadline deterministically without waiting."""

    def __init__(self) -> None:
        """Start the simulated clock at zero."""
        self.now = 0.0

    def monotonic(self) -> float:
        """Advance time between bounded operations."""
        self.now += 0.1
        return self.now

    def sleep(self, seconds: float) -> None:
        """Advance time instead of waiting."""
        self.now += seconds


@pytest.mark.parametrize(
    ("devices", "interface", "ready", "expected"),
    [
        ([], None, False, ReconnectObservation.USB_ABSENT),
        ([Path("usb")], None, False, ReconnectObservation.NETWORK_NOT_READY),
        ([Path("usb")], "ncm0", True, ReconnectObservation.SSH_NOT_AUTHENTICATED),
    ],
)
def test_linux_saved_reconnect_reports_observed_endpoint(
    monkeypatch: pytest.MonkeyPatch,
    devices: list[Path],
    interface: str | None,
    *,
    ready: bool,
    expected: ReconnectObservation,
) -> None:
    monkeypatch.setattr(linux, "time", Clock())
    monkeypatch.setattr(linux, "validate_session", lambda session: session)
    monkeypatch.setattr(linux, "_usb_devices", Mock(return_value=devices))
    monkeypatch.setattr(linux, "_ncm_interface", Mock(return_value=interface))
    monkeypatch.setattr(linux, "_network_ready", Mock(return_value=ready))
    monkeypatch.setattr(linux, "ssh_argv", Mock(return_value=["ssh"]))
    monkeypatch.setattr(
        subprocess, "run", Mock(return_value=subprocess.CompletedProcess([], 255, "", ""))
    )
    with pytest.raises(ReconnectTimeout) as error:
        linux.reacquire_bound_session(
            {"host_mac": "mac", "wait_seconds": 2}, expected_device_identity=None
        )
    assert error.value.observation == expected


def test_linux_reconnect_retains_latest_observation_without_a_final_rescan(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    monkeypatch.setattr(linux, "time", Clock())
    monkeypatch.setattr(linux, "validate_session", lambda session: session)
    probes = Mock(side_effect=[[], [Path("usb")], [Path("usb")], [Path("usb")]])
    monkeypatch.setattr(linux, "_usb_devices", probes)
    monkeypatch.setattr(linux, "_ncm_interface", Mock(return_value=None))
    with pytest.raises(ReconnectTimeout) as error:
        linux.reacquire_bound_session(
            {"host_mac": "mac", "wait_seconds": 1}, expected_device_identity=None
        )
    assert error.value.observation == ReconnectObservation.NETWORK_NOT_READY
    assert probes.call_count == 2


@pytest.mark.parametrize(
    ("usb_present", "ready", "expected"),
    [
        (False, False, ReconnectObservation.USB_ABSENT),
        (True, False, ReconnectObservation.NETWORK_NOT_READY),
        (True, True, ReconnectObservation.SSH_NOT_AUTHENTICATED),
    ],
)
def test_windows_saved_reconnect_reports_observed_endpoint(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    *,
    usb_present: bool,
    ready: bool,
    expected: ReconnectObservation,
) -> None:
    session = endpoint_session(tmp_path / "session")
    session["device_identity"] = "identity"
    snapshot = endpoint_snapshot()
    if not ready:
        snapshot["adapters"] = []
    host = StubWindowsHost(snapshot)
    monkeypatch.setattr(host, "network_snapshot", Mock(return_value=snapshot))
    root = f"USB\\VID_0525&PID_A4A6\\{session['usb_serial']}"
    monkeypatch.setattr(
        host, "ps", Mock(return_value={"devices": [{"id": root}] if usb_present else []})
    )
    transport = windows.WindowsTransport(host, {"ssh": Path("ssh")}, wait_seconds=2)
    monkeypatch.setattr(windows, "time", Clock())
    monkeypatch.setattr(
        subprocess, "run", Mock(return_value=subprocess.CompletedProcess([], 255, "", ""))
    )
    with pytest.raises(ReconnectTimeout) as error:
        transport.reacquire_bound_session(session, expected_device_identity="identity")
    assert error.value.observation == expected


@pytest.mark.parametrize("card", [False, True])
def test_windows_expired_usb_probe_keeps_last_observed_state(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, *, card: bool
) -> None:
    session = endpoint_session(tmp_path / "session")
    session["card_access"] = card
    snapshot: dict[str, Any] = {"adapters": [], "routes": []}
    host = StubWindowsHost(snapshot)
    clock = Clock()
    calls = 0

    def network_snapshot(*_args: object, **_kwargs: object) -> dict[str, Any]:
        nonlocal calls
        calls += 1
        if calls == 2:
            clock.now = 2
        return snapshot

    monkeypatch.setattr(host, "network_snapshot", network_snapshot)
    monkeypatch.setattr(host, "ps", Mock(return_value={"devices": []}))
    transport = windows.WindowsTransport(host, {"ssh": Path("ssh")}, wait_seconds=2)
    monkeypatch.setattr(windows, "time", clock)
    reconnect = (
        partial(transport.reacquire_card_session, session)
        if card
        else partial(
            transport.authenticate,
            session,
            expected_device_identity="identity",
            timeout=2,
            scan_host_key=False,
        )
    )
    with pytest.raises(ReconnectTimeout) as error:
        reconnect()
    assert error.value.observation == ReconnectObservation.USB_ABSENT
    assert str(error.value) == "the current phone connection did not reconnect before the deadline"


def test_windows_timeout_after_authentication_does_not_claim_ssh_failed(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = endpoint_session(tmp_path / "session")
    snapshot = endpoint_snapshot()
    host = StubWindowsHost(snapshot)
    clock = Clock()
    calls = 0

    def network_snapshot(*_args: object, **_kwargs: object) -> dict[str, Any]:
        nonlocal calls
        calls += 1
        if calls == 3:
            clock.now = 2
            changed = copy.deepcopy(snapshot)
            changed["adapters"][0]["index"] = 18
            changed["routes"][0]["index"] = 18
            return changed
        return snapshot

    monkeypatch.setattr(host, "network_snapshot", network_snapshot)
    transport = windows.WindowsTransport(host, {"ssh": Path("ssh")}, wait_seconds=2)
    monkeypatch.setattr(windows, "time", clock)
    monkeypatch.setattr(windows, "observed_device_identity", Mock(return_value="identity"))
    monkeypatch.setattr(
        subprocess,
        "run",
        Mock(
            return_value=subprocess.CompletedProcess(
                [], 0, f"{session['session_id']}\nkernel\nrecipe\n", ""
            )
        ),
    )
    with pytest.raises(ReconnectTimeout) as error:
        transport.authenticate(
            session, expected_device_identity="identity", timeout=2, scan_host_key=False
        )
    assert error.value.observation == ReconnectObservation.UNKNOWN


@pytest.mark.parametrize("platform", ["linux", "windows"])
def test_card_reconnect_authenticates_existing_pin_without_replaying_command(
    platform: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    session = endpoint_session(tmp_path / "session")
    session["card_access"] = True
    run = Mock(return_value=subprocess.CompletedProcess([], 0, "", ""))
    if platform == "linux":
        monkeypatch.setattr(linux, "_usb_devices", Mock(return_value=[Path("usb")]))
        monkeypatch.setattr(linux, "_ncm_interface", Mock(return_value="ncm0"))
        monkeypatch.setattr(linux, "_network_ready", Mock(return_value=True))
        monkeypatch.setattr(linux, "_ip_json", Mock(return_value=[{"dev": "ncm0"}]))
        monkeypatch.setattr(linux, "require_enrollment_path", Mock())
        monkeypatch.setattr(linux, "require_tool", lambda name: name)
        monkeypatch.setattr(subprocess, "run", run)
        result = linux.reacquire_card_session(session)
    else:
        host = StubWindowsHost(endpoint_snapshot())
        transport = windows.WindowsTransport(host, {"ssh": Path("ssh")}, wait_seconds=3)
        monkeypatch.setattr(subprocess, "run", run)
        result = transport.reacquire_card_session(session)
    assert result is session
    argv = run.call_args.args[0]
    assert argv[-1] == "true"
    assert any(option.replace('"', "") == "StrictHostKeyChecking=yes" for option in argv)
    assert any(session["known_hosts"] in option for option in argv)


@pytest.mark.parametrize("platform", ["linux", "windows"])
@pytest.mark.parametrize("card", [False, True])
@pytest.mark.parametrize("timeout", [False, True])
def test_failed_reconnect_retains_last_nonempty_probe_stderr(
    platform: str, tmp_path: Path, monkeypatch: pytest.MonkeyPatch, *, card: bool, timeout: bool
) -> None:
    session = endpoint_session(tmp_path / "session")
    session["card_access"] = card
    session["wait_seconds"] = 3
    session["device_identity"] = "identity"
    clock = Clock()
    calls = 0

    def probe(*_args: object, **_kwargs: object) -> subprocess.CompletedProcess[str]:
        nonlocal calls
        calls += 1
        if timeout:
            stderr_bytes = (
                b"first failure"
                if calls == 1
                else b"x" * 9000 + b"last failure"
                if calls == 2
                else b""
            )
            command = ["ssh"]
            raise subprocess.TimeoutExpired(
                command, 1, output=b"remote output", stderr=stderr_bytes
            )
        stderr = "first failure" if calls == 1 else "last failure" if calls == 2 else ""
        return subprocess.CompletedProcess([], 255, "remote output", stderr)

    monkeypatch.setattr(subprocess, "run", probe)
    if platform == "linux":
        monkeypatch.setattr(linux, "time", clock)
        monkeypatch.setattr(linux, "validate_session", lambda value: value)
        monkeypatch.setattr(linux, "_usb_devices", Mock(return_value=[Path("usb")]))
        monkeypatch.setattr(linux, "_ncm_interface", Mock(return_value="ncm0"))
        monkeypatch.setattr(linux, "_network_ready", Mock(return_value=True))
        monkeypatch.setattr(linux, "_ip_json", Mock(return_value=[{"dev": "ncm0"}]))
        monkeypatch.setattr(linux, "require_enrollment_path", Mock())
        monkeypatch.setattr(linux, "ssh_argv", Mock(return_value=["ssh", "probe"]))
        reconnect = (
            partial(linux.reacquire_card_session, session)
            if card
            else partial(linux.reacquire_bound_session, session, expected_device_identity=None)
        )
    else:
        monkeypatch.setattr(windows, "time", clock)
        host = StubWindowsHost(endpoint_snapshot())
        transport = windows.WindowsTransport(host, {"ssh": Path("ssh")}, wait_seconds=3)
        reconnect = (
            partial(transport.reacquire_card_session, session)
            if card
            else partial(transport.reacquire_bound_session, session)
        )
    with pytest.raises(ReconnectTimeout) as error:
        reconnect()
    assert calls >= 3
    assert error.value.observation == ReconnectObservation.SSH_NOT_AUTHENTICATED
    assert (
        error.value.diagnostic
        == ("x" * (8192 - len("last failure")) if timeout else "") + "last failure"
    )
    assert "failure" not in str(error.value)
    assert "remote output" not in error.value.diagnostic


@pytest.mark.parametrize("timed_out", [False, True])
def test_linux_later_identity_probe_failure_is_private(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
    *,
    timed_out: bool,
) -> None:
    session = {"wait_seconds": 3}
    monkeypatch.setattr(linux, "time", Clock())
    monkeypatch.setattr(linux, "validate_session", lambda value: value)
    monkeypatch.setattr(
        linux, "_wait_for_authenticated_endpoint", lambda *_args, **_kwargs: session
    )

    def identity_probe(*_args: object, **_kwargs: object) -> subprocess.CompletedProcess[str]:
        if timed_out:
            command = ["ssh"]
            raise subprocess.TimeoutExpired(
                command, 1, output=b"secret stdout", stderr=b"private stderr"
            )
        return subprocess.CompletedProcess([], 255, "secret stdout", "private stderr")

    monkeypatch.setattr(linux, "run_remote", identity_probe)
    with pytest.raises(ReconnectFailure) as error:
        linux.reacquire_bound_session(session, expected_device_identity="9" * 64)
    assert error.value.observation == ReconnectObservation.UNKNOWN
    assert error.value.diagnostic == "private stderr"
    assert ("deadline" in str(error.value)) is timed_out
    assert "private stderr" not in str(error.value)
    log = RunLog(tmp_path, protect=lambda _path: None)
    try:
        workflow.report_runtime_error(error.value, log)
        journal = log.path.read_text()
        assert journal.count("private stderr") == 1
        assert "secret stdout" not in journal
        assert "private stderr" not in capsys.readouterr().err
    finally:
        log.close("failed")


@pytest.mark.parametrize("route", [{"dev": "eth0"}, {"dev": "ncm0", "gateway": "10.23.45.3"}])
def test_linux_card_reconnect_rejects_non_card_route_before_ssh(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, route: dict[str, str]
) -> None:
    session = endpoint_session(tmp_path / "session")
    session["card_access"] = True
    monkeypatch.setattr(linux, "_usb_devices", Mock(return_value=[Path("usb")]))
    monkeypatch.setattr(linux, "_ncm_interface", Mock(return_value="ncm0"))
    monkeypatch.setattr(linux, "_network_ready", Mock(return_value=True))
    route_lookup = Mock(return_value=[route])
    monkeypatch.setattr(linux, "_ip_json", route_lookup)
    monkeypatch.setattr(linux, "require_enrollment_path", Mock())
    run = Mock()
    monkeypatch.setattr(subprocess, "run", run)
    with pytest.raises(SystemExit, match="does not use its USB-NCM interface"):
        linux.reacquire_card_session(session)
    route_lookup.assert_called_once_with(["route", "get", "10.23.45.2", "from", "10.23.45.1"])
    run.assert_not_called()
