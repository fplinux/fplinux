# SPDX-License-Identifier: GPL-2.0-only
"""Exercise Windows warm-boot USB selection against controlled discovery responses."""

from __future__ import annotations

import json
import subprocess
from types import SimpleNamespace
from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli.runtime.events import LoaderTimeout
from fplinux_cli.runtime.windows import transport as windows_transport
from fplinux_cli.runtime.windows.host import exact_usb_devices

from tests.boot_identity import IDENTITY_12
from tests.windows_host_support import StubWindowsHost, endpoint_session, endpoint_snapshot

if TYPE_CHECKING:
    from collections.abc import Callable
    from pathlib import Path

_PORT = "PCIROOT(0)#PCI(1400)#USBROOT(0)#USB(3)#USB(2)"
_OTHER_PORT = "PCIROOT(0)#PCI(1A00)#USBROOT(0)#USB(3)#USB(2)"
_ACPI_ALIAS = "ACPI(_SB_)#ACPI(PCI0)#ACPI(XHC_)#ACPI(RHUB)#ACPI(HS03)#USB(2)"


class UsbLocationHost(StubWindowsHost):
    """Return location properties only when the native command requests them."""

    def ps(
        self,
        script: str,
        *arguments: str,
        timeout: float = 20,
        cancelled: Callable[[], bool] | None = None,
    ) -> dict[str, Any]:
        """Return the controlled PnP snapshot for a location-aware query."""
        del timeout, cancelled
        assert script in {"devices.ps1", "network.ps1"}
        assert "-LocationInfo" in arguments
        return self.snapshot


@pytest.mark.parametrize("card_access", [False, True], ids=["ram", "enrolled-card"])
def test_phone_session_resolves_the_full_path_of_its_present_root(
    tmp_path: Path, *, card_access: bool
) -> None:
    session = endpoint_session(tmp_path / "session")
    if card_access:
        session["card_access"] = True
        del session["host_mac"]
    snapshot = {
        "devices": [
            {"id": "USB\\VID_0525&PID_A4A6\\another-phone", "location_paths": [_OTHER_PORT]},
            {
                "id": f"usb\\vid_0525&pid_a4a6&rev_0100\\{session['usb_serial'].upper()}",
                "location_paths": [_ACPI_ALIAS, _PORT.lower()],
            },
            {"id": f"USB\\VID_0525&PID_A4A6&MI_00\\{session['usb_serial']}"},
        ],
    }
    transport = windows_transport.WindowsTransport(UsbLocationHost(snapshot), {}, wait_seconds=3)

    assert transport.require_usb_port(session) == _PORT


@pytest.mark.parametrize(
    "paths",
    [[_ACPI_ALIAS], [_PORT, _OTHER_PORT]],
    ids=["only-alias", "ambiguous-ports"],
)
def test_ram_session_rejects_a_root_without_a_unique_physical_port(
    tmp_path: Path, paths: list[str]
) -> None:
    session = endpoint_session(tmp_path / "session")
    snapshot = {
        "devices": [
            {
                "id": f"USB\\VID_0525&PID_A4A6\\{session['usb_serial']}",
                "location_paths": paths,
            },
        ],
    }
    transport = windows_transport.WindowsTransport(UsbLocationHost(snapshot), {}, wait_seconds=3)

    with pytest.raises(SystemExit, match="Cannot identify a unique physical USB port"):
        transport.require_usb_port(session)


def test_bootrom_presence_and_driver_probe_stay_on_the_selected_full_path() -> None:
    selected = "USB\\VID_1782&PID_4D00\\selected"
    snapshot = {
        "devices": [
            {"id": selected, "location_paths": [_PORT.lower()], "problem_code": 0},
            {
                "id": "USB\\VID_1782&PID_4D00\\another-controller",
                "location_paths": [_OTHER_PORT],
                "problem_code": 28,
            },
            {
                "id": "USB\\VID_1782&PID_4D00\\downstream",
                "location_paths": [f"{_PORT}#USB(1)"],
                "problem_code": 28,
            },
            {"id": "USB\\VID_1782&PID_4D00\\unknown", "problem_code": 28},
            {
                "id": "USB\\VID_1782&PID_4D00&MI_00\\interface",
                "location_paths": [_PORT],
                "problem_code": 28,
            },
        ],
    }
    host = UsbLocationHost(snapshot)

    locations = host.usb_locations(0x1782, 0x4D00)
    assert exact_usb_devices(locations, 0x1782, 0x4D00, location=_PORT) == [selected]
    assert not host.bootrom_driver_missing(0x1782, 0x4D00, location=_PORT)
    snapshot["devices"][0]["problem_code"] = 28
    assert host.bootrom_driver_missing(0x1782, 0x4D00, location=_PORT)


@pytest.mark.parametrize("port_change", ["none", "before-ssh", "after-ssh"])
def test_warm_rndis_authentication_requires_the_physical_port_through_publication(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, port_change: str
) -> None:
    directory = tmp_path / "session"
    session = endpoint_session(directory)
    session["status"] = "prepared"
    snapshot = endpoint_snapshot()
    adapter = snapshot["adapters"][0]
    adapter["location_paths"] = [_OTHER_PORT if port_change == "before-ssh" else _PORT.lower()]
    tools = {"ssh": tmp_path / "ssh.exe"}
    transport = windows_transport.WindowsTransport(
        UsbLocationHost(snapshot), tools, wait_seconds=3
    )
    events: list[str] = []
    ssh_commands: list[str] = []
    clock = 0.0

    def advance(delay: float) -> None:
        nonlocal clock
        clock += delay

    def ssh(argv: list[str], **_: object) -> subprocess.CompletedProcess[str]:
        assert argv[0] == str(tools["ssh"])
        ssh_commands.append(argv[-1])
        if port_change == "after-ssh":
            adapter["location_paths"] = [_OTHER_PORT]
        stdout = f"{session['session_id']}\n6.12.0-fplinux-1212121212121212\n{'12' * 32}\n"
        return subprocess.CompletedProcess(argv, 0, stdout, "")

    monkeypatch.setattr(
        windows_transport, "time", SimpleNamespace(monotonic=lambda: clock, sleep=advance)
    )
    monkeypatch.setattr(windows_transport.subprocess, "run", ssh)

    def authenticate() -> None:
        transport.authenticate(
            session,
            expected_device_identity=IDENTITY_12,
            timeout=1,
            scan_host_key=False,
            events=events.append,
            usb_location=_PORT,
        )

    state = directory / "session.json"
    if port_change == "none":
        authenticate()
        assert json.loads(state.read_text())["status"] == "ready"
    else:
        with pytest.raises(LoaderTimeout, match="selected physical USB port"):
            authenticate()
        assert not state.exists()
    assert len(ssh_commands) == (0 if port_change == "before-ssh" else 1)
    assert events == ([] if port_change == "before-ssh" else ["linux-usb", "linux-network"])
