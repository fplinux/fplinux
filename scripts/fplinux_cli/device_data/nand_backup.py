# SPDX-License-Identifier: GPL-2.0-only
"""Admit and publish saved raw NAND images and their acquisition receipts."""

from __future__ import annotations

import json
import os
import re
import tempfile
from contextlib import suppress
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import TYPE_CHECKING, cast

from fplinux_cli.common import (
    canonical_json_bytes,
    fail,
    is_sha256,
    replace_file_atomically,
    sha256_bytes,
    sha256_file,
)
from fplinux_cli.device_data.nand_geometry import (
    GEOMETRY_SIZE_KEYS,
    NandGeometry,
    require_consistent_geometry,
    require_declared_geometry,
)

if TYPE_CHECKING:
    from collections.abc import Callable, Mapping
    from typing import Any, BinaryIO

_RECEIPT_KEYS = frozenset(
    {
        "format_version",
        "interface",
        "id_bytes",
        "chip",
        *GEOMETRY_SIZE_KEYS,
        "sha256",
        "target",
        "acquisition_recipe",
    }
)


@dataclass(frozen=True)
class BackupRecord:
    """Validated geometry and acquisition identity bound to exact backup bytes."""

    geometry: NandGeometry
    interface: str
    target: str
    acquisition_recipe: str
    sha256: str


@dataclass(frozen=True)
class BackupSnapshot:
    """A managed backup and receipt admitted together under the store lock."""

    record: BackupRecord
    raw: bytes


def backup_receipt_path(backup: Path) -> Path:
    """Return the geometry receipt path that belongs beside one backup file."""
    return backup.with_name(f"{backup.name}.json")


def _pair_root(output: Path) -> Path:
    return output.with_name(f".{output.name}.pairs")


def resolve_managed_backup(output: Path) -> Path | None:
    """Resolve the active pair once; never interpret an old flat image as managed."""
    root = _pair_root(output)
    pointer = root / "current"
    if not pointer.exists() and not pointer.is_symlink():
        return None
    if root.is_symlink() or not root.is_dir() or pointer.is_symlink() or not pointer.is_file():
        fail(f"NAND backup selection is invalid: {pointer}")
    try:
        generation = pointer.read_text(encoding="ascii")
    except (OSError, UnicodeError) as error:
        fail(f"NAND backup selection cannot be read: {error}")
    if re.fullmatch(r"g-[a-z0-9_]{8}\n", generation) is None:
        fail("NAND backup selection is invalid")
    directory = root / generation.rstrip("\n")
    if directory.is_symlink() or not directory.is_dir():
        fail("NAND backup selection is missing")
    return directory / output.name


def _sync_directory(path: Path) -> None:
    if os.name == "nt":
        return
    descriptor = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def _remove_pair(backup: Path) -> None:
    """Remove only a complete, validated pair inside a managed generation."""
    receipt = backup_receipt_path(backup)
    directory = backup.parent
    if directory.is_symlink() or set(directory.iterdir()) != {backup, receipt}:
        return
    if any(path.is_symlink() or not path.is_file() for path in (backup, receipt)):
        return
    if read_backup_record(backup, backup.read_bytes()) is None:
        return
    backup.unlink()
    receipt.unlink()
    directory.rmdir()


def _remove_unselected_pairs(root: Path, selected: Path, name: str) -> None:
    """Remove verified redundant generations after the new selection is durable."""
    for directory in root.iterdir():
        if directory == selected or re.fullmatch(r"g-[a-z0-9_]{8}", directory.name) is None:
            continue
        if directory.is_symlink() or not directory.is_dir():
            continue
        with suppress(OSError, SystemExit):
            _remove_pair(directory / name)
    _sync_directory(root)


def read_backup_bytes(path: Path) -> bytes:
    """Read one regular NAND backup without changing or replacing it."""
    if path.is_symlink() or not path.is_file():
        fail(f"NAND backup is missing or invalid: {path}")
    try:
        return path.read_bytes()
    except OSError as error:
        fail(f"NAND backup cannot be read: {path}: {error}")


def read_backup_record(backup: Path, raw: bytes) -> BackupRecord | None:
    """Admit the acquisition receipt recorded for exactly these backup bytes."""
    receipt = backup_receipt_path(backup)
    if not receipt.exists() and not receipt.is_symlink():
        return None
    if receipt.is_symlink() or not receipt.is_file():
        fail(f"NAND backup receipt is not a regular file: {receipt}")
    try:
        value = json.loads(receipt.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        fail(f"NAND backup receipt cannot be read: {receipt}: {error}")
    return _validated_backup_record(value, backup, len(raw), sha256_bytes(raw))


def _validated_backup_record(
    value: object, backup: Path, raw_size: int, digest: str
) -> BackupRecord:
    """Apply the receipt contract to an already measured source."""
    receipt = backup_receipt_path(backup)
    if not isinstance(value, dict) or set(value) != _RECEIPT_KEYS:
        fail(f"NAND backup receipt must contain exactly: {', '.join(sorted(_RECEIPT_KEYS))}")
    if type(value["format_version"]) is not int or value["format_version"] != 1:
        fail(f"NAND backup receipt has an unsupported format version: {receipt}")
    if value["interface"] not in ("spi", "parallel"):
        fail(f"NAND backup receipt has an invalid interface: {receipt}")
    for key in ("id_bytes", "chip", "sha256", "target", "acquisition_recipe"):
        if not isinstance(value[key], str):
            fail(f"NAND backup receipt {key} must be a string: {receipt}")
    for key in GEOMETRY_SIZE_KEYS:
        if type(value[key]) is not int:
            fail(f"NAND backup receipt {key} must be an integer: {receipt}")
    for key in ("sha256", "acquisition_recipe"):
        if not is_sha256(value[key]):
            fail(f"NAND backup receipt {key} must be a lowercase SHA-256 digest: {receipt}")
    if re.fullmatch(r"[a-z0-9]+(?:-[a-z0-9]+)*", value["target"]) is None:
        fail(f"NAND backup receipt has an invalid target: {receipt}")
    if re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._+-]{0,79}", value["chip"]) is None:
        fail(f"NAND backup receipt has an invalid chip name: {receipt}")
    geometry = require_consistent_geometry(
        NandGeometry(
            id_bytes=value["id_bytes"],
            chip=value["chip"],
            page_main_bytes=value["page_main_bytes"],
            oob_bytes=value["oob_bytes"],
            pages_per_block=value["pages_per_block"],
            block_count=value["block_count"],
            raw_bytes=value["raw_bytes"],
        ),
        f"NAND backup receipt {receipt}",
    )
    if geometry.raw_bytes != raw_size:
        fail(
            f"NAND backup receipt {receipt} describes a {geometry.raw_bytes}-byte backup; "
            f"{backup} has {raw_size} bytes"
        )
    if value["sha256"] != digest:
        fail(f"NAND backup receipt {receipt} describes different backup bytes than {backup}")
    return BackupRecord(
        geometry, value["interface"], value["target"], value["acquisition_recipe"], value["sha256"]
    )


def read_backup_geometry(backup: Path, raw: bytes) -> NandGeometry | None:
    """Return the device-reported geometry recorded for exactly these backup bytes."""
    record = read_backup_record(backup, raw)
    return None if record is None else record.geometry


def current_backup(backup: Path, *, target: str, nand: Mapping[str, Any]) -> BackupRecord | None:
    """Return the record for a currently admitted managed backup."""
    snapshot = current_backup_snapshot(backup, target=target, nand=nand)
    return None if snapshot is None else snapshot.record


def current_backup_snapshot(
    backup: Path, *, target: str, nand: Mapping[str, Any]
) -> BackupSnapshot | None:
    """Treat an absent, incompatible or incomplete acquisition record as a cache miss."""
    try:
        selected = resolve_managed_backup(backup)
        if selected is None or not selected.is_file() or selected.is_symlink():
            return None
        raw = selected.read_bytes()
        record = read_backup_record(selected, raw)
        if (
            record is None
            or record.target != target
            or record.interface != nand.get("interface", "spi")
            or record.acquisition_recipe != nand["acquisition_recipe"]
        ):
            return None
        require_declared_geometry(
            record.geometry, target=target, nand=nand, source="saved NAND backup"
        )
    except SystemExit, ValueError:
        return None
    return BackupSnapshot(record, raw)


def require_backup_destination(output: Path, acquisition_recipe: str) -> None:
    """Admit the raw destination and receipt before reading or importing an image."""
    if not is_sha256(acquisition_recipe):
        fail("NAND acquisition recipe must be a lowercase SHA-256 digest")
    if output.name in {"", ".", ".."}:
        fail("NAND backup output must name a file")
    parent = output.parent
    if parent.is_symlink() or not parent.is_dir():
        fail(f"NAND backup output directory is missing or invalid: {parent}")
    root = _pair_root(output)
    if root.is_symlink() or (root.exists() and not root.is_dir()):
        fail(f"NAND backup pair directory is invalid: {root}")
    resolve_managed_backup(output)


def _publish_backup(  # noqa: PLR0913 -- the receipt binds these distinct acquisition inputs.
    temporary: Path,
    output: Path,
    geometry: NandGeometry,
    *,
    target: str,
    acquisition_recipe: str,
    interface: str,
    capture: bool,
) -> tuple[BackupRecord, bytes | None]:
    """Write the receipt alongside the complete image before selecting this pair."""
    actual_size = temporary.stat().st_size
    if actual_size != geometry.raw_bytes:
        fail(f"incomplete raw NAND image: expected {geometry.raw_bytes} bytes, got {actual_size}")
    raw = temporary.read_bytes() if capture else None
    if raw is not None and len(raw) != geometry.raw_bytes:
        fail("NAND image changed while capturing its published contents")
    digest = sha256_bytes(raw) if raw is not None else sha256_file(temporary)
    record = {
        "format_version": 1,
        "interface": interface,
        **asdict(geometry),
        "sha256": digest,
        "target": target,
        "acquisition_recipe": acquisition_recipe,
    }
    admitted = _validated_backup_record(record, output, actual_size, digest)
    temporary.replace(output)
    replace_file_atomically(backup_receipt_path(output), canonical_json_bytes(record), 0o600)
    _sync_directory(output.parent)
    return admitted, raw


def write_backup(  # noqa: PLR0913 -- publication requires each distinct acquisition input.
    output: Path,
    geometry: NandGeometry,
    *,
    target: str,
    acquisition_recipe: str,
    interface: str = "spi",
    write_image: Callable[[BinaryIO], object],
    snapshot: Callable[[BackupSnapshot], None] | None = None,
) -> str:
    """Publish a verified generation by replacing a single selection pointer."""
    require_backup_destination(output, acquisition_recipe)
    require_consistent_geometry(geometry, "NAND backup geometry")
    if interface not in {"spi", "parallel"}:
        fail("NAND backup interface must be spi or parallel")
    root = _pair_root(output)
    root.mkdir(mode=0o700, exist_ok=True)
    _sync_directory(output.parent)
    directory = Path(tempfile.mkdtemp(dir=root, prefix="g-"))
    image = directory / output.name
    temporary = directory / ".image"
    selection_attempted = False
    try:
        with temporary.open("w+b") as stream:
            temporary.chmod(0o600)
            write_image(cast("BinaryIO", stream))
            stream.flush()
            os.fsync(stream.fileno())
        record, raw = _publish_backup(
            temporary,
            image,
            geometry,
            target=target,
            acquisition_recipe=acquisition_recipe,
            interface=interface,
            capture=snapshot is not None,
        )
        _sync_directory(root)
        # The replacement can succeed even if the call is interrupted before returning.
        selection_attempted = True
        replace_file_atomically(root / "current", f"{directory.name}\n".encode("ascii"), 0o600)
        _sync_directory(root)
        _remove_unselected_pairs(root, directory, output.name)
        if snapshot is not None and raw is not None:
            snapshot(BackupSnapshot(record, raw))
        return record.sha256
    finally:
        if not selection_attempted:
            with suppress(OSError):
                temporary.unlink(missing_ok=True)
                backup_receipt_path(image).unlink(missing_ok=True)
                image.unlink(missing_ok=True)
                directory.rmdir()


def save_backup_bytes(  # noqa: PLR0913 -- import retains the full acquisition contract.
    output: Path,
    raw: bytes,
    geometry: NandGeometry,
    *,
    target: str,
    acquisition_recipe: str,
    interface: str = "spi",
) -> Path:
    """Publish explicitly admitted backup bytes under the selected physical contract."""
    require_backup_destination(output, acquisition_recipe)
    require_consistent_geometry(geometry, "imported NAND geometry")
    write_backup(
        output,
        geometry,
        target=target,
        acquisition_recipe=acquisition_recipe,
        interface=interface,
        write_image=lambda stream: stream.write(raw),
    )
    selected = resolve_managed_backup(output)
    if selected is None:
        fail("NAND backup selection is missing after publication")
    return selected
