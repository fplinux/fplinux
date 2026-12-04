# SPDX-License-Identifier: GPL-2.0-only
"""Observed action stages."""

from __future__ import annotations

import io
import json
from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli.runtime.bundle import ValidatedBundle
from fplinux_cli.runtime.events import Progress, RunLog
from fplinux_cli.runtime.workflow import record_optional_apks

if TYPE_CHECKING:
    from pathlib import Path


def test_progress_separates_user_message_and_private_diagnostics(tmp_path: Path) -> None:
    visible = io.StringIO()
    log = RunLog(tmp_path, protect=lambda _path: None, visible=visible)
    try:
        log.record("private /path sha256=secret")
        log.progress(
            Progress("card-update", "card-sending", "running", completed=5, total=10),
            message="Sending files",
        )
        assert visible.getvalue() == "Sending files\n"
        assert "private /path sha256=secret" in log.path.read_text()
        assert '"completed":5,"total":10,"unit":"bytes"' in log.path.read_text()
    finally:
        log.close("success")


@pytest.mark.parametrize(
    ("fields", "error"),
    [
        (
            {"operation": "card/update", "stage": "reading", "state": "running"},
            "progress identifiers",
        ),
        (
            {"operation": "card", "stage": "reading", "state": "running", "completed": 1},
            "both byte counts",
        ),
        (
            {
                "operation": "card",
                "stage": "reading",
                "state": "running",
                "completed": 2,
                "total": 1,
            },
            "invalid byte counts",
        ),
        (
            {"operation": "card", "stage": "reading", "state": "running", "cause": "timeout"},
            "a cause requires",
        ),
        (
            {"operation": "card", "stage": "reading", "state": "failed"},
            "a failed stage requires a cause",
        ),
    ],
)
def test_invalid_progress_does_not_produce_a_record(fields: dict[str, Any], error: str) -> None:
    with pytest.raises(ValueError, match=error):
        Progress(**fields)


def test_failed_action_cannot_become_success_when_log_closes(tmp_path: Path) -> None:
    log = RunLog(tmp_path, protect=lambda _path: None, visible=io.StringIO())
    log.progress(Progress("card-update", "writing", "failed", scope="action", cause="io-error"))
    log.close("success")
    assert json.loads((log.directory / "run.json").read_text())["status"] == "failed"


def test_default_progress_uses_stderr(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    log = RunLog(tmp_path, protect=lambda _path: None)
    try:
        log.message("Keep USB connected.")
        output = capsys.readouterr()
        assert output.out == ""
        assert output.err == "Keep USB connected.\n"
    finally:
        log.close("success")


def test_optional_apks_are_recorded_only_for_matching_bundle(tmp_path: Path) -> None:
    bundle = tmp_path / "bundle"
    (bundle / "apks").mkdir(parents=True)
    package = bundle / "apks" / "demo.apk"
    package.write_bytes(b"abc")
    (bundle / "build-manifest.json").write_text(
        json.dumps(
            {
                "files": {
                    "apks/demo.apk": {
                        "size": 3,
                        "sha256": "ba7816bf8f01cfea414140de5dae2223"
                        "b00361a396177a9cb410ff61f20015ad",
                    }
                }
            }
        )
    )
    visible = io.StringIO()
    log = RunLog(tmp_path, protect=lambda _path: None, visible=visible)
    try:
        admitted = ValidatedBundle(bundle, {}, "a" * 64, "b" * 64, None)
        record_optional_apks(admitted, log)
        assert f"Optional APKs: {bundle / 'apks'}" in log.path.read_text()
        package.write_bytes(b"bad")
        record_optional_apks(admitted, log)
        assert log.path.read_text().count("Optional APKs:") == 1
        assert visible.getvalue() == ""
    finally:
        log.close("success")
