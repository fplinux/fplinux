# SPDX-License-Identifier: GPL-2.0-only
# ruff: noqa: INP001 -- loaded from the platform's build sources, not a package.
"""Render UMS9117 display data for its bootstrap and Linux drivers."""

from __future__ import annotations

import struct
from itertools import pairwise
from typing import TYPE_CHECKING, Any

from fplinux_cli.build.device_tree import (
    DeviceTreeError,
    exact_path_properties,
    parse_nul_string_list,
)
from fplinux_cli.build.display import linux_panel_dtsi_name
from fplinux_cli.common import fail
from fplinux_cli.manifests.identity import IdentityError, validate_compatible
from fplinux_cli.manifests.values import (
    VALUE_NAME,
    exact_table,
    integer_value,
    nonempty_string,
    string_array,
)

if TYPE_CHECKING:
    from collections.abc import Mapping, Sequence
    from pathlib import Path

    from fplinux_cli.manifests.linux import LinuxTarget

_SPDX_TAG = "SPDX" + "-License-Identifier"
_COPYRIGHT_TAG = "SPDX" + "-FileCopyrightText"
_SYMBOL_ESCAPES = str.maketrans({"-": "_2d", ".": "_2e", "_": "_5f"})
_SPI_MODES = {
    "9bit": "UMS9117_DRM_SPI_9BIT",
    "raw16": "UMS9117_DRM_SPI_RAW16",
    "dual-data": "UMS9117_DRM_SPI_DUAL_DATA",
}
_DISPLAY_PATH = "/soc/display@20800000"
_DRM_DIRECTORY = "drivers/gpu/drm/ums9117"


def _panel_compatible(value: object, label: str) -> str:
    try:
        compatible = validate_compatible(value, label)
    except IdentityError as error:
        fail(str(error))
    if len(compatible) > 127:
        fail(f"{label} must fit in 127 characters")
    return compatible


def normalize_panel_compatible(value: object) -> str:
    """Validate a board's UMS9117 panel compatible."""
    return _panel_compatible(value, "target display compatible")


def _commands(value: object, name: str) -> list[dict[str, Any]]:
    if not isinstance(value, list):
        fail(f"{name} must be an array")
    result: list[dict[str, Any]] = []
    for index, raw in enumerate(value):
        label = f"{name}[{index}]"
        if not isinstance(raw, dict) or not raw or set(raw) - {"command", "data", "delay_ms"}:
            fail(f"{label} must contain command, data and/or delay_ms")
        if "command" not in raw and (set(raw) != {"delay_ms"} or not raw["delay_ms"]):
            fail(f"{label} without a command must contain a nonzero delay_ms")
        command = integer_value(raw.get("command", 0), f"{label} command", bounds=(0, 255))
        delay_ms = integer_value(raw.get("delay_ms", 0), f"{label} delay_ms", bounds=(0, 8191))
        data = raw.get("data", [])
        if not isinstance(data, list) or len(data) > 16:
            fail(f"{label} data must contain at most 16 bytes")
        for byte_index, byte in enumerate(data):
            integer_value(byte, f"{label} data[{byte_index}]", bounds=(0, 255))
        if command == 0 and not data and not delay_ms:
            fail(f"{label} must send a command or wait")
        result.append({"command": command, "data": data, "delay_ms": delay_ms})
    return result


def _drm_panel(raw: object) -> dict[str, Any]:
    label = "target display panel linux.drm"
    required = {"compatible", "name", "reset_phase_ms", "lcdc_ctrl_set", "lcdc_ctrl_clear"}
    optional_u16 = {
        "reset_release_ms",
        "wake_reset_phase_ms",
        "display_off_ms",
        "sleep_in_ms",
        "sleep_out_ms",
        "spi_frame_clock_divider",
        "spi_init_clock_divider",
    }
    optional = optional_u16 | {"spi_mode"}
    present = optional.intersection(raw) if isinstance(raw, dict) else set()
    drm = exact_table(raw, required | present, label)
    drm["compatible"] = _panel_compatible(drm["compatible"], f"{label} compatible")
    name = nonempty_string(drm["name"], f"{label} name")
    if VALUE_NAME.fullmatch(name) is None:
        fail(f"{label} name must be a profile name")
    integer_value(drm["reset_phase_ms"], f"{label} reset_phase_ms", bounds=(0, 0xFFFF))
    for field in ("lcdc_ctrl_set", "lcdc_ctrl_clear"):
        integer_value(drm[field], f"{label} {field}", bounds=(0, 0xFFFFFFFF))
    for field in sorted(optional_u16):
        drm[field] = integer_value(drm.get(field, 0), f"{label} {field}", bounds=(0, 0xFFFF))
    spi_mode = drm.get("spi_mode", "9bit")
    if spi_mode not in ("9bit", "raw16", "dual-data"):
        fail(f"{label} spi_mode must be 9bit, raw16 or dual-data")
    drm["spi_mode"] = spi_mode
    return drm


def normalize_panel(raw: dict[str, Any]) -> dict[str, Any]:
    """Validate the panel profile consumed by the UMS9117 display drivers."""
    if "renderer" in raw:
        fail("target display panel renderer must be mipi-dbi when specified")
    panel = exact_table(
        raw,
        {
            "width",
            "height",
            "id",
            "id_mask",
            "memory_access",
            "transport",
            "license",
            "copyright",
            "commands",
            "bootstrap",
            "linux",
            *({"dbi"} if "dbi" in raw else set()),
        },
        "target display panel",
    )
    for field in ("id", "id_mask"):
        integer_value(panel[field], f"target display panel {field}", bounds=(0, 0xFFFFFFFF))
    integer_value(panel["memory_access"], "target display panel memory_access", bounds=(0, 255))
    if panel["transport"] not in {"spi", "dbi"}:
        fail("target display panel transport must be spi or dbi")
    if panel["license"] not in {"GPL-2.0-only", "GPL-2.0-only AND Unlicense"}:
        fail("target display panel license is unsupported")
    string_array(panel["copyright"], "target display panel copyright", allow_empty=True)
    panel["commands"] = _commands(panel["commands"], "target display panel commands")
    raw_bootstrap = panel["bootstrap"]
    bootstrap = exact_table(
        raw_bootstrap,
        {
            "spi_hz",
            "prepare_pins",
            "commands_after",
            "sender",
            *(
                {"loader_spi_mode"}
                if isinstance(raw_bootstrap, dict) and "loader_spi_mode" in raw_bootstrap
                else set()
            ),
            *(
                {"reset_ms"}
                if isinstance(raw_bootstrap, dict) and "reset_ms" in raw_bootstrap
                else set()
            ),
        },
        "target display panel bootstrap",
    )
    integer_value(
        bootstrap["spi_hz"], "target display panel bootstrap spi_hz", bounds=(0, 0xFFFFFFFF)
    )
    if "loader_spi_mode" in bootstrap:
        integer_value(
            bootstrap["loader_spi_mode"],
            "target display panel bootstrap loader_spi_mode",
            bounds=(0, 3),
        )
    if bootstrap["sender"] not in ("default", "spi-8bit", "spi-fifo-8bit"):
        fail("target display panel bootstrap sender is unsupported")
    if panel["transport"] != "spi" and bootstrap["sender"] != "default":
        fail("target display panel bootstrap sender requires SPI transport")
    if type(bootstrap["prepare_pins"]) is not bool:
        fail("target display panel bootstrap prepare_pins must be a boolean")
    if "reset_ms" in bootstrap:
        integer_value(
            bootstrap["reset_ms"], "target display panel bootstrap reset_ms", bounds=(0, 65535)
        )
    linux = exact_table(
        panel["linux"],
        {"commands_after", "cold_finish", "wake_finish", "drm"},
        "target display panel linux",
    )
    linux["drm"] = _drm_panel(linux["drm"])
    for field in ("commands_after", "cold_finish"):
        linux[field] = _commands(linux[field], f"target display panel linux {field}")
    linux["wake_finish"] = (
        linux["cold_finish"]
        if linux["wake_finish"] == "cold_finish"
        else _commands(linux["wake_finish"], "target display panel linux wake_finish")
    )
    bootstrap["commands_after"] = (
        linux["cold_finish"]
        if bootstrap["commands_after"] == "cold_finish"
        else _commands(
            bootstrap["commands_after"], "target display panel bootstrap commands_after"
        )
    )
    if panel["transport"] == "dbi":
        dbi = exact_table(panel.get("dbi"), {"timing_ns"}, "target display panel dbi")
        timing = dbi["timing_ns"]
        if not isinstance(timing, list) or len(timing) != 6:
            fail("target display panel dbi timing_ns must contain six values")
        for index, value in enumerate(timing):
            integer_value(value, f"target display panel dbi timing_ns[{index}]", bounds=(0, 255))
    elif "dbi" in panel:
        fail("target display panel spi transport must not contain dbi timing")
    panel["renderer"] = "ums9117"
    return panel


def display_pins_from_dtb(tree: bytes | Path) -> dict[str, Any]:
    """Extract the display pin writes in their declared order from a board DTB."""
    path = _DISPLAY_PATH
    node = exact_path_properties(tree, path)[path]
    names = parse_nul_string_list(node.get("reg-names", b""), f"{path} reg-names")
    registers = node.get("reg", b"")
    if len(registers) != len(names) * 8 or len(names) != len(set(names)):
        raise DeviceTreeError(f"{path} reg and reg-names do not describe unique 32-bit resources")
    resources = dict(zip(names, struct.iter_unpack(">II", registers), strict=True))
    result: dict[str, Any] = {}
    for group, suffix in (("control", ""), ("data", "-data")):
        mux_name = f"pinmux{suffix}"
        conf_name = f"pinconf{suffix}"
        if group == "data" and mux_name not in resources and conf_name not in resources:
            continue
        if mux_name not in resources or conf_name not in resources:
            raise DeviceTreeError(f"{path} lacks {group} pin resources")
        mux_address, mux_size = resources[mux_name]
        conf_address, conf_size = resources[conf_name]
        if not 0x402A0000 <= mux_address < 0x402A0400 or conf_address != mux_address + 0x400:
            raise DeviceTreeError(f"{path} {group} pin resources are outside the expected banks")
        values: dict[str, tuple[int, ...]] = {}
        for name in (mux_name, conf_name):
            for kind in ("offsets", "values"):
                key = f"sprd,{name}-{kind}"
                raw = node.get(key, b"")
                if not raw or len(raw) % 4:
                    raise DeviceTreeError(f"{path} {key} is not a nonempty u32 array")
                values[f"{name}-{kind}"] = tuple(
                    value for (value,) in struct.iter_unpack(">I", raw)
                )
        mux_offsets = values[f"{mux_name}-offsets"]
        conf_offsets = values[f"{conf_name}-offsets"]
        mux_values = values[f"{mux_name}-values"]
        conf_values = values[f"{conf_name}-values"]
        if (
            mux_offsets != conf_offsets
            or len(mux_offsets) != len(mux_values)
            or len(mux_offsets) != len(conf_values)
            or len(set(mux_offsets)) != len(mux_offsets)
            or any(offset % 4 or offset + 4 > min(mux_size, conf_size) for offset in mux_offsets)
        ):
            raise DeviceTreeError(f"{path} {group} pin offsets and values do not match")
        result[f"{group}_base"] = mux_address - 0x402A0000
        result[group] = [
            list(pin) for pin in zip(mux_offsets, mux_values, conf_values, strict=True)
        ]
    return result


def display_brightness_from_dtb(tree: bytes | Path) -> dict[str, Any]:
    """Extract the board backlight device and userspace brightness steps."""
    path = _DISPLAY_PATH
    node = exact_path_properties(tree, path)[path]
    names = parse_nul_string_list(
        node.get("fplinux,backlight-name", b""), f"{path} fplinux,backlight-name"
    )
    if len(names) != 1 or names[0] in {".", ".."} or VALUE_NAME.fullmatch(names[0]) is None:
        raise DeviceTreeError(f"{path} fplinux,backlight-name must be a device name")
    raw = node.get("fplinux,brightness-levels", b"")
    if len(raw) != 11 * 4:
        raise DeviceTreeError(f"{path} fplinux,brightness-levels must contain 11 u32 values")
    levels = [value for (value,) in struct.iter_unpack(">I", raw)]
    if levels[0] != 0 or levels[-1] > 65535 or any(a >= b for a, b in pairwise(levels)):
        raise DeviceTreeError(
            f"{path} fplinux,brightness-levels must start at 0 "
            "and strictly ascend to at most 65535"
        )
    return {"backlight": names[0], "levels": levels}


def _header(panel: dict[str, Any]) -> list[str]:
    lines = [f"/* {_SPDX_TAG}: {panel['license']} */"]
    lines.extend(f"/* {_COPYRIGHT_TAG}: {name} */" for name in panel["copyright"])
    return [*lines, "/* Generated from the selected panel profile. */", ""]


def render_bootstrap_display(panel: dict[str, Any], *, pins: dict[str, Any] | None) -> bytes:
    """Render data included by the target's existing bootstrap hooks."""
    lines = _header(panel)
    bootstrap = panel["bootstrap"]
    lines.append(f"#define FPLINUX_LCD_SPI {int(panel['transport'] == 'spi')}")
    senders = {
        "spi-8bit": "UMS9117_LCD_SENDER_SPI_8BIT",
        "spi-fifo-8bit": "UMS9117_LCD_SENDER_SPI_FIFO_8BIT",
    }
    if bootstrap["sender"] != "default":
        lines.append(f"#define FPLINUX_LCD_SENDER {senders[bootstrap['sender']]}")
    if "reset_ms" in bootstrap:
        lines.append(f"#define FPLINUX_LCD_INIT_RESET_MS {bootstrap['reset_ms']}")
    if bootstrap["prepare_pins"]:
        if pins is None:
            fail("bootstrap display requires board pin data")
        lines.extend(
            [
                "",
                '#include "panel-pads.h"',
                "",
                "static const struct ums9117_bootstrap_panel_pad fplinux_panel_pads[] = {",
            ]
        )
        for group in ("control", "data"):
            if group not in pins:
                continue
            for offset, mux, config in pins[group]:
                address = pins[f"{group}_base"] + offset
                lines.append(f"\t{{ 0x{address:03x}, 0x{mux:08x} }},")
                lines.append(f"\t{{ 0x{address + 0x400:03x}, 0x{config:08x} }},")
        lines.extend(
            [
                "};",
                "",
                "#define FPLINUX_LCD_PREPARE() \\",
                "\tums9117_bootstrap_prepare_panel_pads(fplinux_panel_pads, \\",
                "\t\tsizeof(fplinux_panel_pads) / sizeof(fplinux_panel_pads[0]))",
            ]
        )
    lines.extend(["", "static const uint8_t fplinux_panel_init[] = {"])
    for step in [*panel["commands"], *bootstrap["commands_after"]]:
        if step["command"] or step["data"]:
            payload = ", ".join(f"0x{byte:02x}" for byte in step["data"])
            line = f"\tLCM_CMD(0x{step['command']:02x}, {len(step['data'])}),"
            if payload:
                line += f" {payload},"
            lines.append(line)
        if step["delay_ms"]:
            lines.append(f"\tLCM_DELAY({step['delay_ms']}),")
    lines.extend(
        ["\tLCM_END,", "};", "", "static const lcd_config_t lcd_config_t117[] = {", "\t{"]
    )
    timing = panel["dbi"]["timing_ns"] if panel["transport"] == "dbi" else [0] * 6
    lines.extend(
        [
            f"\t\t0x{panel['id']:x}, 0x{panel['id_mask']:x},",
            f"\t\t{panel['width']}, {panel['height']}, 0x{panel['memory_access']:02x},",
            "\t\t{ " + ", ".join(map(str, timing)) + " },",
            f"\t\t{{ {bootstrap['spi_hz']} }},",
            "\t\tfplinux_panel_init,",
            "\t},",
            "};",
            "",
        ]
    )
    return "\n".join(lines).encode("ascii")


def _linux_commands(name: str, commands: list[dict[str, Any]]) -> list[str]:
    lines = [f"static const struct ums9117_drm_command {name}[] = {{"]
    for step in commands:
        payload = ", ".join(f"0x{byte:02x}" for byte in step["data"])
        lines.append(
            f"\t{{ 0x{step['command']:02x}, {len(step['data'])}, "
            f"{step['delay_ms']}, {{ {payload} }} }},"
        )
    return [*lines, "};", ""]


def _linux_panel_header_name(target: str) -> str:
    return f"fplinux-{target}-panel.h"


def _linux_panel_symbol(target: str) -> str:
    """Keep punctuation distinct when mapping validated target names to C identifiers."""
    return f"fplinux_{target.translate(_SYMBOL_ESCAPES)}_panel"


def _render_panel_profile(target: str, panel: dict[str, Any]) -> bytes:
    lines = _header(panel)
    lines.extend(["#include <linux/kernel.h>", "", '#include "ums9117-drm.h"', ""])

    symbol = _linux_panel_symbol(target)
    linux = panel["linux"]
    command_tables = (
        ("init", [*panel["commands"], *linux["commands_after"]]),
        ("init_finish", linux["cold_finish"]),
        ("wake_finish", linux["wake_finish"]),
    )
    commands_initializers = []
    for field, commands in command_tables:
        if not commands:
            continue
        name = f"{symbol}_{field}"
        lines.extend(_linux_commands(name, commands))
        commands_initializers.extend(
            [f"\t.{field} = {name},", f"\t.{field}_count = ARRAY_SIZE({name}),"]
        )

    drm = linux["drm"]
    transport = (
        "UMS9117_DRM_TRANSPORT_SPI1"
        if panel["transport"] == "spi"
        else "UMS9117_DRM_TRANSPORT_LCM_DBI"
    )
    lines.extend(
        [
            f"static const struct ums9117_drm_profile {symbol} = {{",
            f'\t.name = "{drm["name"]}",',
            f"\t.transport = {transport},",
            *commands_initializers,
            f"\t.width = {panel['width']},",
            f"\t.height = {panel['height']},",
            f"\t.reset_phase_ms = {drm['reset_phase_ms']},",
        ]
    )
    for field in (
        "reset_release_ms",
        "wake_reset_phase_ms",
        "display_off_ms",
        "sleep_in_ms",
        "sleep_out_ms",
        "spi_frame_clock_divider",
        "spi_init_clock_divider",
    ):
        if field in drm:
            lines.append(f"\t.{field} = {drm[field]},")
    lines.append(f"\t.spi_mode = {_SPI_MODES[drm.get('spi_mode', '9bit')]},")
    lines.extend(
        [
            f"\t.lcdc_ctrl_set = 0x{drm['lcdc_ctrl_set']:x},",
            f"\t.lcdc_ctrl_clear = 0x{drm['lcdc_ctrl_clear']:x},",
            "};",
            "",
        ]
    )
    return "\n".join(lines).encode("ascii")


def render_panel_matches(matches: Mapping[str, str]) -> bytes:
    """Render compatible-to-profile selections for the common driver."""
    lines = [f"/* {_SPDX_TAG}: GPL-2.0-only */", "#include <linux/of.h>", ""]
    lines.extend(
        f'#include "{_linux_panel_header_name(target)}"'
        for target in sorted(set(matches.values()))
    )
    entries = []
    for compatible, target in sorted(matches.items()):
        entries.extend(
            [
                "\t{",
                f'\t\t.compatible = "{compatible}",',
                f"\t\t.data = &{_linux_panel_symbol(target)},",
                "\t},",
            ]
        )
    if entries:
        lines.append("")
    lines.extend(["static const struct of_device_id ums9117_drm_of_match[] = {", *entries])
    lines.extend(["\t{ }", "};", ""])
    return "\n".join(lines).encode("ascii")


def render_linux_display_files(
    target: str, display: dict[str, Any], *, dts_directory: str
) -> dict[str, bytes]:
    """Render target panel data and its Linux DT properties."""
    panel = display["panel"]
    compatible = display.get("compatible", panel["linux"]["drm"]["compatible"])
    properties = [
        f"// {_SPDX_TAG}: GPL-2.0-only",
        "/* Generated from the target panel profile. */",
        f'compatible = "{compatible}";',
    ]
    if panel["transport"] == "dbi":
        values = " ".join(map(str, panel["dbi"]["timing_ns"]))
        properties.append(f"sprd,dbi-timing-ns = <{values}>;")
    dtsi = ("\n".join(properties) + "\n").encode("ascii")
    return {
        f"{dts_directory}/{linux_panel_dtsi_name(target)}": dtsi,
    }


def shared_panel_projection(targets: Sequence[LinuxTarget]) -> dict[str, bytes]:
    """Render the driver's match table and only the profiles it includes."""
    components: dict[str, tuple[str, dict[str, Any]]] = {}
    matches: dict[str, str] = {}
    for target in targets:
        display = target.config["display"]
        panel = display["panel"]
        if panel is None or panel["renderer"] != "ums9117":
            continue
        compatible = panel["linux"]["drm"]["compatible"]
        previous = components.get(compatible)
        if previous is None:
            components[compatible] = (target.name, panel)
            representative = target.name
        else:
            previous_target, previous_panel = previous
            if previous_panel != panel:
                fail(
                    f"conflicting UMS9117 panel profiles for {compatible!r}: "
                    f"{previous_target} and {target.name}"
                )
            representative = previous_target
        chosen = display.get("compatible", compatible)
        previous_representative = matches.get(chosen)
        if previous_representative is not None and previous_representative != representative:
            fail(
                f"conflicting UMS9117 panel profiles for {chosen!r}: "
                f"{previous_representative} and {target.name}"
            )
        matches[chosen] = representative
    generated = {
        f"{_DRM_DIRECTORY}/fplinux-ums9117-panel-matches.h": render_panel_matches(matches)
    }
    for target_name, panel in components.values():
        name = f"{_DRM_DIRECTORY}/{_linux_panel_header_name(target_name)}"
        generated[name] = _render_panel_profile(target_name, panel)
    return generated
