# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001 -- loaded from the platform's build sources, not a package.
"""SC9820E manifest rules for source loaders, RAM and system-card boot."""

from __future__ import annotations

import re
from typing import TYPE_CHECKING, Any

from fplinux_cli.common import fail
from fplinux_cli.manifests.platforms import validate_card_layout, validate_platform_runtime
from fplinux_cli.manifests.profiles import CardBoot
from fplinux_cli.manifests.values import (
    basename_value,
    exact_table,
    integer_value,
    nonempty_string,
    relative_value,
)

if TYPE_CHECKING:
    from pathlib import Path

PLATFORM_OPTIONAL_FIELDS: set[str] = set()
TARGET_LINUX_FIELDS = {"config_fragment"}


def normalize_platform(config: dict[str, Any]) -> None:
    """Validate the shared loader toolchain, scratch layout and USB settings."""
    bootstrap = exact_table(
        config["bootstrap"], {"backend", "toolchain", "card_layout"}, "platform bootstrap"
    )
    if bootstrap["backend"] != "sc9820e":
        fail("platform bootstrap backend must be sc9820e")
    nonempty_string(bootstrap["toolchain"], "platform bootstrap toolchain")
    bootstrap["card_layout"] = validate_card_layout(
        bootstrap["card_layout"],
        {
            "fit_load",
            "fit_size",
            "fdt_size",
            "fdt_pad",
            "dma_load",
            "session_load",
            "initramfs_size",
        },
    )
    config["bootstrap"] = bootstrap
    config["runtime"] = validate_platform_runtime(config["runtime"])


def _boot_layout(value: object, memory: dict[str, Any]) -> dict[str, int]:
    """Validate ordered RAM payload arenas before their actual artifact sizes are known."""
    name = "target bootstrap layout"
    fields = {
        "entry_load",
        "entry_limit",
        "kernel_load",
        "kernel_stage",
        "kernel_stage_limit",
        "fdt_load",
        "initramfs_load",
        "stack",
    }
    layout = exact_table(value, fields, name)
    normalized = {
        field: integer_value(layout[field], f"{name} {field}", bounds=(0, 0xFFFFFFFF), alignment=4)
        for field in fields
    }
    if not (
        memory["base"]
        <= normalized["entry_load"]
        < normalized["entry_limit"]
        <= normalized["kernel_load"]
        < normalized["kernel_stage"]
        < normalized["kernel_stage_limit"]
        <= normalized["fdt_load"]
        < normalized["initramfs_load"]
        < normalized["stack"]
        < memory["base"] + memory["size"]
    ):
        fail(f"{name} entry, payload and stack ranges must be ordered inside Linux memory")
    return normalized


def _target_loader(value: object, target_dir: Path, memory: dict[str, Any]) -> dict[str, Any]:
    """Validate the board-owned RAM placement and source-built loader selection."""
    loader = exact_table(
        value,
        {
            "fdl1_load",
            "sml_load",
            "fdl2_load",
            "stack_guard_start",
            "stack_guard_end",
            "build",
        },
        "target loader",
    )
    for role in ("fdl1", "sml", "fdl2"):
        integer_value(
            loader[f"{role}_load"],
            f"target loader {role}_load",
            bounds=(0, 0xFFFFFFFF),
            alignment=4,
        )
    for field in ("stack_guard_start", "stack_guard_end"):
        integer_value(loader[field], f"target loader {field}", bounds=(0, 0xFFFFFFFF), alignment=4)
    if loader["stack_guard_start"] >= loader["stack_guard_end"]:
        fail("target loader stack guard must have increasing bounds")
    build = exact_table(
        loader["build"],
        {"source", "fdl1_source", "fdl2_source", "sml_source"},
        "target loader build",
    )
    source = relative_value(build["source"], "target loader build source")
    source_path = target_dir / source
    if source_path.is_symlink() or not source_path.is_dir():
        fail("target loader build source must name a regular source directory")
    for role in ("fdl1", "fdl2", "sml"):
        basename_value(build[f"{role}_source"], f"target loader build {role}_source")
    if not (
        memory["base"]
        <= loader["stack_guard_start"]
        < loader["stack_guard_end"]
        <= memory["base"] + memory["size"]
    ):
        fail("target loader stack guard must fit inside Linux memory")
    return loader


def _validate_emmc(value: object, *, nand: bool) -> None:
    from fplinux_cli.device_data.emmc import (  # noqa: PLC0415 -- selected storage source.
        validate_file_selections,
    )

    emmc = exact_table(value, {"raw_device", "files"}, "target emmc")
    if nand:
        fail("read-only eMMC is supported only by the sc9820e backend without NAND")
    raw_device = nonempty_string(emmc["raw_device"], "target emmc raw_device")
    if re.fullmatch(r"/dev/mmcblk[0-9]+", raw_device) is None:
        fail("target emmc raw_device must name one complete MMC block device")
    try:
        validate_file_selections(emmc["files"])
    except ValueError as error:
        fail(f"target emmc files: {error}")


def normalize_target(config: dict[str, Any], _platform: dict[str, Any], target_dir: Path) -> None:
    """Resolve board-owned RAM placement, loader builds and optional read-only eMMC."""
    if "emmc" in config:
        _validate_emmc(config["emmc"], nand="nand" in config)
    if "nand" in config:
        fail("sc9820e targets must not declare NAND")
    linux = config["linux"]
    relative_value(linux["config_fragment"], "target linux config_fragment")
    memory = linux["memory"]
    config["loader"] = _target_loader(config.get("loader"), target_dir, memory)
    bootstrap = exact_table(
        config["bootstrap"], {"image", "map", "record_prefix", "layout"}, "target bootstrap"
    )
    bootstrap["layout"] = _boot_layout(bootstrap["layout"], memory)
    config["bootstrap"] = bootstrap
    config["adapter"] = exact_table(
        config["adapter"], {"session_name", "boot_instructions"}, "target adapter"
    )
    if "microsd" in config:
        exact_table(config["microsd"], set(), "target microsd")


def _fdl2_card_layout(card: dict[str, int], boot: dict[str, int]) -> dict[str, int]:
    """Place FDL2's FIT and scratch arenas around the board's existing Linux payloads."""
    kernel_size = boot["kernel_stage_limit"] - boot["kernel_stage"]
    kernel_end = boot["kernel_load"] + kernel_size
    fit_end = card["fit_load"] + card["fit_size"]
    fdt_end = boot["fdt_load"] + card["fdt_size"]
    initramfs_end = boot["initramfs_load"] + card["initramfs_size"]
    if not (
        kernel_end
        <= boot["kernel_stage"]
        < boot["kernel_stage_limit"]
        <= card["fit_load"]
        < fit_end
        <= boot["fdt_load"]
        < fdt_end
        <= card["dma_load"]
        < card["session_load"]
        < boot["initramfs_load"]
        < initramfs_end
        <= boot["stack"]
    ):
        fail("SC9820E system-card payload and scratch ranges must be ordered inside Linux memory")
    return {
        **card,
        "kernel_load": boot["kernel_load"],
        "kernel_entry": boot["kernel_load"],
        "kernel_stage": boot["kernel_stage"],
        "kernel_size": kernel_size,
        "fdt_load": boot["fdt_load"],
        "initramfs_load": boot["initramfs_load"],
    }


def resolve_card_boot(
    _profile: str, config: dict[str, Any], platform: dict[str, Any], *, root: Path | None = None
) -> CardBoot:
    """Resolve the FDL2 card boot and its FIT placement around board arenas."""
    del root
    layout = _fdl2_card_layout(platform["bootstrap"]["card_layout"], config["bootstrap"]["layout"])
    return CardBoot(
        bootstrap={"kind": "uboot-fdl2"},
        uboot={"kind": "fdl2"},
        layout=layout,
        kernel_compression="gzip",
    )


def resolve_bootstrap(
    target: str,
    board: dict[str, Any],
    _platform: dict[str, Any],
    _profile: dict[str, Any],
) -> dict[str, Any]:
    """Keep the board's entry bootstrap and use the declared entry arena for either boot."""
    layout = board["layout"]
    return {
        "source": f"targets/{target}/bootstrap",
        "image": board["image"],
        "map": board["map"],
        "layout": layout,
        "load_address": layout["entry_load"],
        "payload_limit": layout["entry_limit"],
    }


def resolve_runtime(
    config: dict[str, Any],
    platform: dict[str, Any],
    *,
    system_card: bool,
    root: Path | None = None,
) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    """Describe the built loader assets and the USB adapter's handoff policy."""
    del root
    loader = config["loader"]
    adapter = {
        **platform["adapter"],
        **config["adapter"],
        "loader": {key: value for key, value in loader.items() if key != "build"},
    }
    if system_card:
        # The early USB device stays attached while FDL2 reads the system FIT.
        adapter.update(usb_release_wait_seconds=180, handoff_wait_seconds=180)
    return [], {
        "fdl1_load_address": loader["fdl1_load"],
        "assets": {role: f"assets/{role}.bin" for role in ("fdl1", "fdl2", "sml")},
        "adapter": adapter,
    }
