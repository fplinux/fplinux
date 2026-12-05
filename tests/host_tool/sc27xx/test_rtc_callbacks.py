# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the patched RTC driver through registered callbacks and a PMIC regmap."""

from __future__ import annotations

import os
import shutil
from typing import TYPE_CHECKING

import pytest
from fplinux_cli.build.kernel.prepare import integration_inputs
from fplinux_cli.build.kernel.projection import patch_destinations
from fplinux_cli.manifests.platforms import load_platform
from fplinux_cli.manifests.targets import load_target

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path

FIXTURES = ROOT / "tests/host_tool/sc27xx"


@pytest.fixture(scope="module")
def rtc_callbacks(tmp_path_factory: pytest.TempPathFactory) -> Iterator[dict[str, Path]]:
    """Link each registered platform RTC projection with host subsystem substitutes."""
    with c_build_directory(tmp_path_factory, "sc27xx-rtc") as directory:
        environment = os.environ.copy()
        for name in ("GIT_DIR", "GIT_WORK_TREE", "GIT_COMMON_DIR"):
            environment.pop(name, None)
        environment["GIT_CEILING_DIRECTORIES"] = str(directory)
        executables = {}
        for platform, target in (
            ("sc9820e", "xiaomi-qin-1s-plus"),
            ("ums9117", "nokia-ta1618"),
        ):
            build = directory / platform
            rtc = build / "drivers/rtc/rtc-sc27xx.c"
            rtc.parent.mkdir(parents=True)
            shutil.copyfile(FIXTURES / "rtc-sc27xx.c.fixture", rtc)
            for operation, _identity, _destination, source in integration_inputs(
                target, load_target(target), load_platform(platform)
            ):
                if operation.endswith("patch") and "drivers/rtc/rtc-sc27xx.c" in (
                    patch_destinations(source)
                ):
                    run_process(
                        ["git", "apply", "--include=drivers/rtc/rtc-sc27xx.c", str(source)],
                        cwd=build,
                        env=environment,
                        name=f"apply {platform} RTC changes from {source.name}",
                        timeout=15,
                        check=True,
                    )
            executable = build / "rtc-callbacks"
            compile_c(
                executable,
                [
                    "-std=gnu11",
                    "-fno-strict-overflow",  # Match the kernel's signed-arithmetic contract.
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-Wno-unused-parameter",
                    "-Wno-sign-compare",
                    "-Wno-shift-negative-value",
                    "-I",
                    str(FIXTURES / "rtc-compat"),
                    str(FIXTURES / "rtc-callbacks.c"),
                    str(rtc),
                ],
                name=f"link {platform} RTC driver with host subsystem boundaries",
            )
            executables[platform] = executable
        yield executables


@pytest.mark.parametrize(
    ("platform", "scenario"),
    [
        ("sc9820e", "sc2721-time"),
        ("sc9820e", "sc2721-invalid"),
        ("sc9820e", "sc2721-alarm"),
        ("sc9820e", "sc2721-errors"),
        ("ums9117", "sc2720"),
        ("sc9820e", "sc2731-alarm"),
        ("ums9117", "sc2731-alarm"),
    ],
    ids=[
        "sc2721-preserves-2019-epoch-and-calendar-encoding",
        "sc2721-stays-invalid-until-an-acknowledged-set-time",
        "sc2721-normal-alarm-is-one-shot-and-preserves-validity",
        "sc2721-register-errors-and-timeouts-remain-visible",
        "sc2720-preserves-1980-epoch-and-power-status-protocol",
        "sc9820e-projection-preserves-upstream-alarm-lock",
        "ums9117-projection-preserves-upstream-alarm-lock",
    ],
)
def test_rtc_driver_callbacks(
    rtc_callbacks: dict[str, Path], platform: str, scenario: str
) -> None:
    """Host evidence covers RTC callbacks, not real time, IRQ delivery or retention."""
    run_process(
        [str(rtc_callbacks[platform]), scenario],
        name=f"exercise linked SC27xx RTC callbacks: {scenario}",
        timeout=5,
        check=True,
    )
