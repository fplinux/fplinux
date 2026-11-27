# SPDX-License-Identifier: GPL-2.0-only
"""Session Bluetooth power against a private BlueZ service and held helpers."""

from __future__ import annotations

import os
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.host_tool.gui.support.private_bus import BLUEZ_FAKE, dbus_flags, private_bus
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path

HERE = ROOT / "tests/host_tool/gui/session"
SESSION = ROOT / "alpine/aports/fplinux-session"


@pytest.fixture(scope="module")
def power_test(tmp_path_factory: pytest.TempPathFactory) -> Iterator[Path]:
    cflags, libraries = dbus_flags()
    with c_build_directory(tmp_path_factory, "session-bluetooth-power") as directory:
        executable = directory / "session-bluetooth-power-test"
        compile_c(
            executable,
            [
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                '-DFPLINUX_BLUETOOTH_DEVICES_DIR="platform-devices"',
                '-DFPLINUX_BLUETOOTH_POWER_EXECUTABLE="./fake-bluetooth"',
                '-DFPLINUX_RADIO_SERVICE_EXECUTABLE="./fake-radio-service"',
                f"-I{SESSION}",
                f"-I{ROOT / 'include/fplinux'}",
                f"-I{ROOT / 'tests/host_tool/gui/support'}",
                *cflags,
                str(HERE / "session-bluetooth-power-test.c"),
                str(BLUEZ_FAKE),
                str(SESSION / "session-bluetooth-power.c"),
                str(ROOT / "lib/fplinux-shared/fplinux-bluetooth-start.c"),
                str(ROOT / "lib/fplinux-shared/fplinux-bluez-adapter.c"),
                *libraries,
            ],
            name="compile the Session Bluetooth power controller and private BlueZ peer",
        )
        yield executable


def run_power_test(scenario: str, power_test: Path, tmp_path: Path) -> None:
    with private_bus() as bus:
        result = run_process(
            [str(power_test), scenario],
            name=f"Session Bluetooth power {scenario}",
            timeout=12,
            cwd=tmp_path,
            env=bus.environment(),
            check=True,
        )
    assert result.stdout == "session Bluetooth power: OK\n"


@pytest.mark.parametrize(
    ("scenario", "on_demand"),
    [
        ("lazy-lifecycle", True),
        ("late-adapter", True),
        ("helper-failure", True),
        ("late-power", False),
    ],
)
def test_bluetooth_power_tracks_async_adapter_and_helper(
    scenario: str, power_test: Path, tmp_path: Path, *, on_demand: bool
) -> None:
    if on_demand:
        node = tmp_path / "platform-devices/wcn-controller/of_node"
        node.mkdir(parents=True)
        (node / "bluetooth-config-name").touch()
        (node / "fplinux,bluetooth-start").touch()
        (node.parent / "start").touch()
        (tmp_path / "fake-bluetooth").symlink_to(power_test)
        os.mkfifo(tmp_path / "helper-result")

    run_power_test(scenario, power_test, tmp_path)


@pytest.mark.parametrize(
    "scenario",
    [
        "audio-enable",
        "audio-restore-powered",
        "audio-failure",
        "audio-stop-retry",
        "audio-readiness-timeout",
    ],
)
def test_bluetooth_audio_service_follows_radio_power(
    scenario: str, power_test: Path, tmp_path: Path
) -> None:
    (tmp_path / "fake-radio-service").symlink_to(power_test)
    os.mkfifo(tmp_path / "audio-result")

    run_power_test(scenario, power_test, tmp_path)
