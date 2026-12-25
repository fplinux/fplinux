/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "clock-face.h"
#include "fplinux-cli.h"
#include "fplinux-ui-locale.h"
#include "fplinux-ui-menu.h"
#include "fplinux-ui-profile.h"
#include "fplinux-ui-screen.h"
#include "fplinux-ui-session.h"
#include "fplinux-ui.h"
#include "launcher-catalogue.h"
#include "launcher-clock.h"
#include "launcher-icons.h"
#include "launcher-layout.h"
#include "launcher-launch.h"
#include "launcher-power.h"
#include "launcher-quick-settings.h"
#include "launcher-tasks.h"
#include "launcher-text.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <libintl.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <time.h>
#include <unistd.h>

#define _(text) gettext(text)

#define FPLINUX_LAUNCHER_RELOAD_DELAY_MS 250
#define FPLINUX_LAUNCHER_WATCH_EVENTS \
	(IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE)
/* The marquee of a focused text that does not fit. */
#define FPLINUX_LAUNCHER_MARQUEE_DELAY_MS 400
#define FPLINUX_LAUNCHER_MARQUEE_PAUSE_MS 1000
#define FPLINUX_LAUNCHER_MARQUEE_PIXELS_PER_SECOND 30
/* Bounds of one pass, so that short and very long texts stay readable. */
#define FPLINUX_LAUNCHER_MARQUEE_MIN_MS 300
#define FPLINUX_LAUNCHER_MARQUEE_MAX_MS 10000

struct application {
	char id[FPLINUX_UI_SESSION_ID_BYTES];
	char name[FPLINUX_UI_SESSION_TEXT_BYTES];
	enum fplinux_launcher_group group;
	/*
	 * Tiles decoded once per catalogue load at the grid's and the list's
	 * size; NULL shows the generic app glyph instead.
	 */
	lv_draw_buf_t *tile;
	lv_draw_buf_t *row_tile;
};

/* What the launcher surface shows, derived from the manager's state. */
enum launcher_screen {
	/* Empty before the first ACTIVE, so a locked start never shows Home. */
	SCREEN_BLANK,
	SCREEN_LOCK,
	/* An application covers the body; only the bars are visible. */
	SCREEN_APPLICATION,
	SCREEN_HOME,
	SCREEN_CATALOGUE,
};

/* Status glyphs in placement order from the battery towards the centre. */
enum status_glyph {
	STATUS_WIFI,
	STATUS_ALARM,
	STATUS_PLAYBACK,
	STATUS_GLYPH_COUNT,
};

struct battery_icon {
	lv_obj_t *bolt_rows[FPLINUX_LAUNCHER_BOLT_ROWS_MAX];
	lv_obj_t *edges[4];
	lv_obj_t *cap;
	lv_obj_t *bars[FPLINUX_LAUNCHER_BATTERY_STEP_COUNT];
	lv_obj_t *low_stem;
	lv_obj_t *low_dot;
	/* The drawn state; unchanged readings never invalidate the bar. */
	bool drawn;
	bool shown;
	bool low;
	bool charging;
	int steps;
};

struct launcher {
	struct fplinux_ui *ui;
	/* The base Canvas owns the system bars and the custom Grid/Home views. */
	struct fplinux_ui_screen *canvas;
	struct fplinux_ui_screen *catalogue;
	struct fplinux_ui_screen *notice_alert;
	struct fplinux_ui_screen *bluetooth_alert;
	struct fplinux_ui_bluetooth_prompt bluetooth_prompt;
	uint32_t bluetooth_alert_id;
	enum fplinux_ui_bluetooth_phase bluetooth_alert_phase;
	bool bluetooth_answered;
	struct fplinux_ui_screen *notice_parent;
	enum fplinux_launcher_notice alert_notice;
	bool catalogue_dirty;
	struct fplinux_launcher_tasks tasks;
	struct fplinux_launcher_quick_settings quick_settings;
	struct fplinux_launcher_clock ringing;
	bool reported_tasks;
	bool reported_quick_settings;
	const struct fplinux_ui_theme *theme;
	/* The display's profile and the surface regions derived from it. */
	const struct fplinux_ui_profile_spec *spec;
	struct fplinux_launcher_frame frame;
	struct fplinux_launcher_battery battery_layout;
	struct fplinux_launcher_icons icons;
	/* The generic app glyph for apps without a tile; may be NULL. */
	const void *app_glyph;
	struct application apps[FPLINUX_LAUNCHER_APP_COUNT];
	size_t app_count;
	size_t selected;
	/* The catalogue viewport's scroll offset in pixels. */
	int scroll_offset;
	enum fplinux_launcher_view view;
	/* Grid or list; kept while Home is shown. */
	enum fplinux_launcher_view presentation;
	lv_obj_t *status_clock;
	lv_obj_t *lock_glyph;
	lv_obj_t *status_glyphs[STATUS_GLYPH_COUNT];
	int status_clock_width;
	struct fplinux_ui_status_bar status_bar;
	struct battery_icon battery_icon;
	struct fplinux_launcher_signal signal_layout;
	lv_obj_t *signal_bars[FPLINUX_LAUNCHER_SIGNAL_BARS];
	lv_obj_t *status_operator;
	/* The manager's signal (-1 unknown, 0..5 bars) and operator name. */
	int signal;
	char operator_name[FPLINUX_UI_SESSION_NAME_BYTES];
	lv_obj_t *body;
	lv_obj_t *softkeys;
	lv_obj_t *clock;
	enum launcher_screen clock_screen;
	lv_obj_t *date;
	lv_obj_t *lock_digits[sizeof("00:00") - 1];
	struct fplinux_launcher_lock lock_layout;
	lv_obj_t *events;
	lv_obj_t *alarm;
	lv_obj_t *timer;
	lv_obj_t *missed;
	struct fplinux_clock_face face;
	struct fplinux_clock_digits clock_digits;
	struct fplinux_ui_session_clock_presentation clock_presentation;
	lv_anim_t title_animation;
	char marquee_app[FPLINUX_UI_SESSION_ID_BYTES];
	char marquee_text[FPLINUX_UI_SESSION_TEXT_BYTES];
	const char *desktop_dir;
	int inotify_fd;
	bool watching;
	lv_timer_t *reload_timer;
	lv_timer_t *clock_timer;
	bool session_known;
	bool active;
	char active_title[FPLINUX_UI_SESSION_TEXT_BYTES];
	bool locked;
	bool visible;
	/* Display off or surface hidden: no timers, polling or animation. */
	bool paused;
	/* HOME arrived while an application was still closing. */
	bool home_pending;
	bool tasks_pending;
	enum fplinux_ui_session_display display;
	char active_left[FPLINUX_UI_SESSION_TEXT_BYTES];
	char active_centre[FPLINUX_UI_SESSION_TEXT_BYTES];
	char active_right[FPLINUX_UI_SESSION_TEXT_BYTES];
	/* The last reason other than an unlock hint. */
	char notice_reason[FPLINUX_UI_SESSION_TEXT_BYTES];
	/* An application notice waiting for Close, on Home and in the catalogue. */
	enum fplinux_launcher_notice notice;
	/*
	 * The manager's battery notice from ACTIVE, shown also above an
	 * application, and the one closed here until the manager confirms.
	 */
	enum fplinux_launcher_notice battery_notice;
	enum fplinux_launcher_notice dismissed_notice;
	/* The manager's current unlock hint for the lock screen. */
	enum fplinux_launcher_notice hint_notice;
	/* The view and selection the manager last learned about. */
	enum fplinux_launcher_view reported_view;
	char reported_selection[FPLINUX_UI_SESSION_ID_BYTES];
};

enum launcher_command {
	CATALOGUE_COMMAND_ICONS = 200,
	CATALOGUE_COMMAND_BACK,
	NOTICE_COMMAND_CLOSE,
};

static void render(struct launcher *launcher);
static void activate_selected(struct launcher *launcher);
static void dismiss_battery_notice(struct launcher *launcher);
static void resize_view(struct launcher *launcher);
static void schedule_clock(struct launcher *launcher);

/* The theme's colour of a profile table colour token. */
static lv_color_t token_colour(const struct fplinux_ui_theme *theme, int colour)
{
	switch (colour) {
	case FPLINUX_UI_COLOUR_BACKGROUND:
		return theme->background;
	case FPLINUX_UI_COLOUR_SURFACE:
		return theme->surface;
	case FPLINUX_UI_COLOUR_MUTED:
		return theme->muted;
	case FPLINUX_UI_COLOUR_ACCENT:
		return theme->accent;
	case FPLINUX_UI_COLOUR_ACCENT_TEXT:
		return theme->accent_text;
	case FPLINUX_UI_COLOUR_BORDER:
		return theme->border;
	case FPLINUX_UI_COLOUR_POPUP:
		return theme->popup;
	case FPLINUX_UI_COLOUR_BAR:
		return theme->bar;
	case FPLINUX_UI_COLOUR_BAR_TEXT:
		return theme->bar_text;
	case FPLINUX_UI_COLOUR_DISABLED:
		return theme->disabled;
	case FPLINUX_UI_COLOUR_FOCUS:
		return theme->focus;
	case FPLINUX_UI_COLOUR_WARNING:
		return theme->warning;
	case FPLINUX_UI_COLOUR_DANGER:
		return theme->danger;
	case FPLINUX_UI_COLOUR_TILE_RING:
		return theme->tile_ring;
	case FPLINUX_UI_COLOUR_BRAND:
		return theme->brand;
	default:
		return theme->foreground;
	}
}

static lv_obj_t *plain(lv_obj_t *parent, struct fplinux_launcher_rect rect)
{
	lv_obj_t *object = lv_obj_create(parent);

	lv_obj_remove_style_all(object);
	lv_obj_set_pos(object, rect.x, rect.y);
	lv_obj_set_size(object, rect.width, rect.height);
	lv_obj_set_scrollable(object, false);
	return object;
}

/* A filled rectangle, rounded by radius. */
static lv_obj_t *fill(lv_obj_t *parent, struct fplinux_launcher_rect rect,
		      int radius, lv_color_t colour)
{
	lv_obj_t *object = plain(parent, rect);

	lv_obj_set_style_radius(object, radius, 0);
	lv_obj_set_style_bg_color(object, colour, 0);
	lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
	return object;
}

/* An outline only, rounded by radius. */
static lv_obj_t *outline(lv_obj_t *parent, struct fplinux_launcher_rect rect,
			 int radius, int width, lv_color_t colour)
{
	lv_obj_t *object = plain(parent, rect);

	lv_obj_set_style_radius(object, radius, 0);
	lv_obj_set_style_border_color(object, colour, 0);
	lv_obj_set_style_border_width(object, width, 0);
	return object;
}

/* A colour image, such as a tile or the brand mark. */
static lv_obj_t *image(lv_obj_t *parent, const void *source,
		       struct fplinux_launcher_rect rect)
{
	lv_obj_t *object = lv_image_create(parent);

	lv_obj_remove_style_all(object);
	lv_obj_set_pos(object, rect.x, rect.y);
	lv_obj_set_size(object, rect.width, rect.height);
	lv_image_set_src(object, source);
	return object;
}

/* A system glyph: an alpha-only image drawn in ink. */
static lv_obj_t *glyph(lv_obj_t *parent, const void *source,
		       struct fplinux_launcher_rect rect, lv_color_t ink)
{
	lv_obj_t *object = image(parent, source, rect);

	lv_obj_set_style_image_recolor(object, ink, 0);
	lv_obj_set_style_image_recolor_opa(object, LV_OPA_COVER, 0);
	return object;
}

static lv_obj_t *label(lv_obj_t *parent, struct fplinux_launcher_rect rect,
		       const lv_font_t *font, lv_color_t colour,
		       const char *text)
{
	lv_obj_t *object = lv_label_create(parent);

	lv_obj_set_pos(object, rect.x, rect.y);
	lv_obj_set_width(object, rect.width);
	/* A one-line label: LVGL ends a long text only at a fixed height. */
	if (rect.height > 0)
		lv_obj_set_height(object, rect.height);
	lv_obj_set_style_text_font(object, font, 0);
	lv_obj_set_style_text_color(object, colour, 0);
	lv_label_set_text(object, text);
	return object;
}

static void set_label(lv_obj_t *object, const char *text)
{
	if (strcmp(lv_label_get_text(object), text))
		lv_label_set_text(object, text);
}

static int text_width(const char *value, const lv_font_t *font)
{
	lv_point_t size;

	if (!value[0])
		return 0;
	lv_text_get_size(&size, value, font, 0, 0, LV_COORD_MAX,
			 LV_TEXT_FLAG_NONE);
	return size.x;
}

/* Height of a text wrapped at width. */
static int text_height(const char *value, const lv_font_t *font, int width)
{
	lv_point_t size;

	lv_text_get_size(&size, value, font, 0, 0, width, LV_TEXT_FLAG_NONE);
	return size.y;
}

static void copy_message_text(char *destination, const char *text)
{
	/* Session strings are NUL-terminated within the same capacity. */
	snprintf(destination, FPLINUX_UI_SESSION_TEXT_BYTES, "%s", text);
}

static void release_icons(struct launcher *launcher)
{
	for (size_t i = 0; i < launcher->app_count; ++i) {
		lv_draw_buf_destroy(launcher->apps[i].tile);
		lv_draw_buf_destroy(launcher->apps[i].row_tile);
		launcher->apps[i].tile = NULL;
		launcher->apps[i].row_tile = NULL;
	}
}

static bool read_application(struct launcher *launcher, const char *filename,
			     struct application *app)
{
	struct fplinux_launcher_entry entry;

	memset(app, 0, sizeof(*app));
	if (!fplinux_launcher_read_entry(launcher->desktop_dir, filename,
					 fplinux_ui_locale(launcher->ui), 0,
					 &entry))
		return false;
	strcpy(app->id, entry.id);
	strcpy(app->name, entry.name);
	app->group = entry.group;
	if (!entry.icon_valid) {
		fplinux_launcher_icons_report(&launcher->icons, app->id,
					      "ignoring invalid Icon");
	} else if (entry.icon[0]) {
		app->tile = fplinux_launcher_icons_load(
			&launcher->icons, app->id, entry.icon,
			launcher->spec->app_icon_size);
		app->row_tile = fplinux_launcher_icons_load(
			&launcher->icons, app->id, entry.icon,
			launcher->spec->row_icon_size);
	}
	return true;
}

/* Declared group first, then the localized name, then the stable ID. */
static int compare_application(const void *first, const void *second)
{
	const struct application *left = first;
	const struct application *right = second;
	int order;

	if (left->group != right->group)
		return left->group < right->group ? -1 : 1;
	order = fplinux_launcher_compare_names(left->name, right->name);
	return order ? order : strcmp(left->id, right->id);
}

static const char *selected_id(const struct launcher *launcher)
{
	return launcher->app_count ? launcher->apps[launcher->selected].id : "";
}

static void select_id(struct launcher *launcher, const char *id)
{
	for (size_t i = 0; i < launcher->app_count; ++i)
		if (!strcmp(launcher->apps[i].id, id))
			launcher->selected = i;
}

/*
 * SELECT reports the selection, base view and catalogue presentation;
 * a restarted launcher receives them back in ACTIVE.
 */
static void report_view(struct launcher *launcher, bool force)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SELECT,
		.launcher_view = launcher->view == FPLINUX_LAUNCHER_VIEW_HOME ?
					 FPLINUX_UI_LAUNCHER_VIEW_HOME :
					 FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE,
		.launcher_catalogue =
			launcher->presentation == FPLINUX_LAUNCHER_VIEW_LIST ?
				FPLINUX_UI_LAUNCHER_CATALOGUE_LIST :
				FPLINUX_UI_LAUNCHER_CATALOGUE_GRID,
	};

	if (!launcher->session_known ||
	    (!force && launcher->view == launcher->reported_view &&
	     !strcmp(selected_id(launcher), launcher->reported_selection)))
		return;
	strcpy(message.selected_id, selected_id(launcher));
	if (!fplinux_ui_send(launcher->ui, &message))
		return;
	launcher->reported_view = launcher->view;
	strcpy(launcher->reported_selection, message.selected_id);
}

static struct fplinux_launcher_task_icon task_icon(const char *app_id,
						   void *context)
{
	const struct launcher *launcher = context;

	for (size_t i = 0; i < launcher->app_count; ++i)
		if (!strcmp(launcher->apps[i].id, app_id) &&
		    launcher->apps[i].row_tile)
			return (struct fplinux_launcher_task_icon){
				.source = launcher->apps[i].row_tile,
				.kind = FPLINUX_UI_LIST_ICON_APP_TILE,
			};
	return (struct fplinux_launcher_task_icon){
		.source = launcher->app_glyph,
		.kind = FPLINUX_UI_LIST_ICON_IMAGE,
	};
}

static void clear_view(struct launcher *launcher)
{
	lv_obj_clean(launcher->body);
	launcher->clock = NULL;
	launcher->date = NULL;
	launcher->events = NULL;
	launcher->alarm = NULL;
	launcher->timer = NULL;
	launcher->missed = NULL;
	launcher->face = (struct fplinux_clock_face){ 0 };
	launcher->clock_digits = (struct fplinux_clock_digits){ 0 };
}

/* Callers redraw with render() after the catalogue has been replaced. */
static void scan_applications(struct launcher *launcher)
{
	char previous_id[FPLINUX_UI_SESSION_ID_BYTES];
	DIR *directory;
	struct dirent *entry;

	strcpy(previous_id, selected_id(launcher));
	/* Images borrow the tile buffers; delete them before freeing. */
	if (launcher->body)
		clear_view(launcher);
	release_icons(launcher);
	fplinux_launcher_icons_begin(&launcher->icons);
	launcher->app_count = 0;
	launcher->selected = 0;
	launcher->catalogue_dirty = true;
	directory = opendir(launcher->desktop_dir);
	if (!directory)
		return;
	while ((entry = readdir(directory)) &&
	       launcher->app_count < FPLINUX_LAUNCHER_APP_COUNT) {
		if (read_application(launcher, entry->d_name,
				     &launcher->apps[launcher->app_count]))
			++launcher->app_count;
	}
	closedir(directory);
	qsort(launcher->apps, launcher->app_count, sizeof(*launcher->apps),
	      compare_application);
	select_id(launcher, previous_id);
}

/*
 * A tile, or the generic app glyph centred on its place in ink when the app
 * has none.
 */
static void draw_tile(struct launcher *launcher, lv_obj_t *parent,
		      const lv_draw_buf_t *tile,
		      struct fplinux_launcher_rect place, lv_color_t ink)
{
	int size = launcher->spec->row_icon_size;

	if (tile) {
		image(parent, tile, place);
		return;
	}
	if (!launcher->app_glyph)
		return;
	glyph(parent, launcher->app_glyph,
	      (struct fplinux_launcher_rect){
		      .x = place.x + fplinux_launcher_centre(place.width, size),
		      .y = place.y +
			   fplinux_launcher_centre(place.height, size),
		      .width = size,
		      .height = size,
	      },
	      ink);
}

static enum launcher_screen current_screen(const struct launcher *launcher)
{
	if (!launcher->session_known)
		return SCREEN_BLANK;
	if (launcher->locked)
		return SCREEN_LOCK;
	if (launcher->active)
		return SCREEN_APPLICATION;
	return launcher->view == FPLINUX_LAUNCHER_VIEW_HOME ? SCREEN_HOME :
							      SCREEN_CATALOGUE;
}

/*
 * The dialog to show: the manager's battery notice, also above an
 * application where the manager raises the launcher for it, then an
 * application notice on Home and in the catalogue. The lock screen shows
 * none.
 */
static enum fplinux_launcher_notice
shown_notice(const struct launcher *launcher)
{
	enum launcher_screen screen = current_screen(launcher);

	if (screen == SCREEN_BLANK || screen == SCREEN_LOCK)
		return FPLINUX_LAUNCHER_NOTICE_NONE;
	if (launcher->battery_notice != FPLINUX_LAUNCHER_NOTICE_NONE)
		return launcher->battery_notice;
	if (screen == SCREEN_HOME || screen == SCREEN_CATALOGUE)
		return launcher->notice;
	return FPLINUX_LAUNCHER_NOTICE_NONE;
}

/*
 * The battery outline with its cap, five bars and the "!" of the low state,
 * and a zigzag bolt beside it while charging: state is never shown by
 * colour alone.
 */
static void create_battery_icon(struct launcher *launcher, lv_obj_t *bar)
{
	struct battery_icon *icon = &launcher->battery_icon;
	const struct fplinux_launcher_battery *layout =
		&launcher->battery_layout;
	lv_color_t ink = launcher->theme->bar_text;
	lv_color_t danger = launcher->theme->danger;

	for (int i = 0; i < layout->bolt_row_count; ++i)
		icon->bolt_rows[i] = fill(bar, layout->bolt_rows[i], 0, ink);
	for (int i = 0; i < 4; ++i)
		icon->edges[i] = fill(bar, layout->edges[i], 0, ink);
	icon->cap = fill(bar, layout->cap, 0, ink);
	for (int i = 0; i < FPLINUX_LAUNCHER_BATTERY_STEP_COUNT; ++i)
		icon->bars[i] = fill(bar, layout->bars[i], 0, ink);
	icon->low_stem = fill(bar, layout->low_stem, 0, danger);
	icon->low_dot = fill(bar, layout->low_dot, 0, danger);
}

static void update_battery_icon(struct launcher *launcher)
{
	struct battery_icon *icon = &launcher->battery_icon;
	int percent = launcher->status_bar.battery;
	bool shown = percent >= 0;
	int steps = shown ? fplinux_launcher_battery_steps(percent) : 0;
	bool low = shown && percent < FPLINUX_LAUNCHER_BATTERY_LOW_PERCENT;
	bool charging = shown && launcher->status_bar.charging;
	lv_color_t ink = low ? launcher->theme->danger :
			       launcher->theme->bar_text;

	if (icon->drawn && icon->shown == shown && icon->steps == steps &&
	    icon->low == low && icon->charging == charging)
		return;
	for (int i = 0; i < 4; ++i) {
		lv_obj_set_hidden(icon->edges[i], !shown);
		lv_obj_set_style_bg_color(icon->edges[i], ink, 0);
	}
	lv_obj_set_hidden(icon->cap, !shown);
	lv_obj_set_style_bg_color(icon->cap, ink, 0);
	for (int i = 0; i < launcher->battery_layout.bolt_row_count; ++i)
		lv_obj_set_hidden(icon->bolt_rows[i], !charging);
	lv_obj_set_hidden(icon->low_stem, !low);
	lv_obj_set_hidden(icon->low_dot, !low);
	for (int i = 0; i < FPLINUX_LAUNCHER_BATTERY_STEP_COUNT; ++i)
		lv_obj_set_hidden(icon->bars[i], i >= steps);
	icon->drawn = true;
	icon->shown = shown;
	icon->steps = steps;
	icon->low = low;
	icon->charging = charging;
}

/* The five bars left of the battery; none are filled when the value is -1. */
static void create_signal_icon(struct launcher *launcher, lv_obj_t *bar)
{
	const struct fplinux_launcher_signal *layout = &launcher->signal_layout;
	lv_color_t ink = launcher->theme->bar_text;

	for (int i = 0; i < FPLINUX_LAUNCHER_SIGNAL_BARS; ++i) {
		launcher->signal_bars[i] = fill(bar, layout->bars[i], 0, ink);
		lv_obj_set_hidden(launcher->signal_bars[i], true);
	}
}

static void update_signal_icon(struct launcher *launcher)
{
	int shown = launcher->signal < 0 ? 0 : launcher->signal;

	for (int i = 0; i < FPLINUX_LAUNCHER_SIGNAL_BARS; ++i)
		lv_obj_set_hidden(launcher->signal_bars[i], i >= shown);
}

/*
 * The manager reports the modem state in every ACTIVE. -1 and an empty name
 * mean unknown; they clear the bars and the label instead of inventing a
 * value.
 */
static void receive_modem(struct launcher *launcher,
			  const struct fplinux_ui_session_message *message)
{
	launcher->signal = message->modem.signal;
	snprintf(launcher->operator_name, sizeof(launcher->operator_name), "%s",
		 message->modem.operator_name);
	update_signal_icon(launcher);
	if (launcher->status_operator) {
		set_label(launcher->status_operator, launcher->operator_name);
		lv_obj_set_hidden(
			launcher->status_operator,
			!launcher->operator_name[0] ||
				(launcher->status_clock &&
				 lv_label_get_text(launcher->status_clock)[0]));
	}
}

/*
 * The long date on one line when it fits the text width, else split after
 * the weekday when both lines fit, else the short date.
 */
static void format_long_date(struct launcher *launcher, time_t now, char *date,
			     size_t capacity)
{
	const lv_font_t *font = launcher->theme->font;
	int width = fplinux_launcher_text_width(launcher->spec,
						launcher->frame.width);
	char split[128];

	if (!fplinux_ui_format_date(launcher->ui, now, FPLINUX_UI_DATE_LONG,
				    date, capacity))
		date[0] = '\0';
	if (text_width(date, font) <= width)
		return;
	if (fplinux_launcher_split_date(date, split, sizeof(split)) &&
	    text_width(split, font) <= width) {
		snprintf(date, capacity, "%s", split);
		return;
	}
	if (!fplinux_ui_format_date(launcher->ui, now, FPLINUX_UI_DATE_SHORT,
				    date, capacity))
		date[0] = '\0';
}

static int event_height(const struct launcher *launcher)
{
	int count = (launcher->alarm != NULL) + (launcher->timer != NULL) +
		    (launcher->missed != NULL);

	return count ? count * lv_font_get_line_height(launcher->theme->font) +
			       (count - 1) * launcher->spec->gap_small :
		       0;
}

/* Centres the stack and returns the clock height before LVGL's next layout. */
static int place_home(struct launcher *launcher)
{
	const struct fplinux_ui_theme *theme = launcher->theme;
	int width = fplinux_launcher_text_width(launcher->spec,
						launcher->frame.width);
	/* Sizes from the fonts: the layout has not run on new labels yet. */
	int clock;
	int date = launcher->date ?
			   text_height(lv_label_get_text(launcher->date),
				       theme->font, width) :
			   0;
	int events = event_height(launcher);
	struct fplinux_launcher_home home;
	bool analog = launcher->face.dial != NULL;

	if (analog) {
		clock = fplinux_launcher_home_dial(launcher->spec,
						   launcher->frame.width,
						   launcher->frame.body_height,
						   date, events);
		lv_obj_set_size(launcher->clock, clock, clock);
		lv_obj_set_x(launcher->clock,
			     fplinux_launcher_centre(launcher->frame.width,
						     clock));
	} else {
		clock = lv_font_get_line_height(lv_obj_get_style_text_font(
			launcher->clock, LV_PART_MAIN));
	}

	fplinux_launcher_home_layout(launcher->spec,
				     launcher->frame.body_height, clock, date,
				     events, &home);
	lv_obj_set_y(launcher->clock, home.clock_y);
	if (launcher->date)
		lv_obj_set_y(launcher->date, home.date_y);
	if (launcher->events) {
		lv_obj_set_y(launcher->events, home.hint_y);
		lv_obj_set_height(launcher->events, events);
	}
	return clock;
}

static uint64_t monotonic_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static uint64_t remaining_ms(uint64_t deadline, uint64_t now)
{
	return deadline > now ? deadline - now : 0;
}

static void format_countdown(uint64_t remaining, char *text, size_t capacity)
{
	uint64_t seconds = remaining / 1000 + (remaining % 1000 != 0);

	if (seconds >= 3600)
		snprintf(text, capacity, "%" PRIu64 ":%02" PRIu64 ":%02" PRIu64,
			 seconds / 3600, seconds / 60 % 60, seconds % 60);
	else
		snprintf(text, capacity, "%02" PRIu64 ":%02" PRIu64,
			 seconds / 60, seconds % 60);
}

static void update_home_events(struct launcher *launcher)
{
	const struct fplinux_ui_session_clock_presentation *clock =
		&launcher->clock_presentation;
	uint64_t now = monotonic_ms();
	char value[48], text[2 * FPLINUX_UI_SESSION_TEXT_BYTES];

	if (launcher->alarm) {
		if (clock->snooze_deadline_ms) {
			format_countdown(remaining_ms(clock->snooze_deadline_ms,
						      now),
					 value, sizeof(value));
			snprintf(text, sizeof(text), _("Snooze %s"), value);
		} else {
			if (!fplinux_ui_format_date(launcher->ui,
						    (time_t)clock->alarm_utc,
						    FPLINUX_UI_DATE_CLOCK,
						    value, sizeof(value)))
				snprintf(value, sizeof(value), "--:--");
			snprintf(text, sizeof(text), _("Alarm %s"), value);
		}
		if (clock->alarm_label[0]) {
			size_t used = strlen(text);

			snprintf(text + used, sizeof(text) - used, " · %s",
				 clock->alarm_label);
		}
		set_label(launcher->alarm, text);
	}
	if (launcher->timer) {
		format_countdown(clock->timer_deadline_ms ?
					 remaining_ms(clock->timer_deadline_ms,
						      now) :
					 clock->timer_remaining_ms,
				 value, sizeof(value));
		snprintf(text, sizeof(text),
			 clock->timer_deadline_ms ? _("Timer: %s") :
						    _("Paused: %s"),
			 value);
		set_label(launcher->timer, text);
	}
	if (launcher->missed) {
		snprintf(text, sizeof(text), _("Missed: %llu"),
			 (unsigned long long)clock->missed_total);
		set_label(launcher->missed, text);
	}
}

static void update_status_bar(struct launcher *launcher,
			      enum launcher_screen screen, const char *text)
{
	const struct fplinux_ui_profile_spec *spec = launcher->spec;
	const struct fplinux_ui_status_bar *status = &launcher->status_bar;
	const bool shown[STATUS_GLYPH_COUNT] = {
		[STATUS_WIFI] = status->wifi,
		[STATUS_ALARM] = status->alarm,
		[STATUS_PLAYBACK] = status->background_playing,
	};
	int screen_width = launcher->frame.width;
	int width = text_width(text, launcher->theme->font);
	bool locked = screen == SCREEN_LOCK;
	int centre = locked ? spec->status_icon_size : 0;
	int right = status->battery >= 0 ?
			    launcher->battery_layout.bolt.x - spec->gap_small :
			    screen_width - spec->margin;
	int left;

	if (width)
		centre = width > launcher->status_clock_width ?
				 width :
				 launcher->status_clock_width;
	left = centre ? fplinux_launcher_centre(screen_width, centre) + centre +
				spec->gap_small :
			screen_width - screen_width / 2;
	set_label(launcher->status_clock, text);
	lv_obj_set_x(launcher->status_clock,
		     fplinux_launcher_centre(screen_width, width));
	lv_obj_set_width(launcher->status_clock, width);
	lv_obj_set_hidden(launcher->status_clock, !width);
	if (launcher->lock_glyph)
		lv_obj_set_hidden(launcher->lock_glyph, !locked);
	for (int i = 0; i < STATUS_GLYPH_COUNT; ++i) {
		lv_obj_t *object = launcher->status_glyphs[i];
		struct fplinux_launcher_rect box;
		bool visible;

		if (!object)
			continue;
		visible = shown[i] && fplinux_launcher_pack_status_glyph(
					      spec, left, &right, &box);
		if (visible)
			lv_obj_set_x(object, box.x);
		lv_obj_set_hidden(object, !visible);
	}
	update_battery_icon(launcher);
	/* The centred clock owns the bar while it shows. */
	if (launcher->status_operator)
		lv_obj_set_hidden(launcher->status_operator,
				  width || !launcher->operator_name[0]);
}

/* Tasks and Quick settings cover Home's large clock: the status clock shows. */
static void update_clock(struct launcher *launcher)
{
	enum launcher_screen screen = current_screen(launcher);
	bool locked = screen == SCREEN_LOCK;
	bool status_clock =
		screen == SCREEN_APPLICATION || screen == SCREEN_CATALOGUE ||
		(screen == SCREEN_HOME &&
		 (fplinux_launcher_tasks_is_open(&launcher->tasks) ||
		  fplinux_launcher_quick_settings_is_open(
			  &launcher->quick_settings)));
	time_t now = time(NULL);
	bool clock_ready = fplinux_launcher_clock_is_ready(now);
	char clock_text[32] = "--:--";
	char date[128] = "";
	int clock_height;

	if (clock_ready &&
	    !fplinux_ui_format_date(launcher->ui, now, FPLINUX_UI_DATE_CLOCK,
				    clock_text, sizeof(clock_text)))
		strcpy(clock_text, "--:--");
	update_status_bar(launcher, screen, status_clock ? clock_text : "");
	/* Closing an overlay can call back before render replaces the body. */
	if (!launcher->clock || launcher->clock_screen != screen)
		return;
	if (fplinux_ui_current(launcher->ui) != launcher->canvas)
		return;
	if ((launcher->clock_presentation.analog && clock_ready) !=
	    (launcher->face.dial != NULL)) {
		render(launcher);
		return;
	}
	if (!launcher->face.dial && locked) {
		for (size_t i = 0; i < sizeof("00:00") - 1; ++i) {
			char character[] = { clock_text[i], '\0' };

			set_label(launcher->lock_digits[i], character);
		}
	} else if (!launcher->face.dial) {
		set_label(launcher->clock, clock_text);
		fplinux_clock_digits_refresh(
			&launcher->clock_digits, launcher->clock, clock_text,
			lv_obj_get_style_text_font(launcher->clock,
						   LV_PART_MAIN),
			fplinux_launcher_text_width(launcher->spec,
						    launcher->frame.width),
			launcher->theme);
	}
	if (launcher->date) {
		if (clock_ready) {
			int line_height =
				lv_font_get_line_height(launcher->theme->font);

			if (locked &&
			    launcher->lock_layout.date.height == line_height)
				fplinux_ui_format_date(launcher->ui, now,
						       FPLINUX_UI_DATE_SHORT,
						       date, sizeof(date));
			else
				format_long_date(launcher, now, date,
						 sizeof(date));
		}
		set_label(launcher->date, date);
	}
	update_home_events(launcher);
	clock_height = locked ? launcher->lock_layout.dial_size :
				place_home(launcher);
	if (launcher->face.dial) {
		struct tm local;

		lv_obj_set_hidden(launcher->face.dial, !clock_ready);
		if (clock_ready && localtime_r(&now, &local))
			fplinux_clock_face_refresh(&launcher->face,
						   launcher->body, launcher->ui,
						   clock_height / 2,
						   local.tm_hour, local.tm_min,
						   local.tm_sec);
	}
}

static void tasks_view_changed(void *context)
{
	struct launcher *launcher = context;
	bool open = fplinux_launcher_tasks_is_open(&launcher->tasks);
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SELECT,
		.enabled = open,
		.launcher_view = FPLINUX_UI_LAUNCHER_VIEW_TASKS,
	};

	if (open)
		fplinux_launcher_quick_settings_clear_home_standby(
			&launcher->quick_settings);
	update_clock(launcher);
	schedule_clock(launcher);
	if (!launcher->session_known || open == launcher->reported_tasks)
		return;
	if (fplinux_ui_send(launcher->ui, &message))
		launcher->reported_tasks = open;
}

static void quick_settings_view_changed(void *context)
{
	struct launcher *launcher = context;
	bool open = fplinux_launcher_quick_settings_is_open(
		&launcher->quick_settings);
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SELECT,
		.enabled = open,
		.launcher_view = FPLINUX_UI_LAUNCHER_VIEW_QUICK_SETTINGS,
	};

	update_clock(launcher);
	schedule_clock(launcher);
	if (!launcher->session_known ||
	    open == launcher->reported_quick_settings)
		return;
	if (fplinux_ui_send(launcher->ui, &message))
		launcher->reported_quick_settings = open;
}

static void schedule_clock(struct launcher *launcher)
{
	struct timespec now = { 0 };
	const struct fplinux_ui_session_clock_presentation *clock =
		&launcher->clock_presentation;
	uint32_t delay;
	bool home = launcher->clock &&
		    fplinux_ui_current(launcher->ui) == launcher->canvas;

	clock_gettime(CLOCK_REALTIME, &now);
	delay = fplinux_launcher_clock_delay(&now);
	if (home && launcher->face.dial)
		delay = 1000 - now.tv_nsec / 1000000;
	if (home && launcher->events &&
	    (clock->timer_deadline_ms || clock->snooze_deadline_ms)) {
		uint64_t current = monotonic_ms();
		uint64_t deadlines[] = { clock->timer_deadline_ms,
					 clock->snooze_deadline_ms };

		for (size_t i = 0; i < 2; ++i) {
			uint64_t remaining =
				remaining_ms(deadlines[i], current);
			uint32_t next =
				remaining ?
					(uint32_t)((remaining - 1) % 1000 + 1) :
					1000;

			if (deadlines[i] && next < delay)
				delay = next;
		}
	}
	lv_timer_set_period(launcher->clock_timer, delay);
	lv_timer_reset(launcher->clock_timer);
}

/*
 * A focused text that does not fit scrolls to its end and back after
 * 400 ms, with a 1 s pause, once per selected app or changed name.
 */
static void set_marquee(struct launcher *launcher, lv_obj_t *name)
{
	const char *text = lv_label_get_text(name);
	bool same = !strcmp(launcher->marquee_app, selected_id(launcher)) &&
		    !strcmp(launcher->marquee_text, text);

	if (launcher->paused || same) {
		lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_CLIP);
		return;
	}
	snprintf(launcher->marquee_app, sizeof(launcher->marquee_app), "%s",
		 selected_id(launcher));
	snprintf(launcher->marquee_text, sizeof(launcher->marquee_text), "%s",
		 text);
	lv_obj_set_style_anim(name, &launcher->title_animation, 0);
	lv_obj_set_style_anim_duration(
		name,
		lv_anim_speed_clamped(FPLINUX_LAUNCHER_MARQUEE_PIXELS_PER_SECOND,
				      FPLINUX_LAUNCHER_MARQUEE_MIN_MS,
				      FPLINUX_LAUNCHER_MARQUEE_MAX_MS),
		0);
	lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_SCROLL);
}

static lv_obj_t *home_event(struct launcher *launcher, int *y)
{
	lv_obj_t *object =
		label(launcher->events,
		      (struct fplinux_launcher_rect){
			      .y = *y,
			      .width = fplinux_launcher_text_width(
				      launcher->spec, launcher->frame.width),
			      .height = lv_font_get_line_height(
				      launcher->theme->font),
		      },
		      launcher->theme->font, launcher->theme->foreground, "");

	lv_label_set_long_mode(object, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(object, LV_TEXT_ALIGN_CENTER, 0);
	*y += lv_font_get_line_height(launcher->theme->font) +
	      launcher->spec->gap_small;
	return object;
}

static const lv_font_t *clock_font(const struct fplinux_ui_theme *theme)
{
	return theme->font_clock ? theme->font_clock : theme->font_large;
}

static void draw_home(struct launcher *launcher)
{
	const struct fplinux_ui_theme *theme = launcher->theme;
	const lv_font_t *font = clock_font(theme);
	struct fplinux_launcher_rect text = {
		.x = launcher->spec->margin,
		.width = fplinux_launcher_text_width(launcher->spec,
						     launcher->frame.width),
	};
	const struct fplinux_ui_session_clock_presentation *clock =
		&launcher->clock_presentation;
	bool events = clock->alarm_utc || clock->snooze_deadline_ms ||
		      clock->timer_deadline_ms || clock->timer_remaining_ms ||
		      clock->missed_total;

	launcher->clock_screen = SCREEN_HOME;
	if (clock->analog && fplinux_launcher_clock_is_ready(time(NULL))) {
		fplinux_clock_face_refresh(&launcher->face, launcher->body,
					   launcher->ui, 8, 0, 0, 0);
		launcher->clock = launcher->face.dial;
	} else {
		launcher->clock =
			label(launcher->body,
			      (struct fplinux_launcher_rect){
				      .x = text.x,
				      .width = text.width,
				      .height = lv_font_get_line_height(font),
			      },
			      font, theme->foreground, "");
		lv_obj_set_style_text_align(launcher->clock,
					    LV_TEXT_ALIGN_CENTER, 0);
	}
	if (!events || !launcher->spec->home_hint_replaces_date) {
		launcher->date = label(launcher->body, text, theme->font,
				       theme->foreground, "");
		lv_label_set_long_mode(launcher->date, LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_style_text_align(launcher->date,
					    LV_TEXT_ALIGN_CENTER, 0);
	}
	if (events) {
		int y = 0;

		launcher->events = plain(launcher->body, text);
		if (clock->alarm_utc || clock->snooze_deadline_ms)
			launcher->alarm = home_event(launcher, &y);
		if (clock->timer_deadline_ms || clock->timer_remaining_ms)
			launcher->timer = home_event(launcher, &y);
		if (clock->missed_total)
			launcher->missed = home_event(launcher, &y);
	}
	place_home(launcher);
}

static int draw_lock_digits(struct launcher *launcher,
			    struct fplinux_launcher_rect box)
{
	const struct fplinux_ui_theme *theme = launcher->theme;
	const lv_font_t *font = clock_font(theme);
	int digit = lv_font_get_glyph_width(font, '0', 0);
	int dash = lv_font_get_glyph_width(font, '-', 0);
	int colon = lv_font_get_glyph_width(font, ':', 0);
	int cell = digit > dash ? digit : dash;
	int line = lv_font_get_line_height(font);
	struct fplinux_launcher_rect text = {
		.x = fplinux_launcher_centre(box.width, 4 * cell + colon),
		.y = fplinux_launcher_centre(box.height, line),
		.height = line,
	};

	launcher->clock = plain(launcher->body, box);
	for (size_t i = 0; i < sizeof("00:00") - 1; ++i) {
		lv_obj_t *character;

		text.width = i == 2 ? colon : cell;
		character = label(launcher->clock, text, font,
				  theme->foreground, i == 2 ? ":" : "");
		lv_label_set_long_mode(character, LV_LABEL_LONG_MODE_CLIP);
		lv_obj_set_style_text_align(character, LV_TEXT_ALIGN_CENTER, 0);
		launcher->lock_digits[i] = character;
		text.x += text.width;
	}
	fplinux_clock_digits_refresh(&launcher->clock_digits,
				     launcher->lock_digits[2], ":", font, colon,
				     theme);
	return box.y + text.y + line;
}

static void draw_lock(struct launcher *launcher)
{
	const struct fplinux_ui_theme *theme = launcher->theme;
	struct fplinux_launcher_lock *lock = &launcher->lock_layout;
	enum fplinux_launcher_notice notice = launcher->hint_notice;
	const char *hint_text =
		fplinux_launcher_notice_is_unlock_hint(notice) ?
			_(fplinux_launcher_notice_body(notice)) :
			"";
	lv_obj_t *hint;

	launcher->clock_screen = SCREEN_LOCK;
	fplinux_launcher_lock_layout(launcher->spec, &launcher->frame,
				     lv_font_get_line_height(theme->font),
				     lock);
	if (launcher->clock_presentation.analog &&
	    fplinux_launcher_clock_is_ready(time(NULL))) {
		int dial = lock->dial_size;

		fplinux_clock_face_refresh(&launcher->face, launcher->body,
					   launcher->ui, dial / 2, 0, 0, 0);
		launcher->clock = launcher->face.dial;
		lv_obj_set_pos(launcher->clock,
			       lock->clock.x + fplinux_launcher_centre(
						       lock->clock.width, dial),
			       lock->clock.y +
				       fplinux_launcher_centre(
					       lock->clock.height, dial));
	} else {
		int clock_bottom = draw_lock_digits(launcher, lock->clock);
		int date_y = clock_bottom + launcher->spec->home_gap;

		if (!launcher->clock_presentation.analog &&
		    date_y < lock->date.y)
			lock->date.y = date_y;
	}
	launcher->date = label(launcher->body, lock->date, theme->font,
			       theme->foreground, "");
	lv_obj_set_style_text_align(launcher->date, LV_TEXT_ALIGN_CENTER, 0);
	hint = label(launcher->body, lock->hint, theme->font, theme->muted,
		     hint_text);
	lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_hidden(hint, !hint_text[0]);
}

static void draw_band(struct launcher *launcher, const char *title,
		      lv_text_align_t align, bool marquee)
{
	const struct fplinux_ui_theme *theme = launcher->theme;
	const struct fplinux_ui_profile_spec *spec = launcher->spec;
	int width = launcher->frame.width;
	int height = launcher->frame.band_height;
	lv_obj_t *band = fill(launcher->body,
			      (struct fplinux_launcher_rect){
				      .width = width,
				      .height = height,
			      },
			      0, theme->surface);
	lv_obj_t *name = label(
		band,
		(struct fplinux_launcher_rect){
			.x = spec->margin,
			.y = fplinux_launcher_centre(
				height - spec->divider_width,
				lv_font_get_line_height(theme->font_large)),
			.width = fplinux_launcher_text_width(spec, width),
			.height = lv_font_get_line_height(theme->font_large),
		},
		theme->font_large, theme->foreground, title);

	fill(band,
	     (struct fplinux_launcher_rect){
		     .y = height - spec->divider_width,
		     .width = width,
		     .height = spec->divider_width,
	     },
	     0, theme->border);
	lv_obj_set_style_text_align(name, align, 0);
	if (marquee)
		set_marquee(launcher, name);
	else
		lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
}

/*
 * A tile with its selection: a transparent ring of grid_ring_width in
 * the ring colour, the page showing through the gap inside it, and the tile.
 * Where the pitch leaves no room outside the tile, the selected tile shows
 * only its inner part, its edge given to the gap.
 */
static void draw_grid_cell(struct launcher *launcher, lv_obj_t *viewport,
			   const struct fplinux_launcher_scroll *scroll,
			   int width, size_t index, bool selected)
{
	const struct fplinux_ui_theme *theme = launcher->theme;
	const struct fplinux_ui_profile_spec *spec = launcher->spec;
	const struct application *app = &launcher->apps[index];
	size_t columns = fplinux_launcher_columns(spec);
	struct fplinux_launcher_cell cell;
	struct fplinux_launcher_rect shown;
	lv_obj_t *visible;

	fplinux_launcher_grid_cell(spec, width, scroll, index % columns,
				   index / columns, &cell);
	if (!selected) {
		draw_tile(launcher, viewport, app->tile, cell.tile.box,
			  theme->foreground);
		return;
	}
	outline(viewport, cell.ring.box, cell.ring.radius,
		spec->grid_ring_width,
		token_colour(theme, spec->grid_ring_colour));
	if (!cell.inset || !app->tile) {
		draw_tile(launcher, viewport, app->tile, cell.tile.box,
			  theme->foreground);
		return;
	}
	shown = cell.tile.box;
	shown.x += cell.inset;
	shown.y += cell.inset;
	shown.width -= 2 * cell.inset;
	shown.height -= 2 * cell.inset;
	visible = plain(viewport, shown);
	lv_obj_set_style_radius(visible, cell.tile.radius - cell.inset, 0);
	lv_obj_set_style_clip_corner(visible, true, 0);
	image(visible, app->tile,
	      (struct fplinux_launcher_rect){
		      .x = -cell.inset,
		      .y = -cell.inset,
		      .width = cell.tile.box.width,
		      .height = cell.tile.box.height,
	      });
}

/* The custom grid's scrolling content. */
static void catalogue_scroll(const struct launcher *launcher,
			     struct fplinux_launcher_scroll *scroll)
{
	fplinux_launcher_scroll_layout(launcher->spec, launcher->frame.width,
				       launcher->frame.viewport_height, scroll);
}

/*
 * The grid's selected app name and tiles. Its viewport scrolls by the
 * fewest pixels that reveal the selected tile and its ring.
 */
static void draw_grid(struct launcher *launcher, bool focus)
{
	const struct fplinux_ui_theme *theme = launcher->theme;
	const struct fplinux_ui_profile_spec *spec = launcher->spec;
	const struct fplinux_launcher_frame *frame = &launcher->frame;
	size_t columns = fplinux_launcher_columns(spec);
	size_t total_rows = (launcher->app_count + columns - 1) / columns;
	struct fplinux_launcher_rect area = fplinux_launcher_viewport(frame);
	struct fplinux_launcher_scroll scroll;
	lv_obj_t *viewport;
	int previous;
	int content;
	int width;

	/* The name moves only while the catalogue has the focus. */
	if (launcher->app_count)
		draw_band(launcher, launcher->apps[launcher->selected].name,
			  LV_TEXT_ALIGN_CENTER, focus);
	else
		draw_band(launcher, _("Apps"), LV_TEXT_ALIGN_LEFT, false);
	if (!launcher->app_count) {
		int width = fplinux_launcher_text_width(spec, frame->width);
		const char *text = _("No apps installed");
		lv_obj_t *empty = label(
			launcher->body,
			(struct fplinux_launcher_rect){
				.x = spec->margin,
				.y = frame->band_height +
				     fplinux_launcher_centre(
					     frame->viewport_height,
					     text_height(text, theme->font,
							 width)),
				.width = width,
			},
			theme->font, theme->muted, text);

		lv_label_set_long_mode(empty, LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
		return;
	}
	viewport = plain(launcher->body, area);
	catalogue_scroll(launcher, &scroll);
	lv_obj_set_scrollable(viewport, true);
	lv_obj_set_scroll_dir(viewport, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(viewport, LV_SCROLLBAR_MODE_AUTO);
	fplinux_ui_style_scrollbar(launcher->ui, viewport);
	content = fplinux_launcher_content_height(&scroll, total_rows);
	/* Vertical pitch stays stable; only overflowing rows leave the lane. */
	width = frame->width -
		(content > area.height ? spec->scrollbar_space : 0);
	for (size_t i = 0; i < launcher->app_count; ++i) {
		bool selected = focus && i == launcher->selected;

		draw_grid_cell(launcher, viewport, &scroll, width, i, selected);
	}
	/*
	 * LVGL scrolls to the lowest child plus the bottom padding. A pixel at
	 * the layout's content end, without padding, makes that the content's
	 * height: the selected ring below the last row stays inside it (the
	 * padding is wider than the ring's reach), so it never adds an offset
	 * the layout does not know, nor a scroll indicator without overflow.
	 */
	plain(viewport, (struct fplinux_launcher_rect){
				.y = content - 1,
				.width = 1,
				.height = 1,
			});
	previous = launcher->scroll_offset;
	launcher->scroll_offset = fplinux_launcher_scroll_offset(
		&scroll, total_rows, area.height, launcher->scroll_offset,
		launcher->selected / columns);
	lv_obj_scroll_to_y(viewport, launcher->scroll_offset, LV_ANIM_OFF);
	fplinux_ui_scroll_settle(viewport, previous, scroll.pitch);
	launcher->scroll_offset = lv_obj_get_scroll_y(viewport);
}

static enum fplinux_ui_alert_kind
notice_kind(enum fplinux_launcher_notice notice)
{
	switch (notice) {
	case FPLINUX_LAUNCHER_NOTICE_BATTERY_LOW:
	case FPLINUX_LAUNCHER_NOTICE_TASKS_FULL:
		return FPLINUX_UI_ALERT_WARNING;
	case FPLINUX_LAUNCHER_NOTICE_APP_CRASHED:
	case FPLINUX_LAUNCHER_NOTICE_APP_UNAVAILABLE:
	case FPLINUX_LAUNCHER_NOTICE_APP_START_FAILED:
	case FPLINUX_LAUNCHER_NOTICE_BATTERY_CRITICAL:
	case FPLINUX_LAUNCHER_NOTICE_FAILED:
		return FPLINUX_UI_ALERT_ERROR;
	default:
		return FPLINUX_UI_ALERT_INFO;
	}
}

static void catalogue_changed_row(struct fplinux_ui *ui,
				  struct fplinux_ui_screen *list, size_t index,
				  void *context)
{
	struct launcher *launcher = context;

	(void)ui;
	if (list != launcher->catalogue || index >= launcher->app_count)
		return;
	launcher->selected = index;
	report_view(launcher, false);
}

static void catalogue_command(struct fplinux_ui *ui,
			      struct fplinux_ui_screen *list, int command_id,
			      void *context)
{
	struct launcher *launcher = context;

	(void)ui;
	if (list != launcher->catalogue ||
	    current_screen(launcher) != SCREEN_CATALOGUE ||
	    shown_notice(launcher) != FPLINUX_LAUNCHER_NOTICE_NONE ||
	    fplinux_launcher_clock_is_ringing(&launcher->ringing))
		return;
	if (command_id == CATALOGUE_COMMAND_BACK) {
		launcher->view = FPLINUX_LAUNCHER_VIEW_HOME;
	} else if (command_id == CATALOGUE_COMMAND_ICONS) {
		if (!launcher->app_count)
			return;
		launcher->view = FPLINUX_LAUNCHER_VIEW_GRID;
		launcher->presentation = launcher->view;
		launcher->scroll_offset = 0;
	} else if (command_id == FPLINUX_UI_SELECT_COMMAND) {
		size_t focused = fplinux_ui_list_get_focused(list);

		if (focused < launcher->app_count) {
			launcher->selected = focused;
			activate_selected(launcher);
		}
		return;
	} else {
		return;
	}
	report_view(launcher, false);
	render(launcher);
}

/* The native List owns navigation; only launcher shortcuts precede it. */
static bool catalogue_key(struct fplinux_ui *ui, struct fplinux_ui_screen *list,
			  const struct fplinux_ui_key *key, void *context)
{
	struct launcher *launcher = context;
	bool digit = key->code >= KEY_NUMERIC_1 && key->code <= KEY_NUMERIC_9;
	size_t first;
	size_t offset;

	if (!digit && key->code != KEY_TAB)
		return false;
	if (!key->pressed)
		return true;
	if (key->code == KEY_TAB) {
		catalogue_command(ui, list, CATALOGUE_COMMAND_ICONS, context);
		return true;
	}
	first = fplinux_ui_list_get_first_visible(list);
	offset = key->code - KEY_NUMERIC_1;
	if (first < launcher->app_count &&
	    offset < launcher->app_count - first) {
		fplinux_ui_list_set_focused(list, first + offset);
		catalogue_changed_row(ui, list, first + offset, context);
	}
	return true;
}

static void update_catalogue(struct launcher *launcher)
{
	struct fplinux_ui_screen *list = launcher->catalogue;
	const struct fplinux_ui_command icons = {
		.id = CATALOGUE_COMMAND_ICONS,
		.type = FPLINUX_UI_COMMAND_SCREEN,
		.label = _("Icons"),
		.direct = true,
	};

	if (launcher->catalogue_dirty) {
		fplinux_ui_list_delete_all(list);
		for (size_t i = 0; i < launcher->app_count; ++i) {
			struct fplinux_launcher_task_icon icon =
				task_icon(launcher->apps[i].id, launcher);
			size_t row = fplinux_ui_list_append(
				list, launcher->apps[i].name, NULL);

			fplinux_ui_list_set_icon(list, row, icon.source,
						 icon.kind);
		}
		fplinux_ui_list_set_select_label(list, _("Open"));
		fplinux_ui_screen_add_command(list, &icons);
		launcher->catalogue_dirty = false;
	}
	if (launcher->app_count &&
	    fplinux_ui_list_get_focused(list) != launcher->selected)
		fplinux_ui_list_set_focused(list, launcher->selected);
}

static void notice_closed(struct fplinux_ui *ui,
			  struct fplinux_ui_screen *alert, int command_id,
			  void *context)
{
	struct launcher *launcher = context;
	enum fplinux_launcher_notice notice = launcher->alert_notice;

	(void)ui;
	(void)command_id;
	if (alert != launcher->notice_alert)
		return;
	/* Native Alerts leave the stack before calling their command listener. */
	launcher->notice_alert = NULL;
	launcher->notice_parent = NULL;
	launcher->alert_notice = FPLINUX_LAUNCHER_NOTICE_NONE;
	if (notice == launcher->battery_notice)
		dismiss_battery_notice(launcher);
	else if (notice == launcher->notice)
		launcher->notice = FPLINUX_LAUNCHER_NOTICE_NONE;
	render(launcher);
}

static bool wants_catalogue(const struct launcher *launcher)
{
	return current_screen(launcher) == SCREEN_CATALOGUE &&
	       launcher->view == FPLINUX_LAUNCHER_VIEW_LIST &&
	       launcher->app_count;
}

/* A ring or its wait may cover the notice; never pop through it. */
static bool hide_stale_notice(struct launcher *launcher)
{
	bool list_parent = launcher->notice_parent == launcher->catalogue &&
			   launcher->catalogue;

	if (!launcher->notice_alert ||
	    (shown_notice(launcher) == launcher->alert_notice &&
	     wants_catalogue(launcher) == list_parent))
		return true;
	if (fplinux_ui_current(launcher->ui) != launcher->notice_alert)
		return false;
	launcher->notice_alert = NULL;
	launcher->notice_parent = NULL;
	launcher->alert_notice = FPLINUX_LAUNCHER_NOTICE_NONE;
	fplinux_ui_pop(launcher->ui);
	return true;
}

static void sync_catalogue(struct launcher *launcher)
{
	bool wanted = wants_catalogue(launcher);
	const struct fplinux_ui_command back = {
		.id = CATALOGUE_COMMAND_BACK,
		.type = FPLINUX_UI_COMMAND_BACK,
		.label = _("Back"),
	};

	if (!wanted) {
		if (launcher->catalogue &&
		    fplinux_ui_current(launcher->ui) == launcher->catalogue) {
			launcher->catalogue = NULL;
			fplinux_ui_pop(launcher->ui);
		}
		return;
	}
	if (!launcher->catalogue) {
		if (fplinux_ui_current(launcher->ui) != launcher->canvas)
			return;
		launcher->catalogue = fplinux_ui_list_new(
			launcher->ui, _("Apps"), FPLINUX_UI_LIST_IMPLICIT);
		if (!launcher->catalogue)
			return;
		fplinux_ui_screen_add_command(launcher->catalogue, &back);
		fplinux_ui_screen_set_listener(
			launcher->catalogue, catalogue_command, NULL, launcher);
		fplinux_ui_list_set_focus_listener(
			launcher->catalogue, catalogue_changed_row, launcher);
		fplinux_ui_screen_set_key_filter(launcher->catalogue,
						 catalogue_key, launcher);
		launcher->catalogue_dirty = true;
		update_catalogue(launcher);
		fplinux_ui_push(launcher->ui, launcher->catalogue);
	} else {
		update_catalogue(launcher);
	}
}

static void show_notice(struct launcher *launcher)
{
	enum fplinux_launcher_notice notice = shown_notice(launcher);
	struct fplinux_ui_screen *parent = wants_catalogue(launcher) ?
						   launcher->catalogue :
						   launcher->canvas;
	const struct fplinux_ui_command close = {
		.id = NOTICE_COMMAND_CLOSE,
		.type = FPLINUX_UI_COMMAND_BACK,
		.label = _("Close"),
	};

	if (notice == FPLINUX_LAUNCHER_NOTICE_NONE || launcher->notice_alert ||
	    !parent || fplinux_ui_current(launcher->ui) != parent)
		return;
	launcher->notice_alert = fplinux_ui_alert_new(
		launcher->ui, notice_kind(notice),
		_(fplinux_launcher_notice_title(notice)),
		_(fplinux_launcher_notice_body(notice)), 0);
	if (!launcher->notice_alert)
		return;
	launcher->notice_parent = parent;
	launcher->alert_notice = notice;
	fplinux_ui_screen_add_command(launcher->notice_alert, &close);
	fplinux_ui_screen_set_listener(launcher->notice_alert, notice_closed,
				       NULL, launcher);
	fplinux_ui_push(launcher->ui, launcher->notice_alert);
}

static size_t clock_application(const struct launcher *launcher)
{
	for (size_t i = 0; i < launcher->app_count; ++i)
		if (!strcmp(launcher->apps[i].id, "org.fplinux.clock"))
			return i;
	return SIZE_MAX;
}

enum bluetooth_command {
	BLUETOOTH_ACCEPT = 1,
	BLUETOOTH_DECLINE,
	BLUETOOTH_HIDE,
	BLUETOOTH_CANCEL,
	BLUETOOTH_CLOSE,
	BLUETOOTH_OPEN,
	BLUETOOTH_FOLDER,
};

static void bluetooth_command(struct fplinux_ui *ui,
			      struct fplinux_ui_screen *alert, int id,
			      void *context)
{
	static const char *const actions[] = {
		[BLUETOOTH_ACCEPT] = "accept", [BLUETOOTH_DECLINE] = "decline",
		[BLUETOOTH_HIDE] = "hide",     [BLUETOOTH_CLOSE] = "close",
		[BLUETOOTH_CANCEL] = "cancel", [BLUETOOTH_OPEN] = "open",
		[BLUETOOTH_FOLDER] = "folder",
	};
	struct launcher *launcher = context;
	struct fplinux_ui_session_message reply = {
		.type = FPLINUX_UI_SESSION_BLUETOOTH_ACTION,
		.serial = launcher->bluetooth_alert_id,
	};

	if (alert != launcher->bluetooth_alert)
		return;
	launcher->bluetooth_alert = NULL;
	if (id < BLUETOOTH_ACCEPT || id > BLUETOOTH_FOLDER)
		return;
	strcpy(reply.value, actions[id]);
	launcher->bluetooth_answered = fplinux_ui_send(ui, &reply);
	if (!launcher->bluetooth_answered)
		render(launcher);
}

static void bluetooth_button(struct fplinux_ui_screen *alert,
			     enum bluetooth_command id,
			     enum fplinux_ui_command_type type,
			     const char *label)
{
	struct fplinux_ui_command command = {
		.id = id,
		.type = type,
		.label = label,
		.direct = true,
	};

	fplinux_ui_screen_add_command(alert, &command);
}

static void hide_stale_bluetooth(struct launcher *launcher)
{
	const struct fplinux_ui_bluetooth_prompt *prompt =
		&launcher->bluetooth_prompt;

	if (prompt->id == launcher->bluetooth_alert_id &&
	    prompt->phase == launcher->bluetooth_alert_phase)
		return;
	launcher->bluetooth_answered = false;
	if (launcher->bluetooth_alert &&
	    fplinux_ui_current(launcher->ui) == launcher->bluetooth_alert) {
		launcher->bluetooth_alert = NULL;
		fplinux_ui_pop(launcher->ui);
	}
}

static void render_bluetooth(struct launcher *launcher)
{
	const struct fplinux_ui_bluetooth_prompt *prompt =
		&launcher->bluetooth_prompt;
	struct fplinux_ui_screen *alert = launcher->bluetooth_alert;
	enum fplinux_ui_alert_kind kind = FPLINUX_UI_ALERT_INFO;
	const char *title;
	char text[sizeof(prompt->peer) + sizeof(prompt->filename) + 64];
	char progress[80];

	if (prompt->phase == FPLINUX_UI_BLUETOOTH_IDLE ||
	    launcher->bluetooth_answered)
		return;
	switch (prompt->phase) {
	case FPLINUX_UI_BLUETOOTH_OFFER:
		title = _("Incoming file");
		kind = FPLINUX_UI_ALERT_CONFIRMATION;
		if (prompt->total_known)
			snprintf(text, sizeof(text), "%s\n%s\n%" PRIu64 " B",
				 prompt->peer, prompt->filename,
				 prompt->total_bytes);
		else
			snprintf(text, sizeof(text), "%s\n%s", prompt->peer,
				 prompt->filename);
		break;
	case FPLINUX_UI_BLUETOOTH_RECEIVING:
		title = _("Receiving file…");
		snprintf(text, sizeof(text), "%s", prompt->filename);
		break;
	case FPLINUX_UI_BLUETOOTH_COMPLETE:
		title = _("File received");
		snprintf(text, sizeof(text),
			 _("%s\nSaved in My files / Bluetooth"),
			 prompt->filename);
		break;
	case FPLINUX_UI_BLUETOOTH_FAILED:
		title = _("Transfer failed");
		kind = FPLINUX_UI_ALERT_ERROR;
		snprintf(text, sizeof(text), "%s", prompt->filename);
		break;
	default:
		return;
	}
	if (!alert) {
		alert = fplinux_ui_alert_new(launcher->ui, kind, title, text,
					     0);
		if (!alert)
			return;
		switch (prompt->phase) {
		case FPLINUX_UI_BLUETOOTH_OFFER:
			bluetooth_button(alert, BLUETOOTH_ACCEPT,
					 FPLINUX_UI_COMMAND_OK, _("Accept"));
			bluetooth_button(alert, BLUETOOTH_DECLINE,
					 FPLINUX_UI_COMMAND_CANCEL,
					 _("Decline"));
			break;
		case FPLINUX_UI_BLUETOOTH_RECEIVING:
			bluetooth_button(alert, BLUETOOTH_HIDE,
					 FPLINUX_UI_COMMAND_BACK, _("Hide"));
			bluetooth_button(alert, BLUETOOTH_CANCEL,
					 FPLINUX_UI_COMMAND_SCREEN,
					 _("Cancel"));
			break;
		case FPLINUX_UI_BLUETOOTH_COMPLETE:
			if (prompt->can_open)
				bluetooth_button(alert, BLUETOOTH_OPEN,
						 FPLINUX_UI_COMMAND_OK,
						 _("Open"));
			bluetooth_button(alert, BLUETOOTH_FOLDER,
					 prompt->can_open ?
						 FPLINUX_UI_COMMAND_SCREEN :
						 FPLINUX_UI_COMMAND_OK,
					 _("Files"));
			/* Fall through to the shared Close action. */
			/* fallthrough */
		case FPLINUX_UI_BLUETOOTH_FAILED:
			bluetooth_button(alert, BLUETOOTH_CLOSE,
					 FPLINUX_UI_COMMAND_BACK, _("Close"));
			break;
		default:
			break;
		}
		fplinux_ui_screen_set_listener(alert, bluetooth_command, NULL,
					       launcher);
		launcher->bluetooth_alert = alert;
		launcher->bluetooth_alert_id = prompt->id;
		launcher->bluetooth_alert_phase = prompt->phase;
		fplinux_ui_push(launcher->ui, alert);
	}
	if (prompt->phase == FPLINUX_UI_BLUETOOTH_RECEIVING) {
		unsigned int percent = 0;

		if (prompt->total_known && prompt->total_bytes) {
			percent =
				prompt->transferred_bytes >=
						prompt->total_bytes ?
					100 :
					(unsigned int)(100.0 *
						       (double)prompt
							       ->transferred_bytes /
						       (double)prompt
							       ->total_bytes);
			snprintf(progress, sizeof(progress),
				 "%" PRIu64 " / %" PRIu64 " B",
				 prompt->transferred_bytes,
				 prompt->total_bytes);
		} else {
			snprintf(progress, sizeof(progress), "%" PRIu64 " B",
				 prompt->transferred_bytes);
		}
		fplinux_ui_alert_set_progress(
			alert, percent,
			prompt->total_known && prompt->total_bytes ? 100 : 0);
		fplinux_ui_alert_set_footer(alert, progress);
	}
}

static void render(struct launcher *launcher)
{
	enum launcher_screen screen = current_screen(launcher);
	enum fplinux_launcher_notice notice = shown_notice(launcher);
	const char *legends[FPLINUX_LAUNCHER_LEGEND_COUNT] = { "", "", "" };
	bool base_ready;
	bool tasks_blocked =
		(screen != SCREEN_HOME && screen != SCREEN_CATALOGUE) ||
		notice != FPLINUX_LAUNCHER_NOTICE_NONE ||
		fplinux_launcher_clock_is_ringing(&launcher->ringing);

	if (!launcher->paused &&
	    (screen != SCREEN_CATALOGUE ||
	     launcher->view != FPLINUX_LAUNCHER_VIEW_GRID ||
	     notice != FPLINUX_LAUNCHER_NOTICE_NONE))
		launcher->marquee_app[0] = '\0';

	hide_stale_bluetooth(launcher);
	/* Remove the clock's own finished modal before changing the base view. */
	if (!fplinux_launcher_clock_is_ringing(&launcher->ringing))
		fplinux_launcher_clock_render(&launcher->ringing);
	fplinux_launcher_tasks_set_blocked(&launcher->tasks, tasks_blocked);
	fplinux_launcher_quick_settings_set_blocked(
		&launcher->quick_settings,
		screen != SCREEN_HOME ||
			notice != FPLINUX_LAUNCHER_NOTICE_NONE ||
			fplinux_launcher_clock_is_ringing(&launcher->ringing));
	if (launcher->bluetooth_prompt.id)
		fplinux_launcher_quick_settings_clear_home_standby(
			&launcher->quick_settings);
	base_ready = hide_stale_notice(launcher);
	if (base_ready)
		sync_catalogue(launcher);
	clear_view(launcher);
	switch (screen) {
	case SCREEN_BLANK:
		break;
	case SCREEN_LOCK:
		draw_lock(launcher);
		legends[FPLINUX_LAUNCHER_LEGEND_CENTRE] = _("Unlock");
		break;
	case SCREEN_APPLICATION:
		legends[FPLINUX_LAUNCHER_LEGEND_LEFT] = launcher->active_left;
		legends[FPLINUX_LAUNCHER_LEGEND_CENTRE] =
			launcher->active_centre;
		legends[FPLINUX_LAUNCHER_LEGEND_RIGHT] = launcher->active_right;
		break;
	case SCREEN_HOME:
		draw_home(launcher);
		legends[FPLINUX_LAUNCHER_LEGEND_LEFT] = _("Tasks");
		legends[FPLINUX_LAUNCHER_LEGEND_CENTRE] = _("Menu");
		if (clock_application(launcher) != SIZE_MAX)
			legends[FPLINUX_LAUNCHER_LEGEND_RIGHT] = _("Clock");
		break;
	case SCREEN_CATALOGUE:
		if (wants_catalogue(launcher) && launcher->catalogue)
			break;
		if (launcher->view == FPLINUX_LAUNCHER_VIEW_GRID ||
		    !launcher->app_count)
			draw_grid(launcher,
				  notice == FPLINUX_LAUNCHER_NOTICE_NONE);
		/* An empty catalogue offers only Back. */
		if (launcher->app_count) {
			legends[FPLINUX_LAUNCHER_LEGEND_LEFT] =
				launcher->view == FPLINUX_LAUNCHER_VIEW_GRID ?
					_("List") :
					_("Icons");
			legends[FPLINUX_LAUNCHER_LEGEND_CENTRE] = _("Open");
		}
		legends[FPLINUX_LAUNCHER_LEGEND_RIGHT] = _("Back");
		break;
	}
	update_clock(launcher);
	fplinux_ui_softkey_bar_set(launcher->ui, launcher->softkeys,
				   legends[FPLINUX_LAUNCHER_LEGEND_LEFT],
				   legends[FPLINUX_LAUNCHER_LEGEND_CENTRE],
				   legends[FPLINUX_LAUNCHER_LEGEND_RIGHT]);
	if (base_ready)
		show_notice(launcher);
	fplinux_launcher_clock_render(&launcher->ringing);
	render_bluetooth(launcher);
	if (launcher->tasks_pending && !tasks_blocked && base_ready) {
		launcher->tasks_pending = false;
		fplinux_launcher_tasks_open(&launcher->tasks);
	}
	schedule_clock(launcher);
}

static void clock_view_changed(void *context)
{
	render(context);
}

static void activate_selected(struct launcher *launcher)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_LAUNCH,
	};
	struct fplinux_launcher_launch layout;
	const struct application *app;
	lv_draw_buf_t *snapshot;
	char text[2 * FPLINUX_UI_SESSION_TEXT_BYTES];
	lv_obj_t *name;

	if (!launcher->app_count)
		return;
	app = &launcher->apps[launcher->selected];
	strcpy(message.app_id, app->id);
	/* Capture off the Wayland path; fast apps never show this temporary view. */
	fplinux_launcher_launch_layout(launcher->spec, &launcher->frame,
				       &layout);
	clear_view(launcher);
	draw_tile(launcher, launcher->body, app->tile, layout.icon,
		  launcher->theme->foreground);
	snprintf(text, sizeof(text), _("Starting “%s”…"), app->name);
	name = label(launcher->body, layout.text, launcher->theme->font,
		     launcher->theme->foreground, text);
	lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
	fplinux_ui_softkey_bar_set(launcher->ui, launcher->softkeys, "", "",
				   _("Cancel"));
	lv_obj_update_layout(fplinux_ui_canvas_object(launcher->canvas));
	/* The base Canvas excludes the catalogue List without disturbing its focus. */
	snapshot = lv_snapshot_take(fplinux_ui_canvas_object(launcher->canvas),
				    LV_COLOR_FORMAT_RGB565);
	if (snapshot && snapshot->header.w == (uint32_t)launcher->frame.width &&
	    snapshot->header.h == (uint32_t)launcher->frame.height) {
		message.frame_fd = fplinux_launcher_launch_fd(
			snapshot->data, snapshot->header.stride,
			launcher->frame.width, launcher->frame.height);
		if (message.frame_fd >= 0) {
			message.has_frame = true;
			message.width = launcher->frame.width;
			message.height = launcher->frame.height;
		}
	}
	if (snapshot)
		lv_draw_buf_destroy(snapshot);
	/* The ordinary catalogue is the real first frame until the 200 ms deadline. */
	render(launcher);
	fplinux_ui_send(launcher->ui, &message);
	if (message.has_frame)
		close(message.frame_fd);
}

/* D-pad keys move the selection; digits 1-9 pick from the page. */
static void move_selection(struct launcher *launcher,
			   const struct fplinux_ui_key *key)
{
	static const struct {
		unsigned int code;
		enum fplinux_launcher_move move;
	} moves[] = {
		{ KEY_UP, FPLINUX_LAUNCHER_MOVE_UP },
		{ KEY_DOWN, FPLINUX_LAUNCHER_MOVE_DOWN },
		{ KEY_LEFT, FPLINUX_LAUNCHER_MOVE_LEFT },
		{ KEY_RIGHT, FPLINUX_LAUNCHER_MOVE_RIGHT },
	};
	size_t columns = fplinux_launcher_columns(launcher->spec);
	size_t rows = (launcher->app_count + columns - 1) / columns;
	struct fplinux_launcher_scroll scroll;

	if (!launcher->app_count)
		return;
	catalogue_scroll(launcher, &scroll);
	for (size_t i = 0; i < sizeof(moves) / sizeof(*moves); ++i)
		if (key->code == moves[i].code) {
			launcher->selected = fplinux_launcher_move(
				launcher->selected, launcher->app_count,
				columns, moves[i].move);
			return;
		}
	if (key->code >= KEY_NUMERIC_1 && key->code <= KEY_NUMERIC_9) {
		size_t index = fplinux_launcher_digit_index(
			fplinux_launcher_first_visible_row(
				&scroll, rows, launcher->scroll_offset),
			columns, (int)(key->code - KEY_NUMERIC_1) + 1,
			launcher->app_count);

		if (index < launcher->app_count)
			launcher->selected = index;
	}
}

/* Close answers a battery notice to the manager, which owns it. */
static void dismiss_battery_notice(struct launcher *launcher)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_DISMISS,
	};

	snprintf(message.notice, sizeof(message.notice), "%s",
		 fplinux_launcher_notice_code(launcher->battery_notice));
	/* Unanswered, the manager would keep the launcher on top. */
	if (!fplinux_ui_send(launcher->ui, &message))
		return;
	launcher->dismissed_notice = launcher->battery_notice;
	launcher->battery_notice = FPLINUX_LAUNCHER_NOTICE_NONE;
}

static void handle_key(struct launcher *launcher,
		       const struct fplinux_ui_key *key)
{
	bool confirm = key->code == KEY_OK;
	bool left = fplinux_ui_is_softkey(key, true);
	bool back = fplinux_ui_is_softkey(key, false);
	enum launcher_screen screen = current_screen(launcher);
	enum fplinux_launcher_notice notice = shown_notice(launcher);

	if (!key->pressed)
		return;
	/* Native Alert owns ringing input, also when allocation must be retried. */
	if (fplinux_launcher_clock_is_ringing(&launcher->ringing))
		return;
	if (fplinux_ui_current(launcher->ui) != launcher->canvas)
		return;
	if (notice != FPLINUX_LAUNCHER_NOTICE_NONE)
		return;
	if (screen != SCREEN_HOME && screen != SCREEN_CATALOGUE) {
		return;
	} else if (screen == SCREEN_HOME) {
		fplinux_launcher_quick_settings_clear_home_standby(
			&launcher->quick_settings);
		if (left || key->code == KEY_TAB) {
			fplinux_launcher_tasks_open(&launcher->tasks);
			return;
		}
		if (key->code == KEY_PICKUP_PHONE) {
			fplinux_launcher_quick_settings_open(
				&launcher->quick_settings);
			return;
		}
		if (fplinux_ui_is_softkey(key, false)) {
			size_t index = clock_application(launcher);

			if (index != SIZE_MAX) {
				launcher->selected = index;
				report_view(launcher, false);
				activate_selected(launcher);
			}
			return;
		}
		if (!confirm)
			return;
		/* Without a working watch, opening the catalogue refreshes it. */
		if (!launcher->watching)
			scan_applications(launcher);
		launcher->view = launcher->presentation;
	} else if (back) {
		launcher->view = FPLINUX_LAUNCHER_VIEW_HOME;
	} else if (left || key->code == KEY_TAB) {
		/* Like its legend, switching needs an app to show. */
		if (!launcher->app_count)
			return;
		launcher->presentation =
			launcher->view == FPLINUX_LAUNCHER_VIEW_GRID ?
				FPLINUX_LAUNCHER_VIEW_LIST :
				FPLINUX_LAUNCHER_VIEW_GRID;
		launcher->view = launcher->presentation;
		launcher->scroll_offset = 0;
	} else if (confirm) {
		activate_selected(launcher);
		return;
	} else {
		move_selection(launcher, key);
	}
	report_view(launcher, false);
	render(launcher);
}

static void canvas_key(struct fplinux_ui *ui, struct fplinux_ui_screen *canvas,
		       const struct fplinux_ui_key *key, void *context)
{
	(void)ui;
	(void)canvas;
	handle_key(context, key);
}

static void clock_tick(lv_timer_t *timer)
{
	struct launcher *launcher = lv_timer_get_user_data(timer);

	update_clock(launcher);
	schedule_clock(launcher);
}

/* Returns whether the paused state changed, which needs a redraw. */
static bool update_paused(struct launcher *launcher)
{
	bool paused = launcher->display == FPLINUX_UI_SESSION_DISPLAY_OFF ||
		      !launcher->visible;

	if (paused == launcher->paused)
		return false;
	launcher->paused = paused;
	if (paused) {
		lv_timer_pause(launcher->clock_timer);
		return true;
	}
	/* The clock may have moved on while the display was off. */
	schedule_clock(launcher);
	lv_timer_resume(launcher->clock_timer);
	return true;
}

/*
 * Unlock hints follow the manager's current reason. Other notices are raised
 * when the reason changes to their code from the previous non-hint reason and
 * stay until Close, so the same code repeated by later ACTIVE messages, also
 * around unlock hints, does not raise them again.
 */
static void receive_reason(struct launcher *launcher, const char *reason)
{
	enum fplinux_launcher_notice notice =
		fplinux_launcher_notice_from_code(reason);

	if (fplinux_launcher_notice_is_unlock_hint(notice)) {
		launcher->hint_notice = notice;
		return;
	}
	launcher->hint_notice = FPLINUX_LAUNCHER_NOTICE_NONE;
	if (notice != FPLINUX_LAUNCHER_NOTICE_NONE &&
	    strcmp(reason, launcher->notice_reason)) {
		if (notice == FPLINUX_LAUNCHER_NOTICE_FAILED)
			fprintf(stderr, "fplinux-launcher: unknown notice %s\n",
				reason);
		launcher->notice = notice;
	}
	copy_message_text(launcher->notice_reason, reason);
}

/*
 * The manager reports the battery notice in every ACTIVE. A notice
 * closed here stays closed until the manager has seen DISMISS, that is until
 * an ACTIVE carries another notice or none.
 */
static void
receive_battery_notice(struct launcher *launcher,
		       const struct fplinux_ui_session_message *message)
{
	enum fplinux_launcher_notice notice =
		fplinux_launcher_notice_from_code(message->notice);

	if (notice != FPLINUX_LAUNCHER_NOTICE_BATTERY_LOW &&
	    notice != FPLINUX_LAUNCHER_NOTICE_BATTERY_CRITICAL)
		notice = FPLINUX_LAUNCHER_NOTICE_NONE;
	if (notice == launcher->dismissed_notice &&
	    notice != FPLINUX_LAUNCHER_NOTICE_NONE)
		notice = FPLINUX_LAUNCHER_NOTICE_NONE;
	else
		launcher->dismissed_notice = FPLINUX_LAUNCHER_NOTICE_NONE;
	launcher->battery_notice = notice;
}

static void receive_active(struct launcher *launcher,
			   const struct fplinux_ui_session_message *message)
{
	bool first = !launcher->session_known;
	bool was_active = launcher->active;
	bool rescan = false;

	launcher->session_known = true;
	launcher->active = message->active_id[0] != '\0';
	launcher->locked = message->locked;
	launcher->status_bar = message->status_bar;
	launcher->clock_presentation = message->clock_presentation;
	launcher->bluetooth_prompt = message->bluetooth_prompt;
	copy_message_text(launcher->active_title, message->title);
	launcher->display = message->display;
	copy_message_text(launcher->active_left, message->left);
	copy_message_text(launcher->active_centre, message->centre);
	copy_message_text(launcher->active_right, message->right);
	receive_reason(launcher, message->reason);
	receive_battery_notice(launcher, message);
	receive_modem(launcher, message);
	if (!fplinux_launcher_clock_update(&launcher->ringing,
					   &message->clock_ring))
		fprintf(stderr, "fplinux-launcher: invalid clock ring\n");
	/*
	 * A launcher restarted after a fullscreen application, a crash or a
	 * language change opens the view the manager last learned about.
	 */
	if (first &&
	    fplinux_launcher_view_from_session(
		    message->launcher_view, message->launcher_catalogue,
		    &launcher->view, &launcher->presentation))
		launcher->reported_view = launcher->view;
	/* EXIT returns to the catalogue, HOME to the home view. */
	if (was_active && !launcher->active) {
		bool home = launcher->home_pending ||
			    (message->tasks_view &&
			     message->launcher_view ==
				     FPLINUX_UI_LAUNCHER_VIEW_HOME);

		launcher->view = home ? FPLINUX_LAUNCHER_VIEW_HOME :
					launcher->presentation;
		launcher->home_pending = false;
		rescan = true;
	}
	if (launcher->active)
		launcher->tasks_pending = false;
	else if (first || was_active)
		launcher->tasks_pending = message->tasks_view;
	/* The watch keeps the catalogue current; see handle_key(). */
	if (rescan && !launcher->watching)
		scan_applications(launcher);
	/* The manager keeps the selection across launcher restarts and apps. */
	if (first || (was_active && !launcher->active)) {
		select_id(launcher, message->selected_id);
		strcpy(launcher->reported_selection, selected_id(launcher));
	}
	update_paused(launcher);
	render(launcher);
	/* Draw after this ACTIVE; the runtime binds its ACK to a new commit. */
	lv_refr_now(NULL);
	if (fplinux_launcher_clock_is_ringing(&launcher->ringing) &&
	    !fplinux_launcher_clock_is_visible(&launcher->ringing))
		return;
	if (message->bluetooth_prompt.id &&
	    (!launcher->bluetooth_alert ||
	     fplinux_ui_current(launcher->ui) != launcher->bluetooth_alert))
		return;
	struct fplinux_ui_session_message ack = {
		.type = FPLINUX_UI_SESSION_ACTIVE_ACK,
		.serial = message->serial,
	};
	fplinux_ui_send(launcher->ui, &ack);
}

static void receive_home(struct launcher *launcher)
{
	launcher->tasks_pending = false;
	fplinux_launcher_tasks_close(&launcher->tasks);
	fplinux_launcher_quick_settings_close(&launcher->quick_settings);
	/* The manager assumes Home once it has sent HOME. */
	launcher->reported_view = FPLINUX_LAUNCHER_VIEW_HOME;
	if (launcher->active) {
		launcher->home_pending = true;
		return;
	}
	launcher->view = FPLINUX_LAUNCHER_VIEW_HOME;
	/* Confirm after any SELECT that crossed HOME on the way. */
	report_view(launcher, true);
	render(launcher);
}

static bool standby_home_available(const struct launcher *launcher)
{
	return current_screen(launcher) == SCREEN_HOME && !launcher->paused &&
	       fplinux_ui_current(launcher->ui) == launcher->canvas &&
	       !fplinux_launcher_clock_is_ringing(&launcher->ringing) &&
	       !launcher->bluetooth_prompt.id &&
	       shown_notice(launcher) == FPLINUX_LAUNCHER_NOTICE_NONE;
}

static void ui_event(struct fplinux_ui *ui,
		     const struct fplinux_ui_event *event, void *context)
{
	struct launcher *launcher = context;
	/* Set for session events only. */
	const struct fplinux_ui_session_message *message = event->session;

	(void)ui;
	if (!launcher->body)
		return;
	if (event->type == FPLINUX_UI_EVENT_VISIBILITY) {
		launcher->visible = event->visible;
		if (update_paused(launcher))
			render(launcher);
	} else if (event->type == FPLINUX_UI_EVENT_RESIZE) {
		resize_view(launcher);
	} else if (event->type == FPLINUX_UI_EVENT_SYSTEM_LEVELS) {
		fplinux_launcher_quick_settings_levels_changed(
			&launcher->quick_settings);
	} else if (event->type != FPLINUX_UI_EVENT_SESSION) {
		return;
	} else if (fplinux_launcher_clock_receive(&launcher->ringing,
						  message)) {
		return;
	} else if (fplinux_launcher_quick_settings_receive(
			   &launcher->quick_settings, message,
			   standby_home_available(launcher))) {
		return;
	} else if (fplinux_launcher_tasks_receive(&launcher->tasks, message)) {
		return;
	} else if (message->type == FPLINUX_UI_SESSION_ACTIVE) {
		receive_active(launcher, message);
	} else if (message->type == FPLINUX_UI_SESSION_HOME) {
		receive_home(launcher);
	} else if (message->type == FPLINUX_UI_SESSION_ERROR) {
		/* An error repeats even when its code matches the last one. */
		launcher->notice_reason[0] = '\0';
		receive_reason(launcher, message->reason);
		render(launcher);
	}
}

static void catalogue_changed(struct fplinux_ui *ui, int fd, short events,
			      void *context)
{
	struct launcher *launcher = context;
	char buffer[4096];

	(void)ui;
	if (!(events & POLLIN))
		return;
	while (read(fd, buffer, sizeof(buffer)) > 0)
		;
	/* Coalesce a package's desktop entry and icons into one reload. */
	lv_timer_reset(launcher->reload_timer);
	lv_timer_resume(launcher->reload_timer);
}

static void reload_catalogue(lv_timer_t *timer)
{
	struct launcher *launcher = lv_timer_get_user_data(timer);

	lv_timer_pause(timer);
	scan_applications(launcher);
	report_view(launcher, false);
	render(launcher);
}

static bool watch_directory(int fd, const char *path)
{
	if (inotify_add_watch(fd, path, FPLINUX_LAUNCHER_WATCH_EVENTS) >= 0)
		return true;
	fprintf(stderr, "fplinux-launcher: cannot watch %s: %s\n", path,
		strerror(errno));
	return false;
}

/* The icon directories that can hold this profile's tiles. */
static bool watch_icon_directories(struct launcher *launcher)
{
	bool watched = false;

	for (size_t i = 0; i < launcher->icons.size_count; ++i) {
		int size = launcher->icons.sizes[i];
		char path[PATH_MAX];

		if (size < launcher->spec->row_icon_size)
			continue;
		snprintf(path, sizeof(path),
			 "/usr/share/icons/hicolor/%dx%d/apps", size, size);
		watched = watch_directory(launcher->inotify_fd, path) ||
			  watched;
	}
	return watched;
}

/*
 * The status clock's line, placed so that its digits are the status-bar
 * item: the ink of a 0, not the font's line box, which has more room above
 * the digits than below them.
 */
static struct fplinux_launcher_rect status_clock_line(struct launcher *launcher)
{
	const lv_font_t *font = launcher->theme->font;
	int line = lv_font_get_line_height(font);
	int ink_top = 0;
	int ink_height = line;
	lv_font_glyph_dsc_t digit;

	if (lv_font_get_glyph_dsc(font, &digit, '0', 0)) {
		ink_height = digit.box_h;
		ink_top = line - font->base_line - digit.ofs_y - digit.box_h;
	}
	return (struct fplinux_launcher_rect){
		.y = fplinux_launcher_status_y(launcher->spec, ink_height) -
		     ink_top,
		.height = line,
	};
}

static void create_view(struct launcher *launcher)
{
	static const char *const status_names[STATUS_GLYPH_COUNT] = {
		[STATUS_WIFI] = "wifi",
		[STATUS_ALARM] = "alarm",
		[STATUS_PLAYBACK] = "music",
	};
	lv_obj_t *screen = fplinux_ui_canvas_object(launcher->canvas);
	const struct fplinux_ui_theme *theme = launcher->theme;
	const struct fplinux_ui_profile_spec *spec = launcher->spec;
	const struct fplinux_launcher_frame *frame = &launcher->frame;
	const void *lock =
		fplinux_ui_glyph(launcher->ui, "lock", FPLINUX_UI_GLYPH_STATUS);
	int lock_x =
		fplinux_launcher_centre(frame->width, spec->status_icon_size);
	int time_width = text_width("00:00", theme->font);
	int unknown_width = text_width("--:--", theme->font);
	lv_obj_t *status_bar = fill(screen,
				    (struct fplinux_launcher_rect){
					    .width = frame->width,
					    .height = frame->status_height,
				    },
				    0, theme->bar);

	/* Launch snapshots capture this complete Canvas, including its background. */
	lv_obj_set_style_bg_color(screen, theme->background, 0);
	lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
	lv_anim_init(&launcher->title_animation);
	lv_anim_set_delay(&launcher->title_animation,
			  FPLINUX_LAUNCHER_MARQUEE_DELAY_MS);
	lv_anim_set_reverse_delay(&launcher->title_animation,
				  FPLINUX_LAUNCHER_MARQUEE_PAUSE_MS);
	lv_anim_set_repeat_delay(&launcher->title_animation,
				 FPLINUX_LAUNCHER_MARQUEE_PAUSE_MS);
	lv_anim_set_repeat_count(&launcher->title_animation, 1);

	launcher->lock_glyph =
		lock ? glyph(status_bar, lock,
			     fplinux_launcher_status_glyph(spec, lock_x),
			     theme->bar_text) :
		       NULL;
	for (int i = 0; i < STATUS_GLYPH_COUNT; ++i) {
		const void *mask = fplinux_ui_glyph(
			launcher->ui, status_names[i], FPLINUX_UI_GLYPH_STATUS);

		launcher->status_glyphs[i] =
			mask ? glyph(status_bar, mask,
				     fplinux_launcher_status_glyph(spec, 0),
				     theme->bar_text) :
			       NULL;
	}
	/* Tabular digits and an unready clock reserve the same space. */
	launcher->status_clock_width =
		time_width > unknown_width ? time_width : unknown_width;
	launcher->status_clock = label(status_bar, status_clock_line(launcher),
				       theme->font, theme->bar_text, "");
	lv_label_set_long_mode(launcher->status_clock, LV_LABEL_LONG_MODE_CLIP);
	create_battery_icon(launcher, status_bar);
	create_signal_icon(launcher, status_bar);
	launcher->status_operator =
		label(status_bar, launcher->signal_layout.label, theme->font,
		      theme->bar_text, launcher->operator_name);
	lv_label_set_long_mode(launcher->status_operator,
			       LV_LABEL_LONG_MODE_CLIP);
	lv_obj_set_hidden(launcher->status_operator, !launcher->operator_name[0]);
	update_signal_icon(launcher);
	fill(screen,
	     (struct fplinux_launcher_rect){
		     .y = frame->status_height - spec->divider_width,
		     .width = frame->width,
		     .height = spec->divider_width,
	     },
	     0, theme->border);
	launcher->body = plain(screen, (struct fplinux_launcher_rect){
					       .y = frame->body_y,
					       .width = frame->width,
					       .height = frame->body_height,
				       });
	launcher->softkeys =
		fplinux_ui_softkey_bar_create(launcher->ui, screen);
	launcher->clock_timer = lv_timer_create(clock_tick, 60000, launcher);
	schedule_clock(launcher);
	if (launcher->paused)
		lv_timer_pause(launcher->clock_timer);
	render(launcher);
}

static void resize_view(struct launcher *launcher)
{
	clear_view(launcher);
	lv_timer_delete(launcher->clock_timer);
	lv_obj_clean(fplinux_ui_canvas_object(launcher->canvas));
	launcher->body = NULL;
	launcher->lock_glyph = NULL;
	launcher->status_operator = NULL;
	memset(launcher->signal_bars, 0, sizeof(launcher->signal_bars));
	memset(&launcher->battery_icon, 0, sizeof(launcher->battery_icon));
	fplinux_launcher_frame(launcher->spec, fplinux_ui_width(launcher->ui),
			       fplinux_ui_height(launcher->ui),
			       &launcher->frame);
	fplinux_launcher_battery_layout(launcher->spec, launcher->frame.width,
					&launcher->battery_layout);
	fplinux_launcher_signal_layout(launcher->spec, launcher->frame.width,
				       &launcher->battery_layout,
				       &launcher->signal_layout);
	create_view(launcher);
}

int main(int argc, char **argv)
{
	struct fplinux_cli cli = {
		.program = "fplinux-launcher",
		.description = "FPLinux keypad home and application catalogue",
	};
	struct launcher launcher = {
		.inotify_fd = -1,
		.view = FPLINUX_LAUNCHER_VIEW_HOME,
		.reported_view = FPLINUX_LAUNCHER_VIEW_HOME,
		.visible = true,
		.display = FPLINUX_UI_SESSION_DISPLAY_ON,
		.status_bar.battery = -1,
	};
	enum fplinux_cli_result parsed = fplinux_cli_parse(&cli, argc, argv);
	int result;

	if (parsed != FPLINUX_CLI_READY)
		return parsed;
	launcher.desktop_dir = getenv("FPLINUX_UI_DESKTOP_DIR");
	if (!launcher.desktop_dir || !launcher.desktop_dir[0])
		launcher.desktop_dir = "/usr/share/applications";
	launcher.ui =
		fplinux_ui_open("org.fplinux.launcher", ui_event, &launcher);
	if (!launcher.ui) {
		perror("fplinux-launcher: open UI");
		return 1;
	}
	launcher.theme = fplinux_ui_theme(launcher.ui);
	launcher.spec = fplinux_ui_profile_spec(
		fplinux_ui_metrics(launcher.ui)->profile);
	/* A profile this launcher's table does not know: the one that fits. */
	if (!launcher.spec)
		launcher.spec =
			fplinux_ui_profile_spec(fplinux_ui_profile_for_screen(
				fplinux_ui_width(launcher.ui),
				fplinux_ui_height(launcher.ui)));
	fplinux_launcher_frame(launcher.spec, fplinux_ui_width(launcher.ui),
			       fplinux_ui_height(launcher.ui), &launcher.frame);
	fplinux_launcher_battery_layout(launcher.spec, launcher.frame.width,
					&launcher.battery_layout);
	fplinux_launcher_icons_init(&launcher.icons);
	fplinux_launcher_signal_layout(launcher.spec, launcher.frame.width,
				       &launcher.battery_layout,
				       &launcher.signal_layout);
	launcher.signal = -1;
	launcher.app_glyph =
		fplinux_ui_glyph(launcher.ui, "app", FPLINUX_UI_GLYPH_ROW);
	launcher.canvas = fplinux_ui_canvas_new(launcher.ui, NULL);
	if (!launcher.canvas) {
		perror("fplinux-launcher: create Canvas");
		fplinux_ui_close(launcher.ui);
		return 1;
	}
	fplinux_ui_canvas_set_key_handler(launcher.canvas, canvas_key,
					  &launcher);
	fplinux_ui_canvas_set_key_repeat(launcher.canvas,
					 FPLINUX_UI_CANVAS_REPEAT_NAVIGATION);
	fplinux_ui_push(launcher.ui, launcher.canvas);
	fplinux_launcher_tasks_init(
		&launcher.tasks, launcher.ui,
		&(const struct fplinux_launcher_tasks_listener){
			.icon = task_icon,
			.view_changed = tasks_view_changed,
			.context = &launcher,
		});
	fplinux_launcher_clock_init(&launcher.ringing, launcher.ui,
				    clock_view_changed, &launcher);
	fplinux_launcher_quick_settings_init(
		&launcher.quick_settings, launcher.ui,
		&(const struct fplinux_launcher_quick_settings_listener){
			.view_changed = quick_settings_view_changed,
			.context = &launcher,
		});
	/* The profile's presentation until the first ACTIVE names one. */
	launcher.presentation = launcher.spec->catalogue_list ?
					FPLINUX_LAUNCHER_VIEW_LIST :
					FPLINUX_LAUNCHER_VIEW_GRID;
	launcher.reload_timer = lv_timer_create(
		reload_catalogue, FPLINUX_LAUNCHER_RELOAD_DELAY_MS, &launcher);
	if (launcher.reload_timer)
		lv_timer_pause(launcher.reload_timer);
	launcher.inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	/* Watch before the first scan so that no installed file is missed. */
	if (launcher.reload_timer && launcher.inotify_fd >= 0) {
		bool desktop = watch_directory(launcher.inotify_fd,
					       launcher.desktop_dir);
		bool icons = watch_icon_directories(&launcher);

		launcher.watching = desktop;
		if ((desktop || icons) &&
		    !fplinux_ui_watch_fd(launcher.ui, launcher.inotify_fd,
					 POLLIN, catalogue_changed,
					 &launcher)) {
			perror("fplinux-launcher: watch catalogue");
			result = -1;
			goto done;
		}
	}
	scan_applications(&launcher);
	create_view(&launcher);
	result = fplinux_ui_run(launcher.ui);
done:
	if (launcher.inotify_fd >= 0)
		close(launcher.inotify_fd);
	fplinux_ui_close(launcher.ui);
	/* Closing the UI deleted every image that borrowed these buffers. */
	release_icons(&launcher);
	return result < 0 ? 1 : 0;
}
