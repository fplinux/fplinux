# SPDX-License-Identifier: GPL-2.0-only
"""Project panel inputs through the generic format or their platform's build adapter."""

from __future__ import annotations

from typing import TYPE_CHECKING, Any, Protocol, cast

from fplinux_cli import common
from fplinux_cli.common import fail
from fplinux_cli.manifests.platform_code import load_platform_module, platform_module_path

if TYPE_CHECKING:
    from collections.abc import Mapping, Sequence
    from pathlib import Path

    from fplinux_cli.manifests.linux import LinuxTarget

_SPDX_TAG = "SPDX" + "-License-Identifier"


class DisplayAdapter(Protocol):
    """Platform projections consumed by the build and its workspace recipe."""

    def display_pins_from_dtb(self, tree: bytes | Path) -> dict[str, Any]:
        """Read the pins needed by the pre-Linux display consumer."""

    def display_brightness_from_dtb(self, tree: bytes | Path) -> dict[str, Any]:
        """Read the brightness configuration needed by the rootfs."""

    def render_bootstrap_display(
        self, panel: dict[str, Any], *, pins: dict[str, Any] | None
    ) -> bytes:
        """Render the selected panel table for the platform bootstrap."""

    def render_linux_display_files(
        self, target: str, display: dict[str, Any], *, dts_directory: str
    ) -> dict[str, bytes]:
        """Render the target's Linux display files."""

    def shared_panel_projection(self, targets: Sequence[LinuxTarget]) -> dict[str, bytes]:
        """Render display files linked by the shared Linux driver."""


def display_adapter_source(platform: str) -> str:
    """Locate the optional build adapter under a validated platform identifier."""
    path = platform_module_path(common.ROOT, platform, "display")
    return path.relative_to(common.ROOT).as_posix()


def load_display_adapter(
    platform: str, *, captured: Mapping[str, bytes] | None = None
) -> DisplayAdapter | None:
    """Load the fixed trusted repository source, or its exact captured bytes."""
    path = platform_module_path(common.ROOT, platform, "display")
    if captured is None:
        if not path.exists() and not path.is_symlink():
            return None
        module = load_platform_module(path)
    else:
        relative = path.relative_to(common.ROOT).as_posix()
        source = captured.get(relative)
        if source is None:
            return None
        module = load_platform_module(path, source=source)
    return cast("DisplayAdapter", module)


def require_display_adapter(platform: str) -> DisplayAdapter:
    """Select the adapter for a platform-owned panel."""
    adapter = load_display_adapter(platform)
    if adapter is None:
        fail(f"platform {platform} has no display build adapter")
    return adapter


def render_bootstrap_display(
    display: dict[str, Any], *, platform: str, pins: dict[str, Any] | None
) -> bytes | None:
    """Render the selected platform panel, if the bootstrap owns one."""
    panel = display["panel"]
    if panel is None or panel["renderer"] != platform:
        return None
    return require_display_adapter(platform).render_bootstrap_display(panel, pins=pins)


def linux_panel_dtsi_name(target: str) -> str:
    """Name the target's generated display-node property include."""
    return f"fplinux-{target}-panel.dtsi"


def render_mipi_dbi_firmware(panel: dict[str, Any]) -> bytes:
    """Encode the Linux panel command file, including its one-byte delays."""
    contents = bytearray(b"MIPI DBI" + b"\0" * 7 + b"\1")
    for step in panel["commands"]:
        if step["command"] or step["data"]:
            contents.extend((step["command"], len(step["data"]), *step["data"]))
        if step["delay_ms"]:
            contents.extend((0, 1, step["delay_ms"]))
    return bytes(contents)


def render_linux_display_files(
    target: str, display: dict[str, Any], *, platform: str, dts_directory: str
) -> dict[str, bytes]:
    """Render target panel data and its Linux DT properties."""
    panel = display["panel"]
    if panel is None:
        return {}
    if panel["renderer"] != "mipi-dbi":
        return require_display_adapter(platform).render_linux_display_files(
            target, display, dts_directory=dts_directory
        )
    compatible = f'"{display["compatible"]}"'
    if display["compatible"] == panel["compatible"]:
        compatible += ', "panel-mipi-dbi-spi"'
    properties = (
        f"// {_SPDX_TAG}: GPL-2.0-only\n"
        "/* Generated from the target panel profile. */\n"
        f"compatible = {compatible};\n"
        'format = "r5g6b5";\n'
        "height-mm = <0>;\n"
        "width-mm = <0>;\n"
        "panel-timing {\n"
        f"\tclock-frequency = <{panel['clock_hz']}>;\n"
        f"\thactive = <{panel['width']}>;\n"
        "\thback-porch = <0>;\n"
        "\thfront-porch = <0>;\n"
        "\thsync-len = <0>;\n"
        f"\tvactive = <{panel['height']}>;\n"
        "\tvback-porch = <0>;\n"
        "\tvfront-porch = <0>;\n"
        "\tvsync-len = <0>;\n"
        "};\n"
    )
    return {
        f"firmware/{display['compatible']}.bin": render_mipi_dbi_firmware(panel),
        f"{dts_directory}/{linux_panel_dtsi_name(target)}": properties.encode("ascii"),
    }


def shared_panel_projection(
    targets: Sequence[LinuxTarget], *, captured: Mapping[str, bytes] | None = None
) -> dict[str, bytes]:
    """Ask each represented platform to generate its shared Linux display files."""
    by_platform: dict[str, list[LinuxTarget]] = {}
    for target in targets:
        by_platform.setdefault(target.config["platform"], []).append(target)
    generated = {}
    for platform, boards in by_platform.items():
        adapter = load_display_adapter(platform, captured=captured)
        if adapter is not None:
            generated.update(adapter.shared_panel_projection(boards))
    return generated
