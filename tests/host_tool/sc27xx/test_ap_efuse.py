# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the registered AP efuse provider with host lock, clock and MMIO boundaries."""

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

FIXTURES = ROOT / "tests/host_tool/sc27xx/efuse"


@pytest.fixture(scope="module")
def ap_efuse(tmp_path_factory: pytest.TempPathFactory) -> Iterator[dict[str, Path]]:
    """Link each platform's AP efuse projection with host hardware boundaries."""
    with c_build_directory(tmp_path_factory, "sprd-ap-efuse") as directory:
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
            driver = build / "drivers/nvmem/sprd-efuse.c"
            driver.parent.mkdir(parents=True)
            shutil.copyfile(FIXTURES / "sprd-efuse.c.fixture", driver)
            for operation, _identity, _destination, source in integration_inputs(
                target, load_target(target), load_platform(platform)
            ):
                if operation.endswith("patch") and "drivers/nvmem/sprd-efuse.c" in (
                    patch_destinations(source)
                ):
                    run_process(
                        ["git", "apply", "--include=drivers/nvmem/sprd-efuse.c", str(source)],
                        cwd=build,
                        env=environment,
                        name=f"apply {platform} AP efuse changes from {source.name}",
                        timeout=15,
                        check=True,
                    )
            executable = build / "ap-efuse"
            compile_c(
                executable,
                [
                    "-std=gnu11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-Wno-unused-parameter",
                    "-I",
                    str(FIXTURES / "compat"),
                    str(FIXTURES / "ap-efuse.c"),
                    str(driver),
                ],
                name=f"link the {platform} AP efuse provider with host hardware boundaries",
            )
            executables[platform] = executable
        yield executables


@pytest.mark.parametrize(
    ("platform", "scenario"),
    [
        ("sc9820e", "qin-words"),
        ("sc9820e", "qin-errors"),
        ("sc9820e", "ums312"),
        ("ums9117", "ums312"),
        ("ums9117", "ums9117-words"),
        ("ums9117", "ums9117-errors"),
    ],
    ids=[
        "qin-read-only-window-multiword-and-unaligned-bytes",
        "qin-zero-is-success-errors-stop-and-release-resources",
        "sc9820e-projection-preserves-upstream-ums312",
        "ums9117-projection-preserves-upstream-ums312",
        "ums9117-guarded-read-only-window-and-mode-restoration",
        "ums9117-refuses-inherited-state-and-preserves-new-error-flags",
    ],
)
def test_ap_efuse_provider_reads_and_errors(
    ap_efuse: dict[str, Path], platform: str, scenario: str
) -> None:
    """Host register substitutes do not establish a physical efuse read."""
    run_process(
        [str(ap_efuse[platform]), scenario],
        name=f"exercise the registered AP efuse provider: {scenario}",
        timeout=5,
        check=True,
    )
