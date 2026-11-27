# SPDX-License-Identifier: GPL-2.0-only
"""Compile the target radio fragments with host tools and inert parent buses."""

from __future__ import annotations

import tomllib
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.build.device_tree import exact_path_properties, parse_nul_string

from tests import ROOT
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path

RADIO_FIXTURE = ROOT / "tests/host_tool/bq_2830l_tank_connect_max/radio/fixtures/radio.dts.fixture"
UMS9117_OVERLAY = ROOT / "platforms/ums9117/linux/overlay"
ARM_DTS = "arch/arm/boot/dts/unisoc"


def _compile_radio_fragment(tmp_path: Path, target: Path, radio_include: str) -> Path:
    """Supply only the kernel headers and parent buses needed by the radio fragment."""
    bindings = tmp_path / "dt-bindings"
    (bindings / "gpio").mkdir(parents=True)
    (bindings / "interrupt-controller").mkdir()
    (bindings / "gpio/gpio.h").write_text(
        "#define GPIO_ACTIVE_HIGH 0\n#define GPIO_ACTIVE_LOW 1\n", encoding="ascii"
    )
    (bindings / "interrupt-controller/arm-gic.h").write_text(
        "#define GIC_SPI 0\n#define IRQ_TYPE_LEVEL_HIGH 4\n", encoding="ascii"
    )
    source = tmp_path / "radio.dts"
    run_process(
        [
            "cc",
            "-E",
            "-P",
            "-nostdinc",
            "-x",
            "assembler-with-cpp",
            f'-DRADIO_DTSI="{radio_include}"',
            f"-I{tmp_path}",
            f"-I{target / 'linux/overlay' / ARM_DTS}",
            f"-I{UMS9117_OVERLAY / ARM_DTS}",
            f"-I{UMS9117_OVERLAY / 'include'}",
            "-o",
            str(source),
            str(RADIO_FIXTURE),
        ],
        name="preprocess Marlin2 target radio fragment",
        timeout=15,
        check=True,
    )
    dtb = tmp_path / "radio.dtb"
    run_process(
        ["dtc", "-I", "dts", "-O", "dtb", "-o", str(dtb), str(source)],
        name="compile Marlin2 target radio fragment",
        timeout=15,
        check=True,
    )
    return dtb


@pytest.mark.parametrize(
    ("target_name", "radio_include", "power_settings"),
    [
        pytest.param("bq-2830l-tank-connect-max", "radio.dtsi", (60000, 0x102001), id="bq"),
        pytest.param("itel-neo-r60-plus", "itel-neo-r60-radio.dtsi", (120000, 0x2001), id="itel"),
    ],
)
def test_compiled_radio_preserves_board_settings_and_selects_firmware(
    tmp_path: Path,
    target_name: str,
    radio_include: str,
    power_settings: tuple[int, int],
) -> None:
    target = ROOT / "targets" / target_name
    dtb = _compile_radio_fragment(tmp_path, target, radio_include)
    function_path = "/radio/mmc@20400000/radio@1"
    host_path = "/radio/mmc@20400000"
    properties = exact_path_properties(
        dtb, ("/radio", host_path, function_path, "/clock-controller@21500074", "/syscon@402a0000")
    )
    radio = properties["/radio"]
    assert radio["compatible"] == b"fplinux,ums9117-marlin2-radio\0"
    timeout_ms, pad = power_settings
    assert radio["fplinux,boot-timeout-ms"] == timeout_ms.to_bytes(4, "big")
    assert radio["fplinux,radio-pad-0464"] == pad.to_bytes(4, "big")
    assert radio["fplinux,bluetooth-start"] == b""
    for flag in ("fplinux,wifipa-first", "fplinux,reset-after-enable", "fplinux,require-get-info"):
        assert radio.get(flag) == (b"" if target_name == "itel-neo-r60-plus" else None)
    assert radio.get("fplinux,fm") == (b"" if target_name == "bq-2830l-tank-connect-max" else None)

    host = properties[host_path]
    assert host["bus-width"] == (4).to_bytes(4, "big")
    assert host["max-frequency"] == (48000000).to_bytes(4, "big")
    for flag in ("keep-power-in-suspend", "no-1-8-v", "no-mmc", "no-sd", "non-removable"):
        assert host[flag] == b""
    assert properties["/clock-controller@21500074"]["clock-frequency"] == (192000000).to_bytes(
        4, "big"
    )
    assert properties[function_path]["compatible"] == b"sprd,marlin2-sdio\0"
    assert properties[function_path]["reg"] == (1).to_bytes(4, "big")
    pins = properties["/syscon@402a0000"]
    assert pins["compatible"] == b"fplinux,ums9117-radio-pins\0syscon\0"
    assert radio["fplinux,radio-pins"] == pins["phandle"]

    firmware_name = parse_nul_string(properties[function_path]["firmware-name"], "firmware-name")
    manifest = tomllib.loads((target / "target.toml").read_text(encoding="utf-8"))
    firmware = next(
        record
        for record in manifest["wcn_firmware"]["firmware"]
        if record["source"].endswith("-wcn.bin")
    )
    assert firmware_name == firmware["destination"]
