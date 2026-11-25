# SPDX-License-Identifier: GPL-2.0-only
"""Native LVGL caret pixels and text-field lifecycle with a controlled clock."""

from __future__ import annotations

import hashlib
import json
from dataclasses import dataclass
from typing import TYPE_CHECKING

import fplinux_ui_fonts
import pytest

from tests import ROOT
from tests.c_harness import compile_c
from tests.gettext_support import gettext_link_flags
from tests.host_tool.gui.ui.font_support import synthetic_face
from tests.process import run_process

if TYPE_CHECKING:
    from pathlib import Path


@pytest.fixture(scope="module")
def caret_consumer(
    tmp_path_factory: pytest.TempPathFactory,
    lvgl_library: tuple[Path, Path],
    ui_activity_masks: Path,
) -> Path:
    """Link the production widgets and editing model with the real renderer."""
    directory = tmp_path_factory.mktemp("ui-caret")
    face = directory / "caret.ttf"
    latin = (
        " /0123456789AHVxFirstSecondThirdFourthFifthSixthLast"
        "Read onlyWSpacerAbcToijBackHelpClearCancelOpen"
    )
    codes = tuple(sorted({*map(ord, latin), 0x0410, 0x0422, 0x0430, 0x0440, 0x044F}))
    face.write_bytes(synthetic_face(codes))
    specs = [
        fplinux_ui_fonts.FontSpec(
            name,
            face.name,
            size,
            digits=False,
            ranges=((face.name, codes),),
        )
        for name, size in (("caret-14", 14), ("menu-10", 10), ("menu-title-20", 20))
    ]
    (directory / "fplinux-font-sources.json").write_text(
        json.dumps(
            {
                "converter_version": "1.5.3",
                "sources": {
                    face.name: {
                        "url": "https://example.invalid/caret.ttf",
                        "algorithm": "sha256",
                        "checksum": hashlib.sha256(face.read_bytes()).hexdigest(),
                    }
                },
            }
        )
    )
    fplinux_ui_fonts.build(
        specs, directory, directory, "/opt/quality/node-tools/node_modules/.bin/lv_font_conv"
    )
    headers, archive = lvgl_library
    executable = directory / "caret-consumer"
    compile_c(
        executable,
        [
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-ffunction-sections",
            "-fdata-sections",
            "-Wl,--gc-sections",
            "-Wl,--wrap=fplinux_multitap_load_languages",
            "-isystem",
            str(headers),
            "-DLV_KCONFIG_IGNORE",
            "-DLV_LVGL_H_INCLUDE_SYSTEM",
            f'-DLV_CONF_PATH="{ROOT / "alpine/aports/fplinux-lvgl/lv_conf.h"}"',
            f"-I{ROOT / 'include/fplinux'}",
            f"-I{ui_activity_masks}",
            str(ROOT / "tests/host_tool/gui/ui/fplinux-ui-caret.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-text.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-style.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-text-model.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-symbol-picker.c"),
            str(ROOT / "lib/fplinux/fplinux-text-input.c"),
            str(ROOT / "lib/fplinux/screen/fplinux-ui-screen.c"),
            str(ROOT / "lib/fplinux/screen/fplinux-ui-form.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-image.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-screen-model.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-listview.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-menu.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-locale.c"),
            str(ROOT / "lib/fplinux/fplinux-ui-profile.c"),
            str(ROOT / "lib/fplinux/fplinux-multitap.c"),
            str(ROOT / "lib/fplinux/fplinux-language.c"),
            str(ROOT / "lib/fplinux/fplinux-utf8.c"),
            *(str(directory / spec.c_name) for spec in specs),
            str(directory / "fplinux-ui-fonts.c"),
            str(archive),
            *gettext_link_flags(),
            "-lm",
        ],
        name="link production text and screen widgets with LVGL",
    )
    return executable


@pytest.mark.parametrize(
    "scenario",
    [
        "blink",
        "idle-caret",
        "transitions",
        "scroll",
        "vertical-scroll",
        "screen",
        "deadlines",
        "column",
        "spacing",
    ],
)
def test_native_caret_pixels_and_lifecycle(caret_consumer: Path, scenario: str) -> None:
    """Host-rendered caret phases preserve editing, scrolling and screen focus."""
    result = run_process(
        [
            str(caret_consumer),
            scenario,
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name=f"render native caret: {scenario}",
        timeout=10,
        check=True,
    )
    assert result.stdout.endswith(f"{scenario}: ok\n")


@pytest.mark.parametrize(
    "screen",
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
    ids=["128x128", "128x160", "176x220", "240x320", "320x240"],
)
@pytest.mark.parametrize("theme", ["light", "dark"])
@pytest.mark.parametrize("kind", ["alert", "choice"])
def test_modal_header_and_scrollbar_meet_frame_at_both_ends(
    caret_consumer: Path, screen: tuple[int, int], theme: str, kind: str
) -> None:
    """The divider and frame meet the channel and thumb in both scroll positions."""
    run_process(
        [
            str(caret_consumer),
            f"modal-edges-{kind}-{theme}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            *map(str, screen),
        ],
        name=f"native {theme} {kind} edges at {screen[0]}x{screen[1]}",
        timeout=10,
        check=True,
    )


def test_alert_title_is_single_line_and_tracks_visibility_changes(caret_consumer: Path) -> None:
    """An overflowing title uses the title runtime at show, resize and deletion."""
    run_process(
        [
            str(caret_consumer),
            "alert-title-lifecycle",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            "128",
            "160",
        ],
        name="native alert title geometry and lifecycle",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    "screen",
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
    ids=["128x128", "128x160", "176x220", "240x320", "320x240"],
)
def test_alert_activity_pixels_and_timer_follow_visibility_and_progress(
    caret_consumer: Path, screen: tuple[int, int]
) -> None:
    """The busy frame advances, survives progress, and sleeps while hidden or closed."""
    run_process(
        [
            str(caret_consumer),
            "alert-activity-pixels",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            *map(str, screen),
        ],
        name=f"native activity lifecycle at {screen[0]}x{screen[1]}",
        timeout=10,
        check=True,
    )


def test_stacked_titles_keep_the_active_screen_as_marquee_owner(caret_consumer: Path) -> None:
    """Hidden updates and nested screens cannot give the title to the backdrop."""
    run_process(
        [
            str(caret_consumer),
            "stacked-title-ownership",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            "128",
            "160",
        ],
        name="native title ownership through modal stacking and resize",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    "screen",
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
    ids=["128x128", "128x160", "176x220", "240x320", "320x240"],
)
@pytest.mark.parametrize("kind", ["fit", "overflow"])
def test_popup_choice_pixels_meet_the_frame_at_both_scroll_ends(
    caret_consumer: Path, screen: tuple[int, int], kind: str
) -> None:
    """The last cell touches its frame; an overflow has no duplicate bottom line."""
    run_process(
        [
            str(caret_consumer),
            f"choice-edge-{kind}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            *map(str, screen),
        ],
        name=f"native popup choice {kind} edges at {screen[0]}x{screen[1]}",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    "screen",
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
    ids=["128x128", "128x160", "176x220", "240x320", "320x240"],
)
@pytest.mark.parametrize("kind", ["alert", "read-only", "form", "list", "menu"])
def test_native_scrolling_never_stops_or_steps_a_sliver_from_either_end(
    caret_consumer: Path, kind: str, screen: tuple[int, int]
) -> None:
    """Line and page walks stop at an edge or a quarter step from it; text stays on lines."""
    run_process(
        [
            str(caret_consumer),
            f"scroll-edges-{kind}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            *map(str, screen),
        ],
        name=f"walk a native {kind} at {screen[0]}x{screen[1]} end to end",
        timeout=10,
        check=True,
    )


def test_native_form_pages_keep_focus_in_visible_content(caret_consumer: Path) -> None:
    """Read-only forms page with line overlap; a choice scrolled away loses focus."""
    run_process(
        [
            str(caret_consumer),
            "form-pages",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="page the native form and blur a hidden choice",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    "screen",
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
    ids=["128x128", "128x160", "176x220", "240x320", "320x240"],
)
@pytest.mark.parametrize("theme", ["light", "dark"])
def test_native_form_controls_show_focus_and_follow_navigation(
    caret_consumer: Path, screen: tuple[int, int], theme: str
) -> None:
    """Real controls change pixels as Down and Up transfer focus between items."""
    run_process(
        [
            str(caret_consumer),
            f"form-focus-{theme}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            *map(str, screen),
        ],
        name=f"render {theme} Form control focus at {screen[0]}x{screen[1]}",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    "screen",
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
    ids=["128x128", "128x160", "176x220", "240x320", "320x240"],
)
def test_native_form_reading_keeps_end_lines_whole_and_pages_cover_content(
    caret_consumer: Path, screen: tuple[int, int]
) -> None:
    """Both ends settle on a whole line; pages keep adjacent content in view."""
    run_process(
        [
            str(caret_consumer),
            "form-reading-edges",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            *map(str, screen),
        ],
        name=f"walk Form reading edges at {screen[0]}x{screen[1]}",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    "screen",
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
    ids=["128x128", "128x160", "176x220", "240x320", "320x240"],
)
def test_native_form_reading_covers_images_at_both_edges(
    caret_consumer: Path, screen: tuple[int, int]
) -> None:
    """Both directions expose every image row and the image at the final edge."""
    run_process(
        [
            str(caret_consumer),
            "form-image-reading-edges",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            *map(str, screen),
        ],
        name=f"walk Form image edges at {screen[0]}x{screen[1]}",
        timeout=10,
        check=True,
    )


def test_native_viewport_releases_scrollbar_space_when_text_fits(
    caret_consumer: Path,
) -> None:
    """Wrapped text returns to full width after overflow; OFF reserves no lane."""
    run_process(
        [
            str(caret_consumer),
            "conditional-scrollbar",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="resize real wrapped text through fit, overflow and fit again",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    ("width", "height"),
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
)
def test_native_menu_rows_end_on_single_dividers_and_focus_wraps_through_actions(
    caret_consumer: Path, width: int, height: int
) -> None:
    """Real menu pixels show one line under each row but the last; focus wraps."""
    run_process(
        [
            str(caret_consumer),
            "menu-dividers",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            str(width),
            str(height),
        ],
        name=f"native menu dividers and navigation at {width}x{height}",
        timeout=10,
        check=True,
    )


def test_native_menu_restore_reveals_command_after_reordering(caret_consumer: Path) -> None:
    """An unchanged menu retains scroll; a moved chosen command remains fully visible."""
    run_process(
        [
            str(caret_consumer),
            "menu-position",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="restore native menu focus after command reordering",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    ("width", "height"),
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
)
def test_native_list_form_menu_text_and_alert_share_scrollbar_channel_and_thumb(
    caret_consumer: Path, width: int, height: int
) -> None:
    """Overflowing widgets fill a border-coloured channel around a two-pixel thumb.

    The list, form, menu, read-only text and alert message show the thumb
    one pixel from the right of a four-pixel channel over the viewport
    height. At the ends of the scroll the screen's list and form and the
    menu, whose ends meet lines, take it to the channel's top and bottom;
    the framed text and the alert message stop it a pixel short. Neither
    shows once the content fits.
    """
    run_process(
        [
            str(caret_consumer),
            "scrollbars",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            str(width),
            str(height),
        ],
        name=f"native list, form, menu, text and alert scrollbars at {width}x{height}",
        timeout=10,
        check=True,
    )


@dataclass(frozen=True)
class ContentGeometry:
    """Screen dimensions and independent expected outer and inner insets."""

    width: int
    height: int
    margin: int
    field_padding: int
    alert_margin: int
    alert_padding: int


@pytest.mark.parametrize(
    "geometry",
    [
        pytest.param(ContentGeometry(128, 128, 4, 2, 2, 3), id="128x128"),
        pytest.param(ContentGeometry(128, 160, 4, 2, 2, 3), id="128x160"),
        pytest.param(ContentGeometry(176, 220, 6, 3, 6, 6), id="176x220"),
        pytest.param(ContentGeometry(240, 320, 8, 4, 8, 8), id="240x320"),
        pytest.param(ContentGeometry(320, 240, 6, 3, 6, 6), id="320x240"),
    ],
)
def test_native_scrolling_content_keeps_margins_and_space_for_its_thumb(
    caret_consumer: Path, geometry: ContentGeometry
) -> None:
    """Form text and images, read-only fields and bordered alerts keep clear insets."""
    run_process(
        [
            str(caret_consumer),
            "content-insets",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            str(geometry.width),
            str(geometry.height),
            str(geometry.margin),
            str(geometry.field_padding),
            str(geometry.alert_margin),
            str(geometry.alert_padding),
        ],
        name=f"native scrolling content insets at {geometry.width}x{geometry.height}",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("widget", ["choice", "passive-gauge"])
@pytest.mark.parametrize(
    ("width", "height"),
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
)
def test_native_form_widget_reflows_without_losing_its_geometry_or_pixels(
    caret_consumer: Path, widget: str, width: int, height: int
) -> None:
    """Popup pairs resize both ways; passive bars keep wrapped captions and flat geometry."""
    run_process(
        [
            str(caret_consumer),
            f"{widget}-reflow",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            str(width),
            str(height),
        ],
        name=f"native {widget} reflow at {width}x{height}",
        timeout=10,
        check=True,
    )


def test_alert_delivers_all_application_command_ids(caret_consumer: Path) -> None:
    """An alert leaves the stack, reports its command, then releases its widgets."""
    run_process(
        [
            str(caret_consumer),
            "alert-command-ids",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="deliver alert application command IDs through native widgets",
        timeout=10,
        check=True,
    )


def test_native_alert_style_matches_custom_alert_semantics(caret_consumer: Path) -> None:
    """Native frames and titles distinguish ordinary, warning and error messages."""
    run_process(
        [
            str(caret_consumer),
            "alert-style",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="render native alert kinds with independent theme colours",
        timeout=10,
        check=True,
    )


def test_hiding_edited_date_restores_saved_native_label(caret_consumer: Path) -> None:
    """Hiding cancels an unfinished date edit without reporting a value change."""
    run_process(
        [
            str(caret_consumer),
            "hidden-date",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="hide and restore the native edited date item",
        timeout=10,
        check=True,
    )


def test_alert_message_updates_native_label_box_and_scroll(caret_consumer: Path) -> None:
    """Message changes resize the busy box and preserve scroll only for equal text."""
    run_process(
        [
            str(caret_consumer),
            "alert-text",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="update the native busy alert message and box",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("operation", ["append", "insert"])
def test_exclusive_first_row_and_refill_keep_one_mark(
    caret_consumer: Path, operation: str
) -> None:
    """Stored exclusive lists acquire one mark without synthetic change events."""
    run_process(
        [
            str(caret_consumer),
            f"exclusive-{operation}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name=f"fill a native exclusive list by {operation}",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("kind", ["exclusive", "multiple", "popup"])
def test_form_choices_own_input_text_and_preserve_selection(
    caret_consumer: Path, kind: str
) -> None:
    """Native choices retain mutable input text through selection and deletion."""
    run_process(
        [
            str(caret_consumer),
            f"choice-{kind}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name=f"retain text and selection in a native {kind} form choice",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("editing", ["pending", "clear"])
def test_options_keeps_text_box_suspended_across_visibility(
    caret_consumer: Path, editing: str
) -> None:
    """Real menu suspension stops held editing and the caret until dismissal."""
    run_process(
        [
            str(caret_consumer),
            f"menu-{editing}-visibility",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name=f"restore a native text box under Options after held {editing}",
        timeout=10,
        check=True,
    )


def test_options_releases_the_previous_form_field_on_focus_change(
    caret_consumer: Path,
) -> None:
    """Only the new form field resumes editing when its predecessor loses focus."""
    run_process(
        [
            str(caret_consumer),
            "form-menu-focus",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="close native form Options after its field loses focus",
        timeout=10,
        check=True,
    )


def test_menu_restores_only_focused_canvas_field_after_visibility(
    caret_consumer: Path,
) -> None:
    """Canvas fields keep their own focus choices when a real menu dismisses."""
    run_process(
        [
            str(caret_consumer),
            "canvas-menu-visibility",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="restore native Canvas text-field focus after a covered visibility change",
        timeout=10,
        check=True,
    )


@dataclass(frozen=True)
class MenuGeometry:
    """Owned popup dimensions and expected insets, independent of profile lookup."""

    width: int
    height: int
    margin: int
    row_height: int
    header_height: int
    # The widest label or the title with its insets, one icon size after
    # it, at least three rows wide.
    plain_width: int
    titled_width: int
    origin_x: tuple[tuple[int, int], ...]
    # The 18 px line of the owned title font in the rows above the band's
    # divider, an odd remainder below it.
    title_top: int


@pytest.mark.parametrize(
    "geometry",
    [
        pytest.param(
            MenuGeometry(128, 128, 4, 24, 25, 72, 84, ((0, 0), (28, 22), (56, 44)), 3),
            id="128x128",
        ),
        pytest.param(
            MenuGeometry(128, 160, 4, 23, 22, 69, 84, ((0, 0), (29, 22), (59, 44)), 1),
            id="128x160",
        ),
        pytest.param(
            MenuGeometry(176, 220, 6, 27, 26, 81, 92, ((0, 0), (47, 42), (95, 84)), 3),
            id="176x220",
        ),
        pytest.param(
            MenuGeometry(240, 320, 8, 33, 28, 99, 100, ((0, 0), (70, 70), (141, 140)), 4),
            id="240x320",
        ),
        pytest.param(
            MenuGeometry(320, 240, 6, 32, 28, 96, 96, ((0, 0), (112, 112), (224, 224)), 4),
            id="320x240",
        ),
    ],
)
@pytest.mark.parametrize("titled", [False, True])
@pytest.mark.parametrize("origin", [0, 1, 2], ids=["left", "centre", "right"])
def test_native_menu_sizes_to_labels_and_whole_rows_above_its_origin(
    caret_consumer: Path,
    geometry: MenuGeometry,
    origin: int,
    *,
    titled: bool,
) -> None:
    """Literal font advances establish compact widths, title sizing and row boundaries."""
    run_process(
        [
            str(caret_consumer),
            "menu-title-insets" if titled else "menu-insets",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            str(geometry.width),
            str(geometry.height),
            str(geometry.margin),
            str(geometry.row_height),
            str(geometry.header_height),
            str(geometry.titled_width if titled else geometry.plain_width),
            str(origin),
            str(geometry.origin_x[origin][int(titled)]),
            str(geometry.title_top),
        ],
        name=(
            f"native compact menu at {geometry.width}x{geometry.height}, "
            f"title={titled}, origin={origin}"
        ),
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    ("scenario", "width", "height", "expected"),
    [
        # One short label: three rows of 24, 23, 27, 33 and 32 px.
        ("single", 128, 128, 72),
        ("single", 128, 160, 69),
        ("single", 176, 220, 81),
        ("single", 240, 320, 99),
        ("single", 320, 240, 96),
        # A label wider than the surface takes its whole width.
        ("long", 128, 128, 128),
        ("long", 128, 160, 128),
        ("long", 176, 220, 176),
        ("long", 240, 320, 240),
        ("long", 320, 240, 320),
        # Thirty letters with insets and one icon size after them: 204, 204
        # and 212 px exceed the narrow surfaces; 220 px would leave 20 px of
        # 240, less than its 24 px icon, so it takes the whole width; 216 px
        # leaves 104 px of 320.
        ("near-edge", 128, 128, 128),
        ("near-edge", 128, 160, 128),
        ("near-edge", 176, 220, 176),
        ("near-edge", 240, 320, 240),
        ("near-edge", 320, 240, 216),
        # "Second" with 8 px insets, a 24 px icon and 8 px gap, then 24 px.
        ("icons", 240, 320, 108),
        # Without a decoded image the 76 px window takes the minimum.
        ("missing-icon", 240, 320, 99),
    ],
)
def test_native_menu_measures_full_text_and_only_decoded_icon_columns(
    caret_consumer: Path, scenario: str, width: int, height: int, expected: int
) -> None:
    """Content and one icon size, at least three rows wide, else the whole surface.

    A window that would leave less than one icon size of the surface beside
    it takes the whole width.
    """
    run_process(
        [
            str(caret_consumer),
            f"menu-width-{scenario}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            str(width),
            str(height),
            str(expected),
        ],
        name=f"native menu width with {scenario} at {width}x{height}",
        timeout=10,
        check=True,
    )


@dataclass(frozen=True)
class LongMenu:
    """A surface, its literal title band and row pitch, and the expected menus."""

    width: int
    height: int
    surface: int
    header: int
    row_height: int
    # Whole rows below the brand edge, and whether a free title band stays
    # above ("band") or the menu fills the surface ("full"), without and with
    # a menu title.
    plain: tuple[int, str]
    titled: tuple[int, str]


@pytest.mark.parametrize(
    "menu",
    [
        # Below the 25 px band and 2 px edge, 70 px (+1 under the bar's line)
        # hold 2 rows and 45 px with a title 1: both fill the surface below
        # the edge, 95 px holding 3 rows and 70 px 2.
        pytest.param(LongMenu(128, 128, 96, 25, 24, (3, "full"), (2, "full")), id="128x128"),
        # 103 and 81 px: 4 and 3 rows keep the band.
        pytest.param(LongMenu(128, 160, 126, 22, 23, (4, "band"), (3, "band")), id="128x160"),
        pytest.param(LongMenu(176, 220, 177, 26, 27, (5, "band"), (4, "band")), id="176x220"),
        pytest.param(LongMenu(240, 320, 268, 28, 33, (7, "band"), (6, "band")), id="240x320"),
        pytest.param(LongMenu(320, 240, 199, 28, 32, (5, "band"), (4, "band")), id="320x240"),
        # 91 and 63 px hold 2 and 1 rows: the whole 120 px less the edge holds
        # 3 and, under the title, 2.
        pytest.param(
            LongMenu(240, 320, 120, 28, 33, (3, "full"), (2, "full")), id="240x320-short"
        ),
    ],
)
def test_native_long_menu_keeps_the_title_band_or_fills_the_surface_below_its_edge(
    caret_consumer: Path, menu: LongMenu
) -> None:
    """A long menu leaves a title band free when 3 rows remain, else fills the surface."""
    run_process(
        [
            str(caret_consumer),
            "menu-band",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            str(menu.width),
            str(menu.height),
            str(menu.surface),
            str(menu.header),
            str(menu.row_height),
            str(menu.plain[0]),
            menu.plain[1],
            str(menu.titled[0]),
            menu.titled[1],
        ],
        name=f"native long menu at {menu.width}x{menu.height} on a {menu.surface} px surface",
        timeout=10,
        check=True,
    )


def test_native_menu_resize_restores_natural_width_and_reveals_last_row(
    caret_consumer: Path,
) -> None:
    """Screen changes retain the origin, unclamped width and a fully visible selection."""
    run_process(
        [
            str(caret_consumer),
            "menu-resize",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="resize a compact native menu with its last command selected",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("scenario", ["fit", "overflow"])
def test_popup_choice_uses_natural_height_up_to_available_surface(
    caret_consumer: Path, scenario: str
) -> None:
    """A popup fits its rows up to the surface; its thumb reaches the channel ends."""
    run_process(
        [
            str(caret_consumer),
            f"choice-height-{scenario}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name=f"native popup choice height near capacity: {scenario}",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("presentation", ["stored", "virtual"])
def test_list_icon_roles_preserve_colour_glyph_recolour_and_selected_tile_ring(
    caret_consumer: Path, presentation: str
) -> None:
    run_process(
        [
            str(caret_consumer),
            f"list-icons-{presentation}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name=f"native {presentation} list icon role pixels and row changes",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("kind", ["list", "form", "text-box", "alert", "canvas"])
def test_screen_key_filter_precedes_commands_and_native_element_routing(
    caret_consumer: Path, kind: str
) -> None:
    run_process(
        [
            str(caret_consumer),
            f"key-filter-{kind}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name=f"native {kind} screen key filter routing",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("transition", ["cover", "replace", "replace-unclaimed"])
def test_screen_filter_retains_key_ownership_across_screen_changes(
    caret_consumer: Path, transition: str
) -> None:
    run_process(
        [
            str(caret_consumer),
            f"filter-{transition}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name=f"native screen filter key ownership after {transition}",
        timeout=10,
        check=True,
    )


def test_list_focus_listener_distinguishes_navigation_from_marked_values(
    caret_consumer: Path,
) -> None:
    run_process(
        [
            str(caret_consumer),
            "list-focus-listener",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="native List focus listener preserves marked-value and programmatic semantics",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize(
    ("lcd", "surface_height", "bounds"),
    [
        pytest.param((128, 128), 96, (1, 0, 126, 96), id="128x128"),
        pytest.param((128, 160), 128, (1, 16, 126, 96), id="128x160"),
        pytest.param((176, 220), 178, (5, 7, 166, 164), id="176x220"),
        pytest.param((240, 320), 268, (24, 44, 192, 180), id="240x320"),
        pytest.param((320, 240), 196, (20, 33, 280, 130), id="320x240"),
    ],
)
@pytest.mark.parametrize("context", ["text-box", "form", "form-scrolled", "raw-top", "raw-low"])
def test_native_symbols_center_in_surface_independent_of_field(
    caret_consumer: Path,
    lcd: tuple[int, int],
    surface_height: int,
    bounds: tuple[int, int, int, int],
    context: str,
) -> None:
    """Short star opens one literal rectangle despite a field's label, position or scroll."""
    run_process(
        [
            str(caret_consumer),
            f"symbols-{context}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            *(str(value) for value in (*lcd, surface_height, *bounds)),
        ],
        name=f"native {context} Symbols in {lcd[0]}x{surface_height} surface",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("shape", ["square", "landscape"])
def test_native_form_image_keeps_shape_through_appearance_and_command_changes(
    caret_consumer: Path, shape: str
) -> None:
    """Real image pixels retain their square or landscape bounds in links and buttons."""
    run_process(
        [
            str(caret_consumer),
            f"form-image-{shape}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name=f"native {shape} Form image through appearance and command changes",
        timeout=10,
        check=True,
    )


def test_native_framed_form_image_fits_the_actual_scrolling_viewport(
    caret_consumer: Path,
) -> None:
    """A wide link image leaves the real B1 thumb lane clear without losing its ratio."""
    run_process(
        [
            str(caret_consumer),
            "form-image-overflow",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="native framed image inside an overflowing Form viewport",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("format_name", ["colour", "mask"])
@pytest.mark.parametrize(
    ("width", "height"),
    [(128, 128), (128, 160), (176, 220), (240, 320), (320, 240)],
)
def test_native_form_image_resizes_below_its_measured_caption(
    caret_consumer: Path, format_name: str, width: int, height: int
) -> None:
    """Owned image pixels fit a multiline caption, the scrollbar and each resized view."""
    run_process(
        [
            str(caret_consumer),
            f"form-image-caption-{format_name}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
            str(width),
            str(height),
        ],
        name=f"native {format_name} Form image and caption at {width}x{height}",
        timeout=10,
        check=True,
    )


def test_native_read_only_text_pages_and_resizes_on_whole_lines(caret_consumer: Path) -> None:
    """Native line origins stay aligned through paging, both limits and viewport changes."""
    run_process(
        [
            str(caret_consumer),
            "read-only-whole-lines",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name="native read-only whole-line scrolling and resize",
        timeout=10,
        check=True,
    )


@pytest.mark.parametrize("scenario", ["default", "clear", "explicit", "missing"])
def test_native_options_resolves_semantic_glyphs_and_renders_the_selected_resource(
    caret_consumer: Path, scenario: str
) -> None:
    """Runtime lookup is controlled; real menu decoding shows each distinct resource's pixels."""
    run_process(
        [
            str(caret_consumer),
            f"command-glyph-{scenario}",
            str(ROOT / "tests/host_tool/input/fixtures/input-languages"),
        ],
        name=f"native Options glyph resolution and pixels: {scenario}",
        timeout=10,
        check=True,
    )
