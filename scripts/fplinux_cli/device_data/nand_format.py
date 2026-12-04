# SPDX-License-Identifier: GPL-2.0-only
"""Physical layouts supported by the current SPI NAND format parsers."""

from __future__ import annotations

from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from .nand_geometry import NandGeometry

PAGE_MAIN_BYTES = 2048
PHYSICAL_PAGE_COUNT = 65536
PAGES_PER_BLOCK = 64
BLOCK_MAIN_BYTES = PAGE_MAIN_BYTES * PAGES_PER_BLOCK


def require_spi_dump_geometry(geometry: NandGeometry) -> None:
    """Require the physical layouts supported by SPI device-data parsers."""
    layout = (
        geometry.page_main_bytes,
        geometry.pages_per_block,
        geometry.pages_per_block * geometry.block_count,
    )
    if layout != (
        PAGE_MAIN_BYTES,
        PAGES_PER_BLOCK,
        PHYSICAL_PAGE_COUNT,
    ) or geometry.oob_bytes not in (64, 128):
        raise ValueError(
            f"unsupported NAND geometry: {geometry.page_main_bytes}-byte main pages, "
            f"{geometry.oob_bytes} OOB bytes, "
            f"{geometry.pages_per_block} pages per block, {geometry.block_count} blocks; "
            f"expected {PAGE_MAIN_BYTES}-byte main pages with 64 or 128 OOB bytes, "
            f"{PAGES_PER_BLOCK} pages per block and {PHYSICAL_PAGE_COUNT} pages"
        )
