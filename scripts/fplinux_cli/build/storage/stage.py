# SPDX-License-Identifier: GPL-2.0-only
"""Build microSD boot and root-filesystem artifacts."""

from __future__ import annotations

import gzip
import os
import shutil
import subprocess
import tarfile
import tempfile
from pathlib import Path
from typing import TYPE_CHECKING, Any

from fplinux_cli import common
from fplinux_cli.build import inputs as inputs_build
from fplinux_cli.build import process as process_build
from fplinux_cli.build.device_tree import DeviceTreeError
from fplinux_cli.build.identity import uboot_board_dtsi
from fplinux_cli.common import canonical_json_bytes, fail, sha256_bytes, sha256_file
from fplinux_cli.manifests.platforms import load_platform
from fplinux_cli.manifests.source_catalog import resolve_source
from fplinux_cli.manifests.values import sha256_value

from . import layout as profile_layout

if TYPE_CHECKING:
    from fplinux_cli.build.bootstrap.result import ColdSdBootstrap

    from .uboot import UbootBuild


def build_profile_uboot(
    target: str, target_config: dict[str, Any], work: Path, jobs: int
) -> UbootBuild | None:
    """Build the full U-Boot selected by one profile."""
    config = target_config["uboot"]
    if config["kind"] == "none":
        return None
    if config["kind"] != "full":
        fail(f"unsupported U-Boot profile kind: {config['kind']}")
    lock = config["lock"]
    archive = resolve_source(common.ROOT, lock["source_id"]).acquire(inputs_build.CACHE)
    environment_recipe = sha256_value(
        os.environ.get("FPLINUX_ENVIRONMENT_ARTIFACT_RECIPE"),
        "environment recipe",
    )
    from . import uboot as uboot_tools  # noqa: PLC0415 -- profile-only source.

    try:
        profile = inputs_build.selected_profile(target_config)
        if profile is None:
            fail("full U-Boot requires a selected profile")
        projections = [
            (inputs_build.require_file(common.ROOT / step["source"]), step["destination"])
            for step in config["copies"]
        ]
        base_defconfig = inputs_build.require_file(inputs_build.root_source(config["defconfig"]))
        work.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=work, prefix=".uboot-inputs.") as name:
            generated = Path(name)
            defconfig = generated / Path(config["defconfig"]).name
            layout_header = generated / "fplinux-boot-layout.h"
            layout_dtsi = generated / "fplinux-uboot-layout.dtsi"
            target_header = generated / "fplinux-uboot-target.h"
            board_dtsi = generated / "fplinux-uboot-board.dtsi"
            defconfig.write_bytes(
                profile_layout.uboot_defconfig(
                    base_defconfig.read_bytes(),
                    target_config["layout"],
                )
            )
            layout_header.write_bytes(profile_layout.boot_layout_header(target_config["layout"]))
            layout_dtsi.write_bytes(profile_layout.uboot_layout_dtsi(target_config["layout"]))
            target_header.write_text(
                f'#define FPLINUX_UBOOT_TARGET "{target}"\n', encoding="ascii"
            )
            platform = load_platform(target_config["platform"])
            board_dtsi.write_bytes(
                uboot_board_dtsi(target_config["identity"], platform["identity"])
            )
            projections.append((layout_header, "include/fplinux-boot-layout.h"))
            projections.append((layout_dtsi, "arch/arm/dts/fplinux-uboot-layout.dtsi"))
            projections.append((target_header, "include/fplinux-uboot-target.h"))
            projections.append((board_dtsi, "arch/arm/dts/fplinux-uboot-board.dtsi"))
            uboot = uboot_tools.build_full(
                archive,
                config,
                defconfig=defconfig,
                projections=projections,
                patches=[
                    inputs_build.require_file(common.ROOT / path) for path in config["patches"]
                ],
                work=work,
                jobs=jobs,
                environment_recipe=environment_recipe,
                cross_compile="arm-none-eabi-",
                layout=target_config["layout"],
                required_config=config["required_config"],
            )
    except (
        OSError,
        subprocess.SubprocessError,
        tarfile.TarError,
        uboot_tools.UbootToolsError,
    ) as error:
        fail(str(error))
    process_build.log_message(f"U-Boot build ready: {uboot.receipt['recipe'][:16]}")
    return uboot


def build_profile_fit(  # noqa: PLR0913 -- target selection and artifact paths stay explicit.
    target: str,
    target_config: dict[str, Any],
    *,
    work: Path,
    zimage: Path,
    dtb: Path,
    ramdisk: Path | None,
    uboot: UbootBuild | None,
) -> Path | None:
    """Build and recheck the native FIT selected by one profile."""
    config = target_config["fit"]
    if config["kind"] == "none":
        return None
    if config["kind"] != "sha256" or ramdisk is None:
        fail("SHA-256 FIT requires a selected initramfs")
    from . import fit as fit_image  # noqa: PLC0415 -- profile-only source.

    try:
        output = work / "fit"
        mkimage, dumpimage, tools = _fit_tools(target_config["uboot"]["kind"], uboot)
        with tempfile.TemporaryDirectory(dir=work, prefix=".fit-kernel.") as name:
            kernel = zimage
            if config["kernel_compression"] == "gzip":
                kernel = Path(name) / "Image.gz"
                kernel.write_bytes(gzip.compress(zimage.read_bytes(), mtime=0))
            plan = fit_image.create_plan(
                target,
                target_config["identity"]["display_name"],
                config,
                zimage=kernel,
                dtb=dtb,
                ramdisk=ramdisk,
                tools_receipt=tools,
            )
            fit = fit_image.build(
                mkimage=mkimage,
                dumpimage=dumpimage,
                zimage=kernel,
                dtb=dtb,
                ramdisk=ramdisk,
                output=output,
                plan=plan,
            )
        fit_image.receipt_identity(output, plan)
        layout = target_config["layout"]
        if fit.stat().st_size > layout["fit_size"]:
            fail("FIT exceeds its reserved memory range")
        if dtb.stat().st_size + layout["fdt_pad"] > layout["fdt_size"]:
            fail("FIT device tree and U-Boot padding exceed the reserved device tree range")
    except (
        OSError,
        subprocess.SubprocessError,
        DeviceTreeError,
        fit_image.FitImageError,
    ) as error:
        fail(str(error))
    return inputs_build.require_file(fit)


def _fit_tools(kind: str, uboot: UbootBuild | None) -> tuple[Path, Path, dict[str, str]]:
    """Use the selected full U-Boot tools or the pinned environment's FIT tools."""
    if uboot is not None:
        return uboot.mkimage, uboot.dumpimage, uboot.receipt
    if kind != "fdl2":
        fail("SHA-256 FIT requires the selected U-Boot implementation")
    tool_paths = []
    for name in ("mkimage", "dumpimage"):
        path = shutil.which(name)
        if path is None:
            fail(f"the pinned environment has no {name}")
        tool_paths.append(inputs_build.require_file(Path(path)))
    mkimage, dumpimage = tool_paths
    return (
        mkimage,
        dumpimage,
        {
            "recipe": sha256_value(
                os.environ.get("FPLINUX_ENVIRONMENT_ARTIFACT_RECIPE"), "environment recipe"
            ),
            "sha256": sha256_bytes(
                canonical_json_bytes({path.name: sha256_file(path) for path in tool_paths})
            ),
        },
    )


def build_profile_sd_image(
    target_config: dict[str, Any],
    work: Path,
    ext4: Path,
    *,
    cold_boot: ColdSdBootstrap | None,
    fit: Path,
) -> Path:
    """Assemble the selected whole-card image from verified profile artifacts."""
    image_config = target_config["image"]
    if image_config["kind"] != "ext4-root":
        fail("whole-card image requires an ext4 root artifact")
    storage = target_config["storage"]
    if not isinstance(storage, dict):
        fail("whole-card image requires a storage layout")
    from . import sd as sd_image  # noqa: PLC0415 -- profile-only source.

    destination = work / "sd-image" / sd_image.compressed_image_name(storage)
    try:
        return inputs_build.require_file(
            sd_image.build(
                ext4,
                destination,
                storage=storage,
                cold_boot=cold_boot,
                fit=fit,
            )
        )
    except (OSError, subprocess.SubprocessError, sd_image.SdImageError) as error:
        fail(str(error))


def profile_boot_artifact_set(
    target_config: dict[str, Any],
    disk_image: Path | None,
) -> tuple[dict[str, Path], dict[str, Any]]:
    """Collect the profile payload consumed by package and run."""
    files: dict[str, Path] = {}
    image_config = target_config["image"]
    if image_config["kind"] == "ext4-root":
        if disk_image is None:
            fail("whole-card image artifact is missing")
        image_bundle_path = disk_image.name
        files[image_bundle_path] = disk_image
        required = [image_bundle_path]
    else:
        required = []

    metadata = {
        "required": required,
        "runnable": target_config["runtime"]["runnable"],
    }
    return files, metadata


def default_boot_artifacts() -> dict[str, Any]:
    """Return the ordinary RAM pipeline contract for callers without extra artifacts."""
    return {
        "required": [],
        "runnable": True,
    }
