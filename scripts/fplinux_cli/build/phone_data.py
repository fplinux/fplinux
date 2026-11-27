# SPDX-License-Identifier: GPL-2.0-only
"""Identify the selected physical acquisition and phone-data preparation behavior."""

from __future__ import annotations

from typing import TYPE_CHECKING, Any

from fplinux_cli.build.device_tree import DeviceTreeError
from fplinux_cli.build.runtime import fitted_parser, preparation_source_files
from fplinux_cli.common import canonical_json_bytes, fail, sha256_bytes, sha256_file
from fplinux_cli.device_data.nand_geometry import NAND_ACQUISITION_FIELDS
from fplinux_cli.manifests.platform_code import load_platform_module, platform_module_path

if TYPE_CHECKING:
    from pathlib import Path


def _emmc_acquisition(
    config: dict[str, Any],
    *,
    source_root: Path,
    source_catalog_root: Path,
    linux_source: Path,
    dtb: Path,
) -> str:
    emmc = config["emmc"]
    platform = load_platform_module(
        platform_module_path(source_catalog_root, config["platform"], "linux")
    )
    try:
        tree = platform.emmc_acquisition_tree(dtb, emmc["raw_device"])
    except DeviceTreeError as error:
        fail(f"eMMC acquisition device tree is invalid: {error}")
    kernel_paths = {relative: linux_source / relative for relative in platform.EMMC_READER_SOURCES}
    for relative in platform.EMMC_READER_DIRECTORIES:
        for source in sorted((linux_source / relative).rglob("*")):
            if source.is_file() and source.suffix in {".c", ".h"}:
                kernel_paths[source.relative_to(linux_source).as_posix()] = source
    host_sources = (
        "scripts/fplinux_cli/runtime/emmc_files.py",
        "scripts/fplinux_cli/runtime/emmc-files/collect.sh",
        "scripts/fplinux_cli/device_data/emmc.py",
        "scripts/fplinux_cli/device_data/emmc-files/read_files.py",
    )
    record = {
        "reader": emmc,
        "host": {relative: sha256_file(source_root / relative) for relative in host_sources},
        "kernel": {relative: sha256_file(source) for relative, source in kernel_paths.items()},
        "device_tree": tree,
        "python_reader": _emmc_python_inputs(source_catalog_root),
    }
    return sha256_bytes(canonical_json_bytes(record))


def acquisition_recipe(
    config: dict[str, Any],
    *,
    source_root: Path,
    linux_source: Path,
    dtb: Path,
    source_catalog_root: Path | None = None,
) -> str:
    """Bind raw backup reuse to the reader, physical contract and effective resources."""
    if config.get("emmc") is not None:
        return _emmc_acquisition(
            config,
            source_root=source_root,
            source_catalog_root=source_root
            if source_catalog_root is None
            else source_catalog_root,
            linux_source=linux_source,
            dtb=dtb,
        )
    nand = config.get("nand")
    if nand is None:
        fail("NAND acquisition requires a declared reader")
    host_sources = (
        "scripts/fplinux_cli/runtime/nand_backup.py",
        "scripts/fplinux_cli/device_data/nand_geometry.py",
    )
    catalog_root = source_root if source_catalog_root is None else source_catalog_root
    platform = load_platform_module(
        platform_module_path(catalog_root, config["platform"], "linux")
    )
    try:
        tree = platform.nand_acquisition_tree(dtb)
    except DeviceTreeError as error:
        fail(f"NAND acquisition device tree is invalid: {error}")
    record = {
        "reader": {key: nand[key] for key in NAND_ACQUISITION_FIELDS if key in nand},
        "host": {relative: sha256_file(source_root / relative) for relative in host_sources},
        "kernel": {
            relative: sha256_file(linux_source / relative)
            for relative in platform.NAND_READER_SOURCES
        },
        "device_tree": tree,
    }
    return sha256_bytes(canonical_json_bytes(record))


def _emmc_python_inputs(root: Path) -> dict[str, Any]:
    """Bind saved-image extraction to its pinned originals and pure-package projection."""
    from fplinux_cli.build.host_tools.phone_data import preparation_sources  # noqa: PLC0415

    return {
        "sources": {
            source.id: {
                "version": source.version,
                "algorithm": source.algorithm,
                "checksum": source.checksum,
            }
            for source in preparation_sources(root)
        },
        "projection": sha256_file(root / "scripts/fplinux_cli/build/host_tools/phone_data.py"),
    }


def preparation_recipe(
    target: str,
    config: dict[str, Any],
    *,
    source_root: Path,
    bundle_root: Path | None = None,
) -> str:
    """Identify delivered preparation inputs before selecting the host-native ECC tool."""
    groups = config.get("device_data", {}).get("groups", {})
    if not groups:
        fail("phone-data preparation requires declared device-data groups")
    paths = preparation_source_files(target, config, root=source_root)
    sources = {
        relative: sha256_file(source if bundle_root is None else bundle_root / relative)
        for relative, source in paths.items()
    }
    generated_parser = fitted_parser(target, config, root=source_root)
    if generated_parser is not None:
        relative, contents = generated_parser
        sources[relative] = (
            sha256_bytes(contents) if bundle_root is None else sha256_file(bundle_root / relative)
        )
    record = {
        "target": target,
        "machine_compatible": config["identity"]["compatible"],
        "groups": groups,
        "audio_policy": config["audio_policy"],
        "nand": config.get("nand"),
        "emmc": config.get("emmc"),
        "required_groups": config.get("device_data", {}).get("required_groups", list(groups)),
        "sources": sources,
    }
    if config.get("emmc") is not None:
        record["python_reader"] = _emmc_python_inputs(source_root)
    return sha256_bytes(canonical_json_bytes(record))
