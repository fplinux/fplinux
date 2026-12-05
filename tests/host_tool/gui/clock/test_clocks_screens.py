# SPDX-License-Identifier: GPL-2.0-only
"""Actual Clock input and captures with a controlled native session owner."""

from __future__ import annotations

import os
import shutil
from pathlib import Path
from typing import TYPE_CHECKING

import pytest

from tests import ROOT
from tests.c_harness import c_build_directory, compile_c
from tests.host_tool.gui.support.frame_pixels import (
    assert_hands_pivot_on_centre,
    measure_dial,
    pixel,
    rgb565,
)
from tests.host_tool.gui.support.list_rows import ListArea, frame_pixels, sequence_faults
from tests.host_tool.gui.support.png_capture import png_pixels
from tests.process import run_process

if TYPE_CHECKING:
    from collections.abc import Iterator

SCREENS = ROOT / "tests/host_tool/gui/clock/native"
KEYPAD = ROOT / "tests/host_tool/gui/screens/keypad.xkb"


@pytest.mark.parametrize("theme", ["light", "dark"])
def test_actual_alarm_time_focus_and_editing_are_visible(
    clocks_native: Path, tmp_path: Path, theme: str
) -> None:
    """The selected Time field receives OK and is visibly distinct before editing."""
    width, height = 320, 240
    result = run_process(
        [
            str(clocks_native / "clocks-screens"),
            str(width),
            str(height),
            str(clocks_native / "clocks"),
            str(KEYPAD),
            str(tmp_path / "session.sock"),
            str(tmp_path),
            "alarm-focus",
        ],
        name=f"observe actual alarm focus and OK in {theme}",
        env={
            "FPLINUX_CLOCKS_TEST_THEME": theme,
            "FPLINUX_CLOCKS_LANGUAGE_DIR": str(clocks_native / "languages"),
        },
        timeout=20,
    )
    (tmp_path / "capture.log").write_text(result.stdout + result.stderr, encoding="utf-8")
    log_root = os.environ.get("FPLINUX_LOG_ROOT")
    if log_root:
        shutil.copytree(
            tmp_path,
            Path(log_root) / f"clocks-alarm-focus-{theme}",
            dirs_exist_ok=True,
            ignore=shutil.ignore_patterns("session.sock"),
        )
    assert result.returncode == 0, result.stdout + result.stderr
    assert "alarm-focus: Time receives OK; Repeat receives Down" in result.stdout
    bounds = next(line for line in result.stdout.splitlines() if line.startswith("time-frame:"))
    left, top, right, bottom = map(int, bounds.split()[1:])
    assert 0 <= left < right < width
    assert 0 <= top < bottom < height
    frames = {
        name: frame_pixels((tmp_path / f"alarm-time-{name}.rgb565").read_bytes(), width)
        for name in ("focused", "unfocused", "editing")
    }
    # Ignore the existing two-pixel frame: focus must also be clear inside it.
    interior = [(x, y) for y in range(top + 3, bottom - 2) for x in range(left + 3, right - 2)]
    assert interior
    changed = sum(
        frames["focused"][y * width + x] != frames["unfocused"][y * width + x] for x, y in interior
    )
    assert changed >= len(interior) // 10, (
        f"only {changed}/{len(interior)} interior pixels changed"
    )

    def colour_distance(first: int, second: int) -> int:
        return (
            abs((first >> 11) - (second >> 11)) * 8
            + abs(((first >> 5) & 63) - ((second >> 5) & 63)) * 4
            + abs((first & 31) - (second & 31)) * 8
        )

    # A selected two-digit segment needs a visible area, not one changed pixel.
    segment_pixels = sum(
        colour_distance(frames["editing"][y * width + x], frames["focused"][y * width + x]) >= 192
        for x, y in interior
    )
    assert segment_pixels >= 100, f"only {segment_pixels} high-contrast segment pixels"


# Title band, row pitch and status plus soft-key bars of the Clock root:
# value rows use the detail pitch, landscape the ordinary one with a right
# value column.
ROOT_ROWS = {
    (128, 128): (25, 36, 32),
    (128, 160): (22, 35, 34),
    (176, 220): (26, 38, 43),
    (240, 320): (28, 43, 52),
    (320, 240): (28, 32, 41),
}
CAPTURE_STATES = (
    "clocks-home",
    "clocks-digital",
    "clocks-analog",
    "clocks-alarm-edit",
    "clocks-days",
    "clocks-pending",
    "clocks-error",
    "clocks-retry",
    "clocks-alarms",
    "clocks-timer",
    "clocks-duration",
    "clocks-stopwatch",
    "clocks-laps",
    "clocks-offset-picker",
    "clocks-offset-detail",
    "clocks-offset-edited",
    "clocks-world",
    "clocks-world-duplicate",
    "clocks-world-retry-add",
    "clocks-world-retry-delete",
    "clocks-world-tomorrow",
)


def test_fixed_offset_projection_crosses_calendar_and_supported_clock_edges(
    tmp_path: Path,
) -> None:
    """Real model and presentation project civil dates through a controlled formatter."""
    aport = ROOT / "alpine/aports/fplinux-clocks"
    peers = ROOT / "tests/host_tool/gui/clock"
    executable = tmp_path / "clock-presentation"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{ROOT / 'include'}",
            f"-I{ROOT / 'include/fplinux'}",
            f"-I{aport}",
            str(peers / "clock-presentation-test.c"),
            str(peers / "clock-presentation-format-boundary.c"),
            str(ROOT / "lib/fplinux-shared/fplinux-clock-model.c"),
            str(aport / "clock-presentation.c"),
            str(ROOT / "lib/fplinux/fplinux-utf8.c"),
            "-lintl",
        ],
        name="compile fixed-offset Clock presentation with a controlled UI formatter",
    )
    result = run_process(
        [str(executable)],
        name="project fixed offsets across calendar and clock boundaries",
        timeout=10,
        check=True,
    )
    assert result.stdout == (
        "clock-presentation: fixed offsets, calendar edges and invalid values passed\n"
    )
    assert result.stderr == ""


@pytest.fixture(scope="module")
def clocks_native(
    tmp_path_factory: pytest.TempPathFactory,
    ui_host_inputs: Path,
    ui_icon_resources: Path,
    installed_languages: Path,
) -> Iterator[Path]:
    """Build the real app and peer against the shared native UI inputs."""
    with c_build_directory(tmp_path_factory, "clocks-native") as directory:
        run_process(
            ["sh", str(SCREENS / "build-clocks.sh"), str(directory), str(ui_host_inputs)],
            name="build the real Clock and native capture peer",
            timeout=180,
            check=True,
        )
        (directory / "icons").symlink_to(ui_icon_resources, target_is_directory=True)
        (directory / "languages").symlink_to(installed_languages, target_is_directory=True)
        yield directory


@pytest.fixture(scope="module")
def clocks_screens(
    tmp_path_factory: pytest.TempPathFactory, ui_host_inputs: Path, clocks_native: Path
) -> Iterator[tuple[Path, str]]:
    """Capture all profiles through the maintained wrapper and the already built app."""
    with c_build_directory(tmp_path_factory, "clocks-screens") as output:
        result = run_process(
            [
                "sh",
                str(SCREENS / "render-clocks.sh"),
                str(output),
                str(ui_host_inputs),
                str(clocks_native),
            ],
            name="capture the actual Clock through its screenshot entrypoint",
            timeout=240,
        )
        (output / "capture.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        log_root = os.environ.get("FPLINUX_LOG_ROOT")
        if log_root:
            shutil.copytree(output, Path(log_root) / "clocks-screens", dirs_exist_ok=True)
        assert result.returncode == 0, result.stdout + result.stderr
        yield output, result.stdout


@pytest.mark.parametrize("arguments", [["-h"], ["--help"], ["--unknown", "--help"]])
def test_clocks_help_precedes_arguments_preferences_and_ui(
    clocks_native: Path, tmp_path: Path, arguments: list[str]
) -> None:
    state = tmp_path / "state"
    result = run_process(
        [str(clocks_native / "clocks"), *arguments],
        name="Clock help before resource access",
        env={
            "XDG_STATE_HOME": str(state),
            "FPLINUX_UI_SESSION_SOCKET": str(tmp_path / "missing.sock"),
            "WAYLAND_DISPLAY": "missing-clocks-display",
        },
        timeout=10,
    )
    assert result.returncode == 0
    assert "Usage: fplinux-clocks" in result.stdout
    assert result.stderr == ""
    assert not state.exists()


@pytest.mark.parametrize("argument", ["--unknown", "unexpected"])
def test_clocks_rejects_arguments_before_preferences_and_ui(
    clocks_native: Path, tmp_path: Path, argument: str
) -> None:
    state = tmp_path / "state"
    result = run_process(
        [str(clocks_native / "clocks"), argument],
        name="Clock invalid arguments before resource access",
        env={
            "XDG_STATE_HOME": str(state),
            "FPLINUX_UI_SESSION_SOCKET": str(tmp_path / "missing.sock"),
            "WAYLAND_DISPLAY": "missing-clocks-display",
        },
        timeout=10,
    )
    assert result.returncode == 2
    assert result.stdout == ""
    assert "fplinux-clocks:" in result.stderr
    assert not state.exists()


@pytest.mark.parametrize(
    ("scenario", "expected"),
    [
        (
            "activation-navigation",
            (
                "clocks-activation-navigation: OPEN returns home; RESUME keeps the timer; "
                "running clocks and laps survive\n"
            ),
        ),
        (
            "activation-draft",
            (
                "clocks-activation-draft: repeated OPEN keeps one Leave/Stay decision; "
                "Stay retains the draft and Leave opens home\n"
            ),
        ),
        (
            "activation-pending-success",
            (
                "clocks-activation-pending-success: OPEN defers home "
                "until one alarm mutation succeeds\n"
            ),
        ),
        (
            "activation-pending-failed",
            (
                "clocks-activation-pending-failed: OPEN keeps the request and failed draft; "
                "the error remains until dismissed\n"
            ),
        ),
        (
            "activation-pending-changed",
            (
                "clocks-activation-pending-changed: successful older mutation keeps "
                "the newer draft behind Leave/Stay\n"
            ),
        ),
        (
            "paused-timer-edit",
            (
                "clocks-paused-edit: unchanged Done and Cancel retain PAUSED 420123ms; "
                "replacement requires confirmation\n"
            ),
        ),
        (
            "snooze-once",
            (
                "clocks-snooze-once: pending reminder is visible; "
                "cancellation and disabled edits preserve Off\n"
            ),
        ),
        (
            "snooze-weekly",
            "clocks-snooze-weekly: explicit cancellation retains next regular occurrence\n",
        ),
        (
            "timer-late-ack",
            (
                "clocks-timer-late-ack: accepted 120s draft survives 90s ACK; "
                "second Save stores 120s\n"
            ),
        ),
        (
            "timer-unchanged-ack",
            "clocks-timer-unchanged-ack: unchanged 90s draft closes on Save ACK\n",
        ),
        (
            "active-confirm-late-ack",
            (
                "clocks-active-late-ack: confirmed 08:00 revision keeps 09:00 draft; "
                "next Save stores 09:00\n"
            ),
        ),
        (
            "active-confirm-unchanged-ack",
            "clocks-active-unchanged-ack: unchanged 08:00 draft closes after confirmation ACK\n",
        ),
        (
            "published-add-retry",
            (
                "clocks-published-retry: accepted ADD exposes its ID before synchronization; "
                "Retry saves its checkpoint\n"
            ),
        ),
        (
            "published-background-durable",
            (
                "clocks-background-durable: unchanged accepted draft saves without mutation; "
                "newer draft stays dirty and edits the same ID\n"
            ),
        ),
        (
            "ordinary-close-draft",
            (
                "clocks-ordinary-close: failed draft survives Stay and Save retry; "
                "Leave permits final close and discards newer draft\n"
            ),
        ),
        (
            "close-stay-retry",
            (
                "clocks-close-stay-retry: Stay resumes the pending alarm retry; "
                "serial and draft survive\n"
            ),
        ),
        (
            "storage-controls",
            (
                "clocks-storage-controls: directory sync EIO keeps navigation, ticking "
                "snapshots and running timer Stop available\n"
            ),
        ),
        (
            "storage-ring-retry",
            (
                "clocks-storage-ring-retry: checkpoint Retry keeps the ringing event and "
                "generation; restart retains the consumed alarm\n"
            ),
        ),
        (
            "missed-timer-localized",
            "clocks-missed-localized: expired timer uses Таймер; named alarm keeps Morning tea\n",
        ),
    ],
    ids=[
        "activation-navigation",
        "activation-draft",
        "activation-pending-success",
        "activation-pending-failed",
        "activation-pending-changed",
        "paused-timer-edit",
        "snooze-once",
        "snooze-weekly",
        "timer-late-ack",
        "timer-unchanged-ack",
        "active-confirm-late-ack",
        "active-confirm-unchanged-ack",
        "published-add-retry",
        "published-background-durable",
        "ordinary-close-draft",
        "close-stay-retry",
        "storage-controls",
        "storage-ring-retry",
        "missed-timer-localized",
    ],
)
def test_actual_clocks_acknowledgments_and_localized_missed_events(
    clocks_native: Path, tmp_path: Path, scenario: str, expected: str
) -> None:
    """Real widgets retain accepted edits; a gettext boundary localizes event kinds."""
    result = run_process(
        [
            str(clocks_native / "clocks-screens"),
            "240",
            "320",
            str(clocks_native / "clocks"),
            str(KEYPAD),
            str(tmp_path / "session.sock"),
            str(tmp_path),
            scenario,
        ],
        name=f"exercise actual Clock {scenario}",
        env={"FPLINUX_CLOCKS_TEST_TRANSLATIONS": "ru"}
        if scenario == "missed-timer-localized"
        else {},
        timeout=20,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    assert result.stdout == expected


@pytest.mark.parametrize(
    ("width", "height"),
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
)
def test_actual_stopwatch_keeps_hours_seconds_and_hundredths_within_content(
    clocks_native: Path, tmp_path: Path, width: int, height: int
) -> None:
    """The real canvas keeps a measured 01:01:01.23 readable in every profile."""
    result = run_process(
        [
            str(clocks_native / "clocks-screens"),
            str(width),
            str(height),
            str(clocks_native / "clocks"),
            str(KEYPAD),
            str(tmp_path / "session.sock"),
            str(tmp_path),
            "stopwatch-hour",
        ],
        name=f"measure actual stopwatch after one hour at {width}x{height}",
        timeout=20,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    assert result.stdout.splitlines()[-1] == (
        "clocks-stopwatch-hour: 01:01:01.23 remains readable; "
        "narrow screens separate smaller hundredths below large seconds"
    )


def test_actual_clocks_timer_wakes_only_for_visible_work_and_request_timeout(
    clocks_native: Path, tmp_path: Path
) -> None:
    """Observe real app-owned timer callbacks alongside its session requests."""
    result = run_process(
        [
            str(clocks_native / "clocks-screens"),
            "240",
            "320",
            str(clocks_native / "clocks"),
            str(KEYPAD),
            str(tmp_path / "session.sock"),
            str(tmp_path),
            "idle-deadlines",
        ],
        name="observe actual Clock timer deadlines and pending mutation",
        timeout=20,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    assert result.stdout == (
        "clocks-idle-deadlines: static and paused clocks sleep; "
        "running stopwatch ticks at 200ms; pending request waits for its timeout\n"
    )


@pytest.mark.parametrize(
    ("suffix", "surface"),
    [("-128x160", (128, 126)), ("", (240, 268)), ("-320x240", (320, 199))],
)
def test_actual_clocks_forms_requests_lifecycle_and_rendering_at_each_profile(
    clocks_screens: tuple[Path, str],
    suffix: str,
    surface: tuple[int, int],
) -> None:
    """Actual shared editors drive date alarms, countdowns, laps and fixed offsets."""
    output, transcript = clocks_screens
    for expected in (
        (
            "clocks-alarm: one TIME and DATE; 2024-02-29 08:45 UTC; "
            "visible Save; stale replies ignored; storage retry retains draft\n"
        ),
        "clocks-repeat: Tue Thu Sat; hidden once date; cancelled draft unchanged\n",
        (
            "clocks-retry: one automatic retry; bounded silence; explicit retry retains "
            "serial and payload; one alarm\n"
        ),
        (
            "clocks-late-ack: inline edit survives ADD acknowledgment; Cancel then EDIT "
            "keeps one alarm\n"
        ),
        "clocks-timer: one duration; 90s; pause, resume and stop\n",
        (
            "clocks-stopwatch: direct lap=2000ms; confirmed last lap; "
            "Right history keeps running; pause=2750ms\n"
        ),
        (
            "clocks-world: UTC default; +05:30; +05:45; -03:30 yesterday; "
            "-12:00 and +14:00 endpoints; duplicate rejected\n"
        ),
        (
            "clocks-world-edit: +05:30 to +06:30; Cancel and duplicate keep value; "
            "late +07:00 ACK keeps stable ID and order\n"
        ),
        (
            "clocks-world-late-ack: add selects new stable ID after Retry closes; "
            "delete leaves no stale detail\n"
        ),
        (
            "clocks-world-calendar: Jan 31 23:45 +05:45 = Feb 1 05:30; "
            "Dec 31 23:50 +05:45 = Jan 1 05:35; Tomorrow\n"
        ),
        "clocks-reopen: owner retains alarm, paused timer and stopwatch lap\n",
    ):
        assert transcript.count(expected) == 3
    assert transcript.count("clocks-face 00:00:00: glyphs and ") == 3
    for state in ("hidden", "background"):
        assert (
            transcript.count(
                f"clocks-idle {state}: no frames or requests; CPU under 100ms in 1200ms\n"
            )
            == 3
        )
    assert transcript.count("clocks: actual app, shared widgets and model wire completed\n") == 3
    frames = []
    width, height = surface
    for state in CAPTURE_STATES:
        actual_width, actual_height, pixels = png_pixels(output / f"{state}{suffix}.png")
        assert (actual_width, actual_height) == surface
        assert len({pixels[index : index + 3] for index in range(0, len(pixels), 3)}) > 1
        assert f"{state}: {width}x{height}\n" in transcript
        frames.append(pixels)
    assert len(set(frames)) == len(CAPTURE_STATES)


@pytest.mark.parametrize(
    "screen",
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
    ids=["128-128", "128-160", "176-220", "240-320", "320-240"],
)
@pytest.mark.parametrize("locale", ["en", "ru"])
@pytest.mark.parametrize("theme", ["light", "dark"])
def test_actual_clocks_root_values_fit_and_share_a_landscape_column(
    clocks_native: Path, tmp_path: Path, screen: tuple[int, int], locale: str, theme: str
) -> None:
    """Actual glyph rows show current clocks in bounds and scroll by whole or real part rows."""
    width, height = screen
    result = run_process(
        [
            str(clocks_native / "clocks-screens"),
            str(width),
            str(height),
            str(clocks_native / "clocks"),
            str(KEYPAD),
            str(tmp_path / "session.sock"),
            str(tmp_path),
            "root-values",
        ],
        name=f"measure actual Clock root values at {width}x{height} in {locale}/{theme}",
        env={
            "FPLINUX_CLOCKS_TEST_LOCALE": locale,
            "FPLINUX_CLOCKS_TEST_THEME": theme,
            "FPLINUX_CLOCKS_LANGUAGE_DIR": str(clocks_native / "languages"),
        },
        timeout=20,
    )
    (tmp_path / "capture.log").write_text(result.stdout + result.stderr, encoding="utf-8")
    log_root = os.environ.get("FPLINUX_LOG_ROOT")
    if log_root:
        shutil.copytree(
            tmp_path,
            Path(log_root) / f"clocks-root-values-{width}x{height}-{locale}-{theme}",
            dirs_exist_ok=True,
            ignore=shutil.ignore_patterns("session.sock"),
        )
    assert result.returncode == 0, result.stdout + result.stderr
    assert result.stdout.splitlines()[-1] == (
        "clocks-root-values: real glyphs and current alarm, timer, stopwatch and offset values "
        "fit; landscape shares a right column"
    )
    band, pitch, bars = ROOT_ROWS[screen]
    area = ListArea(
        width=width,
        top=band,
        bottom=height - bars,
        pitch=pitch,
        edge=(0, 2),
        divider=0xBE39 if theme == "light" else 0x3A29,
        highlight=0x3B0E if theme == "light" else 0xAE7B,
    )
    frames = {
        name: frame_pixels((tmp_path / f"clocks-root-{name}.rgb565").read_bytes(), width)
        for name in ("alarms", "timer", "stopwatch", "world")
    }
    assert sequence_faults(frames, area) == []


@pytest.mark.parametrize(
    "screen",
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
    ids=["128-128", "128-160", "176-220", "240-320", "320-240"],
)
@pytest.mark.parametrize("theme", ["light", "dark"])
def test_actual_clock_face_hands_pivot_on_the_dial_centre(
    clocks_native: Path, tmp_path: Path, screen: tuple[int, int], theme: str
) -> None:
    """At 00:00:00 the real face's upright hands straddle the ring's centre.

    The 2 px hour and minute hands take the two middle columns and end on the
    centre row; the 1 px second hand takes the column before the centre.
    """
    width, height = screen
    result = run_process(
        [
            str(clocks_native / "clocks-screens"),
            str(width),
            str(height),
            str(clocks_native / "clocks"),
            str(KEYPAD),
            str(tmp_path / "session.sock"),
            str(tmp_path),
            "analog-face",
        ],
        name=f"capture the actual Clock face at {width}x{height} in {theme}",
        env={"FPLINUX_CLOCKS_TEST_THEME": theme},
        timeout=20,
    )
    (tmp_path / "capture.log").write_text(result.stdout + result.stderr, encoding="utf-8")
    log_root = os.environ.get("FPLINUX_LOG_ROOT")
    if log_root:
        shutil.copytree(
            tmp_path,
            Path(log_root) / f"clocks-analog-face-{width}x{height}-{theme}",
            dirs_exist_ok=True,
            ignore=shutil.ignore_patterns("session.sock"),
        )
    assert result.returncode == 0, result.stdout + result.stderr
    size = next(
        line.split(": ")[1]
        for line in result.stdout.splitlines()
        if line.startswith("clocks-analog:")
    )
    frame_width = int(size.split("x")[0])
    background, ink, second = {
        "light": ("#F7F7F7", "#181818", "#A55D00"),
        "dark": ("#101010", "#DEDFDE", "#EFAA52"),
    }[theme]
    frame = (tmp_path / "clocks-analog.rgb565").read_bytes()
    rows = len(frame) // (2 * frame_width)
    # The content starts at the first background row below the title band.
    content_top = next(
        y
        for y in range(rows)
        if all(pixel(frame, frame_width, x, y) == rgb565(background) for x in range(frame_width))
    )
    dial = measure_dial(frame, frame_width, content_top, rgb565(background), rgb565(second))
    assert_hands_pivot_on_centre(frame, frame_width, dial, rgb565(ink))
    digital = (tmp_path / "clocks-digital.rgb565").read_bytes()
    brand = [
        (x, y)
        for y in range(content_top, rows)
        for x in range(frame_width)
        if pixel(digital, frame_width, x, y) == rgb565(second)
    ]
    assert brand
    columns = sorted({x for x, _ in brand})
    assert columns[0] < frame_width // 2 < columns[-1]
    assert any(columns[index + 1] - columns[index] > 1 for index in range(len(columns) - 1))
    assert max(y for _, y in brand) - min(y for _, y in brand) < 25
