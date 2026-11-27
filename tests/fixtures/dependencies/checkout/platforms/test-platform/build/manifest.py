# SPDX-License-Identifier: GPL-2.0-only
"""Minimal platform policy for dependency inventory test fixtures."""

from __future__ import annotations

from typing import TYPE_CHECKING, Any

if TYPE_CHECKING:
    from pathlib import Path

PLATFORM_OPTIONAL_FIELDS: set[str] = set()
TARGET_LINUX_FIELDS: set[str] = set()


def normalize_platform(_config: dict[str, Any]) -> None:
    """Accept the fixture's platform-specific declarations."""


def normalize_target(
    _config: dict[str, Any], _platform: dict[str, Any], _target_dir: Path
) -> None:
    """Accept the fixture's platform-specific target declarations."""


def resolve_bootstrap(
    _target: str, board: dict[str, Any], _platform: dict[str, Any], _profile: dict[str, Any]
) -> dict[str, Any]:
    """Select the fixture bootstrap."""
    return {"source": "bootstrap", "image": board["image"], "map": board["map"]}


def resolve_runtime(
    _config: dict[str, Any],
    _platform: dict[str, Any],
    *,
    system_card: bool,
    root: Path | None = None,
) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    """Select a fixture runtime with no prebuilt loader assets."""
    del system_card, root
    return [], {}
