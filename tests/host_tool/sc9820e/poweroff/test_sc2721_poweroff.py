# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the real exported atomic poweroff helper with host hardware boundaries."""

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

FIXTURES = ROOT / "tests/host_tool/sc9820e/poweroff"


@pytest.fixture(scope="module")
def atomic_poweroff(tmp_path_factory: pytest.TempPathFactory) -> Iterator[dict[str, Path]]:
    """Link each platform's ADI projection with its own power-off entry point."""
    with c_build_directory(tmp_path_factory, "atomic-poweroff") as directory:
        environment = os.environ.copy()
        for name in ("GIT_DIR", "GIT_WORK_TREE", "GIT_COMMON_DIR"):
            environment.pop(name, None)
        environment["GIT_CEILING_DIRECTORIES"] = str(directory)
        executables = {}
        for platform, target, variant in (
            ("sc9820e", "xiaomi-qin-1s-plus", "SC2721"),
            ("ums9117", "nokia-ta1618", "SC2720"),
        ):
            build = directory / platform
            spi = build / "drivers/spi/spi-sprd-adi.c"
            spi.parent.mkdir(parents=True)
            shutil.copyfile(FIXTURES / "spi-sprd-adi.c.fixture", spi)
            header = "include/linux/spi/sprd-adi.h"
            for operation, _identity, destination, source in integration_inputs(
                target, load_target(target), load_platform(platform)
            ):
                if operation.endswith("patch") and "drivers/spi/spi-sprd-adi.c" in (
                    patch_destinations(source)
                ):
                    run_process(
                        ["git", "apply", "--include=drivers/spi/spi-sprd-adi.c", str(source)],
                        cwd=build,
                        env=environment,
                        name=f"apply {platform} ADI changes from {source.name}",
                        timeout=15,
                        check=True,
                    )
                elif operation.endswith("copy") and destination == header:
                    (build / header).parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(source, build / header)
            executable = build / "atomic-poweroff"
            compile_c(
                executable,
                [
                    "-std=gnu11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-Wno-unused-parameter",
                    f"-DTEST_{variant}",
                    "-I",
                    str(FIXTURES / "compat"),
                    "-I",
                    str(build / "include"),
                    str(FIXTURES / "atomic-poweroff.c"),
                    str(spi),
                ],
                name=f"link {platform} ADI and poweroff with host hardware boundaries",
            )
            executables[platform] = executable
        yield executables


@pytest.mark.parametrize(
    "scenario",
    ["success", "identity", "lock", "unlock-timeout", "unlock-error", "final-fifo", "spi"],
    ids=[
        "acknowledged-poweroff-preserves-unrelated-registers",
        "identity-and-context-failures-cause-no-power-writes",
        "atomic-lock-failure-causes-no-power-writes",
        "unlock-timeout-never-requests-powerdown",
        "unlock-readback-error-never-requests-powerdown",
        "final-fifo-error-is-reported-without-retry",
        "ordinary-spi-values-and-readback-errors-are-preserved",
    ],
)
def test_sc2721_atomic_poweroff(atomic_poweroff: dict[str, Path], scenario: str) -> None:
    """Host MMIO/semaphore substitutes cannot establish electrical power removal."""
    run_process(
        [str(atomic_poweroff["sc9820e"]), scenario],
        name=f"exercise the real SC2721 atomic transaction: {scenario}",
        timeout=5,
        check=True,
    )


def test_sc2720_atomic_poweroff_requests_powerdown_with_external_power(
    atomic_poweroff: dict[str, Path],
) -> None:
    run_process(
        [str(atomic_poweroff["ums9117"]), "sc2720-external-power"],
        name="exercise the real SC2720 atomic transaction with external power",
        timeout=5,
        check=True,
    )
