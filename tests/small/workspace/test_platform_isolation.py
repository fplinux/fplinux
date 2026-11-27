# SPDX-License-Identifier: GPL-2.0-only
"""Selected build sources remain usable without an unrelated platform."""

from __future__ import annotations

import tomllib
from typing import TYPE_CHECKING
from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.manifests.paths import discover_platforms, discover_targets
from fplinux_cli.manifests.targets import load_target
from fplinux_cli.workspace import build_inputs, staging
from fplinux_cli.workspace.capture import WorkspaceSnapshot, snapshot_recipe

from tests.small.workspace.workspace_fixtures import workspace_root

if TYPE_CHECKING:
    from pathlib import Path

    from fplinux_cli.workspace.capture import WorkspaceFile


@pytest.mark.parametrize(
    ("target", "platform", "foreign", "foreign_target"),
    [
        ("nokia-ta1618", "ums9117", "sc9820e", "xiaomi-qin-1s-plus"),
        ("xiaomi-qin-1s-plus", "sc9820e", "ums9117", "nokia-ta1618"),
    ],
    ids=["without-sc9820e", "without-ums9117"],
)
def test_platform_removal_preserves_other_build_inputs(
    tmp_path: Path, target: str, platform: str, foreign: str, foreign_target: str
) -> None:
    """Both profiles retain discovery and the same causal snapshot without foreign boards."""
    profiles = (None, "microsd-uboot")
    ram = build_inputs.target_workspace_snapshot(target, include_device_data=False)
    release = ram.release_context
    assert release is not None
    card = build_inputs.target_workspace_snapshot(
        target, "microsd-uboot", include_device_data=False, release_context=release
    )
    foreign_snapshots = tuple(
        build_inputs.target_workspace_snapshot(
            foreign_target, profile, include_device_data=False, release_context=release
        )
        for profile in profiles
    )
    files: dict[str, WorkspaceFile] = {
        source.path: source
        for snapshot in (ram, card, *foreign_snapshots)
        for source in snapshot.materialized_files
    }
    foreign_targets = {
        parts[1]
        for path, source in files.items()
        if len(parts := path.split("/")) == 3
        and parts[0] == "targets"
        and parts[2] == "target.toml"
        and tomllib.loads(source.contents.decode("utf-8")).get("platform") == foreign
    }
    assert foreign_targets
    isolated_files = tuple(
        source
        for path, source in sorted(files.items())
        if not path.startswith(f"platforms/{foreign}/")
        and not any(path.startswith(f"targets/{name}/") for name in foreign_targets)
    )
    complete_files = tuple(source for _path, source in sorted(files.items()))
    views = (
        WorkspaceSnapshot(complete_files, snapshot_recipe(complete_files)),
        WorkspaceSnapshot(isolated_files, snapshot_recipe(isolated_files)),
    )
    results = []
    for index, view in enumerate(views):
        parent = tmp_path / str(index)
        parent.mkdir()
        with workspace_root(parent):
            checkout = staging.stage_workspace_snapshot(view)
        with workspace_root(checkout), mock.patch.object(common, "ROOT", checkout):
            assert platform in discover_platforms()
            assert target in discover_targets()
            if index == 1:
                assert foreign not in discover_platforms()
                assert foreign_targets.isdisjoint(discover_targets())
            configurations = tuple(load_target(target, profile) for profile in profiles)
            snapshots = tuple(
                build_inputs.target_workspace_snapshot(
                    target, profile, include_device_data=False, release_context=release
                )
                for profile in profiles
            )
            results.append((configurations, tuple(snapshot.recipe for snapshot in snapshots)))

    assert results[0] == results[1]
