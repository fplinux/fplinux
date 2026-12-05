# SPDX-License-Identifier: GPL-2.0-only
"""Host consumers of generated bootstrap names, mode and geometry."""

from __future__ import annotations

import shutil
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.manifests.platform_code import load_platform_module, platform_module_path

from tests import ROOT
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path

RECIPE = load_platform_module(platform_module_path(ROOT, "ums9117", "recipe"))


@pytest.mark.parametrize(("kind", "mode"), [("linux", "linux"), ("uboot-stage0", "uboot")])
def test_make_consumer_receives_selected_names_and_mode(
    tmp_path: Path, kind: str, mode: str
) -> None:
    """A synthetic Make consumer reads the selected settings for either bootstrap kind."""
    target = {
        "adapter": {"backlight_channels": "w"},
        "bootstrap": {
            "kind": kind,
            "image": "selected_stage.bin",
            "map": "obj/selected.map",
            "dtb_destination": "phone.dtb",
        },
        "display": {"width": 240, "height": 320},
    }
    (tmp_path / "settings.make").write_bytes(RECIPE.bootstrap_settings(target))
    consumer = tmp_path / "consumer.make"
    shutil.copyfile(
        ROOT / "tests/host_process/build/fixtures/bootstrap-projection/consumer.make", consumer
    )
    result = run_process(
        ["make", "--no-print-directory", "-f", str(consumer)],
        cwd=tmp_path,
        name="read generated bootstrap settings with Make",
        timeout=10,
        check=True,
    )
    assert result.stdout.splitlines() == [
        "selected_stage",
        "obj/selected.map",
        "phone.dtb",
        mode,
    ]


@pytest.mark.parametrize(
    ("width", "height", "loader_display", "expected"),
    [
        (0, 0, False, "0 0\n"),
        (128, 160, True, "128 160\n"),
        (320, 240, True, "320 240\n"),
        (240, 320, False, "0 0\n"),
    ],
)
def test_ram_main_passes_selected_geometry_to_the_boot_runtime(
    tmp_path: Path, width: int, height: int, *, loader_display: bool, expected: str
) -> None:
    """Run the RAM entry point with selected display geometry and a host runtime stub."""
    generated = tmp_path / "generated"
    generated.mkdir()
    (generated / "fplinux-bootstrap-display.h").write_bytes(
        RECIPE.bootstrap_display_header(
            RECIPE.bootstrap_display(
                {
                    "adapter": {"backlight_channels": "w"} if loader_display else {},
                    "display": {"width": width, "height": height},
                }
            )
        )
    )
    runtime = tmp_path / "ums9117-bootstrap"
    runtime.mkdir()
    shutil.copy2(ROOT / "platforms/ums9117/bootstrap/src/boot-main.h", runtime / "boot-main.h")
    stub = tmp_path / "runtime.c"
    shutil.copyfile(
        ROOT / "tests/host_process/build/fixtures/bootstrap-projection/runtime.c", stub
    )
    executable = tmp_path / "geometry"
    run_process(
        [
            "cc",
            "-std=c99",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-I",
            str(tmp_path),
            "-I",
            str(ROOT / "bootstrap"),
            "-I",
            str(ROOT / "include/fplinux"),
            str(ROOT / "platforms/ums9117/bootstrap/ram/main.c"),
            str(stub),
            "-o",
            str(executable),
        ],
        name="compile target geometry against bootstrap headers",
        timeout=15,
        check=True,
    )
    result = run_process(
        [str(executable)], name="observe target board geometry", timeout=5, check=True
    )
    assert result.stdout == expected
