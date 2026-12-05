# SPDX-License-Identifier: GPL-2.0-only
"""Snake app listeners and geometry against host UI and drawing doubles."""

from __future__ import annotations

from typing import TYPE_CHECKING

import cbor2
import pytest

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.gettext_support import gettext_link_flags
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator
    from pathlib import Path

APORT = ROOT / "alpine/aports/fplinux-snake"
PEERS = ROOT / "tests/host_tool/gui/snake"


@pytest.fixture(scope="module")
def snake_app(tmp_path_factory: pytest.TempPathFactory) -> Iterator[Path]:
    """Link the app and preferences library with host UI and storage fault doubles."""
    with c_build_directory(tmp_path_factory, "snake-app-listener") as directory:
        application = directory / "snake-app.o"
        flags = [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-I",
            str(PEERS / "snake-boundary"),
            "-I",
            str(ROOT / "include"),
            "-I",
            str(ROOT / "include/fplinux"),
        ]
        compile_c(
            application,
            [*flags, "-Dmain=fplinux_snake_app_main", "-c", str(APORT / "fplinux-snake.c")],
            name="compile Snake application object",
        )
        executable = directory / "snake-app-listener"
        compile_c(
            executable,
            [
                *flags,
                str(PEERS / "snake_app_listener.c"),
                str(application),
                str(APORT / "snake.c"),
                str(ROOT / "lib/fplinux-shared/fplinux-cli.c"),
                str(ROOT / "lib/fplinux/fplinux-ui-prefs.c"),
                str(ROOT / "lib/fplinux/fplinux-utf8.c"),
                "-Wl,--wrap=fplinux_ui_prefs_open",
                "-Wl,--wrap=fplinux_ui_prefs_save",
                *gettext_link_flags(),
            ],
            name="link Snake app listener harness",
            libraries=("tinycbor",),
        )
        yield executable


@pytest.fixture
def snake_state(tmp_path: Path) -> Path:
    (tmp_path / "preferences").write_bytes(cbor2.dumps({"last_score": 17, "best": 20}))
    return tmp_path


def run_scenario(
    executable: Path,
    state: Path,
    scenario: str,
    geometry: tuple[int, ...] = (128, 160, 16, 16, 1, 17, 126, 126),
) -> None:
    result = run_process(
        [str(executable), scenario, *map(str, geometry), str(state)],
        name=f"run Snake app listener harness ({scenario})",
        timeout=10,
        check=True,
    )
    assert result.stdout == "snake-app-listener: all checks passed\n"


@pytest.mark.parametrize(
    ("screen", "bars", "board"),
    [
        ((128, 128), (16, 16), (1, 16, 126, 96)),
        ((128, 160), (16, 16), (1, 17, 126, 126)),
        ((176, 220), (18, 24), (0, 19, 176, 176)),
        ((320, 240), (22, 22), (0, 24, 320, 192)),
        ((320, 160), (16, 16), (0, 16, 320, 128)),
        ((240, 320), (28, 28), (0, 28, 240, 264)),
    ],
    ids=[
        "square",
        "small-portrait",
        "medium-portrait",
        "landscape",
        "wide-short",
        "large-portrait",
    ],
)
def test_board_uses_independent_runtime_dimensions(
    snake_app: Path,
    snake_state: Path,
    screen: tuple[int, int],
    bars: tuple[int, int],
    board: tuple[int, int, int, int],
) -> None:
    """Actual app creation yields a contained board with literal extents."""
    run_scenario(snake_app, snake_state, "geometry", (*screen, *bars, *board))


@pytest.mark.parametrize("scenario", ["listener", "close-playing"])
def test_hidden_home_and_close_pause_and_save_scores(
    snake_app: Path, snake_state: Path, scenario: str
) -> None:
    """Events stop movement and save scores at the app's lifecycle boundary."""
    run_scenario(snake_app, snake_state, scenario)


def test_close_during_ui_open_creates_neither_view_nor_timer(
    snake_app: Path, snake_state: Path
) -> None:
    """A synchronous CLOSE saves scores and stops initialization before the view and timer."""
    run_scenario(snake_app, snake_state, "close-during-open")


def test_open_pauses_the_current_board_and_preserves_game_over_while_resume_keeps_state(
    snake_app: Path, snake_state: Path
) -> None:
    run_scenario(snake_app, snake_state, "activation")


def test_score_write_failure_is_visible_and_close_retries_the_same_scores(
    snake_app: Path, snake_state: Path
) -> None:
    run_scenario(snake_app, snake_state, "save-failure")


@pytest.mark.parametrize(
    ("stored", "expected"),
    [
        ({"last_score": 510, "best": 20}, {"last_score": 0, "best": 20}),
        ({"last_score": 17, "best": -1}, {"last_score": 17, "best": 17}),
    ],
)
def test_reopening_repairs_an_invalid_score_without_losing_the_valid_neighbor(
    snake_app: Path, tmp_path: Path, stored: dict[str, int], expected: dict[str, int]
) -> None:
    preferences = tmp_path / "preferences"
    preferences.write_bytes(cbor2.dumps(stored))
    run_scenario(snake_app, tmp_path, "scores")
    assert cbor2.loads(preferences.read_bytes()) == expected
    run_scenario(snake_app, tmp_path, "scores")
    assert cbor2.loads(preferences.read_bytes()) == expected


@pytest.mark.parametrize("arguments", [["-h"], ["--help"], ["--unknown", "--help"]])
def test_snake_help_precedes_arguments_and_resource_access(
    snake_app: Path, arguments: list[str]
) -> None:
    result = run_process([str(snake_app), "cli", *arguments], name="Snake help", timeout=10)
    assert result.returncode == 0
    assert "Usage: fplinux-snake" in result.stdout
    assert result.stderr == ""


@pytest.mark.parametrize("argument", ["--unknown", "unexpected"])
def test_snake_rejects_arguments_before_resource_access(snake_app: Path, argument: str) -> None:
    result = run_process([str(snake_app), "cli", argument], name="Snake arguments", timeout=10)
    assert result.returncode == 2
    assert result.stdout == ""
    assert "fplinux-snake:" in result.stderr
