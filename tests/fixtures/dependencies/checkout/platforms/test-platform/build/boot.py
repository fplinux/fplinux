# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic platform-owned boot declaration for dependency selection tests."""

from __future__ import annotations

from typing import Any

from fplinux_cli.manifests.assets import resolve_asset_sources


def source_declarations(
    sources: dict[str, Any],
    target: dict[str, Any],
    platform: dict[str, Any],
    asset_lock: dict[str, Any] | None,
    profile: str | None,
) -> tuple[set[str], list[dict[str, Any]]]:
    """Select either the synthetic built loader or its fixture asset."""
    if "loader" in target:
        build = target["loader"]["build"]
        selected = [
            {"role": role, "source_lock": build[f"{role}_source"]}
            for role in ("fdl1", "fdl2", "sml")
        ]
        return {record["source_lock"] for record in selected}, selected
    assets = resolve_asset_sources(
        asset_lock, source_records=sources, include_warm_fdl1=profile is None
    )
    source_ids = {
        platform["bootstrap"]["vendor_source_lock"],
        *(item["source_id"] for item in assets),
    }
    return source_ids, assets
