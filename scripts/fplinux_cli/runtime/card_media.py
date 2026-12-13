# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: EM101 -- card media failures use exact diagnostics.
"""Prepare a release card kit using the admitted data from one phone."""

from __future__ import annotations

import hashlib
import json
import tarfile
from io import BytesIO
from typing import TYPE_CHECKING

from fplinux_cli.artifacts.card_kit import (
    FIT_AUDIO_CPIO_BYTES,
    CardKitError,
    personalize_fit_features,
    verify_fit_slot,
)
from fplinux_cli.common import sha256_bytes
from fplinux_cli.device_data.cpio import create_device_data_initramfs
from fplinux_cli.device_data.inputs import firmware_storage, rootfs_firmware_inputs

from .events import Progress

if TYPE_CHECKING:
    from collections.abc import Mapping, Sequence
    from pathlib import Path
    from typing import IO, TextIO

    from fplinux_cli.artifacts.card_kit import CardLayout
    from fplinux_cli.device_data.inputs import FirmwareInput
    from fplinux_cli.runtime.events import RunLog


def report_card_progress(
    log: RunLog, operation: str, stage: str, completed: int | None, total: int | None
) -> None:
    """Publish only measured writer stages reported by the authenticated reader."""
    labels = {
        "card-sending": "Transferring card files",
        "card-writing": "Writing the system card",
        "card-verifying": "Verifying the system card",
        "card-selecting": "Selecting the prepared system",
        "card-syncing": "Syncing and unmounting the system card",
        "card-pending": "The new system awaits its first boot",
        "card-ready": "The system card is ready",
    }
    message = labels[stage]
    if completed is not None and total is not None:
        message += f": {completed} / {total} bytes"
    log.progress(
        Progress(operation, stage, "running", completed=completed, total=total), message=message
    )


def write_card_archive(assets: Mapping[str, Path], destination: IO[bytes]) -> None:
    """Stream regular files under the supplied archive names."""
    with tarfile.open(fileobj=destination, mode="w|", format=tarfile.USTAR_FORMAT) as archive:
        for name, path in sorted(assets.items()):
            with path.open("rb") as source:
                member = tarfile.TarInfo(name)
                member.size = path.stat().st_size
                member.mode = 0o600
                archive.addfile(member, source)


def _personalize_fit(
    template: bytes,
    layout: CardLayout,
    firmware: Mapping[str, Sequence[FirmwareInput]],
    *,
    feature_mask: int,
) -> bytes:
    data_offset, hash_offset = layout.fit_ramdisk_offset, layout.fit_hash_offset
    data_end = data_offset + layout.fit_ramdisk_size
    audio_offset = data_end - FIT_AUDIO_CPIO_BYTES
    ramdisk = template[data_offset:data_end]
    verify_fit_slot(template, ramdisk, data_offset, hash_offset)
    empty = create_device_data_initramfs({}).ljust(FIT_AUDIO_CPIO_BYTES, b"\0")
    if template[audio_offset:data_end] != empty:
        raise CardKitError("Release FIT has no empty early audio archive")
    audio = create_device_data_initramfs({"audio-profile": firmware.get("audio-profile", ())})
    if len(audio) > FIT_AUDIO_CPIO_BYTES:
        raise CardKitError("Prepared audio firmware exceeds the release FIT ramdisk slot")
    fit = bytearray(personalize_fit_features(template, feature_mask))
    fit[audio_offset:data_end] = audio.ljust(FIT_AUDIO_CPIO_BYTES, b"\0")
    digest = hashlib.sha256(memoryview(fit)[data_offset:data_end]).digest()
    fit[hash_offset : hash_offset + len(digest)] = digest
    return bytes(fit)


def _write_board_checksums(archive: Path, records: TextIO, *, prefix: str) -> None:
    try:
        with tarfile.open(archive, "r:") as board:
            for member in board:
                if not member.isfile():
                    continue
                contents = board.extractfile(member)
                if contents is None:
                    raise CardKitError(f"Cannot read board archive file {member.name}")
                with contents:
                    digest = sha256_bytes(contents.read())
                records.write(f"{digest}  {prefix}{member.name}\n")
    except tarfile.TarError as error:
        raise CardKitError(f"Cannot read the board archive: {error}") from error


def _write_personal_archive(
    archive: Path,
    records: TextIO,
    firmware: Mapping[str, Sequence[FirmwareInput]],
    *,
    prefix: str,
) -> None:
    entries: dict[str, bytes] = {}
    for item in rootfs_firmware_inputs(firmware):
        name, contents = firmware_storage(item)
        path = f"lib/firmware/{name}"
        if path in entries:
            raise CardKitError(f"Firmware destination already exists: {path}")
        entries[path] = contents
    with tarfile.open(archive, "x", format=tarfile.USTAR_FORMAT) as output:
        for path, contents in sorted(entries.items()):
            member = tarfile.TarInfo(path)
            member.mode = 0o600
            member.size = len(contents)
            output.addfile(member, BytesIO(contents))
            records.write(f"{sha256_bytes(contents)}  {prefix}{path}\n")


def _write_personal_manifest(
    destination: Path,
    firmware: Mapping[str, Sequence[FirmwareInput]],
    fit: bytes,
    feature_mask: int,
    archive: Path,
) -> Path:
    groups: dict[str, list[dict[str, str]]] = {}
    for name, inputs in sorted(firmware.items()):
        records = []
        for item in inputs:
            if sha256_bytes(item.contents) != item.sha256:
                raise CardKitError(f"Prepared phone data differs from its digest: {name}")
            records.append({"destination": item.destination, "sha256": item.sha256})
        groups[name] = sorted(records, key=lambda item: item["destination"])
    manifest = destination / "personal.manifest"
    payload = {
        "fit_sha256": sha256_bytes(fit),
        "archive_sha256": sha256_bytes(archive.read_bytes()),
        "groups": groups,
    }
    manifest.write_text(
        f"features={feature_mask}\n{json.dumps(payload, sort_keys=True, separators=(',', ':'))}\n",
        encoding="ascii",
        newline="\n",
    )
    return manifest


def prepare_card_media(
    card_dir: Path,
    destination: Path,
    layout: CardLayout,
    firmware: Mapping[str, Sequence[FirmwareInput]],
    *,
    feature_mask: int,
) -> tuple[Path, Path, Path, Path]:
    """Create the personal tar, ext4 file checksums and FIT for phone staging."""
    archive = destination / "personal.tar"
    checksums = destination / "installed.sha256"
    fit = destination / "fit.itb"
    fit.write_bytes(
        _personalize_fit(
            (card_dir / "fit.itb").read_bytes(), layout, firmware, feature_mask=feature_mask
        )
    )
    with checksums.open("x", encoding="utf-8", newline="\n") as records:
        _write_board_checksums(card_dir / "board.tar", records, prefix="system/a/root/")
        _write_personal_archive(archive, records, firmware, prefix="system/a/root/")
    manifest = _write_personal_manifest(
        destination, firmware, fit.read_bytes(), feature_mask, archive
    )
    return archive, checksums, fit, manifest


def prepare_card_update_media(
    card_dir: Path,
    destination: Path,
    layout: CardLayout,
    firmware: Mapping[str, Sequence[FirmwareInput]],
    *,
    feature_mask: int,
) -> tuple[Path, Path, Path, Path]:
    """Prepare the FIT and the board and personal files relative to either slot."""
    archive = destination / "personal.tar"
    checksums = destination / "board.sha256"
    fit = destination / "fit.itb"
    fit.write_bytes(
        _personalize_fit(
            (card_dir / "fit.itb").read_bytes(), layout, firmware, feature_mask=feature_mask
        )
    )
    with checksums.open("x", encoding="utf-8", newline="\n") as records:
        _write_board_checksums(card_dir / "board.tar", records, prefix="")
        _write_personal_archive(archive, records, firmware, prefix="")
    manifest = _write_personal_manifest(
        destination, firmware, fit.read_bytes(), feature_mask, archive
    )
    return archive, checksums, fit, manifest
