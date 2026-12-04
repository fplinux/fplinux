# SPDX-License-Identifier: GPL-2.0-only
"""Phone-data admission and repeated actions at the host runtime boundary."""

from __future__ import annotations

import json
import os
from contextlib import nullcontext
from subprocess import CompletedProcess
from types import SimpleNamespace
from typing import TYPE_CHECKING, Any, Literal

import pytest
from fplinux_cli.cli.logs import read_run
from fplinux_cli.device_data import store as phone_store
from fplinux_cli.runtime import (
    boot,
    connection,
    live,
    nand_backup,
    nand_stream,
    phone_data,
    release_catalog,
    workflow,
)
from fplinux_cli.runtime.bundle import ValidatedBundle
from fplinux_cli.runtime.cli import argument_parser
from fplinux_cli.runtime.events import RunLog
from fplinux_cli.runtime.operations import CardRequest, RunRequest

from platforms.ums9117.host import adapter as nand_adapter

if TYPE_CHECKING:
    from collections.abc import Callable, Iterator
    from pathlib import Path
    from typing import BinaryIO


@pytest.fixture
def log(tmp_path: Path) -> Iterator[RunLog]:
    run_log = RunLog(tmp_path, protect=lambda _path: None)
    try:
        yield run_log
    finally:
        run_log.close("success")


def test_unknown_spi_requires_repeat_per_action_and_checks_card_identity(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, log: RunLog
) -> None:
    runtime = {
        "target": "phone",
        "identity": {"target": {"display_name": "Phone"}, "platform": {"name": "ums9117"}},
        "release_id": "release-1",
        "nand": {"raw_device": "/dev/raw-nand", "acquisition_recipe": "a" * 64},
    }
    admitted = ValidatedBundle(tmp_path, runtime, "b" * 64, "c" * 64, None)
    spec = SimpleNamespace(target="phone", emmc=None)
    observed = nand_stream.UnsupportedSpiNand("b015", (1, 2, 3))
    opened: list[str] = []
    monkeypatch.setattr(phone_data, "device_data_spec", lambda *_args: spec)
    monkeypatch.setattr(phone_data, "_phone_data_tools", lambda *_args: object())
    monkeypatch.setattr(phone_data, "load_adapter", lambda _path: nand_adapter)
    monkeypatch.setattr(nand_backup, "current_backup_snapshot", lambda *_a, **_kw: None)

    def open_reader(*_args: object, **_kwargs: object) -> tuple[None, dict[str, object]]:
        opened.append("reader")
        return None, {}

    monkeypatch.setattr(phone_data, "_reader_connection", open_reader)
    monkeypatch.setattr(phone_data, "preparation_progress", lambda *_args: nullcontext(None))

    def reject(*_args: object, **_kwargs: object) -> None:
        raise observed

    monkeypatch.setattr(nand_backup, "read_nand_backup", reject)

    def prepare(operation: str, *, card: bool = False) -> phone_data.PreparationResult:
        return phone_data.prepare_phone_data(
            admitted,
            tmp_path,
            log,
            lambda _stage: None,
            store=tmp_path,
            replace=False,
            loader_trace=False,
            retain_reader=card,
            operation=operation,
        )

    with pytest.raises(SystemExit, match="Unsupported NAND b015"):
        prepare("ram")
    assert opened == ["reader"]
    assert "pages_read: no" in (tmp_path / "nand-phone-b015.txt").read_text()
    assert prepare("ram").unsupported
    assert opened == ["reader"]

    with pytest.raises(SystemExit, match="repeat card install"):
        prepare("card install", card=True)
    assert opened == ["reader"]
    assert prepare("card install", card=True).unsupported
    assert opened == ["reader", "reader"]
    with pytest.raises(SystemExit, match="repeat card update"):
        prepare("card update", card=True)
    assert opened == ["reader", "reader"]


def test_changed_reader_recipe_does_not_use_old_refusal(tmp_path: Path, log: RunLog) -> None:
    runtime: dict[str, Any] = {
        "target": "phone",
        "identity": {"target": {"display_name": "Phone"}},
        "release_id": "release-1",
        "nand": {"raw_device": "/dev/raw-nand", "acquisition_recipe": "a" * 64},
    }
    with pytest.raises(SystemExit):
        phone_data._refuse_unsupported(  # noqa: SLF001 -- establish the user-visible refusal.
            tmp_path,
            runtime,
            nand_stream.UnsupportedSpiNand("b015", (1, 2, 3)),
            operation="ram",
            previous=None,
            log=log,
        )
    runtime["nand"]["acquisition_recipe"] = "b" * 64
    assert not phone_data.unsupported_acknowledged(tmp_path, runtime, "ram")


def test_transport_failure_never_authorizes_a_data_free_retry(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, log: RunLog
) -> None:
    runtime = {
        "target": "phone",
        "identity": {"platform": {"name": "ums9117"}},
        "nand": {"raw_device": "/dev/raw-nand", "acquisition_recipe": "a" * 64},
    }
    admitted = ValidatedBundle(tmp_path, runtime, "b" * 64, "c" * 64, None)
    attempts: list[str] = []
    monkeypatch.setattr(
        phone_data, "device_data_spec", lambda *_args: SimpleNamespace(target="phone", emmc=None)
    )
    monkeypatch.setattr(phone_data, "_phone_data_tools", lambda *_args: object())
    monkeypatch.setattr(phone_data, "load_adapter", lambda _path: nand_adapter)
    monkeypatch.setattr(nand_backup, "current_backup_snapshot", lambda *_a, **_kw: None)

    def open_reader(*_args: object, **_kwargs: object) -> tuple[None, dict[str, object]]:
        attempts.append("reader")
        return None, {}

    monkeypatch.setattr(phone_data, "_reader_connection", open_reader)
    monkeypatch.setattr(phone_data, "preparation_progress", lambda *_args: nullcontext(None))

    def disconnect(*_args: object, **_kwargs: object) -> None:
        message = "USB disconnected"
        raise SystemExit(message)

    monkeypatch.setattr(nand_backup, "read_nand_backup", disconnect)
    for _ in range(2):
        with pytest.raises(SystemExit, match="USB disconnected"):
            phone_data.prepare_phone_data(
                admitted,
                tmp_path,
                log,
                lambda _stage: None,
                store=tmp_path,
                replace=False,
                loader_trace=False,
                operation="ram",
            )
    assert attempts == ["reader", "reader"]
    assert not (tmp_path / "unsupported-nand.json").exists()


def test_fresh_live_nand_read_is_distinct_from_reader_connection(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, log: RunLog
) -> None:
    from fplinux_cli.device_data import cache  # noqa: PLC0415
    from fplinux_cli.device_data.nand_backup import BackupRecord, BackupSnapshot  # noqa: PLC0415
    from fplinux_cli.device_data.nand_geometry import NandGeometry  # noqa: PLC0415

    runtime = {
        "target": "phone",
        "identity": {"platform": {"name": "ums9117"}},
        "nand": {"raw_device": "/dev/raw-nand", "acquisition_recipe": "a" * 64},
    }
    admitted = ValidatedBundle(tmp_path, runtime, "b" * 64, "c" * 64, None)
    spec = SimpleNamespace(target="phone", emmc=None)
    record = BackupRecord(
        geometry=NandGeometry("e521", "controlled-chip", 2048, 64, 64, 1024, 138412032),
        interface="spi",
        target="phone",
        acquisition_recipe="a" * 64,
        sha256="d" * 64,
    )
    snapshot = BackupSnapshot(record=record, raw=b"controlled snapshot")
    admissions: list[bool] = []
    monkeypatch.setattr(phone_data, "device_data_spec", lambda *_args: spec)
    monkeypatch.setattr(phone_data, "_phone_data_tools", lambda *_args: object())
    monkeypatch.setattr(phone_data, "load_adapter", lambda _path: nand_adapter)

    def no_saved_backup(*_args: object, **_kwargs: object) -> None:
        admissions.append(True)

    monkeypatch.setattr(nand_backup, "current_backup_snapshot", no_saved_backup)

    def selected_preparation(
        _spec: object, _tools: object, _destination: Path, admitted_record: object
    ) -> SimpleNamespace:
        assert admitted_record is record
        return SimpleNamespace(groups={}, unavailable={})

    monkeypatch.setattr(cache, "selected_preparation", selected_preparation)
    monkeypatch.setattr(phone_data, "_reader_connection", lambda *_args, **_kwargs: (None, {}))
    monkeypatch.setattr(phone_data, "preparation_progress", lambda *_args: nullcontext(None))

    def read_backup(*_args: object, **options: object) -> Path:
        retain = options["snapshot"]
        assert callable(retain)
        retain(snapshot)
        return tmp_path / "nand.bin"

    monkeypatch.setattr(nand_backup, "read_nand_backup", read_backup)

    result = phone_data.prepare_phone_data(
        admitted,
        tmp_path,
        log,
        lambda _stage: None,
        store=tmp_path,
        replace=False,
        loader_trace=False,
        retain_reader=True,
        operation="card install",
    )
    assert result.reader_used
    assert result.fresh_read
    assert not result.unsupported
    assert admissions == [True]


@pytest.mark.parametrize(
    ("groups", "selected", "marlin2_features", "expected"),
    [
        (["audio-profile", "bluetooth", "fm-radio"], [], None, 0),
        (["audio-profile", "bluetooth", "fm-radio"], ["bluetooth", "fm-radio"], None, 2),
        (["audio-profile", "bluetooth", "fm-radio"], ["audio-profile", "fm-radio"], None, 1),
        (["audio-profile", "bluetooth", "fm-radio"], ["audio-profile", "bluetooth"], None, 3),
        (["audio-profile", "wcn-firmware"], ["audio-profile"], 10, 1),
        (["audio-profile", "wcn-firmware"], ["audio-profile", "wcn-firmware"], 10, 11),
    ],
)
def test_feature_mask_uses_independent_verified_groups(
    groups: list[str], selected: list[str], marlin2_features: int | None, expected: int
) -> None:
    runtime = {
        "device_data": {"groups": dict.fromkeys(groups), "marlin2_features": marlin2_features}
    }
    assert phone_data.feature_mask(runtime, dict.fromkeys(selected, ())) == expected


def test_phone_without_device_data_reader_keeps_its_independent_hardware_enabled() -> None:
    assert phone_data.feature_mask({"device_data": None}, {}) == 15


@pytest.mark.parametrize(
    "case",
    [
        ({}, True, False, True),
        (None, True, False, False),
        (None, True, True, True),
        (None, False, False, True),
    ],
    ids=["accepted-empty", "missing-required", "unsupported-acknowledged", "missing-optional"],
)
def test_live_identity_admits_phone_data_once(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    case: tuple[dict[str, object] | None, bool, bool, bool],
) -> None:
    current, required, acknowledged, accepted = case
    runtime: dict[str, Any] = {
        "target": "phone",
        "profile": None,
        "device_data": {"groups": {"audio-profile": {}}, "marlin2_features": None},
    }
    admitted = ValidatedBundle(tmp_path, runtime, "a" * 64, "b" * 64, None)
    spec = SimpleNamespace(required_declarations=("audio-profile",) if required else ())
    calls: list[Path] = []
    monkeypatch.setattr(phone_data, "device_data_spec", lambda *_args: spec)
    monkeypatch.setattr(
        phone_store, "locked_phone_store", lambda *_a, **_kw: nullcontext(tmp_path)
    )

    def current_phone_data(
        _admitted: object, _spec: object, store: Path
    ) -> dict[str, object] | None:
        calls.append(store)
        return current

    monkeypatch.setattr(phone_data, "current_phone_data", current_phone_data)
    monkeypatch.setattr(phone_data, "unsupported_acknowledged", lambda *_args: acknowledged)
    monkeypatch.setattr(
        phone_data,
        "selected_phone_data",
        lambda *_a, **_kw: pytest.fail("must not re-admit an already checked source"),
    )
    if accepted:
        identity, features = live._prepared_identity(admitted, None)  # noqa: SLF001
        assert identity is not None
        assert features == 0
    else:
        with pytest.raises(SystemExit, match="Prepare the phone data before reconnecting"):
            live._prepared_identity(admitted, None)  # noqa: SLF001
    assert calls == [tmp_path]


def test_marlin_fm_uses_fitted_wcn_and_audio_but_not_a_separate_fm_group() -> None:
    runtime = {
        "device_data": {
            "groups": {"audio-profile": [], "wcn-firmware": []},
            "marlin2_features": 14,
        }
    }
    assert phone_data.feature_mask(runtime, {"audio-profile": (), "wcn-firmware": ()}) == 15
    assert phone_data.feature_mask(runtime, {"wcn-firmware": ()}) == 10


def test_empty_user_ram_and_service_reader_have_distinct_boot_purposes(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, log: RunLog
) -> None:
    runtime: dict[str, Any] = {
        "target": "phone",
        "identity": {"target": {"display_name": "Phone"}},
        "profile": None,
        "device_data": {"groups": {"audio-profile": {}}, "marlin2_features": None},
        "assets": {},
    }
    admitted = ValidatedBundle(tmp_path, runtime, "a" * 64, "b" * 64, None)
    spec = SimpleNamespace(nand={}, required_declarations={"audio-profile": {}})
    boots: list[tuple[int, int]] = []
    monkeypatch.setattr(os, "isatty", lambda _fd: False)
    monkeypatch.setattr(phone_data, "device_data_spec", lambda *_args: spec)
    monkeypatch.setattr(
        phone_store, "locked_phone_store", lambda *_a, **_kw: nullcontext(tmp_path)
    )
    monkeypatch.setattr(
        phone_data,
        "prepare_phone_data",
        lambda *_a, **_kw: phone_data.PreparationResult(reader_used=False, unsupported=True),
    )
    monkeypatch.setattr(boot, "reconnect_live_bundle", lambda *_a, **_kw: None)

    def start(*_args: object, **options: object) -> tuple[None, dict[str, object]]:
        features, purpose = options["features"], options["boot_purpose"]
        assert isinstance(features, int)
        assert isinstance(purpose, int)
        boots.append((features, purpose))
        return None, {}

    monkeypatch.setattr(boot, "boot_connection", start)
    workflow._run_phone(RunRequest(), admitted, tmp_path, log, lambda _stage: None)  # noqa: SLF001
    phone_data._reader_connection(  # noqa: SLF001
        admitted, tmp_path, log, lambda _stage: None, loader_trace=False
    )
    assert boots == [(0, 0), (0, 1)]


def test_installed_card_boot_never_opens_phone_data_store(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, log: RunLog
) -> None:
    runtime = {
        "target": "phone",
        "identity": {"target": {"display_name": "Phone"}},
        "profile": "microsd-uboot",
        "assets": {},
    }
    admitted = ValidatedBundle(tmp_path, runtime, "a" * 64, "b" * 64, None)
    monkeypatch.setattr(os, "isatty", lambda _fd: False)
    monkeypatch.setattr(phone_data, "device_data_spec", lambda *_args: object())
    monkeypatch.setattr(
        phone_store, "locked_phone_store", lambda *_a, **_kw: pytest.fail("opened phone store")
    )
    monkeypatch.setattr(boot, "reconnect_live_bundle", lambda *_a, **_kw: None)
    calls: list[dict[str, object]] = []

    def start(*_args: object, **options: object) -> tuple[None, dict[str, object]]:
        calls.append(options)
        return None, {}

    monkeypatch.setattr(boot, "boot_connection", start)
    workflow._run_phone(  # noqa: SLF001
        RunRequest(profile="microsd-uboot"), admitted, tmp_path, log, lambda _stage: None
    )
    assert calls[0]["capsule"] is None
    assert calls[0]["features"] == calls[0]["boot_purpose"] == 0


def test_reader_connection_without_fresh_read_does_not_require_repeating_ram(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, log: RunLog
) -> None:
    runtime: dict[str, Any] = {
        "target": "phone",
        "identity": {"target": {"display_name": "Phone"}},
        "profile": None,
        "device_data": {"groups": {"audio-profile": {}}, "marlin2_features": None},
        "assets": {},
    }
    admitted = ValidatedBundle(tmp_path, runtime, "a" * 64, "b" * 64, None)
    spec = SimpleNamespace(nand={}, required_declarations={"audio-profile": {}})
    monkeypatch.setattr(os, "isatty", lambda _fd: False)
    monkeypatch.setattr(phone_data, "device_data_spec", lambda *_args: spec)
    monkeypatch.setattr(
        phone_store, "locked_phone_store", lambda *_a, **_kw: nullcontext(tmp_path)
    )
    monkeypatch.setattr(
        phone_data,
        "prepare_phone_data",
        lambda *_a, **_kw: phone_data.PreparationResult(
            reader_used=True, fresh_read=False, selected={}
        ),
    )
    monkeypatch.setattr(
        phone_data,
        "selected_phone_data",
        lambda *_a, **_kw: pytest.fail("already admitted data must not be read again"),
    )
    monkeypatch.setattr(boot, "reconnect_live_bundle", lambda *_a, **_kw: None)
    boots: list[int] = []

    def start(*_args: object, **options: object) -> tuple[None, dict[str, object]]:
        purpose = options["boot_purpose"]
        assert isinstance(purpose, int)
        boots.append(purpose)
        return None, {}

    monkeypatch.setattr(boot, "boot_connection", start)
    outcome = workflow._run_phone(  # noqa: SLF001
        RunRequest(), admitted, tmp_path, log, lambda _stage: None
    )
    assert outcome == "completed"
    assert boots == [0]


@pytest.mark.parametrize("action", ["inspect", "rollback"])
def test_card_service_actions_do_not_open_phone_data_store(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    log: RunLog,
    action: Literal["inspect", "rollback"],
) -> None:
    runtime = {
        "target": "phone",
        "identity": {"target": {"display_name": "Phone"}},
        "profile": None,
        "assets": {},
    }
    admitted = ValidatedBundle(tmp_path, runtime, "a" * 64, "b" * 64, None)
    reader: tuple[object, dict[str, object]] = object(), {}
    monkeypatch.setattr(phone_data, "device_data_spec", lambda *_args: object())
    monkeypatch.setattr(
        phone_store, "locked_phone_store", lambda *_a, **_kw: pytest.fail("opened phone store")
    )
    reader_options: list[dict[str, object]] = []

    def open_reader(*_args: object, **options: object) -> tuple[object, dict[str, object]]:
        reader_options.append(options)
        return reader

    monkeypatch.setattr(phone_data, "_reader_connection", open_reader)
    calls: list[tuple[int, int]] = []

    def reconnect(*_args: object, **options: object) -> tuple[object, dict[str, object]]:
        features, purpose = options["features"], options["boot_purpose"]
        assert isinstance(features, int)
        assert isinstance(purpose, int)
        calls.append((features, purpose))
        return reader

    monkeypatch.setattr(boot, "reconnect_live_bundle", reconnect)
    monkeypatch.setattr(phone_data, "finish_reader", lambda *_a, **_kw: None)
    inspected: list[str] = []
    request = CardRequest(action=action)
    outcome = workflow._run_phone(  # noqa: SLF001
        request,
        admitted,
        tmp_path,
        log,
        lambda _stage: None,
        inspect_card=(lambda _reader, _log: inspected.append("inspect"))
        if action == "inspect"
        else None,
        install_card=(lambda _reader, _firmware, _log: inspected.append("recover"))
        if action == "rollback"
        else None,
    )
    assert outcome == "completed"
    assert calls == [(0, 1)]
    assert reader_options[0]["inspection"] is (action == "inspect")
    assert inspected == ["inspect" if action == "inspect" else "recover"]


@pytest.mark.parametrize(
    ("pending", "expected"), [(False, "completed"), (True, "awaiting-first-boot")]
)
def test_card_update_preserves_pending_state_after_reader_completion(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, log: RunLog, *, pending: bool, expected: str
) -> None:
    runtime = {
        "target": "phone",
        "identity": {"target": {"display_name": "Phone"}},
        "profile": None,
        "assets": {},
        "device_data": None,
    }
    admitted = ValidatedBundle(tmp_path, runtime, "a" * 64, "b" * 64, None)
    messages: list[str] = []
    monkeypatch.setattr(log, "message", messages.append)
    reader: tuple[object, dict[str, object]] = object(), {}
    monkeypatch.setattr(phone_data, "device_data_spec", lambda *_args: None)
    monkeypatch.setattr(phone_data, "_reader_connection", lambda *_a, **_kw: reader)
    monkeypatch.setattr(boot, "reconnect_live_bundle", lambda *_a, **_kw: reader)
    completion_options: list[dict[str, object]] = []
    monkeypatch.setattr(
        phone_data, "finish_reader", lambda *_a, **options: completion_options.append(options)
    )

    outcome = workflow._run_phone(  # noqa: SLF001
        CardRequest(action="update"),
        admitted,
        tmp_path,
        log,
        lambda _stage: None,
        install_card=lambda _reader, _firmware, _log: pending,
    )

    assert outcome == expected
    assert completion_options == [{"progress": None, "restart": False, "card_pending": pending}]
    assert any("awaits its first confirmed boot" in message for message in messages) is pending
    assert not any("written" in message or "staged" in message for message in messages)


def test_micro_sd_menu_prioritizes_card_and_has_one_ram_action(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    monkeypatch.setattr("builtins.input", lambda _prompt: "4")
    request = release_catalog._choose_action("phone", microsd=True, copy_files=False)  # noqa: SLF001
    assert request == RunRequest(target="phone")
    lines = capsys.readouterr().out.splitlines()
    assert lines[:4] == [
        "  1. Start from microSD",
        "  2. Install on microSD",
        "  3. Update microSD",
        "  4. Start in RAM",
    ]
    assert all("without phone data" not in line for line in lines)


def test_ram_only_menu_does_not_offer_card(
    monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    monkeypatch.setattr("builtins.input", lambda _prompt: "1")
    request = release_catalog._choose_action("phone", microsd=False, copy_files=False)  # noqa: SLF001
    assert request == RunRequest(target="phone")
    assert "microSD" not in capsys.readouterr().out


def test_removed_ram_option_is_rejected() -> None:
    parser = argument_parser(targets=["phone"], card_targets=["phone"])
    with pytest.raises(SystemExit) as error:
        parser.parse_args(["run", "phone", "--without-phone-data"])
    assert error.value.code == 2


@pytest.mark.parametrize("action", ["inspect", "rollback"])
def test_read_only_card_actions_reject_phone_data_sources(action: str) -> None:
    parser = argument_parser(targets=["phone"], card_targets=["phone"])
    arguments = ["card", action, "phone", "--from-dump", "backup"]
    if action == "rollback":
        arguments.extend(["--build-id", "0123456789ab"])
    with pytest.raises(SystemExit) as error:
        parser.parse_args(arguments)
    assert error.value.code == 2


@pytest.mark.parametrize(("features", "purpose"), [(0, 0), (0, 1), (11, 0)])
def test_authentication_requires_both_feature_mask_and_boot_purpose(
    features: int, purpose: int
) -> None:
    class Reader:
        def run_remote(self, *_args: object, **_kwargs: object) -> CompletedProcess[str]:
            return CompletedProcess([], 0, f" 00 00 00 {features:02x}\n 00 00 00 {purpose:02x}\n")

    peer: tuple[Reader, dict[str, object]] = Reader(), {}
    connection.require_boot_features(
        peer, expected_features=features, expected_boot_purpose=purpose
    )
    with pytest.raises(SystemExit, match="different boot features or purpose"):
        connection.require_boot_features(
            peer, expected_features=features, expected_boot_purpose=1 - purpose
        )


def test_incomplete_boot_properties_are_not_accepted() -> None:
    class Reader:
        def run_remote(self, *_args: object, **_kwargs: object) -> CompletedProcess[str]:
            return CompletedProcess([], 0, " 00 00 00 00\n")

    with pytest.raises(SystemExit, match="Cannot verify"):
        connection.require_boot_features(
            (Reader(), {}), expected_features=0, expected_boot_purpose=0
        )


@pytest.mark.parametrize(
    ("action_request", "outcome", "operation"),
    [
        (RunRequest(), "repeat-required", "ram"),
        (CardRequest(action="update"), "awaiting-first-boot", "card-update"),
    ],
)
def test_incomplete_action_keeps_pending_journal(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    action_request: RunRequest | CardRequest,
    outcome: str,
    operation: str,
) -> None:
    admitted = ValidatedBundle(
        tmp_path,
        {
            "target": "phone",
            "identity": {"target": {"display_name": "Phone"}},
            "profile": None,
            "build_type": "release",
            "release_id": "123456789abc",
            "adapter": {"boot_instructions": "Connect the phone."},
        },
        "a" * 64,
        "b" * 64,
        None,
    )
    monkeypatch.setattr(workflow, "host_preflight", lambda: None)
    monkeypatch.setattr(workflow, "admit_bundle", lambda _path: admitted)
    monkeypatch.setattr(workflow, "_run_phone", lambda *_a, **_kw: outcome)

    assert workflow.run_phone(action_request, tmp_path, tmp_path / "state", tmp_path / "logs") == 0
    journal = next((tmp_path / "logs").glob("*/run.json"))
    assert json.loads(journal.read_text())["status"] == "pending"
    text = (journal.parent / "runtime.log").read_text()
    assert f'"operation":"{operation}","stage":"{outcome}","state":"running"' in text
    assert '"event":"action-complete"' not in text
    loaded = read_run(journal.parent)
    assert loaded is not None
    assert loaded.status == "pending"


def test_admission_failure_is_recorded_in_private_journal(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    monkeypatch.setattr(workflow, "host_preflight", lambda: None)

    def reject(_path: Path) -> None:
        message = "invalid bundle"
        raise SystemExit(message)

    monkeypatch.setattr(workflow, "admit_bundle", reject)
    assert workflow.run_phone(RunRequest(), tmp_path, tmp_path / "state", tmp_path / "logs") == 1
    journal = next((tmp_path / "logs").glob("*/run.json"))
    assert json.loads(journal.read_text())["status"] == "failed"
    assert "invalid bundle" in (journal.parent / "runtime.log").read_text()


def test_interactive_reconnect_reports_connection_without_replaying_command(
    tmp_path: Path,
) -> None:
    class Endpoint:
        calls = 0

        def run_shell(self, _session: object) -> int:
            self.calls += 1
            if self.calls == 1:
                raise connection.ConnectionLostError
            return 0

    endpoint = Endpoint()
    session: tuple[Endpoint, dict[str, object]] = endpoint, {}
    log = RunLog(tmp_path, protect=lambda _path: None)
    try:
        workflow.interactive_shell(session, log, reconnect=lambda current: current)
    finally:
        log.close("success")
    assert "The running phone is connected again." in log.path.read_text()
    assert endpoint.calls == 2


@pytest.mark.parametrize(
    ("observation", "message"),
    [
        (connection.ReconnectObservation.UNKNOWN, "last connection state is unknown"),
        (connection.ReconnectObservation.USB_ABSENT, "USB was absent"),
        (connection.ReconnectObservation.NETWORK_NOT_READY, "phone network was not ready"),
        (connection.ReconnectObservation.SSH_NOT_AUTHENTICATED, "SSH was not authenticated"),
    ],
)
def test_reconnect_timeout_reports_last_observation_without_new_usb_probe(
    tmp_path: Path, observation: connection.ReconnectObservation, message: str
) -> None:
    from io import StringIO  # noqa: PLC0415

    class Endpoint:
        def run_shell(self, _session: object) -> int:
            raise connection.ConnectionLostError

        def usb_present(self, _session: object) -> bool:
            message = "a later USB probe would replace the saved observation"
            raise AssertionError(message)

    def reconnect(_current: object) -> tuple[object, dict[str, object]]:
        raise connection.ReconnectTimeout(observation)

    visible = StringIO()
    log = RunLog(tmp_path, protect=lambda _path: None, visible=visible)
    try:
        with pytest.raises(connection.ReconnectTimeout) as error:
            workflow.interactive_shell((Endpoint(), {}), log, reconnect=reconnect)
        workflow.report_runtime_error(error.value, log)
        assert message in visible.getvalue()
        assert visible.getvalue().count(message) == 1
    finally:
        log.close("failed")


def test_reconnect_timeout_keeps_probe_diagnostic_private(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    from io import StringIO  # noqa: PLC0415

    visible = StringIO()
    log = RunLog(tmp_path, protect=lambda _path: None, visible=visible)
    error = connection.ReconnectTimeout(
        connection.ReconnectObservation.SSH_NOT_AUTHENTICATED, "private SSH failure"
    )
    try:
        assert workflow.report_runtime_error(error, log) == ("failed", 1)
        assert "SSH was not authenticated" in visible.getvalue()
        assert "check the connection and retry" in visible.getvalue()
        assert "private SSH failure" not in visible.getvalue()
        assert "private SSH failure" not in capsys.readouterr().err
        assert log.path.read_text().count("private SSH failure") == 1
    finally:
        log.close("failed")


def test_nand_read_reports_measured_progress_without_exposing_backup_path(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    from io import StringIO  # noqa: PLC0415

    visible = StringIO()
    log = RunLog(tmp_path, protect=lambda _path: None, visible=visible)
    ticks = iter([0.0, 1.0, 2.0, 3.0])
    monkeypatch.setattr(nand_backup, "time", SimpleNamespace(monotonic=lambda: next(ticks)))

    def backup(_connect: object, output: Path, **options: object) -> Path:
        progress = options["progress"]
        assert callable(progress)
        progress(0, 16)
        progress(8, 16)
        progress(16, 16)
        return output

    class Phone:
        def stream_remote(
            self,
            session: dict[str, Any],
            command: str,
            destination: BinaryIO,
            *,
            timeout: float,
            progress: Callable[[int], None] | None = None,
        ) -> None:
            """Reject an unexpected transport call through this isolated backup boundary."""
            del session, command, destination, timeout, progress
            pytest.fail("the controlled backup does not open a remote stream")

    monkeypatch.setattr(nand_backup, "backup_nand", backup)
    try:
        nand_backup.read_nand_backup(
            (Phone(), {}),
            {"nand": {"raw_device": "/dev/raw-nand"}, "target": "phone"},
            tmp_path,
            log,
            output=tmp_path / "private-nand.bin",
        )
    finally:
        log.close("success")
    records = [
        json.loads(line.split(" ", 1)[1])
        for line in log.path.read_text().splitlines()
        if line.split(" ", 1)[1].startswith('{"event":')
    ]
    assert [event["stage"] for event in records] == [
        "identifying",
        "reading",
        "reading",
        "reading",
    ]
    assert [event["completed"] for event in records[1:]] == [0, 8, 16]
    assert all(event["total"] == 16 and event["unit"] == "bytes" for event in records[1:])
    assert "private-nand.bin" not in visible.getvalue()
