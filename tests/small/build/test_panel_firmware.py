# SPDX-License-Identifier: GPL-2.0-only
"""Generated panel firmware selection and synthetic kernel-image verification."""

from __future__ import annotations

from typing import TYPE_CHECKING, Any

import pytest
from fplinux_cli.build.display import render_linux_display_files
from fplinux_cli.build.kernel.configuration import prepare_builtin_firmware
from fplinux_cli.manifests.display import load_display

from tests.fixtures.display import (
    mipi_dbi_display as mipi_dbi_display,  # noqa: PLC0414 -- pytest fixture export.
)
from tests.fixtures.display import (
    mipi_dbi_source as mipi_dbi_source,  # noqa: PLC0414 -- pytest fixture export.
)
from tests.fixtures.display import (
    panel_profile as panel_profile,  # noqa: PLC0414 -- pytest fixture export.
)
from tests.fixtures.display import (
    panel_root as panel_root,  # noqa: PLC0414 -- pytest fixture export.
)

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture
def panel_linux_source(tmp_path: Path, mipi_dbi_display: dict[str, Any]) -> Path:
    """Stage the panel files emitted by the ordinary prepared-Linux producer."""
    source = tmp_path / "linux"
    files = render_linux_display_files(
        "demo", mipi_dbi_display, platform="sc9820e", dts_directory="dts"
    )
    for relative, contents in files.items():
        path = source / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(contents)
    return source


def test_generated_panel_firmware_is_selected_and_accepted_inside_a_ram_kernel(
    tmp_path: Path, mipi_dbi_display: dict[str, Any], panel_linux_source: Path
) -> None:
    target_config = {"display": mipi_dbi_display, "linux": {"root": {"kind": "initramfs"}}}
    selected = prepare_builtin_firmware(
        target_config, source=panel_linux_source, work=tmp_path / "work"
    )
    arguments = selected.kconfig_arguments()
    assert arguments == [
        "--set-str",
        "EXTRA_FIRMWARE",
        "demo,panel.bin",
        "--set-str",
        "EXTRA_FIRMWARE_DIR",
        str(tmp_path / "work/builtin-firmware"),
    ]
    expected = b"MIPI DBI\0\0\0\0\0\0\0\1\x11\0\0\1\x78\x3a\1\x55\x29\0"
    assert (panel_linux_source / "firmware/demo,panel.bin").read_bytes() == expected
    assert (tmp_path / "work/builtin-firmware/demo,panel.bin").read_bytes() == expected
    config = tmp_path / ".config"
    config.write_text(
        'CONFIG_EXTRA_FIRMWARE="demo,panel.bin"\n'
        f'CONFIG_EXTRA_FIRMWARE_DIR="{tmp_path / "work/builtin-firmware"}"\n',
        encoding="ascii",
    )
    vmlinux = tmp_path / "vmlinux"
    vmlinux.write_bytes(b"kernel prefix" + expected + b"kernel suffix")

    selected.verify(config, vmlinux)


def test_reused_mipi_component_selects_each_boards_derived_firmware(
    tmp_path: Path, mipi_dbi_source: bytes
) -> None:
    panel = "platforms/demo/panels/test-panel.toml"
    for board, compatible, expected_compatible in (
        ("first", "demo,panel", '"demo,panel", "panel-mipi-dbi-spi"'),
        ("second", "board,special-panel", '"board,special-panel"'),
    ):
        raw = {"panel": panel, "boot_font": "6x8"}
        if board == "second":
            raw["compatible"] = compatible
        display = load_display(board, raw, captured={panel: mipi_dbi_source})
        generated = render_linux_display_files(
            board, display, platform="sc9820e", dts_directory="dts"
        )
        source = tmp_path / board / "source"
        firmware = source / "firmware" / f"{compatible}.bin"
        firmware.parent.mkdir(parents=True)
        firmware.write_bytes(generated[f"firmware/{compatible}.bin"])
        selected = prepare_builtin_firmware(
            {"display": display, "linux": {"root": {"kind": "initramfs"}}},
            source=source,
            work=tmp_path / board / "work",
        )
        assert selected.kconfig_arguments() == [
            "--set-str",
            "EXTRA_FIRMWARE",
            f"{compatible}.bin",
            "--set-str",
            "EXTRA_FIRMWARE_DIR",
            str(tmp_path / board / "work/builtin-firmware"),
        ]
        assert firmware.read_bytes() == b"MIPI DBI\0\0\0\0\0\0\0\1\x11\0\0\1\x78\x3a\1\x55\x29\0"
        assert (
            f"compatible = {expected_compatible};".encode()
            in generated[f"dts/fplinux-{board}-panel.dtsi"]
        )


@pytest.mark.parametrize(
    ("firmware", "directory", "embedded", "diagnostic"),
    [
        ("other.bin", "builtin-firmware", True, "configuration lost"),
        ("demo,panel.bin", "other", True, "configuration lost"),
        ("demo,panel.bin", "builtin-firmware", False, "does not embed"),
    ],
)
def test_panel_firmware_verifier_rejects_missing_selection_or_bytes(  # noqa: PLR0913 -- configuration and artifact expectations remain explicit.
    tmp_path: Path,
    mipi_dbi_display: dict[str, Any],
    panel_linux_source: Path,
    firmware: str,
    directory: str,
    *,
    embedded: bool,
    diagnostic: str,
) -> None:
    selected = prepare_builtin_firmware(
        {"display": mipi_dbi_display, "linux": {"root": {"kind": "initramfs"}}},
        source=panel_linux_source,
        work=tmp_path,
    )
    config = tmp_path / ".config"
    config.write_text(
        f'CONFIG_EXTRA_FIRMWARE="{firmware}"\n'
        f'CONFIG_EXTRA_FIRMWARE_DIR="{tmp_path / directory}"\n',
        encoding="ascii",
    )
    vmlinux = tmp_path / "vmlinux"
    vmlinux.write_bytes(
        b"prefix"
        + (b"MIPI DBI\0\0\0\0\0\0\0\1\x11\0\0\1\x78\x3a\1\x55\x29\0" if embedded else b"")
        + b"suffix"
    )
    with pytest.raises(SystemExit, match=diagnostic):
        selected.verify(config, vmlinux)


def test_ram_kernel_rejects_additional_firmware_beside_the_generated_panel(
    tmp_path: Path, mipi_dbi_display: dict[str, Any], panel_linux_source: Path
) -> None:
    config = tmp_path / ".config"
    config.write_text(
        'CONFIG_EXTRA_FIRMWARE="demo,panel.bin phone-profile.bin"\n'
        f'CONFIG_EXTRA_FIRMWARE_DIR="{tmp_path / "builtin-firmware"}"\n',
        encoding="ascii",
    )
    selected = prepare_builtin_firmware(
        {"display": mipi_dbi_display, "linux": {"root": {"kind": "initramfs"}}},
        source=panel_linux_source,
        work=tmp_path,
    )
    vmlinux = tmp_path / "vmlinux"
    vmlinux.write_bytes(b"prefixMIPI DBI\0\0\0\0\0\0\0\1\x11\0\0\1\x78\x3a\1\x55\x29\0suffix")
    with pytest.raises(SystemExit, match="configuration lost"):
        selected.verify(config, vmlinux)


def test_ums9117_panel_does_not_add_builtin_firmware(
    tmp_path: Path, panel_display: dict[str, Any]
) -> None:
    selected = prepare_builtin_firmware(
        {"display": panel_display, "linux": {"root": {"kind": "initramfs"}}},
        source=tmp_path,
        work=tmp_path,
    )
    assert selected.files == ()
    config = tmp_path / ".config"
    config.write_text('CONFIG_EXTRA_FIRMWARE=""\n', encoding="ascii")
    selected.verify(config, tmp_path / "unused-vmlinux")
