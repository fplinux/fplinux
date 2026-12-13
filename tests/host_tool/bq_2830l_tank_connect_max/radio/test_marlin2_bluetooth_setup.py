# SPDX-License-Identifier: GPL-2.0-only
"""Host-linked Marlin2 Bluetooth HCI setup and command-timeout callbacks."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path

KERNEL = ROOT / "platforms/ums9117/linux/overlay/drivers/mmc/host/marlin2"
FIXTURES = ROOT / "tests/host_tool/bq_2830l_tank_connect_max/radio"
KERNEL_COMPAT = ROOT / "tests/fixtures/ums9117-kernel"


@pytest.fixture(scope="module")
def bluetooth_host(tmp_path_factory: pytest.TempPathFactory) -> Iterator[Path]:
    """Link the real driver and H4 code with HCI and transport doubles."""
    with c_build_directory(tmp_path_factory, "marlin2-bluetooth-setup") as temporary:
        executable = temporary / "marlin2-bluetooth-setup"
        compile_c(
            executable,
            [
                "-O2",
                "-std=gnu11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-UNDEBUG",
                f"-I{FIXTURES / 'marlin2-bluetooth-setup-compat'}",
                f"-I{KERNEL_COMPAT / 'bluetooth-compat'}",
                f"-I{KERNEL}",
                str(FIXTURES / "marlin2-bluetooth-setup.c"),
                str(KERNEL / "marlin2-bluetooth.c"),
                str(KERNEL / "marlin2-bluetooth-wire.c"),
            ],
            name="compile Marlin2 Bluetooth host callback checks",
            check=True,
        )
        yield executable


def test_setup_submits_dma_safe_buffers_and_releases_them_after_transfer(
    bluetooth_host: Path,
) -> None:
    """HCI and transport are fakes; real setup and H4 code run without physical DMA."""
    result = run_process(
        [str(bluetooth_host)],
        name="run Marlin2 Bluetooth setup host buffer checks",
        timeout=10,
        check=True,
    )
    assert result.stdout == "Marlin2 Bluetooth setup host buffer cases passed\n"


def test_command_timeout_recovers_once_and_power_off_stays_off(
    bluetooth_host: Path,
) -> None:
    """Injected HCI error recovery stays within one explicit power session."""
    result = run_process(
        [str(bluetooth_host), "lifecycle"],
        name="run Marlin2 Bluetooth command-timeout recovery host checks",
        timeout=10,
        check=True,
    )
    assert result.stdout == "Marlin2 Bluetooth command-timeout recovery host cases passed\n"
