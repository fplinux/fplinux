# SPDX-License-Identifier: GPL-2.0-only
"""Actual FM Radio screen captures across profiles, locales and themes."""

from __future__ import annotations

import json
import os
import re
import shutil
from pathlib import Path
from typing import cast

import pytest

from tests.host_tool.gui.radio.support import (
    read_preferences,
    run_capture,
    seed_preferences,
    stations,
)
from tests.host_tool.gui.radio.test_radio_metrics import (
    Metrics,
    load_profile,
    measure_case,
)

SCREENS = ((128, 128), (128, 160), (176, 220), (240, 320), (320, 240))
THEMED_SCREENS = ((128, 128), (128, 160), (320, 240))
LOCALES = ("en", "ru")
LEGENDS = {
    "playing": ("Options", "", "Exit"),
    "stopped": ("Options", "", "Exit"),
    "interior": ("Options", "", "Exit"),
    "search": ("", "", "Cancel"),
    "empty": ("Frequency", "", "Exit"),
    "menu": ("", "Select", "Back"),
    "list": ("Options", "Listen", "Back"),
    "longname": ("Options", "Listen", "Back"),
    "scroll": ("Options", "Listen", "Back"),
    "emptyinitial": ("Frequency", "", "Exit"),
    "stoppedinitial": ("Options", "", "Exit"),
    "form": ("Clear", "Listen", "Back"),
}
RUSSIAN = {
    "Options": "Опции",
    "Exit": "Выход",
    "Cancel": "Отмена",
    "Frequency": "Частота",
    "Select": "Выбрать",
    "Back": "Назад",
    "Listen": "Слушать",
    "Clear": "Стереть",
}


def expected_legends(scenario: str, locale: str) -> tuple[str, str, str]:
    labels = LEGENDS[scenario]
    first = RUSSIAN.get(labels[0], labels[0]) if locale == "ru" else labels[0]
    second = RUSSIAN.get(labels[1], labels[1]) if locale == "ru" else labels[1]
    third = RUSSIAN.get(labels[2], labels[2]) if locale == "ru" else labels[2]
    return (first, second, third)


def seed_for_scenario(state: Path, scenario: str) -> None:
    if scenario in {"search", "empty"}:
        seed_preferences(state)
        return
    if scenario == "interior":
        seed_preferences(
            state,
            stations=[(980, "", True)],
            last_frequency=980,
            first_scan_attempted=1,
        )
        return
    if scenario == "longname":
        seed_preferences(
            state,
            stations=[(980, "W" * 60, True)],
            last_frequency=980,
            first_scan_attempted=1,
        )
        return
    if scenario == "scroll":
        seed_preferences(
            state,
            stations=[(875 + index * 5, f"S{index + 1:02d}", True) for index in range(30)],
            last_frequency=875 + 24 * 5,
            first_scan_attempted=1,
        )
        return
    seed_preferences(
        state,
        stations=[(930, "", False), (975, "City FM", True), (1080, "Edge FM", True)],
        last_frequency=1080,
        first_scan_attempted=1,
    )


def collect_capture(tmp_path: Path, name: str) -> None:
    for root in (
        os.environ.get("FPLINUX_RADIO_CAPTURE_ROOT"),
        os.environ.get("FPLINUX_LOG_ROOT"),
    ):
        if not root:
            continue
        destination = Path(root) / "radio-captures" / f"{name}.rgb565"
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(tmp_path / "captures" / f"{name.rsplit('-', 1)[-1]}.rgb565", destination)


def capture_metrics(tmp_path: Path, scenario: str) -> Metrics:
    return cast(
        "Metrics",
        json.loads((tmp_path / "captures" / f"{scenario}.metrics.json").read_text()),
    )


@pytest.mark.parametrize("locale", LOCALES)
@pytest.mark.parametrize("scenario", ["playing", "stopped"])
@pytest.mark.parametrize("screen", SCREENS, ids=lambda screen: f"{screen[0]}x{screen[1]}")
@pytest.mark.parametrize("theme", ["light", "dark"])
def test_actual_radio_main_states_fit_every_profile(  # noqa: PLR0913, PLR0917 -- display resources and profile parameters.
    radio_native: Path,
    installed_languages: Path,
    tmp_path: Path,
    screen: tuple[int, int],
    scenario: str,
    locale: str,
    theme: str,
) -> None:
    if theme == "dark" and screen not in THEMED_SCREENS:
        pytest.skip("dark theme is required on the compact and wide profiles")
    state = tmp_path / "state"
    seed_for_scenario(state, scenario)

    output = run_capture(
        radio_native,
        state,
        tmp_path,
        screen,
        scenario,
        languages=installed_languages,
        locale=locale,
        theme=theme,
        play_frequency=1080 if scenario == "playing" else None,
    )

    match = re.search(r'legends="([^|]*)\|([^|]*)\|([^|]*)"', output)
    assert match
    assert match.groups() == expected_legends(scenario, locale)
    assert (tmp_path / "captures" / f"{scenario}.rgb565").stat().st_size > 0
    collect_capture(tmp_path, f"{screen[0]}x{screen[1]}-{locale}-{theme}-{scenario}")


@pytest.mark.parametrize("locale", LOCALES)
@pytest.mark.parametrize("theme", ["light", "dark"])
def test_actual_radio_compact_failed_play_shows_notice(
    radio_native: Path, installed_languages: Path, tmp_path: Path, locale: str, theme: str
) -> None:
    state = tmp_path / "state"
    seed_preferences(
        state,
        stations=[(1080, "Edge FM", True)],
        last_frequency=1080,
        first_scan_attempted=1,
    )

    output = run_capture(
        radio_native,
        state,
        tmp_path,
        (128, 128),
        "error",
        languages=installed_languages,
        locale=locale,
        theme=theme,
        play_frequency=1080,
    )

    match = re.search(r'legends="([^|]*)\|([^|]*)\|([^|]*)"', output)
    assert match
    assert match.groups() == expected_legends("stopped", locale)
    metrics = json.loads((tmp_path / "captures" / "error.metrics.json").read_text())
    texts = {item["text"] for item in metrics["objects"] if item["label"]}
    assert texts & {"Busy", "Занято"}
    assert texts & {"108.0", "108,0"}
    assert (tmp_path / "captures" / "error.rgb565").stat().st_size > 0
    collect_capture(tmp_path, f"128x128-{locale}-{theme}-error")


@pytest.mark.parametrize("locale", LOCALES)
@pytest.mark.parametrize("theme", ["light", "dark"])
@pytest.mark.parametrize("scenario", ["search", "empty", "menu", "list", "form"])
@pytest.mark.parametrize("screen", [(128, 160), (320, 240)], ids=["compact", "wide"])
def test_actual_radio_compact_and_wide_dialogs_and_lists(  # noqa: PLR0913, PLR0917 -- display resources and profile parameters.
    radio_native: Path,
    installed_languages: Path,
    tmp_path: Path,
    screen: tuple[int, int],
    scenario: str,
    locale: str,
    theme: str,
) -> None:
    state = tmp_path / "state"
    seed_for_scenario(state, scenario)

    output = run_capture(
        radio_native,
        state,
        tmp_path,
        screen,
        scenario,
        languages=installed_languages,
        locale=locale,
        theme=theme,
    )

    match = re.search(r'legends="([^|]*)\|([^|]*)\|([^|]*)"', output)
    assert match
    assert match.groups() == expected_legends(scenario, locale)
    assert (tmp_path / "captures" / f"{scenario}.rgb565").stat().st_size > 0
    collect_capture(tmp_path, f"{screen[0]}x{screen[1]}-{locale}-{theme}-{scenario}")


@pytest.mark.parametrize("screen", [(128, 160), (320, 240)], ids=["compact", "wide"])
def test_actual_radio_interior_frequency_needle(
    radio_native: Path, installed_languages: Path, tmp_path: Path, screen: tuple[int, int]
) -> None:
    state = tmp_path / "state"
    seed_for_scenario(state, "interior")

    output = run_capture(
        radio_native,
        state,
        tmp_path,
        screen,
        "interior",
        languages=installed_languages,
        locale="en",
        theme="light",
        play_frequency=980,
    )

    match = re.search(r'legends="([^|]*)\|([^|]*)\|([^|]*)"', output)
    assert match
    assert match.groups() == expected_legends("interior", "en")
    result = measure_case(
        load_profile(),
        capture_metrics(tmp_path, "interior"),
        tmp_path / "captures" / "interior.rgb565",
        "playing",
        "en",
        "light",
        screen,
    )
    assert result["frequency_text"] == "98.0"
    assert result["needle_error"] <= 1.0
    collect_capture(tmp_path, f"{screen[0]}x{screen[1]}-en-light-interior")


@pytest.mark.parametrize("screen", [(128, 160), (320, 240)], ids=["compact", "wide"])
def test_actual_radio_long_name_ellipsis_keeps_full_value(
    radio_native: Path, installed_languages: Path, tmp_path: Path, screen: tuple[int, int]
) -> None:
    state = tmp_path / "state"
    seed_for_scenario(state, "longname")
    long_name = "W" * 60

    output = run_capture(
        radio_native,
        state,
        tmp_path,
        screen,
        "longname",
        languages=installed_languages,
        locale="en",
        theme="light",
    )

    match = re.search(r'legends="([^|]*)\|([^|]*)\|([^|]*)"', output)
    assert match
    assert match.groups() == expected_legends("longname", "en")
    metrics = capture_metrics(tmp_path, "longname")
    row = next(item for item in metrics["objects"] if item["label"] and item["text"] == long_name)
    assert int(row["w"]) < int(row["text_w"]), row
    assert stations(read_preferences(state))[0]["name"] == long_name
    assert (tmp_path / "captures" / "longname.rgb565").stat().st_size > 0
    collect_capture(tmp_path, f"{screen[0]}x{screen[1]}-en-light-longname")


@pytest.mark.parametrize("screen", [(128, 160), (320, 240)], ids=["compact", "wide"])
def test_actual_radio_list_scrolls_to_twenty_fifth_row(
    radio_native: Path, installed_languages: Path, tmp_path: Path, screen: tuple[int, int]
) -> None:
    state = tmp_path / "state"
    seed_for_scenario(state, "scroll")

    output = run_capture(
        radio_native,
        state,
        tmp_path,
        screen,
        "scroll",
        languages=installed_languages,
        locale="en",
        theme="light",
    )

    match = re.search(r'legends="([^|]*)\|([^|]*)\|([^|]*)"', output)
    assert match
    assert match.groups() == expected_legends("scroll", "en")
    metrics = capture_metrics(tmp_path, "scroll")
    texts = {item["text"] for item in metrics["objects"] if item["label"]}
    assert "S25" in texts
    assert "S01" not in texts
    assert (tmp_path / "captures" / "scroll.rgb565").stat().st_size > 0
    collect_capture(tmp_path, f"{screen[0]}x{screen[1]}-en-light-scroll")


@pytest.mark.parametrize("locale", LOCALES)
def test_actual_radio_initial_empty_list_uses_locale(
    radio_native: Path, installed_languages: Path, tmp_path: Path, locale: str
) -> None:
    state = tmp_path / "state"
    seed_preferences(state, first_scan_attempted=1)

    output = run_capture(
        radio_native,
        state,
        tmp_path,
        (240, 320),
        "emptyinitial",
        languages=installed_languages,
        locale=locale,
        theme="light",
    )

    match = re.search(r'legends="([^|]*)\|([^|]*)\|([^|]*)"', output)
    assert match
    assert match.groups() == expected_legends("emptyinitial", locale)
    texts = {item["text"] for item in capture_metrics(tmp_path, "emptyinitial")["objects"]}
    if locale == "ru":
        assert "Станций нет" in texts
        assert "No stations" not in texts
    else:
        assert "No stations" in texts
    collect_capture(tmp_path, f"240x320-{locale}-light-emptyinitial")


@pytest.mark.parametrize("locale", LOCALES)
def test_actual_radio_initial_unnamed_stopped_uses_locale(
    radio_native: Path, installed_languages: Path, tmp_path: Path, locale: str
) -> None:
    state = tmp_path / "state"
    seed_preferences(
        state,
        stations=[(1000, "", True)],
        last_frequency=1000,
        first_scan_attempted=1,
    )

    output = run_capture(
        radio_native,
        state,
        tmp_path,
        (240, 320),
        "stoppedinitial",
        languages=installed_languages,
        locale=locale,
        theme="light",
    )

    match = re.search(r'legends="([^|]*)\|([^|]*)\|([^|]*)"', output)
    assert match
    assert match.groups() == expected_legends("stoppedinitial", locale)
    texts = {item["text"] for item in capture_metrics(tmp_path, "stoppedinitial")["objects"]}
    if locale == "ru":
        assert "Остановлено" in texts
        assert "Stopped" not in texts
    else:
        assert "Stopped" in texts
    collect_capture(tmp_path, f"240x320-{locale}-light-stoppedinitial")
