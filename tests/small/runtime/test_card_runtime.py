# SPDX-License-Identifier: GPL-2.0-only
"""Exercise card consent and reuse at the runtime's authenticated reader boundary."""

from __future__ import annotations

import hashlib
import ipaddress
import json
import shlex
import subprocess
import tarfile
from base64 import b64encode
from contextlib import nullcontext
from io import BytesIO
from pathlib import Path
from types import SimpleNamespace
from typing import TYPE_CHECKING, Any, Literal, cast

import pytest
from fplinux_cli.cli import card as checkout_card
from fplinux_cli.cli.dispatch import command_action
from fplinux_cli.cli.parser import create_parser
from fplinux_cli.device_data import inputs, store
from fplinux_cli.runtime import boot, card, card_access, card_update, live, phone_data, workflow
from fplinux_cli.runtime.bundle import ValidatedBundle
from fplinux_cli.runtime.card_update import refusal_reason
from fplinux_cli.runtime.events import RunLog
from fplinux_cli.runtime.operations import BundlePaths, CardRequest, execute_operation
from fplinux_cli.runtime.ssh import commands

if TYPE_CHECKING:
    from collections.abc import Callable
    from typing import IO

CID = "f" * 32
TARGET = "inoi-240-modern-4g"
RELEASE = "123456789abc"
MIB = 1024**2
HOST_KEY = b64encode(b"\x00\x00\x00\x0bssh-ed25519\x00\x00\x00\x20" + bytes(range(32))).decode()
CLIENT_KEY = b"AAAAC3NzaC1lZDI1NTE5AAAAIGtra2tra2tra2tra2tra2tra2tra2tra2tra2tra2tr"
_INSPECT_WORK = "/tmp/fplinux-card-update.TEST1234"  # noqa: S108 -- fake remote directory.


def _inspection_transport(session: dict[str, str], calls: list[str]) -> SimpleNamespace:
    """Simulate the authenticated reader's card inspection transport."""

    def remote(actual: object, command: str, **_options: object) -> SimpleNamespace:
        assert actual is session
        if "/sys/block/mmcblk" in command:
            calls.append("list cards")
            return SimpleNamespace(returncode=0, stdout="/dev/mmcblk0 8192\n")
        if command.startswith("mktemp "):
            calls.append("create inspection")
            return SimpleNamespace(returncode=0, stdout=f"{_INSPECT_WORK}\n")
        if command.startswith("sh "):
            assert shlex.split(command) == [
                "sh",
                f"{_INSPECT_WORK}/card-inspect.sh",
                "/dev/mmcblk0",
                TARGET,
            ]
            calls.append("inspect card")
            return SimpleNamespace(
                returncode=0,
                stdout="Writer lock: available\nSystem contents: not inspected\n",
            )
        if command.startswith("rm -f "):
            calls.append("clean inspection")
            return SimpleNamespace(returncode=0)
        pytest.fail(f"unexpected reader command: {command}")

    def upload(
        actual: object, source: str, destination: str, *, diagnostic: Callable[[str], None]
    ) -> None:
        assert actual is session
        name = Path(source).name
        assert name in {"card-inspect.sh", "card-slots.sh"}
        assert destination == f"{_INSPECT_WORK}/{name}"
        calls.append(f"upload {name}")
        diagnostic(f"uploaded {name}")

    return SimpleNamespace(run_remote=remote, upload=upload)


def _card_admitted(bundle: Path) -> ValidatedBundle:
    return ValidatedBundle(
        bundle,
        {
            "target": TARGET,
            "identity": {"target": {"display_name": "Fixture phone"}},
            "profile": None,
            "build_type": "release",
            "release_id": RELEASE,
            "adapter": {"boot_instructions": "Connect the phone"},
            "device_data": {"groups": {"audio-profile": []}, "marlin2_features": None},
        },
        "a" * 64,
        "b" * 64,
        None,
    )


@pytest.fixture
def bundle(tmp_path: Path) -> Path:
    """Create an inventoried kit with a bounded card layout."""
    kit = tmp_path / "card"
    kit.mkdir()
    layout = {
        "target": TARGET,
        "release_id": RELEASE,
        "release_version": "1.0.0",
        "boot_offset": MIB,
        "disk_signature": 0x46504C58,
        "boot_size": 2 * MIB,
        "root_offset": 3 * MIB,
        "root_size": MIB,
        "boot_prefix_size": 2 * MIB,
        "boot_sha256": "a" * 64,
        "root_sha256": "b" * 64,
        "fit_filename": "FPLINUX.ITB",
        "fit_ramdisk_offset": 64,
        "fit_ramdisk_size": 5120,
        "fit_hash_offset": 4192,
    }
    members = dict.fromkeys(
        (
            "boot.xz",
            "root.ext4.xz",
            "board.tar",
            "fit.itb",
            "apk-state.tar",
        ),
        b"staged asset",
    )
    members["layout.json"] = json.dumps(layout).encode()
    members["default-apps"] = b"fplinux-notes\n"
    members["apks/Packages.adb"] = b"signed index"
    members["apks/fplinux-build.rsa.pub"] = b"release public key"
    members["apks/fplinux-notes.apk"] = b"notes package"
    records = {}
    for name, contents in members.items():
        (kit / name).parent.mkdir(exist_ok=True)
        (kit / name).write_bytes(contents)
        records[f"card/{name}"] = {
            "size": len(contents),
            "sha256": hashlib.sha256(contents).hexdigest(),
        }
    (tmp_path / "build-manifest.json").write_text(
        json.dumps(
            {"target": TARGET, "release_id": RELEASE, "release_version": "1.0.0", "files": records}
        ),
        encoding="utf-8",
    )
    return tmp_path


@pytest.mark.parametrize(
    "asset",
    [
        "board.tar",
        "default-apps",
        "apk-state.tar",
        "apks/Packages.adb",
        "apks/fplinux-build.rsa.pub",
        "apks/fplinux-notes.apk",
    ],
)
def test_card_kit_damage_fails_before_opening_reader(
    bundle: Path, monkeypatch: pytest.MonkeyPatch, asset: str
) -> None:
    (bundle / "card" / asset).write_bytes(b"broken asset")
    admissions: list[Path] = []
    monkeypatch.setattr(workflow, "host_preflight", lambda: None)

    def admit(path: Path) -> ValidatedBundle:
        admissions.append(path)
        return _card_admitted(bundle)

    monkeypatch.setattr(workflow, "admit_bundle", admit)
    monkeypatch.setattr(workflow, "_run_phone", lambda *_a, **_kw: pytest.fail("started reader"))

    result = card.run_card(
        CardRequest(),
        bundle,
        bundle / "data",
        bundle / "logs",
        confirm=lambda _card, _mask: True,
    )

    assert result == 1
    assert admissions == [bundle]
    log = next((bundle / "logs").glob("*/runtime.log")).read_text()
    assert "differs from its build manifest" in log
    assert asset in log


def test_card_writer_binds_the_once_admitted_bundle_before_the_reader(
    bundle: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    steps: list[str] = []
    admitted = _card_admitted(bundle)
    verify = card.load_verified_card_kit
    monkeypatch.setattr(workflow, "host_preflight", lambda: None)

    def admit(path: Path) -> ValidatedBundle:
        assert path == bundle
        steps.append("admit")
        return admitted

    def verify_kit(runtime: Path, assets: Path) -> object:
        assert runtime == assets == admitted.root
        steps.append("verify")
        return verify(runtime, assets)

    def install(*_args: object, **options: Any) -> None:  # noqa: ANN401 -- writer boundary.
        steps.append("writer")
        assert options["feature_mask_for"]({}) == 0

    def run(*_args: object, **options: Any) -> str:  # noqa: ANN401 -- reader boundary.
        steps.append("reader")
        options["install_card"]((None, {}), {}, None)
        return "completed"

    monkeypatch.setattr(workflow, "admit_bundle", admit)
    monkeypatch.setattr(card, "load_verified_card_kit", verify_kit)
    monkeypatch.setattr(card, "_install_card", install)
    monkeypatch.setattr(workflow, "_run_phone", run)

    assert (
        card.run_card(
            CardRequest(),
            bundle,
            bundle / "data",
            bundle / "logs",
            confirm=lambda _card, _mask: True,
        )
        == 0
    )
    assert steps == ["admit", "verify", "reader", "writer"]


@pytest.mark.parametrize("action", ["inspect", "install"])
def test_card_operation_uses_existing_journal_for_selected_paths(
    bundle: Path, monkeypatch: pytest.MonkeyPatch, action: Literal["inspect", "install"]
) -> None:
    """KEEP: dispatch and workflow share the frontend's single action journal."""
    logs = bundle / "logs"
    logs.mkdir()
    log = RunLog(logs, protect=lambda path: path.chmod(0o700))
    log.record("frontend action started")
    visited: list[str] = []
    admitted = _card_admitted(bundle)

    def run(
        request: CardRequest,
        actual: ValidatedBundle,
        data: Path,
        actual_log: RunLog,
        _emit: object,
        **options: object,
    ) -> str:
        assert request.action == action
        assert actual is admitted
        assert data == bundle / "data"
        assert actual_log is log
        assert callable(options["inspect_card" if action == "inspect" else "install_card"])
        actual_log.message("reader action")
        visited.append(action)
        return "completed"

    monkeypatch.setattr(workflow, "host_preflight", lambda: None)
    monkeypatch.setattr(workflow, "admit_bundle", lambda _bundle: admitted)
    monkeypatch.setattr(workflow, "_run_phone", run)
    paths = BundlePaths(bundle=bundle, data=bundle / "data", logs=logs, log=log)
    assert (
        execute_operation(
            CardRequest(action=action), paths, confirm_card=lambda _card, _mask: True
        )
        == 0
    )
    assert visited == [action]
    assert list(logs.iterdir()) == [log.directory]
    contents = log.path.read_text()
    assert "frontend action started" in contents
    assert "reader action" in contents


@pytest.mark.parametrize("warm_restart", [False, True], ids=["cold", "warm"])
def test_checkout_card_inspect_builds_and_resolves_only_the_ram_profile(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, *, warm_restart: bool
) -> None:
    parser, check_parser = create_parser((TARGET,))
    args = parser.parse_args(
        [
            "card",
            "inspect",
            TARGET,
            "--build-type",
            "debug",
            "--jobs",
            "2",
            *(["--card", CID, "--warm-restart"] if warm_restart else []),
        ]
    )
    ram = tmp_path / "ram"
    calls: list[str] = []

    def build(target: str, jobs: int, *, profile: str | None = None, **options: object) -> None:
        assert profile is None, "card inspect requested a system-card build"
        assert (target, jobs) == (TARGET, 2)
        assert options["build_type"] == "debug"
        assert options["include_device_data"] is False
        assert options.get("release_context") is None
        calls.append("build")

    def resolve(
        target: str, profile: str | None = None, *, build_type: str
    ) -> tuple[SimpleNamespace, dict[str, str]]:
        assert (target, profile, build_type) == (TARGET, None, "debug")
        calls.append("resolve")
        return SimpleNamespace(path=ram), {}

    def inspect(
        request: CardRequest, bundle: Path, data: Path, logs: Path, **options: object
    ) -> int:
        assert bundle == ram
        assert data.is_relative_to(tmp_path)
        assert logs == tmp_path / "logs/run" / TARGET
        assert request.action == "inspect"
        assert request.warm_restart is warm_restart
        assert request.card_cid == (CID if warm_restart else None)
        assert options.get("card_bundle") is None
        assert request.phone_data is None
        calls.append("inspect")
        return 0

    monkeypatch.setattr(checkout_card, "data_root", lambda _root: tmp_path)
    monkeypatch.setattr(
        checkout_card,
        "current_release_context",
        lambda *_args, **_kwargs: pytest.fail("card inspect requested an exact release"),
    )
    monkeypatch.setattr(checkout_card, "build", build)
    monkeypatch.setattr(checkout_card, "resolve_target_bundle", resolve)
    monkeypatch.setattr(card, "run_card", inspect)
    command_action(args, check_parser)()

    assert calls == ["build", "resolve", "inspect"]


@pytest.mark.parametrize(
    "scenario",
    [
        pytest.param(("sd", CID, None), id="old-system-build"),
        pytest.param(("sd", "e" * 32, "CID does not match"), id="different-mounted-card"),
        pytest.param(("usb", CID, "different boot entry"), id="usb-assisted-boot"),
    ],
)
def test_card_inspect_warm_restarts_only_the_authenticated_direct_sd_boot(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
    scenario: tuple[str, str, str | None],
) -> None:
    """Require the live mounted CID before opening a fresh RAM loader for the reader."""
    boot_entry, mounted_cid, error = scenario
    data = tmp_path / "runtime"
    runtime = {
        "target": TARGET,
        "identity": {"target": {"display_name": "Fixture"}, "platform": {"name": "ums9117"}},
        "adapter": {"boot_instructions": "Cold boot invitation"},
        "assets": {"warm-fdl1": "assets/warm.bin"},
        "build_type": "release",
        "release_id": RELEASE,
        "profile": None,
        "nand": {},
        "device_data": None,
    }
    admitted = ValidatedBundle(tmp_path, runtime, "a" * 64, "b" * 64, None)
    enrolled = {"target": TARGET, "usb_serial": "b" * 32, "host_key": HOST_KEY}
    reader = {"target": TARGET}
    steps: list[str] = []

    def enrolled_endpoint(target: str, cid: str, _windows: object) -> list[dict[str, str]]:
        assert (target, cid) == (TARGET, CID)
        return [enrolled]

    def card_remote(session: object, command: str, **_options: object) -> SimpleNamespace:
        assert session is enrolled
        assert "/usr/libexec/fplinux/card-boot inspect" in command
        steps.append("authenticate card")
        stdout = (
            f"6.12-fplinux-1212121212121212\n{'1' * 64}\n{boot_entry}\n0123456789ab\nslot=a\n"
            f"{TARGET}\n{mounted_cid}\n{'b' * 32}\n{HOST_KEY}\n"
        )
        return SimpleNamespace(returncode=0, stdout=stdout)

    transport = SimpleNamespace(
        usb_present=lambda session: session is enrolled, run_remote=card_remote
    )
    reader_connection = _inspection_transport(reader, steps), reader

    def start(
        actual: ValidatedBundle,
        session_root: Path,
        _log: object,
        emit: Callable[[str], None],
        **options: object,
    ) -> tuple[SimpleNamespace, dict[str, str]]:
        assert actual is admitted
        assert session_root == data / "reader/session"
        source = options["restart_from"]
        assert isinstance(source, boot.RestartSource)
        assert source.connection == (transport, enrolled)
        assert source.mode == "system-card"
        steps.append("boot RAM reader")
        emit("waiting-for-device")
        return reader_connection

    def reconnect(
        _admitted: ValidatedBundle, **options: object
    ) -> tuple[SimpleNamespace, dict[str, str]]:
        assert options["required"] is True
        assert options["session_root"] == data / "reader/session"
        steps.append("authenticate RAM reader")
        return reader_connection

    monkeypatch.setattr(workflow, "host_preflight", lambda: None)
    monkeypatch.setattr(workflow, "admit_bundle", lambda _path: admitted)
    monkeypatch.setattr(live, "enrolled_endpoints", enrolled_endpoint)
    monkeypatch.setattr(live, "ssh_transport", transport)
    monkeypatch.setattr(boot, "boot_connection", start)
    monkeypatch.setattr(boot, "reconnect_live_bundle", reconnect)

    status = card.run_card(
        CardRequest(action="inspect", card_cid=CID, warm_restart=True),
        tmp_path,
        data,
        tmp_path / "logs",
    )

    output = capsys.readouterr()
    if error is not None:
        assert status == 1
        assert error in output.err
        assert steps == ["authenticate card"]
    else:
        assert status == 0
        assert steps == [
            "authenticate card",
            "boot RAM reader",
            "authenticate RAM reader",
            "list cards",
            "create inspection",
            "upload card-inspect.sh",
            "upload card-slots.sh",
            "inspect card",
            "clean inspection",
        ]
        assert "Waiting for the running phone to restart into BootROM" in output.err
        assert "Cold boot invitation" not in output.err
        assert "SD card: 4 MiB" in output.err
        assert "Writer lock: available" in output.err
        assert "System contents: not inspected" in output.err


@pytest.mark.parametrize("inspect_only", [True, False])
def test_card_actions_report_capacity_and_only_install_calls_writer(
    bundle: Path, monkeypatch: pytest.MonkeyPatch, *, inspect_only: bool
) -> None:
    if inspect_only:
        (bundle / "card/boot.xz").unlink()
    session = {"session": "authenticated reader", "target": TARGET}
    listing = SimpleNamespace(returncode=0, stdout="/dev/mmcblk0 8192\n")
    messages: list[str] = []
    log = SimpleNamespace(
        message=messages.append, record=lambda _message: None, capture=nullcontext
    )
    progress_commands: list[str] = []

    def remote(_session: object, command: str, **_kwargs: object) -> SimpleNamespace:
        if command.startswith("/usr/libexec/fplinux/preparation "):
            progress_commands.append(command)
        if command == "cat /sys/block/mmcblk0/ro":
            return SimpleNamespace(returncode=0, stdout="0\n")
        return listing

    inspect_calls: list[str] = []
    transport = (
        _inspection_transport(session, inspect_calls)
        if inspect_only
        else SimpleNamespace(run_remote=remote)
    )
    visits: list[str] = []

    def write(
        connection: tuple[object, object], selected: card.SdCard, *_args: object, **_kwargs: object
    ) -> None:
        visits.append(selected.device)
        assert connection == (transport, session)
        assert selected.device == "/dev/mmcblk0"

    def start_reader(*_args: Any, **options: Any) -> int:  # noqa: ANN401 -- workflow peer.
        if inspect_only:
            assert "install_card" not in options
            options["inspect_card"]((transport, session), log)
        else:
            assert "inspect_card" not in options
            options["prepare_card"](_card_admitted(bundle))((transport, session), {}, log)
        return 0

    monkeypatch.setattr(card, "_write_card", write)
    monkeypatch.setattr(card, "run_phone", start_reader)
    result = card.run_card(
        CardRequest(
            action="inspect" if inspect_only else "install",
        ),
        bundle,
        bundle / "data",
        bundle / "logs",
        confirm=None if inspect_only else lambda _card, _mask: True,
    )

    assert result == 0
    expected_messages = ["SD card: 4 MiB"]
    if inspect_only:
        expected_messages += ["Writer lock: available", "System contents: not inspected"]
        assert "inspect card" in inspect_calls
    else:
        expected_messages += [
            "Shared files (FAT32 partition): 2 MiB",
            "FPLinux (ext4 partition): 1 MiB initially, 1 MiB after first-boot expansion",
        ]
    assert messages == expected_messages
    assert visits == ([] if inspect_only else ["/dev/mmcblk0"])
    assert progress_commands == (
        []
        if inspect_only
        else [
            (
                "/usr/libexec/fplinux/preparation --stage card-consent "
                "/run/fplinux-preparation-status"
            ),
            (
                "/usr/libexec/fplinux/preparation --stage card-sending "
                "/run/fplinux-preparation-status"
            ),
        ]
    )


@pytest.mark.parametrize("reader_present", [True, False], ids=["same-reader", "reader-lost"])
def test_card_inspect_requires_the_authenticated_service_reader(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
    *,
    reader_present: bool,
) -> None:
    ram = tmp_path / "ram"
    data = tmp_path / "runtime data"
    admitted = ValidatedBundle(
        ram,
        {
            "target": TARGET,
            "identity": {"target": {"display_name": "Fixture phone"}},
            "profile": None,
            "build_type": "release",
            "release_id": RELEASE,
            "adapter": {"boot_instructions": "Connect the phone"},
            "assets": {},
        },
        "a" * 64,
        "b" * 64,
        None,
    )
    session = {"session": "authenticated reader", "target": TARGET}
    calls: list[str] = []

    def start_reader(*_args: object, **_options: object) -> tuple[SimpleNamespace, dict[str, str]]:
        calls.append("start reader")
        return SimpleNamespace(), session

    def reconnect(
        actual: ValidatedBundle, **options: object
    ) -> tuple[SimpleNamespace, dict[str, str]] | None:
        assert actual is admitted
        assert options["session_root"] == data / "reader/session"
        assert options["required"] is True
        calls.append("authenticate")
        return (_inspection_transport(session, calls), session) if reader_present else None

    monkeypatch.setattr(workflow, "host_preflight", lambda: None)
    monkeypatch.setattr(workflow, "admit_bundle", lambda _path: admitted)
    monkeypatch.setattr(
        phone_data, "device_data_spec", lambda *_args: SimpleNamespace(required_declarations=())
    )
    monkeypatch.setattr(phone_data, "_reader_connection", start_reader)
    monkeypatch.setattr(
        phone_data,
        "prepare_phone_data",
        lambda *_args, **_kwargs: pytest.fail("prepared phone data"),
    )
    monkeypatch.setattr(
        store, "locked_phone_store", lambda *_args, **_kwargs: pytest.fail("opened phone store")
    )
    monkeypatch.setattr(
        card, "load_verified_card_kit", lambda *_args, **_kwargs: pytest.fail("opened card kit")
    )
    monkeypatch.setattr(boot, "reconnect_live_bundle", reconnect)
    monkeypatch.setattr(
        inputs, "capture_phone_data", lambda *_args, **_kwargs: pytest.fail("read card firmware")
    )
    monkeypatch.setattr(
        phone_data, "finish_reader", lambda *_args, **_kwargs: pytest.fail("finished reader")
    )

    status = card.run_card(CardRequest(action="inspect"), ram, data, tmp_path / "logs")

    output = capsys.readouterr()
    if reader_present:
        assert status == 0
        assert calls == [
            "start reader",
            "authenticate",
            "list cards",
            "create inspection",
            "upload card-inspect.sh",
            "upload card-slots.sh",
            "inspect card",
            "clean inspection",
        ]
        assert "SD card: 4 MiB" in output.err
        assert "Writer lock: available" in output.err
    else:
        assert status == 1
        assert calls == ["start reader", "authenticate"]
        assert "The phone left its RAM preparation session" in output.err


@pytest.mark.parametrize(
    ("listing", "expected_error"),
    [
        (
            "/dev/mmcblk0 8192\n/dev/mmcblk1 8192\n",
            "Expected exactly one microSD card",
        ),
        ("", "No microSD card was found"),
        ("/dev/mmcblk0 8192\n", "Card installation cancelled"),
        ("/dev/mmcblk0 4096\n", "The selected SD card is too small"),
    ],
    ids=["multiple", "no-card", "declined", "too-small"],
)
def test_card_install_rejects_before_sending_or_writing_to_the_card(
    bundle: Path,
    monkeypatch: pytest.MonkeyPatch,
    listing: str,
    expected_error: str,
) -> None:
    session = {"session": "authenticated reader"}
    messages: list[str] = []
    log = SimpleNamespace(message=messages.append, capture=nullcontext)
    confirmations: list[str] = []
    remote_commands: list[str] = []

    def confirm(selected: card.SdCard, mask: int | None) -> bool:
        assert "Shared files (FAT32 partition): 2 MiB" in messages
        ext4_capacity = (
            "FPLinux (ext4 partition): 1 MiB initially, 1 MiB after first-boot expansion"
        )
        assert ext4_capacity in messages
        assert mask == 0
        confirmations.append(selected.device)
        return False

    def remote(_session: object, command: str, **_kwargs: object) -> SimpleNamespace:
        remote_commands.append(command)
        if command.startswith("/usr/libexec/fplinux/preparation "):
            return SimpleNamespace(returncode=0)
        if command == "cat /sys/block/mmcblk0/ro":
            return SimpleNamespace(returncode=0, stdout="0\n")
        assert "/sys/block/mmcblk" in command
        return SimpleNamespace(returncode=0, stdout=listing)

    def start_reader(*_args: Any, **options: Any) -> int:  # noqa: ANN401 -- workflow peer.
        options["prepare_card"](_card_admitted(bundle))(
            (SimpleNamespace(run_remote=remote), session), {}, log
        )
        return 0

    monkeypatch.setattr(card, "run_phone", start_reader)
    monkeypatch.setattr(
        card, "_write_card", lambda *_args, **_kwargs: pytest.fail("started writer")
    )

    with pytest.raises(SystemExit, match=expected_error):
        card.run_card(
            CardRequest(),
            bundle,
            bundle / "data",
            bundle / "logs",
            confirm=confirm,
        )

    assert confirmations == (
        ["/dev/mmcblk0"] if expected_error == "Card installation cancelled" else []
    )
    assert sum(command == "cat /sys/block/mmcblk0/ro" for command in remote_commands) == (
        1 if expected_error == "Card installation cancelled" else 0
    )


def test_read_only_card_is_refused_before_install_consent_or_transfer(
    bundle: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    session = {"session": "authenticated reader"}
    events: list[str] = []
    log = SimpleNamespace(message=lambda _message: None, capture=nullcontext)

    def remote(actual: object, command: str, **_options: object) -> SimpleNamespace:
        assert actual is session
        if command == "cat /sys/block/mmcblk0/ro":
            events.append("probe")
            return SimpleNamespace(returncode=0, stdout="1\n")
        if command.startswith("/usr/libexec/fplinux/preparation "):
            return SimpleNamespace(returncode=0)
        assert "/sys/block/mmcblk" in command
        return SimpleNamespace(returncode=0, stdout="/dev/mmcblk0 7864320\n")

    def confirm(_selected: card.SdCard, _mask: int | None) -> bool:
        events.append("consent")
        return True

    def write(*_args: object, **_options: object) -> None:
        events.append("transfer")
        message = "The selected SD card is read-only"
        raise SystemExit(message)

    def start_reader(*_args: Any, **options: Any) -> int:  # noqa: ANN401 -- workflow peer.
        options["prepare_card"](_card_admitted(bundle))(
            (SimpleNamespace(run_remote=remote), session), {}, log
        )
        return 0

    monkeypatch.setattr(card, "run_phone", start_reader)
    monkeypatch.setattr(card, "_write_card", write)
    with pytest.raises(SystemExit, match="The selected SD card is read-only") as error:
        card.run_card(CardRequest(), bundle, bundle / "data", bundle / "logs", confirm=confirm)

    assert events == ["probe"]
    assert workflow.report_runtime_error(error.value, None) == ("failed", 1)
    stderr = capsys.readouterr().err
    assert "The selected SD card is read-only" in stderr
    assert "\nLinux on the phone reported write protection." in stderr
    assert "Card faults or wear" in stderr
    assert "phone's card reader or driver can incorrectly detect write protection" in stderr
    assert "\nCheck the card in another reader" in stderr
    assert "known-writable microSD card in the phone" in stderr


@pytest.mark.parametrize(
    ("status", "output"),
    [(1, ""), (0, ""), (0, "unknown\n"), (0, "0\n1\n")],
    ids=["failed", "missing", "malformed", "multiple-values"],
)
def test_card_install_refuses_unknown_read_only_state_before_consent(
    bundle: Path, monkeypatch: pytest.MonkeyPatch, status: int, output: str
) -> None:
    log = SimpleNamespace(message=lambda _message: None, capture=nullcontext)

    def remote(_session: object, command: str, **_options: object) -> SimpleNamespace:
        if command == "cat /sys/block/mmcblk0/ro":
            return SimpleNamespace(returncode=status, stdout=output)
        assert "/sys/block/mmcblk" in command
        return SimpleNamespace(returncode=0, stdout="/dev/mmcblk0 8192\n")

    def start_reader(*_args: Any, **options: Any) -> int:  # noqa: ANN401 -- workflow peer.
        options["prepare_card"](_card_admitted(bundle))(
            (SimpleNamespace(run_remote=remote), {}), {}, log
        )
        return 0

    monkeypatch.setattr(card, "run_phone", start_reader)
    monkeypatch.setattr(card, "_write_card", lambda *_a, **_kw: pytest.fail("started writer"))
    with pytest.raises(SystemExit, match="Cannot determine whether the selected SD card"):
        card.run_card(
            CardRequest(),
            bundle,
            bundle / "data",
            bundle / "logs",
            confirm=lambda _card, _mask: pytest.fail("asked for consent"),
        )


def test_install_consent_receives_actual_features_before_any_writer(
    bundle: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """REWRITE: declining a partial feature set never starts the destructive writer."""
    commands: list[str] = []
    seen: list[tuple[int, int | None]] = []
    log = SimpleNamespace(message=lambda _message: None, capture=nullcontext)

    def remote(_session: object, command: str, **_kwargs: object) -> SimpleNamespace:
        commands.append(command)
        if command == "cat /sys/block/mmcblk0/ro":
            return SimpleNamespace(returncode=0, stdout="0\n")
        if "/sys/block/mmcblk" in command:
            return SimpleNamespace(returncode=0, stdout="/dev/mmcblk0 8192\n")
        return SimpleNamespace(returncode=0, stdout="")

    def confirm(selected: card.SdCard, mask: int | None) -> bool:
        seen.append((selected.bytes, mask))
        return False

    def run(*_args: Any, **options: Any) -> int:  # noqa: ANN401 -- workflow peer.
        installer = options["prepare_card"](_card_admitted(bundle))
        installer((SimpleNamespace(run_remote=remote), {}), {}, log)
        return 0

    monkeypatch.setattr(card, "_write_card", lambda *_a, **_kw: pytest.fail("started writer"))
    monkeypatch.setattr(card, "feature_mask", lambda *_args: 5)
    monkeypatch.setattr(card, "run_phone", run)
    with pytest.raises(SystemExit, match="installation cancelled"):
        card.run_card(
            CardRequest(),
            bundle,
            bundle / "data",
            bundle / "logs",
            confirm=confirm,
        )
    assert seen == [(4 * MIB, 5)]
    assert all("install-card.sh" not in command for command in commands)
    assert any("--stage card-consent" in command for command in commands)


@pytest.mark.parametrize(
    ("status", "output", "expected"),
    [
        (42, "refused QVBLIHJlamVjdGVk\n", "APK rejected"),
        (1, "refused QVBLIHJlamVjdGVk\n", None),
        (42, "refused not-base64!\n", None),
        (42, "refused QVBLIHJlamVjdGVk\nextra\n", None),
    ],
)
def test_refusal_requires_the_complete_post_cleanup_receipt(
    status: int, output: str, expected: str | None
) -> None:
    """KEEP: transport loss or malformed output cannot prove a known refusal."""
    result = subprocess.CompletedProcess(["reader"], status, output, "")
    assert refusal_reason(result) == expected


@pytest.mark.parametrize(
    ("reason", "expected"),
    [
        (
            "The selected SD card is read-only",
            (
                "The selected SD card is read-only\n"
                "Linux on the phone reported write protection. Card faults or wear can lock "
                "writes, "
                "or the phone's card reader or driver can incorrectly detect write protection.\n"
                "Check the card in another reader or try "
                "a known-writable microSD card in the phone."
            ),
        ),
        ("APK rejected", "APK rejected"),
    ],
)
def test_reader_refusal_displays_specific_guidance_only_for_read_only(
    reason: str, expected: str
) -> None:
    receipt = b64encode(reason.encode()).decode()

    def remote(
        _session: object, command: str, **_options: object
    ) -> subprocess.CompletedProcess[str]:
        if command.startswith("mktemp "):
            return subprocess.CompletedProcess([], 0, f"{_INSPECT_WORK}\n", "")
        return subprocess.CompletedProcess([], 42, f"refused {receipt}\n", "")

    transport = SimpleNamespace(run_remote=remote, upload=lambda *_args, **_kwargs: None)
    log = SimpleNamespace(message=lambda _message: None, record=lambda _message: None)
    with pytest.raises(SystemExit) as error:
        card_update._run_reader(  # noqa: SLF001 -- reader refusal boundary.
            (transport, {}), ["rollback"], cast("RunLog", log), files=()
        )
    assert str(error.value) == f"fplinux: System card operation refused: {expected}"


def test_card_inspection_reports_reader_facts_without_starting_a_writer(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """KEEP: the authenticated inspection reports facts without a write command."""
    commands: list[str] = []
    messages: list[str] = []
    uploads: list[str] = []

    def remote(_session: object, command: str, **_options: object) -> SimpleNamespace:
        commands.append(command)
        if "/sys/block/mmcblk" in command:
            return SimpleNamespace(returncode=0, stdout="/dev/mmcblk0 8192\n")
        if command.startswith("mktemp "):
            return SimpleNamespace(returncode=0, stdout=f"{_INSPECT_WORK}\n")
        if command.startswith("sh "):
            return SimpleNamespace(
                returncode=0,
                stdout="Writer lock: busy\nSystem contents: not inspected\n",
            )
        return SimpleNamespace(returncode=0, stdout="")

    def upload(_session: object, source: str, _destination: str, *, diagnostic: object) -> None:
        del diagnostic
        uploads.append(Path(source).name)

    log = SimpleNamespace(message=messages.append, record=lambda _message: None)
    transport = SimpleNamespace(run_remote=remote, upload=upload)

    def run(*_args: Any, **options: Any) -> int:  # noqa: ANN401 -- workflow peer.
        options["inspect_card"]((transport, {"target": TARGET}), log)
        return 0

    monkeypatch.setattr(card, "run_phone", run)
    assert card.run_card(CardRequest(action="inspect"), tmp_path, tmp_path, tmp_path) == 0

    assert uploads == ["card-inspect.sh", "card-slots.sh"]
    assert "Writer lock: busy" in messages
    assert "System contents: not inspected" in messages
    inspect = next(shlex.split(command) for command in commands if command.startswith("sh "))
    assert inspect[-2:] == ["/dev/mmcblk0", TARGET]
    assert all(
        "install-card.sh" not in command and "update-card.sh" not in command
        for command in commands
    )


@pytest.mark.parametrize("outcome", ["unmount-failed", "connection-lost"])
def test_card_inspection_does_not_clean_workspace_without_completed_helper(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, outcome: str
) -> None:
    """KEEP: an uncertain mount stays untouched and the user is warned to keep power."""
    commands: list[str] = []
    messages: list[str] = []
    diagnostics: list[str] = []

    def remote(_session: object, command: str, **_options: object) -> SimpleNamespace:
        commands.append(command)
        if "/sys/block/mmcblk" in command:
            return SimpleNamespace(returncode=0, stdout="/dev/mmcblk0 8192\n")
        if command.startswith("mktemp "):
            return SimpleNamespace(returncode=0, stdout=f"{_INSPECT_WORK}\n")
        if command.startswith("sh "):
            if outcome == "connection-lost":
                message = "connection lost"
                raise OSError(message)
            return SimpleNamespace(
                returncode=1,
                stdout="Writer lock: available\n",
                stderr="Cannot unmount the inspected card",
            )
        pytest.fail(f"unexpected cleanup: {command}")

    transport = SimpleNamespace(run_remote=remote, upload=lambda *_args, **_kwargs: None)
    log = SimpleNamespace(message=messages.append, record=diagnostics.append)

    def run(*_args: Any, **options: Any) -> int:  # noqa: ANN401 -- workflow peer.
        options["inspect_card"]((transport, {"target": TARGET}), log)
        return 0

    monkeypatch.setattr(card, "run_phone", run)
    expected = OSError if outcome == "connection-lost" else SystemExit
    with pytest.raises(expected):
        card.run_card(CardRequest(action="inspect"), tmp_path, tmp_path, tmp_path)

    assert not any(command.startswith("rm ") for command in commands)
    assert any("may still be active or mounted" in message for message in messages)
    if outcome == "unmount-failed":
        assert "Writer lock: available" in messages
        assert diagnostics == ["Cannot unmount the inspected card"]


@pytest.mark.parametrize("outcome", ["invalid-host-key", "interrupted", "verified"])
def test_card_writer_streams_the_repository_and_preserves_the_bound_ssh_keys(
    bundle: Path, monkeypatch: pytest.MonkeyPatch, outcome: str
) -> None:
    messages: list[str] = []
    diagnostics: list[str] = []
    uploaded: dict[str, bytes] = {}
    progress_commands: list[str] = []
    remote_staging = "/tmp/fplinux-card.cancelled"  # noqa: S108 -- fake remote mktemp result.
    writer_started = False
    remote_cleaned = False
    store = bundle / "user data"
    credentials: Path | None = None
    monkeypatch.setenv("XDG_DATA_HOME", str(store))
    monkeypatch.setattr(
        card_access, "host_route_networks", lambda: {ipaddress.IPv4Network("10.0.0.0/8")}
    )
    monkeypatch.setattr(commands, "require_tool", lambda name: f"/native/{name}")

    def keygen(argv: list[str], **_kwargs: object) -> subprocess.CompletedProcess[bytes]:
        assert argv[:2] == ["/native/ssh-keygen", "-q"]
        key = bundle.joinpath(argv[-1])
        key.write_bytes(b"installer PC private key")
        key.with_suffix(".pub").write_bytes(b"ssh-ed25519 " + CLIENT_KEY + b" fixture\n")
        return subprocess.CompletedProcess(argv, 0)

    monkeypatch.setattr(subprocess, "run", keygen)

    def media(_card_dir: Path, local: Path, *_args: object, feature_mask: int) -> tuple[Path, ...]:
        assert feature_mask == 0
        generated = tuple(
            local / name
            for name in ("personal.tar", "installed.sha256", "fit.itb", "personal.manifest")
        )
        for path in generated:
            path.write_bytes(b"test payload")
        return generated

    def remote(_session: object, command: str, **_kwargs: object) -> SimpleNamespace:
        nonlocal remote_cleaned
        if command.startswith("mktemp "):
            return SimpleNamespace(returncode=0, stdout=f"{remote_staging}\n")
        if command.startswith("/usr/libexec/fplinux/preparation "):
            progress_commands.append(command)
            return SimpleNamespace(returncode=0, stdout="")
        if command.startswith(f"sh {remote_staging}/"):
            arguments = shlex.split(command)
            assert arguments[2:] == ["prepare-access", remote_staging]
            return SimpleNamespace(
                returncode=0,
                stdout="unavailable\n" if outcome == "invalid-host-key" else HOST_KEY + "\n",
            )
        if command.startswith("rm -f "):
            assert {
                f"{remote_staging}/default-apps",
                f"{remote_staging}/apks.sha256",
                f"{remote_staging}/card-apk-world.sh",
            }.issubset(shlex.split(command))
            remote_cleaned = True
            return SimpleNamespace(returncode=0)
        if command.startswith("cat /sys/block/"):
            value = "0" if command == "cat /sys/block/mmcblk0/ro" else CID
            return SimpleNamespace(returncode=0, stdout=f"{value}\n")
        if "mmcblk" in command:
            return SimpleNamespace(returncode=0, stdout="/dev/mmcblk0 8192\n")
        pytest.fail(f"unexpected remote action: {command}")

    def send(
        _session: object,
        command: str,
        write: Callable[[IO[bytes]], None],
        *,
        progress: object,
    ) -> SimpleNamespace:
        assert callable(progress)
        nonlocal credentials, writer_started
        writer_started = True
        arguments = shlex.split(command)
        assert arguments[:2] == ["sh", f"{remote_staging}/install-card.sh"]
        assert arguments[2:4] == ["/dev/mmcblk0", remote_staging]
        assert arguments[4:13] == [
            "1",
            "2",
            "3",
            "1",
            "2",
            "a" * 64,
            "b" * 64,
            TARGET,
            RELEASE,
        ]
        assert arguments[13:-1] == [
            hashlib.sha256(uploaded[f"{remote_staging}/{name}"]).hexdigest()
            for name in (
                "board.tar",
                "personal.tar",
                "installed.sha256",
                "fit.itb",
                "personal.manifest",
                "default-apps",
                "apks.sha256",
            )
        ]
        assert uploaded[f"{remote_staging}/card-slots.sh"]
        assert uploaded[f"{remote_staging}/card-apk-world.sh"]
        assert uploaded[f"{remote_staging}/card-install-verify.sh"]
        assert arguments[-1] == HOST_KEY
        device_id = uploaded[f"{remote_staging}/device-id"]
        assert len(device_id) == 32
        serial = hashlib.sha256(device_id).hexdigest()[:32]
        usb = uploaded[f"{remote_staging}/usb-network"]
        assert len(usb) == 256
        network_fields = dict(line.split("=") for line in usb.rstrip(b"\0").decode().splitlines())
        assert network_fields["usb_serial"] == serial
        assert network_fields["transport"] == "ncm"
        assert network_fields["netmask"] == "255.255.255.252"
        assert not ipaddress.IPv4Address(network_fields["host_address"]).is_global
        assert not network_fields["host_address"].startswith("10.")
        assert uploaded[f"{remote_staging}/client-key"] == CLIENT_KEY
        assert b"installer PC private key" not in uploaded.values()
        credentials = store / "fplinux/cards" / TARGET / CID / serial
        assert credentials.stat().st_mode & 0o777 == 0o700
        assert (
            credentials / "known_hosts"
        ).read_text() == f"fplinux-{serial} ssh-ed25519 {HOST_KEY}\n"
        assert (credentials / "id_ed25519").stat().st_mode & 0o777 == 0o600
        config = (credentials / "ssh_config").read_text()
        assert f'HostName "{network_fields["phone_address"]}"' in config
        assert f'BindAddress "{network_fields["host_address"]}"' in config
        assert 'StrictHostKeyChecking "yes"' in config
        if outcome == "interrupted":
            raise KeyboardInterrupt

        stream = BytesIO()
        write(stream)
        stream.seek(0)
        repository = {
            "Packages.adb": b"signed index",
            "fplinux-build.rsa.pub": b"release public key",
            "fplinux-notes.apk": b"notes package",
        }
        with tarfile.open(fileobj=stream, mode="r:") as archive:
            assert set(archive.getnames()) == repository.keys()
            for name, contents in repository.items():
                source = archive.extractfile(name)
                assert source is not None
                with source:
                    assert source.read() == contents
        checksums = uploaded[f"{remote_staging}/apks.sha256"].decode("ascii")
        assert set(checksums.splitlines()) == {
            f"{hashlib.sha256(contents).hexdigest()}  {name}"
            for name, contents in repository.items()
        }
        assert set(repository.values()).isdisjoint(uploaded.values())
        assert uploaded[f"{remote_staging}/default-apps"] == b"fplinux-notes\n"
        return SimpleNamespace(returncode=0, stderr="")

    def progress(_progress: object, *, message: str | None = None) -> None:
        if message is not None:
            messages.append(message)

    log = SimpleNamespace(
        message=messages.append,
        path=bundle / "runtime.log",
        capture=nullcontext,
        record=diagnostics.append,
        progress=progress,
    )
    session = {"network": "10.23.45.0/30"}

    def upload(
        _session: object, local: str, remote: str, *, diagnostic: Callable[[str], None]
    ) -> None:
        path = bundle.joinpath(local)
        uploaded[remote] = path.read_bytes()
        diagnostic(f"upload verified: {local} -> {remote}")

    transport = SimpleNamespace(
        run_remote=remote,
        send_remote=send,
        upload=upload,
    )

    def start_reader(*_args: Any, **options: Any) -> int:  # noqa: ANN401 -- workflow peer.
        options["prepare_card"](_card_admitted(bundle))((transport, session), {}, log)
        return 0

    monkeypatch.setattr(card, "prepare_card_media", media)
    monkeypatch.setattr(card, "run_phone", start_reader)
    if outcome == "invalid-host-key":
        with pytest.raises(SystemExit, match="valid card SSH host key"):
            card.run_card(
                CardRequest(),
                bundle,
                bundle / "data",
                bundle / "logs",
                confirm=lambda _card, _mask: True,
            )
    elif outcome == "interrupted":
        with pytest.raises(KeyboardInterrupt):
            card.run_card(
                CardRequest(),
                bundle,
                bundle / "data",
                bundle / "logs",
                confirm=lambda _card, _mask: True,
            )
    else:
        assert (
            card.run_card(
                CardRequest(),
                bundle,
                bundle / "data",
                bundle / "logs",
                confirm=lambda _card, _mask: True,
            )
            == 0
        )

    assert f"{remote_staging}/fit.itb" in uploaded
    assert len([line for line in diagnostics if line.startswith("upload verified:")]) == len(
        uploaded
    )
    assert not any("upload verified:" in message for message in messages)
    assert writer_started == (outcome != "invalid-host-key")
    assert remote_cleaned == (outcome != "interrupted")
    assert not any("installer PC private key" in message for message in messages)
    if outcome == "invalid-host-key":
        assert not list(store.rglob("id_ed25519"))
        return
    assert credentials is not None
    assert (credentials / "ssh_config").exists()
    if outcome == "interrupted":
        assert any("Keep the phone powered" in message for message in messages)
        assert [command.split()[2] for command in progress_commands] == [
            "card-consent",
            "card-sending",
            "cancelled",
        ]
    else:
        command = next(message for message in messages if message.startswith("/native/ssh "))
        assert shlex.split(command) == [
            "/native/ssh",
            "-F",
            str(credentials / "ssh_config"),
            "fplinux",
        ]
