# SPDX-License-Identifier: GPL-2.0-only
"""Linked screen commands with LVGL, list-view and runtime stand-ins.

The stand-ins retain geometry, text, title scroll state, row selection and menu
choices; the real editing model checks that hidden fields stop held input. Text
advances are controlled test inputs. Scrollbar appearance belongs to the native
LVGL tests. This does not prove typography, execute runtime transport or render pixels.
"""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.gettext_support import gettext_link_flags
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture(scope="module")
def screen_menu_consumer(
    tmp_path_factory: pytest.TempPathFactory, ui_activity_masks: Path
) -> Path:
    """Link actual command allocation with controlled transport and image resources."""
    executable = tmp_path_factory.mktemp("screen-menu") / "screen-menu"
    run_process(
        [
            "cc",
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-I",
            str(ROOT / "include/fplinux"),
            f"-I{ui_activity_masks}",
            "-isystem",
            "/opt/quality/include",
            f'-DLV_CONF_PATH="{ROOT / "alpine/aports/fplinux-lvgl/lv_conf.h"}"',
            str(ROOT / "tests/host_tool/gui/ui/fplinux-ui-screen-menu.c"),
            str(ROOT / "lib/fplinux/screen/fplinux-ui-screen.c"),
            str(ROOT / "lib/fplinux/screen/fplinux-ui-form.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-image.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-screen-model.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-text-model.c"),
            str(ROOT / "lib/fplinux/fplinux-text-input.c"),
            str(ROOT / "lib/fplinux/fplinux-multitap.c"),
            str(ROOT / "lib/fplinux/fplinux-language.c"),
            str(ROOT / "lib/fplinux/fplinux-utf8.c"),
            "-ltinycbor",
            *gettext_link_flags(),
            "-Wl,--wrap=strdup",
            "-o",
            str(executable),
        ],
        name="compile screen command component",
        timeout=60,
        check=True,
    )
    return executable


def test_screen_commands_follow_their_items(
    screen_menu_consumer: Path, installed_languages: Path
) -> None:
    """Commands follow items; header status keeps its geometry and screen owner."""
    run_process(
        [str(screen_menu_consumer), str(installed_languages)],
        name="run screen commands and hidden text editing",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("scenario", ["priority", "synthetic-clear", "no-invented-back"])
def test_options_preserves_command_priority_and_actions(
    screen_menu_consumer: Path, installed_languages: Path, scenario: str
) -> None:
    """Visible actions retain IDs; unavailable glyphs do not remove working commands."""
    run_process(
        [
            str(screen_menu_consumer),
            str(installed_languages),
            scenario,
        ],
        name=f"native command allocation and callbacks: {scenario}",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    "scenario", ["input-password", "input-back", "input-constraint", "input-command-removed"]
)
def test_input_options_keep_the_editor_and_its_constraints(
    screen_menu_consumer: Path, installed_languages: Path, scenario: str
) -> None:
    """Input offers installed layouts and returns to the same editor and caret."""
    run_process(
        [str(screen_menu_consumer), str(installed_languages), scenario],
        name=f"editing through Input Options: {scenario}",
        timeout=10,
        check=True,
    )
