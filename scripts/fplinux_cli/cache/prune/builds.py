# SPDX-License-Identifier: GPL-2.0-only
"""Retain shared Linux sources and currently declared host tools."""

from __future__ import annotations

from typing import TYPE_CHECKING

from fplinux_cli.common import ROOT, load_toml, read_json_object
from fplinux_cli.manifests.paths import discover_platforms
from fplinux_cli.manifests.source_catalog import resolve_source_record
from fplinux_cli.manifests.values import TARGET_NAME, nonempty_string, sha256_value

from .model import InventoryEntry
from .paths import SOURCE_SHA256, WORKSPACE_NAMESPACES, tree_size

if TYPE_CHECKING:
    from pathlib import Path


def _current_host_tools() -> frozenset[str] | None:
    """Retain tools declared by any platform without reading target-owned inputs."""
    try:
        names: set[str] = set()
        for platform in discover_platforms():
            config = load_toml(ROOT / "platforms" / platform / "platform.toml")
            for tool in config["host"]["tools"]:
                names.add(nonempty_string(tool["name"], "host tool name"))
    except KeyError, OSError, TypeError, ValueError, SystemExit:
        return None
    return frozenset(names)


def host_tool_entries(cache: Path) -> list[InventoryEntry]:
    """Protect active tool slots and unknown data; retire only recognized tool receipts."""
    root = cache / "host-tools"
    if not root.is_dir() or root.is_symlink():
        return []
    current = _current_host_tools()
    entries: list[InventoryEntry] = []
    for path in sorted(root.iterdir()):
        disposable = False
        if not path.is_dir() or path.is_symlink():
            reason = "not a managed host tool cache directory"
        elif current is None:
            reason = "current host tool declarations are unavailable"
        elif path.name in current:
            reason = "current host tool cache"
        else:
            receipt = path / "receipt.json"
            record = None if receipt.is_symlink() else read_json_object(receipt)
            owned = (
                record is not None
                and set(record) == {"recipe", "sha256"}
                and all(
                    isinstance(value, str) and SOURCE_SHA256.fullmatch(value)
                    for value in record.values()
                )
            )
            disposable = bool(owned)
            reason = "retired host tool cache" if owned else "unrecognized host tool cache"
        logical, allocated = tree_size(path) if disposable else (None, None)
        entries.append(
            InventoryEntry(
                path.relative_to(cache),
                "candidate" if disposable else "protected",
                reason,
                logical,
                allocated,
                owner_root=root.relative_to(cache) if disposable else None,
            )
        )
    return entries


def _current_linux_sources() -> frozenset[tuple[str, str]] | None:
    """Read pinned Linux archives without requiring unrelated firmware or build inputs."""
    try:
        sources = load_toml(ROOT / "sources.lock.toml")
        current: set[tuple[str, str]] = set()
        for platform in discover_platforms():
            config = load_toml(ROOT / "platforms" / platform / "platform.toml")
            source_lock = nonempty_string(
                config["linux"]["source_lock"], f"platform {platform} Linux source lock"
            )
            source = resolve_source_record(source_lock, sources[source_lock])
            current.add((platform, sha256_value(source.checksum, source_lock)))
    except KeyError, OSError, TypeError, ValueError, SystemExit:
        return None
    return frozenset(current)


def _linux_source_marker_matches(path: Path) -> bool:
    """Recognize a managed archive slot before considering it disposable."""
    marker = path / ".fplinux-base"
    if marker.is_symlink() or not marker.is_file():
        return False
    try:
        return marker.read_text().strip() == path.name
    except OSError, UnicodeDecodeError:
        return False


def linux_cache_entries(cache: Path) -> list[InventoryEntry]:
    """Retain current platform Linux sources and retire managed old or staging slots."""
    linux = cache / "linux"
    if not linux.is_dir() or linux.is_symlink():
        return []
    current = _current_linux_sources()
    entries: list[InventoryEntry] = []
    for namespace in ("sources", "originals", "staging"):
        root = linux / namespace
        if not root.is_dir() or root.is_symlink():
            continue
        for platform in sorted(root.iterdir(), key=lambda item: item.name):
            if (
                platform.is_symlink()
                or not platform.is_dir()
                or TARGET_NAME.fullmatch(platform.name) is None
                or SOURCE_SHA256.fullmatch(platform.name) is not None
            ):
                entries.append(
                    InventoryEntry(
                        platform.relative_to(cache),
                        "protected",
                        "not a managed Linux platform directory",
                        None,
                        None,
                    )
                )
                continue
            entries.extend(
                _linux_slot_entry(cache, namespace, platform.name, path, current)
                for path in sorted(platform.iterdir(), key=lambda item: item.name)
            )
    return entries


def _linux_slot_entry(
    cache: Path,
    namespace: str,
    platform: str,
    path: Path,
    current: frozenset[tuple[str, str]] | None,
) -> InventoryEntry:
    disposable = False
    if (
        path.is_symlink()
        or not path.is_dir()
        or SOURCE_SHA256.fullmatch(path.name) is None
        or (namespace != "staging" and not _linux_source_marker_matches(path))
    ):
        reason = "not a managed Linux source cache directory"
    elif namespace == "staging":
        reason = "disposable prepared Linux staging slot"
        disposable = True
    elif current is None:
        reason = "current Linux source declarations are unavailable"
    elif (platform, path.name) in current:
        reason = "current platform Linux source archive"
    else:
        reason = "retired platform Linux source archive"
        disposable = True
    logical, allocated = tree_size(path) if disposable else (None, None)
    return InventoryEntry(
        path.relative_to(cache),
        "candidate" if disposable else "protected",
        reason,
        logical,
        allocated,
        owner_root=path.parent.relative_to(cache) if disposable else None,
    )


def workspace_entries(cache: Path) -> list[InventoryEntry]:
    """Classify every real staged workspace as disposable command state."""
    entries: list[InventoryEntry] = []
    for namespace in sorted(WORKSPACE_NAMESPACES):
        root = cache / namespace
        if not root.is_dir() or root.is_symlink():
            continue
        for path in sorted(root.iterdir(), key=lambda item: item.name):
            if not path.is_dir() or path.is_symlink():
                entries.append(
                    InventoryEntry(
                        path.relative_to(cache),
                        "protected",
                        "not a disposable workspace directory",
                        None,
                        None,
                    )
                )
                continue
            logical, allocated = tree_size(path)
            entries.append(
                InventoryEntry(
                    path.relative_to(cache),
                    "candidate",
                    "disposable staged workspace",
                    logical,
                    allocated,
                    owner_root=root.relative_to(cache),
                )
            )
    return entries
