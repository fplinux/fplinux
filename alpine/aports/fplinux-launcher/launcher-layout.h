/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_LAUNCHER_LAYOUT_H
#define FPLINUX_LAUNCHER_LAYOUT_H

/*
 * The launcher's geometry, computed from the screen profile's tokens
 * and the real surface size without LVGL. Every measurement is in pixels.
 */

#include "fplinux-ui-profile.h"
#include "launcher-power.h"

#include <stdbool.h>
#include <stddef.h>

struct fplinux_launcher_rect {
	int x;
	int y;
	int width;
	int height;
};

/* A rounded rectangle, filled or drawn as a border. */
struct fplinux_launcher_shape {
	struct fplinux_launcher_rect box;
	int radius;
};

/*
 * The launcher surface: the status bar at the top, the soft-key bar at the
 * bottom and the body between them; the catalogue's band at the top of the
 * body and its viewport below the band.
 */
struct fplinux_launcher_frame {
	int width;
	int height;
	int status_height;
	int softkey_height;
	/* Surface coordinates. */
	int body_y;
	int body_height;
	int band_height;
	int viewport_height;
};

void fplinux_launcher_frame(const struct fplinux_ui_profile_spec *spec,
			    int width, int height,
			    struct fplinux_launcher_frame *frame);

/* Offset that centres size in extent; an odd remainder goes after it. */
int fplinux_launcher_centre(int extent, int size);

/*
 * The top of a status-bar item size pixels high. Every item is centred in
 * the rows above the bar's divider, an odd remainder below beside it.
 */
int fplinux_launcher_status_y(const struct fplinux_ui_profile_spec *spec,
			      int size);

/* The tallest charging bolt; a taller profile value draws this one. */
#define FPLINUX_LAUNCHER_BOLT_ROWS_MAX 15

/*
 * The drawn battery in status-bar coordinates, in whole pixels so that no
 * edge is blended. The body is a 1 px outline without its corner pixels,
 * drawn as its top, bottom, left and right edges. Five bars of the
 * profile's bar size sit 1 px apart and 1 px inside the outline on every
 * side, so the bar size sets the body's. The body is a status-bar item
 * (fplinux_launcher_status_y()) and the cap, centred on its right side,
 * ends at width - margin. The "!" of the low state is centred across the
 * body and as high as the bars. The charging bolt is gap_small left of the
 * body and another status-bar item: one rect per row of an odd height, strokes
 * 1 px wide falling one column per row from its top right corner to its
 * full-width middle row and from that row's right end to its bottom left
 * corner.
 */
struct fplinux_launcher_battery {
	struct fplinux_launcher_rect body;
	struct fplinux_launcher_rect edges[4];
	struct fplinux_launcher_rect cap;
	struct fplinux_launcher_rect bars[FPLINUX_LAUNCHER_BATTERY_STEP_COUNT];
	struct fplinux_launcher_rect low_stem;
	struct fplinux_launcher_rect low_dot;
	struct fplinux_launcher_rect bolt;
	struct fplinux_launcher_rect bolt_rows[FPLINUX_LAUNCHER_BOLT_ROWS_MAX];
	int bolt_row_count;
};

void fplinux_launcher_battery_layout(const struct fplinux_ui_profile_spec *spec,
				     int width,
				     struct fplinux_launcher_battery *battery);

/* Five signal bars, at least 0 and at most 5 filled; the operator's left slot. */
#define FPLINUX_LAUNCHER_SIGNAL_BARS 5

struct fplinux_launcher_signal {
	struct fplinux_launcher_rect bars[FPLINUX_LAUNCHER_SIGNAL_BARS];
	/* The operator name's line in the status bar's left slot. */
	struct fplinux_launcher_rect label;
};

/*
 * Place the signal bars immediately left of the battery, bottom aligned and
 * rising to the battery's height, and the operator label in the left slot
 * between the lock glyph and the bars. A zero-width label means no room.
 */
void fplinux_launcher_signal_layout(const struct fplinux_ui_profile_spec *spec,
				    int width,
				    const struct fplinux_launcher_battery *battery,
				    struct fplinux_launcher_signal *signal);


/* A status glyph's square at x, centred above the divider. */
struct fplinux_launcher_rect
fplinux_launcher_status_glyph(const struct fplinux_ui_profile_spec *spec,
			      int x);

/* Places one glyph inside [left, *right), reserving a gap before the next. */
bool fplinux_launcher_pack_status_glyph(
	const struct fplinux_ui_profile_spec *spec, int left, int *right,
	struct fplinux_launcher_rect *glyph);

/* The grid's columns, at least one. */
size_t fplinux_launcher_columns(const struct fplinux_ui_profile_spec *spec);

/*
 * The catalogue viewport in body coordinates: the rest of the body below the
 * band. Grid rows that do not fit are cut at its
 * edges, the hint that more follows.
 */
struct fplinux_launcher_rect
fplinux_launcher_viewport(const struct fplinux_launcher_frame *frame);

/*
 * The left edge of the tile in column of a grid row: the width the
 * columns tiles of size leave is split into even gaps at both screen edges
 * and between the tiles. Both edge gaps are that share to the nearest pixel,
 * a half rounded down; the gaps between the tiles share the rest and differ
 * by at most a pixel, the larger ones on the right. One column is centred.
 */
int fplinux_launcher_grid_x(int width, int columns, int size, int column);

/*
 * The base gap between grid rows: the gap between the first two columns,
 * or the screen-edge gap with one column. scroll_layout adjusts this only
 * when the viewport would expose a thin strip of the next row.
 */
int fplinux_launcher_grid_gap(int width, int columns, int size);

/*
 * The grid viewport's content: row r starts at padding + r x pitch and is
 * item pixels high; the content ends padding below the last item. Rows of
 * app_icon_size tiles use the adjusted vertical gap from scroll_layout.
 * When a thin next-row strip is removed, the complete rows are centred with
 * equal top and bottom padding to the nearest pixel.
 */
struct fplinux_launcher_scroll {
	int padding;
	int pitch;
	int item;
	/* Visibility guard around the item, independent of visual spacing. */
	int reveal_margin;
};

void fplinux_launcher_scroll_layout(const struct fplinux_ui_profile_spec *spec,
				    int width, int viewport_height,
				    struct fplinux_launcher_scroll *scroll);

/* The height of rows items' content, 0 without items. */
int fplinux_launcher_content_height(
	const struct fplinux_launcher_scroll *scroll, size_t rows);

/*
 * The scroll offset after the selection moved to row: offset moved by the
 * fewest pixels that show the row with reveal_margin around it, then kept
 * between 0 and the end of rows items' content. The first row returns to 0.
 */
int fplinux_launcher_scroll_offset(const struct fplinux_launcher_scroll *scroll,
				   size_t rows, int viewport_height, int offset,
				   size_t row);

/* The first of rows items wholly below the scroll offset. */
size_t
fplinux_launcher_first_visible_row(const struct fplinux_launcher_scroll *scroll,
				   size_t rows, int offset);

/*
 * The app that digit 1-9 selects: the digit-th app counted in reading order
 * from first_row, the first wholly visible row. count when there is no such
 * app or the digit is outside 1-9.
 */
size_t fplinux_launcher_digit_index(size_t first_row, size_t columns, int digit,
				    size_t count);

enum fplinux_launcher_move {
	FPLINUX_LAUNCHER_MOVE_UP,
	FPLINUX_LAUNCHER_MOVE_DOWN,
	FPLINUX_LAUNCHER_MOVE_LEFT,
	FPLINUX_LAUNCHER_MOVE_RIGHT,
};

/*
 * The selection after a D-pad key among count apps in columns. Up
 * and Down: the same column one row up or down; from a column the short last
 * row lacks, Down selects its last app. Left and Right step in reading order.
 * Moves wrap at the grid's edges.
 */
size_t fplinux_launcher_move(size_t selected, size_t count, size_t columns,
			     enum fplinux_launcher_move move);

/*
 * A grid cell in viewport coordinates: the tile of
 * app_icon_size at fplinux_launcher_grid_x() across and at row's place in
 * scroll down. The selection ring has grid_ring_width and grid_ring_gap
 * between it and the tile; where inset is set, the selected tile shows only
 * its part inside inset pixels of its edge. row counts from the catalogue's
 * first row.
 */
struct fplinux_launcher_cell {
	struct fplinux_launcher_shape tile;
	struct fplinux_launcher_shape ring;
	int inset;
};

void fplinux_launcher_grid_cell(const struct fplinux_ui_profile_spec *spec,
				int width,
				const struct fplinux_launcher_scroll *scroll,
				size_t column, size_t row,
				struct fplinux_launcher_cell *cell);

/*
 * Home: the heights of the clock, the date and the events,
 * 0 for one not shown, stacked with home_gap between the shown
 * ones and centred in the body. The tops are in body coordinates; a part
 * not shown gets the top of the next one.
 */
struct fplinux_launcher_home {
	int clock_y;
	int date_y;
	int hint_y;
};

void fplinux_launcher_home_layout(const struct fplinux_ui_profile_spec *spec,
				  int body_height, int clock_height,
				  int date_height, int hint_height,
				  struct fplinux_launcher_home *home);

/*
 * The analog clock's dial: an even square no wider than the text width,
 * as high as the body allows once the shown date and hint stack below it
 * and home_gap separates the stack from each bar, as it separates its
 * parts. 0 when nothing is left.
 */
int fplinux_launcher_home_dial(const struct fplinux_ui_profile_spec *spec,
			       int width, int body_height, int date_height,
			       int hint_height);

/*
 * Lock screen areas in body coordinates. The clock can use the entire
 * upper area and the hint has room for two lines above the soft keys.
 */
struct fplinux_launcher_lock {
	struct fplinux_launcher_rect clock;
	struct fplinux_launcher_rect date;
	struct fplinux_launcher_rect hint;
	int dial_size;
};

void fplinux_launcher_lock_layout(const struct fplinux_ui_profile_spec *spec,
				  const struct fplinux_launcher_frame *frame,
				  int line_height,
				  struct fplinux_launcher_lock *lock);

/* Width of a text box centred with margin on both sides. */
int fplinux_launcher_text_width(const struct fplinux_ui_profile_spec *spec,
				int width);

/* Launch card in body coordinates; its spinner square belongs to the shell. */
struct fplinux_launcher_launch {
	struct fplinux_launcher_rect icon;
	struct fplinux_launcher_rect spinner;
	struct fplinux_launcher_rect text;
};

void fplinux_launcher_launch_layout(const struct fplinux_ui_profile_spec *spec,
				    const struct fplinux_launcher_frame *frame,
				    struct fplinux_launcher_launch *layout);

/*
 * The icon sizes the launcher looks for under
 * /usr/share/icons/hicolor/<N>x<N>/apps: the row and app icon sizes of every
 * profile plus the supported 48-pixel source size, ascending without repeats.
 * Returns how many there are; at most capacity are written.
 */
size_t fplinux_launcher_icon_sizes(int sizes[], size_t capacity);

#endif
