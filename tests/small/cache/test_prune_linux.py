# SPDX-License-Identifier: GPL-2.0-only
"""Linux source archive retention and staging cleanup."""

from __future__ import annotations

from typing import TYPE_CHECKING
from unittest import mock

import fplinux_cli.cache.prune.builds as prune_builds
from fplinux_cli import common
from fplinux_cli.cache.prune.operations import apply_prune, plan_prune

if TYPE_CHECKING:
    from pathlib import Path


def _linux_declarations(root: Path) -> None:
    """Declare two independent platform archives and an unused source lock."""
    (root / "sources.lock.toml").write_text(
        "".join(
            f"[{source}]\n"
            'version = "1.0"\n'
            f'name = "{source}.tar.xz"\n'
            f'url = "https://example.invalid/{source}.tar.xz"\n'
            'algorithm = "sha256"\n'
            f'checksum = "{letter * 64}"\n'
            for source, letter in (("linux_a", "a"), ("linux_b", "b"), ("retired", "c"))
        )
    )
    for platform, source in (("first", "linux_a"), ("second", "linux_b")):
        directory = root / "platforms" / platform
        directory.mkdir(parents=True)
        (directory / "platform.toml").write_text(f'[linux]\nsource_lock = "{source}"\n')


def _linux_archive_slots(cache: Path, platform: str, digest: str) -> tuple[Path, Path]:
    """Create the source tree and sparse originals owned by one archive."""
    source = cache / "linux/sources" / platform / digest
    originals = cache / "linux/originals" / platform / digest
    for path in (source, originals):
        path.mkdir(parents=True)
        (path / ".fplinux-base").write_text(digest + "\n")
    (source / "Makefile").write_text("upstream tree\n")
    (originals / "files").mkdir()
    (originals / "files/Makefile").write_text("upstream tree\n")
    (originals / "index.json").write_text('{"Makefile": true}\n')
    return source, originals


class LinuxArchivePruneTests:
    """Exercise prune planning and application on isolated cache trees."""

    @staticmethod
    def test_linux_archive_prune_preserves_every_current_platform_base(tmp_path: Path) -> None:
        """Only an archive no longer selected by any platform becomes disposable."""
        root = tmp_path
        cache = root / ".cache"
        _linux_declarations(root)
        current = (
            *_linux_archive_slots(cache, "first", "a" * 64),
            *_linux_archive_slots(cache, "second", "b" * 64),
        )
        retired = _linux_archive_slots(cache, "first", "c" * 64)
        with (
            mock.patch.object(prune_builds, "ROOT", root),
            mock.patch.object(common, "ROOT", root),
        ):
            plan = plan_prune(cache)
            result = apply_prune(cache)

        decisions = {entry.path: entry.action for entry in plan.entries}
        for path in current:
            assert (decisions[path.relative_to(cache).as_posix()]) == ("protected")
            assert path.is_dir()
        assert result.removed == (
            f"linux/originals/first/{'c' * 64}",
            f"linux/sources/first/{'c' * 64}",
        )
        assert all(not path.exists() for path in retired)

    @staticmethod
    def test_unavailable_linux_source_declarations_protect_existing_bases(tmp_path: Path) -> None:
        """An unresolved source lock cannot make a managed Linux archive disposable."""
        root = tmp_path
        cache = root / ".cache"
        _linux_declarations(root)
        (root / "platforms/second/platform.toml").write_text('[linux]\nsource_lock = "missing"\n')
        paths = _linux_archive_slots(cache, "first", "c" * 64)
        with (
            mock.patch.object(prune_builds, "ROOT", root),
            mock.patch.object(common, "ROOT", root),
        ):
            plan = plan_prune(cache)
            result = apply_prune(cache)

        assert (result.removed) == (())
        assert all(entry.action == "protected" for entry in plan.entries)
        assert all(path.is_dir() for path in paths)

    @staticmethod
    def test_linux_prune_preserves_unowned_directories(tmp_path: Path) -> None:
        """A SHA-shaped name alone does not claim source trees or originals."""
        root = tmp_path
        cache = root / ".cache"
        _linux_declarations(root)
        paths = (
            cache / "linux/sources" / ("d" * 64),
            cache / "linux/originals" / ("d" * 64),
            cache / "linux/sources/first" / ("d" * 64),
            cache / "linux/originals/first" / ("d" * 64),
            cache / "linux/sources/manual",
            cache / "linux/staging/manual",
        )
        for path in paths:
            path.mkdir(parents=True)
            (path / "notes").write_text("keep\n")
        with (
            mock.patch.object(prune_builds, "ROOT", root),
            mock.patch.object(common, "ROOT", root),
        ):
            result = apply_prune(cache)

        assert (result.removed) == (())
        assert all((path / "notes").read_text() == "keep\n" for path in paths)

    @staticmethod
    def test_prune_preserves_legacy_archive_only_slots(tmp_path: Path) -> None:
        """Former archive-only paths are not platform-owned cleanup candidates."""
        root = tmp_path
        cache = root / ".cache"
        _linux_declarations(root)
        paths = []
        for namespace in ("sources", "originals", "staging"):
            path = cache / "linux" / namespace / ("c" * 64)
            path.mkdir(parents=True)
            (path / ".fplinux-base").write_text("c" * 64 + "\n")
            paths.append(path)
        with (
            mock.patch.object(prune_builds, "ROOT", root),
            mock.patch.object(common, "ROOT", root),
        ):
            result = apply_prune(cache)

        assert result.removed == ()
        assert all(path.is_dir() for path in paths)

    @staticmethod
    def test_fixed_linux_staging_slots_are_disposable(tmp_path: Path) -> None:
        """An extraction slot is disposable even while its archive remains current."""
        root = tmp_path
        cache = root / ".cache"
        _linux_declarations(root)
        current = cache / "linux/staging/first" / ("a" * 64)
        retired = cache / "linux/staging/first" / ("c" * 64)
        for path in (current, retired):
            path.mkdir(parents=True)
            (path / "partial").write_text("partial\n")
        with (
            mock.patch.object(prune_builds, "ROOT", root),
            mock.patch.object(common, "ROOT", root),
        ):
            result = apply_prune(cache)

        assert result.removed == (
            f"linux/staging/first/{'a' * 64}",
            f"linux/staging/first/{'c' * 64}",
        )
        assert not (current.exists())
        assert not (retired.exists())

    @staticmethod
    def test_shared_digest_retains_only_declared_platform_slot(tmp_path: Path) -> None:
        """Retiring one platform does not retire another platform's same-archive slot."""
        root = tmp_path
        cache = root / ".cache"
        _linux_declarations(root)
        (root / "platforms/second/platform.toml").write_text('[linux]\nsource_lock = "linux_a"\n')
        first = _linux_archive_slots(cache, "first", "a" * 64)
        second = _linux_archive_slots(cache, "second", "a" * 64)
        with (
            mock.patch.object(prune_builds, "ROOT", root),
            mock.patch.object(common, "ROOT", root),
        ):
            assert apply_prune(cache).removed == ()
            (root / "platforms/second/platform.toml").unlink()
            result = apply_prune(cache)

        assert result.removed == (
            f"linux/originals/second/{'a' * 64}",
            f"linux/sources/second/{'a' * 64}",
        )
        assert all(path.is_dir() for path in first)
        assert all(not path.exists() for path in second)
