# SPDX-License-Identifier: GPL-2.0-only
"""Discoverability mode client against a private D-Bus peer."""

from __future__ import annotations

from typing import TYPE_CHECKING

from tests import ROOT
from tests.c_harness import compile_c
from tests.host_tool.gui.support.private_bus import dbus_flags, private_bus
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


def _run_discoverable_client(
    tmp_path: Path,
    source: str,
    expected: str,
    name: str,
    extra_flags: tuple[str, ...] = (),
) -> None:
    here = ROOT / "tests/host_tool/gui/system"
    executable = tmp_path / source.removesuffix("-test.c")
    cflags, libraries = dbus_flags()
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{ROOT / 'include/fplinux'}",
            f"-I{here}",
            *cflags,
            str(here / source),
            str(here / "fake-discoverable.c"),
            str(ROOT / "lib/fplinux-shared/fplinux-bluez-adapter.c"),
            *libraries,
            *extra_flags,
        ],
        name=name,
    )
    with private_bus() as bus:
        result = run_process(
            [str(executable)],
            name=name,
            timeout=60,
            env=bus.environment(),
            check=True,
        )
    assert expected in result.stdout


def test_discoverable_modes_and_external_changes(tmp_path: Path) -> None:
    _run_discoverable_client(
        tmp_path,
        "bluez-discoverable-test.c",
        "DISCOVERABLE-CLIENT PASS",
        "compile discoverable-mode client test",
    )


def test_repeated_timed_selection_boundaries(tmp_path: Path) -> None:
    _run_discoverable_client(
        tmp_path,
        "bluez-visibility-repeat-test.c",
        "VISIBILITY-REPEAT PASS",
        "compile repeated timed visibility client test",
        ("-Wl,--wrap=clock_gettime",),
    )
