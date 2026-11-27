# SPDX-License-Identifier: GPL-2.0-only
"""Resolve and revalidate only explicitly managed cache deletion paths."""

from __future__ import annotations

import re
import stat
from pathlib import Path

from .model import PruneSafetyError

WORKSPACE_NAMESPACES = frozenset({"quality-workspaces", "workspaces"})
SOURCE_SHA256 = re.compile(r"^[0-9a-f]{64}$")
_MANAGED_ROOTS = tuple(
    Path(root)
    for root in (
        *sorted(WORKSPACE_NAMESPACES),
        "apks",
        "host-tools",
        "rootfs",
        "out",
        "analysis/sparse",
        "check-results/profiles",
        "linux/sources",
        "linux/originals",
        "linux/staging",
        "logs/check",
        "logs/check/profiles",
        "logs/format",
        "logs/setup",
        "logs/build",
    )
)


def managed_candidate_directory(cache: Path, relative_path: Path, owner_root: Path | None) -> Path:
    """Resolve one candidate through real cache directories immediately before removal."""
    if (
        relative_path.is_absolute()
        or ".." in relative_path.parts
        or relative_path in _MANAGED_ROOTS
        or owner_root is None
        or relative_path.parent != owner_root
        or not any(relative_path.is_relative_to(root) for root in _MANAGED_ROOTS)
    ):
        raise PruneSafetyError(f"invalid managed candidate: {relative_path}")
    _require_real_directory(cache, "cache root")
    current = cache
    for component in relative_path.parts:
        current /= component
        _require_real_directory(current, f"managed candidate component: {relative_path}")
    return current


def _require_real_directory(path: Path, label: str) -> None:
    """Reject a missing, non-directory or symlinked deletion path component."""
    try:
        state = path.lstat()
    except OSError as error:
        raise PruneSafetyError(f"{label} is missing or unreadable: {path}") from error
    if stat.S_ISLNK(state.st_mode) or not stat.S_ISDIR(state.st_mode):
        raise PruneSafetyError(f"{label} is not a real directory: {path}")


def tree_size(root: Path) -> tuple[int, int]:
    logical = 0
    allocated = 0
    for path in (root, *root.rglob("*")):
        try:
            state = path.lstat()
        except OSError:
            continue
        logical += state.st_size
        allocated += state.st_blocks * 512
    return logical, allocated
