# SPDX-License-Identifier: GPL-2.0-only
"""Extract board pin programming from a compiled device tree."""

import struct
import tempfile
from pathlib import Path

import pytest
from fplinux_cli.build import process as process_build
from fplinux_cli.build.device_tree import DeviceTreeError
from fplinux_cli.build.display import require_display_adapter
from fplinux_cli.build.kernel.display import project_display
from fplinux_cli.build.kernel.state import PreparedLinuxState, seal_prepared_linux

from tests.fdt import binary_tree


def _cells(*values: int) -> bytes:
    return struct.pack(f">{len(values)}I", *values)


def _tree(properties: list[tuple[str, bytes]]) -> bytes:
    return binary_tree([], [("soc", [], [("display@20800000", properties, [])])])


def _properties() -> list[tuple[str, bytes]]:
    return [
        ("reg-names", b"lcdc\0pinmux\0pinconf\0pinmux-data\0pinconf-data\0"),
        (
            "reg",
            _cells(
                0x20800000,
                0x1000,
                0x402A00B0,
                0x1C,
                0x402A04B0,
                0x1C,
                0x402A01F8,
                0x28,
                0x402A05F8,
                0x28,
            ),
        ),
        ("sprd,pinmux-offsets", _cells(4, 0)),
        ("sprd,pinmux-values", _cells(0x30, 0)),
        ("sprd,pinconf-offsets", _cells(4, 0)),
        ("sprd,pinconf-values", _cells(0x82046, 0x182004)),
        ("sprd,pinmux-data-offsets", _cells(0)),
        ("sprd,pinmux-data-values", _cells(0x10)),
        ("sprd,pinconf-data-offsets", _cells(0)),
        ("sprd,pinconf-data-values", _cells(0x182004)),
    ]


def test_display_pins_use_named_resources_and_preserve_write_order() -> None:
    adapter = require_display_adapter("ums9117")
    assert adapter.display_pins_from_dtb(_tree(_properties())) == {
        "control_base": 0xB0,
        "control": [[4, 0x30, 0x82046], [0, 0, 0x182004]],
        "data_base": 0x1F8,
        "data": [[0, 0x10, 0x182004]],
    }


@pytest.mark.parametrize(
    ("name", "value"),
    [
        ("sprd,pinconf-offsets", _cells(0, 4)),
        ("sprd,pinmux-values", _cells(0)),
        ("sprd,pinmux-offsets", _cells(0, 0x1C)),
        ("reg-names", b"pinmux\0pinmux\0"),
    ],
)
def test_display_pins_reject_mismatched_resources_and_arrays(name: str, value: bytes) -> None:
    adapter = require_display_adapter("ums9117")
    properties = [(key, value if key == name else data) for key, data in _properties()]
    with pytest.raises(DeviceTreeError):
        adapter.display_pins_from_dtb(_tree(properties))


def test_display_brightness_reads_board_properties() -> None:
    adapter = require_display_adapter("ums9117")
    tree = _tree(
        [
            ("fplinux,backlight-name", b"ta1618-backlight\0"),
            ("fplinux,brightness-levels", _cells(0, 4, 6, 7, 10, 12, 13, 15, 17, 18, 20)),
        ]
    )

    assert adapter.display_brightness_from_dtb(tree) == {
        "backlight": "ta1618-backlight",
        "levels": [0, 4, 6, 7, 10, 12, 13, 15, 17, 18, 20],
    }


@pytest.mark.parametrize(
    ("name", "value"),
    [
        ("fplinux,backlight-name", b"../other\0"),
        ("fplinux,backlight-name", b"one\0two\0"),
        ("fplinux,brightness-levels", _cells(0, 1)),
        ("fplinux,brightness-levels", _cells(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11)),
        ("fplinux,brightness-levels", _cells(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 9)),
        ("fplinux,brightness-levels", _cells(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 65536)),
    ],
)
def test_display_brightness_rejects_invalid_policy(name: str, value: bytes) -> None:
    adapter = require_display_adapter("ums9117")
    properties = [
        ("fplinux,backlight-name", b"board-backlight\0"),
        ("fplinux,brightness-levels", _cells(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10)),
    ]
    tree = _tree([(key, value if key == name else data) for key, data in properties])
    with pytest.raises(DeviceTreeError):
        adapter.display_brightness_from_dtb(tree)


def test_display_projection_returns_properties_before_cleaning_temporary_dtb(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    monkeypatch.setattr(tempfile, "tempdir", str(tmp_path))
    prepared = seal_prepared_linux(tmp_path, PreparedLinuxState("a" * 64, "b" * 64))
    compiled = _tree(
        [
            *_properties(),
            ("fplinux,backlight-name", b"screen\0"),
            ("fplinux,brightness-levels", _cells(*range(11))),
        ]
    )

    def compile_tree(command: list[str]) -> None:
        output = Path(command[command.index("-o") + 1])
        output.write_bytes(compiled if command[0] == "dtc" else b"/dts-v1/;\n")

    monkeypatch.setattr(process_build, "run", compile_tree)
    target = {"platform": "ums9117", "linux": {"dtb": "board.dtb"}}
    platform = {"linux": {"dts_directory": "dts"}}

    pins, brightness = project_display(tmp_path, prepared, target, platform)

    assert pins == {
        "control_base": 0xB0,
        "control": [[4, 0x30, 0x82046], [0, 0, 0x182004]],
        "data_base": 0x1F8,
        "data": [[0, 0x10, 0x182004]],
    }
    assert brightness == {"backlight": "screen", "levels": list(range(11))}
    assert not list(tmp_path.glob("fplinux-display-dtb-*"))
