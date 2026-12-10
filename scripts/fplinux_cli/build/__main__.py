# SPDX-License-Identifier: GPL-2.0-only
"""Run the ordered target build and publication stages."""

from __future__ import annotations

import argparse
import os
from typing import TYPE_CHECKING, Any

from fplinux_cli import common
from fplinux_cli.alpine.lock import bundle_runtime_packages, load_alpine_lock
from fplinux_cli.alpine.rootfs import (
    build_apk_catalogue,
    build_rootfs,
    shared_card_packages,
    shared_ram_packages,
)
from fplinux_cli.alpine.rootfs_files import write_card_initramfs
from fplinux_cli.alpine.rootfs_state import EXT4_IMAGE_DIRECTORY
from fplinux_cli.alpine.selection import (
    bundle_packages,
    selected_applications,
    selected_base_packages,
    service_ram_packages,
)
from fplinux_cli.artifacts.bundles import bundle_slot
from fplinux_cli.artifacts.release import current_release_context
from fplinux_cli.build import inputs as inputs_build
from fplinux_cli.build import process as process_build
from fplinux_cli.build import publish as publish_build
from fplinux_cli.build import sources as sources_build
from fplinux_cli.build.bootstrap.stage import (
    BootRecipe,
    BootstrapInputs,
    build_bootstrap,
    load_boot_producer,
)
from fplinux_cli.build.device_tree import DeviceTreeError
from fplinux_cli.build.display import render_bootstrap_display, require_display_adapter
from fplinux_cli.build.host_tools import host as host_build
from fplinux_cli.build.kernel.compile import build_kernel
from fplinux_cli.build.kernel.display import display_brightness_recipe, project_display
from fplinux_cli.build.kernel.prepare import prepare_linux
from fplinux_cli.build.runtime import runtime_host_tools, runtime_needs_nand_ecc
from fplinux_cli.build.storage import stage as storage_build
from fplinux_cli.common import fail
from fplinux_cli.device_data import inputs as firmware_inputs
from fplinux_cli.device_data.cpio import create_device_data_initramfs
from fplinux_cli.environment.definition import environment_artifact_recipe_digest
from fplinux_cli.manifests.identity import BUILD_TYPES
from fplinux_cli.manifests.platforms import load_platform
from fplinux_cli.manifests.releases import resolve_release
from fplinux_cli.manifests.targets import load_target
from fplinux_cli.manifests.values import sha256_value
from fplinux_cli.reporting.run import RunReporter, run_entrypoint

if TYPE_CHECKING:
    from pathlib import Path

    from fplinux_cli.device_data.inputs import FirmwareInput


def kernel_output_path(cache: Path, platform: str, build_type: str, linux_base: str) -> Path:
    """Scope one Kbuild output to its platform, build type and upstream archive."""
    if not common.is_sha256(linux_base):
        fail("Linux base source must be a lowercase SHA-256 digest")
    return cache / "linux" / "builds" / platform / build_type / linux_base / "kernel"


def manual_card_feature_mask(
    target_config: dict[str, Any], dtb: Path, firmware: dict[str, tuple[FirmwareInput, ...]]
) -> int:
    """Use the runtime availability policy with this card's declared groups and fitted radio."""
    from fplinux_cli.runtime.phone_data import feature_mask  # noqa: PLC0415 -- card profiles only.

    groups = target_config["device_data"]["groups"]
    marlin2_features = publish_build.marlin2_features(dtb) if "wcn-firmware" in groups else None
    return feature_mask(
        {"device_data": {"groups": groups, "marlin2_features": marlin2_features}}, firmware
    )


def main() -> None:
    """Build stages 1-4 and publish one deterministic target bundle."""
    parser = argparse.ArgumentParser()
    parser.add_argument("--target", required=True)
    parser.add_argument("--profile")
    parser.add_argument("--build-type", choices=BUILD_TYPES, default="release")
    parser.add_argument("--jobs", type=int, required=True)
    args = parser.parse_args()
    if args.jobs < 1:
        fail("jobs must be positive")
    process_build.lower_build_priority()

    environment_recipe, environment_content = inputs_build.environment_identity()
    os.environ["FPLINUX_ENVIRONMENT_ARTIFACT_RECIPE"] = environment_artifact_recipe_digest(
        environment_recipe, environment_content
    )

    reporter = RunReporter.from_environment(f"build {args.target}", "build")
    with process_build.report_stage(reporter, "configuration"):
        target_config = load_target(args.target, args.profile, build_type=args.build_type)
        platform = load_platform(target_config["platform"])
        boot = load_boot_producer(common.ROOT, target_config["platform"])
        rootfs_packages = selected_base_packages(platform, target_config)
        applications = selected_applications(target_config)
        selected_bundle_packages = bundle_packages(platform, target_config, rootfs_packages)
        bundle_apk_packages = (
            *selected_bundle_packages,
            *bundle_runtime_packages(
                load_alpine_lock(), rootfs_packages, selected_bundle_packages
            ),
        )
        device_data = firmware_inputs.capture_snapshot_device_data(
            args.target,
            target_config["device_data"]["groups"],
            common.ROOT,
        )
        card_packages = None
        if (common.ROOT / ".fplinux-release-card").is_file():
            card_packages = shared_card_packages(platform, target_config)
            if card_packages is None or device_data:
                fail("release card build requires a supported profile without device data")
        external_root = target_config["linux"]["root"]["kind"] == "external"
        card_profile = target_config["profile"] if external_root else None
        rootfs_delivery = firmware_inputs.rootfs_receives_firmware(
            root_kind=target_config["linux"]["root"]["kind"],
        )
        firmware = firmware_inputs.rootfs_firmware_inputs(device_data) if rootfs_delivery else ()
        sources = common.load_toml(common.ROOT / "sources.lock.toml")
        boot_recipe = BootRecipe(sources, args.target, target_config, platform)
        linux_base = sha256_value(
            sources_build.source_lock_entry(sources, platform["linux"]["source_lock"]).get(
                "sha256"
            ),
            "Linux source",
        )
        release_manifest = resolve_release(
            args.target, target_config, platform, bundle_packages=bundle_apk_packages
        )

        profile = inputs_build.selected_profile(target_config)
        work = (
            bundle_slot(inputs_build.OUTPUT, args.target, profile, build_type=args.build_type)
            / "work"
        )
        work.mkdir(parents=True, exist_ok=True)
        device_data_initramfs = None
        if not external_root:
            device_data_initramfs = work / "device-data.cpio"
            capsule_groups = {} if rootfs_delivery else device_data
            device_data_initramfs.write_bytes(create_device_data_initramfs(capsule_groups))
            device_data_initramfs.chmod(0o600)
        inputs_build.CACHE.mkdir(parents=True, exist_ok=True)

    with process_build.report_stage(reporter, "prepare-linux"):
        linux_source, prepared_linux = prepare_linux(
            sources,
            args.target,
            target_config,
            platform,
        )

        platform_name = target_config["platform"]
        display_pins = None
        display_brightness = target_config.get("display_brightness")
        brightness_recipe = display_brightness_recipe(args.target, target_config)
        if brightness_recipe is not None:
            try:
                display_pins, display_brightness = project_display(
                    linux_source, prepared_linux, target_config, platform
                )
            except DeviceTreeError as error:
                fail(str(error))

    card_rootfs = None
    card_recipe = None
    card_board_rootfs = None
    fit_ramdisk = None
    service_rootfs = None
    service_output = None
    service_recipe = None
    with process_build.report_stage(reporter, "rootfs"):
        if target_config["image"]["kind"] == "ext4-root":
            rootfs, rootfs_output, rootfs_recipe, bundle_apk_outputs = build_rootfs(
                args.jobs,
                rootfs_packages,
                selected_bundle_packages,
                applications=applications,
                firmware=firmware,
                display_brightness=display_brightness,
                display_brightness_recipe=brightness_recipe,
                root_kind="external",
                card_profile=card_profile,
            )
        else:
            rootfs, rootfs_output, rootfs_recipe, bundle_apk_outputs = build_rootfs(
                args.jobs,
                rootfs_packages,
                selected_bundle_packages,
                applications=applications,
                firmware=firmware,
                display_brightness=display_brightness,
                display_brightness_recipe=brightness_recipe,
                ram_base_packages=shared_ram_packages(platform, target_config),
            )
        apk_catalogue = build_apk_catalogue(rootfs, bundle_apk_outputs, work / "apks")
        if not external_root:
            service_rootfs, service_output, service_recipe, _ = build_rootfs(
                args.jobs,
                service_ram_packages(),
                display_brightness=display_brightness,
                display_brightness_recipe=brightness_recipe,
                service=True,
            )
        if card_packages is not None:
            card_rootfs, _, card_recipe, _ = build_rootfs(
                args.jobs, card_packages, root_kind="external", card_profile=card_profile
            )
            card_board_rootfs, _, _, _ = build_rootfs(
                args.jobs,
                rootfs_packages,
                display_brightness=display_brightness,
                display_brightness_recipe=brightness_recipe,
                root_kind="external",
                card_profile=card_profile,
            )
        if external_root:
            early_payload = create_device_data_initramfs(
                {"audio-profile": device_data.get("audio-profile", ())}
            )
            fit_ramdisk = work / "fit-initramfs.cpio"
            write_card_initramfs(
                rootfs,
                fit_ramdisk,
                target=args.target,
                config=target_config,
                build_id=current_release_context().release_id,
                audio=early_payload,
            )
    cross = platform["linux"]["cross_compile"]
    kernel_output = kernel_output_path(
        inputs_build.CACHE,
        target_config["platform"],
        args.build_type,
        linux_base,
    )
    with process_build.report_stage(reporter, "kernel"):
        try:
            panel_data = render_bootstrap_display(
                target_config["display"], platform=platform_name, pins=display_pins
            )
        except DeviceTreeError as error:
            fail(str(error))
        bootstrap_recipe = boot.bootstrap_recipe_digest(boot_recipe, panel_data)
        zimage, dtb, kbuild_receipt, device_identity = build_kernel(
            args.target,
            target_config,
            platform,
            bootstrap_recipe=bootstrap_recipe,
            linux_source=linux_source,
            prepared_linux=prepared_linux,
            linux_base=linux_base,
            output=kernel_output,
            board_output=work,
            cross=cross,
            rootfs_output=rootfs_output,
            rootfs_recipe=rootfs_recipe,
            early_firmware=fit_ramdisk,
            jobs=args.jobs,
        )
        if display_pins is not None:
            try:
                display_adapter = require_display_adapter(platform_name)
                if display_adapter.display_pins_from_dtb(dtb) != display_pins:
                    fail("kernel DTB display pins differ from the bootstrap projection")
                if display_adapter.display_brightness_from_dtb(dtb) != display_brightness:
                    fail("kernel DTB display brightness differs from the rootfs projection")
            except DeviceTreeError as error:
                fail(str(error))
    profile_uboot = None
    if target_config["uboot"]["kind"] == "full":
        with process_build.report_stage(reporter, "uboot"):
            profile_uboot = storage_build.build_profile_uboot(
                args.target, target_config, work, args.jobs
            )
    fit_artifact = None
    if target_config["fit"]["kind"] != "none":
        with process_build.report_stage(reporter, "fit"):
            fit_artifact = storage_build.build_profile_fit(
                args.target,
                target_config,
                work=work,
                zimage=zimage,
                dtb=dtb,
                ramdisk=fit_ramdisk,
                uboot=profile_uboot,
            )
    with process_build.report_stage(reporter, "bootstrap"):
        bootstrap = build_bootstrap(
            boot,
            boot_recipe,
            BootstrapInputs(
                work=work,
                zimage=zimage,
                dtb=dtb,
                uboot=profile_uboot,
                kernel_output=kernel_output,
                rootfs_output=rootfs_output,
                fit_ramdisk=fit_ramdisk,
                panel_data=panel_data,
                device_data_initramfs=device_data_initramfs,
            ),
        )
    service_boot = None
    if service_rootfs is not None and service_output is not None and service_recipe is not None:
        with process_build.report_stage(reporter, "service-bootstrap"):
            service_work = work / "service"
            service_work.mkdir(parents=True, exist_ok=True)
            service_zimage, service_dtb, service_kbuild, service_identity = build_kernel(
                args.target,
                target_config,
                platform,
                bootstrap_recipe=bootstrap_recipe,
                linux_source=linux_source,
                prepared_linux=prepared_linux,
                linux_base=linux_base,
                output=kernel_output,
                board_output=service_work,
                cross=cross,
                rootfs_output=service_output,
                rootfs_recipe=service_recipe,
                jobs=args.jobs,
            )
            if service_zimage != zimage or service_kbuild != kbuild_receipt:
                fail("service and user RAM images must use the same verified kernel")
            service_bootstrap = build_bootstrap(
                boot,
                boot_recipe,
                BootstrapInputs(
                    work=service_work,
                    zimage=service_zimage,
                    dtb=service_dtb,
                    kernel_output=kernel_output,
                    rootfs_output=service_output,
                    panel_data=panel_data,
                ),
            )
            service_boot = publish_build.ServiceBoot(
                bootstrap=service_bootstrap,
                rootfs=service_rootfs,
                rootfs_output=service_output,
                rootfs_recipe=service_recipe,
                device_identity=service_identity,
                kbuild_receipt=service_kbuild,
                dtb=service_bootstrap.dtb or service_dtb,
            )
    sd_image_artifact = None
    if target_config["image"]["kind"] != "none":
        with process_build.report_stage(reporter, "sd-image"):
            from fplinux_cli.build.storage import card as card_build  # noqa: PLC0415

            if fit_artifact is None:
                fail("system card image requires a verified FIT")
            feature_mask = manual_card_feature_mask(target_config, dtb, device_data)
            sd_image_artifact = card_build.build_manual_sd_image(
                args.target,
                target_config,
                work,
                rootfs,
                rootfs_recipe,
                fit=fit_artifact,
                firmware=device_data,
                feature_mask=feature_mask,
                cold_boot=bootstrap.cold_sd,
            )
    boot_files, boot_artifacts = storage_build.profile_boot_artifact_set(
        target_config,
        sd_image_artifact,
    )
    boot_files.update(apk_catalogue)
    if card_rootfs is not None:
        from fplinux_cli.build.storage import card as card_build  # noqa: PLC0415

        with process_build.report_stage(reporter, "card-install-assets"):
            if card_recipe is None or card_board_rootfs is None:
                fail("release card requires the shared and board system roots")
            card_ext4 = card_build.build_partition(
                args.target,
                target_config["image"],
                card_rootfs,
                card_recipe,
                card_rootfs.parent / EXT4_IMAGE_DIRECTORY,
                fit=None,
            )
            boot_files.update(
                card_build.build(
                    args.target,
                    target_config,
                    work / "card",
                    board_rootfs=card_board_rootfs,
                    shared_rootfs=card_rootfs,
                    shared_ext4=card_ext4,
                    fit=fit_artifact,
                    ramdisk=fit_ramdisk,
                    cold_boot=bootstrap.cold_sd,
                    bundle_apks=bundle_apk_outputs,
                    apk_catalogue=apk_catalogue,
                    applications=applications,
                )
            )
    with process_build.report_stage(reporter, "assets"):
        asset_lock_path = work / "assets.lock.toml"
        asset_outputs = boot.build_assets(
            boot_recipe,
            work=work,
            jobs=args.jobs,
            lock_output=asset_lock_path,
        )
    with process_build.report_stage(reporter, "host-tools"):
        required_tools = runtime_host_tools(
            platform,
            nand_ecc=runtime_needs_nand_ecc(target_config),
        )
        host_tools = host_build.build_host_tools(
            sources, platform, work, tools=required_tools.values()
        )
    with process_build.report_stage(reporter, "publish"):
        publish_build.publish_bundle(
            args.target,
            target_config,
            platform,
            release_manifest=release_manifest,
            work=work,
            rootfs=rootfs,
            linux_source=linux_source,
            kernel_output=kernel_output,
            zimage=zimage,
            dtb=bootstrap.dtb or dtb,
            ramboot=bootstrap.image,
            ramboot_map=bootstrap.map,
            personalization=bootstrap.personalization,
            payload_regions=bootstrap.regions,
            asset_lock_path=asset_lock_path,
            asset_outputs=asset_outputs,
            host_tools=host_tools,
            linux_recipe=prepared_linux.linux_recipe,
            device_identity=device_identity,
            rootfs_output=rootfs_output,
            rootfs_recipe=rootfs_recipe,
            kbuild_receipt=kbuild_receipt,
            bundle_packages=bundle_apk_packages,
            bundle_apks=bundle_apk_outputs,
            boot_files=boot_files,
            boot_artifacts=boot_artifacts,
            service_boot=service_boot,
        )


if __name__ == "__main__":
    run_entrypoint(main)
