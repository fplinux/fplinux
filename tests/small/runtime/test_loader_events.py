# SPDX-License-Identifier: GPL-2.0-only
"""Human loader stages and the private journal."""

from __future__ import annotations

import io
import json
from typing import TYPE_CHECKING

from fplinux_cli.runtime.events import RunLog

if TYPE_CHECKING:
    from pathlib import Path


def test_bootstrap_progress_does_not_report_linux_start(tmp_path: Path) -> None:
    visible = io.StringIO()
    log = RunLog(tmp_path, protect=lambda _path: None, visible=visible)
    try:
        log.event("bootstrap-handoff", invitation="Connect the phone.")
        assert visible.getvalue() == "Connecting to the RAM bootstrap...\n"
        assert json.loads((log.directory / "run.json").read_text())["runtime_stage"] == (
            "bootstrap-handoff"
        )
        log.event("linux-start", invitation="Connect the phone.")
        assert visible.getvalue().endswith("Starting Linux...\n")
    finally:
        log.close("success")
