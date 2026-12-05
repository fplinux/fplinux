# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001 -- loaded as a platform build component.
"""Build the UMS9117 resident bootstrap and its first-stage loader assets."""

from __future__ import annotations

import shutil
import subprocess
from pathlib import Path, PurePosixPath
from typing import TYPE_CHECKING, Any

from fplinux_cli import common
from fplinux_cli.alpine.rootfs_state import INITRAMFS_NAME
from fplinux_cli.build import inputs as inputs_build
from fplinux_cli.build import process as process_build
from fplinux_cli.build import sources as sources_build
from fplinux_cli.build.bootstrap.result import BootstrapBuild, ColdSdBootstrap
from fplinux_cli.build.bootstrap.source import BOOTSTRAP_IMPLEMENTATION
from fplinux_cli.build.storage.layout import ZIMAGE_WORKSPACE_BYTES
from fplinux_cli.common import fail
from fplinux_cli.manifests.assets import resolve_asset_sources
from fplinux_cli.manifests.paths import platform_asset_lock_path
from fplinux_cli.manifests.platform_code import load_platform_module, platform_module_path
from fplinux_cli.manifests.source_catalog import acquire_source

if TYPE_CHECKING:
    from fplinux_cli.build.bootstrap.stage import BootRecipe, BootstrapInputs


def implementation_paths(target_config: dict[str, Any]) -> tuple[str, ...]:
    """Select the implementation used to build and verify the resident image."""
    platform = target_config["platform"]
    root = common.ROOT
    paths = (
        *BOOTSTRAP_IMPLEMENTATION,
        "scripts/fplinux_cli/build/identity.py",
        "scripts/fplinux_cli/build/sources.py",
        "scripts/fplinux_cli/build/storage/layout.py",
        "scripts/fplinux_cli/environment/downloads.py",
        "scripts/fplinux_cli/manifests/identity.py",
        "scripts/fplinux_cli/manifests/source_catalog.py",
        "scripts/fplinux_cli/manifests/values.py",
        "scripts/fplinux_cli/templates.py",
        *(
            platform_module_path(root, platform, component).relative_to(root).as_posix()
            for component in ("boot", "recipe", "verify")
        ),
    )
    if target_config["bootstrap"]["kind"] == "uboot-stage0":
        paths += (
            f"platforms/{platform}/host/adapter.py",
            "scripts/fplinux_cli/runtime/bundle.py",
        )
    return paths


def source_paths(
    target: str, target_config: dict[str, Any], platform: dict[str, Any]
) -> tuple[str, ...]:
    """Capture the resident image sources and the selected loader originals' recipes."""
    bootstrap = target_config["bootstrap"]
    platform_bootstrap = platform["bootstrap"]
    platform_name = target_config["platform"]
    root = common.ROOT
    loader_lock = platform_asset_lock_path(platform_name)
    paths = [
        *implementation_paths(target_config),
        bootstrap["source"],
        *(step["source"] for step in platform_bootstrap["shared_copies"]),
        *platform_bootstrap["patches"],
        loader_lock.relative_to(root).as_posix(),
        platform_module_path(root, platform_name, "loader").relative_to(root).as_posix(),
    ]
    if (lcd_config := bootstrap.get("lcd_config")) is not None:
        paths.append(f"targets/{target}/{lcd_config}")
    if isinstance(target_config.get("layout"), dict):
        paths.append(
            platform_module_path(root, platform_name, "board_dtb").relative_to(root).as_posix()
        )
    for asset in target_config.get("loader_assets", ()):
        paths.extend(
            (loader_lock.parent / relative).relative_to(root).as_posix()
            for relative in asset.get("patches", ())
        )
    return tuple(paths)


def source_declarations(
    sources: dict[str, Any],
    _target: dict[str, Any],
    platform: dict[str, Any],
    asset_lock: dict[str, Any] | None,
    profile: str | None,
) -> tuple[set[str], list[dict[str, Any]]]:
    """Resolve the selected bootstrap pin and loader records from captured declarations."""
    assets = resolve_asset_sources(
        asset_lock, source_records=sources, include_warm_fdl1=profile is None
    )
    return {
        platform["bootstrap"]["vendor_source_lock"],
        *(asset["source_id"] for asset in assets),
    }, assets


def bootstrap_recipe_digest(recipe: BootRecipe, panel_data: bytes | None = None) -> str:
    """Return the selected resident image recipe."""
    projection = load_platform_module(Path(__file__).with_name("recipe.py"))
    digest: str = projection.bootstrap_recipe_digest(
        recipe,
        implementation_paths=implementation_paths(recipe.target_config),
        panel_data=panel_data,
    )
    return digest


def verify_boot_dtb(path: Path, target_config: dict[str, Any]) -> None:
    """Verify the UMS9117 card layout against the selected board DTB."""
    layout = target_config.get("layout")
    if isinstance(layout, dict):
        verifier = load_platform_module(Path(__file__).with_name("board_dtb.py"))
        verifier.verify_profile_dtb_layout(path, layout, target_config["linux"]["memory"])


def build_assets(
    recipe: BootRecipe,
    *,
    work: Path,
    jobs: int,
    lock_output: Path,
) -> dict[str, tuple[str, str]]:
    """Prepare the pinned loader assets selected for the target and profile."""
    target_config = recipe.target_config
    loader = load_platform_module(Path(__file__).with_name("loader.py"))
    outputs: dict[str, tuple[str, str]] = loader.build_assets(
        target_config["loader_assets"],
        work / "assets",
        loader_root=platform_asset_lock_path(target_config["platform"]).parent,
        jobs=jobs,
        lock_output=lock_output,
    )
    return outputs


def _compile_stage(
    source: Path, platform: dict[str, Any], target: dict[str, Any], *, entry: str
) -> None:
    entry_argument = f"FPLINUX_BOOTSTRAP_ENTRY={entry}"
    process_build.run(["make", "-C", str(source), platform["safety_target"], entry_argument])
    process_build.run(
        [
            "make",
            "-C",
            str(source),
            *platform["build_targets"],
            f"TOOLCHAIN={target['toolchain']}",
            f"LTO={target['lto']}",
            entry_argument,
        ]
    )


def _build_card_reader(archive: Path, prefix: str, files: list[str], directory: Path) -> Path:
    """Build the pinned read-only first stage without modifying the resident bootstrap."""
    extras = [
        "sdboot_t117/Makefile",
        "sdboot_t117/entry.c",
        "sdboot_t117/main.c",
        "sdboot_t117/start.s",
        "fpdoom/fatfile.c",
        "fpdoom/fatfile.h",
        "fpdoom/microfat.c",
        "fpdoom/microfat.h",
        "fpdoom/sdio.h",
        "ums9117/init_t117.h",
        "ums9117/lcd_config.h",
        "ums9117/sdio.c",
        "ums9117/sdram_init.c",
        "ums9117/ums9117_fdl1.ld",
    ]
    sources_build.extract_vendor(archive, prefix, list(dict.fromkeys(files + extras)), directory)
    reader = directory / "sdboot_t117"
    process_build.run(
        [
            "make",
            "-C",
            str(reader),
            "TOOLCHAIN=arm-none-eabi",
            "OBJDIR=obj",
            "compile_asm=$(CC) -mcpu=cortex-a7 -mfpu=neon-vfpv4 $< -c -o $@",
            "sdboot_t117.bin",
        ]
    )
    elf = inputs_build.require_file(reader / "obj/sdboot_t117.elf")
    symbols = subprocess.run(
        ["arm-none-eabi-nm", "-n", str(elf)],
        capture_output=True,
        check=True,
        text=True,
        timeout=20,
    ).stdout
    if not any(line.split() == ["00006200", "T", "_start"] for line in symbols.splitlines()):
        fail("microSD reader does not start at its expected entry address")
    if "sdio_write_block" in symbols:
        fail("microSD reader unexpectedly contains the card-write function")
    return inputs_build.require_file(reader / "sdboot_t117.bin")


def _check_ram_payload(inputs: BootstrapInputs, initramfs: Path, layout: dict[str, int]) -> None:
    if inputs.zimage.stat().st_size > layout["kernel_size"] - ZIMAGE_WORKSPACE_BYTES:
        fail("UMS9117 zImage and decompression workspace do not fit in RAM")
    initramfs_start = layout["kernel_load"] + layout["kernel_size"]
    capsule_bytes = (
        inputs_build.require_file(inputs.device_data_initramfs).stat().st_size
        if inputs.device_data_initramfs is not None
        else 0
    )
    required_bytes = initramfs.stat().st_size + ((capsule_bytes + 3) & ~3)
    if required_bytes > layout["fdt_load"] - initramfs_start:
        fail("UMS9117 initramfs and device data do not fit between zImage and DTB")


def build_bootstrap(build: BootRecipe, inputs: BootstrapInputs, *, work: Path) -> BootstrapBuild:
    """Build and verify the resident bootstrap and any cold-card companion."""
    recipe = load_platform_module(Path(__file__).with_name("recipe.py"))
    verifier = load_platform_module(Path(__file__).with_name("verify.py"))
    target, target_config, platform = build.target, build.target_config, build.platform
    zimage, dtb, uboot = inputs.zimage, inputs.dtb, inputs.uboot
    panel_data = inputs.panel_data
    platform_bootstrap = platform["bootstrap"]
    target_bootstrap = target_config["bootstrap"]
    bootstrap = work / platform_bootstrap["source_destination"]
    vendor = work / platform_bootstrap["vendor_destination"]
    projected_output = work / platform_bootstrap["output_destination"]
    shutil.copytree(
        inputs_build.require_directory(inputs_build.root_source(target_bootstrap["source"])),
        bootstrap,
    )
    for step in platform_bootstrap["shared_copies"]:
        source = inputs_build.root_source(step["source"])
        destination = bootstrap / step["destination"]
        if source.is_dir() and not source.is_symlink():
            shutil.copytree(source, destination)
        else:
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(inputs_build.require_file(source), destination)
    sources_build.write_generated_files(
        bootstrap,
        recipe.generated_bootstrap_files(target_config, platform),
        owner="bootstrap generated inputs",
    )
    if target_bootstrap["kind"] == "uboot-stage0":
        if uboot is None:
            fail("U-Boot stage0 requires a verified full U-Boot artifact")
        sources_build.write_generated_files(
            bootstrap,
            {"generated/fplinux-uboot-build.h": recipe.uboot_build_header(uboot)},
            owner="U-Boot stage0",
        )

    vendor_lock = sources_build.source_lock_entry(
        build.sources, platform_bootstrap["vendor_source_lock"]
    )
    archive = acquire_source(
        common.ROOT, platform_bootstrap["vendor_source_lock"], inputs_build.CACHE
    )
    commit = vendor_lock.get("commit")
    if not isinstance(commit, str) or not commit:
        fail("bootstrap vendor commit must be a non-empty string")
    prefix = platform_bootstrap["archive_prefix"].replace("{commit}", commit)
    files = list(platform_bootstrap["files"])
    lcd_config = target_bootstrap.get("lcd_config")
    lcd_destination = platform_bootstrap["lcd_config_destination"]
    panel = target_config["display"]["panel"]
    if panel is not None and panel["renderer"] == "ums9117" and panel_data is None:
        fail("bootstrap display data must be projected from the board device tree")
    if lcd_config is None and panel_data is None:
        files.append(lcd_destination)
    sources_build.extract_vendor(archive, prefix, files, vendor)
    destination = vendor / lcd_destination
    if lcd_config is not None:
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(
            inputs_build.require_file(inputs_build.target_source(target, lcd_config)), destination
        )
    elif panel_data is not None:
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(
            b"/* SPDX" + b'-License-Identifier: GPL-2.0-only */\n#include "fplinux-panel-data.h"\n'
        )
    if panel_data is not None:
        (destination.parent / "fplinux-panel-data.h").write_bytes(panel_data)
    sources_build.apply_patches(
        vendor,
        [
            inputs_build.require_file(inputs_build.root_source(relative))
            for relative in platform_bootstrap["patches"]
        ],
    )

    projected_output.mkdir(parents=True, exist_ok=True)
    if target_bootstrap["kind"] == "uboot-stage0":
        if uboot is None:
            fail("U-Boot stage0 lost its verified full U-Boot artifact")
        shutil.copyfile(uboot.binary, projected_output / "u-boot.bin")
    else:
        if inputs.rootfs_output is None:
            fail("UMS9117 RAM boot requires the root filesystem output")
        initramfs = inputs_build.require_file(inputs.rootfs_output / INITRAMFS_NAME)
        layout = recipe.effective_boot_layout(target_config)
        _check_ram_payload(inputs, initramfs, layout)
        shutil.copyfile(zimage, projected_output / target_bootstrap["kernel_destination"])
        shutil.copyfile(dtb, projected_output / target_bootstrap["dtb_destination"])
        shutil.copyfile(initramfs, projected_output / INITRAMFS_NAME)
    display = recipe.bootstrap_display(target_config)
    if display["width"]:
        screen = f"{display['width']}x{display['height']}"
        profile = bootstrap / "fplinux-status/fplinux-ui-profile.json"
        process_build.run(
            [
                "python3",
                str(bootstrap / "fplinux_status_assets.py"),
                "--tokens",
                str(profile),
                "--sources",
                "/opt/quality/src/ui-fonts",
                "--output",
                str(bootstrap / "generated"),
                "--profile",
                screen,
                "--lv-font-conv",
                "/opt/quality/node-tools/node_modules/.bin/lv_font_conv",
            ]
        )
        process_build.run(
            [
                "python3",
                str(bootstrap / "fplinux-status/generate-brand.py"),
                "--profile",
                str(profile),
                "--masters",
                str(bootstrap / "fplinux-status/brand"),
                "--boot-out",
                str(bootstrap / "generated"),
                "--screen",
                screen,
            ],
            environment={
                "NODE_PATH": "/opt/quality/node-tools/node_modules",
                "PYTHONPATH": str(bootstrap / "fplinux-status/brand"),
            },
        )
    process_build.run(
        [
            "make",
            "-C",
            str(vendor / platform_bootstrap["pack_reloc"]),
            "clean",
            "all",
        ]
    )
    _compile_stage(bootstrap, platform_bootstrap, target_bootstrap, entry="usb")
    ramboot = inputs_build.require_file(bootstrap / target_bootstrap["image"])
    ramboot_map = inputs_build.require_file(bootstrap / target_bootstrap["map"])
    if target_bootstrap["kind"] == "uboot-stage0":
        if uboot is None:
            fail("U-Boot stage0 lost its verified full U-Boot artifact")
        personalization = verifier.verify_sd_stage0_image(
            ramboot,
            uboot,
            map_file=ramboot_map,
            load_address=target_bootstrap["load_address"],
            payload_limit=target_bootstrap["payload_limit"],
            layout=target_config["layout"],
        )
    else:
        personalization = verifier.verify_images(
            ramboot,
            zimage=zimage,
            dtb=dtb,
            initramfs=initramfs,
            map_file=ramboot_map,
            load_address=target_bootstrap["load_address"],
            payload_limit=target_bootstrap["payload_limit"],
            forbidden_markers=target_config["linux"]["forbidden_dtb_markers"],
        )
    cold_sd = None
    if target_bootstrap["kind"] == "uboot-stage0":
        if uboot is None:
            fail("Autonomous stage0 requires the same verified U-Boot artifact")
        usb_image = projected_output / "usb-stage0.bin"
        usb_map = projected_output / "usb-stage0.map"
        shutil.copyfile(ramboot, usb_image)
        shutil.copyfile(ramboot_map, usb_map)
        _compile_stage(bootstrap, platform_bootstrap, target_bootstrap, entry="sd")
        verifier.verify_sd_stage0_image(
            ramboot,
            uboot,
            map_file=ramboot_map,
            load_address=target_bootstrap["load_address"],
            payload_limit=target_bootstrap["payload_limit"],
            layout=target_config["layout"],
        )
        reader = _build_card_reader(archive, prefix, files, work / "card-reader")
        cold_sd = ColdSdBootstrap(
            reader=reader,
            stage0=ramboot,
            stage0_fat_path=PurePosixPath("fpbin_t117/fpmain.bin"),
            reader_limit=1024**2,
        )
        ramboot, ramboot_map = usb_image, usb_map
    return BootstrapBuild(ramboot, ramboot_map, personalization, cold_sd=cold_sd)
