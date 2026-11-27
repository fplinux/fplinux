# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001 -- loaded from the platform's build sources, not a package.
"""UMS9117 manifest rules for RAM and system-card boot."""

from __future__ import annotations

import re
import tomllib
from typing import TYPE_CHECKING, Any

from fplinux_cli import common
from fplinux_cli.common import fail
from fplinux_cli.manifests.assets import asset_bundle_paths, load_asset_sources
from fplinux_cli.manifests.paths import platform_asset_lock_path
from fplinux_cli.manifests.platforms import validate_card_layout, validate_platform_runtime
from fplinux_cli.manifests.profiles import CardBoot
from fplinux_cli.manifests.source_catalog import resolve_source
from fplinux_cli.manifests.values import (
    GIT_COMMIT,
    exact_table,
    integer_value,
    kconfig_line_array,
    nonempty_string,
    path_array,
    path_steps,
    relative_value,
    sha256_value,
    string_array,
)

if TYPE_CHECKING:
    from pathlib import Path

PLATFORM_OPTIONAL_FIELDS = {"uboot"}
TARGET_LINUX_FIELDS: set[str] = set()


def _boot_layout(value: object, name: str) -> dict[str, int]:
    """Validate the volatile Linux handoff layout selected by the platform or board."""
    fields = {
        "ram_base",
        "ram_size",
        "timer_hz",
        "kernel_load",
        "kernel_entry",
        "kernel_size",
        "fdt_load",
        "fdt_size",
        "framebuffer",
        "framebuffer_size",
    }
    layout = exact_table(value, fields, name)
    normalized = {
        field: integer_value(
            layout[field],
            f"{name} {field}",
            bounds=(0, 0xFFFFFFFF),
            alignment=1 if field == "timer_hz" else (4 if field == "kernel_entry" else 0x1000),
        )
        for field in fields
    }
    ram_end = normalized["ram_base"] + normalized["ram_size"]
    kernel_end = normalized["kernel_load"] + normalized["kernel_size"]
    fdt_end = normalized["fdt_load"] + normalized["fdt_size"]
    framebuffer_end = normalized["framebuffer"] + normalized["framebuffer_size"]
    if ram_end > 0x100000000:
        fail(f"{name} RAM range exceeds the 32-bit address space")
    if not 1 <= normalized["timer_hz"] <= 1000000:
        fail(f"{name} timer_hz is outside the supported range")
    if not (
        normalized["kernel_load"]
        <= normalized["kernel_entry"]
        < kernel_end
        <= normalized["fdt_load"]
    ):
        fail(f"{name} kernel entry or DTB boundary is inconsistent")
    if fdt_end > normalized["framebuffer"] or framebuffer_end != ram_end:
        fail(f"{name} DTB/framebuffer ranges are inconsistent")
    return normalized


def _platform_bootstrap(value: object) -> dict[str, Any]:
    """Validate the platform recipe and both of its RAM placement contracts."""
    bootstrap = exact_table(
        value,
        {
            "backend",
            "vendor_source_lock",
            "archive_prefix",
            "ram_source",
            "stage0_source",
            "source_destination",
            "vendor_destination",
            "output_destination",
            "pack_reloc",
            "safety_target",
            "build_targets",
            "patches",
            "files",
            "shared_copies",
            "lcd_config_destination",
            "kernel_destination",
            "load_address",
            "payload_limit",
            "layout",
            "card_layout",
            "toolchain",
            "lto",
        },
        "platform bootstrap",
    )
    if bootstrap["backend"] != "ums9117":
        fail("platform bootstrap backend must be ums9117")
    for key in ("vendor_source_lock", "archive_prefix", "safety_target"):
        nonempty_string(bootstrap[key], f"platform bootstrap {key}")
    for key in (
        "ram_source",
        "stage0_source",
        "source_destination",
        "vendor_destination",
        "output_destination",
        "pack_reloc",
        "lcd_config_destination",
        "kernel_destination",
    ):
        relative_value(bootstrap[key], f"platform bootstrap {key}")
    string_array(bootstrap["build_targets"], "platform bootstrap build_targets")
    path_array(bootstrap["patches"], "platform bootstrap patches", allow_empty=True)
    path_array(bootstrap["files"], "platform bootstrap files")
    path_steps(bootstrap["shared_copies"], "platform bootstrap shared_copies")
    integer_value(
        bootstrap["load_address"],
        "platform bootstrap load_address",
        bounds=(0, 0xFFFFFFFF),
        alignment=4,
    )
    integer_value(
        bootstrap["payload_limit"],
        "platform bootstrap payload_limit",
        bounds=(1, 0x100000000),
        alignment=4,
    )
    bootstrap["layout"] = _boot_layout(bootstrap["layout"], "platform bootstrap layout")
    bootstrap["card_layout"] = validate_card_layout(
        bootstrap["card_layout"],
        {
            "resident_start",
            "resident_limit",
            "uboot_load",
            "uboot_size",
            "uboot_stack",
            "fit_load",
            "fit_size",
            "fdt_pad",
        },
    )
    nonempty_string(bootstrap["toolchain"], "platform bootstrap toolchain")
    integer_value(bootstrap["lto"], "platform bootstrap lto", bounds=(0, 1))
    return bootstrap


def _validate_uboot(value: object) -> None:
    uboot = exact_table(
        value,
        {"source", "archive_prefix", "defconfig", "patches", "required_config", "copies"},
        "platform uboot",
    )
    for key in ("source", "archive_prefix", "defconfig"):
        relative_value(uboot[key], f"platform uboot {key}")
    path_array(uboot["patches"], "platform uboot patches", allow_empty=True)
    kconfig_line_array(uboot["required_config"], "platform uboot required_config")
    path_steps(uboot["copies"], "platform uboot copies")


def normalize_platform(config: dict[str, Any]) -> None:
    """Validate the declarations consumed by the bootstrap and host adapter."""
    if "uboot" in config:
        _validate_uboot(config["uboot"])
    config["bootstrap"] = _platform_bootstrap(config["bootstrap"])
    runtime = validate_platform_runtime(
        config["runtime"],
        runtime_fields={"fdl1_load_address"},
        adapter_fields={"brightness", "rotation"},
    )
    integer_value(
        runtime["fdl1_load_address"],
        "platform runtime fdl1_load_address",
        bounds=(0, 0xFFFFFFFF),
        alignment=4,
    )
    adapter = runtime["adapter"]
    integer_value(adapter["brightness"], "platform adapter brightness", bounds=(0, 100))
    integer_value(adapter["rotation"], "platform adapter rotation", bounds=(0, 270))
    if adapter["rotation"] not in {0, 90, 180, 270}:
        fail("platform adapter rotation must be 0, 90, 180 or 270")
    config["runtime"] = runtime


def _target_bootstrap(value: object) -> dict[str, Any]:
    fields = {"image", "map", "record_prefix", "dtb_destination"}
    if isinstance(value, dict):
        fields.update({"lcd_config", "layout"} & value.keys())
    bootstrap = exact_table(value, fields, "target bootstrap")
    if "layout" in bootstrap:
        bootstrap["layout"] = _boot_layout(bootstrap["layout"], "target bootstrap layout")
    relative_value(bootstrap["dtb_destination"], "target bootstrap dtb_destination")
    bootstrap["lcd_config"] = (
        relative_value(bootstrap["lcd_config"], "target bootstrap lcd_config")
        if "lcd_config" in bootstrap
        else None
    )
    return bootstrap


def _target_adapter(value: object, display: dict[str, Any]) -> dict[str, Any]:
    fields = {"session_name", "boot_instructions"}
    display_fields = {"spi_mode", "backlight_channels", "backlight_level"}
    has_display = isinstance(value, dict) and not display_fields.isdisjoint(value)
    if isinstance(value, dict) and "exec_distance" in value:
        fields.add("exec_distance")
    if has_display:
        fields.update(display_fields)
    adapter = exact_table(value, fields, "target adapter")
    adapter["exec_distance"] = integer_value(
        adapter.get("exec_distance", 0), "target adapter exec_distance", bounds=(0, 0xFFFF)
    )
    # Without these settings the RAM loader runs headless.
    if has_display:
        integer_value(adapter["spi_mode"], "target adapter spi_mode", bounds=(0, 3))
        if display["panel"] is None:
            fail("target adapter display settings require a panel")
        nonempty_string(adapter["backlight_channels"], "target adapter backlight_channels")
        integer_value(
            adapter["backlight_level"], "target adapter backlight_level", bounds=(0, 0x3F)
        )
    return adapter


def normalize_target(config: dict[str, Any], platform: dict[str, Any], _target_dir: Path) -> None:
    """Resolve the board's bootstrap, loader display choices and physical RAM limits."""
    if "display_brightness" in config:
        fail("UMS9117 brightness policy belongs in the board display device tree")
    if "emmc" in config:
        fail("read-only eMMC is supported only by the sc9820e backend without NAND")
    if "loader" in config:
        fail("target loader is only supported by the sc9820e bootstrap backend")
    bootstrap = _target_bootstrap(config["bootstrap"])
    config["bootstrap"] = bootstrap
    config["adapter"] = _target_adapter(config["adapter"], config["display"])
    if "microsd" in config:
        exact_table(config["microsd"], {"bootstrap"}, "target microsd")
    physical = bootstrap.get("layout", platform["bootstrap"]["layout"])
    memory = config["linux"]["memory"]
    if not (
        physical["ram_base"]
        <= memory["base"]
        < memory["base"] + memory["size"]
        <= physical["ram_base"] + physical["ram_size"]
    ):
        fail("target Linux memory must fit inside physical RAM")


def _uboot_lock(profile: str, relative: str, *, root: Path) -> dict[str, str]:
    """Load the immutable U-Boot source lock declared by the platform."""
    path = root / relative
    if path.is_symlink() or not path.is_file():
        fail(f"U-Boot source lock is missing or invalid: {path}")
    try:
        with path.open("rb") as stream:
            raw = tomllib.load(stream)
    except (OSError, tomllib.TOMLDecodeError) as error:
        fail(f"profile {profile} U-Boot lock is invalid: {path}: {error}")
    lock = exact_table(
        raw, {"source", "repository", "tag", "commit", "license"}, f"profile {profile} U-Boot lock"
    )
    normalized = {
        key: nonempty_string(lock[key], f"profile {profile} U-Boot lock {key}") for key in lock
    }
    source = resolve_source(root, normalized.pop("source"))
    normalized.update(
        version=source.version,
        archive_url=source.url,
        archive_sha256=source.checksum,
        destination=source.destination,
        source_id=source.id,
    )
    if re.fullmatch(r"[0-9]{4}\.[0-9]{2}", normalized["version"]) is None:
        fail(f"profile {profile} U-Boot version must use YYYY.MM syntax")
    if not normalized["repository"].startswith("https://"):
        fail(f"profile {profile} U-Boot repository must use HTTPS")
    if not normalized["archive_url"].startswith("https://"):
        fail(f"profile {profile} U-Boot archive_url must use HTTPS")
    if GIT_COMMIT.fullmatch(normalized["commit"]) is None:
        fail(f"profile {profile} U-Boot commit must be 40 lowercase hex digits")
    sha256_value(normalized["archive_sha256"], f"profile {profile} U-Boot archive")
    if normalized["tag"] != f"v{normalized['version']}":
        fail(f"profile {profile} U-Boot tag must match its version")
    return normalized


def _full_uboot(profile: str, platform: dict[str, Any], *, root: Path) -> dict[str, Any]:
    """Resolve the standalone U-Boot built for the resident bootstrap."""
    base = platform.get("uboot")
    if base is None:
        fail(f"profile {profile} requires platform U-Boot sources")
    for relative in [base["defconfig"], *base["patches"]]:
        path = root / relative
        if path.is_symlink() or not path.is_file():
            fail(f"U-Boot source is missing or invalid: {path}")
    for step in base["copies"]:
        path = root / step["source"]
        if path.is_symlink() or not path.is_file():
            fail(f"U-Boot copy source is missing or invalid: {path}")
    return {"kind": "full", **base, "lock": _uboot_lock(profile, base["source"], root=root)}


def _stage0_bootstrap(value: object, source: str, *, root: Path) -> dict[str, str]:
    """Resolve the resident bootstrap source and board outputs."""
    bootstrap = exact_table(value, {"image", "map"}, "target microsd bootstrap")
    source_path = root / source
    if source_path.is_symlink() or not source_path.is_dir():
        fail(f"platform microSD bootstrap source is missing or invalid: {source_path}")
    return {
        "kind": "uboot-stage0",
        "source": source,
        "image": relative_value(bootstrap["image"], "target microsd bootstrap image"),
        "map": relative_value(bootstrap["map"], "target microsd bootstrap map"),
    }


def _stage0_card_layout(normalized: dict[str, int]) -> dict[str, int]:
    """Check the resident stage and fitted payloads against the resolved RAM layout."""
    name = "UMS9117 system-card layout"
    kernel_end = normalized["kernel_load"] + normalized["kernel_size"]
    fit_end = normalized["fit_load"] + normalized["fit_size"]
    if not (
        normalized["ram_base"]
        <= normalized["resident_start"]
        < normalized["uboot_stack"]
        < normalized["resident_limit"]
        == normalized["uboot_load"]
    ):
        fail(f"{name} resident stage, stack and U-Boot load are inconsistent")
    if normalized["uboot_load"] + normalized["uboot_size"] > normalized["kernel_load"]:
        fail(f"{name} U-Boot binary arena overlaps the kernel arena")
    if kernel_end != normalized["fit_load"]:
        fail(f"{name} FIT arena must start at the kernel arena boundary")
    if fit_end != normalized["fdt_load"]:
        fail(f"{name} FIT arena must end at the fixed DTB address")
    return normalized


def resolve_card_boot(
    profile: str, config: dict[str, Any], platform: dict[str, Any], *, root: Path | None = None
) -> CardBoot:
    """Resolve the resident stage, standalone U-Boot and its FIT arenas."""
    bootstrap = platform["bootstrap"]
    source_root = common.ROOT if root is None else root
    stage0 = _stage0_bootstrap(
        config["microsd"]["bootstrap"], bootstrap["stage0_source"], root=source_root
    )
    uboot = _full_uboot(profile, platform, root=source_root)
    boot_layout = config["bootstrap"].get("layout", bootstrap["layout"])
    layout = _stage0_card_layout({**boot_layout, **bootstrap["card_layout"]})
    return CardBoot(bootstrap=stage0, uboot=uboot, layout=layout, kernel_compression="none")


def resolve_bootstrap(
    _target: str,
    board: dict[str, Any],
    platform: dict[str, Any],
    profile: dict[str, Any],
) -> dict[str, Any]:
    """Select the RAM bootstrap or the resident stage with its own outputs and bounds."""
    stage0 = profile["bootstrap"]
    if stage0["kind"] == "uboot-stage0":
        layout = profile["layout"]
        if layout["resident_start"] != platform["load_address"]:
            fail("resident stage must start at the platform load address")
        source = stage0["source"]
        image = stage0["image"]
        linker_map = stage0["map"]
        load_address = layout["resident_start"]
        payload_limit = layout["resident_limit"]
    else:
        layout = board.get("layout", platform["layout"])
        source = platform["ram_source"]
        image = board["image"]
        linker_map = board["map"]
        load_address = platform["load_address"]
        payload_limit = platform["payload_limit"]
    return {
        "source": source,
        "image": image,
        "map": linker_map,
        "layout": layout,
        "load_address": load_address,
        "payload_limit": payload_limit,
        "lcd_config": board["lcd_config"],
        "kernel_destination": platform["kernel_destination"],
        "dtb_destination": board["dtb_destination"],
        "lto": platform["lto"],
    }


def resolve_runtime(
    config: dict[str, Any],
    platform: dict[str, Any],
    *,
    system_card: bool,
    root: Path | None = None,
) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    """Select prebuilt USB loader inputs and combine platform and board adapter options."""
    assets = load_asset_sources(
        platform_asset_lock_path(config["platform"], root=root),
        source_root=root,
        include_warm_fdl1=not system_card,
    )
    adapter = {**platform["adapter"], **config["adapter"]}
    if "spi_mode" in adapter:
        adapter["lcd_id"] = config["display"]["panel"]["id"]
    return assets, {
        "fdl1_load_address": platform["fdl1_load_address"],
        "assets": asset_bundle_paths(assets),
        "adapter": adapter,
    }
