# SPDX-License-Identifier: GPL-2.0-only
"""Build entry point projects panel data before selecting the bootstrap recipe."""

from __future__ import annotations

import contextlib
import sys
from types import SimpleNamespace
from typing import TYPE_CHECKING, Any
from unittest import mock

import fplinux_cli.build.__main__ as build
import pytest
from fplinux_cli.build import inputs as inputs_build
from fplinux_cli.build import process as process_build
from fplinux_cli.device_data import inputs as firmware_inputs
from fplinux_cli.manifests.display import load_display
from fplinux_cli.manifests.platforms import load_platform
from fplinux_cli.manifests.targets import load_target

if TYPE_CHECKING:
    from pathlib import Path


@pytest.mark.parametrize("profile", ["default", "microsd-uboot"])
@pytest.mark.parametrize("has_panel", [True, False])
def test_build_projects_selected_panel_without_board_header(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, profile: str, *, has_panel: bool
) -> None:
    target = load_target("nokia-110-4g", profile)
    target["bootstrap"]["lcd_config"] = None
    if not has_panel:
        target["display"] = load_display("demo", {"boot_font": "6x8"})
        target["adapter"] = {}
    platform = load_platform("ums9117")
    pins: dict[str, Any] = {"control_base": 0xB0, "control": [[0, 0, 0x182001]]}
    project = mock.Mock(return_value=(pins, {"backlight": "demo", "levels": []}))
    recipe = mock.Mock(side_effect=RuntimeError("captured bootstrap recipe"))
    monkeypatch.setattr(
        sys, "argv", ["build", "--target", "demo", "--profile", profile, "--jobs", "1"]
    )
    monkeypatch.setattr(process_build, "lower_build_priority", lambda: None)
    monkeypatch.setattr(process_build, "report_stage", lambda *_args: contextlib.nullcontext())
    monkeypatch.setattr(inputs_build, "environment_identity", lambda: ({}, {}))
    monkeypatch.setattr(inputs_build, "CACHE", tmp_path / "cache")
    monkeypatch.setattr(build, "environment_artifact_recipe_digest", lambda *_args: "env")
    monkeypatch.setattr(
        build, "RunReporter", SimpleNamespace(from_environment=lambda *_args: None)
    )
    monkeypatch.setattr(build, "load_target", lambda *_args, **_kwargs: target)
    monkeypatch.setattr(build, "load_platform", lambda *_args: platform)
    monkeypatch.setattr(
        build, "load_boot_producer", lambda *_args: SimpleNamespace(bootstrap_recipe_digest=recipe)
    )
    monkeypatch.setattr(build, "selected_base_packages", lambda *_args: ())
    monkeypatch.setattr(build, "selected_applications", lambda *_args: ())
    monkeypatch.setattr(build, "bundle_packages", lambda *_args: ())
    monkeypatch.setattr(build, "bundle_runtime_packages", lambda *_args: ())
    monkeypatch.setattr(build, "load_alpine_lock", dict)
    monkeypatch.setattr(firmware_inputs, "capture_snapshot_device_data", lambda *_args: {})
    monkeypatch.setattr(firmware_inputs, "rootfs_receives_firmware", lambda **_kwargs: False)
    monkeypatch.setattr(build, "resolve_release", lambda *_args, **_kwargs: {})
    monkeypatch.setattr(build, "bundle_slot", lambda *_args, **_kwargs: tmp_path)
    monkeypatch.setattr(build, "create_device_data_initramfs", lambda *_args: b"")
    monkeypatch.setattr(build, "prepare_linux", lambda *_args: (tmp_path, None))
    monkeypatch.setattr(build, "project_display", project)
    monkeypatch.setattr(
        build, "build_rootfs", lambda *_args, **_kwargs: (tmp_path, tmp_path, "", ())
    )
    monkeypatch.setattr(build, "build_apk_catalogue", lambda *_args: {})
    monkeypatch.setattr(build, "shared_ram_packages", lambda *_args: ())
    monkeypatch.setattr(build, "service_ram_packages", lambda: ())
    monkeypatch.setattr(build, "write_card_initramfs", lambda *_args, **_kwargs: None)
    monkeypatch.setattr(
        build, "current_release_context", lambda: SimpleNamespace(release_id="test")
    )

    with pytest.raises(RuntimeError, match="captured bootstrap recipe"):
        build.main()

    projected = recipe.call_args.args[1]
    if has_panel:
        project.assert_called_once()
        assert b"0x7735, 0xffffffff," in projected
        assert b"UMS9117_LCD_SENDER_SPI_8BIT" in projected
    else:
        project.assert_not_called()
        assert projected is None
