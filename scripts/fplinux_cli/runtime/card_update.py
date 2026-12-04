# SPDX-License-Identifier: GPL-2.0-only
"""Run an update or rollback inside one authenticated RAM reader operation."""

from __future__ import annotations

import base64
import binascii
import hashlib
import json
import re
import shlex
import stat
import subprocess
import tempfile
from contextlib import suppress
from dataclasses import dataclass
from enum import StrEnum
from functools import partial
from pathlib import Path, PurePosixPath
from typing import TYPE_CHECKING, Any

from fplinux_cli.artifacts.card_kit import CARD_APK_PREFLIGHT, CARD_APK_STATE
from fplinux_cli.common import fail, sha256_file

from .card_media import report_card_progress, write_card_archive
from .phone_data import preparation_progress

if TYPE_CHECKING:
    from collections.abc import Callable, Mapping
    from typing import IO

    from fplinux_cli.artifacts.card_kit import CardLayout

    from .card import SdCard
    from .events import RunLog

CARD_UPDATE_READER = Path(__file__).with_name("card-update-reader.sh")
CARD_UPDATE_STAGE = Path(__file__).with_name("update-card.sh")
CARD_APK_WORLD = Path(__file__).with_name("card-apk-world.sh")
CARD_INSTALL_VERIFY = Path(__file__).with_name("card-install-verify.sh")
CARD_SLOTS = Path(__file__).with_name("card-slots.sh")
CARD_PROGRESS = Path(__file__).with_name("card-progress.sh")
_REMOTE_WORK = re.compile(r"/tmp/fplinux-card-update\.[A-Za-z0-9]+")  # noqa: S108 -- remote mktemp.
_BUILD_ID = re.compile(r"[a-f0-9]{12}")
_UPDATE_ASSETS = {
    "root.ext4.xz",
    "board.tar",
    "personal.tar",
    "personal.manifest",
    "board.sha256",
    "fit.itb",
    *CARD_APK_PREFLIGHT,
}
_APK_ASSET = re.compile(r"apks/[a-zA-Z0-9][a-zA-Z0-9._+-]{0,95}\.apk")
_UNCERTAIN = (
    "The reader may still be working on the SD card. Keep the phone powered and "
    "check the card after reconnecting."
)
READ_ONLY_REASON = "The selected SD card is read-only"


class _ReaderOutcome(StrEnum):
    UPDATED = "updated"
    PENDING = "pending"
    ACTIVE = "active"
    ROLLED_BACK = "rolled-back"


@dataclass(frozen=True)
class _ReaderResult:
    outcome: _ReaderOutcome
    build_id: str


@dataclass(frozen=True)
class CardFeatureChange:
    """The exact card and system whose feature loss needs separate consent."""

    active_slot: str
    active_build_id: str
    active_fit_sha256: str
    active_manifest_sha256: str
    candidate_manifest_sha256: str
    previous_features: int
    candidate_features: int
    previous_groups: tuple[str, ...]
    candidate_groups: tuple[str, ...]


@dataclass(frozen=True)
class _ReaderPreview:
    build_id: str
    slot: str
    active_build_id: str
    active_fit_sha256: str
    active_manifest: bytes


def _manifest_groups(
    contents: bytes, *, expected_fit: str, expected_archive: str | None = None
) -> tuple[int, tuple[str, ...]]:
    try:
        first, raw = contents.split(b"\n", 1)
    except (ValueError, KeyError, TypeError) as error:
        fail(f"The system card phone data manifest is invalid: {error}")
    invalid = "The system card phone data manifest is invalid: "
    if not re.fullmatch(rb"features=(?:[0-9]|1[0-5])", first):
        fail(invalid)
    try:
        data = json.loads(raw)
    except (ValueError, KeyError, TypeError) as error:
        fail(f"The system card phone data manifest is invalid: {error}")
    if not isinstance(data, dict) or set(data) != {"archive_sha256", "fit_sha256", "groups"}:
        fail(invalid)
    for key in ("archive_sha256", "fit_sha256"):
        if not isinstance(data[key], str) or re.fullmatch(r"[0-9a-f]{64}", data[key]) is None:
            fail(invalid)
    if data["fit_sha256"] != expected_fit or (
        expected_archive is not None and data["archive_sha256"] != expected_archive
    ):
        fail(invalid)
    if raw != (json.dumps(data, sort_keys=True, separators=(",", ":")) + "\n").encode("ascii"):
        fail(invalid)
    groups = data["groups"]
    if not isinstance(groups, dict):
        fail(invalid)
    names: list[str] = []
    for name, entries in groups.items():
        if (
            not isinstance(name, str)
            or re.fullmatch(r"[a-z0-9]+(?:-[a-z0-9]+)*", name) is None
            or not isinstance(entries, list)
        ):
            fail(invalid)
        names.append(name)
        destinations: set[str] = set()
        for entry in entries:
            if (
                not isinstance(entry, dict)
                or set(entry) != {"destination", "sha256"}
                or not isinstance(entry["destination"], str)
                or not isinstance(entry["sha256"], str)
                or re.fullmatch(r"[a-f0-9]{64}", entry["sha256"]) is None
            ):
                fail(invalid)
            destination = entry["destination"]
            path = PurePosixPath(destination)
            if (
                not destination
                or path.is_absolute()
                or path.as_posix() != destination
                or any(part in {".", ".."} for part in path.parts)
                or destination in destinations
            ):
                fail(invalid)
            destinations.add(destination)
    return int(first.removeprefix(b"features=")), tuple(sorted(names))


def _decode_reader_preview(output: str) -> _ReaderPreview | None:
    fields = output.strip().split()
    if (
        len(fields) != 6
        or fields[0] != "preview"
        or _BUILD_ID.fullmatch(fields[1]) is None
        or fields[2] not in {"a", "b"}
        or _BUILD_ID.fullmatch(fields[3]) is None
        or re.fullmatch(r"[a-f0-9]{64}", fields[4]) is None
        or len(fields[5]) > 131072
    ):
        return None
    try:
        manifest = base64.b64decode(fields[5], validate=True)
    except ValueError, binascii.Error:
        return None
    return _ReaderPreview(fields[1], fields[2], fields[3], fields[4], manifest)


def _decode_reader_result(output: str) -> _ReaderResult | None:
    outcome, _, build_id = output.strip().partition(" ")
    if _BUILD_ID.fullmatch(build_id) is None:
        return None
    try:
        return _ReaderResult(_ReaderOutcome(outcome), build_id)
    except ValueError:
        return None


def refusal_reason(result: subprocess.CompletedProcess[str]) -> str | None:
    """Accept a prewrite refusal only after the reader confirms its cleanup."""
    if result.returncode != 42:
        return None
    marker, _, encoded = result.stdout.strip().partition(" ")
    try:
        reason = base64.b64decode(encoded, validate=True).decode("utf-8")
    except ValueError, UnicodeDecodeError:
        return None
    if marker != "refused" or not reason or len(reason) > 4096:
        return None
    return reason


def format_refusal_reason(reason: str) -> str:
    """Add user guidance without changing the reader's refusal protocol."""
    if reason == READ_ONLY_REASON:
        return (
            f"{reason}\n"
            "Linux on the phone reported write protection. Card faults or wear can lock writes, "
            "or the phone's card reader or driver can incorrectly detect write protection.\n"
            "Check the card in another reader or try a "
            "known-writable microSD card in the phone."
        )
    return reason


def _reader_arguments(action: str, card: SdCard, layout: CardLayout, build_id: str) -> list[str]:
    if _BUILD_ID.fullmatch(build_id) is None:
        fail("The system card action needs a 12-digit lowercase Build ID")
    return [
        action,
        card.device,
        layout.target,
        build_id,
        str(layout.disk_signature),
        str(layout.boot_offset // 512),
        str(layout.boot_size // 512),
        str(layout.root_offset // 512),
        str(layout.root_size // 512),
    ]


def _run_reader(
    connection: tuple[Any, dict[str, Any]],
    arguments: list[str],
    log: RunLog,
    *,
    files: tuple[Path, ...],
    write: Callable[[IO[bytes]], None] | None = None,
) -> str:
    transport, session = connection
    result: subprocess.CompletedProcess[str] = transport.run_remote(
        session,
        "mktemp -d /tmp/fplinux-card-update.XXXXXXXX",
        capture_output=True,
        shared=True,
        timeout=15,
    )
    work = result.stdout.strip()
    if result.returncode or _REMOTE_WORK.fullmatch(work) is None:
        fail("Cannot create temporary reader storage in the phone")
    tools = (CARD_UPDATE_READER, CARD_SLOTS, CARD_PROGRESS, CARD_INSTALL_VERIFY, *files)
    started = False
    try:
        for path in tools:
            transport.upload(session, str(path), f"{work}/{path.name}", diagnostic=log.record)
        command = shlex.join(["sh", f"{work}/{CARD_UPDATE_READER.name}", *arguments])
        log.message("Using the system card in the RAM reader. Keep USB connected.")
        started = True
        if write is None:
            result = transport.run_remote(session, command, capture_output=True, shared=True)
        else:
            result = transport.send_remote(
                session,
                command,
                write,
                progress=partial(report_card_progress, log, "card-update"),
            )
    except KeyboardInterrupt, OSError, subprocess.TimeoutExpired, SystemExit:
        if started and arguments[0] != "preview":
            log.message(_UNCERTAIN)
        raise
    finally:
        if not started:
            cleanup = shlex.join(["rm", "-f", "--", *(f"{work}/{path.name}" for path in tools)])
            with suppress(OSError, subprocess.TimeoutExpired, SystemExit):
                transport.run_remote(
                    session,
                    f"{cleanup} && rmdir -- {work}",
                    capture_output=True,
                    shared=True,
                    timeout=5,
                )
    details = result.stderr
    if details:
        log.record(details)
    if result.returncode:
        reason = refusal_reason(result)
        if reason is not None:
            fail(f"System card operation refused: {format_refusal_reason(reason)}")
        if arguments[0] != "preview":
            log.message(_UNCERTAIN)
            fail(
                "System card operation did not confirm a safe unmount; "
                "the reader outcome is unknown"
            )
        detail = details.strip().splitlines()
        fail("System card operation failed" + (f": {detail[-1]}" if detail else ""))
    return result.stdout


def update_card(  # noqa: PLR0913 -- transport, assets and consent are independent inputs.
    connection: tuple[Any, dict[str, Any]],
    card: SdCard,
    layout: CardLayout,
    *,
    assets: Mapping[str, Path],
    log: RunLog,
    confirm_feature_loss: Callable[[CardFeatureChange], bool] | None = None,
) -> bool:
    """Return whether the selected candidate still needs its first confirmed boot."""
    if not _UPDATE_ASSETS.issubset(assets) or any(
        name not in _UPDATE_ASSETS and _APK_ASSET.fullmatch(name) is None for name in assets
    ):
        fail("The system card update has an invalid file inventory")
    arguments = _reader_arguments("update", card, layout, layout.release_id)
    digests = {}
    sizes = {}
    for name, path in assets.items():
        info = path.lstat()
        if not stat.S_ISREG(info.st_mode):
            fail(f"The system card update asset is not a regular file: {name}")
        digests[name] = sha256_file(path)
        sizes[name] = info.st_size
    # The stock filesystem image and candidate tree coexist. APK state stays in RAM.
    payload_size = sum(sizes.values()) - sizes[CARD_APK_STATE]
    required = payload_size + 2 * layout.root_size + sizes["board.tar"]
    arguments.extend(
        (
            str(required),
            digests["fit.itb"],
            layout.root_sha256,
            digests["board.tar"],
            digests["board.sha256"],
            digests["personal.manifest"],
            layout.release_version,
        )
    )
    with tempfile.TemporaryDirectory(prefix="card-update-", dir=log.path.parent) as directory:
        work = Path(directory)
        manifest = work / "transfer.sha256"
        manifest.write_text(
            "".join(
                f"{digests[name]}  {name}\n" for name in sorted(digests) if name != CARD_APK_STATE
            ),
            encoding="ascii",
            newline="\n",
        )
        preflight = work / "apk-preflight.tar"
        with preflight.open("wb") as stream:
            write_card_archive(
                {Path(name).name: assets[name] for name in CARD_APK_PREFLIGHT}, stream
            )
        payload = {name: path for name, path in assets.items() if name not in CARD_APK_PREFLIGHT}
        candidate_manifest = assets["personal.manifest"].read_bytes()
        candidate_features, candidate_groups = _manifest_groups(
            candidate_manifest,
            expected_fit=digests["fit.itb"],
            expected_archive=digests["personal.tar"],
        )
        preview_arguments = ["preview", *arguments[1:]]
        preview_output = _run_reader(
            connection,
            preview_arguments,
            log,
            files=(CARD_UPDATE_STAGE, assets["personal.manifest"]),
        )
        existing = _decode_reader_result(preview_output)
        if existing is not None and existing.build_id == layout.release_id:
            if existing.outcome == _ReaderOutcome.PENDING:
                log.message(
                    f"System card build {layout.release_id} is already selected "
                    "and awaits its first confirmed boot."
                )
                return True
            if existing.outcome == _ReaderOutcome.ACTIVE:
                log.message(f"System card build {layout.release_id} is already confirmed.")
                return False
        preview = _decode_reader_preview(preview_output)
        if preview is None or preview.build_id != layout.release_id:
            fail("The reader returned an invalid system card preview")
        previous_features, previous_groups = _manifest_groups(
            preview.active_manifest, expected_fit=preview.active_fit_sha256
        )
        change = CardFeatureChange(
            active_slot=preview.slot,
            active_build_id=preview.active_build_id,
            active_fit_sha256=preview.active_fit_sha256,
            active_manifest_sha256=hashlib.sha256(preview.active_manifest).hexdigest(),
            candidate_manifest_sha256=digests["personal.manifest"],
            previous_features=previous_features,
            candidate_features=candidate_features,
            previous_groups=previous_groups,
            candidate_groups=candidate_groups,
        )
        lost_features = previous_features & ~candidate_features
        if lost_features:
            with preparation_progress(connection, log, initial="card-consent") as progress:
                accepted = confirm_feature_loss is not None and confirm_feature_loss(change)
                if not accepted and progress is not None:
                    progress.stage("cancelled")
            if not accepted:
                fail(
                    "The system card update was cancelled because available features would be lost"
                )
        arguments.extend(
            (
                change.active_slot,
                change.active_build_id,
                change.active_fit_sha256,
                change.active_manifest_sha256,
                "allow-loss" if lost_features else "preserve",
            )
        )
        output = _run_reader(
            connection,
            arguments,
            log,
            files=(
                CARD_UPDATE_STAGE,
                CARD_APK_WORLD,
                manifest,
                preflight,
                assets["personal.manifest"],
            ),
            write=partial(write_card_archive, payload),
        )
        result = _decode_reader_result(output)
    if (
        result is None
        or result.build_id != layout.release_id
        or result.outcome != _ReaderOutcome.UPDATED
    ):
        log.message(_UNCERTAIN)
        fail("The reader returned an invalid system card update result")
    log.message(
        f"System card build {result.build_id} was written and the card unmounted. "
        "It awaits its first confirmed boot."
    )
    return True


def rollback_card(
    connection: tuple[Any, dict[str, Any]],
    card: SdCard,
    layout: CardLayout,
    *,
    build_id: str,
    log: RunLog,
) -> None:
    """Select the requested confirmed pair even if the currently selected FIT is missing."""
    arguments = _reader_arguments("rollback", card, layout, build_id)
    result = _decode_reader_result(_run_reader(connection, arguments, log, files=()))
    if result != _ReaderResult(_ReaderOutcome.ROLLED_BACK, build_id):
        log.message(_UNCERTAIN)
        fail("The reader returned an invalid system card rollback result")
    log.message(f"System card build {build_id} was selected and the card unmounted.")
