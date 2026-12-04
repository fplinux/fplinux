# SPDX-License-Identifier: GPL-2.0-only
"""Validate the target-owned file selection for the live eMMC reader."""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import PurePosixPath


class EmmcError(ValueError):
    """The live reader's selected originals violate the source contract."""


@dataclass(frozen=True)
class FileSelection:
    """One required original and its ordered filesystem source locations."""

    name: str
    locations: tuple[tuple[str, str], ...]
    max_bytes: int


def validate_file_selections(value: object) -> tuple[FileSelection, ...]:
    """Admit target-owned names and locations before reading the phone."""
    if not isinstance(value, list) or not value:
        message = "eMMC file selection must be a non-empty list"
        raise EmmcError(message)
    selected = []
    names: set[str] = set()
    for entry in value:
        if not isinstance(entry, dict) or set(entry) != {"name", "locations", "max_bytes"}:
            message = "eMMC file selection requires name, locations and max_bytes"
            raise EmmcError(message)
        name, locations, maximum = entry["name"], entry["locations"], entry["max_bytes"]
        if (
            not isinstance(name, str)
            or not name
            or name in {".", ".."}
            or PurePosixPath(name).name != name
            or "\\" in name
            or ":" in name
            or "\0" in name
            or name in names
        ):
            message = "eMMC original names must be unique safe filenames"
            raise EmmcError(message)
        if type(maximum) is not int or maximum <= 0:
            raise EmmcError(f"eMMC original {name} requires a positive max_bytes")
        if not isinstance(locations, list) or not locations:
            raise EmmcError(f"eMMC original {name} requires source locations")
        admitted = []
        for location in locations:
            if (
                not isinstance(location, list)
                or len(location) != 2
                or not all(isinstance(part, str) and part for part in location)
            ):
                raise EmmcError(f"eMMC original {name} has an invalid source location")
            partition, path = location
            if (
                "/" in partition
                or "\\" in partition
                or "\0" in partition
                or not path.startswith("/")
                or "\\" in path
                or "\0" in path
                or any(part in {"", ".", ".."} for part in path[1:].split("/"))
            ):
                raise EmmcError(f"eMMC original {name} has an unsafe source location")
            admitted.append((partition, path))
        names.add(name)
        selected.append(FileSelection(name, tuple(admitted), maximum))
    return tuple(selected)
