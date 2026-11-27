# SPDX-License-Identifier: GPL-2.0-only
"""Check the compiled Linux SD-slot projection against the board wiring."""

from __future__ import annotations

import struct
from typing import TYPE_CHECKING

from fplinux_cli.build.device_tree import exact_path_properties

from tests.host_tool.build.test_linux_device_tree import _compile_target_dtb

if TYPE_CHECKING:
    from pathlib import Path


def test_ums9117_compiled_sd_slot_keeps_pins_supplies_and_fixed_media(
    tmp_path: Path,
) -> None:
    """Read the actual compiled board DT, not the shared header's constants."""
    dtb = _compile_target_dtb(tmp_path, "nokia-ta1618")
    mux = "/soc/pinctrl@402a0120"
    pads = "/soc/pinctrl@402a0520"
    host = "/soc/mmc@20300000"
    core = "/soc/spi@40600000/pmic@0/regulators/LDO_SDCORE"
    io = "/soc/spi@40600000/pmic@0/regulators/LDO_SDIO"
    nodes = exact_path_properties(
        dtb, (mux, f"{mux}/sdio0-pins", pads, f"{pads}/sdio0-pins", host, core, io)
    )

    assert nodes[mux]["reg"] == struct.pack(">II", 0x402A0120, 0x18)
    assert nodes[pads]["reg"] == struct.pack(">II", 0x402A0520, 0x18)
    assert nodes[f"{mux}/sdio0-pins"]["pinctrl-single,pins"] == struct.pack(
        ">12I", 0, 0, 4, 0, 8, 0, 12, 0, 16, 0, 20, 0
    )
    assert nodes[f"{pads}/sdio0-pins"]["pinctrl-single,pins"] == struct.pack(
        ">12I",
        0,
        0x00182084,
        4,
        0x00182084,
        8,
        0x00182084,
        12,
        0x00182084,
        16,
        0x00182084,
        20,
        0x00302001,
    )
    assert nodes[host]["reg"] == struct.pack(">II", 0x20300000, 0x100)
    assert nodes[host]["non-removable"] == b""
    assert nodes[host]["no-1-8-v"] == b""
    assert nodes[host]["vmmc-supply"] == nodes[core]["phandle"]
    assert nodes[host]["vqmmc-supply"] == nodes[io]["phandle"]
    for regulator in (core, io):
        assert nodes[regulator]["regulator-min-microvolt"] == struct.pack(">I", 3_000_000)
        assert nodes[regulator]["regulator-max-microvolt"] == struct.pack(">I", 3_000_000)
