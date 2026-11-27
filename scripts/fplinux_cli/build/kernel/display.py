# SPDX-License-Identifier: GPL-2.0-only
"""Project board display wiring and brightness before rootfs construction."""

from __future__ import annotations

import tempfile
from pathlib import Path
from typing import TYPE_CHECKING, Any

from fplinux_cli import common
from fplinux_cli.build import process as process_build
from fplinux_cli.build.display import load_display_adapter, require_display_adapter
from fplinux_cli.common import sha256_bytes

from . import state as linux_state

if TYPE_CHECKING:
    from fplinux_cli.build.kernel.state import PreparedLinuxState


def display_brightness_recipe(target: str, target_config: dict[str, Any]) -> str | None:
    """Identify the board DT within the rootfs recipe's captured source release."""
    platform = target_config["platform"]
    panel = target_config["display"]["panel"]
    if panel is None or panel["renderer"] != platform or load_display_adapter(platform) is None:
        return None
    return sha256_bytes(
        common.canonical_json_bytes(
            {
                "target": target,
                "dtb": target_config["linux"]["dtb"],
            }
        )
    )


def project_display(
    linux_source: Path,
    prepared: PreparedLinuxState,
    target_config: dict[str, Any],
    platform: dict[str, Any],
) -> tuple[dict[str, Any], dict[str, Any]]:
    """Compile the selected board DTS with the prepared tree's actual includes."""
    linux_state.require_prepared_linux(linux_source, prepared)
    dts_dir = linux_source / platform["linux"]["dts_directory"]
    dts = dts_dir / Path(target_config["linux"]["dtb"]).name.replace(".dtb", ".dts")
    include_prefixes = linux_source / "scripts/dtc/include-prefixes"
    with tempfile.TemporaryDirectory(prefix="fplinux-display-dtb-") as temporary:
        output = Path(temporary)
        linux_state.write_default_bootargs(output)
        preprocessed = output / "board.dts"
        tree = output / "board.dtb"
        process_build.run(
            [
                "gcc",
                "-E",
                "-nostdinc",
                "-I",
                str(include_prefixes),
                "-undef",
                "-D__DTS__",
                "-x",
                "assembler-with-cpp",
                "-o",
                str(preprocessed),
                str(dts),
            ]
        )
        process_build.run(
            [
                "dtc",
                "-I",
                "dts",
                "-O",
                "dtb",
                "-b",
                "0",
                "-i",
                str(dts_dir),
                "-i",
                str(include_prefixes),
                "-i",
                str(output / "include/generated/fplinux"),
                "-o",
                str(tree),
                str(preprocessed),
            ]
        )
        adapter = require_display_adapter(target_config["platform"])
        pins = adapter.display_pins_from_dtb(tree)
        brightness = adapter.display_brightness_from_dtb(tree)
    linux_state.require_prepared_linux(linux_source, prepared)
    return pins, brightness
