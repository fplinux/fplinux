# SPDX-License-Identifier: GPL-2.0-only
"""The production Music view with real UI fonts, tokens and Wayland frames."""

from __future__ import annotations

import os
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

import cbor2
import pytest

from tests import ROOT
from tests.c_harness import c_build_directory
from tests.host_tool.gui.support.rgb565_png import convert
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator

SCREENS = ROOT / "tests/host_tool/gui/music/native"


@pytest.fixture(scope="module")
def music_view(
    tmp_path_factory: pytest.TempPathFactory, ui_host_inputs: Path, installed_languages: Path
) -> Iterator[Path]:
    with c_build_directory(tmp_path_factory, "music-view") as directory:
        run_process(
            ["sh", str(SCREENS / "build-view.sh"), str(directory), str(ui_host_inputs)],
            name="build the actual Music view and native UI capture peer",
            timeout=180,
            check=True,
        )
        (directory / "languages").symlink_to(installed_languages, target_is_directory=True)
        yield directory


@pytest.fixture(scope="module")
def music_app(
    tmp_path_factory: pytest.TempPathFactory,
    ui_host_inputs: Path,
    music_app_decoder_args: list[str],
    installed_languages: Path,
) -> Iterator[Path]:
    with c_build_directory(tmp_path_factory, "music-app") as directory:
        run_process(
            [
                "sh",
                str(SCREENS / "build-view.sh"),
                str(directory),
                str(ui_host_inputs),
                *music_app_decoder_args,
            ],
            name="build Music and its native session peer",
            timeout=180,
            check=True,
        )
        (directory / "languages").symlink_to(installed_languages, target_is_directory=True)
        yield directory


def _exercise_music_app(
    music_app: Path, tmp_path: Path, *, size: tuple[int, int], scene: str, locale: str
) -> Path:
    width, height = size
    state = tmp_path / "state"
    run_process(
        [
            str(music_app / "music-view-screens"),
            str(music_app / "music"),
            str(tmp_path / "session.sock"),
            "-",
            str(width),
            str(height),
            "light",
            scene,
            locale,
            str(SCREENS.parent.parent / "screens/keypad.xkb"),
        ],
        name=f"exercise Music {scene} at {width}x{height} ({locale})",
        env={
            "HOME": str(tmp_path),
            "XDG_STATE_HOME": str(state),
            "FPLINUX_MUSIC_TEST_LANGUAGES": str(music_app / "languages"),
            "FPLINUX_MUSIC_TEST_LOCALE_DIR": str(music_app / "locale"),
        },
        timeout=15,
        check=True,
    )
    return state


@pytest.mark.parametrize("size", [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)])
@pytest.mark.parametrize("locale", ["en", "ru"])
def test_music_options_open_repeat_choices_and_save_selected_mode(
    music_app: Path, size: tuple[int, int], locale: str, tmp_path: Path
) -> None:
    state = _exercise_music_app(music_app, tmp_path, size=size, scene="repeat", locale=locale)
    preferences = state / "fplinux/org.fplinux.music/preferences"
    assert cbor2.loads(preferences.read_bytes())["repeat"] == 1


def test_music_volume_warning_follows_current_media_step_reply(
    music_app: Path, tmp_path: Path
) -> None:
    _exercise_music_app(music_app, tmp_path, size=(240, 320), scene="volume", locale="en")


@pytest.mark.parametrize("size", [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)])
@pytest.mark.parametrize("scene", ["empty", "playing", "paused", "error"])
def test_music_view_keeps_transport_text_and_progress_inside_every_profile(
    music_view: Path, size: tuple[int, int], scene: str
) -> None:
    width, height = size
    previews = {
        (128, 160, "playing"): ("small", "light", "en"),
        (240, 320, "paused"): ("portrait", "dark", "ru"),
        (320, 240, "playing"): ("landscape", "light", "en"),
        (128, 128, "error"): ("error", "dark", "en"),
    }
    preview = previews.get((width, height, scene))
    theme, locale = preview[1:] if preview else ("light", "en")
    with TemporaryDirectory(prefix="fpmview-") as temporary:
        work = Path(temporary)
        capture = work / "view.rgb565"
        result = run_process(
            [
                str(music_view / "music-view-screens"),
                str(music_view / "music-view"),
                str(work / "session.sock"),
                str(capture) if preview else "-",
                str(width),
                str(height),
                theme,
                scene,
                locale,
            ],
            name=f"measure real Music view bounds at {width}x{height} ({scene})",
            env={
                "FPLINUX_MUSIC_TEST_LANGUAGES": str(music_view / "languages"),
                "FPLINUX_MUSIC_TEST_LOCALE_DIR": str(music_view / "locale"),
            },
            timeout=15,
            check=True,
        )
        assert result.stdout == f"music-view: {width}x{height} {theme} {scene} {locale}\n"
        if preview and (log_root := os.environ.get("FPLINUX_LOG_ROOT")):
            # The client surface excludes the shared status and soft-key bars.
            capture_height = len(capture.read_bytes()) // (width * 2)
            output = Path(log_root) / f"music-{preview[0]}.png"
            output.parent.mkdir(parents=True, exist_ok=True)
            convert(width, capture_height, capture, output)
