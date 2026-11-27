# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001 -- loaded from the selected platform build sources, not a package.
"""Validate the UMS9117 external-root device-tree memory layout."""

from __future__ import annotations

import struct
from typing import TYPE_CHECKING

from fplinux_cli.build.device_tree import DeviceTreeError, exact_path_properties, parse_nul_string

if TYPE_CHECKING:
    from collections.abc import Mapping
    from pathlib import Path


def _u32_pair(value: bytes, name: str) -> tuple[int, int]:
    """Decode exactly one 32-bit address/size pair from a compiled property."""
    if len(value) != 8:
        raise DeviceTreeError(f"{name} is not one 32-bit address/size pair")
    return struct.unpack(">II", value)


def _layout_u32(layout: Mapping[str, int], field: str) -> int:
    """Read one already-normalized profile layout value defensively."""
    try:
        value = layout[field]
    except KeyError as error:
        raise DeviceTreeError(f"profile layout lacks {field}") from error
    if type(value) is not int or not 0 <= value <= 0xFFFFFFFF:
        raise DeviceTreeError(f"profile layout {field} is not a 32-bit integer")
    return value


def verify_profile_dtb_layout(
    tree: bytes | Path,
    layout: Mapping[str, int],
    linux_memory: Mapping[str, int],
) -> None:
    """Verify Linux RAM, the fixed FDT arena and the bootstrap display reservation."""
    ram_base = _layout_u32(layout, "ram_base")
    fdt_load = _layout_u32(layout, "fdt_load")
    fdt_limit = _layout_u32(layout, "fdt_size")
    fdt_pad_bytes = _layout_u32(layout, "fdt_pad")
    framebuffer = _layout_u32(layout, "framebuffer")
    framebuffer_size = _layout_u32(layout, "framebuffer_size")
    ram_size = _layout_u32(layout, "ram_size")
    linux_base = _layout_u32(linux_memory, "base")
    linux_size = _layout_u32(linux_memory, "size")
    if fdt_load % 0x1000:
        message = "profile DTB fixed FDT address is not page-aligned"
        raise DeviceTreeError(message)
    if fdt_load < ram_base or fdt_load + fdt_limit > framebuffer:
        message = "profile DTB fixed FDT arena does not precede the framebuffer"
        raise DeviceTreeError(message)
    if framebuffer + framebuffer_size != ram_base + ram_size:
        message = "profile DTB framebuffer does not end at the RAM boundary"
        raise DeviceTreeError(message)
    if not ram_base <= linux_base < linux_base + linux_size <= fdt_load:
        message = "profile DTB Linux memory overlaps reserved RAM or the fixed FDT arena"
        raise DeviceTreeError(message)

    memory_path = f"/memory@{linux_base:x}"
    reserved_path = f"/reserved-memory/framebuffer@{framebuffer:x}"
    if isinstance(tree, bytes):
        tree_bytes = tree
    else:
        try:
            tree_bytes = tree.read_bytes()
        except OSError as error:
            raise DeviceTreeError(f"cannot read compiled DTB {tree}: {error}") from error
    properties = exact_path_properties(tree_bytes, (memory_path, reserved_path))
    memory = properties[memory_path]
    if parse_nul_string(memory.get("device_type", b""), f"{memory_path} device_type") != "memory":
        message = "profile DTB memory node is not memory"
        raise DeviceTreeError(message)
    memory_base, memory_size = _u32_pair(memory.get("reg", b""), f"{memory_path} reg")
    if (memory_base, memory_size) != (linux_base, linux_size):
        message = "profile DTB memory range differs from the target Linux range"
        raise DeviceTreeError(message)

    if len(tree_bytes) + fdt_pad_bytes > fdt_limit:
        message = "profile DTB plus U-Boot padding exceeds the fixed FDT arena"
        raise DeviceTreeError(message)

    # The bootstrap scanout remains reserved while Linux allocates its own DMA buffers.
    reserved = properties[reserved_path]
    reserved_base, reserved_size = _u32_pair(reserved.get("reg", b""), f"{reserved_path} reg")
    if (reserved_base, reserved_size) != (framebuffer, framebuffer_size):
        message = "profile DTB framebuffer reservation differs from the layout"
        raise DeviceTreeError(message)
    if reserved.get("no-map") != b"":
        message = "profile DTB framebuffer reservation must be no-map"
        raise DeviceTreeError(message)
