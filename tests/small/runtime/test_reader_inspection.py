# SPDX-License-Identifier: GPL-2.0-only
"""Inspection must not restart a previously authenticated but absent reader."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest
from fplinux_cli.runtime import boot, phone_data
from fplinux_cli.runtime.bundle import ValidatedBundle
from fplinux_cli.runtime.connection import ReconnectObservation, ReconnectTimeout
from fplinux_cli.runtime.events import RunLog

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path


@pytest.fixture
def run_log(tmp_path: Path) -> Iterator[RunLog]:
    """Own the runtime journal used by the reader boundary."""
    root = tmp_path / "logs"
    root.mkdir()
    log = RunLog(root, protect=lambda _path: None)
    try:
        yield log
    finally:
        log.close("success")


def test_inspection_does_not_boot_when_saved_reader_is_temporarily_absent(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, run_log: RunLog
) -> None:
    reader = tmp_path / "reader"
    reader.mkdir()
    marker = reader / "saved"
    marker.write_bytes(b"binding")
    saved = (object(), {"session_id": "saved"})
    monkeypatch.setattr(boot, "saved_bundle_connection", lambda *_args, **_kwargs: saved)

    def absent(*_args: object, **_kwargs: object) -> None:
        message = "USB unavailable"
        raise SystemExit(message)

    def no_boot(*_args: object, **_kwargs: object) -> None:
        pytest.fail("inspection must not start another boot")

    monkeypatch.setattr(boot, "reconnect_saved_connection", absent)
    monkeypatch.setattr(boot, "boot_connection", no_boot)
    with pytest.raises(SystemExit, match="Keep USB and power connected"):
        phone_data._reader_connection(  # noqa: SLF001 -- reader lifetime boundary.
            ValidatedBundle(tmp_path, {}, "a" * 64, "b" * 64, None),
            tmp_path,
            run_log,
            lambda _stage: None,
            loader_trace=False,
            inspection=True,
        )
    assert marker.read_bytes() == b"binding"


def test_inspection_records_saved_reader_probe_without_exposing_it(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, run_log: RunLog
) -> None:
    monkeypatch.setattr(boot, "saved_bundle_connection", lambda *_args, **_kwargs: (object(), {}))

    def timeout(*_args: object, **_kwargs: object) -> None:
        raise ReconnectTimeout(ReconnectObservation.SSH_NOT_AUTHENTICATED, "private SSH failure")

    monkeypatch.setattr(boot, "reconnect_saved_connection", timeout)
    with pytest.raises(SystemExit, match="Keep USB and power connected") as error:
        phone_data._reader_connection(  # noqa: SLF001 -- reader lifetime boundary.
            ValidatedBundle(tmp_path, {}, "a" * 64, "b" * 64, None),
            tmp_path,
            run_log,
            lambda _stage: None,
            loader_trace=False,
            inspection=True,
        )
    assert "private SSH failure" not in str(error.value)
    assert run_log.path.read_text().count("private SSH failure") == 1


def test_inspection_without_saved_binding_can_start_a_reader(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, run_log: RunLog
) -> None:
    connection: tuple[object, dict[str, object]] = (object(), {})
    monkeypatch.setattr(boot, "saved_bundle_connection", lambda *_args, **_kwargs: None)
    monkeypatch.setattr(boot, "reconnect_live_bundle", lambda *_args, **_kwargs: None)
    monkeypatch.setattr(boot, "boot_connection", lambda *_args, **_kwargs: connection)
    assert (
        phone_data._reader_connection(  # noqa: SLF001 -- reader lifetime boundary.
            ValidatedBundle(tmp_path, {}, "a" * 64, "b" * 64, None),
            tmp_path,
            run_log,
            lambda _stage: None,
            loader_trace=False,
            inspection=True,
        )
        == connection
    )


def test_finish_card_update_preserves_pending_stage(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, run_log: RunLog
) -> None:
    (tmp_path / "reader").mkdir()
    stages: list[str] = []

    progress = phone_data._PreparationProgress(  # noqa: SLF001 -- use the reader's progress owner.
        (object(), {}), run_log
    )
    monkeypatch.setattr(progress, "stage", stages.append)
    monkeypatch.setattr(phone_data, "require_reader_storage_released", lambda *_args: None)
    phone_data.finish_reader(
        (object(), {}), tmp_path, run_log, progress=progress, restart=False, card_pending=True
    )
    assert stages == ["card-pending"]
