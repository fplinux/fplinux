/* SPDX-License-Identifier: GPL-2.0-only */
#include "launcher-layout.h"

static int at_least(int value, int minimum)
{
	return value > minimum ? value : minimum;
}

void fplinux_launcher_frame(const struct fplinux_ui_profile_spec *spec,
			    int width, int height,
			    struct fplinux_launcher_frame *frame)
{
	frame->width = width;
	frame->height = height;
	frame->status_height = spec->status_height;
	frame->softkey_height = spec->softkey_height;
	frame->body_y = spec->status_height;
	frame->body_height = at_least(
		height - spec->status_height - spec->softkey_height, 0);
	frame->band_height = spec->header_height;
	frame->viewport_height =
		at_least(frame->body_height - spec->header_height, 0);
}

int fplinux_launcher_centre(int extent, int size)
{
	return (extent - size) / 2;
}

int fplinux_launcher_status_y(const struct fplinux_ui_profile_spec *spec,
			      int size)
{
	return fplinux_launcher_centre(
		spec->status_height - spec->divider_width, size);
}

void fplinux_launcher_launch_layout(const struct fplinux_ui_profile_spec *spec,
				    const struct fplinux_launcher_frame *frame,
				    struct fplinux_launcher_launch *layout)
{
	int spinner = spec->spinner_size;
	int middle = frame->body_height / 2;
	int gap = spec->alert_gap;
	int icon = spec->app_icon_size;
	int text_y = middle + spinner / 2 + gap;

	layout->spinner = (struct fplinux_launcher_rect){
		.x = fplinux_launcher_centre(frame->width, spinner),
		.y = middle - spinner / 2,
		.width = spinner,
		.height = spinner,
	};
	layout->icon = (struct fplinux_launcher_rect){
		.x = fplinux_launcher_centre(frame->width, icon),
		.y = layout->spinner.y - gap - icon,
		.width = icon,
		.height = icon,
	};
	layout->text = (struct fplinux_launcher_rect){
		.x = spec->margin,
		.y = text_y,
		.width = fplinux_launcher_text_width(spec, frame->width),
		.height = at_least(frame->body_height - text_y - gap, 0),
	};
}

void fplinux_launcher_battery_layout(const struct fplinux_ui_profile_spec *spec,
				     int width,
				     struct fplinux_launcher_battery *battery)
{
	int steps = FPLINUX_LAUNCHER_BATTERY_STEP_COUNT;
	int bar_width = spec->battery_bar_width;
	int bar_height = spec->battery_bar_height;
	/* The outline and the space between it and the bars, 1 px each. */
	int inset = 2;
	int dot = at_least(bar_height / 4, 1);
	int bolt_height = spec->bolt_height < FPLINUX_LAUNCHER_BOLT_ROWS_MAX ?
				  spec->bolt_height :
				  FPLINUX_LAUNCHER_BOLT_ROWS_MAX;
	/* Rows above and below the bolt's middle row; an even height loses one. */
	int half = at_least(bolt_height - 1, 0) / 2;
	struct fplinux_launcher_rect *body = &battery->body;
	struct fplinux_launcher_rect *cap = &battery->cap;
	struct fplinux_launcher_rect *bolt = &battery->bolt;

	body->width = steps * (bar_width + 1) - 1 + 2 * inset;
	body->height = bar_height + 2 * inset;
	cap->width = spec->battery_cap_width;
	cap->height = spec->battery_cap_height;
	cap->x = width - spec->margin - cap->width;
	body->x = cap->x - body->width;
	body->y = fplinux_launcher_status_y(spec, body->height);
	cap->y = body->y + fplinux_launcher_centre(body->height, cap->height);
	battery->edges[0] = (struct fplinux_launcher_rect){
		.x = body->x + 1,
		.y = body->y,
		.width = body->width - 2,
		.height = 1,
	};
	battery->edges[1] = battery->edges[0];
	battery->edges[1].y = body->y + body->height - 1;
	battery->edges[2] = (struct fplinux_launcher_rect){
		.x = body->x,
		.y = body->y + 1,
		.width = 1,
		.height = body->height - 2,
	};
	battery->edges[3] = battery->edges[2];
	battery->edges[3].x = body->x + body->width - 1;
	for (int i = 0; i < steps; ++i)
		battery->bars[i] = (struct fplinux_launcher_rect){
			.x = body->x + inset + i * (bar_width + 1),
			.y = body->y + inset,
			.width = bar_width,
			.height = bar_height,
		};
	battery->low_stem = (struct fplinux_launcher_rect){
		.x = body->x + fplinux_launcher_centre(body->width, bar_width),
		.y = body->y + inset,
		.width = bar_width,
		.height = bar_height - dot - 1,
	};
	battery->low_dot = (struct fplinux_launcher_rect){
		.x = battery->low_stem.x,
		.y = battery->low_stem.y + battery->low_stem.height + 1,
		.width = bar_width,
		.height = dot,
	};
	*bolt = (struct fplinux_launcher_rect){
		.x = body->x - spec->gap_small - (half + 1),
		.y = fplinux_launcher_status_y(spec, 2 * half + 1),
		.width = half + 1,
		.height = 2 * half + 1,
	};
	battery->bolt_row_count = bolt->height;
	for (int row = 0; row < bolt->height; ++row) {
		int column = row < half ? half - row : 2 * half - row;

		battery->bolt_rows[row] = (struct fplinux_launcher_rect){
			.x = bolt->x + (row == half ? 0 : column),
			.y = bolt->y + row,
			.width = row == half ? bolt->width : 1,
			.height = 1,
		};
	}
}

/*
 * The five signal bars sit immediately left of the battery, bottom aligned
 * on the battery's bottom edge; the operator label fills the left slot.
 */
void fplinux_launcher_signal_layout(const struct fplinux_ui_profile_spec *spec,
				    int width,
				    const struct fplinux_launcher_battery *battery,
				    struct fplinux_launcher_signal *signal)
{
	int bar_width = at_least(spec->battery_bar_width, 1);
	int bar_height = at_least(spec->battery_bar_height, 1);
	int gap = spec->gap_small;
	int total = FPLINUX_LAUNCHER_SIGNAL_BARS * (bar_width + 1) - 1;
	int right = battery->body.x - gap;
	int left = right - total;
	int bottom = battery->body.y + battery->body.height;
	int label_x = spec->margin + spec->status_icon_size + gap;
	int label_width = at_least(left - gap - label_x, 0);

	/* Leave the centre of the bar to the clock. */
	if (label_width > width / 3)
		label_width = width / 3;

	for (int i = 0; i < FPLINUX_LAUNCHER_SIGNAL_BARS; ++i) {
		int height = at_least(
			bar_height * (i + 1) / FPLINUX_LAUNCHER_SIGNAL_BARS, 1);

		signal->bars[i] = (struct fplinux_launcher_rect){
			.x = left + i * (bar_width + 1),
			.y = bottom - height,
			.width = bar_width,
			.height = height,
		};
	}
	signal->label = (struct fplinux_launcher_rect){
		.x = label_x,
		.y = fplinux_launcher_status_y(spec, spec->status_icon_size),
		.width = label_width,
		.height = spec->status_icon_size,
	};
}

struct fplinux_launcher_rect
fplinux_launcher_status_glyph(const struct fplinux_ui_profile_spec *spec, int x)
{
	int size = spec->status_icon_size;

	return (struct fplinux_launcher_rect){
		.x = x,
		.y = fplinux_launcher_status_y(spec, size),
		.width = size,
		.height = size,
	};
}

bool fplinux_launcher_pack_status_glyph(
	const struct fplinux_ui_profile_spec *spec, int left, int *right,
	struct fplinux_launcher_rect *glyph)
{
	int x = *right - spec->status_icon_size;

	if (x < left)
		return false;
	*glyph = fplinux_launcher_status_glyph(spec, x);
	*right = x - spec->gap_small;
	return true;
}

size_t fplinux_launcher_columns(const struct fplinux_ui_profile_spec *spec)
{
	return spec->grid_columns > 0 ? (size_t)spec->grid_columns : 1;
}

struct fplinux_launcher_rect
fplinux_launcher_viewport(const struct fplinux_launcher_frame *frame)
{
	return (struct fplinux_launcher_rect){
		.y = frame->band_height,
		.width = frame->width,
		.height = frame->viewport_height,
	};
}

int fplinux_launcher_content_height(
	const struct fplinux_launcher_scroll *scroll, size_t rows)
{
	if (!rows)
		return 0;
	return 2 * scroll->padding + ((int)rows - 1) * scroll->pitch +
	       scroll->item;
}

int fplinux_launcher_scroll_offset(const struct fplinux_launcher_scroll *scroll,
				   size_t rows, int viewport_height, int offset,
				   size_t row)
{
	int last =
		fplinux_launcher_content_height(scroll, rows) - viewport_height;
	int top = scroll->padding + (int)row * scroll->pitch;
	int bottom = top + scroll->item + scroll->reveal_margin;

	if (!rows || !row)
		return 0;

	if (bottom > offset + viewport_height)
		offset = bottom - viewport_height;
	/* A viewport lower than the row shows the row's top. */
	if (top - scroll->reveal_margin < offset)
		offset = top - scroll->reveal_margin;
	if (offset > last)
		offset = last;
	return at_least(offset, 0);
}

size_t
fplinux_launcher_first_visible_row(const struct fplinux_launcher_scroll *scroll,
				   size_t rows, int offset)
{
	size_t row = 0;

	if (offset > scroll->padding)
		row = (size_t)((offset - scroll->padding + scroll->pitch - 1) /
			       scroll->pitch);
	return rows && row >= rows ? rows - 1 : row;
}

size_t fplinux_launcher_move(size_t selected, size_t count, size_t columns,
			     enum fplinux_launcher_move move)
{
	size_t last;

	if (!count)
		return 0;
	last = count - 1;
	if (selected > last)
		selected = last;
	if (!columns)
		columns = 1;
	switch (move) {
	case FPLINUX_LAUNCHER_MOVE_UP:
		if (selected >= columns)
			return selected - columns;
		return selected < last % columns ?
			       last - last % columns + selected :
			       last;
	case FPLINUX_LAUNCHER_MOVE_DOWN:
		if (selected / columns == last / columns)
			return selected % columns;
		return selected + columns < last ? selected + columns : last;
	case FPLINUX_LAUNCHER_MOVE_LEFT:
		if (!selected)
			return last;
		return selected - 1;
	case FPLINUX_LAUNCHER_MOVE_RIGHT:
		if (selected == last)
			return 0;
		return selected + 1;
	}
	return selected;
}

size_t fplinux_launcher_digit_index(size_t first_row, size_t columns, int digit,
				    size_t count)
{
	size_t index;

	if (digit < 1 || digit > 9)
		return count;
	index = first_row * columns + (size_t)digit - 1;
	return index < count ? index : count;
}

static struct fplinux_launcher_shape around(struct fplinux_launcher_shape shape,
					    int distance)
{
	return (struct fplinux_launcher_shape){
		.box = {
			.x = shape.box.x - distance,
			.y = shape.box.y - distance,
			.width = shape.box.width + 2 * distance,
			.height = shape.box.height + 2 * distance,
		},
		.radius = shape.radius + distance,
	};
}

int fplinux_launcher_grid_x(int width, int columns, int size, int column)
{
	int spare = width - columns * size;
	/* spare / (columns + 1) to the nearest pixel, a half down. */
	int edge = (2 * spare + columns) / (2 * (columns + 1));

	if (columns < 2)
		return fplinux_launcher_centre(width, size);
	return edge + column * size +
	       column * (spare - 2 * edge) / (columns - 1);
}

int fplinux_launcher_grid_gap(int width, int columns, int size)
{
	int gap = columns < 2 ?
			  fplinux_launcher_grid_x(width, columns, size, 0) :
			  fplinux_launcher_grid_x(width, columns, size, 1) -
				  fplinux_launcher_grid_x(width, columns, size,
							  0) -
				  size;

	return at_least(gap, 0);
}

void fplinux_launcher_grid_cell(const struct fplinux_ui_profile_spec *spec,
				int width,
				const struct fplinux_launcher_scroll *scroll,
				size_t column, size_t row,
				struct fplinux_launcher_cell *cell)
{
	int columns = (int)fplinux_launcher_columns(spec);
	int size = spec->app_icon_size;
	int inset = spec->grid_tile_inset;

	cell->tile = (struct fplinux_launcher_shape){
		.box = {
			.x = fplinux_launcher_grid_x(width, columns, size,
						     (int)column),
			.y = scroll->padding + (int)row * scroll->pitch,
			.width = size,
			.height = size,
		},
		.radius = spec->app_tile_radius,
	};
	cell->ring = around(cell->tile, spec->grid_ring_gap +
						spec->grid_ring_width - inset);
	cell->inset = inset;
}

void fplinux_launcher_scroll_layout(const struct fplinux_ui_profile_spec *spec,
				    int width, int viewport_height,
				    struct fplinux_launcher_scroll *scroll)
{
	int size = spec->app_icon_size;
	int gap;
	int padding;

	gap = fplinux_launcher_grid_gap(
		width, (int)fplinux_launcher_columns(spec), size);
	padding = gap;
	/* A clipped next row must be a useful hint, not a thin coloured strip. */
	if (viewport_height > gap) {
		int rows = (viewport_height - gap) / (size + gap);
		int visible = viewport_height - gap - rows * (size + gap);

		if (rows > 0 && visible > 0 && 3 * visible < size) {
			int adjusted = gap + (visible + rows) / (rows + 1);
			int fitting =
				(viewport_height - rows * size) / (rows + 1);

			gap = adjusted < fitting ? adjusted : fitting;
			padding = (viewport_height - rows * size -
				   (rows - 1) * gap) /
				  2;
		}
	}
	scroll->padding = padding;
	scroll->pitch = size + gap;
	scroll->item = size;
	scroll->reveal_margin = spec->grid_ring_gap + spec->grid_ring_width -
				spec->grid_tile_inset + spec->gap_small;
}

void fplinux_launcher_home_layout(const struct fplinux_ui_profile_spec *spec,
				  int body_height, int clock_height,
				  int date_height, int hint_height,
				  struct fplinux_launcher_home *home)
{
	int heights[] = { clock_height, date_height, hint_height };
	int *tops[] = { &home->clock_y, &home->date_y, &home->hint_y };
	int total = 0;
	int y;

	for (int i = 0; i < 3; ++i)
		if (heights[i] > 0)
			total += (total ? spec->home_gap : 0) + heights[i];
	y = at_least(fplinux_launcher_centre(body_height, total), 0);
	for (int i = 0; i < 3; ++i) {
		*tops[i] = y;
		if (heights[i] > 0)
			y += heights[i] + spec->home_gap;
	}
}

int fplinux_launcher_home_dial(const struct fplinux_ui_profile_spec *spec,
			       int width, int body_height, int date_height,
			       int hint_height)
{
	int dial = body_height - 2 * spec->home_gap - date_height -
		   hint_height - (date_height > 0 ? spec->home_gap : 0) -
		   (hint_height > 0 ? spec->home_gap : 0);
	int text = fplinux_launcher_text_width(spec, width);

	if (dial > text)
		dial = text;
	return at_least(dial / 2 * 2, 0);
}

void fplinux_launcher_lock_layout(const struct fplinux_ui_profile_spec *spec,
				  const struct fplinux_launcher_frame *frame,
				  int line_height,
				  struct fplinux_launcher_lock *lock)
{
	int width = fplinux_launcher_text_width(spec, frame->width);
	int gap = spec->home_gap;
	int hint_height = 2 * line_height;
	int date_height = frame->height <= 128 ? line_height : 2 * line_height;
	int hint_y = frame->body_height - gap - hint_height;
	int date_y = hint_y - gap - date_height;
	int clock_height = at_least(date_y - 2 * gap, 0);
	int dial = clock_height < width ? clock_height : width;

	*lock = (struct fplinux_launcher_lock){
		.clock = { spec->margin, gap, width, clock_height },
		.date = { spec->margin, date_y, width, date_height },
		.hint = { spec->margin, hint_y, width, hint_height },
		.dial_size = dial / 2 * 2,
	};
}

int fplinux_launcher_text_width(const struct fplinux_ui_profile_spec *spec,
				int width)
{
	return at_least(width - 2 * spec->margin, 0);
}

size_t fplinux_launcher_icon_sizes(int sizes[], size_t capacity)
{
	/* Keep the documented 48-pixel source size for existing packages. */
	int found[2 * FPLINUX_UI_PROFILE_COUNT + 1] = { 48 };
	size_t count = 1;

	for (int profile = 0; profile < FPLINUX_UI_PROFILE_COUNT; ++profile) {
		const struct fplinux_ui_profile_spec *spec =
			fplinux_ui_profile_spec(profile);
		int pair[] = { spec->row_icon_size, spec->app_icon_size };

		/* Insertion into the ascending list, skipping repeats. */
		for (int i = 0; i < 2; ++i) {
			size_t position = 0;

			while (position < count && found[position] < pair[i])
				++position;
			if (position < count && found[position] == pair[i])
				continue;
			for (size_t j = count; j > position; --j)
				found[j] = found[j - 1];
			found[position] = pair[i];
			++count;
		}
	}
	for (size_t i = 0; i < count && i < capacity; ++i)
		sizes[i] = found[i];
	return count;
}
