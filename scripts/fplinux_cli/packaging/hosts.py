# SPDX-License-Identifier: GPL-2.0-only
"""Supported hosts for the delivered phone runtimes."""

from __future__ import annotations

from typing import Any

from fplinux_cli import common
from fplinux_cli.runtime.bundle import load_adapter


def runtime_hosts(config: dict[str, Any]) -> tuple[str, ...]:
    """Return hosts with a ready-to-run archive for the selected RAM configuration."""
    if config["linux"]["root"]["kind"] != "initramfs" or not config["runtime"]["runnable"]:
        return ()
    adapter = load_adapter(common.ROOT / "platforms" / config["platform"] / "host/adapter.py")
    return tuple(
        host
        for host in ("linux", "windows")
        if callable(getattr(adapter, f"validate_{host}_runtime", None))
    )
