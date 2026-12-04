# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the authenticated command and generated binary transfer with a local SSH peer."""

from __future__ import annotations

import hashlib
import json
import shlex
import tarfile
from functools import partial
from pathlib import Path
from shutil import copyfile
from subprocess import CompletedProcess as ProcessResult
from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli.artifacts.card_kit import read_card_layout
from fplinux_cli.runtime import card_update
from fplinux_cli.runtime.card import SdCard
from fplinux_cli.runtime.events import RunLog
from fplinux_cli.runtime.ssh import transport

from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Callable, Iterator

    from fplinux_cli.artifacts.card_kit import CardLayout

_PEER = Path(__file__).parent / "fixtures/card-update/ssh-peer.sh"
_REMOTE = "/tmp/fplinux-card-update.TEST0123"  # noqa: S108 -- fixture reports a remote path.
_CARD = SdCard(device="/dev/mmcblk1", bytes=32 * 1024**2)


@pytest.fixture
def layout(tmp_path: Path) -> CardLayout:
    """Describe a fixed FAT partition and the minimum system partition size."""
    record = {
        "target": "example-target",
        "release_id": "222222222222",
        "release_version": "1.0.1",
        "disk_signature": 0x46504C58,
        "boot_offset": 1048576,
        "boot_size": 4194304,
        "root_offset": 5242880,
        "root_size": 4194304,
        "boot_prefix_size": 2097152,
        "boot_sha256": "a" * 64,
        "root_sha256": "b" * 64,
        "fit_filename": "FPLINUX.ITB",
        "fit_ramdisk_offset": 40,
        "fit_ramdisk_size": 5120,
        "fit_hash_offset": 80,
    }
    (tmp_path / "layout.json").write_text(json.dumps(record), encoding="ascii")
    return read_card_layout(tmp_path)


@pytest.fixture
def log(tmp_path: Path) -> Iterator[RunLog]:
    """Retain user warnings and peer diagnostics in the normal runtime log."""
    run = RunLog(tmp_path, protect=lambda path: path.chmod(0o700))
    yield run
    run.close("finished")


@pytest.fixture
def payload(tmp_path: Path) -> dict[str, Path]:
    """Separate the bulk payload from the local reader tool directory."""
    result = {}
    for name, data in (
        ("root.ext4.xz", bytes(range(256)) * 8192),
        ("board.tar", b"board archive"),
        ("personal.tar", b"personal archive"),
        ("board.sha256", b"board member checksums"),
        ("fit.itb", b"new system FIT"),
        ("apk-state.tar", b"target APK database"),
        ("apks/Packages.adb", b"release package inventory"),
        ("apks/fplinux-build.rsa.pub", b"release public key"),
        ("apks/example-1.apk", b"example release package"),
    ):
        path = tmp_path / name
        path.parent.mkdir(exist_ok=True)
        path.write_bytes(data)
        result[name] = path
    manifest = tmp_path / "personal.manifest"
    manifest.write_text(
        "features=0\n"
        + json.dumps(
            {
                "archive_sha256": hashlib.sha256(result["personal.tar"].read_bytes()).hexdigest(),
                "fit_sha256": hashlib.sha256(result["fit.itb"].read_bytes()).hexdigest(),
                "groups": {},
            },
            sort_keys=True,
            separators=(",", ":"),
        )
        + "\n",
        encoding="ascii",
    )
    result[manifest.name] = manifest
    return result


@pytest.fixture
def remote(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Path:
    """Replace USB/session discovery and SSH with a local process, watching remote calls."""
    remote = tmp_path / "reader"
    remote.mkdir()
    tools = tmp_path / "tools"
    tools.mkdir()
    for variable, name in (
        ("CARD_SLOTS", "card-slots.sh"),
        ("CARD_UPDATE_STAGE", "update-card.sh"),
        ("CARD_APK_WORLD", "card-apk-world.sh"),
    ):
        script = tools / name
        script.write_bytes(b"controlled tool fixture\n")
        monkeypatch.setattr(card_update, variable, script)
    peer = tools / "ssh"
    copyfile(_PEER, peer)
    peer.chmod(0o700)

    def control(session: dict[str, Any], command: str, **_kwargs: object) -> ProcessResult[str]:
        with (remote / "control").open("a", encoding="ascii") as stream:
            stream.write(f"{command}\n")
        if command == "mktemp -d /tmp/fplinux-card-update.XXXXXXXX":
            return ProcessResult(command, 0, f"{_REMOTE}\n", "")
        if command.startswith("/usr/libexec/fplinux/preparation "):
            return ProcessResult(command, 0, "", "")
        return run_process(
            [str(peer), "-T", session["scenario"], str(remote), command],
            name="run local authenticated reader peer",
            timeout=5,
        )

    def upload(
        _session: dict[str, Any],
        local: str,
        destination: str,
        *,
        diagnostic: Callable[[str], None],
    ) -> None:
        assert destination == f"{_REMOTE}/{Path(local).name}"
        copyfile(local, remote / Path(local).name)
        diagnostic(f"upload verified: {local} -> {destination}")

    def arguments(session: dict[str, Any], command: str) -> list[str]:
        return [str(peer), session["scenario"], str(remote), command]

    monkeypatch.setattr(transport, "validate_session", lambda session: session)
    monkeypatch.setattr(transport, "ssh_argv", arguments)
    monkeypatch.setattr(transport, "run_remote", control)
    monkeypatch.setattr(transport, "upload", upload)
    return remote


def test_update_uploads_apk_preflight_then_streams_the_payload_once(
    remote: Path,
    layout: CardLayout,
    payload: dict[str, Path],
    log: RunLog,
    capsys: pytest.CaptureFixture[str],
) -> None:
    """One authenticated command receives the actual archive and its remote destination."""
    assert card_update.update_card(
        (transport, {"scenario": "transfer"}), _CARD, layout, assets=payload, log=log
    )
    assert {path.name for path in remote.iterdir()} == {
        "card-slots.sh",
        "card-update-reader.sh",
        "card-apk-world.sh",
        "card-install-verify.sh",
        "card-progress.sh",
        "update-card.sh",
        "transfer.sha256",
        "apk-preflight.tar",
        "personal.manifest",
        "control",
        "command",
        "preflight",
        "bulk",
        "received",
    }
    preflight = {
        "apk-state.tar": "apk-state.tar",
        "Packages.adb": "apks/Packages.adb",
        "fplinux-build.rsa.pub": "apks/fplinux-build.rsa.pub",
    }
    with tarfile.open(remote / "apk-preflight.tar", "r:") as archive:
        assert set(archive.getnames()) == preflight.keys()
        for name, original in preflight.items():
            stream = archive.extractfile(name)
            assert stream is not None
            with stream:
                assert stream.read() == payload[original].read_bytes()
    bulk = set(payload) - set(preflight.values())
    received = remote / "received"
    assert set((remote / "bulk").read_text(encoding="ascii").splitlines()) == bulk
    for name in set(payload) - {"apk-state.tar"}:
        assert (received / name).read_bytes() == payload[name].read_bytes()
    command = shlex.split((remote / "command").read_text(encoding="ascii"))
    assert command[:11] == [
        "sh",
        f"{_REMOTE}/card-update-reader.sh",
        "update",
        "/dev/mmcblk1",
        "example-target",
        "222222222222",
        "1179667544",
        "2048",
        "8192",
        "10240",
        "8192",
    ]
    assert "was written and the card unmounted" in log.path.read_text(encoding="utf-8")
    diagnostics = log.path.read_text(encoding="utf-8")
    assert "upload verified:" in diagnostics
    output = capsys.readouterr()
    assert "upload verified:" not in output.out + output.err
    assert "Writing the system card: 4 / 8 bytes" in diagnostics
    assert '"stage":"card-writing","state":"running"' in diagnostics
    assert '"completed":4,"total":8,"unit":"bytes"' in diagnostics
    assert '"stage":"card-syncing","state":"running","scope":"step"}' in diagnostics


@pytest.mark.parametrize("pending", [False, True], ids=["confirmed", "pending"])
def test_exact_selected_update_is_read_only_and_reports_first_boot_state(
    remote: Path,
    layout: CardLayout,
    payload: dict[str, Path],
    log: RunLog,
    *,
    pending: bool,
) -> None:
    """KEEP: exact replay stops after preview and retains the selected ready state."""
    copyfile(payload["fit.itb"], remote / "active.fit")
    copyfile(payload["personal.manifest"], remote / "active.manifest")
    scenario = "already-pending" if pending else "already-active"
    assert (
        card_update.update_card(
            (transport, {"scenario": scenario}), _CARD, layout, assets=payload, log=log
        )
        is pending
    )
    assert not (remote / "received").exists()
    assert len((remote / "control").read_text().splitlines()) == 2
    diagnostics = log.path.read_text(encoding="utf-8")
    assert ("awaits its first confirmed boot" in diagnostics) is pending
    assert ("is already confirmed" in diagnostics) is (not pending)


def test_exact_selected_update_rejects_an_invalid_ready_record(
    remote: Path, layout: CardLayout, payload: dict[str, Path], log: RunLog
) -> None:
    copyfile(payload["fit.itb"], remote / "active.fit")
    copyfile(payload["personal.manifest"], remote / "active.manifest")
    with pytest.raises(SystemExit, match="differs from its confirmed boot"):
        card_update.update_card(
            (transport, {"scenario": "invalid-ready"}), _CARD, layout, assets=payload, log=log
        )
    assert not (remote / "received").exists()
    assert len((remote / "control").read_text().splitlines()) == 2


@pytest.mark.parametrize("changed", ["fit", "manifest"])
def test_update_rejects_an_already_selected_build_with_different_data(
    remote: Path, layout: CardLayout, payload: dict[str, Path], log: RunLog, changed: str
) -> None:
    copyfile(payload["fit.itb"], remote / "active.fit")
    copyfile(payload["personal.manifest"], remote / "active.manifest")
    path = payload["personal.manifest"]
    first, raw = path.read_text().splitlines()
    manifest = json.loads(raw)
    if changed == "fit":
        payload["fit.itb"].write_bytes(b"different personalized FIT")
        manifest["fit_sha256"] = hashlib.sha256(payload["fit.itb"].read_bytes()).hexdigest()
    else:
        manifest["groups"] = {"audio-profile": []}
    path.write_text(
        first + "\n" + json.dumps(manifest, sort_keys=True, separators=(",", ":")) + "\n"
    )

    with pytest.raises(SystemExit, match="active FIT or phone data differs"):
        card_update.update_card(
            (transport, {"scenario": "already-active"}), _CARD, layout, assets=payload, log=log
        )
    assert not (remote / "received").exists()


def test_update_reports_disconnect_without_restarting_the_writer(
    remote: Path, layout: CardLayout, payload: dict[str, Path], log: RunLog
) -> None:
    """The host cannot prove remote unmount after SSH loss and leaves cleanup to the reader."""
    with pytest.raises(SystemExit, match="reader outcome is unknown"):
        card_update.update_card(
            (transport, {"scenario": "disconnect"}), _CARD, layout, assets=payload, log=log
        )
    control = (remote / "control").read_text(encoding="ascii").splitlines()
    assert len(control) == 3
    assert " preview " in control[1]
    diagnostics = log.path.read_text(encoding="utf-8")
    assert "may still be working on the SD card" in diagnostics
    assert "connection lost during input" in diagnostics


def test_explicit_writer_failure_without_unmount_receipt_is_unknown(
    remote: Path, layout: CardLayout, payload: dict[str, Path], log: RunLog
) -> None:
    with pytest.raises(SystemExit, match="reader outcome is unknown"):
        card_update.update_card(
            (transport, {"scenario": "writer-failed"}),
            _CARD,
            layout,
            assets=payload,
            log=log,
        )
    assert "may still be working on the SD card" in log.path.read_text()
    assert len((remote / "control").read_text().splitlines()) == 3


@pytest.mark.parametrize(
    "case",
    [
        pytest.param(("update", "signal-after-apk"), id="update-signal"),
        pytest.param(("update", "loss-after-apk"), id="update-ssh-loss"),
        pytest.param(("update", "killed-after-apk"), id="update-local-signal"),
        pytest.param(("rollback", "signal-after-apk"), id="rollback-signal"),
        pytest.param(("rollback", "loss-after-apk"), id="rollback-ssh-loss"),
        pytest.param(("rollback", "killed-after-apk"), id="rollback-local-signal"),
    ],
)
def test_interrupted_card_operation_does_not_report_prior_apk_success_as_failure(
    remote: Path,
    layout: CardLayout,
    payload: dict[str, Path],
    log: RunLog,
    case: tuple[str, str],
) -> None:
    action, scenario = case
    connection: tuple[Any, dict[str, Any]] = (transport, {"scenario": scenario})
    operation: Callable[[], bool | None]
    if action == "update":
        operation = partial(
            card_update.update_card, connection, _CARD, layout, assets=payload, log=log
        )
    else:
        operation = partial(
            card_update.rollback_card, connection, _CARD, layout, build_id="111111111111", log=log
        )
    with pytest.raises(SystemExit, match="reader outcome is unknown") as failure:
        operation()

    assert "OK:" not in str(failure.value)
    diagnostics = log.path.read_text(encoding="utf-8")
    assert "  Preparing packages\nOK: 40.3 MiB in 102 packages\n\n" in diagnostics
    assert "may still be working on the SD card" in diagnostics
    control = (remote / "control").read_text(encoding="ascii").splitlines()
    assert control[0] == "mktemp -d /tmp/fplinux-card-update.XXXXXXXX"
    assert len(control) == (3 if action == "update" else 2)
    command = shlex.split((remote / "command").read_text(encoding="ascii"))
    assert command[2:6] == [
        action,
        "/dev/mmcblk1",
        "example-target",
        "222222222222" if action == "update" else "111111111111",
    ]


def test_update_reports_the_package_rejected_before_bulk_extraction(
    remote: Path, layout: CardLayout, payload: dict[str, Path], log: RunLog
) -> None:
    with pytest.raises(SystemExit, match="third-party: no APK in the new release"):
        card_update.update_card(
            (transport, {"scenario": "preflight-rejected"}), _CARD, layout, assets=payload, log=log
        )
    assert not (remote / "received").exists()


@pytest.mark.parametrize("answer", [None, False], ids=["noninteractive", "declined"])
def test_feature_loss_without_consent_stops_after_read_only_preview(
    remote: Path,
    layout: CardLayout,
    payload: dict[str, Path],
    log: RunLog,
    *,
    answer: bool | None,
) -> None:
    observed: list[card_update.CardFeatureChange] = []

    def confirm(change: card_update.CardFeatureChange) -> bool:
        observed.append(change)
        return bool(answer)

    with pytest.raises(SystemExit, match="available features would be lost"):
        card_update.update_card(
            (transport, {"scenario": "lost-feature"}),
            _CARD,
            layout,
            assets=payload,
            log=log,
            confirm_feature_loss=None if answer is None else confirm,
        )
    assert not (remote / "received").exists()
    control = (remote / "control").read_text().splitlines()
    assert len(control) == 4
    assert "--stage card-consent" in control[-2]
    assert "--stage cancelled" in control[-1]
    if answer is not None:
        assert len(observed) == 1
        assert observed[0].active_build_id == "111111111111"
        assert (observed[0].previous_features, observed[0].candidate_features) == (1, 0)
        assert (
            observed[0].candidate_manifest_sha256
            == hashlib.sha256(payload["personal.manifest"].read_bytes()).hexdigest()
        )


@pytest.mark.parametrize("changed", [False, True], ids=["accepted", "active-changed"])
def test_feature_loss_consent_is_bound_to_the_previewed_card_and_system(
    remote: Path,
    layout: CardLayout,
    payload: dict[str, Path],
    log: RunLog,
    *,
    changed: bool,
) -> None:
    observed: list[card_update.CardFeatureChange] = []

    def confirm(change: card_update.CardFeatureChange) -> bool:
        observed.append(change)
        return True

    scenario = "changed-after-consent" if changed else "lost-feature"
    action = partial(
        card_update.update_card,
        (transport, {"scenario": scenario}),
        _CARD,
        layout,
        assets=payload,
        log=log,
        confirm_feature_loss=confirm,
    )
    if changed:
        with pytest.raises(SystemExit, match="selected system changed after the update preview"):
            action()
        assert not (remote / "received").exists()
    else:
        action()
        assert (remote / "received").is_dir()
    assert len(observed) == 1
    command = shlex.split((remote / "command").read_text())
    assert command[-5:] == [
        observed[0].active_slot,
        observed[0].active_build_id,
        observed[0].active_fit_sha256,
        observed[0].active_manifest_sha256,
        "allow-loss",
    ]


@pytest.mark.parametrize("scenario", ["wrong-update-build", "wrong-update-action", "extra-output"])
@pytest.mark.usefixtures("remote")
def test_update_rejects_unrelated_or_ambiguous_confirmation(
    layout: CardLayout, payload: dict[str, Path], log: RunLog, scenario: str
) -> None:
    with pytest.raises(SystemExit, match="invalid system card update result"):
        card_update.update_card(
            (transport, {"scenario": scenario}), _CARD, layout, assets=payload, log=log
        )

    diagnostics = log.path.read_text(encoding="utf-8")
    assert "may still be working on the SD card" in diagnostics
    assert "was written and the card unmounted" not in diagnostics


@pytest.mark.parametrize("scenario", ["rollback", "wrong-rollback-action"])
def test_rollback_accepts_only_a_rollback_receipt_for_the_requested_build(
    remote: Path, layout: CardLayout, log: RunLog, scenario: str
) -> None:
    connection = (transport, {"scenario": scenario})
    if scenario == "rollback":
        card_update.rollback_card(connection, _CARD, layout, build_id="111111111111", log=log)
    else:
        with pytest.raises(SystemExit, match="invalid system card rollback result"):
            card_update.rollback_card(connection, _CARD, layout, build_id="111111111111", log=log)

    command = shlex.split((remote / "command").read_text(encoding="ascii"))
    assert (remote / "card-progress.sh").read_bytes() == card_update.CARD_PROGRESS.read_bytes()
    assert command[2:6] == ["rollback", "/dev/mmcblk1", "example-target", "111111111111"]
    diagnostics = log.path.read_text(encoding="utf-8")
    assert ("was selected and the card unmounted" in diagnostics) is (scenario == "rollback")
