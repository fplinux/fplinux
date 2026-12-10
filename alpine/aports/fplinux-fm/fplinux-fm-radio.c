// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L

#include "fm-stations.h"
#include "fplinux-audio-protocol.h"
#include "fplinux-audio-radio.h"
#include "fplinux-cli.h"
#include "fplinux-ui-audio.h"
#include "fplinux-ui-locale.h"
#include "fplinux-ui-screen.h"

#include <errno.h>
#include <libintl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define APP_ID "org.fplinux.radio"
#define HORIZONTAL_LEFT 1U
#define HORIZONTAL_RIGHT 2U
#define _(text) gettext(text)

enum radio_state {
	RADIO_IDLE,
	RADIO_CONNECTING,
	RADIO_SENDING,
	RADIO_WAITING,
	RADIO_PLAYING,
};

enum radio_command {
	CMD_BACK = 1,
	CMD_PLAY,
	CMD_SCAN,
	CMD_STATIONS,
	CMD_SAVE,
	CMD_ENTER,
	CMD_REMOVE,
	CMD_RENAME,
	CMD_RENAME_SAVE,
	CMD_LISTEN,
	CMD_ARROWS,
	CMD_HELP,
	CMD_CONFIRM_REMOVE,
	CMD_CANCEL,
};

enum button_kind {
	BUTTON_PREVIOUS,
	BUTTON_CENTRE,
	BUTTON_NEXT,
};

struct rect {
	int x, y, width, height;
};

struct radio_app {
	struct fplinux_ui *ui;
	struct fplinux_ui_screen *screen;
	lv_obj_t *dial;
	lv_obj_t *frequency_label;
	lv_obj_t *unit_label;
	lv_obj_t *headline_label;
	lv_obj_t *detail_label;
	lv_obj_t *buttons[3];
	lv_obj_t *centre_text;
	lv_obj_t *indicator;
	lv_obj_t *major_labels[5];
	char major_text[5][24];
	char row_text[64];
	char row_detail[64];
	struct fm_stations stations;
	int fd;
	enum radio_state state;
	enum fplinux_audio_radio_type request;
	unsigned int frequency;
	unsigned int requested_frequency;
	unsigned int previous_frequency;
	unsigned int tune_previous_frequency;
	bool tune_previous_playing;
	size_t rename_index;
	size_t remove_index;
	struct fplinux_ui_screen *station_list;
	bool previous_playing;
	bool cancelling;
	bool cancel_pending;
	bool wide;
	bool visible;
	bool auto_scan_pending;
	bool left_enabled;
	bool right_enabled;
	bool centre_enabled;
	bool detail_room;
	unsigned int held_horizontal;
	unsigned int suppressed_horizontal;
	const char *message;
	const char *notice;
};

static void update_screen(struct radio_app *app);
static void layout(struct radio_app *app);
static void start_request(struct radio_app *app,
			  enum fplinux_audio_radio_type request);
static void play_frequency(struct radio_app *app, unsigned int frequency);
static void show_stations(struct radio_app *app);
static void rename_station(struct radio_app *app, size_t index);
static void confirm_remove(struct radio_app *app, size_t index);

static bool searching(const struct radio_app *app)
{
	return app->state != RADIO_IDLE && app->state != RADIO_PLAYING &&
	       app->request == FPLINUX_AUDIO_RADIO_SCAN;
}

static bool request_pending(const struct radio_app *app)
{
	return app->state != RADIO_IDLE && app->state != RADIO_PLAYING;
}

static bool frequency_valid(unsigned int frequency)
{
	return frequency >= FPLINUX_AUDIO_FM_LOW_100KHZ &&
	       frequency <= FPLINUX_AUDIO_FM_HIGH_100KHZ;
}

static int max_int(int first, int second)
{
	return first > second ? first : second;
}

static int min_int(int first, int second)
{
	return first < second ? first : second;
}

static void release_radio(struct radio_app *app)
{
	app->held_horizontal = 0;
	if (app->fd >= 0) {
		fplinux_ui_unwatch_fd(app->ui, app->fd);
		close(app->fd);
		app->fd = -1;
	}
	app->state = RADIO_IDLE;
}

static const char *error_message(int error)
{
	if (error == EBUSY || error == EAGAIN)
		return _("Radio busy");
	if (error == ENODEV || error == ENOENT || error == ECONNREFUSED ||
	    error == ECONNRESET || error == EPIPE || error == EACCES ||
	    error == EPERM || error == ENOTSUP)
		return _("Radio unavailable");
	if (error == ECANCELED)
		return _("Cancelled");
	return _("Radio error");
}

static struct fplinux_storage_result
publish_stations(struct radio_app *app, struct fm_stations *candidate)
{
	struct fplinux_storage_result result = fm_stations_save(candidate);

	if (result.state != FPLINUX_STORAGE_UNPUBLISHED)
		app->stations = *candidate;
	return result;
}

static void show_storage_error(struct radio_app *app,
			       struct fplinux_storage_result result)
{
	struct fplinux_ui_screen *alert;
	const char *title;

	if (result.state == FPLINUX_STORAGE_DURABLE)
		return;
	if (result.state == FPLINUX_STORAGE_UNPUBLISHED) {
		app->message = _("Cannot save stations");
		update_screen(app);
	}
	title = result.state == FPLINUX_STORAGE_PUBLISHED_UNSYNCED ?
			dgettext("fplinux-ui", "Saving not confirmed") :
			dgettext("fplinux-ui", "Cannot save");
	alert = fplinux_ui_alert_new(app->ui, FPLINUX_UI_ALERT_WARNING, title,
				     fplinux_ui_storage_error(result), 0);
	if (!alert || !fplinux_ui_push(app->ui, alert))
		fplinux_ui_screen_set_title(fplinux_ui_current(app->ui), title);
}

static const char *station_name(const struct radio_app *app)
{
	size_t index = fm_stations_find(&app->stations, app->frequency);

	return index == SIZE_MAX ? "" : app->stations.items[index].name;
}

static void format_frequency(struct radio_app *app, unsigned int frequency,
			     int decimals, char *text, size_t size)
{
	if (!fplinux_ui_format_number(app->ui, frequency / 10.0, decimals, text,
				      size))
		snprintf(text, size, decimals ? "%u.%u" : "%u", frequency / 10U,
			 frequency % 10U);
}

static bool arrow_available(const struct radio_app *app, bool upward)
{
	size_t index;

	if (app->stations.arrows == FM_ARROWS_FREQUENCY) {
		if (!app->frequency)
			return false;
		return upward ? app->frequency < FPLINUX_AUDIO_FM_HIGH_100KHZ :
				app->frequency > FPLINUX_AUDIO_FM_LOW_100KHZ;
	}
	if (!app->stations.count)
		return false;
	index = fm_stations_find(&app->stations, app->frequency);
	if (index != SIZE_MAX)
		return app->stations.count > 1;
	return true;
}

static void step_frequency(struct radio_app *app, bool upward)
{
	unsigned int frequency;

	if (!arrow_available(app, upward))
		return;
	frequency = upward ? app->frequency + 1U : app->frequency - 1U;
	frequency = min_int(max_int(frequency, FPLINUX_AUDIO_FM_LOW_100KHZ),
			    FPLINUX_AUDIO_FM_HIGH_100KHZ);
	if (frequency == app->frequency)
		return;
	app->notice = NULL;
	if (app->state == RADIO_PLAYING) {
		app->tune_previous_playing = true;
		app->tune_previous_frequency = app->frequency;
		app->frequency = frequency;
		app->requested_frequency = frequency;
		start_request(app, FPLINUX_AUDIO_RADIO_PLAY);
	} else {
		app->frequency = frequency;
		app->requested_frequency = frequency;
		update_screen(app);
	}
}

static void step_station(struct radio_app *app, bool upward)
{
	size_t index, target;

	if (!arrow_available(app, upward))
		return;
	app->notice = NULL;
	if (app->stations.arrows == FM_ARROWS_FREQUENCY) {
		step_frequency(app, upward);
		return;
	}
	index = fm_stations_find(&app->stations, app->frequency);
	if (index != SIZE_MAX) {
		target = upward ? (index + 1) % app->stations.count :
				  (index + app->stations.count - 1) %
					  app->stations.count;
	} else if (upward) {
		target = 0;
		for (size_t i = 0; i < app->stations.count; ++i) {
			if (app->stations.items[i].frequency > app->frequency) {
				target = i;
				break;
			}
		}
	} else {
		target = app->stations.count - 1;
		for (size_t i = app->stations.count; i-- > 0;) {
			if (app->stations.items[i].frequency < app->frequency) {
				target = i;
				break;
			}
		}
	}
	if (app->stations.items[target].frequency == app->frequency)
		return;
	if (app->state == RADIO_PLAYING) {
		app->tune_previous_playing = true;
		app->tune_previous_frequency = app->frequency;
		app->frequency = app->stations.items[target].frequency;
		app->requested_frequency = app->frequency;
		start_request(app, FPLINUX_AUDIO_RADIO_PLAY);
	} else {
		app->frequency = app->stations.items[target].frequency;
		app->requested_frequency = app->frequency;
		update_screen(app);
	}
}

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font,
			    lv_color_t color)
{
	lv_obj_t *label = lv_label_create(parent);

	lv_obj_set_style_text_font(label, font, 0);
	lv_obj_set_style_text_color(label, color, 0);
	lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
	lv_label_set_text(label, "");
	return label;
}

/* ----- Custom drawing ----- */

static void draw_rect(lv_layer_t *layer, lv_color_t color, lv_opa_t opacity,
		      int x, int y, int width, int height, int radius)
{
	lv_draw_rect_dsc_t rectangle;
	lv_area_t area = {
		.x1 = x,
		.y1 = y,
		.x2 = x + width - 1,
		.y2 = y + height - 1,
	};

	lv_draw_rect_dsc_init(&rectangle);
	rectangle.bg_color = color;
	rectangle.bg_opa = opacity;
	rectangle.radius = radius;
	lv_draw_rect(layer, &rectangle, &area);
}

static void draw_line(lv_layer_t *layer, lv_color_t color, int width, int x1,
		      int y1, int x2, int y2)
{
	lv_draw_line_dsc_t line;
	lv_point_precise_t points[2] = {
		{ .x = x1, .y = y1 },
		{ .x = x2, .y = y2 },
	};

	lv_draw_line_dsc_init(&line);
	line.color = color;
	line.width = width;
	line.opa = LV_OPA_COVER;
	line.points = points;
	line.point_cnt = 2;
	lv_draw_line(layer, &line);
}

static void draw_triangle(lv_layer_t *layer, lv_color_t color, int x1, int y1,
			  int x2, int y2, int x3, int y3)
{
	lv_draw_triangle_dsc_t triangle;

	lv_draw_triangle_dsc_init(&triangle);
	triangle.color = color;
	triangle.opa = LV_OPA_COVER;
	triangle.p[0] = (lv_point_precise_t){ .x = x1, .y = y1 };
	triangle.p[1] = (lv_point_precise_t){ .x = x2, .y = y2 };
	triangle.p[2] = (lv_point_precise_t){ .x = x3, .y = y3 };
	lv_draw_triangle(layer, &triangle);
}

static int needle_inset(int height)
{
	return max_int(4, height / 9) + 1;
}

static int dial_position(const lv_area_t *area, double frequency)
{
	double ratio = (frequency - 87.5) / 20.5;
	int inset = needle_inset(area->y2 - area->y1 + 1);
	int left = area->x1 + 1 + inset;
	int right = area->x2 - 1 - inset;

	if (ratio < 0)
		ratio = 0;
	if (ratio > 1)
		ratio = 1;
	return left + (int)(ratio * (right - left) + 0.5);
}

static bool major_tick(double frequency)
{
	static const double majors[] = { 87.5, 93.0, 98.0, 103.0, 108.0 };

	for (size_t i = 0; i < sizeof(majors) / sizeof(majors[0]); ++i)
		if (frequency > majors[i] - 0.01 &&
		    frequency < majors[i] + 0.01)
			return true;
	return false;
}

static void dial_draw(lv_event_t *event)
{
	struct radio_app *app = lv_event_get_user_data(event);
	const struct fplinux_ui_theme *theme = fplinux_ui_theme(app->ui);
	lv_layer_t *layer = lv_event_get_layer(event);
	lv_area_t area;
	int height, baseline, label_height, tick_top, step;
	bool needle = app->frequency && !searching(app) &&
		      app->state != RADIO_CONNECTING;

	lv_obj_get_coords(app->dial, &area);
	height = area.y2 - area.y1 + 1;
	label_height = lv_font_get_line_height(theme->font);
	baseline = area.y2 - max_int(2, height / 12);
	tick_top = area.y1 + label_height + 1;
	if (tick_top >= baseline)
		tick_top = area.y1 + 2;
	step = area.x2 - area.x1 >= 160 ? 1 : 2;

	for (int index = 1; index < 41; index += step) {
		double frequency = 87.5 + index * 0.5;
		int x, length;

		if (frequency >= 108.0 || major_tick(frequency))
			continue;
		x = dial_position(&area, frequency);
		length = max_int(2, height / 9);
		draw_rect(layer, theme->accent, LV_OPA_60, x, baseline - length,
			  1, length, 0);
	}
	for (size_t i = 0; i < 5; ++i) {
		static const double majors[] = { 87.5, 93.0, 98.0, 103.0,
						 108.0 };
		int x = dial_position(&area, majors[i]);
		int length = max_int(4, height / 3);

		draw_rect(layer, theme->accent, LV_OPA_COVER, x,
			  baseline - length, 1, length, 0);
	}
	draw_rect(layer, theme->accent, LV_OPA_70, area.x1 + 1, baseline,
		  area.x2 - area.x1 - 1, 1, 0);
	if (needle && frequency_valid(app->frequency)) {
		int x = dial_position(&area, app->frequency / 10.0);
		int tip = tick_top;
		int tip_bottom =
			min_int(tip + max_int(4, height / 6), baseline - 1);

		draw_rect(layer, theme->danger, LV_OPA_COVER, x - 1, tip_bottom,
			  2, baseline - tip_bottom, 0);
		draw_triangle(layer, theme->danger, x - max_int(3, height / 9),
			      tip, x + max_int(3, height / 9), tip, x,
			      tip_bottom);
	}
}

static void chevron_draw(lv_event_t *event, enum button_kind kind)
{
	struct radio_app *app = lv_event_get_user_data(event);
	const struct fplinux_ui_theme *theme = fplinux_ui_theme(app->ui);
	lv_layer_t *layer = lv_event_get_layer(event);
	lv_obj_t *object = lv_event_get_target_obj(event);
	lv_area_t area;
	bool enabled = kind == BUTTON_PREVIOUS ? app->left_enabled :
						 app->right_enabled;
	lv_color_t color = enabled ? theme->accent : theme->disabled;
	int width, centre_x, centre_y, unit, direction;

	lv_obj_get_coords(object, &area);
	width = max_int(
		1, min_int(area.x2 - area.x1 + 1, area.y2 - area.y1 + 1) / 14);
	centre_x = (area.x1 + area.x2) / 2;
	centre_y = (area.y1 + area.y2) / 2;
	unit = min_int(area.x2 - area.x1 + 1, area.y2 - area.y1 + 1) / 6;
	direction = kind == BUTTON_PREVIOUS ? 1 : -1;

	draw_line(layer, color, width, centre_x + direction * unit / 2,
		  centre_y - unit, centre_x - direction * unit / 2, centre_y);
	draw_line(layer, color, width, centre_x - direction * unit / 2,
		  centre_y, centre_x + direction * unit / 2, centre_y + unit);
	draw_line(layer, color, width, centre_x + direction * (unit + unit / 2),
		  centre_y - unit, centre_x + direction * unit / 2, centre_y);
	draw_line(layer, color, width, centre_x + direction * unit / 2,
		  centre_y, centre_x + direction * (unit + unit / 2),
		  centre_y + unit);
}

static void previous_draw(lv_event_t *event)
{
	chevron_draw(event, BUTTON_PREVIOUS);
}

static void next_draw(lv_event_t *event)
{
	chevron_draw(event, BUTTON_NEXT);
}

static void centre_draw(lv_event_t *event)
{
	struct radio_app *app = lv_event_get_user_data(event);
	const struct fplinux_ui_theme *theme = fplinux_ui_theme(app->ui);
	lv_layer_t *layer = lv_event_get_layer(event);
	lv_obj_t *object = lv_event_get_target_obj(event);
	lv_area_t area;
	int centre_x, centre_y, size;

	if (!app->centre_enabled || !app->frequency)
		return;
	lv_obj_get_coords(object, &area);
	centre_x = (area.x1 + area.x2) / 2;
	centre_y = (area.y1 + area.y2) / 2;
	size = min_int(area.x2 - area.x1 + 1, area.y2 - area.y1 + 1) / 3;
	if (app->state == RADIO_PLAYING)
		draw_rect(layer, theme->accent_text, LV_OPA_COVER,
			  centre_x - size / 2, centre_y - size / 2, size, size,
			  1);
	else
		draw_triangle(layer, theme->accent_text, centre_x - size / 2,
			      centre_y - size / 2, centre_x - size / 2,
			      centre_y + size / 2, centre_x + size / 2,
			      centre_y);
}

static void indicator_draw(lv_event_t *event)
{
	struct radio_app *app = lv_event_get_user_data(event);
	const struct fplinux_ui_theme *theme = fplinux_ui_theme(app->ui);
	lv_layer_t *layer = lv_event_get_layer(event);
	lv_obj_t *object = lv_event_get_target_obj(event);
	lv_area_t area;
	int radius, gap, centre_x, centre_y;

	lv_obj_get_coords(object, &area);
	radius = max_int(
		1, min_int(area.x2 - area.x1 + 1, area.y2 - area.y1 + 1) / 4);
	gap = radius * 3;
	centre_x = (area.x1 + area.x2) / 2;
	centre_y = (area.y1 + area.y2) / 2;
	for (int i = -1; i <= 1; ++i)
		draw_rect(layer, i ? theme->accent : theme->muted,
			  i ? LV_OPA_COVER : LV_OPA_60,
			  centre_x + i * gap - radius, centre_y - radius,
			  radius * 2 + 1, radius * 2 + 1, LV_RADIUS_CIRCLE);
}

/* ----- Layout ----- */

static void layout_labels(struct radio_app *app, const struct rect *dial)
{
	const struct fplinux_ui_metrics *metrics = fplinux_ui_metrics(app->ui);
	const struct fplinux_ui_theme *theme = fplinux_ui_theme(app->ui);
	static const double majors[] = { 87.5, 93.0, 98.0, 103.0, 108.0 };
	struct {
		int x, width;
	} positions[5];
	bool visible[5] = { true, true, true, true, true };
	int gap = max_int(2, metrics->gap_small);

	for (size_t i = 0; i < 5; ++i) {
		lv_point_t size;
		int decimals = i == 0 ? 1 : 0;

		format_frequency(app, (unsigned int)(majors[i] * 10.0 + 0.5),
				 decimals, app->major_text[i],
				 sizeof(app->major_text[i]));
		lv_text_get_size(&size, app->major_text[i], theme->font, 0, 0,
				 LV_COORD_MAX, LV_TEXT_FLAG_NONE);
		positions[i].width = size.x;
		positions[i].x =
			(int)(1 + needle_inset(dial->height) +
			      (majors[i] - 87.5) / 20.5 *
				      (dial->width - 3 -
				       2 * needle_inset(dial->height)) +
			      0.5) -
			size.x / 2;
		if (i == 0)
			positions[i].x = 2;
		else if (i == 4)
			positions[i].x = dial->width - size.x - 2;
	}
	for (int round = 0; round < 2; ++round) {
		for (size_t i = 1; i < 5; ++i) {
			size_t previous = i - 1;

			if (!visible[i] || !visible[previous])
				continue;
			while (!visible[previous])
				--previous;
			if (positions[previous].x + positions[previous].width +
				    gap <=
			    positions[i].x)
				continue;
			if (round == 0) {
				visible[1] = false;
				visible[3] = false;
			} else {
				visible[2] = false;
			}
			break;
		}
	}
	for (size_t i = 0; i < 5; ++i) {
		lv_obj_t *label = app->major_labels[i];
		int border = lv_obj_get_style_border_width(app->dial, 0);

		if (!visible[i]) {
			lv_obj_set_hidden(label, true);
			continue;
		}
		lv_obj_set_hidden(label, false);
		lv_label_set_text(label, app->major_text[i]);
		lv_obj_set_pos(label, positions[i].x - border, 1);
		lv_obj_set_size(label, positions[i].width,
				lv_font_get_line_height(theme->font));
	}
}

static void place_button(struct radio_app *app, int index,
			 const struct rect *rect)
{
	lv_obj_set_pos(app->buttons[index], rect->x, rect->y);
	lv_obj_set_size(app->buttons[index], rect->width, rect->height);
}

static void layout_buttons(struct radio_app *app, int x, int y, int width,
			   int height, int gap)
{
	int side = (width - 2 * gap) * 28 / 100;
	int centre = width - 2 * side - 2 * gap;
	struct rect previous = { x, y, side, height };
	struct rect middle = { x + side + gap, y, centre, height };
	struct rect next = { x + side + gap + centre + gap, y, side, height };

	place_button(app, 0, &previous);
	place_button(app, 1, &middle);
	place_button(app, 2, &next);
	lv_obj_set_pos(app->centre_text, 0, 0);
	lv_obj_set_size(app->centre_text, middle.width, middle.height);
}

static void layout(struct radio_app *app)
{
	const struct fplinux_ui_metrics *metrics = fplinux_ui_metrics(app->ui);
	const struct fplinux_ui_theme *theme = fplinux_ui_theme(app->ui);
	int width, height;
	int margin = metrics->margin;
	int gap = max_int(2, metrics->gap_small);
	int clock_height = lv_font_get_line_height(theme->font_clock);
	int title_height = lv_font_get_line_height(theme->font_large);
	int detail_height = lv_font_get_line_height(theme->font);
	int dial_height, button_height;
	int headline_y;
	struct rect dial;
	struct rect value;

	fplinux_ui_screen_get_content_size(app->screen, &width, &height);
	app->wide = width >= 240 && width > height;
	dial_height = min_int(height * 30 / 100, height <= 160 ? 40 : 54);
	dial_height = min_int(max_int(dial_height, 22), height / 2);
	button_height = min_int(max_int(height / 5, 18), 39);
	if (app->wide)
		button_height = 46;

	dial = (struct rect){ margin, app->wide ? height * 18 / 100 : 0,
			      width - 2 * margin, dial_height };
	lv_obj_set_pos(app->dial, dial.x, dial.y);
	lv_obj_set_size(app->dial, dial.width, dial.height);
	layout_labels(app, &dial);

	if (app->wide) {
		int row_height = button_height;
		int row_y = height - row_height - max_int(3, gap);
		int buttons_width =
			min_int(width - 2 * margin, 3 * 50 + 2 * gap);
		int buttons_x = width - margin - buttons_width;

		if (row_y < dial.y + dial.height + gap) {
			app->wide = false;
		} else {
			int block_width = buttons_x - margin -
					  max_int(gap, metrics->spacing);

			value = (struct rect){ margin, row_y, block_width,
					       row_height };
			layout_buttons(app, buttons_x, row_y, buttons_width,
				       row_height, gap);
			lv_obj_set_pos(app->detail_label, margin,
				       row_y + clock_height);
			lv_obj_set_size(app->detail_label, block_width,
					detail_height);
			app->detail_room = row_height - clock_height >=
					   detail_height;
			headline_y =
				dial.y + dial.height +
				max_int(0, (row_y - (dial.y + dial.height) -
					    title_height) /
						   2);
		}
	}
	if (!app->wide) {
		int buttons_top = height - button_height;
		int value_start = dial.y + dial.height + gap;
		int available = max_int(0, buttons_top - value_start);
		int value_height = min_int(clock_height, available);
		bool detail_fits = available - value_height >=
				   gap + detail_height;
		int block_height =
			value_height + (detail_fits ? gap + detail_height : 0);
		int value_top = value_start +
				max_int(0, (available - block_height) / 2);

		value = (struct rect){ margin, value_top, width - 2 * margin,
				       value_height };
		layout_buttons(app, margin, buttons_top, width - 2 * margin,
			       button_height, gap);
		lv_obj_set_pos(app->detail_label, margin,
			       value_top + value_height +
				       (detail_fits ? gap : 0));
		lv_obj_set_size(app->detail_label, width - 2 * margin,
				detail_fits ? detail_height : 0);
		app->detail_room = detail_fits;
		headline_y =
			value.y + max_int(0, (value.height - title_height) / 2);
	}
	lv_obj_set_pos(app->headline_label, app->wide ? margin : value.x,
		       headline_y);
	lv_obj_set_size(app->headline_label,
			app->wide ? width - 2 * margin : value.width,
			title_height);
	/* The frequency and unit form one measured, centred group. */
	{
		lv_point_t unit_size, number_size;
		const char *number = lv_label_get_text(app->frequency_label);
		int unit_width, number_width, group_width, group_x;
		int frequency_y = value.y;

		lv_text_get_size(&unit_size, _("MHz"), theme->font, 0, 0,
				 LV_COORD_MAX, LV_TEXT_FLAG_NONE);
		unit_width = unit_size.x;
		lv_text_get_size(&number_size, number, theme->font_clock, 0, 0,
				 LV_COORD_MAX, LV_TEXT_FLAG_NONE);
		number_width = number_size.x;
		if (!number_width)
			number_width =
				max_int(0, value.width - unit_width - gap);
		if (number_width + gap + unit_width > value.width)
			number_width =
				max_int(0, value.width - unit_width - gap);
		group_width = number_width + gap + unit_width;
		if (app->wide || group_width > value.width)
			group_x = value.x;
		else
			group_x = value.x + (value.width - group_width) / 2;
		lv_obj_set_style_text_align(app->frequency_label,
					    LV_TEXT_ALIGN_LEFT, 0);
		lv_obj_set_pos(app->frequency_label, group_x, frequency_y);
		lv_obj_set_size(app->frequency_label, number_width,
				clock_height);
		lv_obj_set_pos(app->unit_label, group_x + number_width + gap,
			       frequency_y + clock_height - detail_height);
		lv_obj_set_size(app->unit_label, unit_width, detail_height);
	}
	{
		int centre_x = lv_obj_get_x(app->buttons[1]);
		int centre_y = lv_obj_get_y(app->buttons[1]);
		int centre_w = lv_obj_get_width(app->buttons[1]);
		int centre_h = lv_obj_get_height(app->buttons[1]);
		int indicator_w = min_int(centre_w / 2, 24);
		int indicator_h = max_int(6, detail_height / 2);

		lv_obj_set_size(app->indicator, indicator_w, indicator_h);
		lv_obj_set_pos(app->indicator,
			       centre_x + (centre_w - indicator_w) / 2,
			       centre_y + (centre_h - indicator_h) / 2);
	}
	app->left_enabled = !request_pending(app) &&
			    arrow_available(app, false);
	app->right_enabled = !request_pending(app) &&
			     arrow_available(app, true);
	app->centre_enabled = !request_pending(app);
	lv_obj_set_hidden(app->centre_text,
			  app->frequency != 0 || request_pending(app));
}

static void style_button(struct radio_app *app, int index, bool enabled,
			 bool accent)
{
	const struct fplinux_ui_theme *theme = fplinux_ui_theme(app->ui);
	lv_obj_t *button = app->buttons[index];
	bool coloured = accent && enabled;

	lv_obj_set_style_bg_color(button, coloured ? theme->accent : theme->bar,
				  0);
	lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(
		button,
		enabled ? (accent ? theme->accent : theme->control_border) :
			  theme->disabled,
		0);
	lv_obj_set_style_border_width(button, 1, 0);
	lv_obj_set_style_radius(button, 3, 0);
	lv_obj_set_style_pad_all(button, 0, 0);
	lv_obj_set_style_text_color(
		button, coloured ? theme->accent_text : theme->foreground, 0);
}

static void update_header(struct radio_app *app)
{
	const char *full = "";
	const char *compact = "";
	bool notice_header = false;

	if (!app->detail_room && app->frequency && app->notice &&
	    app->notice[0]) {
		if (!strcmp(app->notice, _("Radio busy"))) {
			full = app->notice;
			compact = _("Busy");
			notice_header = true;
		} else if (!strcmp(app->notice, _("Radio unavailable"))) {
			full = app->notice;
			compact = _("No radio");
			notice_header = true;
		} else if (!strcmp(app->notice, _("Radio error")) ||
			   !strcmp(app->notice, _("Cannot save stations"))) {
			full = app->notice;
			compact = _("Error");
			notice_header = true;
		} else if (!strcmp(app->notice, _("Cancelled"))) {
			full = app->notice;
			compact = _("Cancelled");
			notice_header = true;
		} else if (!strcmp(app->notice, _("No stations")) ||
			   !strcmp(app->notice, _("No stations; list kept"))) {
			full = app->notice;
			compact = _("No stations");
			notice_header = true;
		}
	}
	if (notice_header) {
		fplinux_ui_screen_set_header_status(app->screen, full, compact);
		return;
	}
	if (searching(app)) {
		if (app->cancelling) {
			full = _("Cancelling...");
			compact = _("Cancelling");
		} else {
			full = _("Searching stations...");
			compact = _("Search");
		}
	} else if (request_pending(app)) {
		full = _("Tuning...");
		compact = _("Tune");
	} else if (app->state == RADIO_PLAYING) {
		full = _("Playing");
		compact = _("Playing");
	} else if (app->frequency) {
		full = _("Stopped");
		compact = _("Stop");
	}
	fplinux_ui_screen_set_header_status(app->screen, full, compact);
}

static void update_text(struct radio_app *app)
{
	bool busy = request_pending(app);
	bool seek = searching(app);
	bool show_frequency = app->frequency && !seek;
	char number[24] = "";
	const char *headline = NULL;
	const char *detail = NULL;
	const char *name = station_name(app);

	if (show_frequency) {
		format_frequency(app, app->frequency, 1, number,
				 sizeof(number));
		lv_label_set_text(app->frequency_label, number);
		lv_obj_set_hidden(app->frequency_label, false);
		lv_obj_set_hidden(app->unit_label, false);
		lv_obj_set_hidden(app->headline_label, true);
		if (busy)
			detail = _("Tuning...");
		else if (app->notice && app->notice[0])
			detail = app->notice;
		else if (*name)
			detail = name;
		else if (app->message && strcmp(app->message, _("Playing")) &&
			 strcmp(app->message, _("Stopped")))
			detail = app->message;
	} else {
		lv_obj_set_hidden(app->frequency_label, true);
		lv_obj_set_hidden(app->unit_label, true);
		lv_obj_set_hidden(app->headline_label, false);
		if (busy)
			headline =
				seek ? (app->cancelling ?
						_("Cancelling...") :
						(fplinux_ui_width(app->ui) <
								 160 ?
							 _("Searching...") :
							 _("Searching stations..."))) :
				       _("Tuning...");
		else
			headline = app->message && app->message[0] ?
					   app->message :
					   _("No stations");
		lv_label_set_text(app->headline_label, headline);
		if (busy)
			detail = NULL;
		else if (!app->frequency && app->message &&
			 !strcmp(app->message, _("Cannot load stations")))
			detail = NULL;
		else
			detail = _("Enter a frequency");
	}
	if (detail && detail[0] && app->detail_room) {
		lv_label_set_text(app->detail_label, detail);
		lv_obj_set_hidden(app->detail_label, false);
	} else {
		lv_obj_set_hidden(app->detail_label, true);
	}
	lv_obj_set_hidden(app->indicator, !busy);
	lv_obj_set_hidden(app->centre_text, app->frequency != 0 || busy);
}

static void update_screen(struct radio_app *app)
{
	struct fplinux_ui_command play = {
		.id = CMD_PLAY,
		.type = FPLINUX_UI_COMMAND_OK,
		.label = "",
	};
	struct fplinux_ui_command back = {
		.id = CMD_BACK,
		.type = FPLINUX_UI_COMMAND_EXIT,
	};
	struct fplinux_ui_command cancel = {
		.id = CMD_CANCEL,
		.type = FPLINUX_UI_COMMAND_CANCEL,
		.label = _("Cancel"),
	};
	struct fplinux_ui_command frequency = {
		.id = CMD_ENTER,
		.type = FPLINUX_UI_COMMAND_SCREEN,
		.label = _("Frequency"),
	};
	struct fplinux_ui_command stations = {
		.id = CMD_STATIONS,
		.type = FPLINUX_UI_COMMAND_SCREEN,
		.label = _("Stations"),
	};
	struct fplinux_ui_command scan = {
		.id = CMD_SCAN,
		.type = FPLINUX_UI_COMMAND_SCREEN,
		.label = _("Search"),
	};
	struct fplinux_ui_command save = {
		.id = CMD_SAVE,
		.type = FPLINUX_UI_COMMAND_SCREEN,
		.label = _("Save"),
	};
	struct fplinux_ui_command arrows = {
		.id = CMD_ARROWS,
		.type = FPLINUX_UI_COMMAND_SCREEN,
		.label = app->stations.arrows == FM_ARROWS_STATIONS ?
				 _("Arrows: stations") :
				 _("Arrows: frequency"),
	};
	struct fplinux_ui_command help = {
		.id = CMD_HELP,
		.type = FPLINUX_UI_COMMAND_HELP,
		.label = _("Help"),
	};
	bool busy = request_pending(app);

	update_text(app);
	update_header(app);
	layout(app);
	update_text(app);
	update_header(app);
	/* The dial's custom draw owns the needle; repaint it on state changes. */
	lv_obj_invalidate(app->dial);

	style_button(app, 0, app->left_enabled, false);
	style_button(app, 1, app->centre_enabled, true);
	style_button(app, 2, app->right_enabled, false);

	/*
	 * Replace commands by id instead of clearing the whole set. The runtime
	 * keeps an Options entry by id, so a same-id update preserves the
	 * origin's return focus across a child screen.
	 */
	if (busy) {
		fplinux_ui_screen_remove_command(app->screen, CMD_PLAY);
		fplinux_ui_screen_remove_command(app->screen, CMD_BACK);
		fplinux_ui_screen_remove_command(app->screen, CMD_ENTER);
		fplinux_ui_screen_remove_command(app->screen, CMD_STATIONS);
		fplinux_ui_screen_remove_command(app->screen, CMD_SCAN);
		fplinux_ui_screen_remove_command(app->screen, CMD_SAVE);
		fplinux_ui_screen_remove_command(app->screen, CMD_ARROWS);
		fplinux_ui_screen_remove_command(app->screen, CMD_HELP);
		if (!app->cancelling)
			fplinux_ui_screen_add_command(app->screen, &cancel);
		else
			fplinux_ui_screen_remove_command(app->screen,
							 CMD_CANCEL);
		return;
	}
	fplinux_ui_screen_remove_command(app->screen, CMD_CANCEL);
	fplinux_ui_screen_add_command(app->screen, &play);
	fplinux_ui_screen_add_command(app->screen, &back);
	if (!app->frequency) {
		fplinux_ui_screen_remove_command(app->screen, CMD_STATIONS);
		fplinux_ui_screen_remove_command(app->screen, CMD_SCAN);
		fplinux_ui_screen_remove_command(app->screen, CMD_SAVE);
		fplinux_ui_screen_remove_command(app->screen, CMD_ARROWS);
		fplinux_ui_screen_remove_command(app->screen, CMD_HELP);
		frequency.direct = true;
		fplinux_ui_screen_add_command(app->screen, &frequency);
		return;
	}
	frequency.direct = false;
	if (!app->stations.count) {
		frequency.priority = 1;
		scan.priority = 2;
		stations.priority = 3;
		save.priority = 4;
		arrows.priority = 5;
		help.priority = 6;
	} else {
		stations.priority = 1;
		frequency.priority = 2;
		scan.priority = 3;
		save.priority = 4;
		arrows.priority = 5;
		help.priority = 6;
	}
	fplinux_ui_screen_add_command(app->screen, &stations);
	fplinux_ui_screen_add_command(app->screen, &frequency);
	fplinux_ui_screen_add_command(app->screen, &scan);
	fplinux_ui_screen_add_command(app->screen, &save);
	fplinux_ui_screen_add_command(app->screen, &arrows);
	fplinux_ui_screen_add_command(app->screen, &help);
}

/* ----- Radio protocol ----- */

static void fail_radio(struct radio_app *app, int error)
{
	bool restore = app->previous_playing &&
		       app->request == FPLINUX_AUDIO_RADIO_SCAN;
	unsigned int previous = app->previous_frequency;

	release_radio(app);
	app->previous_playing = false;
	app->message = error_message(error);
	app->notice = app->frequency ? app->message : NULL;
	if (restore) {
		app->frequency = previous;
		app->requested_frequency = previous;
		app->previous_playing = false;
		app->notice = app->message;
		start_request(app, FPLINUX_AUDIO_RADIO_PLAY);
		return;
	}
	update_screen(app);
}

static void radio_ready(struct fplinux_ui *ui, int fd, short events,
			void *context);

static bool watch_radio(struct radio_app *app, short events)
{
	if (fplinux_ui_watch_fd(app->ui, app->fd, events, radio_ready, app))
		return true;
	fail_radio(app, errno);
	return false;
}

static void send_request(struct radio_app *app)
{
	struct fplinux_audio_radio request = { .type = app->request };

	if (app->request == FPLINUX_AUDIO_RADIO_PLAY)
		request.frequency = app->requested_frequency;
	if (fplinux_audio_radio_send(app->fd, &request) < 0) {
		if (errno == EINTR || errno == EAGAIN) {
			app->state = RADIO_SENDING;
			watch_radio(app, POLLOUT);
		} else {
			fail_radio(app, errno);
		}
		return;
	}
	app->state = RADIO_WAITING;
	watch_radio(app, POLLIN);
}

static void send_cancel(struct radio_app *app)
{
	struct fplinux_audio_radio cancel = {
		.type = FPLINUX_AUDIO_RADIO_CANCEL,
	};

	if (fplinux_audio_radio_send(app->fd, &cancel) < 0) {
		if (errno == EINTR || errno == EAGAIN) {
			app->cancel_pending = true;
			watch_radio(app, POLLIN | POLLOUT);
		} else {
			bool restore = app->previous_playing;
			unsigned int previous = app->previous_frequency;

			release_radio(app);
			app->previous_playing = false;
			app->message = _("Cancelled");
			app->notice = app->frequency ? app->message : NULL;
			if (restore) {
				app->frequency = previous;
				app->requested_frequency = previous;
				start_request(app, FPLINUX_AUDIO_RADIO_PLAY);
			} else {
				update_screen(app);
			}
		}
		return;
	}
	app->cancel_pending = false;
	watch_radio(app, POLLIN);
}

static void cancel_search(struct radio_app *app)
{
	if (app->cancelling)
		return;
	app->cancelling = true;
	app->message = _("Cancelling...");
	update_screen(app);
	if (app->state == RADIO_WAITING) {
		send_cancel(app);
		return;
	}
	/* An unsent search has not changed an existing playing lease. */
	if (app->previous_playing && app->state == RADIO_SENDING) {
		app->state = RADIO_PLAYING;
		app->message = _("Playing");
		app->notice = NULL;
		watch_radio(app, POLLIN);
		update_screen(app);
		return;
	}
	release_radio(app);
	app->previous_playing = false;
	app->message = _("Cancelled");
	app->notice = NULL;
	update_screen(app);
}

static void cancel_tune(struct radio_app *app)
{
	bool restore = app->tune_previous_playing;
	unsigned int previous = app->tune_previous_frequency;

	release_radio(app);
	app->tune_previous_playing = false;
	app->message = _("Cancelled");
	app->notice = app->frequency ? app->message : NULL;
	if (restore) {
		app->frequency = previous;
		app->requested_frequency = previous;
		start_request(app, FPLINUX_AUDIO_RADIO_PLAY);
		return;
	}
	if (!previous)
		app->frequency = 0;
	else
		app->frequency = previous;
	app->requested_frequency = app->frequency;
	update_screen(app);
}

static void search_finished(struct radio_app *app,
			    const struct fplinux_audio_radio *reply, int error)
{
	enum fplinux_audio_radio_type request = app->request;
	bool cancelled = app->cancelling;
	bool restore = app->previous_playing;
	bool published = true;
	struct fplinux_storage_result storage = {
		.state = FPLINUX_STORAGE_DURABLE,
	};
	const char *outcome = NULL;
	unsigned int selected = app->previous_frequency;
	size_t found_first = SIZE_MAX;

	if (!cancelled && request == FPLINUX_AUDIO_RADIO_SCAN) {
		if (reply && reply->type == FPLINUX_AUDIO_RADIO_SCANNED) {
			error = reply->scanned.error;
			if (!error && reply->scanned.count) {
				struct fm_stations candidate = app->stations;

				for (unsigned int i = 0;
				     i < reply->scanned.count; ++i) {
					unsigned int value =
						reply->scanned.frequencies[i];

					if (found_first == SIZE_MAX ||
					    value < reply->scanned.frequencies
							    [found_first])
						found_first = i;
				}
				fm_stations_replace_scan(
					&candidate, reply->scanned.frequencies,
					reply->scanned.count);
				storage = publish_stations(app, &candidate);
				if (storage.state ==
				    FPLINUX_STORAGE_UNPUBLISHED) {
					published = false;
					outcome = _("Cannot save stations");
				} else {
					selected =
						reply->scanned
							.frequencies[found_first];
					outcome = _("Stations found");
				}
			} else if (!error) {
				outcome = app->stations.count ?
						  _("No stations; list kept") :
						  _("No stations");
			} else if (error == ECANCELED) {
				outcome = _("Cancelled");
				cancelled = true;
			} else {
				outcome = error_message(error);
			}
		} else if (reply && reply->type == FPLINUX_AUDIO_RADIO_ERROR) {
			error = reply->error;
			outcome = error_message(error);
		} else {
			outcome = error_message(error ? error : EPROTO);
		}
	}
	if (cancelled)
		outcome = _("Cancelled");
	if (!outcome)
		outcome = _("No stations");

	release_radio(app);
	app->cancel_pending = false;
	app->cancelling = false;
	app->previous_playing = false;
	app->message = outcome;
	if (app->frequency)
		app->notice = outcome;
	else
		app->notice = NULL;

	bool auto_play = published && request == FPLINUX_AUDIO_RADIO_SCAN &&
			 !cancelled && !error && found_first != SIZE_MAX &&
			 app->previous_frequency == 0 && app->visible &&
			 fplinux_ui_lifecycle(app->ui) ==
				 FPLINUX_UI_FOREGROUND &&
			 fplinux_ui_current(app->ui) == app->screen;

	if (storage.state != FPLINUX_STORAGE_DURABLE)
		show_storage_error(app, storage);
	if (auto_play) {
		app->notice = NULL;
		play_frequency(app, selected);
		return;
	}
	if (restore && app->previous_frequency) {
		app->frequency = app->previous_frequency;
		app->requested_frequency = app->frequency;
		start_request(app, FPLINUX_AUDIO_RADIO_PLAY);
	} else if (!app->frequency && published && found_first != SIZE_MAX)
		app->frequency = selected;
	update_screen(app);
}

static void radio_ready(struct fplinux_ui *ui, int fd, short events,
			void *context)
{
	struct radio_app *app = context;
	struct fplinux_audio_radio reply;
	int result;

	(void)ui;
	if (app->state == RADIO_CONNECTING && (events & POLLOUT)) {
		int error = 0;
		socklen_t size = sizeof(error);

		if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) < 0)
			error = errno;
		if (error) {
			fail_radio(app, error);
			return;
		}
		app->state = RADIO_SENDING;
	}
	if (app->state == RADIO_SENDING && (events & POLLOUT)) {
		send_request(app);
		return;
	}
	if (events & POLLIN) {
		result = fplinux_audio_radio_receive(
			fd, FPLINUX_AUDIO_RADIO_REPLY, &reply);
		if (result < 0 && (errno == EAGAIN || errno == EINTR))
			return;
		if (result <= 0) {
			int error = result ? errno : EPIPE;

			if (searching(app))
				search_finished(app, NULL, error);
			else
				fail_radio(app, error);
			return;
		}
		if (searching(app)) {
			if (reply.type == FPLINUX_AUDIO_RADIO_ERROR)
				search_finished(app, NULL, reply.error);
			else if (reply.type == FPLINUX_AUDIO_RADIO_SCANNED)
				search_finished(app, &reply, 0);
			else
				search_finished(app, NULL, EPROTO);
		} else if (app->state == RADIO_WAITING &&
			   reply.type == FPLINUX_AUDIO_RADIO_READY) {
			struct fplinux_storage_result saved;

			app->state = RADIO_PLAYING;
			app->frequency = app->requested_frequency;
			app->stations.last_frequency = app->frequency;
			app->message = _("Playing");
			saved = fm_stations_save(&app->stations);
			update_screen(app);
			if (saved.state != FPLINUX_STORAGE_DURABLE)
				show_storage_error(app, saved);
		} else {
			fail_radio(app,
				   reply.type == FPLINUX_AUDIO_RADIO_ERROR ?
					   reply.error :
					   EPROTO);
		}
		return;
	}
	if (app->cancel_pending && (events & POLLOUT)) {
		send_cancel(app);
		return;
	}
	if (events & (POLLERR | POLLHUP | POLLNVAL)) {
		if (searching(app))
			search_finished(app, NULL, EPIPE);
		else
			fail_radio(app, EPIPE);
	}
}

static void start_request(struct radio_app *app,
			  enum fplinux_audio_radio_type request)
{
	struct sockaddr_un address = {
		.sun_family = AF_UNIX,
		.sun_path = FPLINUX_AUDIO_RADIO_SOCKET,
	};
	int result;

	if (app->state != RADIO_PLAYING)
		app->suppressed_horizontal |= app->held_horizontal;
	app->request = request;
	app->cancelling = false;
	app->cancel_pending = false;
	if (app->state == RADIO_PLAYING) {
		app->state = RADIO_SENDING;
		if (!watch_radio(app, POLLOUT))
			return;
	} else {
		app->fd = socket(AF_UNIX,
				 SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK,
				 0);
		if (app->fd < 0) {
			fail_radio(app, errno);
			return;
		}
		result = connect(app->fd, (struct sockaddr *)&address,
				 sizeof(address));
		if (result < 0 && errno != EINPROGRESS) {
			fail_radio(app, errno);
			return;
		}
		app->state = result < 0 ? RADIO_CONNECTING : RADIO_SENDING;
		if (!watch_radio(app, POLLOUT))
			return;
	}
	app->message = request == FPLINUX_AUDIO_RADIO_SCAN ?
			       _("Searching stations...") :
			       _("Tuning...");
	update_screen(app);
}

static void begin_scan(struct radio_app *app)
{
	if (app->state != RADIO_IDLE && app->state != RADIO_PLAYING)
		return;
	if (!app->stations.first_scan_attempted) {
		struct fm_stations candidate = app->stations;

		candidate.first_scan_attempted = true;
		if (fm_stations_save(&candidate).state !=
		    FPLINUX_STORAGE_UNPUBLISHED)
			app->stations = candidate;
		else
			app->stations.first_scan_attempted = true;
	}
	app->previous_playing = app->state == RADIO_PLAYING;
	app->previous_frequency = app->frequency;
	app->notice = NULL;
	app->cancelling = false;
	app->cancel_pending = false;
	app->tune_previous_playing = false;
	start_request(app, FPLINUX_AUDIO_RADIO_SCAN);
}

static void play_frequency(struct radio_app *app, unsigned int frequency)
{
	if (app->state != RADIO_IDLE && app->state != RADIO_PLAYING)
		return;
	app->tune_previous_playing = app->state == RADIO_PLAYING;
	app->tune_previous_frequency = app->frequency;
	app->previous_playing = false;
	app->notice = NULL;
	app->frequency = frequency;
	app->requested_frequency = frequency;
	start_request(app, FPLINUX_AUDIO_RADIO_PLAY);
}

/* ----- Lists and forms ----- */

static bool station_row(struct fplinux_ui *ui, struct fplinux_ui_screen *screen,
			size_t index, struct fplinux_ui_virtual_row *row,
			void *context)
{
	struct radio_app *app = context;
	const struct fm_station *station;

	(void)ui;
	(void)screen;
	if (index >= app->stations.count)
		return false;
	station = &app->stations.items[index];
	format_frequency(app, station->frequency, 1, app->row_text,
			 sizeof(app->row_text));
	if (station->name[0]) {
		snprintf(app->row_detail, sizeof(app->row_detail), _("%s MHz"),
			 app->row_text);
		row->text = station->name;
		row->detail = app->row_detail;
	} else {
		snprintf(app->row_detail, sizeof(app->row_detail), _("%s MHz"),
			 app->row_text);
		row->text = app->row_detail;
	}
	return true;
}

static void empty_stations_command(struct fplinux_ui *ui,
				   struct fplinux_ui_screen *screen,
				   int command, void *context)
{
	(void)screen;
	(void)context;
	if (command == CMD_BACK)
		fplinux_ui_go_back(ui);
}

static void show_empty_stations(struct radio_app *app)
{
	const struct fplinux_ui_command back = {
		.id = CMD_BACK,
		.type = FPLINUX_UI_COMMAND_BACK,
	};
	struct fplinux_ui_screen *form;
	size_t text;

	form = fplinux_ui_form_new(app->ui, _("Stations"));
	if (!form)
		goto fail;
	text = fplinux_ui_form_append_string(form, NULL, _("No stations"));
	if (text == SIZE_MAX || !fplinux_ui_screen_add_command(form, &back) ||
	    !fplinux_ui_navigate(app->ui, form))
		goto fail;
	fplinux_ui_screen_set_listener(form, empty_stations_command, NULL, app);
	return;
fail:
	app->message = _("Cannot show stations");
	update_screen(app);
}

static void list_command(struct fplinux_ui *ui,
			 struct fplinux_ui_screen *screen, int command,
			 void *context)
{
	struct radio_app *app = context;
	size_t selected = fplinux_ui_list_get_focused(screen);
	unsigned int frequency;

	if (command == CMD_REMOVE) {
		if (selected < app->stations.count)
			confirm_remove(app, selected);
		return;
	}
	if (command == CMD_RENAME) {
		if (selected < app->stations.count)
			rename_station(app, selected);
		return;
	}
	if (command != FPLINUX_UI_SELECT_COMMAND) {
		app->station_list = NULL;
		fplinux_ui_go_back(ui);
		return;
	}
	if (selected >= app->stations.count)
		return;
	frequency = app->stations.items[selected].frequency;
	app->station_list = NULL;
	fplinux_ui_pop_to(ui, app->screen);
	play_frequency(app, frequency);
}

static void show_stations(struct radio_app *app)
{
	const struct fplinux_ui_command back = {
		.id = CMD_BACK,
		.type = FPLINUX_UI_COMMAND_BACK,
	};
	const struct fplinux_ui_command remove = {
		.id = CMD_REMOVE,
		.type = FPLINUX_UI_COMMAND_SCREEN,
		.label = _("Remove"),
		.priority = 1,
	};
	const struct fplinux_ui_command rename = {
		.id = CMD_RENAME,
		.type = FPLINUX_UI_COMMAND_SCREEN,
		.label = _("Rename"),
		.priority = 2,
	};
	struct fplinux_ui_screen *screen;
	size_t focused;

	if (!app->stations.count) {
		show_empty_stations(app);
		return;
	}
	screen = fplinux_ui_list_new_virtual(app->ui, _("Stations"),
					     FPLINUX_UI_LIST_IMPLICIT,
					     app->stations.count, station_row,
					     app);
	if (!screen)
		goto fail;
	focused = fm_stations_find(&app->stations, app->frequency);
	fplinux_ui_list_set_focused(screen, focused == SIZE_MAX ? 0 : focused);
	fplinux_ui_list_set_select_label(screen, _("Listen"));
	fplinux_ui_screen_set_listener(screen, list_command, NULL, app);
	if (!fplinux_ui_screen_add_command(screen, &back) ||
	    !fplinux_ui_screen_add_command(screen, &remove) ||
	    !fplinux_ui_screen_add_command(screen, &rename) ||
	    !fplinux_ui_navigate(app->ui, screen))
		goto fail;
	app->station_list = screen;
	return;
fail:
	app->message = _("Cannot show stations");
	update_screen(app);
}

static void remove_command(struct fplinux_ui *ui,
			   struct fplinux_ui_screen *screen, int command,
			   void *context)
{
	struct radio_app *app = context;
	struct fm_stations candidate;
	struct fplinux_storage_result result;

	(void)ui;
	(void)screen;
	if (command != CMD_CONFIRM_REMOVE)
		return;
	if (app->remove_index >= app->stations.count)
		return;
	candidate = app->stations;
	if (!fm_stations_remove(&candidate, app->remove_index))
		return;
	result = publish_stations(app, &candidate);
	if (result.state == FPLINUX_STORAGE_UNPUBLISHED) {
		show_storage_error(app, result);
		return;
	}
	if (app->station_list) {
		fplinux_ui_list_rows_deleted(app->station_list,
					     app->remove_index, 1);
		if (!app->stations.count)
			fplinux_ui_screen_set_title(app->station_list,
						    _("No stations"));
	}
	app->notice = _("Station removed");
	update_screen(app);
	show_storage_error(app, result);
}

static void confirm_remove(struct radio_app *app, size_t index)
{
	const struct fplinux_ui_command remove = {
		.id = CMD_CONFIRM_REMOVE,
		.type = FPLINUX_UI_COMMAND_OK,
		.label = _("Remove"),
	};
	const struct fplinux_ui_command back = {
		.id = CMD_BACK,
		.type = FPLINUX_UI_COMMAND_CANCEL,
	};
	struct fplinux_ui_screen *alert;
	char number[24], text[96];

	format_frequency(app, app->stations.items[index].frequency, 1, number,
			 sizeof(number));
	snprintf(text, sizeof(text), _("Remove %s MHz?"), number);
	app->remove_index = index;
	alert = fplinux_ui_alert_new(app->ui, FPLINUX_UI_ALERT_CONFIRMATION,
				     _("Remove station?"), text, 0);
	if (!alert || !fplinux_ui_screen_add_command(alert, &remove) ||
	    !fplinux_ui_screen_add_command(alert, &back) ||
	    !fplinux_ui_navigate(app->ui, alert)) {
		app->message = _("Cannot remove station");
	} else {
		fplinux_ui_screen_set_listener(alert, remove_command, NULL,
					       app);
	}
	update_screen(app);
}

static void rename_command(struct fplinux_ui *ui,
			   struct fplinux_ui_screen *screen, int command,
			   void *context)
{
	struct radio_app *app = context;
	const char *name;
	struct fm_stations candidate;
	struct fplinux_storage_result result;

	if (command != CMD_RENAME_SAVE) {
		fplinux_ui_go_back(ui);
		return;
	}
	if (app->rename_index >= app->stations.count)
		return;
	name = fplinux_ui_form_get_text(screen, 0);
	if (!name || strlen(name) >= FM_STATION_NAME_BYTES) {
		fplinux_ui_screen_set_title(screen, _("Name too long"));
		return;
	}
	candidate = app->stations;
	{
		struct fm_station *station =
			&candidate.items[app->rename_index];

		snprintf(station->name, sizeof(station->name), "%s", name);
		station->personal = true;
	}
	result = publish_stations(app, &candidate);
	if (result.state == FPLINUX_STORAGE_UNPUBLISHED) {
		show_storage_error(app, result);
		return;
	}
	if (app->station_list)
		fplinux_ui_list_invalidate(app->station_list, app->rename_index,
					   1);
	app->notice = _("Station renamed");
	update_screen(app);
	fplinux_ui_pop(ui);
	show_storage_error(app, result);
}

static void rename_station(struct radio_app *app, size_t index)
{
	const struct fplinux_ui_command save = {
		.id = CMD_RENAME_SAVE,
		.type = FPLINUX_UI_COMMAND_OK,
		.label = _("Save"),
	};
	const struct fplinux_ui_command back = {
		.id = CMD_BACK,
		.type = FPLINUX_UI_COMMAND_BACK,
	};
	struct fplinux_ui_screen *screen;

	if (index >= app->stations.count)
		return;
	screen = fplinux_ui_form_new(app->ui, _("Rename station"));
	if (!screen ||
	    fplinux_ui_form_append_text_field(
		    screen, _("Name"), app->stations.items[index].name, 20,
		    FPLINUX_UI_TEXT_ANY) == SIZE_MAX)
		goto fail;
	fplinux_ui_screen_set_listener(screen, rename_command, NULL, app);
	if (!fplinux_ui_screen_add_command(screen, &save) ||
	    !fplinux_ui_screen_add_command(screen, &back) ||
	    !fplinux_ui_navigate(app->ui, screen))
		goto fail;
	app->rename_index = index;
	return;
fail:
	app->message = _("Cannot rename station");
	update_screen(app);
}

static void enter_command(struct fplinux_ui *ui,
			  struct fplinux_ui_screen *screen, int command,
			  void *context)
{
	struct radio_app *app = context;
	const char *text;
	unsigned int whole = 0, fraction;

	if (command != CMD_LISTEN) {
		fplinux_ui_go_back(ui);
		return;
	}
	text = fplinux_ui_form_get_text(screen, 0);
	if (!text || !*text)
		goto invalid;
	while (*text >= '0' && *text <= '9') {
		whole = whole * 10U + (unsigned int)(*text++ - '0');
		if (whole > 108U)
			goto invalid;
	}
	fraction = whole * 10U;
	if (*text) {
		if (*text++ != '.' || *text < '0' || *text > '9' || text[1])
			goto invalid;
		fraction += (unsigned int)(*text - '0');
	}
	if (fraction < FPLINUX_AUDIO_FM_LOW_100KHZ ||
	    fraction > FPLINUX_AUDIO_FM_HIGH_100KHZ)
		goto invalid;
	fplinux_ui_pop_to(ui, app->screen);
	play_frequency(app, fraction);
	return;
invalid:
	fplinux_ui_screen_set_title(screen, _("Use 87.5 - 108.0"));
}

static void enter_frequency(struct radio_app *app)
{
	const struct fplinux_ui_command listen = {
		.id = CMD_LISTEN,
		.type = FPLINUX_UI_COMMAND_OK,
		.label = _("Listen"),
	};
	const struct fplinux_ui_command back = {
		.id = CMD_BACK,
		.type = FPLINUX_UI_COMMAND_BACK,
		.keep_right_on_clear = true,
	};
	struct fplinux_ui_screen *screen;
	char text[16] = "";

	if (app->frequency)
		snprintf(text, sizeof(text), "%u.%u", app->frequency / 10U,
			 app->frequency % 10U);
	screen = fplinux_ui_form_new(app->ui, _("Enter frequency"));
	if (!screen || fplinux_ui_form_append_text_field(
			       screen, _("MHz"), text, 5,
			       FPLINUX_UI_TEXT_DECIMAL) == SIZE_MAX)
		goto fail;
	fplinux_ui_screen_set_listener(screen, enter_command, NULL, app);
	if (!fplinux_ui_screen_add_command(screen, &listen) ||
	    !fplinux_ui_screen_add_command(screen, &back) ||
	    !fplinux_ui_navigate(app->ui, screen))
		goto fail;
	return;
fail:
	app->message = _("Cannot enter frequency");
	update_screen(app);
}

static void arrows_changed(struct fplinux_ui *ui,
			   struct fplinux_ui_screen *screen, size_t index,
			   void *context)
{
	struct radio_app *app = context;
	struct fm_stations candidate;
	struct fplinux_storage_result result;
	enum fm_arrow_mode mode = fplinux_ui_form_get_choice(screen, index) ==
						  1 ?
					  FM_ARROWS_FREQUENCY :
					  FM_ARROWS_STATIONS;

	if (mode == app->stations.arrows)
		return;
	candidate = app->stations;
	candidate.arrows = mode;
	result = publish_stations(app, &candidate);
	if (result.state == FPLINUX_STORAGE_UNPUBLISHED) {
		fplinux_ui_form_set_choice(
			screen, index,
			app->stations.arrows == FM_ARROWS_FREQUENCY ? 1 : 0);
		show_storage_error(app, result);
		return;
	}
	app->stations.arrows = mode;
	update_screen(app);
	fplinux_ui_pop_to(ui, app->screen);
	show_storage_error(app, result);
}

static void show_arrows(struct radio_app *app)
{
	const struct fplinux_ui_command back = {
		.id = CMD_BACK,
		.type = FPLINUX_UI_COMMAND_BACK,
	};
	const char *choices[] = { _("Stations"), _("Frequency") };
	struct fplinux_ui_screen *form;
	size_t item;

	form = fplinux_ui_form_new(app->ui, _("Arrows"));
	if (!form)
		goto fail;
	item = fplinux_ui_form_append_choice(
		form, _("Arrows"), FPLINUX_UI_CHOICE_POPUP, choices, 2);
	if (item == SIZE_MAX)
		goto fail;
	fplinux_ui_form_set_choice(
		form, item,
		app->stations.arrows == FM_ARROWS_FREQUENCY ? 1 : 0);
	fplinux_ui_screen_set_listener(form, NULL, arrows_changed, app);
	if (!fplinux_ui_screen_add_command(form, &back) ||
	    !fplinux_ui_navigate(app->ui, form))
		goto fail;
	return;
fail:
	app->message = _("Cannot change arrows");
	update_screen(app);
}

static void help_command(struct fplinux_ui *ui,
			 struct fplinux_ui_screen *screen, int command,
			 void *context)
{
	(void)screen;
	(void)context;
	if (command == CMD_BACK)
		fplinux_ui_go_back(ui);
}

static void show_help(struct radio_app *app)
{
	const struct fplinux_ui_command back = {
		.id = CMD_BACK,
		.type = FPLINUX_UI_COMMAND_BACK,
	};
	struct fplinux_ui_screen *box;
	const char *text = _(
		"Left and Right: the previous or next station. In Frequency "
		"mode they move by 0.1 MHz.\n\n"
		"Centre: listen to the selected frequency, or stop. Up and "
		"Down change the media volume.\n\n"
		"Options: stations, frequency, search, save, arrow mode "
		"and this help. In the frequency field, * enters the decimal "
		"separator.\n\n"
		"If reception is weak, a cable in the headphone socket can "
		"help on some phones. Available outputs depend on the phone.");

	box = fplinux_ui_text_box_new(app->ui, _("Help"), text, strlen(text));
	if (!box ||
	    !fplinux_ui_text_box_set_constraint(box,
						FPLINUX_UI_TEXT_UNEDITABLE) ||
	    !fplinux_ui_screen_add_command(box, &back) ||
	    !fplinux_ui_navigate(app->ui, box))
		goto fail;
	fplinux_ui_screen_set_listener(box, help_command, NULL, app);
	return;
fail:
	app->message = _("Cannot show help");
	update_screen(app);
}

static void save_station(struct radio_app *app)
{
	struct fm_stations candidate;
	struct fplinux_storage_result result;
	size_t index;

	if (!app->frequency) {
		app->notice = _("Choose a station");
		update_screen(app);
		return;
	}
	candidate = app->stations;
	index = fm_stations_find(&candidate, app->frequency);
	if (index != SIZE_MAX && candidate.items[index].personal) {
		app->notice = _("Already saved");
		update_screen(app);
		return;
	}
	if (index == SIZE_MAX &&
	    !fm_stations_insert(&candidate, app->frequency, NULL, true)) {
		app->notice = _("Stations full");
		update_screen(app);
		return;
	}
	if (index != SIZE_MAX)
		candidate.items[index].personal = true;
	result = publish_stations(app, &candidate);
	if (result.state == FPLINUX_STORAGE_UNPUBLISHED) {
		show_storage_error(app, result);
		return;
	}
	app->notice = _("Station saved");
	update_screen(app);
	show_storage_error(app, result);
}

static void command(struct fplinux_ui *ui, struct fplinux_ui_screen *screen,
		    int command_id, void *context)
{
	struct radio_app *app = context;

	(void)screen;
	if (request_pending(app)) {
		if (command_id == CMD_CANCEL) {
			if (searching(app))
				cancel_search(app);
			else
				cancel_tune(app);
		}
		return;
	}
	switch (command_id) {
	case CMD_BACK:
		release_radio(app);
		fplinux_ui_go_back(ui);
		break;
	case CMD_PLAY:
		if (app->state == RADIO_PLAYING) {
			release_radio(app);
			app->message = _("Stopped");
			app->notice = NULL;
			update_screen(app);
		} else if (app->frequency) {
			play_frequency(app, app->frequency);
		} else {
			begin_scan(app);
		}
		break;
	case CMD_SCAN:
		begin_scan(app);
		break;
	case CMD_STATIONS:
		show_stations(app);
		break;
	case CMD_SAVE:
		save_station(app);
		break;
	case CMD_ENTER:
		enter_frequency(app);
		break;
	case CMD_ARROWS:
		show_arrows(app);
		break;
	case CMD_HELP:
		show_help(app);
		break;
	}
}

static void key(struct fplinux_ui *ui, struct fplinux_ui_screen *screen,
		const struct fplinux_ui_key *key, void *context)
{
	struct radio_app *app = context;
	unsigned int direction;

	(void)screen;
	if (key->code == KEY_UP || key->code == KEY_DOWN) {
		if (key->pressed)
			fplinux_ui_audio_volume_step(
				ui, key->code == KEY_UP ? 1 : -1);
		return;
	}
	if (key->code != KEY_LEFT && key->code != KEY_RIGHT)
		return;
	direction = key->code == KEY_LEFT ? HORIZONTAL_LEFT : HORIZONTAL_RIGHT;
	if (key->pressed) {
		if (app->held_horizontal & direction)
			return;
		app->held_horizontal |= direction;
		if (request_pending(app)) {
			app->suppressed_horizontal |= direction;
			return;
		}
		step_station(app, key->code == KEY_RIGHT);
		return;
	}
	app->held_horizontal &= ~direction;
	app->suppressed_horizontal &= ~direction;
}

static void maybe_auto_scan(struct fplinux_ui *ui, struct radio_app *app)
{
	if (!app->auto_scan_pending || !app->visible || !app->screen ||
	    fplinux_ui_lifecycle(ui) != FPLINUX_UI_FOREGROUND)
		return;
	app->auto_scan_pending = false;
	begin_scan(app);
}

static void event(struct fplinux_ui *ui, const struct fplinux_ui_event *event,
		  void *context)
{
	struct radio_app *app = context;

	if (event->type == FPLINUX_UI_EVENT_CLOSE) {
		release_radio(app);
	} else if (event->type == FPLINUX_UI_EVENT_INPUT_CANCEL) {
		app->held_horizontal = 0;
		app->suppressed_horizontal = 0;
	} else if (event->type == FPLINUX_UI_EVENT_VISIBILITY) {
		app->visible = event->visible;
		maybe_auto_scan(ui, app);
	} else if (event->type == FPLINUX_UI_EVENT_LIFECYCLE) {
		maybe_auto_scan(ui, app);
	} else if (event->type == FPLINUX_UI_EVENT_RESIZE && app->screen) {
		update_screen(app);
	} else if (event->type == FPLINUX_UI_EVENT_ACTIVATION &&
		   event->activation == FPLINUX_UI_ACTIVATION_OPEN &&
		   app->screen) {
		fplinux_ui_pop_to(ui, app->screen);
		maybe_auto_scan(ui, app);
	}
}

static void canvas_active(struct fplinux_ui *ui,
			  struct fplinux_ui_screen *screen, bool active,
			  void *context)
{
	struct radio_app *app = context;

	(void)ui;
	(void)screen;
	if (!active) {
		app->held_horizontal = 0;
		app->suppressed_horizontal = 0;
	}
}

static lv_obj_t *make_button(lv_obj_t *parent)
{
	lv_obj_t *button = lv_obj_create(parent);

	lv_obj_remove_style_all(button);
	lv_obj_set_scrollable(button, false);
	lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(button, 1, 0);
	lv_obj_set_style_radius(button, 3, 0);
	lv_obj_set_style_pad_all(button, 0, 0);
	return button;
}

int main(int argc, char **argv)
{
	struct fplinux_cli cli = {
		.program = "fplinux-fm-radio",
		.description = "Listen to FM radio",
	};
	struct radio_app app = {
		.fd = -1,
	};
	const struct fplinux_ui_theme *theme;
	lv_obj_t *canvas;
	bool loaded;
	int result = fplinux_cli_parse(&cli, argc, argv);

	if (result != FPLINUX_CLI_READY)
		return result;
	loaded = fm_stations_open(&app.stations, APP_ID);
	app.frequency = app.stations.last_frequency;
	if (!app.frequency && app.stations.count)
		app.frequency = app.stations.items[0].frequency;
	if (loaded && !app.stations.count && !app.stations.last_frequency &&
	    !app.stations.first_scan_attempted)
		app.auto_scan_pending = true;
	app.ui = fplinux_ui_open(APP_ID, event, &app);
	if (!app.ui)
		goto fail_stations;
	app.message = !loaded	    ? _("Cannot load stations") :
		      app.frequency ? _("Stopped") :
				      _("No stations");
	theme = fplinux_ui_theme(app.ui);
	app.screen = fplinux_ui_canvas_new(app.ui, _("FM Radio"));
	if (!app.screen)
		goto fail;
	canvas = fplinux_ui_canvas_object(app.screen);
	app.dial = lv_obj_create(canvas);
	lv_obj_remove_style_all(app.dial);
	lv_obj_set_scrollable(app.dial, false);
	lv_obj_set_style_bg_color(app.dial, theme->bar, 0);
	lv_obj_set_style_bg_opa(app.dial, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(app.dial, 3, 0);
	lv_obj_set_style_border_color(app.dial, theme->border, 0);
	lv_obj_set_style_border_width(app.dial, 1, 0);
	lv_obj_set_style_pad_all(app.dial, 0, 0);
	lv_obj_add_event_cb(app.dial, dial_draw, LV_EVENT_DRAW_MAIN, &app);
	for (size_t i = 0; i < 5; ++i)
		app.major_labels[i] =
			make_label(app.dial, theme->font, theme->muted);
	app.frequency_label =
		make_label(canvas, theme->font_clock, theme->foreground);
	app.unit_label = make_label(canvas, theme->font, theme->muted);
	app.headline_label =
		make_label(canvas, theme->font_large, theme->foreground);
	app.detail_label = make_label(canvas, theme->font, theme->muted);
	for (int i = 0; i < 3; ++i) {
		app.buttons[i] = make_button(canvas);
		lv_obj_add_event_cb(app.buttons[i],
				    i == 0 ? previous_draw :
				    i == 2 ? next_draw :
					     centre_draw,
				    LV_EVENT_DRAW_MAIN, &app);
	}
	app.centre_text =
		make_label(app.buttons[1], theme->font, theme->accent_text);
	lv_label_set_text(app.centre_text, _("Search"));
	app.indicator = lv_obj_create(canvas);
	lv_obj_remove_style_all(app.indicator);
	lv_obj_set_scrollable(app.indicator, false);
	lv_obj_add_event_cb(app.indicator, indicator_draw, LV_EVENT_DRAW_MAIN,
			    &app);
	lv_label_set_text(app.unit_label, _("MHz"));
	fplinux_ui_screen_set_listener(app.screen, command, NULL, &app);
	fplinux_ui_canvas_set_key_handler(app.screen, key, &app);
	fplinux_ui_canvas_set_active_listener(app.screen, canvas_active, &app);
	fplinux_ui_canvas_set_key_repeat(app.screen,
					 FPLINUX_UI_CANVAS_REPEAT_NONE);
	update_screen(&app);
	if (!fplinux_ui_push(app.ui, app.screen))
		goto fail;
	update_screen(&app);
	maybe_auto_scan(app.ui, &app);
	result = fplinux_ui_run(app.ui);
	release_radio(&app);
	fplinux_ui_close(app.ui);
	fm_stations_close(&app.stations);
	return result < 0;
fail:
	release_radio(&app);
	fplinux_ui_close(app.ui);
fail_stations:
	fm_stations_close(&app.stations);
	return 1;
}
