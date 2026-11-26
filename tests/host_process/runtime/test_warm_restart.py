# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the reply from a detached guest restart helper through a real shell."""

from __future__ import annotations

import shlex
import subprocess
from pathlib import Path
from types import SimpleNamespace
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.runtime import boot

if TYPE_CHECKING:
    from typing import Literal


@pytest.mark.parametrize(
    ("mode", "failure"),
    [
        pytest.param("ram", None, id="detached"),
        pytest.param("reader", None, id="reader"),
        pytest.param("system-card", None, id="system-card-preparation"),
        pytest.param("system-card", "device is busy", id="storage-busy"),
        pytest.param("system-card", "The phone boot changed", id="new-source-boot"),
    ],
)
def test_restart_reports_the_detached_helpers_reply(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    mode: Literal["ram", "reader", "system-card"],
    failure: str | None,
) -> None:
    """The shell returns before reboot and preserves the helper's actual rejection."""
    helper = tmp_path / "restart-bootrom"
    finished = tmp_path / "finished"
    release = tmp_path / "release"
    started = tmp_path / "started"
    boot_id = tmp_path / "boot_id"
    expected_boot_id = "01234567-89ab-cdef-0123-456789abcdef"
    boot_changed = failure == "The phone boot changed"
    boot_id.write_text("a" + expected_boot_id[1:] if boot_changed else expected_boot_id)
    if failure != "device is busy":
        helper_command = (
            "echo 'stopping microSD services' >&2\n"
            "echo restart-requested\n"
            f"for attempt in $(seq 200); do [ -f {shlex.quote(str(release))} ] && break; "
            "sleep 0.1; done\n"
            f"touch {shlex.quote(str(finished))}\n"
        )
    else:
        helper_command = "echo 'device is busy' >&2\nexit 1\n"
    check_mode = 'test "$#" = 0' if mode == "ram" else f'test "$#" = 1 && test "$1" = --{mode}'
    helper.write_text(
        f"#!/bin/sh\nset -e\n{check_mode}\ntouch {shlex.quote(str(started))}\n{helper_command}",
        encoding="utf-8",
    )
    helper.chmod(0o755)
    monkeypatch.setattr(boot, "BOOTROM_RESTART", shlex.quote(str(helper)))
    port = Path("/sys/bus/usb/devices/7-1.4")
    events: list[str] = []

    def run_remote(
        _session: object,
        command: str,
        *,
        capture_output: bool,
        shared: bool,
        timeout: float,
    ) -> subprocess.CompletedProcess[str]:
        command = command.replace(
            "/run/fplinux-bootrom.XXXXXX", shlex.quote(str(tmp_path / "bootrom.XXXXXX"))
        ).replace("/proc/sys/kernel/random/boot_id", shlex.quote(str(boot_id)))
        assert timeout == (60 if mode == "system-card" else 15)
        return subprocess.run(
            ["sh", "-c", command],
            stdin=subprocess.DEVNULL if shared else None,
            capture_output=capture_output,
            timeout=timeout,
            text=True,
            check=False,
        )

    source = boot.RestartSource(
        (SimpleNamespace(run_remote=run_remote, require_usb_port=lambda _s: port), {}),
        mode=mode,
    )
    try:
        if failure is None:
            boot.request_bootrom_restart(source, port, expected_boot_id, events.append)
            assert not finished.exists()
            assert events == ["restart-requested"]
        else:
            with pytest.raises(SystemExit, match=failure):
                boot.request_bootrom_restart(source, port, expected_boot_id, events.append)
            assert events == []
        assert started.exists() is not boot_changed
    finally:
        release.touch()
