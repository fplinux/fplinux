# SPDX-License-Identifier: GPL-2.0-only
"""Actual UI frames, input and media lifecycle through controlled service peers."""

from __future__ import annotations

import os
import shutil
import struct
from dataclasses import dataclass
from pathlib import Path
from typing import cast

import pytest

from tests import ROOT
from tests.c_harness import compile_c, session_wire_sources
from tests.gettext_support import gettext_link_flags
from tests.process import run_process


@pytest.fixture(scope="module")
def client_frames(
    tmp_path_factory: pytest.TempPathFactory,
    lvgl_library: tuple[Path, Path],
    ui_activity_masks: Path,
    installed_languages: Path,
) -> Path:
    """Link the actual UI library and renderer against real Wayland libraries."""
    directory = tmp_path_factory.mktemp("ui-client-frames")
    (directory / "languages").symlink_to(installed_languages, target_is_directory=True)
    protocol = "/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml"
    for kind, filename in (
        ("client-header", "xdg-shell-client-protocol.h"),
        ("server-header", "xdg-shell-server-protocol.h"),
        ("private-code", "xdg-shell-protocol.c"),
    ):
        run_process(
            ["wayland-scanner", kind, protocol, str(directory / filename)],
            name=f"generate the test xdg-shell {kind}",
            timeout=10,
            check=True,
        )
    headers, archive = lvgl_library
    flags = run_process(
        [
            "pkg-config",
            "--cflags",
            "--libs",
            "wayland-client",
            "wayland-server",
            "xkbcommon",
            "json-c",
        ],
        name="resolve the actual client and compositor libraries",
        timeout=10,
        check=True,
    ).stdout.split()
    executable = directory / "client-frames"
    sources = [
        "fplinux-ui.c",
        "fplinux-ui-marquee.c",
        "fplinux-ui-ambient.c",
        "fplinux-ui-style.c",
        "fplinux-audio-client.c",
        "fplinux-ui-frame.c",
        "fplinux-ui-prefs.c",
        "fplinux-ui-view-settings.c",
        "fplinux-ui-session.c",
        "fplinux-ui-text.c",
        "fplinux-ui-text-model.c",
        "fplinux-ui-symbol-picker.c",
        "fplinux-text-input.c",
        "fplinux-ui-menu.c",
        "screen/fplinux-ui-screen.c",
        "screen/fplinux-ui-form.c",
        "fplinux-ui-image.c",
        "fplinux-ui-screen-model.c",
        "fplinux-ui-listview.c",
        "fplinux-ui-locale.c",
        "fplinux-ui-profile.c",
        "fplinux-ui-softkey-layout.c",
        "fplinux-multitap.c",
        "fplinux-language.c",
        "fplinux-utf8.c",
    ]
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-isystem",
            str(headers),
            "-DLV_KCONFIG_IGNORE",
            "-DLV_LVGL_H_INCLUDE_SYSTEM",
            f'-DLV_CONF_PATH="{ROOT / "alpine/aports/fplinux-lvgl/lv_conf.h"}"',
            f"-I{ROOT / 'include/fplinux'}",
            f"-I{ui_activity_masks}",
            f"-I{ROOT / 'tests/host_tool/gui/screens'}",
            f"-I{directory}",
            str(ROOT / "tests/host_tool/gui/ui/ui-client-frames.c"),
            str(ROOT / "tests/host_tool/gui/ui/ui-form-boundaries.c"),
            str(ROOT / "tests/host_tool/gui/ui/ui-form-flow.c"),
            str(ROOT / "tests/host_tool/gui/ui/ui-screen-navigation.c"),
            str(ROOT / "tests/host_tool/gui/ui/ui-screen-wait.c"),
            str(ROOT / "tests/host_tool/gui/screens/ui-frame-peer.c"),
            *(str(ROOT / "lib/fplinux" / source) for source in sources),
            *session_wire_sources(),
            str(ROOT / "lib/fplinux-shared/fplinux-audio-stream-wire.c"),
            str(directory / "xdg-shell-protocol.c"),
            str(archive),
            *flags,
            *gettext_link_flags(),
            "-lm",
            "-ltinycbor",
            "-Wl,--wrap=strdup",
            "-Wl,--wrap=fplinux_language_load",
            "-Wl,--wrap=fplinux_language_list",
        ],
        name="link the complete UI client and test compositor",
    )
    return executable


@dataclass(frozen=True)
class FormGeometry:
    """Independent pixel expectations for one rendered Form surface."""

    profile: str
    width: int
    height: int
    title: int
    row: int
    margin: int
    padding: int
    spacing: int
    caption_gap: int
    three_rows: int


@pytest.fixture(
    scope="module",
    params=[
        FormGeometry("128x128", 128, 96, 25, 24, 4, 2, 4, 2, 71),
        FormGeometry("128x160", 128, 126, 22, 23, 4, 2, 4, 2, 68),
        FormGeometry("176x220", 176, 177, 26, 27, 6, 4, 6, 3, 80),
        FormGeometry("240x320", 240, 268, 28, 33, 8, 6, 8, 4, 98),
        FormGeometry("320x240", 320, 199, 28, 32, 6, 4, 6, 3, 95),
    ],
    ids=lambda geometry: geometry.profile,
)
def form_boundary_frames(
    client_frames: Path,
    tmp_path_factory: pytest.TempPathFactory,
    request: pytest.FixtureRequest,
) -> tuple[FormGeometry, Path]:
    """Capture actual Form objects and LVGL pixels through the real client transport."""
    geometry = cast("FormGeometry", request.param)
    output = tmp_path_factory.mktemp(f"form-boundaries-{geometry.profile}")
    try:
        result = run_process(
            [
                str(client_frames),
                f"form-boundaries-{geometry.profile}",
                str(output / "session.sock"),
                str(output),
            ],
            env={"FPLINUX_TEST_FORM_KEYMAP": str(ROOT / "tests/host_tool/gui/screens/keypad.xkb")},
            name=f"render form boundaries at {geometry.profile}",
            timeout=15,
        )
        (output / "capture.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        assert result.returncode == 0, result.stdout + result.stderr
        assert result.stdout.endswith(f"form-boundaries-{geometry.profile}: ok\n")
    finally:
        log_root = os.environ.get("FPLINUX_LOG_ROOT")
        if log_root:
            shutil.copytree(
                output,
                Path(log_root) / f"form-boundaries-{geometry.profile}",
                dirs_exist_ok=True,
                ignore=shutil.ignore_patterns("session.sock"),
            )
    return geometry, output


def form_column(output: Path, name: str, geometry: FormGeometry) -> list[int]:
    pixels = (output / f"{name}.rgb565").read_bytes()
    assert len(pixels) == geometry.width * geometry.height * 2
    return [
        struct.unpack_from("<H", pixels, 2 * y * geometry.width)[0] for y in range(geometry.height)
    ]


def form_text_geometry(output: Path, name: str) -> tuple[int, ...]:
    for line in (output / "geometry.tsv").read_text(encoding="utf-8").splitlines():
        captured, *coordinates = line.split("\t")
        if captured == name:
            return tuple(map(int, coordinates))
    raise AssertionError(f"missing form observation: {name}")


# The captured light palette: accent #396173, border #bdc7ce, background #f7f7f7.
FORM_ACCENT = 0x3B0E
FORM_BORDER = 0xBE39
FORM_BACKGROUND = 0xF7BE


def test_form_choice_rows_touch_header_each_other_and_the_bottom_boundary(
    form_boundary_frames: tuple[FormGeometry, Path],
) -> None:
    """Three adjacent rows fit with list geometry; a short terminal row has no divider."""
    geometry, output = form_boundary_frames
    first = form_column(output, "three-first", geometry)
    last = form_column(output, "three-last", geometry)
    assert first[geometry.title - 1] == FORM_BORDER
    assert [y for y, colour in enumerate(first) if colour == FORM_ACCENT] == list(
        range(geometry.title, geometry.title + geometry.row - 1)
    )
    assert [y for y in range(geometry.title, geometry.height) if first[y] == FORM_BORDER] == [
        geometry.title + geometry.row - 1,
        geometry.title + 2 * geometry.row - 1,
    ]
    highlighted = [y for y, colour in enumerate(last) if colour == FORM_ACCENT]
    assert highlighted == list(
        range(geometry.title + 2 * geometry.row, geometry.title + geometry.three_rows)
    )
    assert highlighted[-1] - geometry.title + 1 == geometry.three_rows

    single = form_column(output, "single", geometry)
    assert single[geometry.title + geometry.row - 1] == FORM_BACKGROUND
    assert FORM_BORDER not in single[geometry.title :]
    bottom = form_column(output, "long-bottom", geometry)
    assert bottom[geometry.height - geometry.row] == FORM_BORDER
    assert [y for y, colour in enumerate(bottom) if colour == FORM_ACCENT] == list(
        range(geometry.height - geometry.row + 1, geometry.height)
    )


def test_form_content_and_choice_caption_keep_their_ordinary_spacing(
    form_boundary_frames: tuple[FormGeometry, Path],
) -> None:
    """Text boundaries keep spacing, and the caption keeps its smaller row gap."""
    geometry, output = form_boundary_frames
    mixed = form_column(output, "mixed-first", geometry)
    _, before_bottom, _, _, _ = form_text_geometry(output, "mixed-first")
    selected = [y for y, colour in enumerate(mixed) if colour == FORM_ACCENT]
    assert selected[0] - before_bottom - 1 == geometry.spacing
    assert mixed[selected[0] + geometry.row - 1] == FORM_BORDER

    bottom = form_column(output, "mixed-bottom", geometry)
    _, _, after_top, _, _ = form_text_geometry(output, "mixed-bottom")
    selected = [y for y, colour in enumerate(bottom) if colour == FORM_ACCENT]
    assert after_top - selected[-1] - 2 == geometry.spacing
    assert bottom[selected[-1] + 1] == FORM_BACKGROUND

    caption = form_column(output, "caption", geometry)
    _, _, _, caption_top, caption_bottom = form_text_geometry(output, "caption")
    selected = [y for y, colour in enumerate(caption) if colour == FORM_ACCENT]
    assert caption_top == geometry.title + geometry.padding
    assert selected[0] - caption_bottom - 1 == geometry.caption_gap

    before_top, before_bottom, after_top, _, _ = form_text_geometry(output, "text-only")
    assert before_top == geometry.title + geometry.padding
    assert after_top - before_bottom - 1 == geometry.spacing


def test_form_item_mutations_have_the_same_pixels_as_the_final_visible_order(
    form_boundary_frames: tuple[FormGeometry, Path],
) -> None:
    """Hide, show, delete, move and reset recalculate both edge and neighbor boundaries."""
    _, output = form_boundary_frames
    for changed, direct in (
        ("hidden-text", "two-direct"),
        ("hidden-row", "two-direct"),
        ("shown-row", "three-first"),
        ("deleted-row", "two-direct"),
        ("shown-text", "text-between"),
        ("mixed-moved", "mixed-first"),
        ("reset-text", "text-only"),
    ):
        assert (output / f"{changed}.rgb565").read_bytes() == (
            output / f"{direct}.rgb565"
        ).read_bytes(), (changed, direct)


def test_form_choice_and_string_omit_empty_captions(
    form_boundary_frames: tuple[FormGeometry, Path],
) -> None:
    geometry, output = form_boundary_frames
    choice = form_column(output, "choice-empty-caption", geometry)
    assert choice[geometry.title] == FORM_ACCENT
    assert (output / "choice-empty-caption.rgb565").read_bytes() == (
        output / "choice-null-caption.rgb565"
    ).read_bytes()

    assert (output / "string-empty-caption.rgb565").read_bytes() == (
        output / "text-only.rgb565"
    ).read_bytes()
    plain_top, _, _, _, _ = form_text_geometry(output, "text-only")
    text_top, _, _, caption_top, caption_bottom = form_text_geometry(output, "string-caption")
    assert caption_top == plain_top
    assert text_top == caption_bottom + 1 + geometry.caption_gap


@dataclass(frozen=True)
class FormArea:
    """Inclusive pixel bounds in the captured client surface."""

    left: int
    top: int
    right: int
    bottom: int


@dataclass(frozen=True)
class FormPropertyObservation:
    """Geometry and command state recorded together for one displayed form."""

    row: FormArea
    name: FormArea
    value: FormArea
    next_row: FormArea
    viewport: FormArea
    focus: int
    calls: int


def form_property_observation(output: Path, name: str) -> FormPropertyObservation:
    for line in (output / "properties.tsv").read_text(encoding="utf-8").splitlines():
        captured, *coordinates = line.split("\t")
        if captured != name:
            continue
        values = list(map(int, coordinates))
        return FormPropertyObservation(
            FormArea(*values[0:4]),
            FormArea(*values[4:8]),
            FormArea(*values[8:12]),
            FormArea(*values[12:16]),
            FormArea(*values[16:20]),
            values[20],
            values[21],
        )
    raise AssertionError(f"missing form property observation: {name}")


def test_form_stacked_properties_divide_only_adjacent_visible_properties(
    form_boundary_frames: tuple[FormGeometry, Path],
) -> None:
    """Property groups own their full-width line; paragraphs retain the String contract."""
    geometry, output = form_boundary_frames
    observation = form_property_observation(output, "properties")
    pixels = (output / "properties.rgb565").read_bytes()
    assert observation.name.left == geometry.margin
    assert observation.name.top == geometry.title + geometry.padding
    assert observation.value.top - observation.name.bottom - 1 == geometry.caption_gap
    row_width = observation.row.right - observation.row.left + 1
    assert (
        struct.unpack_from(f"<{row_width}H", pixels, 2 * observation.row.bottom * geometry.width)
        == (FORM_BORDER,) * row_width
    )
    assert observation.next_row.top - observation.row.bottom - 1 == geometry.spacing
    bottom = form_property_observation(output, "properties-bottom")
    assert bottom.next_row.bottom < geometry.height
    assert (
        form_column(output, "properties-bottom", geometry)[bottom.next_row.bottom] != FORM_BORDER
    )
    for name in ("strings", "properties-separated", "property-heading"):
        assert FORM_BORDER not in form_column(output, name, geometry)[geometry.title :]

    for changed, direct in (
        ("properties-hidden", "properties"),
        ("properties-deleted", "properties"),
        ("properties-empty", "properties"),
        ("properties-empty-cleared", "properties"),
        ("properties-empty-filled", "properties-separated"),
        ("properties-moved-apart", "properties-separated"),
        ("properties-moved-together", "properties-after-text"),
    ):
        assert (output / f"{changed}.rgb565").read_bytes() == (
            output / f"{direct}.rgb565"
        ).read_bytes(), (changed, direct)


def test_form_value_commands_preserve_geometry_and_follow_item_lifecycle(
    form_boundary_frames: tuple[FormGeometry, Path],
) -> None:
    """A metric becomes an action in place; commands and focus follow hide, move and delete."""
    geometry, output = form_boundary_frames
    readonly = form_property_observation(output, "values")
    action = form_property_observation(output, "values-command")
    assert readonly.row.bottom - readonly.row.top + 1 == geometry.row
    assert readonly.name.top == readonly.value.top
    assert readonly.name.left == geometry.margin
    assert readonly.value.right == geometry.width - geometry.margin - 1
    assert readonly.next_row.top == readonly.row.bottom + 1
    column = form_column(output, "values", geometry)
    assert column[readonly.row.bottom] == FORM_BORDER
    assert column[readonly.next_row.bottom] == FORM_BACKGROUND
    assert readonly.focus > 1
    assert action.focus == 0
    assert form_column(output, "values-command", geometry)[action.row.top : action.row.bottom] == [
        FORM_ACCENT
    ] * (geometry.row - 1)
    for name in ("values-command", "values-activated", "values-command-removed"):
        changed = form_property_observation(output, name)
        assert (changed.row, changed.name, changed.value, changed.next_row) == (
            readonly.row,
            readonly.name,
            readonly.value,
            readonly.next_row,
        )
    assert form_property_observation(output, "values-activated").calls == 1
    assert form_property_observation(output, "values-command-removed").focus > 1
    assert (output / "values.rgb565").read_bytes() == (
        output / "values-command-removed.rgb565"
    ).read_bytes()
    assert form_property_observation(output, "values-action-hidden").focus == 1
    assert form_property_observation(output, "values-action-moved").focus == 1
    assert form_property_observation(output, "values-action-deleted").focus == 0


def test_form_multiline_values_update_and_read_before_focus_moves(
    form_boundary_frames: tuple[FormGeometry, Path],
) -> None:
    """A twenty-line action uses the final viewport width and reveals both reading directions."""
    geometry, output = form_boundary_frames
    short = form_property_observation(output, "values-command-restored")
    wrapped = form_property_observation(output, "values-long-settled")
    restored = form_property_observation(output, "values-short-update")
    assert wrapped.focus == 0
    assert wrapped.value.top - wrapped.name.bottom - 1 == geometry.caption_gap
    assert wrapped.value.right - wrapped.value.left + 1 == (
        geometry.width - 4 - 2 * geometry.margin
    )
    assert wrapped.value.bottom - wrapped.value.top + 1 == 20 * (
        wrapped.name.bottom - wrapped.name.top + 1
    )
    assert (restored.row, restored.name, restored.value) == (short.row, short.name, short.value)

    first = form_property_observation(output, "values-long-action")
    step = form_property_observation(output, "values-long-step")
    page = form_property_observation(output, "values-long-page")
    next_item = form_property_observation(output, "values-long-next")
    returned = form_property_observation(output, "values-long-return")
    top = form_property_observation(output, "values-long-top")
    assert step.focus == 0
    assert step.value.bottom < first.value.bottom
    assert page.focus == 0
    assert page.value.bottom < step.value.bottom
    assert next_item.focus == 1
    assert returned.focus == 0
    assert returned.name.top < returned.viewport.top
    assert returned.value.bottom <= returned.viewport.bottom
    assert top.focus == 0
    assert top.name.top == first.name.top

    hidden = form_property_observation(output, "values-action-offscreen")
    assert hidden.row.bottom < hidden.viewport.top
    assert hidden.focus > 1
    assert hidden.calls == 0
    assert form_property_observation(output, "values-offscreen-enter").calls == 0


def test_form_line_wider_than_the_viewport_draws_text_on_a_second_line(
    form_boundary_frames: tuple[FormGeometry, Path],
) -> None:
    geometry, output = form_boundary_frames
    observation = form_property_observation(output, "values-width-wrap")
    caption, value = observation.name, observation.value
    line_height = caption.bottom - caption.top + 1
    second_line = value.top + line_height
    assert second_line + line_height - 1 <= min(value.bottom, observation.viewport.bottom)

    pixels = (output / "values-width-wrap.rgb565").read_bytes()
    assert len(pixels) == geometry.width * geometry.height * 2
    assert any(
        struct.unpack_from("<H", pixels, 2 * (y * geometry.width + x))[0] != FORM_BACKGROUND
        for y in range(second_line, second_line + line_height)
        for x in range(value.left, value.right + 1)
    )


def test_form_value_omits_empty_caption_or_value_without_blank_lines(
    form_boundary_frames: tuple[FormGeometry, Path],
) -> None:
    """NULL and empty strings omit the same half of a wrapped pair."""
    _, output = form_boundary_frames
    caption = form_property_observation(output, "value-empty-null")
    text = form_property_observation(output, "caption-empty-settled")
    short = form_property_observation(output, "values")
    empty_area = FormArea(-1, -1, -1, -1)
    assert caption.value == empty_area
    assert text.name == empty_area
    assert caption.name.top - caption.row.top == caption.row.bottom - caption.name.bottom - 1
    assert text.value.top - text.row.top == text.row.bottom - text.value.bottom - 1
    assert caption.name.bottom - caption.name.top + 1 == 3 * (
        short.name.bottom - short.name.top + 1
    )
    for empty, null in (
        ("value-empty-string", "value-empty-null"),
        ("caption-empty-string", "caption-empty-null"),
    ):
        assert (output / f"{empty}.rgb565").read_bytes() == (
            output / f"{null}.rgb565"
        ).read_bytes()


@pytest.mark.parametrize(
    "scenario",
    [
        "provider",
        "cancel",
        "replace",
        "delete",
        "resume",
        "open",
        "openwith",
        "single-option",
        "canvas",
    ],
)
def test_runtime_navigation_preserves_application_ownership_and_runtime_choices(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Real runtime/LVGL and Wayland input preserve stack, choice and callback contracts."""
    result = run_process(
        [
            str(client_frames),
            f"stack-{scenario}",
            str(tmp_path / "session.sock"),
            str(ROOT / "tests/host_tool/gui/screens/keypad.xkb"),
        ],
        name=f"exercise actual UI screen ownership and navigation: {scenario}",
        timeout=15,
        check=True,
    )
    assert result.stdout.endswith(f"stack-{scenario}: ok\n")


def test_view_settings_lists_reopen_current_choices_and_preserve_parent_focus(
    client_frames: Path, tmp_path: Path
) -> None:
    result = run_process(
        [
            str(client_frames),
            "view-settings",
            str(tmp_path / "session.sock"),
            str(ROOT / "tests/host_tool/gui/screens/keypad.xkb"),
        ],
        name="exercise runtime view settings lists and confirmed choices",
        timeout=15,
        check=True,
    )
    assert result.stdout.endswith("view-settings: ok\n")


@pytest.mark.parametrize("scenario", ["fast", "slow", "cancel", "question", "legends"])
def test_wait_keeps_origin_and_shows_busy_alert_only_for_long_work(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Real runtime/LVGL frames: delayed alert; Back cancels; questions and origin legends stay."""
    result = run_process(
        [
            str(client_frames),
            f"wait-{scenario}",
            str(tmp_path / "session.sock"),
            str(ROOT / "tests/host_tool/gui/screens/keypad.xkb"),
        ],
        name=f"exercise actual UI wait for work: {scenario}",
        timeout=15,
        check=True,
    )
    assert result.stdout.endswith(f"wait-{scenario}: ok\n")


@pytest.mark.parametrize(
    "scenario",
    [
        "early-close",
        "final-close",
        "signals",
        "failed-open",
        "close-quit",
        "close-invalid",
        "close-self-reply",
        "document-quit",
        "document-invalid",
        "document-self-reply",
        "watch-replace",
        "watch-reuse",
        "multi-both",
        "multi-remove",
        "multi-update",
        "multi-reuse",
    ],
)
def test_runtime_lifecycle_delivers_only_constructed_active_callbacks(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Real UI closing, signal ownership and watch replacement keep their contracts."""
    result = run_process(
        [str(client_frames), f"runtime-{scenario}", str(tmp_path / "session.sock")],
        name=f"exercise actual UI runtime lifecycle: {scenario}",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"runtime-{scenario}: ok\n")
    if scenario == "close-invalid":
        assert "close handler returned an invalid response" in result.stderr
    elif scenario == "document-invalid":
        assert "document handler returned an invalid result" in result.stderr
    elif scenario == "close-self-reply":
        assert "close reply requires a pending decision outside its handler" in result.stderr
    elif scenario == "document-self-reply":
        assert "document reply requires a pending request and a valid result" in result.stderr


@pytest.mark.parametrize(
    "scenario",
    [
        "list-plain",
        "list-scrolled",
        "menu-reclaim",
        "menu-reentrant",
        "menu-final-close",
    ],
)
def test_lists_and_editor_menus_release_resources_and_preserve_editing(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Real LVGL objects delete normally, and final cleanup never calls the editor."""
    result = run_process(
        [str(client_frames), f"lifetime-{scenario}", str(tmp_path / "session.sock")],
        name=f"exercise actual UI list and editor lifetime: {scenario}",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"lifetime-{scenario}: ok\n")


@pytest.mark.parametrize("scenario", ["list", "read-only"])
def test_focused_marquee_finishes_once_restarts_on_action_and_stops_while_hidden(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Real LVGL labels finish in order and leave the renderer idle until an action."""
    result = run_process(
        [str(client_frames), f"marquee-{scenario}", str(tmp_path / "session.sock")],
        name=f"exercise actual UI single-pass marquee: {scenario}",
        timeout=20,
        check=True,
    )
    assert result.stdout.endswith(f"marquee-{scenario}: ok\n")


def test_raw_text_callback_normalizes_once_and_keeps_independent_changes(
    client_frames: Path, tmp_path: Path
) -> None:
    """A nested setter applies without recursion or a deferred duplicate notification."""
    result = run_process(
        [str(client_frames), "text-normalize", str(tmp_path / "session.sock")],
        name="normalize a real text field from its own callback",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("text-normalize: ok\n")


@pytest.mark.parametrize("scenario", ["dot", "comma", "password", "uneditable", "any"])
def test_form_decimal_getter_keeps_borrowed_text_valid_between_reads(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Decimal reads normalize '.', preserve modifiers, and refresh after an edit."""
    result = run_process(
        [str(client_frames), f"text-decimal-{scenario}", str(tmp_path / "session.sock")],
        env={"FPLINUX_TEST_LANGUAGE_DIRECTORY": str(client_frames.parent / "languages")},
        name=f"read stable real form text through repeated getters: {scenario}",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"text-decimal-{scenario}: ok\n")


def test_form_decimal_getter_reports_allocation_failure_and_retries(
    client_frames: Path, tmp_path: Path
) -> None:
    """Failed normalization returns NULL/ENOMEM, and a retry returns canonical text."""
    result = run_process(
        [str(client_frames), "text-decimal-allocation", str(tmp_path / "session.sock")],
        env={"FPLINUX_TEST_LANGUAGE_DIRECTORY": str(client_frames.parent / "languages")},
        name="fail and retry allocation of the real normalized decimal result",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("text-decimal-allocation: ok\n")


def test_successful_exit_retains_frame_until_manager_close(
    client_frames: Path, tmp_path: Path
) -> None:
    """A successful Back retains visible pixels and waits for manager CLOSE."""
    result = run_process(
        [str(client_frames), "exit", str(tmp_path / "session.sock")],
        name="retain the last client SHM frame while exiting",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("exit: ok\n")


def test_runtime_metrics_expose_the_profile_content_insets(
    client_frames: Path, tmp_path: Path
) -> None:
    """Real manager CONFIG selects the derived content insets exposed by the UI runtime."""
    result = run_process(
        [str(client_frames), "metrics", str(tmp_path / "session.sock")],
        name="expose scrolling content metrics through the actual UI runtime",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("metrics: ok\n")


def test_failed_exit_send_closes_client_without_waiting_for_manager(
    client_frames: Path, tmp_path: Path
) -> None:
    """A lost manager connection makes Back fail and closes the client promptly."""
    result = run_process(
        [str(client_frames), "disconnect", str(tmp_path / "session.sock")],
        name="close the client when the manager disappears during Back",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("disconnect: ok\n")


@pytest.mark.parametrize("scenario", ["softkeys", "softkeys-fullscreen"])
def test_canvas_softkeys_report_actual_visibility_without_redundant_frame(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Committed Canvas, Form and Alert bars report visibility and keep equal updates quiet."""
    result = run_process(
        [str(client_frames), scenario, str(tmp_path / "session.sock")],
        name="publish actual local bar visibility after the client SHM frame",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"{scenario}: ok\n")


def test_session_receives_only_changed_final_legends_after_the_pass_frame(
    client_frames: Path, tmp_path: Path
) -> None:
    """Real handlers' final legends follow the commit showing them, also behind busy buffers."""
    result = run_process(
        [str(client_frames), "legends", str(tmp_path / "session.sock")],
        name="report actual UI legends once after the committed client frame",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("legends: ok\n")


@pytest.mark.parametrize("scenario", ["staged", "direct", "xrgb8888"])
def test_partial_frames_damage_only_their_change_and_both_buffers_catch_up(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Real software-frame changes commit their rectangle through alternating SHM buffers."""
    result = run_process(
        [str(client_frames), f"damage-{scenario}", str(tmp_path / "session.sock")],
        name=f"commit partial client frames through alternating SHM buffers: {scenario}",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"damage-{scenario}: ok\n")


@pytest.mark.parametrize("scenario", ["damage-resize", "damage-resize-direct"])
def test_first_frame_and_new_size_damage_the_whole_surface(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """A configured size replaces the surface before partial damage resumes in new buffers."""
    result = run_process(
        [str(client_frames), scenario, str(tmp_path / "session.sock")],
        name="damage the whole surface on the first frame and on a new size",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"{scenario}: ok\n")


@pytest.mark.parametrize("scenario", ["damage-mode-hold", "damage-mode-hold-direct"])
def test_frame_after_mode_request_waits_for_its_configure_at_most_one_second(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Without the requested configure, the held frame commits after about 1 s at the old size."""
    result = run_process(
        [str(client_frames), scenario, str(tmp_path / "session.sock")],
        name="hold a frame drawn after MODE until the 1 s hold expires",
        timeout=15,
        check=True,
    )
    assert result.stdout.endswith(f"{scenario}: ok\n")


def test_launcher_screens_keep_system_status_bar_visible(
    client_frames: Path, tmp_path: Path
) -> None:
    """Tasks and alerts retain the launcher bars while using the intervening content area."""
    result = run_process(
        [str(client_frames), "launcher-screens", str(tmp_path / "session.sock")],
        name="retain launcher status pixels through stacked native screens",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("launcher-screens: ok\n")


def test_media_capabilities_reject_requests_before_visibility_guards(
    client_frames: Path, tmp_path: Path
) -> None:
    """Real CONFIG without media keeps EINVAL and ENOTSUP while visible or hidden."""
    result = run_process(
        [str(client_frames), "media-unsupported", str(tmp_path / "session.sock")],
        name="honour configured media capabilities in the actual UI runtime",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("media-unsupported: ok\n")


def test_media_lifecycle_updates_frame_timers_before_callbacks_and_sends_vibration(
    client_frames: Path, tmp_path: Path
) -> None:
    """The actual runtime owns hide/show, leaving, frame cleanup and SESSION delivery."""
    result = run_process(
        [str(client_frames), "media-lifecycle", str(tmp_path / "session.sock")],
        name="apply media and SoftwareFrame lifecycle through real UI session packets",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("media-lifecycle: ok\n")


def test_storage_request_callback_ignores_stale_results(
    client_frames: Path, tmp_path: Path
) -> None:
    result = run_process(
        [str(client_frames), "storage-api", str(tmp_path / "session.sock")],
        name="deliver a storage snapshot through the actual UI request callback",
        timeout=15,
        check=True,
    )
    assert result.stdout.endswith("storage-api: ok\n")


def assert_media_audio_scenario(client_frames: Path, tmp_path: Path, scenario: str) -> None:
    result = run_process(
        [
            str(client_frames),
            f"media-audio-{scenario}",
            str(tmp_path / "session.sock"),
            str(tmp_path / "audio.sock"),
        ],
        name=f"observe UI audio stream {scenario} through real transport and shared memory",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"media-audio-{scenario}: ok\n")


def test_ui_close_releases_every_audio_stream_left_open_by_the_application(
    client_frames: Path, tmp_path: Path
) -> None:
    """The actual UI closes two real mapped streams and disconnects from the audio peer."""
    assert_media_audio_scenario(client_frames, tmp_path, "close")


def test_granted_background_audio_keeps_io_without_vibration_or_frames(
    client_frames: Path, tmp_path: Path
) -> None:
    """The real hidden UI can produce PCM without gaining hidden vibration permission."""
    assert_media_audio_scenario(client_frames, tmp_path, "background")


def test_ui_runtime_dispatches_audio_service_hup_before_the_next_application_write(
    client_frames: Path, tmp_path: Path
) -> None:
    """A real socket HUP ends a mapped stream whose shared state still says PLAYING."""
    assert_media_audio_scenario(client_frames, tmp_path, "hup")


@pytest.mark.parametrize(
    "scenario",
    [
        "active",
        "activation-open",
        "activation-resume",
        "setting",
        "locale",
        "error",
        "applied-theme",
        "applied-locale",
        "unapplied-theme",
    ],
)
def test_acknowledgement_waits_for_complete_new_frame(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Busy SHM buffers defer ACK until a complete callback redraw is committed."""
    result = run_process(
        [str(client_frames), scenario, str(tmp_path / "session.sock")],
        name=f"acknowledge the fully committed client {scenario} frame",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"{scenario}: ok\n")


def test_ordinary_close_preparation_waits_for_final_manager_close(
    client_frames: Path, tmp_path: Path
) -> None:
    """A ready client answers the attempt and keeps running until final CLOSE."""
    result = run_process(
        [str(client_frames), "prepare-close", str(tmp_path / "session.sock")],
        name="answer ordinary close preparation without leaving early",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("prepare-close: ok\n")


def test_opening_preferences_does_not_create_the_application_state_directory(
    client_frames: Path, tmp_path: Path
) -> None:
    """Opening missing preferences is read-only until a real save is requested."""
    result = run_process(
        [str(client_frames), "prefs-lazy", str(tmp_path / "absent-state")],
        name="open missing UI preferences without filesystem mutations",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("prefs-lazy: ok\n")


@pytest.mark.parametrize("scenario", ["close-decisions", "close-forced"])
def test_close_handler_keeps_wait_interactive_and_final_close_bounded(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Back can be cancelled/retried; forced CLOSE also ends a waiting decision."""
    result = run_process(
        [str(client_frames), scenario, str(tmp_path / "session.sock")],
        name=f"exercise the actual UI close handler: {scenario}",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"{scenario}: ok\n")


@pytest.mark.parametrize(
    "scenario",
    ["close-ack-first", "close-appearance-first", "close-hidden", "close-activation-independent"],
)
def test_close_decision_ack_requires_its_frame_and_preserves_appearance_ack(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Hidden and busy clients confirm a new decision only after a complete commit."""
    result = run_process(
        [str(client_frames), scenario, str(tmp_path / "session.sock")],
        name=f"confirm close decision and appearance independently: {scenario}",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"{scenario}: ok\n")


def test_cold_activation_runs_after_application_init_before_first_commit(
    client_frames: Path, tmp_path: Path
) -> None:
    """CONFIG followed by OPEN presents the callback's view in the first real frame."""
    result = run_process(
        [str(client_frames), "activation-cold", str(tmp_path / "session.sock")],
        name="dispatch cold activation after the application builds its screen",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("activation-cold: ok\n")


def test_system_levels_cache_applied_snapshot_before_callback_and_first_frame(
    client_frames: Path, tmp_path: Path
) -> None:
    """Ready zero, pending applied, unavailable and unknown remain distinct through the real UI."""
    result = run_process(
        [str(client_frames), "system-levels", str(tmp_path / "session.sock")],
        name="observe applied system levels and correlated Media intents through the UI transport",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("system-levels: ok\n")


@pytest.mark.parametrize("scenario", ["document-accepted", "document-wait"])
def test_document_result_waits_for_new_document_frame_and_server_sync(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Busy buffers retain the previous canvas until the accepted document is committed."""
    result = run_process(
        [str(client_frames), scenario, str(tmp_path / "session.sock")],
        name=f"confirm actual runtime document frame barrier: {scenario}",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"{scenario}: ok\n")


def test_successful_document_can_exit_before_the_document_frame(
    client_frames: Path, tmp_path: Path
) -> None:
    result = run_process(
        [str(client_frames), "document-exit", str(tmp_path / "session.sock")],
        name="complete document through ordinary close while both frame buffers are busy",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("document-exit: ok\n")


def test_storage_errors_distinguish_capacity_access_and_io_failures(
    client_frames: Path, tmp_path: Path
) -> None:
    """Shared presentation preserves errno causes before and after publication."""
    result = run_process(
        [str(client_frames), "storage-errors", str(tmp_path / "unused")],
        name="present shared UI storage failures by their actual result",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith("storage-errors: ok\n")


def assert_repeat_scenario(client_frames: Path, tmp_path: Path, scenario: str) -> None:
    result = run_process(
        [
            str(client_frames),
            f"repeat-{scenario}",
            str(tmp_path / "session.sock"),
            str(ROOT / "tests/host_tool/gui/screens/keypad.xkb"),
        ],
        name=f"exercise real Wayland UI repeat: {scenario}",
        env=os.environ
        | {"FPLINUX_TEST_LANGUAGE_DIRECTORY": str(client_frames.parent / "languages")}
        if scenario == "keypad-text"
        else None,
        timeout=20 if scenario == "phone" else 10,
        check=True,
    )
    assert result.stdout.endswith(f"repeat-{scenario}: ok\n")


@pytest.mark.parametrize("scenario", ["list", "form", "textbox", "alert", "menu"])
def test_standard_navigation_repeats_one_wayland_hold_and_stops_on_release(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Real controls keep moving after one arrow press and stop after its release."""
    assert_repeat_scenario(client_frames, tmp_path, scenario)


def test_opted_in_canvas_moves_a_real_lvgl_textarea_during_one_wayland_hold(
    client_frames: Path, tmp_path: Path
) -> None:
    """A Canvas callback retains its explicit repeat policy for a native textarea."""
    assert_repeat_scenario(client_frames, tmp_path, "lvgl-textarea")


def test_canvas_navigation_policy_repeats_arrows_and_keeps_ok_and_call_single(
    client_frames: Path, tmp_path: Path
) -> None:
    """A held arrow keeps moving, while OK and the call key invoke one action."""
    assert_repeat_scenario(client_frames, tmp_path, "navigation-policy")


@pytest.mark.parametrize("scenario", ["release", "blur", "delete", "menu"])
def test_raw_field_without_canvas_repeats_through_application_and_cancels_hold(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """The void application callback moves a real field and ends its captured hold."""
    assert_repeat_scenario(client_frames, tmp_path, f"raw-{scenario}")


def test_raw_field_rejects_repeat_claims_for_application_created_keys(
    client_frames: Path, tmp_path: Path
) -> None:
    """Calling text_key outside a Wayland dispatch moves once without arming a hold."""
    assert_repeat_scenario(client_frames, tmp_path, "raw-synthetic")


def test_raw_field_rejects_a_copy_of_the_current_wayland_key(
    client_frames: Path, tmp_path: Path
) -> None:
    """Equal key values cannot claim a hold without the actual dispatch key object."""
    assert_repeat_scenario(client_frames, tmp_path, "raw-copy")


def test_raw_field_blur_during_the_initial_change_callback_revokes_pending_hold(
    client_frames: Path, tmp_path: Path
) -> None:
    """Returning focus before text_key returns cannot revive its cancelled claim."""
    assert_repeat_scenario(client_frames, tmp_path, "raw-pending-blur")


def test_runtime_ignores_other_seat_and_routes_the_same_key_from_the_keypad(
    client_frames: Path, tmp_path: Path
) -> None:
    """An unrelated keyboard cannot invoke commands through the client."""
    assert_repeat_scenario(client_frames, tmp_path, "seat-filter")


def test_phone_canvas_repeat_accepts_only_direction_keys(
    client_frames: Path, tmp_path: Path
) -> None:
    """Arrows repeat while digits, star, pound, OK and both softkeys stay single presses."""
    assert_repeat_scenario(client_frames, tmp_path, "phone")


def test_keypad_multitap_types_english_russian_and_numeric_text(
    client_frames: Path, tmp_path: Path
) -> None:
    assert_repeat_scenario(client_frames, tmp_path, "keypad-text")


def test_canvas_repeat_does_not_catch_up_after_a_blocked_application_callback(
    client_frames: Path, tmp_path: Path
) -> None:
    """A controlled pause leaves no burst of overdue key callbacks."""
    assert_repeat_scenario(client_frames, tmp_path, "phone-pause")


def test_keymap_delivery_does_not_interrupt_a_keypad_hold(
    client_frames: Path, tmp_path: Path
) -> None:
    assert_repeat_scenario(client_frames, tmp_path, "keymap")


def test_raw_text_input_cancels_overdue_phone_gestures_before_synthetic_release(
    client_frames: Path, tmp_path: Path
) -> None:
    """Wayland leave keeps the letter/phone zero and preserves field-anchored Symbols."""
    assert_repeat_scenario(client_frames, tmp_path, "text-cancel")


@pytest.mark.parametrize(
    "scenario",
    [
        "leave",
        "visibility",
        "options",
        "stack",
        "bounce",
        "replace",
        "disable",
        "seat",
        "rate-zero",
        "home",
        "close",
    ],
)
def test_canvas_repeat_cancellation_never_revives_the_old_wayland_hold(
    client_frames: Path, tmp_path: Path, scenario: str
) -> None:
    """Focus, modal, lifetime and compositor changes stop the actual held key."""
    assert_repeat_scenario(client_frames, tmp_path, scenario)


def test_midp_form_flow_joins_text_and_keeps_custom_pixels(
    client_frames: Path, tmp_path: Path
) -> None:
    """Adjacent messages share a row; custom pixels, sizing and hide repaint."""
    output = tmp_path / "form-flow"
    output.mkdir()
    result = run_process(
        [
            str(client_frames),
            "form-flow",
            str(output / "session.sock"),
            str(output),
        ],
        name="lay out MIDP form flow and custom rows",
        timeout=15,
        check=True,
    )
    assert result.stdout.endswith("form-flow: ok\n")
