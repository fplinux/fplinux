# SPDX-License-Identifier: GPL-2.0-only
"""Derive radio availability from the selected compiled device tree."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest
from fplinux_cli.build.publish import marlin2_features

from tests.fdt import binary_tree

if TYPE_CHECKING:
    from pathlib import Path


@pytest.mark.parametrize(
    ("compatible", "status", "features", "expected"),
    [
        (b"fplinux,ums9117-marlin2-radio\0", b"okay\0", ("bt", "fm", "wifi"), 14),
        (b"fplinux,ums9117-marlin2-radio\0", b"okay\0", ("bt", "wifi"), 10),
        (b"fplinux,ums9117-marlin2-radio\0", b"disabled\0", ("bt", "fm", "wifi"), 0),
        (b"example,other-radio\0", b"okay\0", ("fm",), None),
    ],
)
def test_radio_policy_comes_from_the_selected_radio_node(
    tmp_path: Path,
    compatible: bytes,
    status: bytes,
    features: tuple[str, ...],
    expected: int | None,
) -> None:
    properties = [("compatible", compatible), ("status", status)]
    if "bt" in features:
        properties.append(("fplinux,bluetooth-start", b""))
    if "fm" in features:
        properties.append(("fplinux,fm", b""))
    if "wifi" in features:
        properties.append(("mac-address-name", b"radio/mac.bin\0"))
    dtb = tmp_path / "board.dtb"
    dtb.write_bytes(binary_tree([], [("radio", properties, [])]))
    assert marlin2_features(dtb) == expected
