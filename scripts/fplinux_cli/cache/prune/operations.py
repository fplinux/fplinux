# SPDX-License-Identifier: GPL-2.0-only
"""Plan and remove freshly selected, verified managed-cache directories."""

from __future__ import annotations

import os
import shutil
import subprocess
from pathlib import Path
from typing import TYPE_CHECKING

from fplinux_cli.common import ROOT
from fplinux_cli.data_paths import data_root
from fplinux_cli.manifests.values import TARGET_NAME

from .alpine import apk_entries, rootfs_entries
from .builds import host_tool_entries, linux_cache_entries, workspace_entries
from .logs import log_entries, log_retention_entries
from .model import InventoryEntry, PruneApplyResult, PrunePlan, PruneSafetyError
from .paths import managed_candidate_directory
from .profiles import profile_cache_entries, profile_check_receipt_entries

if TYPE_CHECKING:
    from collections.abc import Sequence


def prune(
    *,
    cache: Path | None = None,
    apply: bool = False,
) -> None:
    """Print a dry run or remove its freshly recomputed candidates."""
    cache_path = data_root(ROOT) if cache is None else cache
    result = apply_prune(cache_path) if apply else plan_prune(cache_path)
    print(result.as_text(), end="")


def apply_prune(cache: Path) -> PruneApplyResult:
    """Delete only candidates from a fresh plan while the CLI holds its global lock."""
    plan = plan_prune(cache)
    return _remove_candidates(cache, plan.candidates)


def _has_foreign_owner(root: Path) -> bool:
    """Report any inode in the tree owned by a UID other than the caller's."""
    uid = os.geteuid()
    if root.lstat().st_uid != uid:
        return True
    for directory, directories, files in os.walk(root, followlinks=False):
        for name in [*directories, *files]:
            if (Path(directory) / name).lstat().st_uid != uid:
                return True
    return False


def _remove_with_namespace(destination: Path) -> None:
    """Remove a directory owned by the mapped build user through a subordinate namespace."""
    subprocess.run(
        [
            "unshare",
            "--map-auto",
            "--map-root-user",
            "--",
            "rm",
            "--recursive",
            "--force",
            "--",
            str(destination),
        ],
        check=True,
    )


def _remove_candidates(cache: Path, entries: Sequence[InventoryEntry]) -> PruneApplyResult:
    """Remove selected managed directories and retain their planned size totals."""
    removed: list[str] = []
    logical = 0
    allocated = 0
    for entry in entries:
        if entry.action != "candidate":
            continue
        destination = managed_candidate_directory(cache, entry.relative_path, entry.owner_root)
        try:
            foreign_owner = _has_foreign_owner(destination)
        except FileNotFoundError:
            foreign_owner = False
        if foreign_owner and shutil.which("unshare"):
            # Container build users own private directories in abandoned work
            # trees. A privileged host can delete them without a namespace,
            # but doing so silently would hide a broken namespace from the
            # caller and leave the mapped owner unconstrained.
            _remove_with_namespace(destination)
        else:
            try:
                shutil.rmtree(destination)
            except PermissionError:
                _remove_with_namespace(destination)
        removed.append(entry.path)
        logical += entry.logical_bytes or 0
        allocated += entry.allocated_bytes or 0
    return PruneApplyResult(tuple(removed), logical, allocated)


def discard_obsolete_rootfs(cache: Path) -> tuple[str, ...]:
    """Discard rootfs generations unused by any current target, profile or build type."""
    return _remove_candidates(cache, rootfs_entries(cache)).removed


def discard_obsolete_apks(cache: Path) -> tuple[str, ...]:
    """Discard APK slots unused by any current target, profile or build type."""
    return _remove_candidates(cache, apk_entries(cache)).removed


def discard_superseded_profile_logs(
    cache: Path,
    command: str,
    *,
    profile: str,
    target: str | None = None,
) -> tuple[str, ...]:
    """Keep one current profile log group bounded without touching default command logs."""
    if TARGET_NAME.fullmatch(profile) is None:
        raise PruneSafetyError(f"invalid managed profile log name: {profile!r}")
    if command == "check" and target is None:
        root = cache / "logs" / "check" / "profiles" / profile
        label = f"check profiles/{profile}"
    elif command == "build" and isinstance(target, str) and TARGET_NAME.fullmatch(target):
        root = cache / "logs" / "build" / target / "profiles" / profile
        label = f"build {target}/profiles/{profile}"
    else:
        message = "invalid managed profile log group"
        raise PruneSafetyError(message)
    return _remove_candidates(cache, log_entries(cache, root, label=label)).removed


def plan_prune(cache: Path) -> PrunePlan:
    """List bounded disposable state across the explicit managed namespaces."""
    entries: list[InventoryEntry] = []
    entries.extend(apk_entries(cache))
    entries.extend(host_tool_entries(cache))
    entries.extend(rootfs_entries(cache))
    entries.extend(profile_cache_entries(cache))
    entries.extend(profile_check_receipt_entries(cache))
    entries.extend(linux_cache_entries(cache))
    entries.extend(log_retention_entries(cache))
    entries.extend(workspace_entries(cache))
    return PrunePlan(tuple(sorted(entries, key=lambda entry: entry.path)))
