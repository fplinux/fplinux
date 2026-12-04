/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-bluez-adapter.h"
#include "fplinux-language.h"
#include "fplinux-multitap.h"
#include "fplinux-system-info.h"
#include "settings-core.h"
#include "settings-bluetooth.h"
#include "settings-ssh.h"
#include "settings-wifi.h"
#include "fplinux-cli.h"

#include <fplinux/fplinux-ui.h>
#include <fplinux/fplinux-ui-locale.h>
#include <fplinux/fplinux-ui-menu.h>
#include <fplinux/fplinux-ui-screen.h>
#include <fplinux/fplinux-ui-session.h>
#include <fplinux/fplinux-ui-system.h>
#include <libintl.h>
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/utsname.h>
#include <time.h>

#define APP_ID "org.fplinux.settings"
#define ARRAY_SIZE(array) (sizeof(array) / sizeof((array)[0]))
#define LANGUAGE_COUNT_MAX 16
#define _(text) gettext(text)
/* Marks text for translation where it is stored; _() translates on use. */
#define N_(text) text
/*
 * As N_() with a context, for an English word that needs another Russian
 * form under another noun; translate() looks it up (musl has no pgettext).
 */
#define NC_(context, text) context "\004" text

enum command {
	COMMAND_BACK,
	COMMAND_SAVE,
	COMMAND_CANCEL,
	COMMAND_LEAVE,
	COMMAND_CLOSE,
	COMMAND_CHANGE,
};

/* In this order; the two radio rows follow their own availability. */
enum root_row {
	ROOT_DISPLAY,
	ROOT_SOUND,
	ROOT_BLUETOOTH,
	ROOT_WIFI,
	ROOT_TIME_LANGUAGE,
	ROOT_INPUT,
	ROOT_ABOUT,
	ROOT_SSH,
	ROOT_COUNT,
};

enum sound_row {
	SOUND_MEDIA,
	SOUND_ALARM,
	SOUND_OUTPUT,
};

enum sound_class {
	SOUND_CLASS_MEDIA,
	SOUND_CLASS_ALARM,
	SOUND_CLASSES,
};

enum display_row {
	DISPLAY_BRIGHTNESS,
	DISPLAY_SCREEN_OFF,
	DISPLAY_AUTO_LOCK,
	DISPLAY_THEME,
	DISPLAY_AUTOSLEEP,
};

enum time_language_row {
	TIME_LANGUAGE_DATE_TIME,
	TIME_LANGUAGE_LANGUAGE,
};

enum leave_destination {
	LEAVE_BACK,
	LEAVE_ROOT,
	LEAVE_CLOSE,
};

struct choice {
	const char *title;
	enum fplinux_ui_setting_kind setting;
	const int *values;
	const char *const *labels;
	size_t count;
};

static const struct {
	enum fplinux_audio_route route;
	const char *label;
} output_routes[] = {
	{ FPLINUX_AUDIO_ROUTE_AUTO, N_("Automatic") },
	{ FPLINUX_AUDIO_ROUTE_SPEAKER, N_("Speaker") },
	{ FPLINUX_AUDIO_ROUTE_HEADPHONES, N_("Wired headphones") },
	{ FPLINUX_AUDIO_ROUTE_BLUETOOTH, N_("Bluetooth audio") },
};

static const char *const screen_off_labels[] = {
	N_("15 s"), N_("30 s"), N_("1 min"), N_("2 min"), N_("5 min"),
};
static const char *const auto_lock_labels[] = {
	NC_("auto-lock", "Off"),
	N_("Immediately"),
	N_("5 s"),
	N_("30 s"),
	N_("1 min"),
	N_("5 min"),
};

_Static_assert(ARRAY_SIZE(screen_off_labels) ==
		       FPLINUX_SETTINGS_SCREEN_OFF_COUNT,
	       "each screen timeout choice has a label");
_Static_assert(ARRAY_SIZE(auto_lock_labels) == FPLINUX_SETTINGS_AUTO_LOCK_COUNT,
	       "each auto-lock choice has a label");

/* Indexed by enum fplinux_ui_theme_kind. */
static const int theme_values[] = {
	[FPLINUX_UI_THEME_LIGHT] = FPLINUX_UI_SESSION_THEME_LIGHT,
	[FPLINUX_UI_THEME_DARK] = FPLINUX_UI_SESSION_THEME_DARK,
};
static const char *const theme_labels[] = {
	[FPLINUX_UI_THEME_LIGHT] = NC_("theme", "Light"),
	[FPLINUX_UI_THEME_DARK] = NC_("theme", "Dark"),
};

static const struct choice screen_off_choice = {
	N_("Screen timeout"),
	FPLINUX_UI_SETTING_SCREEN_OFF,
	fplinux_settings_screen_off_values,
	screen_off_labels,
	FPLINUX_SETTINGS_SCREEN_OFF_COUNT,
};
static const struct choice auto_lock_choice = {
	N_("Auto-lock"),
	FPLINUX_UI_SETTING_AUTO_LOCK,
	fplinux_settings_auto_lock_values,
	auto_lock_labels,
	FPLINUX_SETTINGS_AUTO_LOCK_COUNT,
};
static const struct choice theme_choice = {
	N_("Theme"),  FPLINUX_UI_SETTING_THEME, theme_values,
	theme_labels, ARRAY_SIZE(theme_values),
};

static const char *const autosleep_labels[] = {
	[FPLINUX_UI_AUTOSLEEP_OFF] = N_("Off"),
	[FPLINUX_UI_AUTOSLEEP_NORMAL] = N_("Normal"),
	[FPLINUX_UI_AUTOSLEEP_DEEP] = N_("Deep (experimental)"),
};

enum notice {
	NOTICE_UNAVAILABLE,
	NOTICE_NOT_SAVED,
	NOTICE_FAILED,
	NOTICE_TIME_FAILED,
};

static const char *const notice_titles[] = {
	[NOTICE_UNAVAILABLE] = N_("Unavailable"),
	[NOTICE_NOT_SAVED] = N_("Not saved"),
	[NOTICE_FAILED] = N_("Not changed"),
	[NOTICE_TIME_FAILED] = N_("Date and time"),
};
static const char *const notice_texts[] = {
	[NOTICE_UNAVAILABLE] =
		N_("This setting is unavailable now. Try again later."),
	[NOTICE_NOT_SAVED] = N_(
		"The setting is applied for this session. It was not saved."),
	[NOTICE_FAILED] = N_("The setting was not changed. Try again."),
	[NOTICE_TIME_FAILED] = N_("Check the date and time. Try again."),
};

struct settings_app {
	struct fplinux_ui *ui;
	/* Screens in the stack that the application updates; NULL if not. */
	struct fplinux_ui_screen *root;
	struct fplinux_ui_screen *about;
	struct fplinux_ui_screen *display;
	struct fplinux_ui_screen *sound;
	struct fplinux_ui_screen *time_language;
	struct fplinux_ui_screen *input;
	struct fplinux_ui_screen *choice_list;
	struct fplinux_ui_screen *brightness_form;
	struct fplinux_ui_screen *volume_form;
	struct fplinux_ui_screen *date_form;
	struct fplinux_ui_screen *leave_alert;
	struct fplinux_ui_screen *change_alert;
	struct fplinux_ui_screen *notice_screen;
	struct fplinux_ui_screen *date_warning;
	enum leave_destination leave_destination;
	bool root_requested;
	bool notice_open;
	enum notice notice;
	struct fplinux_storage_result notice_storage;
	enum fplinux_ui_setting_kind notice_setting;

	/* Values reported by the manager; 0 or the list size when unknown. */
	unsigned int brightness;
	bool brightness_unavailable;
	unsigned int volume[SOUND_CLASSES];
	bool volume_known[SOUND_CLASSES];
	enum sound_class volume_class;
	size_t volume_gauge;
	bool volume_previewing;
	bool volume_pending;
	struct choice output_choice;
	int output_values[ARRAY_SIZE(output_routes)];
	const char *output_labels[ARRAY_SIZE(output_routes)];
	unsigned int available_outputs;
	char bluetooth_address[FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES];
	size_t output;
	enum fplinux_audio_route output_route;
	bool output_known;
	size_t screen_off;
	size_t auto_lock;
	struct choice autosleep_choice;
	int autosleep_values[ARRAY_SIZE(autosleep_labels)];
	const char *autosleep_options[ARRAY_SIZE(autosleep_labels)];
	unsigned int autosleep_modes;
	enum fplinux_ui_autosleep_mode autosleep;
	bool autosleep_known;
	bool autosleep_row;

	/* The open choice list; a NULL choice is a language list. */
	const struct choice *choice;
	bool choice_pending;
	bool choice_requery;
	bool unsaved;
	struct fplinux_ui_setting requested_setting;
	bool input_language;
	bool input_unavailable;
	/* The theme the screens were built in; a new one rebuilds them. */
	enum fplinux_ui_theme_kind theme;
	char locale[FPLINUX_LANGUAGE_CODE_BYTES];
	char languages[LANGUAGE_COUNT_MAX][FPLINUX_LANGUAGE_CODE_BYTES];
	size_t language_count;

	/*
	 * Brightness: Left and Right preview a level that the manager does not
	 * store; it restores the stored level when the preview ends, also when
	 * this application exits or crashes. Save stores the level.
	 */
	size_t gauge_item;
	bool previewing;

	struct fplinux_bluez_adapter *bluetooth;
	struct fplinux_settings_bluetooth *bluetooth_view;
	lv_timer_t *bluetooth_send_timer;
	uint64_t bluetooth_send_deadline;
	uint32_t bluetooth_send_request;
	char bluetooth_send_path[FPLINUX_UI_SESSION_PATH_BYTES];
	bool bluetooth_receive_ready;
	bool bluetooth_row;
	struct fplinux_settings_wifi *wifi;
	bool wifi_row;
	struct fplinux_settings_ssh *ssh;

	/* Date and time: an item follows the clock until the user edits it. */
	size_t date_item;
	size_t time_item;
	size_t date_save_item;
	size_t current_time_item;
	bool date_show_current;
	bool date_edited;
	bool time_edited;
	bool date_pending;
	uint64_t date_revision;
	uint64_t sent_date_revision;
	struct fplinux_ui_setting_time sent_time;
	/* Updates the form or the Date and time row at each new minute. */
	lv_timer_t *clock_timer;
};

static void show_notice(struct settings_app *app);
static void return_root(struct settings_app *app);
static void show_sound(struct settings_app *app);

static enum fplinux_ui_setting_kind volume_setting_kind(enum sound_class class,
							bool preview)
{
	if (class == SOUND_CLASS_ALARM)
		return preview ? FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW :
				 FPLINUX_UI_SETTING_ALARM_VOLUME;
	return preview ? FPLINUX_UI_SETTING_VOLUME_PREVIEW :
			 FPLINUX_UI_SETTING_VOLUME;
}

static bool send_setting(struct settings_app *app,
			 enum fplinux_ui_setting_kind kind,
			 enum fplinux_ui_setting_operation operation,
			 union fplinux_ui_setting_value value);

static void end_volume_preview(struct settings_app *app)
{
	if (!app->volume_previewing)
		return;
	send_setting(app, volume_setting_kind(app->volume_class, true),
		     FPLINUX_UI_SETTING_CANCEL,
		     (union fplinux_ui_setting_value){ 0 });
	app->volume_previewing = false;
}

static void add_back_command(struct settings_app *app,
			     struct fplinux_ui_screen *screen)
{
	const struct fplinux_ui_command back = {
		.id = COMMAND_BACK,
		.type = FPLINUX_UI_COMMAND_BACK,
		.icon = fplinux_ui_glyph(app->ui, "back", FPLINUX_UI_GLYPH_ROW),
	};

	fplinux_ui_screen_add_command(screen, &back);
}

static bool send_setting(struct settings_app *app,
			 enum fplinux_ui_setting_kind kind,
			 enum fplinux_ui_setting_operation operation,
			 union fplinux_ui_setting_value value)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.setting = { .kind = kind,
			     .operation = operation,
			     .value = value },
	};

	if (!fplinux_ui_send(app->ui, &message)) {
		perror("fplinux-settings: send SETTING");
		return false;
	}
	return true;
}

static void query_setting(struct settings_app *app,
			  enum fplinux_ui_setting_kind kind)
{
	send_setting(app, kind, FPLINUX_UI_SETTING_GET,
		     (union fplinux_ui_setting_value){ 0 });
}

static void send_level(struct settings_app *app,
		       enum fplinux_ui_setting_kind kind,
		       enum fplinux_ui_setting_operation operation, int level)
{
	send_setting(app, kind, operation,
		     (union fplinux_ui_setting_value){ .level = level });
}

static void end_preview(struct settings_app *app)
{
	if (!app->previewing)
		return;
	send_setting(app, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
		     FPLINUX_UI_SETTING_CANCEL,
		     (union fplinux_ui_setting_value){ 0 });
	app->previewing = false;
}

/* gettext() for N_() and NC_() keys: a missing translation shows the text. */
static const char *translate(const char *key)
{
	const char *text = gettext(key);
	const char *separator;

	if (text != key)
		return text;
	separator = strchr(key, '\004');
	return separator ? separator + 1 : key;
}

static const char *choice_label(const struct choice *choice, size_t index)
{
	return index < choice->count ? translate(choice->labels[index]) : "";
}

struct output_row {
	const char *label;
	const char *detail;
};

static struct output_row output_row(const struct settings_app *app,
				    size_t index)
{
	const struct choice *choice = &app->output_choice;

	if (index >= choice->count)
		return (struct output_row){ .label = _("Unavailable") };
	if (choice->values[index] == FPLINUX_AUDIO_ROUTE_BLUETOOTH &&
	    app->bluetooth && app->bluetooth_address[0]) {
		for (size_t i = 0;
		     i < fplinux_bluez_adapter_device_count(app->bluetooth);
		     ++i) {
			const struct fplinux_bluez_device *device =
				fplinux_bluez_adapter_device_at(app->bluetooth,
								i);

			if (strcasecmp(device->address, app->bluetooth_address))
				continue;
			const char *name = device->alias[0] ? device->alias :
							      device->name;

			if (*name)
				return (struct output_row){
					.label = name, .detail = _("Bluetooth")
				};
			break;
		}
	}
	return (struct output_row){ .label = choice_label(choice, index) };
}

static void append_choice_row(const struct settings_app *app,
			      struct fplinux_ui_screen *list,
			      const struct choice *choice, size_t index)
{
	if (choice == &app->output_choice) {
		struct output_row row = output_row(app, index);

		fplinux_ui_list_append(list, row.label, row.detail);
	} else {
		fplinux_ui_list_append(list, choice_label(choice, index), NULL);
	}
}

static enum fplinux_ui_theme_kind theme_kind(const struct settings_app *app)
{
	return fplinux_ui_theme(app->ui)->kind;
}

static size_t option_index(const struct choice *choice, int value)
{
	for (size_t i = 0; i < choice->count; ++i)
		if (choice->values[i] == value)
			return i;
	return choice->count;
}

/* The value a choice list marks: the index of the manager's value. */
static size_t choice_current(const struct settings_app *app,
			     const struct choice *choice)
{
	if (choice == &screen_off_choice)
		return app->screen_off;
	if (choice == &auto_lock_choice)
		return app->auto_lock;
	if (choice == &app->output_choice)
		return app->output;
	if (choice == &app->autosleep_choice)
		return app->autosleep_known ?
			       option_index(choice, app->autosleep) :
			       choice->count;
	return (size_t)theme_kind(app);
}

static union fplinux_ui_setting_value choice_value(const struct choice *choice,
						   size_t index)
{
	int option = choice->values[index];

	if (choice->setting == FPLINUX_UI_SETTING_AUDIO_OUTPUT)
		return (union fplinux_ui_setting_value){ .route = option };
	if (choice->setting == FPLINUX_UI_SETTING_THEME)
		return (union fplinux_ui_setting_value){ .theme = option };
	if (choice->setting == FPLINUX_UI_SETTING_AUTOSLEEP)
		return (union fplinux_ui_setting_value){ .autosleep = option };
	return (union fplinux_ui_setting_value){ .seconds = option };
}

/* A system glyph at the left of a row; rows go without when it is missing. */
static void set_glyph(struct settings_app *app, struct fplinux_ui_screen *list,
		      size_t index, const char *name)
{
	const void *glyph =
		fplinux_ui_glyph(app->ui, name, FPLINUX_UI_GLYPH_ROW);

	if (glyph)
		fplinux_ui_list_set_icon(list, index, glyph,
					 FPLINUX_UI_LIST_ICON_IMAGE);
}

/* The current system language by its own name, as the language list shows. */
static void language_name(const char *code, char *name, size_t size)
{
	struct fplinux_language language;

	if (fplinux_language_load(FPLINUX_LANGUAGE_DIRECTORY, code, &language))
		snprintf(name, size, "%s", language.name);
	else
		snprintf(name, size, "%s", code);
}

static void show_clock(struct settings_app *app);
static void schedule_clock(struct settings_app *app);

/*
 * Pops the top screen, which the runtime then deletes, and forgets it. The
 * screen below shows the current time at once if it shows the clock.
 */
static void close_screen(struct settings_app *app,
			 struct fplinux_ui_screen **screen)
{
	if (screen == &app->choice_list)
		app->choice_pending = false;
	*screen = NULL;
	fplinux_ui_pop(app->ui);
	show_clock(app);
	schedule_clock(app);
}

static struct fplinux_ui_screen *new_list(struct settings_app *app,
					  const char *title,
					  enum fplinux_ui_list_kind kind,
					  fplinux_ui_command_cb command,
					  fplinux_ui_change_cb change)
{
	struct fplinux_ui_screen *list =
		fplinux_ui_list_new(app->ui, title, kind);

	if (!list) {
		perror("fplinux-settings: list");
		return NULL;
	}
	/* OK on a menu row opens it; the system names that "Select". */
	if (kind == FPLINUX_UI_LIST_IMPLICIT)
		fplinux_ui_list_set_select_label(list, _("Open"));
	add_back_command(app, list);
	fplinux_ui_screen_set_listener(list, command, change, app);
	return list;
}

static struct fplinux_ui_screen *new_form(struct settings_app *app,
					  const char *title)
{
	struct fplinux_ui_screen *form = fplinux_ui_form_new(app->ui, title);

	if (!form)
		perror("fplinux-settings: form");
	return form;
}

/* Choice lists: the radio marker shows the current value. */

static void show_choice_state(struct settings_app *app)
{
	size_t count = app->choice ? app->choice->count : app->language_count;
	size_t current = app->choice ? choice_current(app, app->choice) : count;
	const char *locale = app->input_language ?
				     fplinux_ui_input_locale(app->ui) :
				     fplinux_ui_locale(app->ui);

	if (!app->choice_list)
		return;
	if (!app->choice)
		for (size_t i = 0; i < count; ++i)
			if (!strcmp(app->languages[i], locale))
				current = i;
	for (size_t i = 0; i < count; ++i)
		fplinux_ui_list_set_selected(app->choice_list, i, i == current);
	fplinux_ui_list_set_select_label(app->choice_list,
					 app->choice_pending ? "" : NULL);
	fplinux_ui_screen_set_header_status(
		app->choice_list, app->choice_pending ? _("Applying…") : NULL,
		NULL);
	if (app->choice_pending)
		fplinux_ui_screen_remove_command(app->choice_list,
						 COMMAND_BACK);
	else
		add_back_command(app, app->choice_list);
}

static void change_command(struct fplinux_ui *ui,
			   struct fplinux_ui_screen *alert, int command_id,
			   void *context)
{
	struct settings_app *app = context;

	(void)ui;
	(void)alert;
	app->change_alert = NULL;
	if (command_id == COMMAND_CHANGE) {
		app->choice_pending = true;
		if (!send_setting(app, app->requested_setting.kind,
				  FPLINUX_UI_SETTING_SET,
				  app->requested_setting.value))
			app->choice_pending = false;
	}
	show_choice_state(app);
	if (command_id != COMMAND_CHANGE && app->choice_list) {
		size_t count = app->choice ? app->choice->count :
					     app->language_count;

		for (size_t i = 0; i < count; ++i)
			if (fplinux_ui_list_is_selected(app->choice_list, i))
				fplinux_ui_list_set_focused(app->choice_list,
							    i);
	}
}

static void confirm_change(struct settings_app *app,
			   enum fplinux_ui_setting_kind kind,
			   union fplinux_ui_setting_value value,
			   const char *title)
{
	const struct fplinux_ui_command change = {
		.id = COMMAND_CHANGE,
		.type = FPLINUX_UI_COMMAND_SCREEN,
		.label = _("Change"),
		.direct = true,
		.icon = fplinux_ui_glyph(app->ui, "edit", FPLINUX_UI_GLYPH_ROW),
	};
	const struct fplinux_ui_command cancel = {
		.id = COMMAND_CANCEL,
		.type = FPLINUX_UI_COMMAND_CANCEL,
		.label = NULL,
		.icon = fplinux_ui_glyph(app->ui, "cancel",
					 FPLINUX_UI_GLYPH_ROW),
	};
	struct fplinux_ui_screen *alert = fplinux_ui_alert_new(
		app->ui, FPLINUX_UI_ALERT_CONFIRMATION, title,
		_("Changing this setting closes other apps. Unsaved changes may be lost."),
		0);

	if (!alert)
		return;
	app->change_alert = alert;
	app->requested_setting =
		(struct fplinux_ui_setting){ .kind = kind, .value = value };
	fplinux_ui_screen_add_command(alert, &change);
	fplinux_ui_screen_add_command(alert, &cancel);
	fplinux_ui_screen_set_listener(alert, change_command, NULL, app);
	fplinux_ui_push(app->ui, alert);
}

static void choice_changed(struct fplinux_ui *ui,
			   struct fplinux_ui_screen *list, size_t index,
			   void *context)
{
	struct settings_app *app = context;
	const struct choice *choice = app->choice;
	size_t current = choice_current(app, choice);

	(void)ui;
	(void)list;
	show_choice_state(app);
	if (app->choice_pending)
		return;
	/*
	 * A new theme keeps this screen until the reply rebuilds it, so the
	 * parent is never shown briefly in the previous theme.
	 */
	if (index != current && choice == &theme_choice) {
		confirm_change(app, choice->setting,
			       choice_value(choice, index), _("Theme"));
		return;
	}
	if (index != current || app->unsaved)
		send_setting(app, choice->setting, FPLINUX_UI_SETTING_SET,
			     choice_value(choice, index));
	close_screen(app, &app->choice_list);
}

static void choice_command(struct fplinux_ui *ui,
			   struct fplinux_ui_screen *list, int command_id,
			   void *context)
{
	struct settings_app *app = context;

	(void)ui;
	(void)list;
	/* The reply finishes a pending change in its new theme or language. */
	if (command_id == COMMAND_BACK && !app->choice_pending)
		close_screen(app, &app->choice_list);
}

static void open_choice(struct settings_app *app, const struct choice *choice,
			size_t current)
{
	struct fplinux_ui_screen *list =
		new_list(app, _(choice->title), FPLINUX_UI_LIST_EXCLUSIVE,
			 choice_command, choice_changed);

	if (!list)
		return;
	for (size_t i = 0; i < choice->count; i++)
		append_choice_row(app, list, choice, i);
	if (current < choice->count) {
		fplinux_ui_list_set_selected(list, current, true);
		fplinux_ui_list_set_focused(list, current);
	}
	app->choice = choice;
	app->choice_list = list;
	fplinux_ui_push(app->ui, list);
}

/* The language list: installed system languages, each in its own name. */

static void language_changed(struct fplinux_ui *ui,
			     struct fplinux_ui_screen *list, size_t index,
			     void *context)
{
	struct settings_app *app = context;
	const char *current = app->input_language ?
				      fplinux_ui_input_locale(app->ui) :
				      fplinux_ui_locale(app->ui);
	enum fplinux_ui_setting_kind kind =
		app->input_language ? FPLINUX_UI_SETTING_INPUT_LOCALE :
				      FPLINUX_UI_SETTING_LOCALE;
	union fplinux_ui_setting_value value = { 0 };

	(void)ui;
	(void)list;
	show_choice_state(app);
	if (app->choice_pending)
		return;
	/* The reply switches the language; see apply_setting(). */
	if (index < app->language_count) {
		bool changed = strcmp(app->languages[index], current) != 0;

		strcpy(value.locale, app->languages[index]);
		if (changed && !app->input_language) {
			confirm_change(app, kind, value, _("Language"));
			return;
		}
		if (changed || app->unsaved)
			send_setting(app, kind, FPLINUX_UI_SETTING_SET, value);
	}
	close_screen(app, &app->choice_list);
}

static int compare_language_codes(const void *left, const void *right)
{
	return strcmp(left, right);
}

static void open_language(struct settings_app *app, bool input)
{
	char codes[LANGUAGE_COUNT_MAX][FPLINUX_LANGUAGE_CODE_BYTES];
	size_t count = fplinux_language_list(FPLINUX_LANGUAGE_DIRECTORY, codes,
					     LANGUAGE_COUNT_MAX);
	struct fplinux_language language;
	struct fplinux_multitap_languages input_languages;
	const char *current = input ? fplinux_ui_input_locale(app->ui) :
				      fplinux_ui_locale(app->ui);
	struct fplinux_ui_screen *list = new_list(
		app, input ? _("Input language") : _("Language"),
		FPLINUX_UI_LIST_EXCLUSIVE, choice_command, language_changed);

	if (!list)
		return;
	if (input) {
		fplinux_multitap_load_languages(
			&input_languages, FPLINUX_LANGUAGE_DIRECTORY, current);
		count = input_languages.count;
		for (size_t i = 0; i < count; i++)
			memcpy(codes[i], input_languages.language[i].code,
			       sizeof(codes[i]));
		qsort(codes, count, sizeof(codes[0]), compare_language_codes);
	}
	if (count > LANGUAGE_COUNT_MAX)
		count = LANGUAGE_COUNT_MAX;
	app->language_count = 0;
	for (size_t i = 0; i < count; i++) {
		size_t row = app->language_count;

		if (!fplinux_language_load(FPLINUX_LANGUAGE_DIRECTORY, codes[i],
					   &language) ||
		    !(input ? language.input : language.system))
			continue;
		memcpy(app->languages[row], codes[i], sizeof(codes[i]));
		fplinux_ui_list_append(list, language.name, NULL);
		if (!strcmp(codes[i], current)) {
			fplinux_ui_list_set_selected(list, row, true);
			fplinux_ui_list_set_focused(list, row);
		}
		app->language_count++;
	}
	app->choice = NULL;
	app->input_language = input;
	app->choice_list = list;
	fplinux_ui_push(app->ui, list);
}

/* Brightness: Left and Right move the gauge and preview the level. */

static void brightness_changed(struct fplinux_ui *ui,
			       struct fplinux_ui_screen *form, size_t index,
			       void *context)
{
	struct settings_app *app = context;
	int level = fplinux_ui_form_get_value(form, index);

	(void)ui;
	if (index == app->gauge_item && level > 0) {
		send_level(app, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
			   FPLINUX_UI_SETTING_PREVIEW, level);
		app->previewing = true;
	}
}

static void brightness_command(struct fplinux_ui *ui,
			       struct fplinux_ui_screen *form, int command_id,
			       void *context)
{
	struct settings_app *app = context;
	int level = fplinux_ui_form_get_value(form, app->gauge_item);

	(void)ui;
	if (command_id == COMMAND_SAVE) {
		/* Storing the level also ends the preview. */
		if (level > 0)
			send_level(app, FPLINUX_UI_SETTING_BRIGHTNESS,
				   FPLINUX_UI_SETTING_SET, level);
		app->previewing = false;
	} else if (command_id == COMMAND_CANCEL) {
		end_preview(app);
	} else {
		return;
	}
	close_screen(app, &app->brightness_form);
}

static void open_brightness(struct settings_app *app)
{
	const struct fplinux_ui_command save = {
		.id = COMMAND_SAVE,
		.type = FPLINUX_UI_COMMAND_OK,
		.label = _("Save"),
		.priority = 0,
		.icon = fplinux_ui_glyph(app->ui, "save", FPLINUX_UI_GLYPH_ROW),
	};
	const struct fplinux_ui_command cancel = {
		.id = COMMAND_CANCEL,
		.type = FPLINUX_UI_COMMAND_CANCEL,
		.label = NULL,
		.priority = 0,
		.icon = fplinux_ui_glyph(app->ui, "cancel",
					 FPLINUX_UI_GLYPH_ROW),
	};
	struct fplinux_ui_screen *form = new_form(app, _("Brightness"));

	if (!form)
		return;
	app->gauge_item = fplinux_ui_form_append_gauge(
		form, _("Level"), FPLINUX_SETTINGS_BRIGHTNESS_MIN,
		FPLINUX_SETTINGS_BRIGHTNESS_MAX, (int)app->brightness, true);
	fplinux_ui_form_append_string(
		form, NULL, _("Left/Right: preview. Save keeps the level."));
	fplinux_ui_screen_add_command(form, &save);
	fplinux_ui_screen_add_command(form, &cancel);
	fplinux_ui_screen_set_listener(form, brightness_command,
				       brightness_changed, app);
	app->previewing = false;
	app->brightness_form = form;
	fplinux_ui_push(app->ui, form);
}

static void volume_changed(struct fplinux_ui *ui,
			   struct fplinux_ui_screen *form, size_t index,
			   void *context)
{
	struct settings_app *app = context;
	int level = fplinux_ui_form_get_value(form, index);

	(void)ui;
	if (index != app->volume_gauge || level < 0 || app->volume_pending)
		return;
	send_level(app, volume_setting_kind(app->volume_class, true),
		   FPLINUX_UI_SETTING_PREVIEW, level);
	app->volume_previewing = true;
}

static void volume_command(struct fplinux_ui *ui,
			   struct fplinux_ui_screen *form, int command_id,
			   void *context)
{
	struct settings_app *app = context;

	(void)ui;
	if (app->volume_pending)
		return;
	if (command_id == COMMAND_SAVE) {
		/* Commit the manager's latest level, including physical key steps. */
		app->volume_pending = send_setting(
			app,
			app->volume_class == SOUND_CLASS_MEDIA ?
				FPLINUX_UI_SETTING_VOLUME_COMMIT :
				FPLINUX_UI_SETTING_ALARM_VOLUME_COMMIT,
			FPLINUX_UI_SETTING_COMMIT,
			(union fplinux_ui_setting_value){ 0 });
		if (app->volume_pending)
			fplinux_ui_screen_set_header_status(form, _("Saving…"),
							    NULL);
	} else if (command_id == COMMAND_CANCEL) {
		end_volume_preview(app);
		close_screen(app, &app->volume_form);
	}
}

static void open_volume(struct settings_app *app, enum sound_class class)
{
	const struct fplinux_ui_command save = {
		.id = COMMAND_SAVE,
		.type = FPLINUX_UI_COMMAND_OK,
		.label = _("Save"),
		.icon = fplinux_ui_glyph(app->ui, "save", FPLINUX_UI_GLYPH_ROW),
	};
	const struct fplinux_ui_command cancel = {
		.id = COMMAND_CANCEL,
		.type = FPLINUX_UI_COMMAND_CANCEL,
		.icon = fplinux_ui_glyph(app->ui, "cancel",
					 FPLINUX_UI_GLYPH_ROW),
	};
	struct fplinux_ui_screen *form =
		new_form(app, class == SOUND_CLASS_MEDIA ? _("Media volume") :
							   _("Alarm volume"));

	if (!form)
		return;
	app->volume_class = class;
	app->volume_gauge = fplinux_ui_form_append_gauge(
		form, _("Level"), 0, 10, (int)app->volume[class], true);
	fplinux_ui_form_append_string(
		form, NULL, _("Left/Right: volume. Save keeps the level."));
	fplinux_ui_screen_add_command(form, &save);
	fplinux_ui_screen_add_command(form, &cancel);
	fplinux_ui_screen_set_listener(form, volume_command, volume_changed,
				       app);
	app->volume_form = form;
	app->volume_previewing = false;
	fplinux_ui_push(app->ui, form);
}

/* Date and time: OK edits an item; Save sets the clock through the manager. */

/*
 * The Date and time row of Time & language shows the date and time as its
 * detail, as the Language row shows the language.
 */
static void show_date_time_row(struct settings_app *app, time_t now)
{
	char date[32];
	char clock[16];
	char detail[48];

	if (!app->time_language)
		return;
	if (!fplinux_ui_format_date(app->ui, now, FPLINUX_UI_DATE_SHORT, date,
				    sizeof(date)))
		date[0] = '\0';
	if (!fplinux_ui_format_date(app->ui, now, FPLINUX_UI_DATE_CLOCK, clock,
				    sizeof(clock)))
		clock[0] = '\0';
	if (!fplinux_settings_date_time_detail(date, clock, detail,
					       sizeof(detail)))
		detail[0] = '\0';
	fplinux_ui_list_set(app->time_language, TIME_LANGUAGE_DATE_TIME,
			    _("Date and time"), detail);
}

/*
 * The Date and time row and the form items that the user has not edited show
 * the current date and time.
 */
static void show_clock(struct settings_app *app)
{
	time_t now = time(NULL);
	char date[48], clock[32], text[160];

	show_date_time_row(app, now);
	if (!app->date_form)
		return;
	if (!app->date_edited && !app->date_pending)
		fplinux_ui_form_set_date(app->date_form, app->date_item, now);
	if (!app->time_edited && !app->date_pending)
		fplinux_ui_form_set_date(app->date_form, app->time_item, now);
	if (app->date_show_current &&
	    fplinux_ui_format_date(app->ui, now, FPLINUX_UI_DATE_SHORT, date,
				   sizeof(date)) &&
	    fplinux_ui_format_date(app->ui, now, FPLINUX_UI_DATE_CLOCK, clock,
				   sizeof(clock))) {
		snprintf(text, sizeof(text), _("Current time (UTC): %s %s"),
			 date, clock);
		fplinux_ui_form_set_string(app->date_form,
					   app->current_time_item, text);
	}
}

/*
 * Whether the screen of Settings in front shows the clock: the form with an
 * unedited item, or Time & language, also under an alert, which goes away
 * without telling Settings.
 */
static bool clock_shown(const struct settings_app *app)
{
	if (app->date_form)
		return app->date_show_current || !app->date_edited ||
		       !app->time_edited;
	return app->time_language && !app->choice_list;
}

/* The screen in front follows the clock at each new minute. */
static void schedule_clock(struct settings_app *app)
{
	time_t now = time(NULL);
	const struct tm *local = localtime(&now);
	uint32_t delay_ms;

	if (!clock_shown(app) || !fplinux_ui_is_visible(app->ui) || !local) {
		lv_timer_pause(app->clock_timer);
		return;
	}
	delay_ms = (uint32_t)(60 - local->tm_sec % 60) * 1000U + 50U;
	lv_timer_set_period(app->clock_timer, delay_ms);
	lv_timer_reset(app->clock_timer);
	lv_timer_resume(app->clock_timer);
}

static void clock_tick(lv_timer_t *timer)
{
	struct settings_app *app = lv_timer_get_user_data(timer);

	show_clock(app);
	schedule_clock(app);
}

static void date_commands(struct settings_app *app)
{
	if (!app->date_form)
		return;
	fplinux_ui_screen_set_header_status(
		app->date_form, app->date_pending ? _("Saving…") : NULL, NULL);
	fplinux_ui_form_set_hidden(app->date_form, app->date_save_item,
				   app->date_pending);
	if (app->date_pending)
		fplinux_ui_screen_remove_command(app->date_form, COMMAND_BACK);
	else
		add_back_command(app, app->date_form);
}

static void date_warning_closed(struct fplinux_ui *ui,
				struct fplinux_ui_screen *alert, int command_id,
				void *context)
{
	struct settings_app *app = context;

	(void)ui;
	(void)alert;
	(void)command_id;
	app->date_warning = NULL;
}

/*
 * The edited items count; the others are read from the clock now, with its
 * seconds, so saving only a new date keeps the time running. The submitted
 * values remain available until the manager confirms the change.
 */
static void save_date_time(struct settings_app *app)
{
	time_t date = fplinux_ui_form_get_date(app->date_form, app->date_item);
	time_t clock = fplinux_ui_form_get_date(app->date_form, app->time_item);
	union fplinux_ui_setting_value setting = { 0 };
	struct fplinux_ui_screen *alert;
	time_t now = time(NULL);

	if (app->sent_time.year &&
	    app->sent_date_revision == app->date_revision)
		setting.time = app->sent_time;
	else if (!fplinux_settings_save_time(
			 now, app->date_edited ? &date : NULL,
			 app->time_edited ? &clock : NULL, &setting.time))
		return;
	if (!fplinux_settings_time_in_range(&setting.time)) {
		alert = fplinux_ui_alert_new(
			app->ui, FPLINUX_UI_ALERT_WARNING, _("Date and time"),
			_("Year must be between 1980 and 2099."), 0);
		if (alert) {
			app->date_warning = alert;
			fplinux_ui_screen_set_listener(
				alert, date_warning_closed, NULL, app);
			fplinux_ui_push(app->ui, alert);
		}
		return;
	}
	if (!send_setting(app, FPLINUX_UI_SETTING_TIME, FPLINUX_UI_SETTING_SET,
			  setting))
		return;
	app->date_pending = true;
	app->sent_date_revision = app->date_revision;
	app->sent_time = setting.time;
	if (!app->date_edited)
		fplinux_ui_form_set_date(app->date_form, app->date_item, now);
	if (!app->time_edited)
		fplinux_ui_form_set_date(app->date_form, app->time_item, now);
	app->date_edited = true;
	app->time_edited = true;
	date_commands(app);
}

static void leave_command(struct fplinux_ui *ui,
			  struct fplinux_ui_screen *alert, int command_id,
			  void *context)
{
	struct settings_app *app = context;

	(void)ui;
	(void)alert;
	app->leave_alert = NULL;
	if (app->leave_destination == LEAVE_CLOSE) {
		enum fplinux_ui_close_response response =
			FPLINUX_UI_CLOSE_CANCEL;

		if (command_id == COMMAND_LEAVE)
			response =
				app->bluetooth_view ?
					fplinux_settings_bluetooth_prepare_close(
						app->bluetooth_view) :
					FPLINUX_UI_CLOSE_READY;
		if (response != FPLINUX_UI_CLOSE_WAIT)
			fplinux_ui_close_reply(app->ui, response);
	} else if (command_id == COMMAND_LEAVE) {
		if (app->leave_destination == LEAVE_ROOT)
			return_root(app);
		else
			close_screen(app, &app->date_form);
	}
	app->leave_destination = LEAVE_BACK;
}

static void confirm_leave(struct settings_app *app)
{
	const struct fplinux_ui_command leave = {
		.id = COMMAND_LEAVE,
		.type = FPLINUX_UI_COMMAND_SCREEN,
		.label = _("Leave"),
		.direct = true,
		.icon = fplinux_ui_glyph(app->ui, "exit", FPLINUX_UI_GLYPH_ROW),
	};
	const struct fplinux_ui_command cancel = {
		.id = COMMAND_CANCEL,
		.type = FPLINUX_UI_COMMAND_CANCEL,
		.label = NULL,
		.priority = 0,
		.icon = fplinux_ui_glyph(app->ui, "cancel",
					 FPLINUX_UI_GLYPH_ROW),
	};
	struct fplinux_ui_screen *alert = fplinux_ui_alert_new(
		app->ui, FPLINUX_UI_ALERT_CONFIRMATION, _("Date and time"),
		app->leave_destination == LEAVE_ROOT ?
			_("Return to the start without saving?") :
			_("Leave without saving?"),
		0);

	if (!alert)
		return;
	app->leave_alert = alert;
	fplinux_ui_screen_add_command(alert, &leave);
	fplinux_ui_screen_add_command(alert, &cancel);
	fplinux_ui_screen_set_listener(alert, leave_command, NULL, app);
	fplinux_ui_push(app->ui, alert);
}

static enum fplinux_ui_close_response prepare_close(struct fplinux_ui *ui,
						    void *context)
{
	struct settings_app *app = context;

	(void)ui;
	if (!app->date_form ||
	    (!app->date_edited && !app->time_edited && !app->date_pending &&
	     !fplinux_ui_form_is_editing(app->date_form)))
		return app->bluetooth_view ?
			       fplinux_settings_bluetooth_prepare_close(
				       app->bluetooth_view) :
			       FPLINUX_UI_CLOSE_READY;
	if (!app->leave_alert)
		confirm_leave(app);
	app->leave_destination = LEAVE_CLOSE;
	return app->leave_alert ? FPLINUX_UI_CLOSE_WAIT :
				  FPLINUX_UI_CLOSE_CANCEL;
}

static void date_time_changed(struct fplinux_ui *ui,
			      struct fplinux_ui_screen *form, size_t index,
			      void *context)
{
	struct settings_app *app = context;

	(void)ui;
	(void)form;
	if (index == app->date_item)
		app->date_edited = true;
	else if (index == app->time_item)
		app->time_edited = true;
	++app->date_revision;
	schedule_clock(app);
}

static void date_time_command(struct fplinux_ui *ui,
			      struct fplinux_ui_screen *form, int command_id,
			      void *context)
{
	struct settings_app *app = context;

	(void)ui;
	(void)form;
	if (app->date_pending)
		return;
	if (command_id == COMMAND_SAVE) {
		if (app->date_edited || app->time_edited) {
			save_date_time(app);
			return;
		}
		close_screen(app, &app->date_form);
	} else if (command_id == COMMAND_BACK) {
		if (app->date_edited || app->time_edited)
			confirm_leave(app);
		else
			close_screen(app, &app->date_form);
	}
}

static void open_date_time(struct settings_app *app)
{
	const struct fplinux_ui_command save = {
		.id = COMMAND_SAVE,
		.type = FPLINUX_UI_COMMAND_OK,
		.label = _("Save"),
	};
	struct fplinux_ui_screen *form = new_form(app, _("Date and time"));
	time_t now = time(NULL);

	if (!form)
		return;
	app->date_item = fplinux_ui_form_append_date(form, _("Date"),
						     FPLINUX_UI_DATE, now);
	app->time_item = fplinux_ui_form_append_date(form, _("Time (UTC)"),
						     FPLINUX_UI_TIME, now);
	app->date_save_item =
		fplinux_ui_form_append_value(form, save.label, NULL);
	fplinux_ui_form_add_item_command(form, app->date_save_item, &save);
	app->current_time_item = fplinux_ui_form_append_string(form, NULL, "");
	app->date_show_current = false;
	fplinux_ui_screen_set_listener(form, date_time_command,
				       date_time_changed, app);
	app->date_edited = false;
	app->time_edited = false;
	app->date_pending = false;
	app->sent_time.year = 0;
	app->date_form = form;
	date_commands(app);
	fplinux_ui_push(app->ui, form);
	schedule_clock(app);
}

/* Menus: rows show the current value on a second line, such as "7". */

static void show_display(struct settings_app *app)
{
	const struct choice *autosleep = &app->autosleep_choice;
	const char *brightness = "";
	char level[8];

	if (!app->display)
		return;
	if (app->brightness_unavailable) {
		brightness = _("Unavailable");
	} else if (app->brightness) {
		snprintf(level, sizeof(level), "%u", app->brightness);
		brightness = level;
	}
	fplinux_ui_list_set(app->display, DISPLAY_BRIGHTNESS, _("Brightness"),
			    brightness);
	fplinux_ui_list_set(app->display, DISPLAY_SCREEN_OFF,
			    _(screen_off_choice.title),
			    choice_label(&screen_off_choice, app->screen_off));
	fplinux_ui_list_set(app->display, DISPLAY_AUTO_LOCK,
			    _(auto_lock_choice.title),
			    choice_label(&auto_lock_choice, app->auto_lock));
	fplinux_ui_list_set(app->display, DISPLAY_THEME, _(theme_choice.title),
			    choice_label(&theme_choice, theme_kind(app)));
	if (!autosleep->count) {
		if (app->autosleep_row)
			fplinux_ui_list_delete(app->display, DISPLAY_AUTOSLEEP);
		app->autosleep_row = false;
		return;
	}
	if (!app->autosleep_row) {
		if (fplinux_ui_list_append(app->display, _(autosleep->title),
					   NULL) == SIZE_MAX)
			return;
		set_glyph(app, app->display, DISPLAY_AUTOSLEEP, "moon");
		app->autosleep_row = true;
	}
	fplinux_ui_list_set(
		app->display, DISPLAY_AUTOSLEEP, _(autosleep->title),
		choice_label(autosleep, choice_current(app, autosleep)));
}

static void update_autosleep_modes(struct settings_app *app, unsigned int modes)
{
	struct choice *choice = &app->autosleep_choice;
	struct fplinux_ui_screen *list =
		app->choice == choice ? app->choice_list : NULL;
	size_t current;

	if (app->autosleep_modes == modes)
		return;
	app->autosleep_modes = modes;
	*choice = (struct choice){
		.title = N_("Automatic sleep"),
		.setting = FPLINUX_UI_SETTING_AUTOSLEEP,
		.values = app->autosleep_values,
		.labels = app->autosleep_options,
	};
	for (size_t mode = 0; modes && mode < ARRAY_SIZE(autosleep_labels);
	     ++mode) {
		if (mode != FPLINUX_UI_AUTOSLEEP_OFF && !(modes & (1U << mode)))
			continue;
		app->autosleep_values[choice->count] = mode;
		app->autosleep_options[choice->count++] =
			autosleep_labels[mode];
	}
	show_display(app);
	if (!list)
		return;
	fplinux_ui_list_delete_all(list);
	for (size_t i = 0; i < choice->count; ++i)
		append_choice_row(app, list, choice, i);
	current = choice_current(app, choice);
	if (current < choice->count)
		fplinux_ui_list_set_focused(list, current);
	show_choice_state(app);
}

static void display_command(struct fplinux_ui *ui,
			    struct fplinux_ui_screen *list, int command_id,
			    void *context)
{
	struct settings_app *app = context;

	(void)ui;
	if (command_id == COMMAND_BACK) {
		close_screen(app, &app->display);
		return;
	}
	if (command_id != FPLINUX_UI_SELECT_COMMAND)
		return;
	switch (fplinux_ui_list_get_focused(list)) {
	case DISPLAY_BRIGHTNESS:
		/* The gauge starts from the level the manager reported. */
		if (app->brightness)
			open_brightness(app);
		break;
	case DISPLAY_SCREEN_OFF:
		open_choice(app, &screen_off_choice, app->screen_off);
		break;
	case DISPLAY_AUTO_LOCK:
		open_choice(app, &auto_lock_choice, app->auto_lock);
		break;
	case DISPLAY_THEME:
		open_choice(app, &theme_choice, (size_t)theme_kind(app));
		break;
	case DISPLAY_AUTOSLEEP:
		if (app->autosleep_known && app->autosleep_choice.count)
			open_choice(app, &app->autosleep_choice,
				    choice_current(app,
						   &app->autosleep_choice));
		break;
	}
}

static void open_display(struct settings_app *app, size_t focus)
{
	struct fplinux_ui_screen *list = new_list(app, _("Display"),
						  FPLINUX_UI_LIST_IMPLICIT,
						  display_command, NULL);

	if (!list)
		return;
	fplinux_ui_list_set_value_details(list);
	fplinux_ui_list_append(list, _("Brightness"), NULL);
	fplinux_ui_list_append(list, _(screen_off_choice.title), NULL);
	fplinux_ui_list_append(list, _(auto_lock_choice.title), NULL);
	fplinux_ui_list_append(list, _(theme_choice.title), NULL);
	set_glyph(app, list, DISPLAY_BRIGHTNESS, "brightness");
	set_glyph(app, list, DISPLAY_SCREEN_OFF, "screen-timeout");
	set_glyph(app, list, DISPLAY_AUTO_LOCK, "auto-lock");
	set_glyph(app, list, DISPLAY_THEME, "theme");
	fplinux_ui_list_set_focused(list, focus);
	app->display = list;
	app->autosleep_row = false;
	show_display(app);
	fplinux_ui_push(app->ui, list);
}

static void show_sound(struct settings_app *app)
{
	char level[2][4];

	if (!app->sound)
		return;
	for (unsigned int i = 0; i < SOUND_CLASSES; ++i)
		snprintf(level[i], sizeof(level[i]), "%u", app->volume[i]);
	fplinux_ui_list_set(app->sound, SOUND_MEDIA, _("Media volume"),
			    app->volume_known[SOUND_CLASS_MEDIA] ?
				    level[0] :
				    _("Unavailable"));
	fplinux_ui_list_set(app->sound, SOUND_ALARM, _("Alarm volume"),
			    app->volume_known[SOUND_CLASS_ALARM] ?
				    level[1] :
				    _("Unavailable"));
	fplinux_ui_list_set(app->sound, SOUND_OUTPUT, _("Output"),
			    output_row(app, app->output).label);
}

static void show_output_choice(struct settings_app *app)
{
	size_t bluetooth;

	if (!app->choice_list || app->choice != &app->output_choice)
		return;
	bluetooth = option_index(&app->output_choice,
				 FPLINUX_AUDIO_ROUTE_BLUETOOTH);
	if (bluetooth < app->output_choice.count) {
		struct output_row row = output_row(app, bluetooth);

		fplinux_ui_list_set(app->choice_list, bluetooth, row.label,
				    row.detail);
	}
	show_choice_state(app);
}

static void update_output_routes(struct settings_app *app, unsigned int routes)
{
	struct choice *choice = &app->output_choice;
	struct fplinux_ui_screen *list =
		app->choice == choice ? app->choice_list : NULL;
	size_t focused = list ? fplinux_ui_list_get_focused(list) : SIZE_MAX;
	int focused_route = focused < choice->count ? choice->values[focused] :
						      -1;

	if (app->available_outputs == routes)
		return;
	app->available_outputs = routes;
	*choice = (struct choice){
		.title = N_("Output"),
		.setting = FPLINUX_UI_SETTING_AUDIO_OUTPUT,
		.values = app->output_values,
		.labels = app->output_labels,
	};
	for (size_t i = 0; i < ARRAY_SIZE(output_routes); ++i) {
		if (!(routes & FPLINUX_UI_AUDIO_OUTPUT(output_routes[i].route)))
			continue;
		app->output_values[choice->count] = output_routes[i].route;
		app->output_labels[choice->count++] = output_routes[i].label;
	}
	app->output = app->output_known ?
			      option_index(choice, app->output_route) :
			      choice->count;
	show_sound(app);
	if (!list)
		return;
	fplinux_ui_list_delete_all(list);
	for (size_t i = 0; i < choice->count; ++i)
		append_choice_row(app, list, choice, i);
	focused = option_index(choice, focused_route);
	if (focused >= choice->count)
		focused = app->output;
	if (focused < choice->count)
		fplinux_ui_list_set_focused(list, focused);
	show_choice_state(app);
}

static void sound_command(struct fplinux_ui *ui, struct fplinux_ui_screen *list,
			  int command_id, void *context)
{
	struct settings_app *app = context;
	size_t focused = fplinux_ui_list_get_focused(list);

	(void)ui;
	if (command_id == COMMAND_BACK) {
		close_screen(app, &app->sound);
		return;
	}
	if (command_id != FPLINUX_UI_SELECT_COMMAND)
		return;
	if (focused == SOUND_MEDIA && app->volume_known[SOUND_CLASS_MEDIA])
		open_volume(app, SOUND_CLASS_MEDIA);
	else if (focused == SOUND_ALARM && app->volume_known[SOUND_CLASS_ALARM])
		open_volume(app, SOUND_CLASS_ALARM);
	else if (focused == SOUND_OUTPUT && app->output_choice.count)
		open_choice(app, &app->output_choice, app->output);
}

static void open_sound(struct settings_app *app)
{
	struct fplinux_ui_screen *list = new_list(
		app, _("Sound"), FPLINUX_UI_LIST_IMPLICIT, sound_command, NULL);

	if (!list)
		return;
	fplinux_ui_list_set_value_details(list);
	fplinux_ui_list_append(list, _("Media volume"), NULL);
	fplinux_ui_list_append(list, _("Alarm volume"), NULL);
	fplinux_ui_list_append(list, _("Output"), NULL);
	set_glyph(app, list, SOUND_MEDIA, "volume");
	set_glyph(app, list, SOUND_ALARM, "alarm");
	set_glyph(app, list, SOUND_OUTPUT, "volume");
	app->sound = list;
	show_sound(app);
	fplinux_ui_push(app->ui, list);
	query_setting(app, FPLINUX_UI_SETTING_AUDIO_OUTPUT);
	query_setting(app, FPLINUX_UI_SETTING_AUDIO_OUTPUTS);
	query_setting(app, FPLINUX_UI_SETTING_BLUETOOTH_AUDIO);
}

static void show_time_language(struct settings_app *app)
{
	char name[FPLINUX_LANGUAGE_TEXT_BYTES];

	if (!app->time_language)
		return;
	show_date_time_row(app, time(NULL));
	language_name(fplinux_ui_locale(app->ui), name, sizeof(name));
	fplinux_ui_list_set(app->time_language, TIME_LANGUAGE_LANGUAGE,
			    _("Language"), name);
}

static void time_language_command(struct fplinux_ui *ui,
				  struct fplinux_ui_screen *list,
				  int command_id, void *context)
{
	struct settings_app *app = context;

	(void)ui;
	if (command_id == COMMAND_BACK) {
		close_screen(app, &app->time_language);
		return;
	}
	if (command_id != FPLINUX_UI_SELECT_COMMAND)
		return;
	if (fplinux_ui_list_get_focused(list) == TIME_LANGUAGE_DATE_TIME)
		open_date_time(app);
	else
		open_language(app, false);
}

static void open_time_language(struct settings_app *app, size_t focus)
{
	struct fplinux_ui_screen *list = new_list(app, _("Time & language"),
						  FPLINUX_UI_LIST_IMPLICIT,
						  time_language_command, NULL);

	if (!list)
		return;
	fplinux_ui_list_set_value_details(list);
	fplinux_ui_list_append(list, _("Date and time"), NULL);
	fplinux_ui_list_append(list, _("Language"), NULL);
	set_glyph(app, list, TIME_LANGUAGE_DATE_TIME, "date-time");
	set_glyph(app, list, TIME_LANGUAGE_LANGUAGE, "language");
	fplinux_ui_list_set_focused(list, focus);
	app->time_language = list;
	show_time_language(app);
	fplinux_ui_push(app->ui, list);
	schedule_clock(app);
}

static void show_input(struct settings_app *app)
{
	char name[FPLINUX_LANGUAGE_TEXT_BYTES];

	if (!app->input)
		return;
	language_name(fplinux_ui_input_locale(app->ui), name, sizeof(name));
	fplinux_ui_list_set(app->input, 0, _("Input language"),
			    app->input_unavailable ? _("Unavailable") : name);
}

static void input_command(struct fplinux_ui *ui, struct fplinux_ui_screen *list,
			  int command_id, void *context)
{
	struct settings_app *app = context;

	(void)ui;
	(void)list;
	if (command_id == COMMAND_BACK)
		close_screen(app, &app->input);
	else if (command_id == FPLINUX_UI_SELECT_COMMAND)
		open_language(app, true);
}

static void open_input(struct settings_app *app)
{
	struct fplinux_ui_screen *list = new_list(
		app, _("Input"), FPLINUX_UI_LIST_IMPLICIT, input_command, NULL);

	if (!list)
		return;
	fplinux_ui_list_set_value_details(list);
	fplinux_ui_list_append(list, _("Input language"), NULL);
	set_glyph(app, list, 0, "language");
	app->input = list;
	show_input(app);
	fplinux_ui_push(app->ui, list);
}

static void about_command(struct fplinux_ui *ui, struct fplinux_ui_screen *form,
			  int command_id, void *context)
{
	struct settings_app *app = context;

	(void)ui;
	(void)form;
	if (command_id == COMMAND_BACK)
		close_screen(app, &app->about);
}

static void append_memory(struct settings_app *app,
			  struct fplinux_ui_screen *form)
{
	unsigned long available_kib;
	unsigned long total_kib;
	char available[16];
	char total[16];
	char value[48];

	if (!fplinux_settings_read_memory("/proc/meminfo", &available_kib,
					  &total_kib) ||
	    !fplinux_ui_format_number(app->ui, available_kib / 1024.0, 1,
				      available, sizeof(available)) ||
	    !fplinux_ui_format_number(app->ui, total_kib / 1024.0, 1, total,
				      sizeof(total)))
		return;
	/* A no-break space keeps the unit with its number. */
	snprintf(value, sizeof(value), _("%s / %s\u00a0MiB"), available, total);
	fplinux_ui_form_append_property(form, _("Free memory"), value);
}

static void append_logo(struct settings_app *app,
			struct fplinux_ui_screen *form)
{
	char path[128];

	if (fplinux_settings_about_logo(fplinux_ui_metrics(app->ui)->profile,
					theme_kind(app) ==
						FPLINUX_UI_THEME_DARK,
					path, sizeof(path)) &&
	    fplinux_ui_form_append_image(form, NULL, path) == SIZE_MAX)
		fprintf(stderr, "fplinux-settings: %s: %s\n", path,
			strerror(errno));
}

static void open_about(struct settings_app *app)
{
	struct fplinux_ui_screen *form = new_form(app, _("About"));
	struct utsname system;
	char value[sizeof(system.release) + 32];

	if (!form)
		return;
	append_logo(app, form);
	if (fplinux_system_info_read_os_name("/etc/os-release", value,
					     sizeof(value)))
		fplinux_ui_form_append_property(form, _("System"), value);
	if (fplinux_system_info_read_os_field("/etc/os-release", "BUILD_ID",
					      value, sizeof(value)))
		fplinux_ui_form_append_property(form, _("Build"), value);
	if (fplinux_system_info_read_line("/proc/device-tree/model", value,
					  sizeof(value)))
		fplinux_ui_form_append_property(form, _("Model"), value);
	if (fplinux_system_info_read_line("/etc/alpine-release", value,
					  sizeof(value)))
		fplinux_ui_form_append_property(form, "Alpine Linux", value);
	if (uname(&system) == 0)
		fplinux_ui_form_append_property(form, _("Kernel"),
						system.release);
	append_memory(app, form);
	add_back_command(app, form);
	fplinux_ui_screen_set_listener(form, about_command, NULL, app);
	app->about = form;
	fplinux_ui_push(app->ui, form);
}

static bool root_has_row(const struct settings_app *app, enum root_row row)
{
	if (row == ROOT_SOUND)
		return fplinux_ui_audio_available(app->ui);
	if (row == ROOT_BLUETOOTH)
		return app->bluetooth_row;
	if (row == ROOT_WIFI)
		return app->wifi_row;
	if (row == ROOT_SSH)
		return app->ssh != NULL;
	return true;
}

static size_t root_index(const struct settings_app *app, enum root_row row)
{
	size_t index = 0;

	for (enum root_row preceding = 0; preceding < row; ++preceding)
		if (root_has_row(app, preceding))
			++index;
	return index;
}

static enum root_row root_row_at(const struct settings_app *app, size_t index)
{
	for (enum root_row row = 0; row < ROOT_COUNT; ++row)
		if (root_has_row(app, row) && index-- == 0)
			return row;
	return ROOT_COUNT;
}

static void show_root_bluetooth(struct settings_app *app)
{
	bool present =
		fplinux_settings_bluetooth_available(app->bluetooth_view);
	size_t index = root_index(app, ROOT_BLUETOOTH);

	if (!app->root)
		return;
	if (present && !app->bluetooth_row) {
		if (fplinux_ui_list_insert(app->root, index, _("Bluetooth"),
					   NULL) == SIZE_MAX)
			return;
		set_glyph(app, app->root, index, "bluetooth");
	} else if (!present && app->bluetooth_row) {
		fplinux_ui_list_delete(app->root, index);
	}
	app->bluetooth_row = present;
	if (present)
		fplinux_ui_list_set(app->root, index, _("Bluetooth"),
				    fplinux_settings_bluetooth_power_value(
					    app->bluetooth_view));
}

static void show_root_wifi(struct settings_app *app)
{
	bool present = fplinux_settings_wifi_power(app->wifi) !=
		       FPLINUX_UI_WIFI_UNAVAILABLE;
	size_t index = root_index(app, ROOT_WIFI);

	if (!app->root)
		return;
	if (present && !app->wifi_row) {
		if (fplinux_ui_list_insert(app->root, index, _("Wi-Fi"),
					   NULL) == SIZE_MAX)
			return;
		set_glyph(app, app->root, index, "wifi");
	} else if (!present && app->wifi_row) {
		fplinux_ui_list_delete(app->root, index);
	}
	app->wifi_row = present;
	if (present)
		fplinux_ui_list_set(
			app->root, index, _("Wi-Fi"),
			fplinux_settings_wifi_power_value(app->wifi));
}

static void receive_wifi(struct settings_app *app,
			 const struct fplinux_ui_session_message *message)
{
	if (!app->wifi && message->type == FPLINUX_UI_SESSION_WIFI_STATE &&
	    message->wifi_state.power != FPLINUX_UI_WIFI_UNAVAILABLE)
		app->wifi = fplinux_settings_wifi_new(app->ui);
	if (app->wifi)
		fplinux_settings_wifi_receive(app->wifi, message);
	show_root_wifi(app);
}

static void bluetooth_finished(bool applied, void *context)
{
	struct settings_app *app = context;

	if (app->bluetooth_view)
		fplinux_settings_bluetooth_finished(app->bluetooth_view,
						    applied);
}

static void bluetooth_changed(void *context)
{
	struct settings_app *app = context;

	show_sound(app);
	show_output_choice(app);
	if (app->bluetooth_view)
		fplinux_settings_bluetooth_changed(app->bluetooth_view);
}

static void bluetooth_ready(struct fplinux_ui *ui, int fd, short events,
			    void *context)
{
	struct settings_app *app = context;

	(void)ui;
	(void)fd;
	if (events & POLLIN)
		fplinux_bluez_adapter_dispatch(app->bluetooth);
}

static void ensure_bluetooth_view(struct settings_app *app)
{
	if (!app->bluetooth_view)
		app->bluetooth_view =
			fplinux_settings_bluetooth_new(app->ui, app->bluetooth);
}

static void open_bluetooth(struct settings_app *app)
{
	ensure_bluetooth_view(app);
	if (app->bluetooth_view) {
		fplinux_settings_bluetooth_receive_status(
			app->bluetooth_view, app->bluetooth_receive_ready);
		fplinux_settings_bluetooth_show(app->bluetooth_view);
	}
}

static struct fplinux_ui_document_result
send_bluetooth(struct settings_app *app, const char *path)
{
	ensure_bluetooth_view(app);
	if (app->bluetooth_view &&
	    fplinux_settings_bluetooth_send(app->bluetooth_view, path)) {
		fplinux_settings_bluetooth_receive_status(
			app->bluetooth_view, app->bluetooth_receive_ready);
		return (struct fplinux_ui_document_result){
			.status = FPLINUX_UI_DOCUMENT_ACCEPTED,
		};
	}
	return (struct fplinux_ui_document_result){
		.status = FPLINUX_UI_DOCUMENT_ERROR,
		.error = errno ? errno : EIO,
	};
}

/* Settings may receive the document before its first BlueZ snapshot. */
static void bluetooth_send_tick(lv_timer_t *timer)
{
	struct settings_app *app = lv_timer_get_user_data(timer);
	struct fplinux_ui_document_result result;

	if (fplinux_ui_lifecycle(app->ui) != FPLINUX_UI_FOREGROUND) {
		result = (struct fplinux_ui_document_result){
			.status = FPLINUX_UI_DOCUMENT_CANCELLED,
		};
	} else if (fplinux_bluez_adapter_present(app->bluetooth)) {
		result = send_bluetooth(app, app->bluetooth_send_path);
	} else if (fplinux_ui_now_ms() < app->bluetooth_send_deadline) {
		return;
	} else {
		result = (struct fplinux_ui_document_result){
			.status = FPLINUX_UI_DOCUMENT_ERROR,
			.error = ENODEV,
		};
	}
	app->bluetooth_send_timer = NULL;
	lv_timer_delete(timer);
	fplinux_ui_document_reply(app->ui, app->bluetooth_send_request,
				  result.status, result.error);
	app->bluetooth_send_request = 0;
}

static struct fplinux_ui_document_result
bluetooth_document(struct fplinux_ui *ui,
		   const struct fplinux_ui_document_request *request,
		   void *context)
{
	struct settings_app *app = context;

	(void)ui;
	if (!app->bluetooth)
		return (struct fplinux_ui_document_result){
			.status = FPLINUX_UI_DOCUMENT_ERROR,
			.error = ENODEV,
		};
	if (fplinux_bluez_adapter_present(app->bluetooth))
		return send_bluetooth(app, request->path);
	if (app->bluetooth_send_timer)
		return (struct fplinux_ui_document_result){
			.status = FPLINUX_UI_DOCUMENT_ERROR,
			.error = EBUSY,
		};
	app->bluetooth_send_timer =
		lv_timer_create(bluetooth_send_tick, 100, app);
	if (!app->bluetooth_send_timer)
		return (struct fplinux_ui_document_result){
			.status = FPLINUX_UI_DOCUMENT_ERROR,
			.error = ENOMEM,
		};
	app->bluetooth_send_request = request->request_id;
	app->bluetooth_send_deadline = fplinux_ui_now_ms() + 2000;
	snprintf(app->bluetooth_send_path, sizeof(app->bluetooth_send_path),
		 "%s", request->path);
	return (struct fplinux_ui_document_result){
		.status = FPLINUX_UI_DOCUMENT_WAIT
	};
}

static void root_command(struct fplinux_ui *ui, struct fplinux_ui_screen *list,
			 int command_id, void *context)
{
	struct settings_app *app = context;

	if (command_id == COMMAND_BACK) {
		/* Back on the first screen leaves the application. */
		fplinux_ui_go_back(ui);
		return;
	}
	if (command_id != FPLINUX_UI_SELECT_COMMAND)
		return;
	switch (root_row_at(app, fplinux_ui_list_get_focused(list))) {
	case ROOT_BLUETOOTH:
		open_bluetooth(app);
		break;
	case ROOT_WIFI:
		fplinux_settings_wifi_show(app->wifi);
		break;
	case ROOT_SSH:
		fplinux_settings_ssh_show(app->ssh);
		break;
	case ROOT_DISPLAY:
		open_display(app, DISPLAY_BRIGHTNESS);
		break;
	case ROOT_SOUND:
		open_sound(app);
		break;
	case ROOT_TIME_LANGUAGE:
		open_time_language(app, TIME_LANGUAGE_DATE_TIME);
		break;
	case ROOT_INPUT:
		open_input(app);
		break;
	case ROOT_ABOUT:
		open_about(app);
		break;
	case ROOT_COUNT:
		break;
	}
}

static void show_root(struct settings_app *app)
{
	char value[FPLINUX_LANGUAGE_TEXT_BYTES];

	if (!app->root)
		return;
	fplinux_ui_list_set(app->root, root_index(app, ROOT_DISPLAY),
			    _("Display"),
			    choice_label(&theme_choice, theme_kind(app)));
	snprintf(value, sizeof(value), _("Media: %u/10"),
		 app->volume[SOUND_CLASS_MEDIA]);
	if (root_has_row(app, ROOT_SOUND))
		fplinux_ui_list_set(app->root, root_index(app, ROOT_SOUND),
				    _("Sound"),
				    app->volume_known[SOUND_CLASS_MEDIA] ?
					    value :
					    _("Unavailable"));
	show_root_bluetooth(app);
	show_root_wifi(app);
	language_name(fplinux_ui_locale(app->ui), value, sizeof(value));
	fplinux_ui_list_set(app->root, root_index(app, ROOT_TIME_LANGUAGE),
			    _("Time & language"), value);
	language_name(fplinux_ui_input_locale(app->ui), value, sizeof(value));
	fplinux_ui_list_set(app->root, root_index(app, ROOT_INPUT), _("Input"),
			    app->input_unavailable ? _("Unavailable") : value);
}

static struct fplinux_ui_screen *create_root(struct settings_app *app)
{
	struct fplinux_ui_screen *list = new_list(app, _("Settings"),
						  FPLINUX_UI_LIST_IMPLICIT,
						  root_command, NULL);
	char value[128];

	if (!list)
		return NULL;
	fplinux_ui_list_set_value_details(list);
	app->bluetooth_row =
		fplinux_settings_bluetooth_available(app->bluetooth_view);
	app->wifi_row = fplinux_settings_wifi_power(app->wifi) !=
			FPLINUX_UI_WIFI_UNAVAILABLE;
	fplinux_ui_list_append(list, _("Display"), NULL);
	if (root_has_row(app, ROOT_SOUND))
		fplinux_ui_list_append(list, _("Sound"), NULL);
	if (app->bluetooth_row)
		fplinux_ui_list_append(list, _("Bluetooth"),
				       fplinux_settings_bluetooth_power_value(
					       app->bluetooth_view));
	if (app->wifi_row)
		fplinux_ui_list_append(
			list, _("Wi-Fi"),
			fplinux_settings_wifi_power_value(app->wifi));
	fplinux_ui_list_append(list, _("Time & language"), NULL);
	fplinux_ui_list_append(list, _("Input"), NULL);
	fplinux_ui_list_append(
		list, _("About"),
		fplinux_system_info_read_os_name("/etc/os-release", value,
						 sizeof(value)) ?
			value :
			NULL);
	if (app->ssh)
		fplinux_ui_list_append(list, _("Access"), NULL);
	set_glyph(app, list, root_index(app, ROOT_DISPLAY), "display");
	if (root_has_row(app, ROOT_SOUND))
		set_glyph(app, list, root_index(app, ROOT_SOUND), "volume");
	if (app->bluetooth_row)
		set_glyph(app, list, root_index(app, ROOT_BLUETOOTH),
			  "bluetooth");
	if (app->wifi_row)
		set_glyph(app, list, root_index(app, ROOT_WIFI), "wifi");
	set_glyph(app, list, root_index(app, ROOT_TIME_LANGUAGE), "date-time");
	set_glyph(app, list, root_index(app, ROOT_INPUT), "keyboard");
	set_glyph(app, list, root_index(app, ROOT_ABOUT), "about");
	if (app->ssh)
		set_glyph(app, list, root_index(app, ROOT_SSH), "lock");
	return list;
}

static void return_root(struct settings_app *app)
{
	struct fplinux_ui_screen **children[] = {
		&app->choice_list, &app->brightness_form, &app->date_form,
		&app->about,	   &app->display,	  &app->time_language,
		&app->input,	   &app->volume_form,	  &app->sound,
	};

	fplinux_ui_menu_close(app->ui);
	fplinux_settings_wifi_reset(app->wifi);
	if (app->bluetooth_view)
		fplinux_settings_bluetooth_reset(app->bluetooth_view);
	fplinux_settings_ssh_reset(app->ssh);
	end_preview(app);
	end_volume_preview(app);
	for (size_t index = 0; index < ARRAY_SIZE(children); ++index)
		if (*children[index])
			close_screen(app, children[index]);
	app->choice_requery = false;
	app->root_requested = false;
}

static void open_root(struct settings_app *app)
{
	if (app->leave_alert || app->change_alert || app->notice_open ||
	    app->date_warning)
		return;
	if (app->date_pending || app->choice_pending || app->volume_pending) {
		app->root_requested = true;
		return;
	}
	app->root_requested = false;
	if (app->date_form && (app->date_edited || app->time_edited ||
			       fplinux_ui_form_is_editing(app->date_form))) {
		app->leave_destination = LEAVE_ROOT;
		confirm_leave(app);
		return;
	}
	return_root(app);
}

/* Appearance changes rebuild the current destination, including the root. */
static void rebuild(struct settings_app *app)
{
	struct fplinux_ui_screen *root;
	bool display = app->display != NULL;
	bool sound = app->sound != NULL;
	bool time_language = app->time_language != NULL;
	bool input = app->input != NULL;
	bool about = app->about != NULL;
	bool bluetooth = app->bluetooth_view &&
			 fplinux_settings_bluetooth_shown(app->bluetooth_view);
	bool wifi = fplinux_settings_wifi_shown(app->wifi);
	bool ssh = fplinux_settings_ssh_shown(app->ssh);
	bool notice = app->notice_open;
	bool root_requested = app->root_requested;
	enum root_row focus =
		root_row_at(app, fplinux_ui_list_get_focused(app->root));

	if (notice)
		close_screen(app, &app->notice_screen);
	return_root(app);
	app->theme = theme_kind(app);
	snprintf(app->locale, sizeof(app->locale), "%s",
		 fplinux_ui_locale(app->ui));
	root = create_root(app);
	if (!root)
		return;
	fplinux_ui_list_set_focused(root, root_index(app, focus));
	fplinux_ui_replace(app->ui, root);
	app->root = root;
	show_root(app);
	if (!root_requested && display)
		open_display(app, DISPLAY_THEME);
	else if (!root_requested && sound)
		open_sound(app);
	else if (!root_requested && time_language)
		open_time_language(app, TIME_LANGUAGE_LANGUAGE);
	else if (!root_requested && input)
		open_input(app);
	else if (!root_requested && about)
		open_about(app);
	else if (!root_requested && bluetooth)
		open_bluetooth(app);
	else if (!root_requested && wifi)
		fplinux_settings_wifi_show(app->wifi);
	else if (!root_requested && ssh)
		fplinux_settings_ssh_show(app->ssh);
	if (notice)
		show_notice(app);
}

/* Replies from the manager */

static void receive_system_levels(struct settings_app *app)
{
	struct fplinux_system_level_state state;

	if (fplinux_ui_system_level_get(
		    app->ui, FPLINUX_SYSTEM_LEVEL_BRIGHTNESS, &state)) {
		bool ready = state.availability == FPLINUX_SYSTEM_LEVEL_READY;

		app->brightness = ready ? state.value : 0;
		app->brightness_unavailable = state.availability ==
					      FPLINUX_SYSTEM_LEVEL_UNAVAILABLE;
		if (ready && app->brightness_form && !app->previewing)
			fplinux_ui_form_set_value(app->brightness_form,
						  app->gauge_item,
						  (int)state.value);
	}
	for (enum sound_class class = 0; class < SOUND_CLASSES; ++class) {
		enum fplinux_system_level_kind kind =
			class == SOUND_CLASS_MEDIA ?
				FPLINUX_SYSTEM_LEVEL_MEDIA :
				FPLINUX_SYSTEM_LEVEL_ALARM;

		if (!fplinux_ui_system_level_get(app->ui, kind, &state))
			continue;
		app->volume_known[class] = state.availability ==
					   FPLINUX_SYSTEM_LEVEL_READY;
		if (app->volume_known[class]) {
			app->volume[class] = state.value;
			if (app->volume_form && app->volume_class == class &&
			    !state.pending)
				fplinux_ui_form_set_value(app->volume_form,
							  app->volume_gauge,
							  (int)state.value);
		}
	}
	show_display(app);
	show_sound(app);
	show_root(app);
}

static void apply_setting(struct settings_app *app,
			  const struct fplinux_ui_setting *setting)
{
	switch (setting->kind) {
	case FPLINUX_UI_SETTING_VOLUME:
	case FPLINUX_UI_SETTING_ALARM_VOLUME:
	case FPLINUX_UI_SETTING_VOLUME_PREVIEW:
	case FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW: {
		enum sound_class class =
			setting->kind == FPLINUX_UI_SETTING_ALARM_VOLUME ||
					setting->kind ==
						FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW ?
				SOUND_CLASS_ALARM :
				SOUND_CLASS_MEDIA;

		if (app->volume_form && app->volume_class == class &&
		    app->volume_previewing)
			fplinux_ui_form_set_value(app->volume_form,
						  app->volume_gauge,
						  setting->value.level);
		return;
	}
	case FPLINUX_UI_SETTING_AUDIO_OUTPUTS:
		update_output_routes(app, setting->value.routes);
		return;
	case FPLINUX_UI_SETTING_AUDIO_OUTPUT:
		app->output_route = setting->value.route;
		app->output_known = true;
		app->output =
			option_index(&app->output_choice, app->output_route);
		show_sound(app);
		show_output_choice(app);
		return;
	case FPLINUX_UI_SETTING_SCREEN_OFF:
		app->screen_off = option_index(&screen_off_choice,
					       setting->value.seconds);
		break;
	case FPLINUX_UI_SETTING_AUTO_LOCK:
		app->auto_lock =
			option_index(&auto_lock_choice, setting->value.seconds);
		break;
	case FPLINUX_UI_SETTING_AUTOSLEEP:
		app->autosleep = setting->value.autosleep;
		app->autosleep_known = true;
		show_display(app);
		if (app->choice == &app->autosleep_choice)
			show_choice_state(app);
		return;
	case FPLINUX_UI_SETTING_AUTOSLEEP_MODES:
		update_autosleep_modes(app, setting->value.autosleep_modes);
		return;
	case FPLINUX_UI_SETTING_LOCALE:
		/* The runtime has taken the new language from this reply. */
		if (strcmp(app->locale, fplinux_ui_locale(app->ui)) ||
		    (app->choice_pending && !app->choice &&
		     !app->input_language))
			rebuild(app);
		return;
	case FPLINUX_UI_SETTING_INPUT_LOCALE:
		app->input_unavailable = false;
		show_input(app);
		show_root(app);
		return;
	case FPLINUX_UI_SETTING_TIME:
		/* The clock is set: show it and wait for its next minute. */
		show_clock(app);
		schedule_clock(app);
		return;
	case FPLINUX_UI_SETTING_THEME:
		/*
		 * The runtime has taken the new theme from this reply; the
		 * screens keep the colours they were made with until rebuilt.
		 * A reply also finishes the waiting selector in the actual theme.
		 */
		if (theme_kind(app) != app->theme ||
		    (app->choice_pending && app->choice == &theme_choice)) {
			rebuild(app);
			return;
		}
		break;
	default:
		return;
	}
	show_display(app);
	show_root(app);
}

static const char *setting_title(enum fplinux_ui_setting_kind kind)
{
	switch (kind) {
	case FPLINUX_UI_SETTING_BRIGHTNESS:
	case FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW:
		return _("Brightness");
	case FPLINUX_UI_SETTING_VOLUME:
	case FPLINUX_UI_SETTING_VOLUME_PREVIEW:
	case FPLINUX_UI_SETTING_VOLUME_COMMIT:
		return _("Media volume");
	case FPLINUX_UI_SETTING_ALARM_VOLUME:
	case FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW:
	case FPLINUX_UI_SETTING_ALARM_VOLUME_COMMIT:
		return _("Alarm volume");
	case FPLINUX_UI_SETTING_AUDIO_OUTPUT:
	case FPLINUX_UI_SETTING_AUDIO_OUTPUTS:
		return _("Output");
	case FPLINUX_UI_SETTING_SCREEN_OFF:
		return _("Screen timeout");
	case FPLINUX_UI_SETTING_AUTO_LOCK:
		return _("Auto-lock");
	case FPLINUX_UI_SETTING_AUTOSLEEP:
		return _("Automatic sleep");
	case FPLINUX_UI_SETTING_LOCALE:
		return _("Language");
	case FPLINUX_UI_SETTING_INPUT_LOCALE:
		return _("Input language");
	case FPLINUX_UI_SETTING_THEME:
		return _("Theme");
	case FPLINUX_UI_SETTING_TIME:
		return _("Date and time");
	default:
		return NULL;
	}
}

static void notice_closed(struct fplinux_ui *ui,
			  struct fplinux_ui_screen *screen, int command_id,
			  void *context)
{
	struct settings_app *app = context;

	(void)ui;
	(void)screen;
	(void)command_id;
	app->notice_open = false;
	app->notice_screen = NULL;
}

static void show_notice(struct settings_app *app)
{
	struct fplinux_ui_screen *alert;
	const char *title = setting_title(app->notice_setting);
	const char *text = _(notice_texts[app->notice]);
	char storage_text[384];
	const struct fplinux_ui_command close = {
		.id = COMMAND_CLOSE,
		.type = FPLINUX_UI_COMMAND_BACK,
		.label = _("Close"),
		.icon = fplinux_ui_glyph(app->ui, "back", FPLINUX_UI_GLYPH_ROW),
	};

	if (app->notice == NOTICE_NOT_SAVED) {
		if (app->notice_storage.state ==
		    FPLINUX_STORAGE_PUBLISHED_UNSYNCED)
			text = _(
				"The setting is applied. Saving is not confirmed.");
		snprintf(storage_text, sizeof(storage_text), "%s\n%s", text,
			 fplinux_ui_storage_error(app->notice_storage));
		text = storage_text;
	}
	alert = fplinux_ui_alert_new(
		app->ui, FPLINUX_UI_ALERT_ERROR,
		title ? title : _(notice_titles[app->notice]), text, 0);
	if (alert) {
		fplinux_ui_screen_add_command(alert, &close);
		fplinux_ui_screen_set_listener(alert, notice_closed, NULL, app);
		app->notice_open = true;
		app->notice_screen = alert;
		fplinux_ui_push(app->ui, alert);
	}
}

static void recover_choice(struct settings_app *app)
{
	if (!app->choice_requery ||
	    fplinux_ui_lifecycle(app->ui) != FPLINUX_UI_FOREGROUND ||
	    !fplinux_ui_is_visible(app->ui))
		return;
	app->choice_requery = false;
	query_setting(app, app->choice ? app->choice->setting :
					 FPLINUX_UI_SETTING_LOCALE);
}

static void show_error(struct settings_app *app,
		       const struct fplinux_ui_session_message *message)
{
	enum notice notice = NOTICE_FAILED;
	enum fplinux_ui_setting_kind kind = message->setting.kind;
	enum fplinux_ui_setting_operation operation =
		message->setting.operation;

	fprintf(stderr, "fplinux-settings: setting %d failed: %s\n", kind,
		message->reason);
	if (kind == FPLINUX_UI_SETTING_VOLUME_PREVIEW ||
	    kind == FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW) {
		if (operation == FPLINUX_UI_SETTING_CANCEL ||
		    !app->volume_previewing)
			return;
		end_volume_preview(app);
		if (app->volume_form)
			fplinux_ui_form_set_value(
				app->volume_form, app->volume_gauge,
				(int)app->volume[app->volume_class]);
	} else if (kind == FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW) {
		/* One notice for the steps that were on their way. */
		if (operation == FPLINUX_UI_SETTING_CANCEL || !app->previewing)
			return;
		/* The gauge returns to the stored level, shown again. */
		end_preview(app);
		if (app->brightness_form)
			fplinux_ui_form_set_value(app->brightness_form,
						  app->gauge_item,
						  (int)app->brightness);
	} else if (operation == FPLINUX_UI_SETTING_GET ||
		   operation == FPLINUX_UI_SETTING_COMMIT) {
		if (app->choice_pending &&
		    !strcmp(message->reason, "not-foreground"))
			app->choice_requery = true;
		/* A failed query leaves the value unknown. */
		if (kind == FPLINUX_UI_SETTING_INPUT_LOCALE) {
			app->input_unavailable = true;
			show_input(app);
			show_root(app);
		} else if (kind == FPLINUX_UI_SETTING_AUDIO_OUTPUTS ||
			   kind == FPLINUX_UI_SETTING_AUDIO_OUTPUT) {
			update_output_routes(app, 0);
		} else if (kind == FPLINUX_UI_SETTING_AUTOSLEEP_MODES) {
			update_autosleep_modes(app, 0);
		} else if (kind == FPLINUX_UI_SETTING_AUTOSLEEP) {
			app->autosleep_known = false;
			show_display(app);
		}
		return;
	}
	if (!strcmp(message->reason, "unavailable"))
		notice = NOTICE_UNAVAILABLE;
	else if (!strcmp(message->reason, "save-failed"))
		notice = NOTICE_NOT_SAVED;
	else if (kind == FPLINUX_UI_SETTING_TIME &&
		 !strcmp(message->reason, "failed"))
		/* The clock may be set before formatting the reply fails. */
		notice = NOTICE_TIME_FAILED;
	if (kind == FPLINUX_UI_SETTING_TIME && app->date_form) {
		app->date_show_current = true;
		show_clock(app);
	}
	if (app->notice_open)
		fplinux_ui_pop(app->ui);
	app->notice = notice;
	app->notice_storage = (struct fplinux_storage_result){
		.state = message->storage_state,
		.error = message->storage_error,
	};
	app->notice_setting = kind;
	show_notice(app);
	if (!message->applied && (kind == FPLINUX_UI_SETTING_SCREEN_OFF ||
				  kind == FPLINUX_UI_SETTING_AUTO_LOCK ||
				  kind == FPLINUX_UI_SETTING_AUTOSLEEP ||
				  kind == FPLINUX_UI_SETTING_LOCALE ||
				  kind == FPLINUX_UI_SETTING_INPUT_LOCALE ||
				  kind == FPLINUX_UI_SETTING_THEME ||
				  kind == FPLINUX_UI_SETTING_AUDIO_OUTPUT)) {
		if (app->choice_pending) {
			app->choice_requery = true;
			recover_choice(app);
		} else if (fplinux_ui_lifecycle(app->ui) ==
				   FPLINUX_UI_FOREGROUND &&
			   fplinux_ui_is_visible(app->ui)) {
			query_setting(app, kind);
		}
	}
}

static void handle_event(struct fplinux_ui *ui,
			 const struct fplinux_ui_event *event, void *context)
{
	struct settings_app *app = context;
	const struct fplinux_ui_session_message *message = event->session;
	enum fplinux_ui_setting_kind kind = message ? message->setting.kind :
						      FPLINUX_UI_SETTING_NONE;

	switch (event->type) {
	case FPLINUX_UI_EVENT_SYSTEM_LEVELS:
		receive_system_levels(app);
		break;
	case FPLINUX_UI_EVENT_SESSION:
		if (!message)
			break;
		if (message->type ==
		    FPLINUX_UI_SESSION_BLUETOOTH_POWER_STATUS) {
			if (message->bluetooth_power.available)
				ensure_bluetooth_view(app);
			fplinux_settings_bluetooth_receive_power(
				app->bluetooth_view, message);
			show_root_bluetooth(app);
			break;
		}
		if (message->type == FPLINUX_UI_SESSION_BLUETOOTH_READY) {
			app->bluetooth_receive_ready = message->enabled;
			fplinux_settings_bluetooth_receive_status(
				app->bluetooth_view,
				app->bluetooth_receive_ready);
			break;
		}
		if (message->type == FPLINUX_UI_SESSION_WIFI_STATE ||
		    message->type == FPLINUX_UI_SESSION_WIFI_RESULT) {
			receive_wifi(app, message);
			break;
		}
		if (message->type == FPLINUX_UI_SESSION_SSH_STATE)
			break;
		if (kind == FPLINUX_UI_SETTING_NONE)
			break;
		if (kind == FPLINUX_UI_SETTING_BLUETOOTH_RECEIVE) {
			fplinux_settings_bluetooth_receive_result(
				app->bluetooth_view, message);
			break;
		}
		if (kind == FPLINUX_UI_SETTING_BLUETOOTH_AUDIO) {
			if (message->type == FPLINUX_UI_SESSION_SETTING) {
				snprintf(app->bluetooth_address,
					 sizeof(app->bluetooth_address), "%s",
					 message->setting.value
						 .bluetooth_address);
				show_sound(app);
				show_output_choice(app);
			}
			fplinux_settings_bluetooth_audio_result(
				app->bluetooth_view, message);
			break;
		}
		if (app->volume_pending &&
		    (kind == volume_setting_kind(app->volume_class, false) ||
		     kind == (app->volume_class == SOUND_CLASS_MEDIA ?
				      FPLINUX_UI_SETTING_VOLUME_COMMIT :
				      FPLINUX_UI_SETTING_ALARM_VOLUME_COMMIT)) &&
		    (message->type == FPLINUX_UI_SESSION_SETTING ||
		     message->type == FPLINUX_UI_SESSION_ERROR)) {
			app->volume_pending = false;
			if (message->applied) {
				app->volume_previewing = false;
				close_screen(app, &app->volume_form);
			} else if (app->volume_form)
				fplinux_ui_screen_set_header_status(
					app->volume_form, NULL, NULL);
		}
		if (message->type == FPLINUX_UI_SESSION_ERROR &&
		    message->setting.operation != FPLINUX_UI_SETTING_GET &&
		    message->setting.operation != FPLINUX_UI_SETTING_COMMIT)
			app->root_requested = false;
		/* Only one time mutation is outstanding; its reply reports current time. */
		if (app->date_pending && kind == FPLINUX_UI_SETTING_TIME &&
		    (message->type == FPLINUX_UI_SESSION_SETTING ||
		     message->type == FPLINUX_UI_SESSION_ERROR)) {
			app->date_pending = false;
			date_commands(app);
			if (message->type == FPLINUX_UI_SESSION_SETTING &&
			    app->date_form &&
			    app->date_revision == app->sent_date_revision) {
				app->date_edited = false;
				app->time_edited = false;
				if (!fplinux_ui_form_is_editing(
					    app->date_form) &&
				    fplinux_ui_current(ui) == app->date_form)
					close_screen(app, &app->date_form);
			}
			show_clock(app);
			schedule_clock(app);
		}
		if (message->applied && kind != FPLINUX_UI_SETTING_TIME &&
		    kind != FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW &&
		    kind != FPLINUX_UI_SETTING_VOLUME_PREVIEW &&
		    kind != FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW)
			app->unsaved = message->storage_error != 0;
		if (message->type == FPLINUX_UI_SESSION_SETTING)
			apply_setting(app, &message->setting);
		else if (message->type == FPLINUX_UI_SESSION_ERROR) {
			if (message->applied)
				apply_setting(app, &message->setting);
			show_error(app, message);
		}
		if (app->root_requested &&
		    message->type == FPLINUX_UI_SESSION_SETTING &&
		    !app->date_pending && !app->choice_pending &&
		    !app->volume_pending)
			open_root(app);
		break;
	case FPLINUX_UI_EVENT_ACTIVATION:
		if (event->activation == FPLINUX_UI_ACTIVATION_OPEN)
			open_root(app);
		break;
	case FPLINUX_UI_EVENT_LIFECYCLE:
		if (fplinux_ui_lifecycle(ui) == FPLINUX_UI_BACKGROUND) {
			fplinux_settings_wifi_background(app->wifi);
			/* The manager restores the level when the task is parked. */
			app->previewing = false;
			app->volume_previewing = false;
			if (app->volume_form)
				fplinux_ui_form_set_value(
					app->volume_form, app->volume_gauge,
					(int)app->volume[app->volume_class]);
			if (app->brightness_form)
				fplinux_ui_form_set_value(app->brightness_form,
							  app->gauge_item,
							  (int)app->brightness);
		} else {
			fplinux_settings_wifi_foreground(app->wifi);
			recover_choice(app);
			/* The system bus may have started or restarted since. */
			if (app->bluetooth)
				fplinux_bluez_adapter_connect(app->bluetooth);
		}
		break;
	case FPLINUX_UI_EVENT_VISIBILITY:
		/* Hidden: no clock updates. Shown: catch up at once. */
		if (event->visible) {
			show_clock(app);
			recover_choice(app);
		}
		schedule_clock(app);
		break;
	case FPLINUX_UI_EVENT_CLOSE:
		/*
		 * A previewed level that was never saved is not kept; the
		 * manager also restores it if this message is lost.
		 */
		end_preview(app);
		end_volume_preview(app);
		break;
	case FPLINUX_UI_EVENT_KEY:
		/* The screens take every key. */
		break;
	default:
		/* Settings uses the integrated application surface. */
		break;
	}
	if (app->bluetooth_view)
		fplinux_settings_bluetooth_event(app->bluetooth_view, event);
	fplinux_settings_ssh_event(app->ssh, event);
}

static void close_bluetooth(struct settings_app *app)
{
	struct fplinux_settings_bluetooth *view = app->bluetooth_view;

	app->bluetooth_view = NULL;
	if (app->bluetooth_send_timer)
		lv_timer_delete(app->bluetooth_send_timer);
	if (view)
		fplinux_settings_bluetooth_free(view);
	fplinux_bluez_adapter_close(app->bluetooth);
	app->bluetooth = NULL;
}

int main(int argc, char **argv)
{
	struct fplinux_cli cli = {
		.program = "fplinux-settings",
		.description = "Adjust phone settings",
	};
	struct settings_app app = {
		.screen_off = FPLINUX_SETTINGS_SCREEN_OFF_COUNT,
		.auto_lock = FPLINUX_SETTINGS_AUTO_LOCK_COUNT,
	};
	struct fplinux_ui_screen *root;
	bool password_protected;
	int result;

	result = fplinux_cli_parse(&cli, argc, argv);
	if (result != FPLINUX_CLI_READY)
		return result;
	/* Applications sharing our UID must not be able to inspect passwords. */
	password_protected = prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L) == 0;
	app.ui = fplinux_ui_open(APP_ID, handle_event, &app);
	if (!app.ui) {
		perror("fplinux-settings: open UI");
		return 1;
	}
	/* The theme came with CONFIG, as the language did. */
	app.theme = theme_kind(&app);
	snprintf(app.locale, sizeof(app.locale), "%s",
		 fplinux_ui_locale(app.ui));
	fplinux_ui_set_close_handler(app.ui, prepare_close, &app);
	fplinux_ui_set_document_handler(app.ui, bluetooth_document, &app);
	app.clock_timer = lv_timer_create(clock_tick, 60000, &app);
	lv_timer_pause(app.clock_timer);
	app.bluetooth = fplinux_bluez_adapter_open(
		&(const struct fplinux_bluez_adapter_listener){
			.changed = bluetooth_changed,
			.finished = bluetooth_finished,
			.context = &app,
		});
	if (app.bluetooth) {
		if (!fplinux_ui_watch_fd(
			    app.ui, fplinux_bluez_adapter_fd(app.bluetooth),
			    POLLIN, bluetooth_ready, &app)) {
			perror("fplinux-settings: watch Bluetooth");
			lv_timer_delete(app.clock_timer);
			close_bluetooth(&app);
			fplinux_ui_close(app.ui);
			return 1;
		}
		fplinux_bluez_adapter_connect(app.bluetooth);
	}
	app.ssh = fplinux_settings_ssh_new(app.ui, password_protected);
	root = create_root(&app);
	if (!root) {
		lv_timer_delete(app.clock_timer);
		close_bluetooth(&app);
		fplinux_settings_ssh_free(app.ssh);
		fplinux_ui_close(app.ui);
		return 1;
	}
	fplinux_ui_push(app.ui, root);
	app.root = root;
	show_root(&app);
	/* Levels arrive in SYSTEM_LEVELS; CONFIG supplied language and theme. */
	query_setting(&app, FPLINUX_UI_SETTING_SCREEN_OFF);
	query_setting(&app, FPLINUX_UI_SETTING_AUTO_LOCK);
	query_setting(&app, FPLINUX_UI_SETTING_AUTOSLEEP);
	query_setting(&app, FPLINUX_UI_SETTING_AUTOSLEEP_MODES);
	query_setting(&app, FPLINUX_UI_SETTING_INPUT_LOCALE);
	result = fplinux_ui_run(app.ui);
	lv_timer_delete(app.clock_timer);
	close_bluetooth(&app);
	fplinux_settings_wifi_free(app.wifi);
	fplinux_settings_ssh_free(app.ssh);
	fplinux_ui_close(app.ui);
	return result < 0;
}
