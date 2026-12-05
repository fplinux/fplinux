# SPDX-License-Identifier: GPL-2.0-only
"""Host-compiled generated tables with literal protocol expectations."""

from __future__ import annotations

import struct
import tomllib
from copy import deepcopy
from typing import TYPE_CHECKING, Any

import pytest
import tomlkit
from fplinux_cli.build.device_tree import exact_path_properties
from fplinux_cli.build.display import (
    render_bootstrap_display,
    render_linux_display_files,
    require_display_adapter,
    shared_panel_projection,
)
from fplinux_cli.manifests.display import load_display
from fplinux_cli.manifests.linux import LinuxTarget
from fplinux_cli.manifests.platform_code import load_platform_module, platform_module_path

from tests import ROOT
from tests.fdt import binary_tree
from tests.fixtures.display import (
    mipi_dbi_source as mipi_dbi_source,  # noqa: PLC0414 -- pytest fixture export.
)
from tests.fixtures.display import (
    panel_profile as panel_profile,  # noqa: PLC0414 -- pytest fixture export.
)
from tests.fixtures.display import (
    panel_root as panel_root,  # noqa: PLC0414 -- pytest fixture export.
)
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Mapping
    from pathlib import Path


def _write_linux_panel_files(
    directory: Path, target: str, display: dict[str, Any], *, platform: str = "ums9117"
) -> None:
    files = render_linux_display_files(target, display, platform=platform, dts_directory="dts")
    if platform == "ums9117":
        board = LinuxTarget(target, {"platform": platform, "display": display}, {})
        files.update(shared_panel_projection([board]))
    for name, contents in files.items():
        (directory / name.rsplit("/", 1)[-1]).write_bytes(contents)


def _write_panel_matches(directory: Path, matches: Mapping[str, str]) -> None:
    path = platform_module_path(ROOT, "ums9117", "display")
    adapter = load_platform_module(path)
    (directory / "fplinux-ums9117-panel-matches.h").write_bytes(
        adapter.render_panel_matches(matches)
    )


def _read_compiled_panel_data(tmp_path: Path, consumer: str) -> str:
    executable = tmp_path / consumer
    run_process(
        [
            "cc",
            "-std=gnu99",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-I",
            str(tmp_path),
            "-I",
            str(ROOT / "platforms/ums9117/bootstrap/src"),
            "-I",
            str(ROOT / "platforms/ums9117/linux/overlay/drivers/gpu/drm/ums9117"),
            "-I",
            str(ROOT / "tests/fixtures/ums9117-kernel/lcm-compat"),
            str(ROOT / f"tests/host_tool/build/fixtures/panel-{consumer}.c"),
            "-o",
            str(executable),
        ],
        name=f"compile generated {consumer} panel data",
        timeout=15,
        check=True,
    )
    result = run_process(
        [str(executable)], name=f"read compiled {consumer} panel data", timeout=5, check=True
    )
    return result.stdout


@pytest.mark.parametrize(
    ("control_base", "data_base", "expected_pads"),
    [
        (
            0xB0,
            0x1F8,
            "b0:10 4b0:182004 b4:30 4b4:82046 1f8:10 5f8:182004 \n",
        ),
        (
            0xD0,
            0x208,
            "d0:10 4d0:182004 d4:30 4d4:82046 208:10 608:182004 \n",
        ),
    ],
)
def test_compiled_panel_data_preserves_sequences_and_projects_pin_base_changes(
    tmp_path: Path,
    panel_display: dict[str, Any],
    *,
    control_base: int,
    data_base: int,
    expected_pads: str,
) -> None:
    pins = {
        "control_base": control_base,
        "control": [[0, 0x10, 0x182004], [4, 0x30, 0x82046]],
        "data_base": data_base,
        "data": [[0, 0x10, 0x182004]],
    }
    bootstrap_data = render_bootstrap_display(panel_display, platform="ums9117", pins=pins)
    assert bootstrap_data is not None
    (tmp_path / "fplinux-panel-data.h").write_bytes(bootstrap_data)
    _write_linux_panel_files(tmp_path, "demo", panel_display)
    _write_panel_matches(tmp_path, {"fplinux,demo-panel": "demo"})
    bootstrap = _read_compiled_panel_data(tmp_path, "bootstrap")
    linux = _read_compiled_panel_data(tmp_path, "linux")
    assert bootstrap == "4660 65535 128 160 72\n813a5580114078802900\n" + expected_pads
    assert linux == (
        "fplinux,demo-panel demo-rgb565 128 160 DBI 9bit\n"
        "17 23 41 0 0 0 0 0 2 e4\n"
        "3a/1/0/55 c6/1/0/18 \n11/0/120/ 29/0/0/ \n36/1/0/48 11/0/200/ \n"
        "end\n"
    )


def test_compiled_bootstrap_panel_preserves_dtb_pin_write_order(
    tmp_path: Path, panel_display: dict[str, Any]
) -> None:
    def cells(*values: int) -> bytes:
        return struct.pack(f">{len(values)}I", *values)

    properties = [
        ("reg-names", b"pinmux\0pinconf\0pinmux-data\0pinconf-data\0"),
        (
            "reg",
            cells(0x402A00B0, 0x1C, 0x402A04B0, 0x1C, 0x402A01F8, 0x28, 0x402A05F8, 0x28),
        ),
        ("sprd,pinmux-offsets", cells(4, 0)),
        ("sprd,pinmux-values", cells(0x30, 0)),
        ("sprd,pinconf-offsets", cells(4, 0)),
        ("sprd,pinconf-values", cells(0x82046, 0x182004)),
        ("sprd,pinmux-data-offsets", cells(0)),
        ("sprd,pinmux-data-values", cells(0x10)),
        ("sprd,pinconf-data-offsets", cells(0)),
        ("sprd,pinconf-data-values", cells(0x182004)),
    ]
    tree = binary_tree([], [("soc", [], [("display@20800000", properties, [])])])
    adapter = require_display_adapter("ums9117")
    pins = adapter.display_pins_from_dtb(tree)
    header = render_bootstrap_display(panel_display, platform="ums9117", pins=pins)
    assert header is not None
    (tmp_path / "fplinux-panel-data.h").write_bytes(header)

    bootstrap = _read_compiled_panel_data(tmp_path, "bootstrap")

    assert bootstrap.splitlines()[2] == "b4:30 4b4:82046 b0:0 4b0:182004 1f8:10 5f8:182004 "


@pytest.mark.parametrize(
    ("wake_finish", "expected_wake"),
    [
        pytest.param([], "none/0", id="short-wake"),
        pytest.param("cold_finish", "11/0/120/ 29/0/0/ ", id="reinit-with-cold-suffix"),
    ],
)
def test_compiled_linux_profile_selects_wake_suffix_from_panel_data(
    panel_root: Path, wake_finish: str | list[object], expected_wake: str
) -> None:
    path = panel_root / "platforms/demo/panels/test-panel.toml"
    document = tomllib.loads(path.read_text(encoding="utf-8"))
    document["linux"]["wake_finish"] = wake_finish
    path.write_text(tomlkit.dumps(document), encoding="utf-8")
    display = load_display(
        "demo",
        {"panel": "platforms/demo/panels/test-panel.toml", "boot_font": "7x14"},
        platform="ums9117",
        root=panel_root,
    )
    _write_linux_panel_files(panel_root, "demo", display)
    _write_panel_matches(panel_root, {"fplinux,demo-panel": "demo"})

    linux = _read_compiled_panel_data(panel_root, "linux")

    assert linux.splitlines()[2:] == [
        "3a/1/0/55 c6/1/0/18 ",
        "11/0/120/ 29/0/0/ ",
        expected_wake,
        "end",
    ]


def test_compiled_panel_match_table_keeps_two_profiles_distinct(
    tmp_path: Path, panel_display: dict[str, Any]
) -> None:
    _write_linux_panel_files(tmp_path, "demo", panel_display)

    panel = panel_display["panel"]
    panel["width"] = 240
    panel["height"] = 320
    panel["transport"] = "spi"
    del panel["dbi"]
    panel["commands"] = [{"command": 0x28, "data": [], "delay_ms": 0}]
    panel["linux"] = {
        "commands_after": [],
        "cold_finish": [],
        "wake_finish": [],
        "drm": {
            "compatible": "fplinux,left-panel",
            "name": "left-rgb565",
            "reset_phase_ms": 11,
            "display_off_ms": 29,
            "sleep_in_ms": 61,
            "sleep_out_ms": 123,
            "spi_frame_clock_divider": 3,
            "spi_init_clock_divider": 4,
            "spi_mode": "raw16",
            "lcdc_ctrl_set": 0x2,
            "lcdc_ctrl_clear": 0xE4,
        },
    }
    _write_linux_panel_files(tmp_path, "demo-panel", panel_display)

    panel["width"] = 128
    panel["height"] = 160
    panel["commands"] = [{"command": 0x36, "data": [0x08], "delay_ms": 0}]
    panel["linux"]["drm"] = {
        "compatible": "fplinux,right-panel",
        "name": "right-rgb565",
        "reset_phase_ms": 13,
        "spi_mode": "dual-data",
        "lcdc_ctrl_set": 0xE4,
        "lcdc_ctrl_clear": 0x12,
    }
    _write_linux_panel_files(tmp_path, "demo_panel", panel_display)
    _write_panel_matches(
        tmp_path, {"fplinux,right-panel": "demo_panel", "fplinux,left-panel": "demo-panel"}
    )

    linux = _read_compiled_panel_data(tmp_path, "linux")

    assert linux.splitlines() == [
        "fplinux,left-panel left-rgb565 240 320 SPI raw16",
        "11 0 0 29 61 123 3 4 2 e4",
        "28/0/0/ ",
        "none/0",
        "none/0",
        "fplinux,right-panel right-rgb565 128 160 SPI dual-data",
        "13 0 0 0 0 0 0 0 e4 12",
        "36/1/0/08 ",
        "none/0",
        "none/0",
        "end",
    ]


def test_compiled_headless_panel_match_table_contains_only_the_sentinel(
    tmp_path: Path, panel_display: dict[str, Any]
) -> None:
    _write_linux_panel_files(tmp_path, "demo", panel_display)
    _write_panel_matches(tmp_path, {})

    assert _read_compiled_panel_data(tmp_path, "linux").splitlines() == ["end"]


def test_shared_panels_reuse_match_and_preserve_distinct_panel(
    tmp_path: Path, panel_display: dict[str, Any]
) -> None:
    other = deepcopy(panel_display)
    other["panel"]["linux"]["drm"]["compatible"] = "fplinux,other-panel"
    boards = (
        LinuxTarget("first", {"platform": "ums9117", "display": panel_display}, {}),
        LinuxTarget("second", {"platform": "ums9117", "display": deepcopy(panel_display)}, {}),
        LinuxTarget("third", {"platform": "ums9117", "display": other}, {}),
    )
    generated = shared_panel_projection(boards)
    directory = "drivers/gpu/drm/ums9117/"
    for name, contents in generated.items():
        if name.startswith(directory) and name.endswith(".h"):
            (tmp_path / name.removeprefix(directory)).write_bytes(contents)

    output = _read_compiled_panel_data(tmp_path, "linux")

    assert output.count("fplinux,demo-panel demo-rgb565 128 160 DBI 9bit\n") == 1
    assert output.count("fplinux,other-panel demo-rgb565 128 160 DBI 9bit\n") == 1
    assert output.endswith("end\n")


def test_two_boards_share_component_with_distinct_dt_bindings(
    tmp_path: Path, panel_root: Path
) -> None:
    source = "platforms/demo/panels/test-panel.toml"
    first = load_display(
        "first", {"panel": source, "boot_font": "6x8"}, platform="ums9117", root=panel_root
    )
    second = load_display(
        "second",
        {"panel": source, "boot_font": "7x14", "compatible": "fplinux,board-pwm-panel"},
        platform="ums9117",
        root=panel_root,
    )
    for target, display in (("first", first), ("second", second)):
        files = render_linux_display_files(
            target, display, platform="ums9117", dts_directory="dts"
        )
        contents = files[f"dts/fplinux-{target}-panel.dtsi"]
        (tmp_path / f"fplinux-{target}-panel.dtsi").write_bytes(contents)
    assert (
        b'compatible = "fplinux,demo-panel";'
        in (tmp_path / "fplinux-first-panel.dtsi").read_bytes()
    )
    assert (
        b'compatible = "fplinux,board-pwm-panel";'
        in (tmp_path / "fplinux-second-panel.dtsi").read_bytes()
    )
    boards = [
        LinuxTarget(name, {"platform": "ums9117", "display": display}, {})
        for name, display in (("first", first), ("second", second))
    ]
    generated = shared_panel_projection(boards)
    for name, contents in generated.items():
        (tmp_path / name.rsplit("/", 1)[-1]).write_bytes(contents)
    assert len(generated) == 2  # one profile and one selection table
    output = _read_compiled_panel_data(tmp_path, "linux")
    assert "fplinux,demo-panel demo-rgb565 128 160 DBI 9bit\n" in output
    assert "fplinux,board-pwm-panel demo-rgb565 128 160 DBI 9bit\n" in output
    assert output.count("3a/1/0/55 c6/1/0/18 ") == 2


def test_compiled_panel_properties_keep_component_timing(
    tmp_path: Path, panel_display: dict[str, Any]
) -> None:
    _write_linux_panel_files(tmp_path, "demo", panel_display)
    source = tmp_path / "panel.dts"
    source.write_bytes((ROOT / "tests/host_tool/build/fixtures/panel.dts.fixture").read_bytes())
    dtb = tmp_path / "panel.dtb"
    run_process(
        ["dtc", "-I", "dts", "-O", "dtb", "-i", str(tmp_path), "-o", str(dtb), str(source)],
        name="compile generated panel properties",
        timeout=15,
        check=True,
    )
    properties = exact_path_properties(dtb, "/panel")["/panel"]
    assert properties.pop("compatible") == b"fplinux,demo-panel\0"
    assert "fplinux,backlight-name" not in properties
    cells = {
        name: [cell for (cell,) in struct.iter_unpack(">I", value)]
        for name, value in properties.items()
    }
    assert cells == {
        "sprd,dbi-timing-ns": [50, 55, 110, 20, 70, 35],
    }


def test_compiled_gc9307_component_uses_standard_mipi_dbi_match(tmp_path: Path) -> None:
    display = load_display(
        "demo",
        {
            "panel": "platforms/sc9820e/panels/gc9307-mipi-dbi-240x320.toml",
            "boot_font": "7x14",
        },
        platform="sc9820e",
    )
    files = render_linux_display_files("demo", display, platform="sc9820e", dts_directory="dts")
    (tmp_path / "fplinux-demo-panel.dtsi").write_bytes(files["dts/fplinux-demo-panel.dtsi"])
    source = tmp_path / "panel.dts"
    source.write_bytes((ROOT / "tests/host_tool/build/fixtures/panel.dts.fixture").read_bytes())
    dtb = tmp_path / "panel.dtb"
    run_process(
        ["dtc", "-I", "dts", "-O", "dtb", "-i", str(tmp_path), "-o", str(dtb), str(source)],
        name="compile GC9307 component compatible",
        timeout=15,
        check=True,
    )
    assert exact_path_properties(dtb, "/panel")["/panel"]["compatible"] == (
        b"fplinux,gc9307-mipi-dbi-240x320\0panel-mipi-dbi-spi\0"
    )
    assert files["firmware/fplinux,gc9307-mipi-dbi-240x320.bin"].endswith(
        b"\x11\0\0\1\x78\x29\0\x2c\0"
    )


@pytest.mark.parametrize(("width", "height"), [(240, 320), (128, 96)])
def test_compiled_mipi_dbi_timing_uses_the_panel_geometry(
    tmp_path: Path, mipi_dbi_source: bytes, width: int, height: int
) -> None:
    contents = (
        mipi_dbi_source.decode("ascii")
        .replace("width = 240", f"width = {width}")
        .replace("height = 320", f"height = {height}")
        .encode("ascii")
    )
    display = load_display(
        "demo",
        {"panel": "platforms/demo/panels/test-panel.toml", "boot_font": "6x8"},
        captured={"platforms/demo/panels/test-panel.toml": contents},
    )
    _write_linux_panel_files(tmp_path, "demo", display, platform="sc9820e")
    source = tmp_path / "panel.dts"
    source.write_bytes((ROOT / "tests/host_tool/build/fixtures/panel.dts.fixture").read_bytes())
    dtb = tmp_path / "panel.dtb"
    run_process(
        ["dtc", "-I", "dts", "-O", "dtb", "-i", str(tmp_path), "-o", str(dtb), str(source)],
        name="compile generated MIPI DBI panel timing",
        timeout=15,
        check=True,
    )
    properties = exact_path_properties(dtb, "/panel/panel-timing")["/panel/panel-timing"]
    assert properties == {
        "clock-frequency": struct.pack(">I", 3625000),
        "hactive": struct.pack(">I", width),
        "hback-porch": bytes(4),
        "hfront-porch": bytes(4),
        "hsync-len": bytes(4),
        "vactive": struct.pack(">I", height),
        "vback-porch": bytes(4),
        "vfront-porch": bytes(4),
        "vsync-len": bytes(4),
    }
