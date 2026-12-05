# SPDX-License-Identifier: GPL-2.0-only
"""Load component panel commands and shared electrical settings."""

from __future__ import annotations

import re
import tomllib
from typing import TYPE_CHECKING, Any

from fplinux_cli import common
from fplinux_cli.common import fail, load_toml
from fplinux_cli.manifests.identity import IdentityError, validate_compatible
from fplinux_cli.manifests.platform_code import load_platform_module, platform_module_path
from fplinux_cli.manifests.values import (
    TARGET_NAME,
    VALUE_NAME,
    exact_table,
    integer_value,
    nonempty_string,
    relative_value,
)

if TYPE_CHECKING:
    from collections.abc import Mapping
    from pathlib import Path


def display_backlight_name(brightness: object) -> str | None:
    """Return the device name shared by Linux and userspace, if declared."""
    if brightness is None:
        return None
    table = exact_table(brightness, {"backlight", "levels"}, "target display_brightness")
    name = nonempty_string(table["backlight"], "target display_brightness backlight")
    if name in {".", ".."} or VALUE_NAME.fullmatch(name) is None:
        fail("target display_brightness backlight must be a device name")
    return name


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


def _mipi_dbi_panel(raw: dict[str, Any]) -> dict[str, Any]:
    panel = exact_table(
        raw,
        {"renderer", "compatible", "width", "height", "clock_hz", "commands"},
        "target display MIPI DBI panel",
    )
    for field in ("width", "height"):
        integer_value(panel[field], f"target display panel {field}", bounds=(1, 65535))
    integer_value(panel["clock_hz"], "target display panel clock_hz", bounds=(1, 0xFFFFFFFF))
    panel["compatible"] = _mipi_dbi_compatible(
        panel["compatible"], "target display panel compatible"
    )
    panel["commands"] = _commands(panel["commands"], "target display panel commands")
    if not panel["commands"]:
        fail("target display MIPI DBI panel must contain commands")
    for step in panel["commands"]:
        if step["command"] == 0 and step["data"]:
            fail("target display MIPI DBI command 0 parameters are reserved for delays")
        if step["delay_ms"] > 255:
            fail("target display MIPI DBI delay_ms must fit in one byte")
    return panel


def _mipi_dbi_compatible(value: object, label: str) -> str:
    try:
        compatible = validate_compatible(value, label)
    except IdentityError as error:
        fail(str(error))
    # The panel driver stores its firmware lookup name in a 40-byte buffer.
    if len(compatible) + 4 > 39 or re.fullmatch(r"[a-z0-9][a-z0-9,._-]*", compatible) is None:
        fail(f"{label} must produce a MIPI DBI firmware filename of at most 39 characters")
    return compatible


def _display_result(panel: dict[str, Any], boot_font: str, source: str) -> dict[str, Any]:
    return {
        "width": panel["width"],
        "height": panel["height"],
        "boot_font": boot_font,
        "panel": panel,
        "source": source,
    }


def load_display(
    target: str,
    raw: object,
    *,
    platform: str | None = None,
    root: Path | None = None,
    captured: Mapping[str, bytes] | None = None,
) -> dict[str, Any]:
    """Normalize a panel profile, or zero geometry for a headless target."""
    if TARGET_NAME.fullmatch(target) is None:
        fail(f"invalid target name: {target}")
    if raw is None:
        raw = {"boot_font": "6x8"}
    display = exact_table(
        raw,
        {"boot_font"} | ({"panel", "compatible"} & set(raw) if isinstance(raw, dict) else set()),
        "target display",
    )
    boot_font = nonempty_string(display["boot_font"], "target display boot_font")
    if boot_font not in {"6x8", "7x14"}:
        fail("target display boot_font must be 6x8 or 7x14")
    if "panel" not in display:
        if "compatible" in display:
            fail("target display identity requires a panel")
        return {"width": 0, "height": 0, "boot_font": boot_font, "panel": None, "source": None}
    source = relative_value(display["panel"], "target display panel")
    path = (root if root is not None else common.ROOT) / source
    if captured is None:
        if path.is_symlink() or not path.is_file():
            fail(f"target display panel is missing or invalid: {path}")
        panel_raw = load_toml(path)
    else:
        relative = source
        contents = captured.get(relative)
        if contents is None:
            fail(f"target display panel is missing from captured sources: {relative}")
        try:
            panel_raw = tomllib.loads(contents.decode("utf-8"))
        except (UnicodeDecodeError, tomllib.TOMLDecodeError) as error:
            fail(f"invalid TOML in {relative}: {error}")
    if panel_raw.get("renderer") == "mipi-dbi":
        panel = _mipi_dbi_panel(panel_raw)
        compatible = _mipi_dbi_compatible(
            display.get("compatible", panel["compatible"]), "target display compatible"
        )
        result = _display_result(panel, boot_font, source)
        result["compatible"] = compatible
        return result
    if platform is None:
        fail("target display panel requires a platform display adapter")
    source_root = root if root is not None else common.ROOT
    adapter_path = platform_module_path(source_root, platform, "display")
    if captured is None:
        adapter = load_platform_module(adapter_path)
    else:
        adapter_relative = adapter_path.relative_to(source_root).as_posix()
        adapter_source = captured.get(adapter_relative)
        if adapter_source is None:
            fail(f"platform display adapter is missing from captured sources: {adapter_relative}")
        adapter = load_platform_module(adapter_path, source=adapter_source)
    panel = adapter.normalize_panel(panel_raw)
    for field in ("width", "height"):
        integer_value(panel[field], f"target display panel {field}", bounds=(1, 65535))
    result = _display_result(panel, boot_font, source)
    if "compatible" in display:
        normalize_compatible = getattr(adapter, "normalize_panel_compatible", None)
        if not callable(normalize_compatible):
            fail("target display compatible requires a platform adapter that supports overrides")
        result["compatible"] = normalize_compatible(display["compatible"])
    return result
