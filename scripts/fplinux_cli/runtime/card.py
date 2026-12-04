# SPDX-License-Identifier: GPL-2.0-only
"""Inspect and install SD cards through the authenticated RAM reader session."""

from __future__ import annotations

import json
import re
import shlex
import subprocess
import tempfile
from contextlib import suppress
from dataclasses import dataclass
from functools import partial
from pathlib import Path
from textwrap import dedent
from typing import TYPE_CHECKING, Any

from fplinux_cli.artifacts.card_kit import (
    CARD_APK_INDEX,
    CARD_APK_KEY,
    CARD_APK_PREFLIGHT,
    CARD_DEFAULT_APPS,
    CARD_MEMBERS,
    CardKitError,
    card_package_members,
    read_card_layout,
)
from fplinux_cli.common import fail, sha256_file

from .bundle import require_file
from .card_access import CARD_CID, prepare_card_access
from .card_media import (
    prepare_card_media,
    prepare_card_update_media,
    report_card_progress,
    write_card_archive,
)
from .events import Progress
from .operations import CardRequest, card_selection_error
from .phone_data import feature_mask, preparation_progress
from .state import private_directory
from .workflow import run_phone

if TYPE_CHECKING:
    from collections.abc import Callable

    from fplinux_cli.artifacts.card_kit import CardLayout
    from fplinux_cli.device_data.inputs import FirmwareInput

    from .bundle import ValidatedBundle
    from .card_update import CardFeatureChange
    from .events import RunLog
    from .operations import CardAction
    from .workflow import CardInstaller

_CARD_DEVICE = re.compile(r"/dev/mmcblk[0-9]{1,2}")
_CARD_WRITER = Path(__file__).with_name("install-card.sh")
_REMOTE_STAGING = re.compile(r"/tmp/fplinux-card\.[A-Za-z0-9]+")  # noqa: S108 -- remote mktemp.
_REMOTE_INSPECTION = re.compile(
    r"/tmp/fplinux-card-update\.[A-Za-z0-9]+"  # noqa: S108 -- remote mktemp.
)
_MIB = 1024 * 1024
_LIST_CARDS = dedent(
    """\
    for slot in /sys/block/mmcblk*; do
        [ -f "$slot/device/type" ] && [ "$(cat "$slot/device/type")" = SD ] || continue
        device=/dev/${slot##*/}
        [ -b "$device" ] || continue
        printf '%s %s\\n' "$device" "$(cat "$slot/size")"
    done
    """
)


@dataclass(frozen=True)
class SdCard:
    """An SD device discovered inside one authenticated phone."""

    device: str
    bytes: int


def _read_cards(output: str, log: RunLog) -> list[SdCard]:
    cards = []
    for line in output.splitlines():
        fields = line.split()
        if (
            len(fields) != 2
            or _CARD_DEVICE.fullmatch(fields[0]) is None
            or not fields[1].isdigit()
        ):
            fail("The phone returned invalid SD card details")
        card = SdCard(fields[0], int(fields[1]) * 512)
        cards.append(card)
        log.message(f"SD card: {card.bytes / _MIB:.0f} MiB")
    if not cards:
        fail("No microSD card was found in the phone")
    return cards


def _select_card(cards: list[SdCard]) -> SdCard:
    if len(cards) != 1:
        fail("Expected exactly one microSD card in the phone")
    return cards[0]


def _enrollment_cid(connection: tuple[Any, dict[str, Any]], card: SdCard) -> str:
    """Read the card's identity only for the separate SSH enrollment record."""
    transport, session = connection
    path = f"/sys/block/{card.device.removeprefix('/dev/')}/device/cid"
    result: subprocess.CompletedProcess[str] = transport.run_remote(
        session, shlex.join(["cat", path]), capture_output=True, shared=True
    )
    cid = result.stdout.strip()
    if result.returncode or CARD_CID.fullmatch(cid) is None:
        fail("Cannot read the system card SSH enrollment identity")
    return cid


def _manifest(bundle: Path) -> dict[str, Any]:
    path = bundle / "build-manifest.json"
    require_file(path)
    manifest = json.loads(path.read_bytes())
    if not isinstance(manifest, dict):
        fail("The build manifest must be an object")
    return manifest


def load_verified_card_kit(bundle: Path, card_bundle: Path) -> CardLayout:
    """Bind all card assets to the selected phone and RAM release before loading USB."""
    build = _manifest(bundle)
    files = _manifest(card_bundle).get("files")
    if not isinstance(files, dict):
        fail("The microSD kit has no build file inventory")
    for relative in CARD_MEMBERS + card_package_members(files):
        path = card_bundle / relative
        require_file(path)
        record = files.get(relative)
        if (
            not isinstance(record, dict)
            or path.stat().st_size != record.get("size")
            or sha256_file(path) != record.get("sha256")
        ):
            name = relative.removeprefix("card/")
            fail(f"The microSD asset differs from its build manifest: {name}")
    layout = read_card_layout(card_bundle / "card")
    if (
        layout.target != build.get("target")
        or layout.release_id != build.get("release_id")
        or layout.release_version != build.get("release_version")
    ):
        fail("The microSD kit does not match the selected phone and RAM release")
    return layout


def _writer_arguments(layout: CardLayout) -> tuple[str, ...]:
    return (
        str(layout.boot_offset // _MIB),
        str(layout.boot_size // _MIB),
        str(layout.root_offset // _MIB),
        str(layout.root_size // _MIB),
        str(layout.boot_prefix_size // _MIB),
        layout.boot_sha256,
        layout.root_sha256,
        layout.target,
        layout.release_id,
    )


def _write_card(  # noqa: PLR0913 -- admitted inputs and selected transport stay explicit.
    connection: tuple[Any, dict[str, Any]],
    card: SdCard,
    bundle: Path,
    *,
    layout: CardLayout,
    firmware: dict[str, tuple[FirmwareInput, ...]],
    feature_mask: int,
    log: RunLog,
) -> None:
    transport, session = connection
    card_dir = bundle / "card"
    defaults = card_dir / CARD_DEFAULT_APPS
    members = (f"card/{CARD_APK_INDEX}", f"card/{CARD_APK_KEY}")
    repository = {
        Path(name).name: bundle / name
        for name in (*members, *card_package_members(_manifest(bundle)["files"]))
    }
    with tempfile.TemporaryDirectory(prefix="card-", dir=log.path.parent) as temp:
        local = private_directory(Path(temp))
        try:
            generated = prepare_card_media(
                card_dir, local, layout, firmware, feature_mask=feature_mask
            )
        except CardKitError as error:
            fail(str(error))
        apk_checksums = local / "apks.sha256"
        apk_checksums.write_text(
            "".join(f"{sha256_file(path)}  {name}\n" for name, path in sorted(repository.items())),
            encoding="ascii",
            newline="\n",
        )
        paths = (
            card_dir / "boot.xz",
            card_dir / "root.ext4.xz",
            card_dir / "board.tar",
            *generated,
            defaults,
            apk_checksums,
            _CARD_WRITER,
            _CARD_WRITER.with_name("card-slots.sh"),
            _CARD_WRITER.with_name("card-apk-world.sh"),
            _CARD_WRITER.with_name("card-install-verify.sh"),
            _CARD_WRITER.with_name("card-progress.sh"),
        )
        result = transport.run_remote(
            session, "mktemp -d /tmp/fplinux-card.XXXXXXXX", capture_output=True, shared=True
        )
        staging = result.stdout.strip()
        if result.returncode or _REMOTE_STAGING.fullmatch(staging) is None:
            fail("Cannot create a temporary directory on the phone")
        writer = ("sh", f"{staging}/{_CARD_WRITER.name}")
        cleanup_names = [*(path.name for path in paths), "host-key"]
        writer_pending = False
        try:
            cid = _enrollment_cid(connection, card)
            with prepare_card_access(connection, layout.target, cid, local) as access:
                cleanup_names.extend(path.name for path in access.files)
                log.message("Sending the system card files to the phone...")
                for path in (*paths, *access.files):
                    transport.upload(
                        session, str(path), f"{staging}/{path.name}", diagnostic=log.record
                    )
                result = transport.run_remote(
                    session,
                    shlex.join([*writer, "prepare-access", staging]),
                    capture_output=True,
                    shared=True,
                    timeout=30,
                )
                if result.returncode:
                    fail("Cannot generate the SSH host key in the phone's RAM reader")
                host_key = access.pin_host_key(result.stdout)
                command = shlex.join(
                    [
                        *writer,
                        card.device,
                        staging,
                        *_writer_arguments(layout),
                        sha256_file(card_dir / "board.tar"),
                        *(sha256_file(path) for path in generated),
                        sha256_file(defaults),
                        sha256_file(apk_checksums),
                        host_key,
                    ]
                )
                log.message("Writing and reading back the SD card. Keep USB connected.")
                writer_pending = True
                access.write_started = True
                result = transport.send_remote(
                    session,
                    command,
                    partial(write_card_archive, repository),
                    progress=partial(report_card_progress, log, "card-install"),
                )
                writer_pending = result.returncode != 0
                log.record(result.stderr.strip())
                if result.returncode:
                    from .card_update import (  # noqa: PLC0415 -- writer result only.
                        format_refusal_reason,
                        refusal_reason,
                    )

                    reason = refusal_reason(result)
                    if reason is not None:
                        writer_pending = False
                        access.write_started = False
                        fail(f"System card operation refused: {format_refusal_reason(reason)}")
                    fail("SD installation did not confirm a safe unmount; its outcome is unknown")
                log.progress(
                    Progress("card-install", "card-ready", "completed"),
                    message="The system card was verified and unmounted.",
                )
                shell = "PowerShell" if access.windows is not None else "a terminal"
                log.message(f"After booting the system card, connect from {shell} on this PC:")
                log.message(access.command)
        finally:
            if writer_pending:
                log.message(
                    "Card writing may still be in progress. Keep the phone powered and "
                    "check the card again after reconnecting. "
                    "The card SSH files are saved on this PC."
                )
            else:
                cleanup = shlex.join(
                    ["rm", "-f", "--", *(f"{staging}/{name}" for name in cleanup_names)]
                )
                with suppress(OSError, subprocess.TimeoutExpired, SystemExit):
                    transport.run_remote(
                        session,
                        f"{cleanup} && rmdir -- {staging}",
                        capture_output=True,
                        shared=True,
                        timeout=5,
                    )


def _list_cards(connection: tuple[Any, dict[str, Any]], log: RunLog) -> list[SdCard]:
    transport, session = connection
    listing = transport.run_remote(session, _LIST_CARDS, capture_output=True, shared=True)
    if listing.returncode:
        detail = listing.stderr.strip().splitlines()
        fail("Cannot inspect the SD card" + (f": {detail[-1]}" if detail else ""))
    return _read_cards(listing.stdout, log)


def _require_writable_card(connection: tuple[Any, dict[str, Any]], card: SdCard) -> None:
    if _CARD_DEVICE.fullmatch(card.device) is None:
        fail("The phone returned invalid SD card details")
    transport, session = connection
    path = f"/sys/block/{card.device.removeprefix('/dev/')}/ro"
    try:
        result = transport.run_remote(
            session, shlex.join(["cat", path]), capture_output=True, shared=True
        )
    except OSError, subprocess.TimeoutExpired:
        fail("Cannot determine whether the selected SD card is read-only")
    if result.returncode or result.stdout.strip() not in {"0", "1"}:
        fail("Cannot determine whether the selected SD card is read-only")
    if result.stdout.strip() == "1":
        from .card_update import (  # noqa: PLC0415 -- failure detail only.
            READ_ONLY_REASON,
            format_refusal_reason,
        )

        fail(format_refusal_reason(READ_ONLY_REASON))


def _inspect_card(connection: tuple[Any, dict[str, Any]], log: RunLog) -> None:
    card = _select_card(_list_cards(connection, log))
    transport, session = connection
    target = session.get("target")
    if not isinstance(target, str) or re.fullmatch(r"[a-z0-9][a-z0-9-]*", target) is None:
        fail("The authenticated reader has no valid target identity")
    result = transport.run_remote(
        session, "mktemp -d /tmp/fplinux-card-update.XXXXXXXX", capture_output=True, shared=True
    )
    work = result.stdout.strip()
    if result.returncode or _REMOTE_INSPECTION.fullmatch(work) is None:
        fail("Cannot create temporary reader storage in the phone")
    tools = (_CARD_WRITER.with_name("card-inspect.sh"), _CARD_WRITER.with_name("card-slots.sh"))
    started = False
    finished = False
    try:
        for path in tools:
            transport.upload(session, str(path), f"{work}/{path.name}", diagnostic=log.record)
        started = True
        result = transport.run_remote(
            session,
            shlex.join(["sh", f"{work}/card-inspect.sh", card.device, target]),
            capture_output=True,
            shared=True,
        )
        for line in result.stdout.splitlines():
            log.message(line)
        if result.returncode:
            log.record(result.stderr.strip())
            fail("Card inspection did not confirm a safe unmount; keep the phone powered")
        finished = True
    finally:
        if started and not finished:
            log.message(
                "The card inspection may still be active or mounted. Keep the phone powered."
            )
        else:
            cleanup = shlex.join(["rm", "-f", "--", *(f"{work}/{path.name}" for path in tools)])
            with suppress(OSError, subprocess.TimeoutExpired, SystemExit):
                transport.run_remote(
                    session,
                    f"{cleanup} && rmdir -- {work}",
                    capture_output=True,
                    shared=True,
                    timeout=5,
                )


def _install_card(  # noqa: PLR0913 -- the kit and consent inputs stay explicit.
    connection: tuple[Any, dict[str, Any]],
    firmware: dict[str, tuple[FirmwareInput, ...]],
    log: RunLog,
    *,
    bundle: Path,
    layout: CardLayout,
    confirm: Callable[[SdCard, int | None], bool] | None,
    feature_mask_for: Callable[[dict[str, tuple[FirmwareInput, ...]]], int],
) -> None:
    feature_mask = feature_mask_for(firmware)
    cards = _list_cards(connection, log)
    card = _select_card(cards)
    if card.bytes < layout.capacity_bytes:
        fail("The selected SD card is too small")
    _require_writable_card(connection, card)
    log.message(f"Shared files (FAT32 partition): {layout.boot_size // _MIB} MiB")
    log.message(
        f"FPLinux (ext4 partition): {layout.root_size // _MIB} MiB initially, "
        f"{(card.bytes - layout.root_offset) // _MIB} MiB after first-boot expansion"
    )
    with preparation_progress(connection, log, initial="card-consent") as progress:
        accepted = confirm is not None and confirm(card, feature_mask)
        if not accepted and progress is not None:
            progress.stage("cancelled")
    if not accepted:
        fail("Card installation cancelled")
    with preparation_progress(connection, log, initial="card-sending"):
        _write_card(
            connection,
            card,
            bundle,
            layout=layout,
            firmware=firmware,
            feature_mask=feature_mask,
            log=log,
        )


def _change_card(  # noqa: PLR0913 -- selected assets, consent and transport stay independent.
    connection: tuple[Any, dict[str, Any]],
    firmware: dict[str, tuple[FirmwareInput, ...]],
    log: RunLog,
    *,
    bundle: Path,
    layout: CardLayout,
    action: CardAction,
    confirm: Callable[[SdCard, int | None], bool] | None,
    build_id: str | None,
    feature_mask_for: Callable[[dict[str, tuple[FirmwareInput, ...]]], int],
    confirm_feature_loss: Callable[[CardFeatureChange], bool] | None,
) -> bool | None:
    from .card_update import rollback_card, update_card  # noqa: PLC0415 -- write actions only.

    card = _select_card(_list_cards(connection, log))
    if card.bytes < layout.capacity_bytes:
        fail("The selected SD card is too small")
    with preparation_progress(connection, log, initial="card-consent") as progress:
        accepted = confirm is not None and confirm(card, None)
        if not accepted and progress is not None:
            progress.stage("cancelled")
    if not accepted:
        fail(f"Card {action} cancelled")
    if build_id is not None:
        rollback_card(connection, card, layout, build_id=build_id, log=log)
        return None

    feature_mask = feature_mask_for(firmware)
    card_dir = bundle / "card"
    apk_members = card_package_members(_manifest(bundle)["files"])
    with tempfile.TemporaryDirectory(prefix="card-media-", dir=log.path.parent) as temporary:
        destination = private_directory(Path(temporary))
        try:
            personal, checksums, fit, manifest = prepare_card_update_media(
                card_dir, destination, layout, firmware, feature_mask=feature_mask
            )
        except CardKitError as error:
            fail(str(error))
        return update_card(
            connection,
            card,
            layout,
            assets={
                "root.ext4.xz": card_dir / "root.ext4.xz",
                "board.tar": card_dir / "board.tar",
                personal.name: personal,
                manifest.name: manifest,
                checksums.name: checksums,
                fit.name: fit,
                **{name: card_dir / name for name in CARD_APK_PREFLIGHT},
                **{name.removeprefix("card/"): bundle / name for name in apk_members},
            },
            log=log,
            confirm_feature_loss=confirm_feature_loss,
        )


def run_card(  # noqa: PLR0913 -- selected assets and card confirmation are independent.
    request: CardRequest,
    bundle: Path,
    data: Path,
    logs: Path,
    *,
    card_bundle: Path | None = None,
    confirm: Callable[[SdCard, int | None], bool] | None = None,
    confirm_feature_loss: Callable[[CardFeatureChange], bool] | None = None,
    log: RunLog | None = None,
) -> int:
    """Start or reuse one RAM reader for card discovery, preparation and writing."""
    error = card_selection_error(
        request.action,
        request.card_cid,
        request.build_id,
        may_confirm=confirm is not None,
        warm_restart=request.warm_restart,
    )
    if error is not None:
        fail(error)
    if request.action == "inspect":
        return run_phone(
            request,
            bundle,
            data,
            logs,
            inspect_card=_inspect_card,
            log=log,
        )

    def prepare_card(admitted: ValidatedBundle) -> CardInstaller:
        assets = admitted.root if card_bundle is None else card_bundle
        try:
            layout = load_verified_card_kit(admitted.root, assets)
        except (OSError, ValueError, CardKitError) as error:
            fail(str(error))
        feature_mask_for = partial(feature_mask, admitted.runtime)
        if request.action == "install":
            return partial(
                _install_card,
                bundle=assets,
                layout=layout,
                confirm=confirm,
                feature_mask_for=feature_mask_for,
            )
        return partial(
            _change_card,
            bundle=assets,
            layout=layout,
            action=request.action,
            confirm=confirm,
            build_id=request.build_id,
            feature_mask_for=feature_mask_for,
            confirm_feature_loss=confirm_feature_loss,
        )

    return run_phone(
        request,
        bundle,
        data,
        logs,
        prepare_card=prepare_card,
        log=log,
    )
