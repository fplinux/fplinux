# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001 -- loaded from the platform's build sources, not a package.
"""SC9820E Linux manifest selections."""

from __future__ import annotations

import struct
from typing import TYPE_CHECKING, Any

from fplinux_cli.build.device_tree import (
    DeviceTreeError,
    all_path_properties,
    parse_nul_string_list,
)
from fplinux_cli.common import fail

if TYPE_CHECKING:
    from collections.abc import Mapping
    from pathlib import Path

_BUS_PROPERTIES = {"#address-cells", "#size-cells", "ranges", "dma-ranges", "status"}
EMMC_READER_SOURCES = (
    "drivers/mmc/host/sdhci.c",
    "drivers/mmc/host/sdhci.h",
    "drivers/mmc/host/sdhci-pltfm.c",
    "drivers/mmc/host/sdhci-pltfm.h",
    "drivers/mmc/host/sdhci-sprd.c",
    "drivers/mmc/host/sdhci-sprd-emmc-ro.h",
    "drivers/clk/sprd/sc9820e-sdio-clock.c",
    "drivers/regulator/sc2721-regulator.c",
    "drivers/spi/spi-sprd-adi.c",
    "drivers/hwspinlock/sprd_hwspinlock.c",
    "block/partitions/efi.c",
)
EMMC_READER_DIRECTORIES = ("drivers/mmc/core", "include/linux/mmc", "fs/ext4")


def emmc_acquisition_tree(dtb: Path, raw_device: str) -> dict[str, dict[str, Any]]:
    """Retain the reader's effective buses, clocks and supplies with stable references."""
    nodes = all_path_properties(dtb)
    readers = [
        path
        for path, properties in nodes.items()
        if "compatible" in properties
        and "fplinux,sc9820e-emmc-ro"
        in parse_nul_string_list(properties["compatible"], f"{path} compatible")
    ]
    if len(readers) != 1:
        message = "eMMC acquisition requires exactly one compiled read-only reader node"
        raise DeviceTreeError(message)
    handles = {
        value: path
        for path, properties in nodes.items()
        for name, value in properties.items()
        if name in {"phandle", "linux,phandle"}
    }
    selected: dict[str, dict[str, Any]] = {}
    pending = [readers[0]]
    resource_paths = {readers[0]}

    def references(value: bytes, cells_property: str | None) -> list[dict[str, Any]]:
        if not value or len(value) % 4:
            message = "eMMC resource reference must contain complete cells"
            raise DeviceTreeError(message)
        cells = list(struct.unpack(f">{len(value) // 4}I", value))
        normalized = []
        while cells:
            handle = struct.pack(">I", cells.pop(0))
            provider = handles.get(handle)
            if provider is None:
                message = "eMMC resource does not identify a compiled provider"
                raise DeviceTreeError(message)
            count = 0
            if cells_property is not None:
                encoded = nodes[provider].get(cells_property, b"")
                if len(encoded) != 4:
                    raise DeviceTreeError(f"eMMC provider lacks {cells_property}: {provider}")
                count = struct.unpack(">I", encoded)[0]
            if len(cells) < count:
                message = "eMMC resource reference is truncated"
                raise DeviceTreeError(message)
            normalized.append({"provider": provider, "arguments": cells[:count]})
            del cells[:count]
            pending.append(provider)
            resource_paths.add(provider)
        return normalized

    while pending:
        path = pending.pop()
        if path in selected:
            continue
        properties = nodes[path]
        full_node = path in resource_paths or (path != "/" and "compatible" in properties)
        selected[path] = {}
        for name, value in properties.items():
            if name in {"phandle", "linux,phandle"}:
                continue
            if not full_node and name not in _BUS_PROPERTIES | {"interrupt-parent"}:
                continue
            if name in {"clocks", "hwlocks"}:
                cells_property = "#clock-cells" if name == "clocks" else "#hwlock-cells"
                selected[path][name] = references(value, cells_property)
            elif name.endswith("-supply") or "syscon" in name or name == "interrupt-parent":
                selected[path][name] = references(value, None)
            else:
                selected[path][name] = value.hex()
        if path != "/":
            pending.append(path.rpartition("/")[0] or "/")
    alias = f"mmc{raw_device.removeprefix('/dev/mmcblk')}"
    selected["/aliases"] = {alias: nodes.get("/aliases", {}).get(alias, b"").hex()}
    return selected


def linux_nand_policy(_nand: object, linux: Mapping[str, Any]) -> None:
    """Reject the read-only NAND selection unsupported by this platform."""
    if "nand_expected_id" in linux:
        fail("target linux nand_expected_id requires a declared UMS9117 SPI NAND reader")
