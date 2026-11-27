# SPDX-License-Identifier: GPL-2.0-only
"""Resolve shared boot policy against board-owned inputs."""

from __future__ import annotations

import tomllib
from dataclasses import dataclass
from typing import TYPE_CHECKING, Any

from fplinux_cli.common import fail
from fplinux_cli.manifests.paths import profile_manifest_path
from fplinux_cli.manifests.values import (
    UUID,
    basename_value,
    exact_table,
    integer_value,
    nonempty_string,
    package_array,
)

if TYPE_CHECKING:
    from pathlib import Path
    from types import ModuleType


@dataclass(frozen=True)
class CardBoot:
    """Platform-owned boot components and placement for the common system card."""

    bootstrap: dict[str, str]
    uboot: dict[str, Any]
    layout: dict[str, int]
    kernel_compression: str


def _profile_linux_root(value: object, name: str) -> dict[str, Any]:
    """Validate the root filesystem contract consumed by one profile kernel."""
    if not isinstance(value, dict):
        fail(f"{name} must be a table")
    kind = value.get("kind")
    if kind == "initramfs":
        exact_table(value, {"kind"}, name)
        return {"kind": "initramfs"}
    if kind != "external":
        fail(f"{name} kind must be initramfs or external")
    root = exact_table(value, {"kind", "filesystem", "wait_seconds"}, name)
    if root.get("filesystem") != "ext4":
        fail(f"{name} filesystem must be ext4")
    wait_seconds = integer_value(
        root.get("wait_seconds"),
        f"{name} wait_seconds",
        bounds=(1, 60),
    )
    return {
        "kind": "external",
        "filesystem": "ext4",
        "wait_seconds": wait_seconds,
    }


def _profile_fit(
    value: object, name: str, layout: dict[str, int] | None, *, kernel_compression: str
) -> dict[str, Any]:
    """Validate one native FIT image contract."""
    if not isinstance(value, dict):
        fail(f"{name} must be a table")
    kind = value.get("kind")
    if kind == "none":
        exact_table(value, {"kind"}, name)
        if layout is not None:
            fail(f"{name} system-card boot requires SHA-256 FIT")
        return {"kind": "none"}
    if kind != "sha256":
        fail(f"{name} kind must be none or sha256")
    if layout is None:
        fail(f"{name} SHA-256 FIT requires a boot layout")
    if layout["fdt_pad"] >= layout["fdt_size"]:
        fail(f"{name} FDT padding must fit inside the DTB arena")
    fit = exact_table(
        value,
        {"kind", "filename"},
        name,
    )
    return {
        "kind": "sha256",
        "filename": basename_value(fit.get("filename"), f"{name} filename"),
        "kernel_compression": kernel_compression,
        "kernel_load": layout["kernel_load"],
        "kernel_entry": layout["kernel_entry"],
        "fdt_load": layout["fdt_load"],
    }


def _profile_storage(value: object, name: str) -> dict[str, Any]:
    """Validate one fixed MBR/FAT/ext4 removable-media layout."""
    storage = exact_table(
        value,
        {
            "filename",
            "disk_signature",
            "boot_partition",
            "boot_offset",
            "boot_size",
            "boot_label",
            "root_partition",
            "root_offset",
            "root_size",
            "root_filename",
            "root_label",
            "root_uuid",
            "block_size",
            "inode_size",
        },
        name,
    )
    disk_signature = integer_value(
        storage.get("disk_signature"), f"{name} disk_signature", bounds=(1, 0xFFFFFFFF)
    )
    boot_partition = integer_value(
        storage.get("boot_partition"), f"{name} boot_partition", bounds=(1, 4)
    )
    root_partition = integer_value(
        storage.get("root_partition"), f"{name} root_partition", bounds=(1, 4)
    )
    if (boot_partition, root_partition) != (1, 2):
        fail(f"{name} must use boot partition 1 followed by root partition 2")
    boot_offset = integer_value(
        storage.get("boot_offset"),
        f"{name} boot_offset",
        bounds=(1024 * 1024, 0xFFFFFFFF),
        alignment=1024 * 1024,
    )
    boot_size = integer_value(
        storage.get("boot_size"),
        f"{name} boot_size",
        bounds=(16 * 1024 * 1024, 4 * 1024 * 1024 * 1024),
        alignment=1024 * 1024,
    )
    root_offset = integer_value(
        storage.get("root_offset"),
        f"{name} root_offset",
        bounds=(1024 * 1024, 0xFFFFFFFF),
        alignment=1024 * 1024,
    )
    if root_offset != boot_offset + boot_size:
        fail(f"{name} root partition must immediately follow the boot partition")
    root_size = integer_value(
        storage.get("root_size"),
        f"{name} root_size",
        bounds=(16 * 1024 * 1024, 4 * 1024 * 1024 * 1024),
        alignment=1024 * 1024,
    )
    if root_offset + root_size > 0x100000000:
        fail(f"{name} initial system image exceeds 4 GiB")
    boot_label = nonempty_string(storage.get("boot_label"), f"{name} boot_label")
    if len(boot_label) > 11 or not boot_label.isascii():
        fail(f"{name} boot_label must be at most 11 ASCII characters")
    root_label = nonempty_string(storage.get("root_label"), f"{name} root_label")
    if len(root_label) > 16 or not root_label.isascii():
        fail(f"{name} root_label must be at most 16 ASCII characters")
    filesystem_uuid = nonempty_string(storage.get("root_uuid"), f"{name} root_uuid")
    if UUID.fullmatch(filesystem_uuid) is None:
        fail(f"{name} root_uuid must use canonical lowercase UUID syntax")
    block_size = integer_value(
        storage.get("block_size"), f"{name} block_size", bounds=(1024, 4096)
    )
    if block_size not in {1024, 2048, 4096}:
        fail(f"{name} block_size must be 1024, 2048 or 4096")
    inode_size = integer_value(storage.get("inode_size"), f"{name} inode_size", bounds=(128, 512))
    if inode_size not in {128, 256, 512}:
        fail(f"{name} inode_size must be 128, 256 or 512")
    partuuid = f"{disk_signature:08x}-{root_partition:02x}"
    return {
        "filename": basename_value(storage.get("filename"), f"{name} filename"),
        "disk_signature": disk_signature,
        "boot_partition": boot_partition,
        "boot_offset": boot_offset,
        "boot_size": boot_size,
        "boot_label": boot_label,
        "root_partition": root_partition,
        "root_offset": root_offset,
        "root_size": root_size,
        "root_filename": basename_value(storage.get("root_filename"), f"{name} root_filename"),
        "root_label": root_label,
        "root_uuid": filesystem_uuid,
        "partuuid": partuuid,
        "block_size": block_size,
        "inode_size": inode_size,
    }


def load_profile(
    profile: str,
    platform: dict[str, Any],
    board: dict[str, Any],
    *,
    manifest: ModuleType,
    source_root: Path | None = None,
) -> dict[str, Any]:
    """Resolve global boot policy with the platform and board inputs it needs."""
    path = profile_manifest_path(profile, root=source_root)
    try:
        with path.open("rb") as stream:
            raw = tomllib.load(stream)
    except (OSError, tomllib.TOMLDecodeError) as error:
        fail(f"profile manifest is invalid: {path}: {error}")
    system_card = profile == "microsd-uboot"
    fields = {"name", "linux", "rootfs", "fit", "runtime"}
    if system_card:
        fields.add("storage")
    config = exact_table(raw, fields, f"profile {profile}")
    if config["name"] != profile:
        fail(f"profile name does not match its directory: {path}")
    linux = exact_table(config["linux"], {"root"}, f"profile {profile} linux")
    root = _profile_linux_root(linux["root"], f"profile {profile} linux root")
    expected_root = "external" if system_card else "initramfs"
    if root["kind"] != expected_root:
        fail(f"profile {profile} requires {expected_root} root")
    rootfs = exact_table(
        config["rootfs"], {"packages", "applications"}, f"profile {profile} rootfs"
    )
    packages = package_array(rootfs["packages"], f"profile {profile} rootfs packages")
    applications = package_array(rootfs["applications"], f"profile {profile} rootfs applications")
    expected_packages = (
        [
            "fplinux-microsd-root",
            "fplinux-ncurses-curses",
            "fplinux-resize2fs",
            "fplinux-soundfont",
        ]
        if system_card
        else ["fplinux-soundfont-lite"]
    )
    if packages != expected_packages:
        fail(f"profile {profile} rootfs packages must match the system content policy")
    if system_card:
        packages = sorted(set(packages).union(platform["rootfs"].get("card_packages", ())))
    runtime = exact_table(
        config["runtime"], {"transport", "runnable"}, f"profile {profile} runtime"
    )
    if runtime != {"transport": "usb-ncm", "runnable": True}:
        fail("boot profiles require runnable usb-ncm transport")
    card: CardBoot | None = (
        manifest.resolve_card_boot(profile, board, platform, root=source_root)
        if system_card
        else None
    )
    layout = card.layout if card is not None else None
    fit = _profile_fit(
        config["fit"],
        f"profile {profile} fit",
        layout,
        kernel_compression=card.kernel_compression if card is not None else "none",
    )
    storage = None
    image: dict[str, Any] = {"kind": "none"}
    if system_card:
        storage = _profile_storage(config["storage"], f"profile {profile} storage")
        root = {**root, "partuuid": storage["partuuid"]}
        image = {
            "kind": "ext4-root",
            "filename": storage["root_filename"],
            "partuuid": storage["partuuid"],
            "label": storage["root_label"],
            "uuid": storage["root_uuid"],
            "size": storage["root_size"],
            "block_size": storage["block_size"],
            "inode_size": storage["inode_size"],
            # Reserve group descriptors through the last 512-byte DOS sector.
            "online_resize_bytes": 1 << 41,
        }
    return {
        "name": profile,
        "linux": {"root": root},
        "rootfs": {"packages": packages, "applications": applications},
        "bootstrap": card.bootstrap if card is not None else {"kind": "linux"},
        "uboot": card.uboot if card is not None else {"kind": "none"},
        "fit": fit,
        "layout": layout,
        "storage": storage,
        "image": image,
        "runtime": runtime,
    }
