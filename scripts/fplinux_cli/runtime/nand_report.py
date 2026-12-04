# SPDX-License-Identifier: GPL-2.0-only
"""Render a small, explicitly selected unsupported NAND report."""

from __future__ import annotations

import re
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from .nand_stream import UnsupportedSpiNand


def _label(value: str) -> str:
    if re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9 ._+-]{0,79}", value) is None:
        message = "invalid NAND report label"
        raise ValueError(message)
    return value


def unsupported_report(  # noqa: PLR0913 -- report fields are independently selected.
    error: UnsupportedSpiNand,
    *,
    operation: str,
    target: str,
    model: str,
    build: str,
    reader: str,
) -> str:
    """Render only fields safe for a public issue, not logs or local paths."""
    if operation not in {"ram", "card install", "card update"}:
        message = "invalid NAND report operation"
        raise ValueError(message)
    if re.fullmatch(r"[0-9a-f]{4}", error.id_bytes) is None:
        message = "invalid NAND report ID"
        raise ValueError(message)
    if len(error.features) != 3 or any(
        type(value) is not int or not 0 <= value <= 255 for value in error.features
    ):
        message = "invalid NAND report features"
        raise ValueError(message)
    a0, b0, c0 = error.features
    return (
        "FPLinux unsupported NAND report\n"
        f"operation: {operation}\n"
        f"target: {_label(target)}\n"
        f"model: {_label(model)}\n"
        f"build: {_label(build)}\n"
        f"reader: {_label(reader)}\n"
        "interface: spi\n"
        f"id_bytes: {error.id_bytes}\n"
        f"feature_a0: 0x{a0:02x}\n"
        f"feature_b0: 0x{b0:02x}\n"
        f"feature_c0: 0x{c0:02x}\n"
        "admission: unsupported by reader table\n"
        "pages_read: no\n"
    )
