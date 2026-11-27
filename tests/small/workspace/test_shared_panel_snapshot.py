# SPDX-License-Identifier: GPL-2.0-only
"""Selected build receipts account for linked shared panel profiles."""

from __future__ import annotations

from typing import TYPE_CHECKING
from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.workspace import build_inputs, staging
from fplinux_cli.workspace.capture import WorkspaceSnapshot, read_source_file, snapshot_recipe

from tests import ROOT
from tests.small.workspace.workspace_fixtures import workspace_root

if TYPE_CHECKING:
    from pathlib import Path

    from fplinux_cli.workspace.capture import WorkspaceFile


def test_peer_linux_panel_changes_invalidate_selected_snapshot(tmp_path: Path) -> None:
    """Only the peer's linked Linux profile affects the selected build receipt."""
    captured = build_inputs.target_workspace_snapshot("nokia-ta1618", include_device_data=False)
    with workspace_root(tmp_path):
        checkout = staging.stage_workspace_snapshot(captured)
    with workspace_root(checkout), mock.patch.object(common, "ROOT", checkout):
        panel = checkout / "platforms/ums9117/panels/st7789h2-spi-240x320.toml"
        original = panel.read_text(encoding="utf-8")

        def snapshot() -> WorkspaceSnapshot:
            return build_inputs.target_workspace_snapshot(
                "nokia-ta1618",
                include_device_data=False,
                release_context=captured.release_context,
            )

        baseline = snapshot().recipe
        panel.write_text(original.replace("reset_ms = 10", "reset_ms = 11"), encoding="utf-8")
        assert snapshot().recipe == baseline

        linux_changed = original.replace("reset_phase_ms = 16", "reset_phase_ms = 17", 1)
        panel.write_text(linux_changed, encoding="utf-8")
        assert snapshot().recipe != baseline

        match_changed = original.replace(
            'compatible = "fplinux,ums9117-st7789h2-spi-fb"',
            'compatible = "fplinux,ums9117-other-spi-fb"',
        )
        panel.write_text(match_changed, encoding="utf-8")
        assert snapshot().recipe != baseline

        panel.write_text(original, encoding="utf-8")
        captured_panel = False

        def change_checkout_after_read(relative: str, source: Path) -> WorkspaceFile:
            nonlocal captured_panel
            result = read_source_file(relative, source)
            if source == panel:
                panel.write_text(linux_changed, encoding="utf-8")
                captured_panel = True
            return result

        with mock.patch.object(
            build_inputs, "read_source_file", side_effect=change_checkout_after_read
        ):
            before_mutation = snapshot()
        assert captured_panel
        assert before_mutation.recipe == baseline
        assert snapshot().recipe != baseline
        second_root = tmp_path / "second"
        second_root.mkdir()
        with workspace_root(second_root):
            staged = staging.stage_workspace_snapshot(before_mutation)
        assert (staged / panel.relative_to(checkout)).read_text(encoding="utf-8") == original


def test_other_platform_does_not_stage_ums9117_panel_profiles(tmp_path: Path) -> None:
    """Qin's MIPI build needs no UMS9117 display source or panel profiles."""
    captured = build_inputs.target_workspace_snapshot(
        "xiaomi-qin-1s-plus", include_device_data=False
    )
    with workspace_root(tmp_path):
        checkout = staging.stage_workspace_snapshot(captured)
    with workspace_root(checkout), mock.patch.object(common, "ROOT", checkout):
        assert not (checkout / "platforms/ums9117").exists()
        staged = build_inputs.target_workspace_snapshot(
            "xiaomi-qin-1s-plus",
            include_device_data=False,
            release_context=captured.release_context,
        ).recipe
        assert staged == captured.recipe


def test_shared_projection_uses_captured_renderer_after_checkout_changes(tmp_path: Path) -> None:
    """Peer projection executes captured renderer bytes, not a later checkout edit."""
    captured = build_inputs.target_workspace_snapshot("nokia-ta1618", include_device_data=False)
    with workspace_root(tmp_path):
        checkout = staging.stage_workspace_snapshot(captured)
    with workspace_root(checkout), mock.patch.object(common, "ROOT", checkout):
        renderer = checkout / "platforms/ums9117/build/display.py"
        original = renderer.read_bytes()
        mutated = False

        def mutate_after_peer_read(relative: str, source: Path) -> WorkspaceFile:
            nonlocal mutated
            result = read_source_file(relative, source)
            if (
                not mutated
                and relative.startswith("targets/")
                and relative.endswith("/target.toml")
            ):
                renderer.write_bytes(original + b"\nraise RuntimeError('live renderer used')\n")
                mutated = True
            return result

        with mock.patch.object(
            build_inputs, "read_source_file", side_effect=mutate_after_peer_read
        ):
            snapshot = build_inputs.target_workspace_snapshot(
                "nokia-ta1618", include_device_data=False, release_context=captured.release_context
            )
        assert mutated
        assert snapshot.recipe == captured.recipe
        assert (
            next(
                source.contents
                for source in snapshot.materialized_files
                if source.path == "platforms/ums9117/build/display.py"
            )
            == original
        )


@pytest.mark.parametrize(
    ("target", "expected_change"),
    [("nokia-ta1618", True), ("xiaomi-qin-1s-plus", False)],
    ids=["selected-renderer", "foreign-renderer"],
)
def test_platform_renderer_changes_only_its_selected_build_recipe(
    tmp_path: Path, target: str, *, expected_change: bool
) -> None:
    """Track the selected renderer without making a peer's implementation causal."""
    captured = build_inputs.target_workspace_snapshot(target, include_device_data=False)
    peer = build_inputs.target_workspace_snapshot(
        "nokia-ta1618", include_device_data=False, release_context=captured.release_context
    )
    combined = {
        source.path: source
        for snapshot in (captured, peer)
        for source in snapshot.materialized_files
    }
    files = tuple(source for _path, source in sorted(combined.items()))
    with workspace_root(tmp_path):
        checkout = staging.stage_workspace_snapshot(
            WorkspaceSnapshot(files, snapshot_recipe(files))
        )
    with workspace_root(checkout), mock.patch.object(common, "ROOT", checkout):
        renderer = checkout / "platforms/ums9117/build/display.py"

        def snapshot() -> WorkspaceSnapshot:
            return build_inputs.target_workspace_snapshot(
                target, include_device_data=False, release_context=captured.release_context
            )

        baseline = snapshot().recipe
        renderer.write_bytes(renderer.read_bytes() + b"\n# Updated renderer implementation.\n")
        assert (snapshot().recipe != baseline) is expected_change


def test_release_only_platform_module_does_not_invalidate_a_target_build(tmp_path: Path) -> None:
    """Release-only source-notice generation is not a Qin build dependency."""
    target = "xiaomi-qin-1s-plus"
    captured = build_inputs.target_workspace_snapshot(target, include_device_data=False)
    relative = "platforms/sc9820e/build/source_notices.py"
    assert relative not in {source.path for source in captured.materialized_files}
    notice = read_source_file(relative, ROOT / relative)
    files = tuple(sorted((*captured.materialized_files, notice), key=lambda source: source.path))
    with workspace_root(tmp_path):
        checkout = staging.stage_workspace_snapshot(
            WorkspaceSnapshot(files, snapshot_recipe(files))
        )
    with workspace_root(checkout), mock.patch.object(common, "ROOT", checkout):
        path = checkout / relative
        baseline = build_inputs.target_workspace_snapshot(
            target, include_device_data=False, release_context=captured.release_context
        )
        path.write_bytes(path.read_bytes() + b"\n# Updated release notices.\n")
        changed = build_inputs.target_workspace_snapshot(
            target, include_device_data=False, release_context=captured.release_context
        )
        assert changed.recipe == baseline.recipe == captured.recipe
