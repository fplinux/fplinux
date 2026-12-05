# SPDX-License-Identifier: GPL-2.0-only
"""Real API Demos catalogue navigation and generated action glyphs."""

from __future__ import annotations

import importlib
import json
import os
import shutil
from pathlib import Path
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.host_tool.gui.apidemo.support import KEYPAD, assert_rendered_frame
from tests.process import run_process

if TYPE_CHECKING:
    from types import ModuleType

PICKER_CAPTURES = (
    "apidemo-picker-textbox",
    "apidemo-picker-form-top",
    "apidemo-picker-form-scrolled",
    "apidemo-picker-canvas-first",
    "apidemo-picker-canvas-second",
)
POPUP_CAPTURES = (
    *PICKER_CAPTURES,
    "apidemo-text-options",
    "apidemo-image-link",
    "apidemo-image-button",
    "apidemo-links-options",
    "apidemo-long-options",
    "apidemo-long-options-end",
)


@pytest.fixture
def glyph_reader(monkeypatch: pytest.MonkeyPatch) -> ModuleType:
    """Read the actual generated resource pixels independently of the UI decoder."""
    monkeypatch.syspath_prepend(str(ROOT / "alpine/aports/fplinux-icons"))
    return importlib.import_module("svgraster")


def assert_popup_geometry(
    output: Path, picker: tuple[int, int, int, int], square_size: int
) -> None:
    for name in PICKER_CAPTURES:
        frame = json.loads((output / f"{name}.json").read_text(encoding="utf-8"))
        assert tuple(frame["picker"]) == picker
    for name in ("apidemo-image-link", "apidemo-image-button"):
        frame = json.loads((output / f"{name}.json").read_text(encoding="utf-8"))
        assert len(frame["images"]) == 2
        square, photo = frame["images"]
        for image in (square, photo):
            x, _, width, height = image["bounds"]
            frame_x, _, frame_width, frame_height = image["frame"]
            viewport_x, _, viewport_width, _ = image["viewport"]
            assert [width, height] == image["source"]
            assert frame_width > width > 0
            assert frame_height > height > 0
            assert viewport_x <= frame_x < x
            assert frame_x + frame_width <= viewport_x + viewport_width
        photo_width, photo_height = photo["source"]
        assert square["source"] == [square_size, square_size]
        assert 0 < photo_width <= 240
        assert 0 < photo_height <= 160
        assert photo_width > photo_height
        assert abs(2 * photo_width - 3 * photo_height) <= 3


def assert_menu_glyphs(  # noqa: PLR0913, PLR0917 -- capture, semantic expectations and resource reader are independent inputs.
    output: Path,
    name: str,
    expected: tuple[tuple[str, str | None], ...],
    native: Path,
    icon_size: int,
    reader: ModuleType,
) -> None:
    frame = json.loads((output / f"{name}.json").read_text(encoding="utf-8"))
    assert [row["text"] for row in frame["menu"]] == [text for text, _ in expected]
    for row, (_, glyph) in zip(frame["menu"], expected, strict=True):
        if glyph is None:
            assert not row["icon"]
            assert row["alpha"] == ""
            continue
        image = reader.decode_png(
            (native / f"icons/usr/share/fplinux/glyphs/{icon_size}/{glyph}.png").read_bytes()
        )
        assert row["icon"]
        assert bytes.fromhex(row["alpha"]) == image.alpha()


@pytest.mark.parametrize(
    ("screen", "surface", "picker", "icon_size", "square_size"),
    [
        ((128, 128), (128, 96), (1, 0, 126, 96), 16, 41),
        ((128, 160), (128, 126), (1, 15, 126, 96), 16, 48),
        ((176, 220), (176, 177), (5, 6, 166, 164), 20, 48),
        ((240, 320), (240, 268), (24, 44, 192, 180), 24, 48),
        ((320, 240), (320, 199), (20, 34, 280, 130), 24, 48),
    ],
)
@pytest.mark.parametrize("theme", ["light", "dark"])
@pytest.mark.parametrize("locale", ["en", "ru"])
def test_actual_apidemo_catalogue_and_returning_search_profiles(  # noqa: PLR0913, PLR0917 -- explicit native inputs and expected surface.
    apidemo_native: Path,
    tmp_path: Path,
    screen: tuple[int, int],
    surface: tuple[int, int],
    picker: tuple[int, int, int, int],
    icon_size: int,
    square_size: int,
    theme: str,
    locale: str,
    glyph_reader: ModuleType,
    rgb565_png: ModuleType,
) -> None:
    """Use real app navigation, popup routes and generated action glyph pixels."""
    result = run_process(
        [
            str(apidemo_native / "apidemo-screens"),
            *map(str, screen),
            str(apidemo_native / "apidemo"),
            str(KEYPAD),
            str(tmp_path / "session.sock"),
            str(tmp_path),
            locale,
            "navigation",
            theme,
        ],
        name=f"actual API Demos navigation at {screen} ({theme}, {locale})",
        env={"FPLINUX_APIDEMO_LANGUAGE_DIR": str(apidemo_native / "languages")},
        timeout=90,
    )
    (tmp_path / "capture.log").write_text(result.stdout + result.stderr, encoding="utf-8")
    try:
        assert result.returncode == 0, result.stdout + result.stderr
        search_captures: tuple[str, ...]
        if locale == "ru":
            assert "Cyrillic uppercase search found translated list title" in result.stdout
            search_captures = ("apidemo-russian-search",)
        else:
            assert (
                "root and search remain available; category and result focus preserved; "
                "query reused; virtual row 2 selected" in result.stdout
            )
            search_captures = ("apidemo-no-results", "apidemo-virtual-selection")
        assert (
            "real text, Form and both Canvas pickers; framed source images; "
            "Options icons and original callbacks" in result.stdout
        )
        assert_popup_geometry(tmp_path, picker, square_size)
        short_menu = (
            (("Назад", "back"), ("Показать", "view"), ("Вставить пример", "add"), ("Ввод", None))
            if locale == "ru"
            else (("Back", "back"), ("Show", "view"), ("Insert sample", "add"), ("Input", None))
        )
        long_menu = (
            (
                ("Сохранить", "save"),
                ("Отправить", "send"),
                ("Изменить", "edit"),
                ("Поиск", "search"),
                ("Добавить", "add"),
                ("Удалить", "delete"),
                ("Переименовать", "edit"),
                ("Справка", "help"),
            )
            if locale == "ru"
            else (
                ("Save", "save"),
                ("Send", "send"),
                ("Edit", "edit"),
                ("Search", "search"),
                ("Add", "add"),
                ("Delete", "delete"),
                ("Rename", "edit"),
                ("Help", "help"),
            )
        )
        links_menu = (
            (
                ("Показать фокус", "view"),
                ("Изменить кнопку", "edit"),
                ("Дать команду", "add"),
            )
            if locale == "ru"
            else (
                ("Show the focus", "view"),
                ("Change the button", "edit"),
                ("Give it a command", "add"),
            )
        )
        for name, expected in (
            ("apidemo-text-options", short_menu),
            ("apidemo-links-options", links_menu),
            ("apidemo-long-options", long_menu),
            ("apidemo-long-options-end", long_menu),
        ):
            assert_menu_glyphs(tmp_path, name, expected, apidemo_native, icon_size, glyph_reader)
        width, height = surface
        for name in (
            "apidemo-catalogue",
            "apidemo-search",
            "apidemo-search-results",
            *search_captures,
            *POPUP_CAPTURES,
        ):
            assert f"{name}: {width}x{height}\n" in result.stdout
            assert_rendered_frame(tmp_path, name, width, height, rgb565_png)
    finally:
        log_root = os.environ.get("FPLINUX_LOG_ROOT")
        if log_root:
            shutil.copytree(
                tmp_path,
                Path(log_root) / f"apidemo-navigation-{screen[0]}x{screen[1]}-{theme}-{locale}",
                dirs_exist_ok=True,
                ignore=shutil.ignore_patterns("session.sock"),
            )
