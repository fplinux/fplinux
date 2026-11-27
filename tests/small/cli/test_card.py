# SPDX-License-Identifier: GPL-2.0-only
"""Checkout card actions select compatible local build generations."""

from __future__ import annotations

import json
from dataclasses import replace
from typing import TYPE_CHECKING, Any, cast
from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.artifacts.bundles import publish_current_bundle
from fplinux_cli.build import workflow
from fplinux_cli.cache.prune import operations as prune_operations
from fplinux_cli.cli import card
from fplinux_cli.common import canonical_json_bytes
from fplinux_cli.environment import definition
from fplinux_cli.manifests import releases
from fplinux_cli.runtime.operations import CardRequest
from fplinux_cli.workspace import build_inputs

from tests.small.command_fixtures import (
    command_bundle as command_bundle,  # noqa: PLC0414 -- pytest fixture export.
)

if TYPE_CHECKING:
    from fplinux_cli.artifacts.bundles import CurrentBundle
    from fplinux_cli.artifacts.release_identity import ReleaseContext
    from fplinux_cli.runtime.operations import BundlePaths, CardAction
    from fplinux_cli.workspace.capture import WorkspaceSnapshot

    from tests.small.command_fixtures import CommandBundleContext


@pytest.mark.parametrize("action", ["inspect", "install", "update", "rollback"])
def test_card_action_selects_compatible_local_generations(
    command_bundle: CommandBundleContext, action: CardAction
) -> None:
    """Mutating actions bind both builds to one release; inspect reuses the local RAM build."""
    new_release = replace(
        command_bundle.release_context,
        release_id="abcdef012345",
        source_snapshot="abcdef012345" + "0" * 52,
    )
    request = CardRequest(
        target="phone",
        action=action,
        erase_card="1" * 32 if action == "install" else None,
        card_cid="1" * 32 if action in {"update", "rollback"} else None,
        build_id="2" * 12 if action == "rollback" else None,
    )
    built_profiles: list[str | None] = []
    observed: list[tuple[dict[str, object], dict[str, object] | None]] = []

    def snapshot(_target: str, _profile: str | None, **options: object) -> WorkspaceSnapshot:
        return replace(
            command_bundle.snapshot,
            release_context=cast("ReleaseContext | None", options["release_context"])
            or new_release,
        )

    def build_missing(
        _target: str, _jobs: int, **options: object
    ) -> tuple[CurrentBundle, dict[str, Any]]:
        profile = cast("str | None", options["profile"])
        selected = cast("WorkspaceSnapshot", options["snapshot"]).release_context
        assert selected is not None
        built_profiles.append(profile)
        path = command_bundle.create_generation("b" * 64, profile=profile)
        manifest_path = path / "build-manifest.json"
        manifest = json.loads(manifest_path.read_bytes())
        manifest.update(selected.fields())
        manifest_path.write_bytes(canonical_json_bytes(manifest))
        bundle = publish_current_bundle(command_bundle.output, "phone", path, profile)
        return bundle, manifest

    def execute(selected_request: CardRequest, paths: BundlePaths, **_options: object) -> int:
        assert selected_request == request
        ram = json.loads((paths.bundle / "build-manifest.json").read_bytes())
        microsd = (
            json.loads((paths.card_bundle / "build-manifest.json").read_bytes())
            if paths.card_bundle is not None
            else None
        )
        fields = ("release_id", "release_version", "source_commit", "source_snapshot")
        observed.append(
            (
                {field: ram[field] for field in fields},
                None if microsd is None else {field: microsd[field] for field in fields},
            )
        )
        return 0

    with (
        mock.patch.object(common, "ROOT", command_bundle.root),
        mock.patch.object(card, "ROOT", command_bundle.root),
        mock.patch.object(card, "discover_profiles", return_value=["microsd-uboot"]),
        mock.patch.object(card, "current_release_context", return_value=new_release) as capture,
        mock.patch.object(releases, "load_release", return_value=command_bundle.release),
        mock.patch.object(build_inputs, "target_workspace_snapshot", side_effect=snapshot),
        mock.patch.object(definition, "load_environment_lock", return_value=command_bundle.lock),
        mock.patch.object(definition, "environment_recipe_digest", return_value="e" * 64),
        mock.patch.object(workflow, "_build_missing_bundle", side_effect=build_missing),
        mock.patch.object(prune_operations, "discard_obsolete_rootfs"),
        mock.patch.object(prune_operations, "discard_obsolete_apks"),
        mock.patch.object(prune_operations, "discard_superseded_profile_logs"),
        mock.patch.object(card, "execute_operation", side_effect=execute),
    ):
        card.run_target_card(request, jobs=1, build_type="release")

    original = {
        "release_id": "012345abcdef",
        "release_version": "1.0.0",
        "source_commit": "0" * 40,
        "source_snapshot": "012345abcdef" + "0" * 52,
    }
    current = {
        "release_id": "abcdef012345",
        "release_version": "1.0.0",
        "source_commit": "0" * 40,
        "source_snapshot": "abcdef012345" + "0" * 52,
    }
    if action == "inspect":
        capture.assert_not_called()
        assert built_profiles == []
        assert observed == [(original, None)]
    else:
        capture.assert_called_once_with(
            command_bundle.root, selected_data_root=command_bundle.cache
        )
        assert built_profiles == [None, "microsd-uboot"]
        assert observed == [(current, current)]
