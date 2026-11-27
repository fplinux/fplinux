# SPDX-License-Identifier: GPL-2.0-only
"""Capture exact immutable source bytes, modes and causal recipes."""

from __future__ import annotations

import hashlib
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
from typing import TYPE_CHECKING

from fplinux_cli.common import canonical_json_bytes, fail, relative_name, sha256_bytes

if TYPE_CHECKING:
    from fplinux_cli.artifacts.release_identity import ReleaseContext


@dataclass(frozen=True)
class WorkspaceFile:
    """One immutable regular file in a workspace snapshot."""

    path: str
    contents: bytes
    mode: int


@dataclass(frozen=True)
class WorkspaceSnapshot:
    """A causal recipe and the additional sources needed to execute its build."""

    files: tuple[WorkspaceFile, ...]
    recipe: str
    auxiliary_files: tuple[WorkspaceFile, ...] = ()
    recipe_inputs: tuple[tuple[str, bytes], ...] = ()
    release_context: ReleaseContext | None = None

    @property
    def materialization_recipe(self) -> str:
        """Bind the disposable workspace slot to every file it contains."""
        recipe = snapshot_recipe(self.materialized_files, self.recipe_inputs)
        if self.release_context is not None:
            return hashlib.sha256(
                canonical_json_bytes(
                    {"workspace": recipe, "release": self.release_context.fields()}
                )
            ).hexdigest()
        return recipe

    @property
    def materialized_files(self) -> tuple[WorkspaceFile, ...]:
        """Combine causal and auxiliary inputs in one deterministic projection."""
        return tuple(sorted((*self.files, *self.auxiliary_files), key=lambda item: item.path))


def workspace_snapshot(files: list[tuple[str, Path]]) -> WorkspaceSnapshot:
    """Capture one stable immutable snapshot from an already resolved file list."""
    source_files = _normalize_source_files(files)
    snapshot_files = tuple(read_source_file(relative, source) for relative, source in source_files)
    return WorkspaceSnapshot(snapshot_files, snapshot_recipe(snapshot_files))


def _normalize_source_files(files: list[tuple[str, Path]]) -> tuple[tuple[str, Path], ...]:
    """Require one deterministic, non-overlapping set of relative source paths."""
    normalized: list[tuple[str, Path]] = []
    seen: set[str] = set()
    for relative, source in files:
        normalized_relative = workspace_relative_path(relative)
        if normalized_relative in seen:
            fail(f"workspace input path is duplicated: {normalized_relative}")
        seen.add(normalized_relative)
        normalized.append((normalized_relative, Path(source)))
    return tuple(sorted(normalized))


def workspace_relative_path(value: str) -> str:
    """Reject paths that could escape a staged workspace."""
    normalized = relative_name(value, field="workspace input path")
    path = PurePosixPath(normalized)
    if path == PurePosixPath("."):
        fail("workspace input path must name a regular file")
    return normalized


def read_source_file(relative: str, source: Path) -> WorkspaceFile:
    """Read one regular source file into a workspace snapshot."""
    if source.is_symlink() or not source.is_file():
        fail(f"workspace input must be a regular file: {source}")
    try:
        contents = source.read_bytes()
        mode = source.stat().st_mode & 0o777
    except OSError as error:
        fail(f"workspace input cannot be read: {source}: {error}")
    return WorkspaceFile(relative, contents, mode)


def snapshot_recipe(
    files: tuple[WorkspaceFile, ...],
    inputs: tuple[tuple[str, bytes], ...] = (),
) -> str:
    """Hash captured files and named decisions that are not materialized as files."""
    value = hashlib.sha256()
    if inputs:
        decisions = sorted((name, sha256_bytes(contents)) for name, contents in inputs)
        value.update(b"\0workspace-inputs\0")
        value.update(canonical_json_bytes(decisions))
        value.update(b"\0")
    for source in files:
        value.update(source.path.encode())
        value.update(b"\0")
        value.update(source.contents)
        value.update(source.mode.to_bytes(2, "big"))
        value.update(b"\0")
    return value.hexdigest()
