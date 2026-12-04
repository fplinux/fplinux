# SPDX-License-Identifier: GPL-2.0-only
"""Admit persistent phone inputs by their acquisition and preparation dependencies."""

from __future__ import annotations

import json
from dataclasses import asdict, dataclass
from typing import TYPE_CHECKING, Any

from fplinux_cli.common import canonical_json_bytes, fail, sha256_bytes, sha256_file
from fplinux_cli.device_data.inputs import capture_phone_data

if TYPE_CHECKING:
    from pathlib import Path

    from fplinux_cli.device_data.inputs import FirmwareInput
    from fplinux_cli.device_data.nand_backup import BackupRecord
    from fplinux_cli.device_data.original_files import OriginalFilesSource
    from fplinux_cli.device_data.prepare import DeviceDataSpec, DeviceDataTools


def preparation_identity(spec: DeviceDataSpec, tools: DeviceDataTools, *, source_kind: str) -> str:
    """Bind the selected preparation code to its actual optional native ECC decoder."""
    if spec.preparation_recipe is None:
        fail("This phone-data selection has no preparation implementation")
    native = None
    if source_kind == "physical-nand" and spec.nand is not None and "ecc_format" in spec.nand:
        if tools.nand_ecc is None:
            fail("device-data preparation requires its native NAND ECC decoder")
        native = sha256_file(tools.nand_ecc)
    return sha256_bytes(
        canonical_json_bytes({"implementation": spec.preparation_recipe, "native_ecc": native})
    )


@dataclass(frozen=True)
class SelectedPreparation:
    """Receipt-admitted bytes and deterministic unavailable group reasons."""

    groups: dict[str, tuple[FirmwareInput, ...]]
    unavailable: dict[str, str]


def selected_preparation(
    spec: DeviceDataSpec,
    tools: DeviceDataTools,
    destination: Path,
    backup: BackupRecord,
) -> SelectedPreparation | None:
    """Admit the current physical source and every recorded outcome."""
    if backup.target != spec.target:
        return None
    from .nand_geometry import nand_interface  # noqa: PLC0415 -- physical cache boundary.

    if backup.interface != nand_interface(spec.nand):
        return None
    if (
        spec.nand is not None
        and "acquisition_recipe" in spec.nand
        and backup.acquisition_recipe != spec.nand["acquisition_recipe"]
    ):
        return None
    return _selected_preparation(
        spec,
        tools,
        destination,
        source={
            "kind": "physical-nand",
            "size": backup.geometry.raw_bytes,
            "sha256": backup.sha256,
        },
        geometry=asdict(backup.geometry),
    )


def prepared_data_current(
    spec: DeviceDataSpec,
    tools: DeviceDataTools,
    destination: Path,
    backup: BackupRecord,
) -> bool:
    """Require current implementation, source geometry and independently admitted output bytes."""
    return selected_preparation(spec, tools, destination, backup) is not None


def current_original_files(spec: DeviceDataSpec, directory: Path) -> OriginalFilesSource | None:
    """Reuse selected files only after their acquisition and complete bytes are admitted."""
    from .original_files import (  # noqa: PLC0415 -- selected original-file cache.
        read_original_files,
    )

    if spec.emmc is None and spec.originals_parser is None:
        fail("original files require a named-original parser")
    try:
        source = read_original_files(spec.target, directory / "manifest.json")
        if spec.emmc is None:
            return source
        from .emmc import validate_file_selections  # noqa: PLC0415 -- selected eMMC acquisition.

        selections = validate_file_selections(spec.emmc["files"])
    except OSError, ValueError, SystemExit:
        return None
    if source.acquisition_recipe != spec.emmc["acquisition_recipe"]:
        return None
    if set(source.files) != {selection.name for selection in selections}:
        return None
    if any(len(source.files[selection.name]) > selection.max_bytes for selection in selections):
        return None
    return source


def selected_original_preparation(
    spec: DeviceDataSpec,
    tools: DeviceDataTools,
    destination: Path,
    source: OriginalFilesSource,
) -> SelectedPreparation | None:
    """Admit original-file groups without claiming they came from a NAND image."""
    selected = _selected_preparation(
        spec,
        tools,
        destination,
        source={
            "kind": "original-files",
            "size": len(source.manifest),
            "sha256": sha256_bytes(source.manifest),
        },
        geometry=None,
    )
    if (
        selected is not None
        and source.acquisition_recipe is not None
        and not set(spec.required_declarations).issubset(
            set(selected.groups) | set(selected.unavailable)
        )
    ):
        return None
    return selected


def prepared_originals_current(
    spec: DeviceDataSpec,
    tools: DeviceDataTools,
    destination: Path,
    source: OriginalFilesSource,
) -> bool:
    """Keep preparation identity separate from acquisition of reusable original files."""
    return selected_original_preparation(spec, tools, destination, source) is not None


def _read_preparation_receipt(destination: Path) -> object:
    """Read the selected receipt without interpreting its contents."""
    receipt = destination / "receipt.json"
    if receipt.is_symlink() or not receipt.is_file():
        return None
    return json.loads(receipt.read_text(encoding="utf-8"))


def _receipt_groups(
    spec: DeviceDataSpec, records: list[Any]
) -> tuple[dict[str, Any], dict[str, str]] | None:
    """Validate group outcomes without requiring one group's files for another."""
    saved: dict[str, Any] = {}
    unavailable: dict[str, str] = {}
    for group in records:
        if (
            not isinstance(group, dict)
            or not isinstance(group["name"], str)
            or group["name"] in saved
            or group["name"] in unavailable
            or group["name"] not in spec.groups
        ):
            return None
        if group.get("status") == "unavailable":
            if (
                set(group) != {"name", "status", "reason"}
                or not isinstance(group["reason"], str)
                or not group["reason"]
            ):
                return None
            unavailable[group["name"]] = group["reason"]
            continue
        if (
            group.get("status") != "prepared"
            or not {"name", "status", "originals", "prepared"}.issubset(group)
            or set(group) - {"name", "status", "originals", "prepared", "reports"}
        ):
            return None
        saved[group["name"]] = group["prepared"]
    return saved, unavailable


def _receipt_records(  # noqa: PLR0913 -- receipt identity and source constraints are distinct.
    spec: DeviceDataSpec,
    tools: DeviceDataTools,
    value: object,
    *,
    source: dict[str, Any],
    geometry: dict[str, Any] | None,
    identity: str,
) -> list[Any] | None:
    """Validate receipt identity and collect independently sourced group records."""
    if not isinstance(value, dict) or set(value) != {
        "format_version",
        "source",
        "groups",
        "preparation_recipe",
        "geometry",
        "other_sources",
    }:
        return None
    if (
        type(value["format_version"]) is not int
        or value["format_version"] != 1
        or value["preparation_recipe"] != identity
        or value["geometry"] != geometry
        or value["source"] != source
    ):
        return None
    groups = value["groups"]
    other_sources = value["other_sources"]
    if not isinstance(groups, list) or not isinstance(other_sources, list):
        return None
    records = list(groups)
    for other in other_sources:
        if (
            not isinstance(other, dict)
            or set(other) != {"source", "preparation_recipe", "groups"}
            or not isinstance(other["source"], dict)
            or set(other["source"]) != {"kind", "size", "sha256"}
            or other["source"]["kind"] != "original-files"
            or other["preparation_recipe"]
            != preparation_identity(spec, tools, source_kind="original-files")
            or not isinstance(other["groups"], list)
        ):
            return None
        records.extend(other["groups"])
    primary_names = {group.get("name") for group in groups if isinstance(group, dict)}
    if source["kind"] == "physical-nand" and primary_names != set(spec.groups):
        return None
    return records


def _selected_preparation(
    spec: DeviceDataSpec,
    tools: DeviceDataTools,
    destination: Path,
    *,
    source: dict[str, Any],
    geometry: dict[str, Any] | None,
) -> SelectedPreparation | None:
    """Admit the last selected preparation without attributing preserved groups to its source."""
    identity = preparation_identity(spec, tools, source_kind=source["kind"])
    try:
        value = _read_preparation_receipt(destination)
        records = _receipt_records(
            spec, tools, value, source=source, geometry=geometry, identity=identity
        )
        if records is None:
            return None
        outcomes = _receipt_groups(spec, records)
        if outcomes is None:
            return None
        saved, unavailable = outcomes
        actual = capture_phone_data({name: spec.groups[name] for name in saved}, destination)
    except OSError, ValueError, SystemExit, KeyError, TypeError:
        return None
    if saved != {
        name: [firmware.recipe_record() for firmware in files] for name, files in actual.items()
    }:
        return None
    return SelectedPreparation(actual, unavailable)


def preserved_original_sources(
    spec: DeviceDataSpec,
    tools: DeviceDataTools,
    destination: Path,
    *,
    replacing: set[str],
) -> tuple[list[dict[str, Any]], dict[str, tuple[FirmwareInput, ...]]]:
    """Keep only independently receipted original-file groups not being replaced."""
    try:
        receipt = destination / "receipt.json"
        if receipt.is_symlink() or not receipt.is_file():
            return [], {}
        value = json.loads(receipt.read_text(encoding="utf-8"))
        source = value["source"]
        selected = _selected_preparation(
            spec, tools, destination, source=source, geometry=value["geometry"]
        )
        if selected is None:
            return [], {}
        candidates = list(value["other_sources"])
        if source["kind"] == "original-files":
            candidates.insert(
                0,
                {
                    "source": source,
                    "preparation_recipe": value["preparation_recipe"],
                    "groups": value["groups"],
                },
            )
        retained = []
        names: set[str] = set()
        for candidate in candidates:
            groups = [
                group
                for group in candidate["groups"]
                if group["status"] == "prepared" and group["name"] not in replacing
            ]
            if groups:
                retained.append({**candidate, "groups": groups})
                names.update(group["name"] for group in groups)
        return retained, {name: selected.groups[name] for name in names}
    except OSError, ValueError, KeyError, TypeError:
        return [], {}
