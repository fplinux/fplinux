# SPDX-License-Identifier: GPL-2.0-only
"""Select the platform producer and prepare its bootstrap work directory."""

from __future__ import annotations

import shutil
from dataclasses import dataclass
from typing import TYPE_CHECKING, Any

from fplinux_cli.common import fail
from fplinux_cli.manifests.platform_code import load_platform_module, platform_module_path

if TYPE_CHECKING:
    from pathlib import Path
    from types import ModuleType

    from fplinux_cli.build.bootstrap.result import BootstrapBuild
    from fplinux_cli.build.storage.uboot import UbootBuild


@dataclass(frozen=True)
class BootRecipe:
    """The selected configuration and source pins shared by the boot build stages."""

    sources: dict[str, Any]
    target: str
    target_config: dict[str, Any]
    platform: dict[str, Any]


@dataclass(frozen=True)
class BootstrapInputs:
    """The output workspace and artifacts already built for this bootstrap."""

    work: Path
    zimage: Path
    dtb: Path
    kernel_output: Path | None = None
    rootfs_output: Path | None = None
    uboot: UbootBuild | None = None
    fit_ramdisk: Path | None = None
    panel_data: bytes | None = None
    device_data_initramfs: Path | None = None


def load_boot_producer(root: Path, platform: str) -> ModuleType:
    """Locate the boot component owned by the selected platform."""
    return load_platform_module(platform_module_path(root, platform, "boot"))


def build_bootstrap(
    boot: ModuleType, recipe: BootRecipe, inputs: BootstrapInputs
) -> BootstrapBuild:
    """Build and verify the platform's public bootstrap artifact."""
    bootstrap_work = inputs.work / "bootstrap"
    if bootstrap_work.is_symlink():
        fail(f"generated bootstrap path must not be a symlink: {bootstrap_work}")
    if bootstrap_work.exists():
        if not bootstrap_work.is_dir():
            fail(f"generated bootstrap path is not a directory: {bootstrap_work}")
        shutil.rmtree(bootstrap_work)

    result: BootstrapBuild = boot.build_bootstrap(recipe, inputs, work=bootstrap_work)
    return result
