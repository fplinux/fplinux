# SPDX-License-Identifier: GPL-2.0-only
"""Explicit preparation never converts a saved diagnosis into permission."""

from __future__ import annotations

import json
from contextlib import nullcontext
from types import SimpleNamespace
from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli.runtime import nand_stream, phone_data
from fplinux_cli.runtime.bundle import ValidatedBundle
from fplinux_cli.runtime.events import RunLog

if TYPE_CHECKING:
    from collections.abc import Callable
    from pathlib import Path


@pytest.mark.parametrize(("observed_id", "retained"), [("c881", False), ("b015", True)])
def test_explicit_prepare_reads_and_only_revokes_a_different_observed_id(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    observed_id: str,
    *,
    retained: bool,
) -> None:
    diagnosis = tmp_path / "unsupported-nand.json"
    diagnosis.write_text(
        json.dumps(
            {
                "target": "phone",
                "recipe": "a" * 64,
                "id": "b015",
                "features": [0, 16, 0],
                "actions": ["ram"],
            }
        )
    )
    runtime: dict[str, Any] = {
        "target": "phone",
        "nand": {"acquisition_recipe": "a" * 64},
    }
    admitted = ValidatedBundle(tmp_path, runtime, "b" * 64, "c" * 64, None)

    class Source:
        supports_unsupported = True

        def current(self) -> bool:
            return False

        def acquire(
            self, _connection: object, _progress: object, identified: Callable[[str], None]
        ) -> bool:
            identified(observed_id)
            message = "reader disconnected"
            raise SystemExit(message)

    monkeypatch.setattr(phone_data, "device_data_spec", lambda *_args: SimpleNamespace())
    monkeypatch.setattr(phone_data, "_phone_source", lambda *_args: Source())
    monkeypatch.setattr(phone_data, "_reader_connection", lambda *_args, **_kwargs: (None, {}))
    monkeypatch.setattr(phone_data, "preparation_progress", lambda *_args: nullcontext(None))
    log_root = tmp_path / "logs"
    log_root.mkdir()
    log = RunLog(log_root, protect=lambda _path: None)
    try:
        with pytest.raises(SystemExit, match="reader disconnected"):
            phone_data.prepare_phone_data(
                admitted,
                tmp_path,
                log,
                lambda _stage: None,
                store=tmp_path,
                replace=False,
                loader_trace=False,
                operation=None,
            )
    finally:
        log.close("failed")
    assert diagnosis.exists() is retained


def test_explicit_prepare_does_not_acknowledge_an_unsupported_reader(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    diagnosis = tmp_path / "unsupported-nand.json"
    diagnosis.write_text(
        json.dumps(
            {
                "target": "phone",
                "recipe": "a" * 64,
                "id": "b015",
                "features": [0, 16, 0],
                "actions": ["ram"],
            }
        )
    )
    previous = diagnosis.read_bytes()
    runtime = {"target": "phone", "nand": {"acquisition_recipe": "a" * 64}}
    admitted = ValidatedBundle(tmp_path, runtime, "b" * 64, "c" * 64, None)

    class Source:
        supports_unsupported = True

        def current(self) -> bool:
            return False

        def acquire(self, *_args: object) -> bool:
            id_bytes = "b015"
            raise nand_stream.UnsupportedSpiNand(id_bytes, (0, 16, 0))

    monkeypatch.setattr(phone_data, "device_data_spec", lambda *_args: SimpleNamespace())
    monkeypatch.setattr(phone_data, "_phone_source", lambda *_args: Source())
    monkeypatch.setattr(phone_data, "_reader_connection", lambda *_args, **_kwargs: (None, {}))
    monkeypatch.setattr(phone_data, "preparation_progress", lambda *_args: nullcontext(None))
    logs = tmp_path / "logs"
    logs.mkdir()
    log = RunLog(logs, protect=lambda _path: None)
    try:
        with pytest.raises(SystemExit, match="Unsupported NAND b015"):
            phone_data.prepare_phone_data(
                admitted,
                tmp_path,
                log,
                lambda _stage: None,
                store=tmp_path,
                replace=False,
                loader_trace=False,
                operation=None,
            )
    finally:
        log.close("failed")
    assert diagnosis.read_bytes() == previous
