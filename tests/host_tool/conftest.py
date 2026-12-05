# SPDX-License-Identifier: GPL-2.0-only
"""Pinned native inputs shared by real font, widget and application consumers."""

from __future__ import annotations

import fcntl
import json
import os
import shutil
import sys
import tarfile
from contextlib import contextmanager
from pathlib import Path
from typing import TYPE_CHECKING

import fplinux_activity
import pytest

from tests import ROOT
from tests.c_harness import c_build_directory
from tests.host_tool.language_fixtures import build_installed_languages
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Callable, Iterator


@pytest.fixture(scope="session")
def installed_languages(tmp_path_factory: pytest.TempPathFactory) -> Path:
    """Build the same language records installed by the language aports."""
    directory = tmp_path_factory.mktemp("installed-languages")
    build_installed_languages(directory)
    return directory


@pytest.fixture(scope="session")
def ui_activity_masks(tmp_path_factory: pytest.TempPathFactory) -> Path:
    """Generate the same declared indicator data for direct linked consumers."""
    directory = tmp_path_factory.mktemp("ui-activity")
    tokens = json.loads((ROOT / "lib/fplinux/fplinux-ui-profile.json").read_text())
    (directory / "fplinux-activity-masks.h").write_text(fplinux_activity.render(tokens))
    (directory / "fplinux-ui-activity.h").write_text(fplinux_activity.render(tokens, lvgl=True))
    return directory


@contextmanager
def shared_build_directory(
    request: pytest.FixtureRequest,
    tmp_path_factory: pytest.TempPathFactory,
    name: str,
    build: Callable[[Path], None],
) -> Iterator[Path]:
    """Build once per invocation; workers borrow the controller's temporary tree."""
    if not hasattr(request.config, "workerinput"):
        with c_build_directory(tmp_path_factory, name) as directory:
            build(directory)
            yield directory
        return

    root = tmp_path_factory.getbasetemp().parent
    directory = root / name
    complete = root / f"{name}.complete"
    with (root / f"{name}.lock").open("w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if not complete.exists():
            if directory.exists():
                shutil.rmtree(directory)
            directory.mkdir()
            build(directory)
            complete.touch()
    yield directory


@pytest.fixture(scope="session")
def native_mpg123(
    request: pytest.FixtureRequest, tmp_path_factory: pytest.TempPathFactory
) -> Iterator[Path]:
    """Build the pinned MP3 decoder once for native playback consumers."""

    def build(directory: Path) -> None:
        run_process(
            ["sh", str(ROOT / "tests/host_tool/media/build-media-decoder.sh"), str(directory)],
            name="build the pinned native MP3 decoder",
            timeout=180,
            check=True,
        )

    with shared_build_directory(request, tmp_path_factory, "native-mpg123", build) as directory:
        yield directory / "source"


@pytest.fixture(scope="session")
def lvgl_library(
    request: pytest.FixtureRequest, tmp_path_factory: pytest.TempPathFactory
) -> Iterator[tuple[Path, Path]]:
    """Build the real library once with the phone configuration and source fixes."""

    def build(directory: Path) -> None:
        run_process(
            [
                "sh",
                str(ROOT / "tests/host_tool/gui/screens/build-ui-lvgl.sh"),
                str(directory),
            ],
            name="build the shared LVGL font and widget runtime",
            timeout=180,
            check=True,
        )

    with shared_build_directory(request, tmp_path_factory, "ui-lvgl", build) as directory:
        yield directory / "source/include", directory / "build/liblvgl.a"


@pytest.fixture(scope="session")
def text_shaping_library(
    request: pytest.FixtureRequest, tmp_path_factory: pytest.TempPathFactory
) -> Iterator[Path]:
    """Build the font shaper and atlases for real native glyph consumers."""
    aport = ROOT / "alpine/aports/fplinux-text-shaping"
    sources = Path("/opt/quality/src/text-shaping")

    def build(directory: Path) -> None:
        for library in ("freetype", "harfbuzz"):
            with tarfile.open(sources / f"{library}.tar.xz") as archive:
                archive.extractall(directory, filter="data")
        freetype = next(directory.glob("freetype-*"))
        harfbuzz = next(directory.glob("harfbuzz-*"))
        host = directory / "host"
        fonts = directory / "fonts"
        run_process(
            [
                "cmake",
                "-S",
                str(aport),
                "-B",
                str(host),
                "-G",
                "Ninja",
                "-DCMAKE_BUILD_TYPE=MinSizeRel",
                "-DFPLINUX_BUILD_FONT_ATLAS=ON",
                f"-DFREETYPE_SOURCE={freetype}",
            ],
            name="configure the native font atlas generator",
            timeout=30,
            check=True,
        )
        run_process(
            ["cmake", "--build", str(host), "--target", "font-atlas", "--parallel", "2"],
            name="build the native font atlas generator",
            timeout=180,
            check=True,
        )
        fonts.mkdir()
        sizes = (aport / "font-sizes").read_text().split()
        for source in sorted(sources.glob("*.ttf")):
            face = fonts / source.name
            shutil.copyfile(source, face)
            run_process(
                [str(host / "font-atlas"), str(face), str(face.with_suffix(".atlas")), *sizes],
                name=f"prepare the {face.stem} glyph atlas",
                timeout=30,
                check=True,
            )
        output = directory / "build"
        run_process(
            [
                "cmake",
                "-S",
                str(aport),
                "-B",
                str(output),
                "-G",
                "Ninja",
                "-DCMAKE_BUILD_TYPE=MinSizeRel",
                f"-DHARFBUZZ_SOURCE={harfbuzz}",
                f"-DFPLINUX_TEXT_FONT_DIR={fonts}",
                f"-DFPLINUX_UTF8_SOURCE={ROOT / 'lib/fplinux/fplinux-utf8.c'}",
                f"-DFPLINUX_UTF8_INCLUDE_DIR={ROOT / 'include/fplinux'}",
            ],
            name="configure the pinned text shaper",
            timeout=30,
            check=True,
        )
        run_process(
            [
                "cmake",
                "--build",
                str(output),
                "--target",
                "fplinux-text-shaping",
                "--parallel",
                "2",
            ],
            name="build the pinned native text shaper",
            timeout=180,
            check=True,
        )
        headers = output / "include/fplinux"
        headers.mkdir(parents=True)
        shutil.copyfile(aport / "fplinux-text-shaping.h", headers / "fplinux-text-shaping.h")

    with shared_build_directory(request, tmp_path_factory, "ui-text-shaping", build) as directory:
        yield directory / "build"


@pytest.fixture(scope="session")
def ui_host_inputs(
    request: pytest.FixtureRequest,
    tmp_path_factory: pytest.TempPathFactory,
    lvgl_library: tuple[Path, Path],
) -> Iterator[Path]:
    """Prepare the UI font set and xdg-shell once beside the shared LVGL library."""
    headers, archive = lvgl_library

    def build(directory: Path) -> None:
        run_process(
            [
                "sh",
                str(ROOT / "tests/host_tool/gui/screens/ui-host-build.sh"),
                str(directory),
                str(headers),
                str(archive),
            ],
            name="prepare the shared native application fonts and Wayland protocol",
            timeout=180,
            check=True,
        )

    with shared_build_directory(request, tmp_path_factory, "ui-host-inputs", build) as directory:
        yield directory


@pytest.fixture(scope="session")
def ui_icon_resources(
    request: pytest.FixtureRequest, tmp_path_factory: pytest.TempPathFactory
) -> Iterator[Path]:
    """Generate the installed glyph tree from the pinned production icon inputs."""

    def build(directory: Path) -> None:
        archives = list(Path("/opt/quality/src/ui-icons").iterdir())
        assert len(archives) == 1
        sources = directory / "sources"
        with tarfile.open(archives[0]) as archive:
            archive.extractall(sources, filter="data")
        installed = directory / "icons"
        run_process(
            [
                sys.executable,
                str(ROOT / "alpine/aports/fplinux-icons/generate-icons.py"),
                "--tabler",
                str(sources / "package/icons"),
                "--profile",
                str(ROOT / "lib/fplinux/fplinux-ui-profile.json"),
                "--out",
                str(installed),
                "--masks-header",
                str(directory / "fplinux-indicator-masks.h"),
            ],
            name="generate the actual pinned system glyphs for native UI consumers",
            timeout=60,
            env=os.environ | {"NODE_PATH": "/opt/quality/node-tools/node_modules"},
            check=True,
        )

    with shared_build_directory(
        request, tmp_path_factory, "ui-icon-resources", build
    ) as directory:
        yield directory / "icons"
