# SPDX-License-Identifier: GPL-2.0-only
"""Literal runtime-manifest setup shared by runner and archive consumers."""

from __future__ import annotations

from typing import Any


def runtime_manifest() -> dict[str, Any]:
    """Return one complete runtime contract."""
    image = "image/ramboot.bin"
    adapter = "platforms/ums9117/host/adapter.py"
    identity_helper = "scripts/fplinux_cli/manifests/identity.py"
    ssh_helper = "scripts/fplinux_cli/runtime/ssh/transport.py"
    fdl1 = "assets/fdl1.bin"
    loader = "host/loader"
    return {
        "target": "demo",
        "profile": None,
        "build_type": "release",
        "release_id": "aaaaaaaaaaaa",
        "source_commit": "a" * 40,
        "release_version": "1.0.0",
        "source_snapshot": "b" * 64,
        "identity": {
            "target": {
                "brand": "Demo",
                "product": "Phone",
                "hardware_codes": ["D-1", "D-2"],
                "compatible": "demo,phone",
                "display_name": "Demo Phone (D-1, D-2)",
            },
            "platform": {
                "name": "ums9117",
                "vendor": "Unisoc",
                "soc": "UMS9117",
                "aliases": ["T117"],
                "compatible": "sprd,ums9117",
                "display_name": "Unisoc UMS9117",
            },
        },
        "transport": "usb-ncm",
        "image": image,
        "service": {
            "image": "service/ramboot.bin",
            "personalization": {
                "offset": 1024,
                "bytes": 512,
                "template_sha256": "e" * 64,
            },
            "regions": None,
            "device_identity": "a" * 64,
            "rootfs_receipt": {"recipe": "b" * 64, "sha256": "c" * 64},
            "kbuild_receipt": {"recipe": "d" * 64, "sha256": "e" * 64},
        },
        "personalization": {
            "offset": 1024,
            "bytes": 512,
            "template_sha256": "e" * 64,
        },
        "addresses": {"fdl1": 0x6200, "payload": 0x80100000},
        "usb": {
            "bootrom": {"vendor_id": 0x1782, "product_id": 0x4D00, "wait_seconds": 30},
            "linux_gadget": {
                "vendor_id": 0x0525,
                "product_id": 0xA4A7,
                "wait_seconds": 30,
            },
        },
        "assets": {"fdl1": fdl1},
        "adapter": {"kind": "demo"},
        "adapter_dependencies": [],
        "host_tools": {"loader": loader},
        "nand": None,
        "emmc": None,
        "device_data": None,
        "sha256": {
            image: "a" * 64,
            "service/ramboot.bin": "b" * 64,
            "scripts/fplinux_cli/fdt.py": "b" * 64,
            adapter: "b" * 64,
            identity_helper: "1" * 64,
            ssh_helper: "c" * 64,
            "scripts/fplinux_cli/runtime/ssh/__init__.py": "c" * 64,
            "scripts/fplinux_cli/runtime/ssh/commands.py": "c" * 64,
            "scripts/fplinux_cli/runtime/ssh/errors.py": "c" * 64,
            "scripts/fplinux_cli/runtime/ssh/material.py": "c" * 64,
            "scripts/fplinux_cli/runtime/ssh/session.py": "c" * 64,
            "scripts/fplinux_cli/runtime/ssh/transfer.py": "c" * 64,
            "scripts/fplinux_cli/runtime/phone_data.py": "c" * 64,
            "scripts/fplinux_cli/runtime/events.py": "2" * 64,
            "scripts/fplinux_cli/runtime/bundle.py": "3" * 64,
            "scripts/fplinux_cli/runtime/boot.py": "4" * 64,
            "scripts/fplinux_cli/runtime/cli.py": "5" * 64,
            "scripts/fplinux_cli/runtime/workflow.py": "6" * 64,
            "fplinux.py": "7" * 64,
            fdl1: "d" * 64,
            loader: "f" * 64,
        },
    }
