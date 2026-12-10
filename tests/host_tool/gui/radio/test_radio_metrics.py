# SPDX-License-Identifier: GPL-2.0-only
"""Objective geometry and contrast measurements from the actual FM render."""

from __future__ import annotations

import json
import os
import re
import statistics
import struct
from pathlib import Path
from typing import TypedDict, cast

from tests import ROOT
from tests.host_tool.gui.radio.support import run_capture, seed_preferences

SCREENS = ((128, 128), (128, 160), (176, 220), (240, 320), (320, 240))
LOCALES = ("en", "ru")
THEMES = ("light", "dark")
STATES = ("playing", "stopped")
RULER = {
    "87,5": 87.5,
    "87.5": 87.5,
    "93": 93.0,
    "98": 98.0,
    "103": 103.0,
    "108": 108.0,
}
CONTRAST_PAIRS = (
    ("foreground", "background", 4.5, "frequency"),
    ("muted", "surface", 4.5, "ruler labels"),
    ("accent", "bar", 3.0, "side glyphs"),
    ("accent_text", "accent", 3.0, "centre glyph"),
    ("danger", "bar", 3.0, "needle"),
)


class MetricObject(TypedDict, total=False):
    """One LVGL object from the test-only tree snapshot."""

    id: str
    label: bool
    text: str
    text_w: int
    text_h: int
    parent: str
    x: int
    y: int
    w: int
    h: int
    font_line: int
    radius: int
    border: int


class Metrics(TypedDict):
    """The metrics snapshot written by the test-only observer."""

    surface: dict[str, int]
    objects: list[MetricObject]


class ProfileTokens(TypedDict):
    """The profile values used by the geometry checks."""

    margin: int
    gap_small: int


class Profile(TypedDict):
    """The parts of the shared UI profile used by the geometry checks."""

    themes: dict[str, dict[str, str]]
    profiles: dict[str, ProfileTokens]


class CaseResult(TypedDict, total=False):
    """Measured geometry for one captured state."""

    profile: str
    locale: str
    theme: str
    state: str
    surface: list[int]
    dial: list[int]
    needle_expected: float
    needle_actual: float
    needle_error: float
    ruler_label_center_error: dict[str, float]
    frequency_text: str
    frequency_text_w: int
    frequency_box: list[int]
    unit_text: str
    unit_text_w: int
    unit_gap: int
    group_center_error: float
    button_rects: list[list[int]]
    button_side_width_delta: int
    button_gap_delta: int
    centre_center_error: float
    button_group_center_error: float
    left_apex: str
    right_apex: str
    centre_fill: float
    centre_shape: str
    contrast: dict[str, float]
    legends: list[str]


def load_profile() -> Profile:
    return cast("Profile", json.loads((ROOT / "lib/fplinux/fplinux-ui-profile.json").read_text()))


def rgb565(value: str) -> int:
    red = int(value[1:3], 16) >> 3
    green = int(value[3:5], 16) >> 2
    blue = int(value[5:7], 16) >> 3
    return (red << 11) | (green << 5) | blue


def luminance(value: str) -> float:
    channels = []
    for offset in (1, 3, 5):
        channel = int(value[offset : offset + 2], 16) / 255
        channels.append(
            channel / 12.92 if channel <= 0.03928 else ((channel + 0.055) / 1.055) ** 2.4
        )
    return 0.2126 * channels[0] + 0.7152 * channels[1] + 0.0722 * channels[2]


def contrast(first: str, second: str) -> float:
    high, low = sorted((luminance(first), luminance(second)), reverse=True)
    return (high + 0.05) / (low + 0.05)


def frame_pixels(path: Path, width: int, height: int) -> list[int]:
    data = path.read_bytes()
    assert len(data) == width * height * 2
    return [pixel for (pixel,) in struct.iter_unpack("<H", data)]


def object_of(objects: list[MetricObject], key: str, value: object) -> MetricObject:
    for item in objects:
        if cast("dict[str, object]", item).get(key) == value:
            return item
    raise StopIteration(key)


def theme_contrast(profile: Profile, theme: str) -> dict[str, float]:
    palette = profile["themes"][theme]
    return {
        f"{text}/{background}": round(contrast(palette[text], palette[background]), 3)
        for text, background, _, _ in CONTRAST_PAIRS
    }


def measure_case(  # noqa: PLR0913, PLR0917 -- profile, metrics and render inputs.
    profile: Profile,
    metrics: Metrics,
    frame: Path,
    scenario: str,
    locale: str,
    theme: str,
    screen: tuple[int, int],
) -> CaseResult:
    surface = metrics["surface"]
    width, height = int(surface["w"]), int(surface["h"])
    objects = metrics["objects"]
    labels = [item for item in objects if item["label"]]
    ruler_items = [item for item in labels if item["text"] in RULER]
    assert ruler_items
    dial = object_of(objects, "id", ruler_items[0]["parent"])
    frequency = max(
        (item for item in labels if item["text"] and ("," in item["text"] or "." in item["text"])),
        key=lambda item: int(item["font_line"]),
    )
    unit = next(item for item in labels if item["text"] in {"MHz", "МГц"})
    canvas_id = frequency["parent"]
    buttons = sorted(
        (
            item
            for item in objects
            if item["parent"] == canvas_id
            and not item["label"]
            and item["radius"] == 3
            and item["border"] == 1
            and int(item["y"]) > height // 2
            and int(item["w"]) > 20
            and int(item["h"]) > 15
        ),
        key=lambda item: int(item["x"]),
    )
    assert len(buttons) == 3
    left, centre, right = buttons
    pixels = frame_pixels(frame, width, height)
    palette = profile["themes"][theme]
    danger = rgb565(palette["danger"])
    dial_x, dial_y = int(dial["x"]), int(dial["y"])
    dial_w, dial_h = int(dial["w"]), int(dial["h"])
    frequency_mhz = float(str(frequency["text"]).replace(",", "."))
    ratio = (frequency_mhz - 87.5) / 20.5
    inset = max(4, dial_h // 9) + 1
    axis_left = dial_x + 1 + inset
    axis_right = dial_x + dial_w - 2 - inset
    expected_needle = axis_left + ratio * (axis_right - axis_left)
    needle_x = [
        column
        for row in range(dial_y + dial_h // 2, dial_y + dial_h)
        for column in range(dial_x, dial_x + dial_w)
        if pixels[row * width + column] == danger
    ]
    assert needle_x
    actual_needle = statistics.median(needle_x)
    label_errors = {}
    for item in ruler_items:
        text = str(item["text"])
        if text not in {"87,5", "87.5", "108"}:
            expected = axis_left + (RULER[text] - 87.5) / 20.5 * (axis_right - axis_left)
            label_errors[text] = round(abs(int(item["x"]) + int(item["w"]) / 2 - expected), 2)
    group_left = min(int(frequency["x"]), int(unit["x"]))
    group_right = max(
        int(frequency["x"]) + int(frequency["text_w"]),
        int(unit["x"]) + int(unit["text_w"]),
    )
    group_error = round(abs((group_left + group_right) / 2 - (width - 1) / 2), 2)
    icon_colour = rgb565(palette["accent"])

    def distance(first: int, second: int) -> int:
        return (
            abs(((first >> 11) & 0x1F) - ((second >> 11) & 0x1F)) * 2
            + abs(((first >> 5) & 0x3F) - ((second >> 5) & 0x3F))
            + abs((first & 0x1F) - (second & 0x1F)) * 2
        )

    def icon_box(
        item: MetricObject, background: int
    ) -> tuple[int, int, int, int, list[int], list[tuple[int, int]]]:
        x1, y1, x2, y2 = (
            item["x"] + 2,
            item["y"] + 2,
            item["x"] + item["w"] - 2,
            item["y"] + item["h"] - 2,
        )
        points = [
            (column, row)
            for row in range(y1, y2)
            for column in range(x1, x2)
            if distance(pixels[row * width + column], background) > 24
        ]
        assert points
        xs = [point[0] for point in points]
        ys = [point[1] for point in points]
        columns = [0] * (max(xs) - min(xs) + 1)
        for column in xs:
            columns[column - min(xs)] += 1
        return min(xs), max(xs), min(ys), max(ys), columns, points

    def apex_side(box: tuple[int, int, int, int, list[int], list[tuple[int, int]]]) -> str:
        min_x, max_x, min_y, _, _, points = box
        top = [column for column, row in points if row <= min_y + 1]
        assert top
        return "left" if sum(top) / len(top) > (min_x + max_x) / 2 else "right"

    bar = rgb565(palette["bar"])
    left_box = icon_box(left, bar)
    right_box = icon_box(right, bar)
    centre_box = icon_box(centre, icon_colour)
    left_apex = apex_side(left_box)
    right_apex = apex_side(right_box)
    centre_fill = sum(centre_box[4]) / (
        (centre_box[1] - centre_box[0] + 1) * (centre_box[3] - centre_box[2] + 1)
    )
    centre_is_stop = scenario == "playing"
    result: CaseResult = {
        "profile": f"{width}x{height}",
        "locale": locale,
        "theme": theme,
        "state": scenario,
        "surface": [width, height],
        "dial": [dial_x, dial_y, dial_w, dial_h],
        "needle_expected": round(expected_needle, 2),
        "needle_actual": round(actual_needle, 2),
        "needle_error": round(abs(actual_needle - expected_needle), 2),
        "ruler_label_center_error": label_errors,
        "frequency_text": frequency["text"],
        "frequency_text_w": frequency["text_w"],
        "frequency_box": [frequency["x"], frequency["y"], frequency["w"], frequency["h"]],
        "unit_text": unit["text"],
        "unit_text_w": unit["text_w"],
        "unit_gap": int(unit["x"]) - (int(frequency["x"]) + int(frequency["text_w"])),
        "group_center_error": group_error,
        "button_rects": [[item["x"], item["y"], item["w"], item["h"]] for item in buttons],
        "button_side_width_delta": abs(int(left["w"]) - int(right["w"])),
        "button_gap_delta": abs(
            (int(centre["x"]) - (int(left["x"]) + int(left["w"])))
            - (int(right["x"]) - (int(centre["x"]) + int(centre["w"])))
        ),
        "centre_center_error": round(
            abs(int(centre["x"]) + int(centre["w"]) / 2 - (width - 1) / 2), 2
        ),
        "button_group_center_error": round(
            abs(
                int(centre["x"])
                + int(centre["w"]) / 2
                - (int(left["x"]) + int(right["x"]) + int(right["w"])) / 2
            ),
            2,
        ),
        "left_apex": left_apex,
        "right_apex": right_apex,
        "centre_fill": round(centre_fill, 3),
        "centre_shape": "stop" if centre_is_stop else "play",
        "contrast": theme_contrast(profile, theme),
    }
    assert result["needle_error"] <= 1.0
    assert all(error <= 1.5 for error in label_errors.values()), label_errors
    assert result["button_side_width_delta"] <= 1
    assert result["button_gap_delta"] <= 1
    assert result["button_group_center_error"] <= 1
    tokens = profile["profiles"][f"{screen[0]}x{screen[1]}"]
    margin = int(tokens["margin"])
    gap_small = max(2, int(tokens["gap_small"]))
    if screen[0] > screen[1]:
        assert abs(int(frequency["x"]) - margin) <= 1
        assert abs(result["unit_gap"] - gap_small) <= 1
    else:
        assert result["centre_center_error"] <= 1
        assert result["group_center_error"] <= 1
    assert result["left_apex"] == "left", left_box[4]
    assert result["right_apex"] == "right", right_box[4]
    if centre_is_stop:
        assert centre_fill > 0.9
    else:
        assert centre_fill < 0.7
        assert centre_box[4][0] > centre_box[4][-1] * 2
    assert int(frequency["text_w"]) <= int(frequency["w"]) + 2
    assert int(unit["text_w"]) <= int(unit["w"]) + 2
    for item in labels:
        assert int(item["text_w"]) <= int(item["w"]) + 2, (
            item["text"],
            item["parent"],
            item["x"],
            item["y"],
        )
        assert int(item["text_h"]) <= int(item["h"]) + 2, item
        assert int(item["x"]) >= 0
        assert int(item["y"]) >= 0
        assert int(item["x"]) + int(item["w"]) <= width, item
        assert int(item["y"]) + int(item["h"]) <= height, item
    return result


def test_actual_radio_object_geometry_contrast_and_icons(
    radio_native: Path, installed_languages: Path, tmp_path: Path
) -> None:
    profile = load_profile()
    results: list[CaseResult] = []
    for screen in SCREENS:
        for locale in LOCALES:
            for theme in THEMES:
                for scenario in STATES:
                    state = tmp_path / "state"
                    seed_preferences(
                        state,
                        stations=[
                            (930, "", False),
                            (975, "City FM", True),
                            (1080, "Edge FM", True),
                        ],
                        last_frequency=1080,
                        first_scan_attempted=1,
                    )
                    workspace = tmp_path / f"{screen[0]}x{screen[1]}-{locale}-{theme}-{scenario}"
                    output = run_capture(
                        radio_native,
                        state,
                        workspace,
                        screen,
                        scenario,
                        languages=installed_languages,
                        locale=locale,
                        theme=theme,
                        play_frequency=1080 if scenario == "playing" else None,
                    )
                    metrics = cast(
                        "Metrics",
                        json.loads(
                            (workspace / "captures" / f"{scenario}.metrics.json").read_text()
                        ),
                    )
                    result = measure_case(
                        profile,
                        metrics,
                        workspace / "captures" / f"{scenario}.rgb565",
                        scenario,
                        locale,
                        theme,
                        screen,
                    )
                    match = re.search(r'legends="([^|]*)\|([^|]*)\|([^|]*)"', output)
                    assert match
                    result["legends"] = list(match.groups())
                    results.append(result)
    table = tmp_path / "radio-metrics"
    table.mkdir()
    (table / "geometry.json").write_text(json.dumps(results, ensure_ascii=False, indent=2) + "\n")
    header = (
        "| surface | loc | theme | state | needle | ruler | "
        "group centring | button group | icons | centre |"
    )
    lines = [
        "# FM Radio native geometry and contrast",
        "",
        "Native app surfaces; status and soft-key bars are excluded; legends in geometry.json.",
        "",
        header,
        "| --- | --- | --- | --- | ---: | ---: | --- | --- | --- | --- |",
    ]
    for result in results:
        width, height = result["surface"]
        wide = width > height
        ruler = max(result["ruler_label_center_error"].values(), default=0)
        group = "wide left block" if wide else f"portrait {result['group_center_error']:.2f}"
        buttons = (
            f"wΔ{result['button_side_width_delta']} "
            f"gapΔ{result['button_gap_delta']} "
            f"group{result['button_group_center_error']:.2f}"
        )
        icons = f"{result['left_apex']}/{result['right_apex']}"
        centre = f"{result['centre_shape']} {result['centre_fill']:.3f}"
        lines.append(
            f"| {result['profile']} | {result['locale']} | {result['theme']} | "
            f"{result['state']} | {result['needle_error']:.2f} | {ruler:.2f} | "
            f"{group} | {buttons} | {icons} | {centre} |"
        )
    lines.extend(
        [
            "",
            "Field meanings:",
            "",
            (
                "- `needle` is the measured needle-line x error from the "
                "87.5-108.0 ratio on the shared inset axis."
            ),
            "- `ruler` is the largest inner label-center error from that axis.",
            (
                "- `group centring` is the frequency+unit group centered in the "
                "portrait content block. In the wide layout the group is "
                "intentionally left-aligned; its viewport offset is not an error "
                "and is reported as `wide left block`."
            ),
            (
                "- `button group` is side-width delta, gap delta and the centre "
                "button's centering within the left/centre/right trio. It is not "
                "a viewport-center requirement."
            ),
            (
                "- `centre` is the centre icon shape and measured fill ratio; a "
                "square stop is near 1.0 and a right-pointing play triangle is "
                "below 0.7."
            ),
        ]
    )
    (table / "summary.md").write_text("\n".join(lines) + "\n")
    log_root = os.environ.get("FPLINUX_LOG_ROOT")
    if log_root:
        destination = Path(log_root) / "radio-metrics"
        destination.mkdir(parents=True, exist_ok=True)
        (destination / "geometry.json").write_bytes((table / "geometry.json").read_bytes())
        (destination / "summary.md").write_bytes((table / "summary.md").read_bytes())
    for result in results:
        for text, background, minimum, label in CONTRAST_PAIRS:
            assert result["contrast"][f"{text}/{background}"] >= minimum, label
