# SPDX-License-Identifier: GPL-2.0-only
"""Check warm boot across controlled Windows USB and SSH boundaries."""

from __future__ import annotations

import subprocess
from dataclasses import replace
from pathlib import Path
from typing import TYPE_CHECKING, Any, override

import pytest
from fplinux_cli.runtime.windows import boot, transport

from tests.windows_host_support import (
    StubWindowsHost,
    admitted_windows,
    archive_files,
    endpoint_session,
)

if TYPE_CHECKING:
    from collections.abc import Callable


@pytest.mark.parametrize("same_boot", [False, True], ids=["new-boot", "old-boot"])
def test_windows_warm_boot_binds_both_loaders_and_the_new_session(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, *, same_boot: bool
) -> None:
    """Load the warm FDL1 only on the old session's port and prove the restart."""
    root = tmp_path / "archive"
    root.mkdir()
    archived = admitted_windows(archive_files(root))
    warm = root / "assets/warm.bin"
    warm.write_bytes(b"warm DDR loader")
    bundle = replace(
        archived,
        runtime={
            **archived.runtime,
            "assets": {**archived.runtime["assets"], "warm-fdl1": "assets/warm.bin"},
        },
    )
    session = endpoint_session(tmp_path / "session/prepared")
    image = Path(session["directory"]) / "image.bin"
    image.write_bytes(b"new personalized image")
    session["image"] = str(image)
    session["status"] = "prepared"
    capsule = tmp_path / "device-data.cpio"
    capsule.write_bytes(b"RAM device data")
    location = "PCIROOT(0)#PCI(1400)#USBROOT(0)#USB(4)"
    other_location = "PCIROOT(0)#PCI(1400)#USBROOT(0)#USB(7)"
    previous_boot = "fb2e481d-3832-4869-900f-5c49870dc803"
    new_boot = "42bf3dac-e663-49bd-b263-4a37be4e5161"
    events: list[str] = []
    resets: list[str] = []
    tools: list[str] = []
    retired: list[dict[str, Any]] = []

    class Host(StubWindowsHost):
        """Keep another phone in BootROM while the selected port switches modes."""

        @override
        def ps(
            self,
            script: str,
            *arguments: str,
            timeout: float = 20,
            cancelled: Callable[[], bool] | None = None,
        ) -> dict[str, Any]:
            del arguments, timeout, cancelled
            assert script == "devices.ps1"
            devices = [{"id": "USB\\VID_1782&PID_4D00\\other", "location_paths": [other_location]}]
            if resets and tools != ["spd_dump.exe", "libc_server.exe"]:
                devices.append(
                    {"id": "USB\\VID_1782&PID_4D00\\selected", "location_paths": [location]}
                )
            return {"devices": devices}

        @override
        def run_tool(
            self,
            argv: list[str],
            *,
            timeout: int,
            cwd: Path,
            log: Path,
            environment: dict[str, str] | None = None,
            on_usb_ready: Callable[[], None] | None = None,
            on_wait: Callable[[], None] | None = None,
        ) -> None:
            del timeout, log, environment
            tool = Path(argv[0]).name
            tools.append(tool)
            assert argv[argv.index("--usb-location") + 1] == location
            if tool == "spd_dump.exe":
                assert not resets
                assert (cwd / "fdl1.bin").read_bytes() == b"warm DDR loader"
                assert on_wait is not None
                assert on_usb_ready is not None
                on_wait()
                on_wait()
                on_usb_ready()
            else:
                assert tool == "libc_server.exe"
                assert argv.index("--usb-location") < argv.index("--")

    def authenticate(  # noqa: PLR0913 -- match the transport authentication boundary.
        _transport: transport.WindowsTransport,
        selected: dict[str, Any],
        *,
        expected_device_identity: str,
        timeout: int,
        events: Callable[[str], None],
        usb_location: str,
        expected_features: int | None,
        expected_boot_purpose: int | None,
    ) -> None:
        del timeout, events
        assert (expected_features, expected_boot_purpose) == (5, 0)
        assert expected_device_identity == bundle.device_identity
        assert usb_location == location
        selected["status"] = "ready"

    def read_boot(
        _transport: transport.WindowsTransport,
        selected: dict[str, Any],
        command: str,
        **_options: object,
    ) -> subprocess.CompletedProcess[str]:
        assert selected is session
        assert command == "cat /proc/sys/kernel/random/boot_id"
        result = previous_boot if same_boot else new_boot
        return subprocess.CompletedProcess(command, 0, result + "\n", "")

    monkeypatch.setattr(boot, "WindowsHost", lambda: Host({}))

    def prepare_session(*_args: object, **options: object) -> dict[str, Any]:
        assert (options["features"], options["boot_purpose"]) == (5, 0)
        return session

    monkeypatch.setattr(boot, "prepare_session", prepare_session)
    monkeypatch.setattr(transport.WindowsTransport, "authenticate", authenticate)
    monkeypatch.setattr(transport.WindowsTransport, "run_remote", read_boot)
    monkeypatch.setattr(
        transport.WindowsTransport,
        "retire_previous_sessions",
        lambda _self, item: retired.append(item),
    )

    def restart() -> tuple[transport.WindowsTransport, dict[str, Any]]:
        return boot.boot_archive(
            bundle,
            capsule,
            events=events.append,
            log=tmp_path / "runtime.log",
            session_root=tmp_path / "session",
            on_wait=lambda: resets.append("requested"),
            bootrom_location=location,
            previous_boot_id=previous_boot,
            features=5,
        )

    if same_boot:
        with pytest.raises(SystemExit, match="did not start a new Linux session"):
            restart()
        assert not retired
        assert "ssh-ready" not in events
        assert not Path(session["directory"]).exists()
    else:
        _, ready = restart()
        assert ready is session
        assert retired == [session]
        assert events[-1] == "ssh-ready"
    assert resets == ["requested"]
    assert tools == ["spd_dump.exe", "libc_server.exe"]
