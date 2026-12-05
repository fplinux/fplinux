# SPDX-License-Identifier: GPL-2.0-only
"""Native API Demos resources shared by the screen tests."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.host_tool.conftest import shared_build_directory
from tests.host_tool.language_fixtures import build_installed_languages
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path

SCREENS = ROOT / "tests/host_tool/gui/apidemo/native"


@pytest.fixture(scope="session")
def apidemo_native(
    request: pytest.FixtureRequest,
    tmp_path_factory: pytest.TempPathFactory,
    ui_host_inputs: Path,
    ui_icon_resources: Path,
) -> Iterator[Path]:
    """Build the real app and peer against the shared native UI inputs."""

    def build(directory: Path) -> None:
        run_process(
            ["sh", str(SCREENS / "build-apidemo.sh"), str(directory), str(ui_host_inputs)],
            name="build actual API Demos and native capture peer",
            timeout=180,
            check=True,
        )
        (directory / "icons").symlink_to(ui_icon_resources, target_is_directory=True)
        (directory / "languages").mkdir()
        build_installed_languages(directory / "languages")

    with shared_build_directory(request, tmp_path_factory, "apidemo-native", build) as directory:
        yield directory
