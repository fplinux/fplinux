# SPDX-License-Identifier: GPL-2.0-only
"""Load pinned loader assets and their bundle destinations."""

from __future__ import annotations

import tomllib
from typing import TYPE_CHECKING, Any

from fplinux_cli import common
from fplinux_cli.common import fail
from fplinux_cli.manifests.source_catalog import source_build_metadata
from fplinux_cli.manifests.values import (
    exact_table,
    nonempty_string,
    path_array,
    relative_value,
    sha256_value,
)

if TYPE_CHECKING:
    from collections.abc import Mapping, Sequence
    from pathlib import Path


def load_asset_sources(
    path: Path, *, source_root: Path | None = None, include_warm_fdl1: bool = True
) -> list[dict[str, Any]]:
    """Read the platform loader lock and resolve its selected outputs."""
    if path.is_symlink() or not path.is_file():
        fail(f"asset lock is missing or invalid: {path}")
    try:
        with path.open("rb") as stream:
            document = tomllib.load(stream)
    except (OSError, tomllib.TOMLDecodeError) as error:
        fail(f"asset lock is invalid: {error}")
    return resolve_asset_sources(
        document, source_root=source_root, include_warm_fdl1=include_warm_fdl1
    )


def resolve_asset_sources(
    document: object,
    *,
    source_root: Path | None = None,
    source_records: Mapping[str, Any] | None = None,
    include_warm_fdl1: bool = True,
) -> list[dict[str, Any]]:
    """Resolve the shared FDL1 and the independently pinned warm FDL1 output."""
    fields = {"fdl1"}
    if isinstance(document, dict) and "warm_fdl1" in document:
        fields.add("warm_fdl1")
    lock = exact_table(document, fields, "asset lock")
    use = exact_table(lock["fdl1"], {"source", "path"}, "asset fdl1")
    if source_root is None:
        source_root = common.ROOT
    if source_records is None:
        source_records = common.load_toml(source_root / "sources.lock.toml")
    source = _asset_source(use, "fdl1", source_records)
    if "warm_fdl1" not in lock or not include_warm_fdl1:
        return [source]

    warm_use = exact_table(lock["warm_fdl1"], {"source", "path", "sha256", "patches"}, "warm FDL1")
    warm = _asset_source(warm_use, "warm-fdl1", source_records)
    if warm["output"][0]["path"] == source["output"][0]["path"]:
        fail("FDL1 asset output paths must be distinct")
    return [source, warm]


def _asset_source(
    use: dict[str, Any], role: str, source_records: Mapping[str, Any]
) -> dict[str, Any]:
    source_id = nonempty_string(use["source"], "asset source")
    metadata = source_build_metadata(source_id, source_records.get(source_id))
    if metadata["algorithm"] != "sha256":
        fail(f"asset {role} requires a SHA-256 source pin")
    digest = metadata["checksum"]
    source = {
        "id": role,
        "kind": "file",
        "source_id": metadata["source_id"],
        "url": metadata["url"],
        "sha256": digest,
        "cache_name": metadata["destination"].removeprefix("downloads/"),
        "license": nonempty_string(metadata.get("license"), f"asset {role} license"),
    }
    if role == "warm-fdl1":
        commit = nonempty_string(metadata.get("commit"), "warm FDL1 source commit")
        digest = sha256_value(use["sha256"], "warm FDL1 output")
        source.update(
            kind="make-archive",
            archive_prefix=f"spreadtrum_flash-{commit}/t117_fdl/",
            patches=path_array(use["patches"], "warm FDL1 patches"),
        )
    source["output"] = [
        {"role": role, "path": relative_value(use["path"], f"asset {role} path"), "sha256": digest}
    ]
    return source


def asset_bundle_paths(sources: Sequence[dict[str, Any]]) -> dict[str, str]:
    """Derive bundle paths solely from the resolved loader outputs."""
    return {
        str(output["role"]): f"assets/{output['path']}"
        for source in sources
        for output in source["output"]
    }
