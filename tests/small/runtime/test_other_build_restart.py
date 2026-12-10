# SPDX-License-Identifier: GPL-2.0-only
"""Replace another build's live RAM session in this launcher's own scope."""

from __future__ import annotations

import hashlib
import json
import subprocess
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace
from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli.runtime import boot, workflow
from fplinux_cli.runtime import phone_data as phone_data_runtime
from fplinux_cli.runtime.bundle import ValidatedBundle
from fplinux_cli.runtime.events import RunLog
from fplinux_cli.runtime.operations import RunRequest
from fplinux_cli.runtime.ssh import transport as ssh_transport

from tests.ssh_transport_support import create_ready_session

if TYPE_CHECKING:
    from collections.abc import Callable, Iterator

CAPSULE = b"fitted calibration capsule"
PREPARED_IDENTITY = hashlib.sha256(CAPSULE).hexdigest()
DEBUG_GENERATION = "8" * 64
RELEASE_GENERATION = "d" * 64
CURRENT_INSTALLATION = "0" * 64
OTHER_INSTALLATION = "1" * 64
DESTINATION_MASK = 0xF


def _write_session(
    root: Path,
    *,
    session_id: bytes,
    generation: str,
    prepared_data_sha256: str | None,
) -> dict[str, Any]:
    """Publish one valid saved session under the same layout a launcher writes."""
    session = create_ready_session(root, session_id=session_id)
    session["bundle_generation"] = generation
    session["prepared_data_sha256"] = prepared_data_sha256
    directory = Path(session["private_key"]).parent
    (directory / "session.json").write_text(json.dumps(session), encoding="utf-8")
    current = root / "current"
    current.mkdir(mode=0o700, exist_ok=True)
    record = current / "phone.json"
    record.write_text(json.dumps(session), encoding="utf-8")
    record.chmod(0o600)
    return session


@pytest.fixture
def admitted(tmp_path: Path) -> ValidatedBundle:
    """Select the release build whose image will replace the live session."""
    return ValidatedBundle(
        tmp_path,
        {
            "target": "phone",
            "profile": None,
            "build_type": "release",
            "release_id": "123456789abc",
            "assets": {"warm-fdl1": "assets/warm.bin"},
            "service": None,
            "identity": {"target": {"display_name": "Test phone"}},
            "adapter": {"boot_instructions": "Connect the powered-off phone"},
            "device_data": {},
        },
        RELEASE_GENERATION,
        "b" * 64,
        None,
    )


@pytest.fixture(autouse=True)
def prepared_data(monkeypatch: pytest.MonkeyPatch) -> None:
    """Supply one admitted phone-data capsule through the real content identity."""
    monkeypatch.setattr(
        phone_data_runtime,
        "device_data_spec",
        lambda *_args, **_kwargs: SimpleNamespace(nand=None),
    )
    monkeypatch.setattr(phone_data_runtime, "selected_phone_data", lambda *_args, **_kwargs: {})
    monkeypatch.setattr(phone_data_runtime, "selected_capsule", lambda _selected: CAPSULE)
    monkeypatch.setattr(phone_data_runtime, "feature_mask", lambda *_args: DESTINATION_MASK)
    monkeypatch.setattr("fplinux_cli.runtime.workflow.os.isatty", lambda _fd: False)


@pytest.fixture
def runtime_log(tmp_path: Path) -> Iterator[RunLog]:
    root = tmp_path / "logs"
    root.mkdir()
    log = RunLog(root, protect=lambda _path: None)
    try:
        yield log
    finally:
        log.close("success")


def _checkout_root(tmp_path: Path, installation: str) -> Path:
    return tmp_path / "managed/runtime/checkouts" / installation / "phone"


def _run(
    admitted: ValidatedBundle,
    *,
    data: Path,
    log: RunLog,
    allow_other_build: bool,
    phone_data: Path,
) -> str:
    return workflow._run_phone(  # noqa: SLF001 -- shared restart selection boundary.
        RunRequest(
            warm_restart=True,
            allow_other_build=allow_other_build,
            phone_data=phone_data,
        ),
        admitted,
        data,
        log,
        lambda _stage: None,
    )


def test_strict_warm_restart_rejects_a_live_session_from_another_generation(
    tmp_path: Path,
    admitted: ValidatedBundle,
    runtime_log: RunLog,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """The default policy still requires the selected build's own session."""
    current = _checkout_root(tmp_path, CURRENT_INSTALLATION)
    _write_session(
        current / "session",
        session_id=bytes.fromhex("11" * 32),
        generation=DEBUG_GENERATION,
        prepared_data_sha256=PREPARED_IDENTITY,
    )
    booted: list[object] = []
    monkeypatch.setattr(boot, "boot_connection", lambda *_args, **options: booted.append(options))

    with pytest.raises(SystemExit, match="different build"):
        _run(
            admitted,
            data=current,
            log=runtime_log,
            allow_other_build=False,
            phone_data=tmp_path / "store",
        )
    assert booted == []


@pytest.mark.parametrize(
    ("source_generation", "destination_generation", "destination_build_type"),
    [
        pytest.param(DEBUG_GENERATION, RELEASE_GENERATION, "release", id="debug-to-release"),
        pytest.param(RELEASE_GENERATION, DEBUG_GENERATION, "debug", id="release-to-debug"),
    ],
)
def test_other_build_restart_replaces_either_build_in_the_same_scope(  # noqa: PLR0913 -- fixtures and direction inputs.
    tmp_path: Path,
    admitted: ValidatedBundle,
    runtime_log: RunLog,
    monkeypatch: pytest.MonkeyPatch,
    *,
    source_generation: str,
    destination_generation: str,
    destination_build_type: str,
) -> None:
    """The destination build type chooses the image; the saved source build is replaced."""
    destination = replace(
        admitted,
        generation=destination_generation,
        runtime={**admitted.runtime, "build_type": destination_build_type},
    )
    current = _checkout_root(tmp_path, CURRENT_INSTALLATION)
    source = _write_session(
        current / "session",
        session_id=bytes.fromhex("22" * 32),
        generation=source_generation,
        prepared_data_sha256=PREPARED_IDENTITY,
    )
    authenticated: list[str] = []
    purposes: list[int] = []
    destinations: list[str] = []
    booted: list[tuple[boot.RestartSource | None, str | None, int]] = []

    def present(candidate: dict[str, Any], **_options: object) -> bool:
        return bool(candidate["usb_serial"] == source["usb_serial"])

    def reacquire(
        candidate: dict[str, Any], *, expected_device_identity: str | None
    ) -> dict[str, Any]:
        assert expected_device_identity is None
        authenticated.append(candidate["usb_serial"])
        return {**candidate, "interface": "usb9", "status": "ready"}

    def features(
        _connection: tuple[Any, dict[str, Any]],
        *,
        expected_features: int | None,
        expected_boot_purpose: int,
    ) -> None:
        assert expected_features == DESTINATION_MASK
        assert expected_boot_purpose == 0
        purposes.append(expected_boot_purpose)

    def boot_connection(  # noqa: PLR0913 -- capture the restart handoff inputs.
        selected: ValidatedBundle,
        _session_root: Path,
        _log: RunLog,
        _emit: Callable[[str], None],
        *,
        capsule: Path | None,
        prepared_data_sha256: str | None,
        loader_trace: bool,
        restart_from: boot.RestartSource | None = None,
        features: int,
        boot_purpose: int,
    ) -> tuple[object, dict[str, str]]:
        del capsule, loader_trace, features
        destinations.append(selected.generation)
        booted.append((restart_from, prepared_data_sha256, boot_purpose))
        return object(), {"status": "ready"}

    monkeypatch.setattr(ssh_transport, "usb_present", present)
    monkeypatch.setattr(ssh_transport, "reacquire_bound_session", reacquire)
    monkeypatch.setattr(boot, "require_boot_features", features)
    monkeypatch.setattr(
        boot,
        "reconnect_live_bundle",
        lambda *_args, **_options: pytest.fail("must not use the strict reconnect"),
    )
    monkeypatch.setattr(boot, "boot_connection", boot_connection)

    outcome = _run(
        destination,
        data=current,
        log=runtime_log,
        allow_other_build=True,
        phone_data=tmp_path / "store",
    )

    assert outcome == "completed"
    assert authenticated == [source["usb_serial"]]
    assert purposes == [0]
    assert destinations == [destination_generation]
    assert len(booted) == 1
    restart_from, prepared_data_sha256, boot_purpose = booted[0]
    assert isinstance(restart_from, boot.RestartSource)
    assert restart_from.mode == "ram"
    assert restart_from.connection[1]["usb_serial"] == source["usb_serial"]
    assert restart_from.connection[1]["bundle_generation"] == source_generation
    assert restart_from.connection[1]["interface"] == "usb9"
    assert prepared_data_sha256 == PREPARED_IDENTITY
    assert boot_purpose == 0


def test_other_build_restart_ignores_a_live_session_in_another_scope(
    tmp_path: Path,
    admitted: ValidatedBundle,
    runtime_log: RunLog,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """Sessions saved by another checkout are not eligible for replacement."""
    other = _checkout_root(tmp_path, OTHER_INSTALLATION)
    source = _write_session(
        other / "session",
        session_id=bytes.fromhex("22" * 32),
        generation=DEBUG_GENERATION,
        prepared_data_sha256=PREPARED_IDENTITY,
    )
    monkeypatch.setattr(
        ssh_transport,
        "usb_present",
        lambda candidate, **_options: candidate["usb_serial"] == source["usb_serial"],
    )
    monkeypatch.setattr(
        ssh_transport,
        "reacquire_bound_session",
        lambda *_args, **_options: pytest.fail("must not authenticate another scope"),
    )
    monkeypatch.setattr(
        boot, "reconnect_live_bundle", lambda *_args, **_options: pytest.fail("strict fallback")
    )
    monkeypatch.setattr(
        boot, "boot_connection", lambda *_args, **_options: pytest.fail("cold boot")
    )

    with pytest.raises(SystemExit, match="No known live phone connection"):
        _run(
            admitted,
            data=_checkout_root(tmp_path, CURRENT_INSTALLATION),
            log=runtime_log,
            allow_other_build=True,
            phone_data=tmp_path / "store",
        )


def test_other_build_restart_refuses_different_prepared_phone_data_before_authentication(
    tmp_path: Path,
    admitted: ValidatedBundle,
    runtime_log: RunLog,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """The fitted capsule identity is checked before any restart or remote action."""
    current = _checkout_root(tmp_path, CURRENT_INSTALLATION)
    source = _write_session(
        current / "session",
        session_id=bytes.fromhex("22" * 32),
        generation=DEBUG_GENERATION,
        prepared_data_sha256="e" * 64,
    )
    monkeypatch.setattr(
        ssh_transport,
        "usb_present",
        lambda candidate, **_options: candidate["usb_serial"] == source["usb_serial"],
    )
    monkeypatch.setattr(
        ssh_transport,
        "reacquire_bound_session",
        lambda *_args, **_options: pytest.fail("authentication must not start"),
    )
    monkeypatch.setattr(
        boot, "boot_connection", lambda *_args, **_options: pytest.fail("must not restart")
    )

    with pytest.raises(SystemExit, match="different prepared phone data"):
        _run(
            admitted,
            data=current,
            log=runtime_log,
            allow_other_build=True,
            phone_data=tmp_path / "store",
        )


def test_other_build_restart_refuses_a_source_with_a_different_feature_mask(
    tmp_path: Path,
    admitted: ValidatedBundle,
    runtime_log: RunLog,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """The running source must expose the destination build's hardware gates."""
    current = _checkout_root(tmp_path, CURRENT_INSTALLATION)
    source = _write_session(
        current / "session",
        session_id=bytes.fromhex("22" * 32),
        generation=DEBUG_GENERATION,
        prepared_data_sha256=PREPARED_IDENTITY,
    )
    monkeypatch.setattr(
        ssh_transport,
        "usb_present",
        lambda candidate, **_options: candidate["usb_serial"] == source["usb_serial"],
    )
    monkeypatch.setattr(
        ssh_transport,
        "reacquire_bound_session",
        lambda candidate, **_options: {**candidate, "interface": "usb9"},
    )

    def run_remote(
        _session: dict[str, Any], command: str, **_options: object
    ) -> subprocess.CompletedProcess[str]:
        assert "fplinux,features" in command
        return subprocess.CompletedProcess(command, 0, " 00 00 00 07\n 00 00 00 00\n", "")

    monkeypatch.setattr(ssh_transport, "run_remote", run_remote)
    monkeypatch.setattr(
        boot, "boot_connection", lambda *_args, **_options: pytest.fail("must not restart")
    )

    with pytest.raises(SystemExit, match="different boot features or purpose"):
        _run(
            admitted,
            data=current,
            log=runtime_log,
            allow_other_build=True,
            phone_data=tmp_path / "store",
        )
