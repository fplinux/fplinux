# SPDX-License-Identifier: GPL-2.0-only
"""Check generated CM4 names at the compiled device-tree boundary."""

from __future__ import annotations

from typing import TYPE_CHECKING

from fplinux_cli.build.device_tree import (
    exact_path_properties,
    parse_nul_string,
    parse_nul_string_list,
)
from fplinux_cli.build.kernel.prepare import generated_linux_files
from fplinux_cli.manifests import platforms, targets

from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def test_cm4_generated_dt_preserves_firmware_roles_and_manifest_destinations(
    tmp_path: Path,
) -> None:
    target_name = "nokia-ta1618"
    config = targets.load_target(target_name)
    platform = platforms.load_platform("ums9117")
    config["device_data"]["groups"] = {
        "bluetooth": [
            {"source": "board-bt-rf-config.bin", "destination": "radio/fourth.bin"},
            {"source": "board-bt-config.bin", "destination": "radio/second.bin"},
            {"source": "board-cm4.bin", "destination": "custom/first.bin"},
            {"source": "board-bt-sprd.bin", "destination": "other/third.bin"},
        ],
        "fm-radio": [{"source": "board-fm-config.bin", "destination": "fm/frequency.bin"}],
    }
    generated = generated_linux_files(target_name, config, platform)
    fragment = f"fplinux-{target_name}-bluetooth.dtsi"
    (tmp_path / fragment).write_bytes(generated[f"arch/arm/boot/dts/unisoc/{fragment}"])
    source = tmp_path / "radio.dts"
    source.write_text(
        '/dts-v1/;\n/ { bluetooth: bluetooth {}; };\n/include/ "' + fragment + '"\n',
        encoding="ascii",
    )
    dtb = tmp_path / "radio.dtb"
    run_process(
        ["dtc", "-I", "dts", "-O", "dtb", "-i", str(tmp_path), "-o", str(dtb), str(source)],
        name="compile generated CM4 firmware properties",
        timeout=15,
        check=True,
    )
    properties = exact_path_properties(dtb, "/bluetooth")["/bluetooth"]
    names = parse_nul_string_list(properties["firmware-name"], "firmware-name")
    fm = parse_nul_string(properties["fplinux,fm-config-name"], "fplinux,fm-config-name")
    assert names == ("custom/first.bin", "radio/second.bin", "other/third.bin", "radio/fourth.bin")
    assert fm == "fm/frequency.bin"
