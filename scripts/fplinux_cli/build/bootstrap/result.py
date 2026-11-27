# SPDX-License-Identifier: GPL-2.0-only
"""Artifacts and optional upload regions produced by a bootstrap build."""

from __future__ import annotations

from dataclasses import dataclass
from typing import TYPE_CHECKING, TypedDict

if TYPE_CHECKING:
    from pathlib import Path, PurePosixPath


class PayloadRegion(TypedDict):
    """One compact-file region and its physical upload destination."""

    offset: int
    size: int
    load_address: int


@dataclass(frozen=True)
class ColdSdBootstrap:
    """Platform-owned ROM reader and the relative FAT path it loads."""

    reader: Path
    stage0: Path
    stage0_fat_path: PurePosixPath
    reader_limit: int


@dataclass(frozen=True)
class BootstrapBuild:
    """Verified public payload and its host-side session contract."""

    image: Path
    map: Path
    personalization: dict[str, int | str]
    regions: dict[str, PayloadRegion] | None = None
    dtb: Path | None = None
    cold_sd: ColdSdBootstrap | None = None
