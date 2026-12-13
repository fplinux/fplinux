# SPDX-License-Identifier: GPL-2.0-only
"""Build stages publish only the empty RAM placeholder capsule."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from typing import TYPE_CHECKING
from unittest import mock

import pytest
from fplinux_cli import common
from fplinux_cli.artifacts.release_identity import ReleaseContext
from fplinux_cli.build import __main__ as build_stages
from fplinux_cli.build import inputs as build_source_inputs
from fplinux_cli.build import process as build_process
from fplinux_cli.manifests.platforms import load_platform
from fplinux_cli.manifests.targets import load_target
from fplinux_cli.reporting.run import RunReporter
from fplinux_cli.workspace import build_inputs, staging

if TYPE_CHECKING:
    from pathlib import Path

_TARGET = "xiaomi-qin-1s-plus"


class RootfsBoundaryReachedError(Exception):
    """Stop before any Alpine process or later build stage can execute."""


@pytest.fixture
def build_workspace(tmp_path: Path, profile: str | None) -> Path:
    """Capture the real target and boot provider in an isolated staged workspace."""
    target = load_target(_TARGET, profile)
    assert target["platform"] == "sc9820e"
    release = ReleaseContext("012345abcdef", "1.0.0", None, "012345abcdef" + "0" * 52)
    data_root = tmp_path / "managed"
    with mock.patch.object(build_inputs, "load_target", return_value=target):
        snapshot = build_inputs.target_workspace_snapshot(
            _TARGET,
            profile,
            release_context=release,
            selected_data_root=data_root,
        )
        return staging.stage_workspace_snapshot(snapshot, selected_data_root=data_root)


@pytest.mark.parametrize(
    ("profile", "root_kind"),
    [
        pytest.param(None, "initramfs", id="qin-ram-runtime-data"),
        pytest.param("microsd-uboot", "external", id="qin-system-card-rootfs"),
    ],
)
def test_build_stage_creates_only_the_empty_ram_capsule(
    tmp_path: Path,
    build_workspace: Path,
    monkeypatch: pytest.MonkeyPatch,
    profile: str | None,
    *,
    root_kind: str,
) -> None:
    """RAM publishes an empty placeholder; the system card publishes no capsule."""
    target = load_target(_TARGET, profile)
    assert target["platform"] == "sc9820e"
    assert target["linux"]["root"]["kind"] == root_kind
    selected_platform = load_platform("sc9820e")
    monkeypatch.setenv("FPLINUX_ENVIRONMENT_RECIPE", "a" * 64)
    monkeypatch.setenv("FPLINUX_ENVIRONMENT_CONTENT", "b" * 64)
    # main() sets the combined image identity; keep that mutation within this case.
    monkeypatch.setenv("FPLINUX_ENVIRONMENT_ARTIFACT_RECIPE", "")
    monkeypatch.setattr(common, "ROOT", build_workspace)
    monkeypatch.setattr(build_source_inputs, "CACHE", tmp_path / "cache")
    monkeypatch.setattr(build_source_inputs, "OUTPUT", tmp_path / "out")
    arguments = ["build-stages", "--target", _TARGET, "--jobs", "1"]
    if profile is not None:
        arguments.extend(["--profile", profile])
    monkeypatch.setattr(sys, "argv", arguments)
    with (
        mock.patch.object(build_process, "lower_build_priority"),
        mock.patch.object(RunReporter, "from_environment", return_value=None),
        mock.patch.object(build_stages, "load_target", return_value=target),
        mock.patch.object(build_stages, "load_platform", return_value=selected_platform),
        mock.patch.object(build_stages, "selected_base_packages", return_value=()),
        mock.patch.object(build_stages, "bundle_packages", return_value=()),
        mock.patch.object(build_stages, "resolve_release", return_value={}),
        mock.patch.object(build_stages, "prepare_linux", return_value=(None, None)),
        mock.patch.object(
            build_stages, "build_rootfs", autospec=True, side_effect=RootfsBoundaryReachedError
        ) as rootfs,
        pytest.raises(RootfsBoundaryReachedError),
    ):
        build_stages.main()

    capsules = list((tmp_path / "out").rglob("device-data.cpio"))
    if root_kind == "external":
        assert rootfs.call_args.kwargs["root_kind"] == "external"
        assert rootfs.call_args.kwargs["card_profile"] == "microsd-uboot"
        assert capsules == []
        return

    assert "root_kind" not in rootfs.call_args.kwargs
    assert len(capsules) == 1
    assert capsules[0].stat().st_mode & 0o777 == 0o600
    cpio = shutil.which("cpio")
    if cpio is None:
        pytest.fail("GNU cpio is required to inspect the build-stage capsule")
    extracted = tmp_path / "extracted-capsule"
    extracted.mkdir()
    result = subprocess.run(
        [cpio, "--extract", "--make-directories", "--no-preserve-owner"],
        input=capsules[0].read_bytes(),
        cwd=extracted,
        env={**os.environ, "LC_ALL": "C"},
        capture_output=True,
        check=False,
        timeout=10,
    )
    assert result.returncode == 0, result.stderr.decode()
    files = {
        path.relative_to(extracted).as_posix(): path.read_bytes()
        for path in extracted.rglob("*")
        if path.is_file()
    }
    assert files == {}
    assert list(extracted.iterdir()) == []
