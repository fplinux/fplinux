# SPDX-License-Identifier: GPL-2.0-only
"""FM Radio lifecycle, one station list and direct controls in the actual app."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest

from tests.host_tool.gui.radio.support import (
    read_preferences,
    run_peer,
    seed_preferences,
    stations,
)
from tests.host_tool.gui.radio.test_radio_metrics import (
    frame_pixels,
    load_profile,
    rgb565,
)

if TYPE_CHECKING:
    from pathlib import Path


def test_first_scan_waits_for_visibility_cancels_and_does_not_repeat(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    workspace = tmp_path / "clean"
    seed_preferences(state)

    run_peer(radio_native, state, workspace, "clean", languages=installed_languages)

    preferences = read_preferences(state)
    assert preferences["first_scan_attempted"] == 1
    assert preferences["last_frequency"] == 0
    assert preferences["station_count"] == 0

    run_peer(radio_native, state, tmp_path / "reopen", "reopen", languages=installed_languages)
    assert read_preferences(state) == preferences


def test_clean_close_before_visibility_keeps_first_scan_pending(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    seed_preferences(state)

    run_peer(
        radio_native,
        state,
        tmp_path / "previsibility",
        "previsibility-close",
        languages=installed_languages,
    )
    assert read_preferences(state)["first_scan_attempted"] == 0

    run_peer(
        radio_native,
        state,
        tmp_path / "first-visible",
        "clean",
        languages=installed_languages,
    )
    assert read_preferences(state)["first_scan_attempted"] == 1


def test_successful_scan_plays_first_and_steps_on_the_same_lease(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    seed_preferences(state, first_scan_attempted=1)

    run_peer(radio_native, state, tmp_path / "scan", "scan", languages=installed_languages)

    preferences = read_preferences(state)
    assert preferences["last_frequency"] == 930
    assert [
        (item["frequency"], item["name"], item["personal"]) for item in stations(preferences)
    ] == [(930, "", 0), (980, "", 0)]


def test_background_scan_saves_and_selects_without_starting_playback(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    seed_preferences(state, first_scan_attempted=1)

    run_peer(
        radio_native, state, tmp_path / "background", "background", languages=installed_languages
    )

    preferences = read_preferences(state)
    assert preferences["last_frequency"] == 1014
    assert [
        (item["frequency"], item["name"], item["personal"]) for item in stations(preferences)
    ] == [(1014, "", 0), (1045, "", 0)]


def test_close_in_same_poll_pass_does_not_persist_or_play(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    seed_preferences(state, first_scan_attempted=1)

    run_peer(
        radio_native,
        state,
        tmp_path / "close-same-poll",
        "close-same-poll",
        languages=installed_languages,
    )

    preferences = read_preferences(state)
    assert preferences["station_count"] == 0
    assert preferences["last_frequency"] == 0


def test_cancel_restores_full_pointer_without_forced_redraw(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    captures = tmp_path / "captures"
    seed_preferences(
        state,
        stations=[(1045, "", True)],
        last_frequency=1045,
        first_scan_attempted=1,
    )

    run_peer(
        radio_native,
        state,
        tmp_path / "cancel-redraw",
        "cancel-redraw",
        languages=installed_languages,
        capture_dir=captures,
    )

    danger = rgb565(load_profile()["themes"]["light"]["danger"])

    def needle(name: str) -> tuple[int, tuple[int, int, int, int] | None]:
        path = captures / f"{name}.rgb565"
        width = 240
        height = path.stat().st_size // (2 * width)
        pixels = frame_pixels(path, width, height)
        points = [
            (index % width, index // width)
            for index, pixel in enumerate(pixels)
            if pixel == danger
        ]
        if not points:
            return 0, None
        xs = [point[0] for point in points]
        ys = [point[1] for point in points]
        return len(points), (min(xs), min(ys), max(xs), max(ys))

    before = needle("pointer-before")
    search = needle("pointer-search")
    after = needle("pointer-after")
    assert before[0] > 80, before
    assert search == (0, None), search
    assert after == before


def test_merge_keeps_personal_and_ignores_empty_partial_and_failed_write(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    marker = tmp_path / "save-failure"
    seed_preferences(
        state,
        stations=[(930, "", False), (980, "City", True), (1045, "", True)],
        last_frequency=980,
        first_scan_attempted=1,
    )

    run_peer(
        radio_native,
        state,
        tmp_path / "merge",
        "merge",
        languages=installed_languages,
        marker=marker,
        metrics=tmp_path / "merge-metrics.json",
    )

    preferences = read_preferences(state)
    assert preferences["last_frequency"] == 980
    assert [
        (item["frequency"], item["name"], item["personal"]) for item in stations(preferences)
    ] == [(980, "City", 1), (1014, "", 0), (1045, "", 1)]

    run_peer(radio_native, state, tmp_path / "merge-reopen", "idle", languages=installed_languages)
    assert read_preferences(state) == preferences


def test_published_unsynced_warning_survives_rescan_restore_and_dismissal(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    marker = tmp_path / "unsynced"
    seed_preferences(
        state,
        stations=[(1080, "Edge FM", True)],
        last_frequency=1080,
        first_scan_attempted=1,
    )

    run_peer(
        radio_native,
        state,
        tmp_path / "rescan-warning",
        "rescan-warning",
        languages=installed_languages,
        unsynced=marker,
        metrics=tmp_path / "rescan-metrics.json",
    )

    preferences = read_preferences(state)
    assert [item["frequency"] for item in stations(preferences)] == [1014, 1080]
    assert preferences["last_frequency"] == 1080


def test_published_unsynced_warning_survives_autoplay_failure(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    marker = tmp_path / "unsynced"
    seed_preferences(state, first_scan_attempted=1)

    run_peer(
        radio_native,
        state,
        tmp_path / "autoplay-warning",
        "autoplay-warning",
        languages=installed_languages,
        unsynced=marker,
        metrics=tmp_path / "autoplay-metrics.json",
    )

    preferences = read_preferences(state)
    assert preferences["last_frequency"] == 980
    assert [item["frequency"] for item in stations(preferences)] == [980]


def test_legacy_names_survive_more_than_twenty_and_whole_band_scroll(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    legacy = [(1000 + index, f"Station {index}", None) for index in reversed(range(25))]
    seed_preferences(state, stations=legacy, last_frequency=1000, first_scan_attempted=1)

    run_peer(radio_native, state, tmp_path / "legacy", "legacy", languages=installed_languages)

    preferences = read_preferences(state)
    assert preferences["last_frequency"] == 1024
    saved = stations(preferences)
    assert len(saved) == 25
    assert [item["frequency"] for item in saved] == list(range(1000, 1025))
    assert [item["name"] for item in saved] == [f"Station {index}" for index in range(25)]
    assert all(item["personal"] == 1 for item in saved)


def test_saved_list_without_last_frequency_selects_first_without_sound(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    seed_preferences(
        state,
        stations=[(980, "First", True), (1045, "Second", True)],
        last_frequency=0,
        first_scan_attempted=1,
    )

    run_peer(
        radio_native,
        state,
        tmp_path / "fallback",
        "fallback",
        languages=installed_languages,
    )

    preferences = read_preferences(state)
    assert preferences["last_frequency"] == 980


def test_legacy_insertion_order_is_sorted_on_read_without_losing_names(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    seed_preferences(
        state,
        stations=[(1045, "A", None), (875, "C", None), (980, "B", None)],
        last_frequency=1045,
        first_scan_attempted=1,
    )

    run_peer(
        radio_native,
        state,
        tmp_path / "legacy-order",
        "legacy-order",
        languages=installed_languages,
    )

    preferences = read_preferences(state)
    assert preferences["last_frequency"] == 1045
    assert [
        (item["frequency"], item["name"], item["personal"]) for item in stations(preferences)
    ] == [(875, "C", 1), (980, "B", 1), (1045, "A", 1)]


@pytest.mark.parametrize("locale", ["en", "ru"])
def test_direct_form_and_arrow_modes_work_in_both_locales(
    radio_native: Path, installed_languages: Path, tmp_path: Path, locale: str
) -> None:
    state = tmp_path / "state"
    seed_preferences(
        state,
        stations=[(1045, "", True)],
        last_frequency=980,
        first_scan_attempted=1,
    )

    run_peer(
        radio_native,
        state,
        tmp_path / f"controls-{locale}",
        "controls",
        languages=installed_languages,
        locale=locale,
    )

    preferences = read_preferences(state)
    assert preferences["arrow_mode"] == 1
    assert preferences["last_frequency"] == 1001
    assert [(item["frequency"], item["personal"]) for item in stations(preferences)] == [(1045, 1)]


def test_rename_and_remove_current_station_keep_playback(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    seed_preferences(
        state,
        stations=[(930, "", False), (980, "Old", True), (1045, "", True)],
        last_frequency=980,
        first_scan_attempted=1,
    )

    run_peer(
        radio_native,
        state,
        tmp_path / "rename-delete",
        "rename-delete",
        languages=installed_languages,
    )

    preferences = read_preferences(state)
    assert preferences["last_frequency"] == 980
    assert [
        (item["frequency"], item["name"], item["personal"]) for item in stations(preferences)
    ] == [(930, "", 0), (1045, "", 1)]


def test_remove_last_station_updates_main_options_order(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    seed_preferences(
        state,
        stations=[(1080, "Edge FM", True)],
        last_frequency=1080,
        first_scan_attempted=1,
    )

    run_peer(
        radio_native,
        state,
        tmp_path / "remove-last",
        "remove-last",
        languages=installed_languages,
    )

    preferences = read_preferences(state)
    assert preferences["station_count"] == 0
    assert preferences["last_frequency"] == 1080


def test_arrow_frequency_mode_survives_reopening(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    state = tmp_path / "state"
    seed_preferences(
        state,
        stations=[(1000, "", True)],
        last_frequency=1000,
        arrows=1,
        first_scan_attempted=1,
    )

    run_peer(
        radio_native,
        state,
        tmp_path / "arrow-persist",
        "arrow-persist",
        languages=installed_languages,
    )

    preferences = read_preferences(state)
    assert preferences["arrow_mode"] == 1
    assert preferences["last_frequency"] == 1001
