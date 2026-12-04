# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: EM101 -- card media failures use exact diagnostics.
"""Prepare a release card kit using the admitted data from one phone."""

from __future__ import annotations

import hashlib
import json
import tarfile
import tempfile
from io import BytesIO, StringIO
from pathlib import Path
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
from fplinux_cli.fdt import FdtError, parse_fdt

from .events import Progress

if TYPE_CHECKING:
    from collections.abc import Mapping, Sequence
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


def prepare_manual_card_media(
    fit: Path,
    destination: Path,
    firmware: Mapping[str, Sequence[FirmwareInput]],
    *,
    feature_mask: int,
) -> tuple[Path, Path]:
    """Bind an already personalized audio FIT and the factory image to the same phone data."""
    template = fit.read_bytes()
    try:
        ranges = parse_fdt(template, allow_structure_padding=True).property_ranges
        ramdisk = template[ranges["/images/ramdisk"]["data"]]
        ramdisk_hash = template[ranges["/images/ramdisk/hash"]["value"]]
        algorithm = template[ranges["/images/ramdisk/hash"]["algo"]]
    except (FdtError, KeyError) as error:
        raise CardKitError("The manual card FIT has an invalid ramdisk") from error
    if (
        algorithm != b"sha256\0"
        or len(ramdisk) < FIT_AUDIO_CPIO_BYTES
        or sha256_bytes(ramdisk) != ramdisk_hash.hex()
    ):
        raise CardKitError("The manual card FIT ramdisk failed verification")
    audio = create_device_data_initramfs({"audio-profile": firmware.get("audio-profile", ())})
    if len(audio) > FIT_AUDIO_CPIO_BYTES or ramdisk[-FIT_AUDIO_CPIO_BYTES:] != audio.ljust(
        FIT_AUDIO_CPIO_BYTES, b"\0"
    ):
        raise CardKitError("The manual card FIT audio differs from the selected phone data")
    output = destination / "manual-fit.itb"
    output.write_bytes(personalize_fit_features(template, feature_mask))
    archive = destination / "manual-personal.tar"
    _write_personal_archive(archive, StringIO(), firmware, prefix="")
    manifest = _write_personal_manifest(
        destination, firmware, output.read_bytes(), feature_mask, archive
    )
    return output, manifest


def verify_manual_card_media(
    fit: Path,
    manifest: Path,
    firmware: Mapping[str, Sequence[FirmwareInput]],
    *,
    feature_mask: int,
) -> None:
    """Require a factory FIT and manifest to describe the same selected phone data."""
    payload = fit.read_bytes()
    try:
        outer = parse_fdt(payload, allow_structure_padding=True).property_ranges
        dtb = payload[outer["/images/fdt"]["data"]]
        inner = parse_fdt(dtb, allow_structure_padding=True).property_ranges
        cell = dtb[inner["/fplinux-session"]["fplinux,features"]]
        purpose = dtb[inner["/fplinux-session"]["fplinux,boot-purpose"]]
        digest = payload[outer["/images/fdt/hash"]["value"]]
        dtb_algorithm = payload[outer["/images/fdt/hash"]["algo"]]
        ramdisk = payload[outer["/images/ramdisk"]["data"]]
        ramdisk_digest = payload[outer["/images/ramdisk/hash"]["value"]]
        ramdisk_algorithm = payload[outer["/images/ramdisk/hash"]["algo"]]
    except (FdtError, KeyError) as error:
        raise CardKitError("The factory card FIT is invalid") from error
    if type(feature_mask) is not int or not 0 <= feature_mask <= 0xF:
        raise CardKitError("Invalid card feature mask")
    audio = create_device_data_initramfs({"audio-profile": firmware.get("audio-profile", ())})
    if (
        cell != feature_mask.to_bytes(4, "big")
        or purpose != bytes(4)
        or dtb_algorithm != b"sha256\0"
        or ramdisk_algorithm != b"sha256\0"
        or hashlib.sha256(dtb).digest() != digest
        or hashlib.sha256(ramdisk).digest() != ramdisk_digest
        or len(audio) > FIT_AUDIO_CPIO_BYTES
        or ramdisk[-FIT_AUDIO_CPIO_BYTES:] != audio.ljust(FIT_AUDIO_CPIO_BYTES, b"\0")
    ):
        raise CardKitError("The factory card FIT differs from the selected phone data")
    with tempfile.TemporaryDirectory(prefix="fplinux-card-manifest-") as temporary:
        directory = Path(temporary)
        archive = directory / "personal.tar"
        _write_personal_archive(archive, StringIO(), firmware, prefix="")
        expected = _write_personal_manifest(directory, firmware, payload, feature_mask, archive)
        if manifest.read_bytes() != expected.read_bytes():
            raise CardKitError("The factory card manifest differs from the selected phone data")
