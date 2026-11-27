# SPDX-License-Identifier: GPL-2.0-only
"""Bounded prune application and preservation of unrelated cache paths."""

from __future__ import annotations

import io
import shutil
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

import fplinux_cli.cache.prune.operations as prune_operations
import pytest
from fplinux_cli.cache.prune.model import InventoryEntry, PrunePlan, PruneSafetyError
from fplinux_cli.cache.prune.operations import apply_prune, plan_prune, prune

from tests.small.cache.prune_fixtures import _workspace


class PruneApplySafetyTests:
    """Exercise prune planning and application on isolated cache trees."""

    @staticmethod
    def test_apply_refuses_a_toctou_intermediate_symlink(tmp_path: Path) -> None:
        """A candidate planned before replacement cannot delete through a later cache link."""
        cache = tmp_path / ".cache"
        candidate = cache / "workspaces/stale"
        candidate.mkdir(parents=True)
        (candidate / "payload").write_text("stale\n")
        plan = plan_prune(cache)
        assert tuple(entry.path for entry in plan.candidates) == ("workspaces/stale",)
        external = tmp_path / "external"
        sentinel = external / "stale/sentinel"
        sentinel.parent.mkdir(parents=True)
        sentinel.write_bytes(b"keep\n")
        shutil.rmtree(cache / "workspaces")
        (cache / "workspaces").symlink_to(external, target_is_directory=True)

        with (
            mock.patch.object(prune_operations, "plan_prune", return_value=plan),
            pytest.raises(PruneSafetyError, match="not a real directory"),
        ):
            apply_prune(cache)
        assert sentinel.read_bytes() == b"keep\n"

    @staticmethod
    @pytest.mark.parametrize(
        "relative_path",
        [
            Path("../outside"),
            Path("/outside"),
            Path("downloads/input"),
            Path("unknown/data"),
            Path("workspaces"),
            Path("linux/sources"),
            Path("analysis/sparse"),
            Path("logs/check"),
            Path("logs/check/profiles"),
        ],
    )
    def test_apply_rejects_outside_unknown_and_namespace_roots(
        tmp_path: Path, relative_path: Path
    ) -> None:
        """Even a supplied candidate cannot grant ownership of a persistent root."""
        cache = tmp_path / "data"
        cache.mkdir()
        sentinel = cache / "keep"
        sentinel.write_bytes(b"keep\n")
        plan = PrunePlan(
            (InventoryEntry(relative_path, "candidate", "test", 0, 0, relative_path.parent),)
        )

        with (
            mock.patch.object(prune_operations, "plan_prune", return_value=plan),
            pytest.raises(PruneSafetyError, match="invalid managed candidate"),
        ):
            apply_prune(cache)
        assert sentinel.read_bytes() == b"keep\n"

    @staticmethod
    def test_apply_rejects_candidate_outside_its_discovered_owner(tmp_path: Path) -> None:
        """A candidate cannot borrow deletion authority from an unrelated owner."""
        cache = tmp_path / "data"
        candidate = cache / "workspaces/other"
        candidate.mkdir(parents=True)
        sentinel = candidate / "keep"
        sentinel.write_bytes(b"keep\n")
        plan = PrunePlan(
            (
                InventoryEntry(
                    Path("workspaces/other"),
                    "candidate",
                    "test",
                    0,
                    0,
                    Path("workspaces/owner"),
                ),
            )
        )
        with (
            mock.patch.object(prune_operations, "plan_prune", return_value=plan),
            pytest.raises(PruneSafetyError, match="invalid managed candidate"),
        ):
            apply_prune(cache)
        assert sentinel.read_bytes() == b"keep\n"

    @staticmethod
    def test_unrelated_cache_paths_are_not_inventoried(tmp_path: Path) -> None:
        """The workspace pruner ignores every unrelated cache namespace."""
        cache = tmp_path / ".cache"
        (cache / "unrelated/data").mkdir(parents=True)
        assert (plan_prune(cache).entries) == (())

    @staticmethod
    def test_external_data_prune_preserves_persistent_and_unknown_namespaces(
        tmp_path: Path,
    ) -> None:
        """Workspace removal does not grant deletion rights to adjacent data owners."""
        cache = tmp_path / "external data"
        workspace = _workspace(cache / "workspaces", "a")
        preserved = []
        for namespace in ("downloads", "environment", "runtime", "keys", ".private", "unknown"):
            sentinel = cache / namespace / "keep"
            sentinel.parent.mkdir(parents=True)
            sentinel.write_bytes(b"persistent data\n")
            preserved.append(sentinel)
        result = apply_prune(cache)
        assert result.removed == (f"workspaces/{'a' * 64}",)
        assert not workspace.exists()
        assert all(path.read_bytes() == b"persistent data\n" for path in preserved)

    @staticmethod
    def test_apply_removes_disposable_workspaces(tmp_path: Path) -> None:
        """Apply removes exactly the freshly recalculated workspace candidates."""
        cache = tmp_path / ".cache"
        root = cache / "workspaces"
        generations = [_workspace(root, value) for value in "012345"]
        expected = tuple(f"workspaces/{generation.name}" for generation in generations)
        result = apply_prune(cache)

        assert (result.removed) == (expected)
        assert all(not generation.exists() for generation in generations)

    @staticmethod
    def test_prune_function_prints_exact_empty_text_dry_run(tmp_path: Path) -> None:
        """The text mode writes the exact empty dry-run report."""
        cache = tmp_path / ".cache"
        output = io.StringIO()
        with redirect_stdout(output):
            prune(cache=cache)

        assert (output.getvalue()) == (
            "prune: dry-run; no cache changes will be made\n"
            "summary: 0 candidates; logical=0 B; allocated=0 B\n"
        )
        assert not (cache.exists())
