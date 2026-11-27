# SPDX-License-Identifier: GPL-2.0-only
"""Manifest component for an example platform with a distinct bootstrap backend."""

from __future__ import annotations

from typing import TYPE_CHECKING, Any

from fplinux_cli.manifests.platforms import validate_platform_runtime
from fplinux_cli.manifests.profiles import CardBoot
from fplinux_cli.manifests.values import exact_table, relative_value

if TYPE_CHECKING:
    from pathlib import Path

PLATFORM_OPTIONAL_FIELDS: set[str] = set()
TARGET_LINUX_FIELDS = {"config_fragment"}


def normalize_platform(config: dict[str, Any]) -> None:
    bootstrap = exact_table(
        config["bootstrap"],
        {"backend", "card_layout", "loader_source", "toolchain"},
        "example bootstrap",
    )
    relative_value(bootstrap["loader_source"], "example bootstrap loader_source")
    config["runtime"] = validate_platform_runtime(config["runtime"])


def normalize_target(config: dict[str, Any], _platform: dict[str, Any], _target_dir: Path) -> None:
    config["adapter"]["session_name"] += "-example"


def resolve_card_boot(
    _profile: str, board: dict[str, Any], platform: dict[str, Any], *, root: Path | None = None
) -> CardBoot:
    del root
    entry = board["bootstrap"]["layout"]["entry_load"]
    card = platform["bootstrap"]["card_layout"]
    return CardBoot(
        bootstrap={"kind": "example-card"},
        uboot={"kind": "example"},
        layout={
            "kernel_load": entry,
            "kernel_entry": entry,
            "fdt_load": board["bootstrap"]["layout"]["fdt_load"],
            "fdt_pad": card["fdt_pad"],
            "fdt_size": card["fdt_size"],
        },
        kernel_compression="none",
    )


def resolve_bootstrap(
    _target: str,
    board: dict[str, Any],
    platform: dict[str, Any],
    _profile: dict[str, Any],
) -> dict[str, Any]:
    return {"source": platform["loader_source"], "image": board["image"], "map": board["map"]}


def resolve_runtime(
    config: dict[str, Any],
    platform: dict[str, Any],
    *,
    system_card: bool,
    root: Path | None = None,
) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    del root
    return [], {
        "fdl1_load_address": config["loader"]["fdl1_load"],
        "assets": {"fdl1": "assets/example-card.bin" if system_card else "assets/example-ram.bin"},
        "adapter": {**platform["adapter"], **config["adapter"]},
    }
