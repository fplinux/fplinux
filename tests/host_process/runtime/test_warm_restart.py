# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the reply from a detached guest restart helper through a real shell."""

from __future__ import annotations

import shlex
import subprocess
from pathlib import Path
from types import SimpleNamespace

import pytest
from fplinux_cli.runtime import boot


@pytest.mark.parametrize(
    ("accept", "reader"),
    [
        pytest.param(True, False, id="detached"),
        pytest.param(True, True, id="reader"),
        pytest.param(False, False, id="storage-busy"),
    ],
)
def test_restart_reports_the_detached_helpers_reply(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, *, accept: bool, reader: bool
) -> None:
    """The shell returns before reboot and preserves the helper's actual rejection."""
    helper = tmp_path / "restart-bootrom"
    finished = tmp_path / "finished"
    release = tmp_path / "release"
    if accept:
        helper_command = (
            "echo restart-requested\n"
            f"for attempt in $(seq 200); do [ -f {shlex.quote(str(release))} ] && break; "
            "sleep 0.1; done\n"
            f"touch {shlex.quote(str(finished))}\n"
        )
    else:
        helper_command = "echo 'device is busy' >&2\nexit 1\n"
    check_mode = 'test "$#" = 1 && test "$1" = --reader' if reader else 'test "$#" = 0'
    helper.write_text("#!/bin/sh\nset -e\n" + check_mode + "\n" + helper_command, encoding="utf-8")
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
        )
        return subprocess.run(
            ["sh", "-c", command],
            stdin=subprocess.DEVNULL if shared else None,
            capture_output=capture_output,
            timeout=timeout,
            text=True,
            check=False,
        )

    source = boot.RestartSource(
        (SimpleNamespace(run_remote=run_remote, require_ram_usb_port=lambda _s: port), {}),
        reader=reader,
    )
    try:
        if accept:
            boot.request_bootrom_restart(source, port, events.append)
            assert not finished.exists()
            assert events == ["restart-requested"]
        else:
            with pytest.raises(SystemExit, match="device is busy"):
                boot.request_bootrom_restart(source, port, events.append)
            assert events == []
    finally:
        release.touch()
