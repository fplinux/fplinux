# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001 -- loaded as a platform build component.
"""Validate the UMS9117 DHTB image, embedded payloads and resident session slot."""

from __future__ import annotations

import struct
from typing import TYPE_CHECKING

from fplinux_cli.build.bootstrap.verify import (
    RAM_SESSION_ALIGNMENT,
    RAM_SESSION_BYTES,
    verify_forbidden_dtb_markers,
    verify_session_dtb,
)
from fplinux_cli.common import fail, sha256_bytes

if TYPE_CHECKING:
    from pathlib import Path

    from fplinux_cli.build.storage.uboot import UbootBuild


def _verify_dhtb_image(  # noqa: PLR0913 -- image bounds and diagnostic contexts stay explicit.
    image: bytes,
    *,
    load_address: int,
    payload_limit: int,
    output_name: str,
    declared_name: str,
    limit_name: str,
) -> None:
    """Validate the shared UMS image envelope before reading embedded payloads."""
    if image[:4] != b"DHTB" or len(image) < 0x200:
        fail(f"{output_name} does not have a complete DHTB header")
    declared = struct.unpack_from("<I", image, 0x30)[0]
    if declared + 0x200 > len(image):
        fail(f"{declared_name} declared size exceeds the RAM image")
    if load_address + len(image) >= payload_limit:
        fail(f"{limit_name} reaches its declared payload limit")


def _verify_session_slot(  # noqa: PLR0913 -- slot bounds and diagnostic contexts stay explicit.
    image: bytes,
    symbols: dict[str, int],
    *,
    load_address: int,
    preceding_end: int,
    slot_name: str,
    preceding_name: str,
    bounds_error: str,
) -> dict[str, int | str]:
    """Describe one aligned, bounded and untouched session slot after its payload."""
    session_start = symbols["fplinux_session_start"]
    session_end = symbols["fplinux_session_end"]
    expected_start = (preceding_end + RAM_SESSION_ALIGNMENT - 1) & -RAM_SESSION_ALIGNMENT
    if session_start != expected_start or session_start % RAM_SESSION_ALIGNMENT:
        fail(f"{slot_name} slot does not immediately follow {preceding_name}")
    if session_end - session_start != RAM_SESSION_BYTES:
        fail(f"{slot_name} slot does not have its exact ABI size")
    if not load_address <= session_start < session_end <= load_address + len(image):
        fail(bounds_error)
    offset = session_start - load_address
    template = image[offset : offset + RAM_SESSION_BYTES]
    if template != bytes(RAM_SESSION_BYTES):
        fail(f"canonical {slot_name} slot is not all zero")
    return {
        "offset": offset,
        "bytes": RAM_SESSION_BYTES,
        "template_sha256": sha256_bytes(template),
    }


def verify_images(  # noqa: PLR0913 -- artifacts and target limits stay explicit.
    ramboot: Path,
    *,
    zimage: Path,
    dtb: Path,
    initramfs: Path,
    map_file: Path,
    load_address: int,
    payload_limit: int,
    forbidden_markers: list[str],
) -> dict[str, int | str]:
    """Enforce the UMS9117 RAM-only bootstrap image contract."""
    image = ramboot.read_bytes()
    kernel = zimage.read_bytes()
    tree = dtb.read_bytes()
    root = initramfs.read_bytes()
    _verify_dhtb_image(
        image,
        load_address=load_address,
        payload_limit=payload_limit,
        output_name="bootstrap output",
        declared_name="DHTB",
        limit_name="RAM image",
    )
    if len(kernel) < 0x28 or kernel[0x24:0x28] != b"\x18\x28\x6f\x01":
        fail("zImage has invalid ARM magic")
    if tree[:4] != b"\xd0\x0d\xfe\xed":
        fail("target DTB has invalid FDT magic")
    if root[:6] != b"070701" or len(root) % 4:
        fail("RAM root must be a four-byte-aligned newc archive")
    verify_forbidden_dtb_markers(tree, forbidden_markers)

    symbols = _bootstrap_map_symbols(map_file)
    required = {
        "__image_start",
        "linux_zimage_start",
        "linux_zimage_end",
        "linux_dtb_start",
        "linux_dtb_end",
        "fplinux_session_start",
        "fplinux_session_end",
        "linux_initramfs_start",
        "linux_initramfs_end",
        "FPLINUX_BOOTSTRAP_STORAGE_DISABLED",
    }
    missing = sorted(required - symbols.keys())
    if missing:
        fail(f"bootstrap map lacks symbols: {', '.join(missing)}")
    if symbols["FPLINUX_BOOTSTRAP_STORAGE_DISABLED"] != 1:
        fail("bootstrap storage-disabled link marker is not one")
    if symbols["__image_start"] != load_address:
        fail("bootstrap map image start differs from target load_address")

    zimage_start = symbols["linux_zimage_start"]
    zimage_end = symbols["linux_zimage_end"]
    dtb_start = symbols["linux_dtb_start"]
    dtb_end = symbols["linux_dtb_end"]
    for name, start, end in (
        ("zImage", zimage_start, zimage_end),
        ("DTB", dtb_start, dtb_end),
    ):
        if not load_address <= start <= end <= load_address + len(image):
            fail(f"embedded {name} range lies outside the RAM image")
    if zimage_end - zimage_start != len(kernel):
        fail("embedded zImage size differs from the built zImage")
    if dtb_end - dtb_start != len(tree):
        fail("embedded DTB size differs from the built DTB")
    if image[zimage_start - load_address : zimage_end - load_address] != kernel:
        fail("embedded zImage bytes differ from the built zImage")
    if image[dtb_start - load_address : dtb_end - load_address] != tree:
        fail("embedded DTB bytes differ from the built DTB")

    descriptor = _verify_session_slot(
        image,
        symbols,
        load_address=load_address,
        preceding_end=dtb_end,
        slot_name="RAM-session",
        preceding_name="the aligned embedded DTB",
        bounds_error="RAM-session slot lies outside the RAM image",
    )
    verify_session_dtb(tree)
    root_start = symbols["linux_initramfs_start"]
    root_end = symbols["linux_initramfs_end"]
    if not symbols["fplinux_session_end"] <= root_start < root_end <= load_address + len(image):
        fail("embedded initramfs range lies outside the RAM payload")
    if image[root_start - load_address : root_end - load_address] != root:
        fail("embedded initramfs differs from the built RAM root")
    return descriptor


def _bootstrap_map_symbols(map_file: Path) -> dict[str, int]:
    symbols: dict[str, int] = {}
    for line in map_file.read_text().splitlines():
        fields = line.split()
        if len(fields) < 3:
            continue
        try:
            symbols[fields[2]] = int(fields[0], 16)
        except ValueError:
            continue
    return symbols


def verify_sd_stage0_image(  # noqa: PLR0913 -- artifacts and target limits stay explicit.
    ramboot: Path,
    uboot: UbootBuild,
    *,
    map_file: Path,
    load_address: int,
    payload_limit: int,
    layout: dict[str, int],
) -> dict[str, int | str]:
    """Verify the resident stage0, embedded U-Boot and session slot."""
    image = ramboot.read_bytes()
    binary = uboot.binary.read_bytes()
    _verify_dhtb_image(
        image,
        load_address=load_address,
        payload_limit=payload_limit,
        output_name="U-Boot stage0 output",
        declared_name="U-Boot stage0 DHTB",
        limit_name="U-Boot stage0",
    )

    symbols = _bootstrap_map_symbols(map_file)
    required = {
        "__image_start",
        "__bss_end",
        "uboot_payload_start",
        "uboot_payload_end",
        "fplinux_session_start",
        "fplinux_session_end",
        "stage0_ops",
        "uboot_handoff",
        "FPLINUX_BOOTSTRAP_STORAGE_DISABLED",
    }
    missing = sorted(required - symbols.keys())
    if missing:
        fail(f"U-Boot stage0 map lacks symbols: {', '.join(missing)}")
    if symbols["FPLINUX_BOOTSTRAP_STORAGE_DISABLED"] != 1:
        fail("U-Boot stage0 storage-disabled marker is not one")
    if symbols["__image_start"] != load_address:
        fail("U-Boot stage0 map image start differs from target load_address")
    if symbols["__bss_end"] > layout["uboot_stack"]:
        fail("resident U-Boot stage0 overlaps the full U-Boot stack")

    uboot_start = symbols["uboot_payload_start"]
    uboot_end = symbols["uboot_payload_end"]
    if not load_address <= uboot_start < uboot_end <= load_address + len(image):
        fail("embedded full U-Boot range lies outside stage0")
    if uboot_end - uboot_start != len(binary):
        fail("embedded full U-Boot size differs from its verified binary")
    if image[uboot_start - load_address : uboot_end - load_address] != binary:
        fail("embedded full U-Boot bytes differ from its verified binary")

    descriptor = _verify_session_slot(
        image,
        symbols,
        load_address=load_address,
        preceding_end=uboot_end,
        slot_name="stage0 session",
        preceding_name="embedded U-Boot",
        bounds_error="canonical stage0 session slot is not all zero",
    )
    for name in ("stage0_ops", "uboot_handoff"):
        if not load_address <= symbols[name] < symbols["__bss_end"]:
            fail(f"resident {name} lies outside the stage0 image")
    return descriptor
