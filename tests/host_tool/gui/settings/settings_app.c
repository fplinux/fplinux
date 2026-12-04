/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include "fplinux-bluez-adapter.h"
#include "fplinux-language.h"
#include "settings-session-boundary.h"
#include "settings-bluetooth.h"
#include "settings-wifi.h"

#include <fplinux/fplinux-ui.h>
#include <fplinux/fplinux-ui-file-picker.h>
#include <fplinux/fplinux-ui-locale.h>
#include <fplinux/fplinux-ui-screen.h>
#include <fplinux/fplinux-ui-session.h>
#include <fplinux/fplinux-ui-session-internal.h>
#include <fplinux/fplinux-ui-system.h>
#include <fplinux/fplinux-ui-text.h>

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode)
{
	const char *release = getenv("FPLINUX_TEST_OS_RELEASE");
	const char *model = getenv("FPLINUX_TEST_DEVICE_TREE_MODEL");

	if (release && !strcmp(path, "/etc/os-release"))
		return __real_fopen(release, mode);
	if (!strcmp(path, "/proc/device-tree/model")) {
		if (model)
			return __real_fopen(model, mode);
		errno = ENOENT;
		return NULL;
	}
	return __real_fopen(path, mode);
}

/*
 * The real Settings application drives this test-owned screen stack and
 * session outbox. Rendering, Wayland, timer scheduling and the installed
 * language store are controlled boundaries, not exercised runtimes.
 */
struct row {
	char text[128];
	char detail[128];
	struct fplinux_ui_command action;
	int value;
	time_t date;
	bool hidden;
	bool interactive;
	bool selected;
	bool image;
	enum fplinux_ui_text_constraint constraint;
	const char *choices[3];
};

struct fplinux_ui_screen {
	char title[128];
	char message[128];
	struct row rows[16];
	size_t count;
	size_t focused;
	struct fplinux_ui_command commands[4];
	size_t command_count;
	fplinux_ui_command_cb command;
	fplinux_ui_change_cb change;
	void *context;
	bool is_form;
	bool editing;
	char select_label[128];
	char header_status[128];
	char image_source[256];
	unsigned int image_attempts;
};

struct fplinux_ui {
	fplinux_ui_event_cb event;
	void *context;
	struct fplinux_ui_screen *stack[8];
	size_t depth;
	struct fplinux_ui_session_message sent[64];
	size_t sent_count;
	struct fplinux_ui_theme theme;
	struct fplinux_ui_metrics metrics;
	char locale[4];
	char input_locale[4];
	unsigned int alerts;
	bool visible;
	fplinux_ui_close_cb prepare_close;
	void *close_context;
	enum fplinux_ui_close_response close_response;
	enum fplinux_ui_lifecycle lifecycle;
	struct fplinux_system_levels system_levels;
	bool system_levels_received;
	struct fplinux_ui_file_picker *picker;
};

struct fplinux_ui_file_picker {
	struct fplinux_ui *ui;
	fplinux_ui_file_picker_cb callback;
	void *context;
};

struct lv_timer_t {
	void *data;
};

static const char *scenario;
static bool resources_opened;
static int selected_profile;
static bool dark_theme;
static const char *expected_logo;
static const char *valid_public_key_path;
static const char *invalid_public_key_path;
static const struct settings_session_boundary *session_boundary;
int fplinux_settings_main(int argc, char **argv);

static void copy_text(char *target, size_t size, const char *text)
{
	int length = snprintf(target, size, "%s", text ? text : "");

	assert(length >= 0 && (size_t)length < size);
}

static struct fplinux_ui_screen *new_screen(const char *title)
{
	struct fplinux_ui_screen *screen = calloc(1, sizeof(*screen));

	assert(screen);
	copy_text(screen->title, sizeof(screen->title), title);
	return screen;
}

static struct fplinux_ui_screen *current(struct fplinux_ui *ui,
					 const char *title)
{
	assert(ui->depth);
	assert(!strcmp(ui->stack[ui->depth - 1]->title, title));
	return ui->stack[ui->depth - 1];
}

static size_t row_named(const struct fplinux_ui_screen *screen,
			const char *text)
{
	for (size_t i = 0; i < screen->count; i++)
		if (!strcmp(screen->rows[i].text, text))
			return i;
	assert(!"requested visible row is missing");
	return 0;
}

static bool has_row(const struct fplinux_ui_screen *screen, const char *text)
{
	for (size_t i = 0; i < screen->count; i++)
		if (!strcmp(screen->rows[i].text, text))
			return true;
	return false;
}

static void open_row(struct fplinux_ui *ui, const char *text)
{
	struct fplinux_ui_screen *screen = ui->stack[ui->depth - 1];

	screen->focused = row_named(screen, text);
	assert(screen->command);
	screen->command(ui, screen, FPLINUX_UI_SELECT_COMMAND, screen->context);
}

static void activate_form_row(struct fplinux_ui *ui, const char *text)
{
	struct fplinux_ui_screen *form = ui->stack[ui->depth - 1];
	size_t item = row_named(form, text);
	const struct row *row = &form->rows[item];

	assert(form->is_form && form->command && !row->hidden);
	assert(row->action.label && row->action.type == FPLINUX_UI_COMMAND_OK);
	form->focused = item;
	form->command(ui, form, row->action.id, form->context);
}

static void command(struct fplinux_ui *ui, enum fplinux_ui_command_type type)
{
	struct fplinux_ui_screen *screen = ui->stack[ui->depth - 1];

	assert(screen->command);
	for (size_t i = 0; i < screen->command_count; i++) {
		if (screen->commands[i].type == type) {
			bool alert = screen->message[0];

			if (alert)
				--ui->depth;
			screen->command(ui, screen, screen->commands[i].id,
					screen->context);
			if (alert)
				free(screen);
			return;
		}
	}
	if (type == FPLINUX_UI_COMMAND_BACK)
		return;
	assert(!"requested visible command is missing");
}

static void select_row(struct fplinux_ui *ui, const char *text)
{
	struct fplinux_ui_screen *screen = ui->stack[ui->depth - 1];
	size_t index = row_named(screen, text);

	assert(screen->change);
	for (size_t i = 0; i < screen->count; ++i)
		screen->rows[i].selected = i == index;
	screen->focused = index;
	screen->change(ui, screen, index, screen->context);
}

static void choose_row(struct fplinux_ui *ui, const char *text)
{
	size_t sent = ui->sent_count;

	select_row(ui, text);
	if (!strcmp(ui->stack[ui->depth - 1]->message,
		    "Changing this setting closes other apps. Unsaved changes may be lost.")) {
		assert(ui->sent_count == sent);
		command(ui, FPLINUX_UI_COMMAND_SCREEN);
	}
}

static void deliver_reply(struct fplinux_ui *ui,
			  const struct fplinux_ui_session_message *message)
{
	const struct fplinux_ui_setting *setting = &message->setting;
	struct fplinux_ui_event event = {
		.type = FPLINUX_UI_EVENT_SESSION,
		.session = message,
	};

	if (message->type == FPLINUX_UI_SESSION_SYSTEM_LEVELS) {
		ui->system_levels = message->system_levels;
		ui->system_levels_received = true;
		event.type = FPLINUX_UI_EVENT_SYSTEM_LEVELS;
		event.session = NULL;
		ui->event(ui, &event, ui->context);
		return;
	}

	if (message->applied) {
		if (setting->kind == FPLINUX_UI_SETTING_INPUT_LOCALE)
			copy_text(ui->input_locale, sizeof(ui->input_locale),
				  setting->value.locale);
		else if (setting->kind == FPLINUX_UI_SETTING_LOCALE)
			copy_text(ui->locale, sizeof(ui->locale),
				  setting->value.locale);
		else if (setting->kind == FPLINUX_UI_SETTING_THEME)
			ui->theme.kind =
				setting->value.theme ==
						FPLINUX_UI_SESSION_THEME_DARK ?
					FPLINUX_UI_THEME_DARK :
					FPLINUX_UI_THEME_LIGHT;
	}
	ui->event(ui, &event, ui->context);
}

static enum fplinux_system_level_kind
system_level_kind(enum fplinux_ui_setting_kind kind)
{
	switch (kind) {
	case FPLINUX_UI_SETTING_BRIGHTNESS:
	case FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW:
		return FPLINUX_SYSTEM_LEVEL_BRIGHTNESS;
	case FPLINUX_UI_SETTING_VOLUME:
	case FPLINUX_UI_SETTING_VOLUME_PREVIEW:
		return FPLINUX_SYSTEM_LEVEL_MEDIA;
	case FPLINUX_UI_SETTING_ALARM_VOLUME:
	case FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW:
		return FPLINUX_SYSTEM_LEVEL_ALARM;
	default:
		return FPLINUX_SYSTEM_LEVEL_COUNT;
	}
}

static void reply(struct fplinux_ui *ui, enum fplinux_ui_setting_kind kind,
		  enum fplinux_ui_setting_operation operation,
		  union fplinux_ui_setting_value value, const char *reason)
{
	struct fplinux_ui_session_message message = {
		.type = reason[0] ? FPLINUX_UI_SESSION_ERROR :
				    FPLINUX_UI_SESSION_SETTING,
		.applied = operation == FPLINUX_UI_SETTING_RESULT,
		.storage_error = !strcmp(reason, "save-failed") ? EIO : 0,
		.setting = {
			.kind = kind,
			.operation = operation,
			.value = value,
		},
	};
	enum fplinux_system_level_kind level_kind = system_level_kind(kind);

	copy_text(message.reason, sizeof(message.reason), reason);
	if (level_kind != FPLINUX_SYSTEM_LEVEL_COUNT && message.applied &&
	    ui->lifecycle == FPLINUX_UI_FOREGROUND) {
		struct fplinux_ui_session_message levels = {
			.type = FPLINUX_UI_SESSION_SYSTEM_LEVELS,
			.system_levels = ui->system_levels,
		};

		levels.system_levels.level[level_kind].availability =
			FPLINUX_SYSTEM_LEVEL_READY;
		levels.system_levels.level[level_kind].value =
			(unsigned int)value.level;
		deliver_reply(ui, &levels);
	}
	deliver_reply(ui, &message);
}

static void reply_result(struct fplinux_ui *ui,
			 enum fplinux_ui_setting_kind kind,
			 union fplinux_ui_setting_value value)
{
	reply(ui, kind, FPLINUX_UI_SETTING_RESULT, value, "");
}

bool fplinux_ui_audio_available(const struct fplinux_ui *ui)
{
	(void)ui;
	return true;
}

bool fplinux_ui_system_level_get(struct fplinux_ui *ui,
				 enum fplinux_system_level_kind kind,
				 struct fplinux_system_level_state *state)
{
	assert(ui && state && kind >= FPLINUX_SYSTEM_LEVEL_MEDIA &&
	       kind < FPLINUX_SYSTEM_LEVEL_COUNT);
	if (!ui->system_levels_received) {
		errno = EAGAIN;
		return false;
	}
	*state = ui->system_levels.level[kind];
	return true;
}

static void set_lifecycle(struct fplinux_ui *ui,
			  enum fplinux_ui_lifecycle lifecycle)
{
	struct fplinux_ui_event event = { .type = FPLINUX_UI_EVENT_LIFECYCLE };

	if (ui->lifecycle == lifecycle)
		return;
	ui->lifecycle = lifecycle;
	ui->event(ui, &event, ui->context);
}

static void set_visible(struct fplinux_ui *ui, bool visible)
{
	struct fplinux_ui_event event = {
		.type = FPLINUX_UI_EVENT_VISIBILITY,
		.visible = visible,
	};

	if (ui->visible == visible)
		return;
	ui->visible = visible;
	ui->event(ui, &event, ui->context);
}

static const union fplinux_ui_setting_value *
expect_sent(const struct fplinux_ui *ui, size_t index,
	    enum fplinux_ui_setting_kind kind,
	    enum fplinux_ui_setting_operation operation)
{
	assert(index < ui->sent_count);
	assert(ui->sent[index].type == FPLINUX_UI_SESSION_SETTING);
	assert(ui->sent[index].setting.kind == kind);
	assert(ui->sent[index].setting.operation == operation);
	return &ui->sent[index].setting.value;
}

static bool has_query(const struct fplinux_ui *ui, size_t first,
		      enum fplinux_ui_setting_kind kind)
{
	for (size_t i = first; i < ui->sent_count; i++)
		if (ui->sent[i].type == FPLINUX_UI_SESSION_SETTING &&
		    ui->sent[i].setting.kind == kind &&
		    ui->sent[i].setting.operation == FPLINUX_UI_SETTING_GET)
			return true;
	return false;
}

static void expect_level_sent(const struct fplinux_ui *ui, size_t index,
			      enum fplinux_ui_setting_kind kind,
			      enum fplinux_ui_setting_operation operation,
			      int level)
{
	assert(expect_sent(ui, index, kind, operation)->level == level);
}

static const char *detail(struct fplinux_ui *ui, const char *title,
			  const char *label)
{
	struct fplinux_ui_screen *screen = current(ui, title);

	return screen->rows[row_named(screen, label)].detail;
}

static void open_brightness(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *form;

	reply_result(ui, FPLINUX_UI_SETTING_BRIGHTNESS,
		     (union fplinux_ui_setting_value){ .level = 4 });
	open_row(ui, "Display");
	open_row(ui, "Brightness");
	form = current(ui, "Brightness");
	assert(form->rows[row_named(form, "Level")].value == 4);
}

static void preview(struct fplinux_ui *ui, int value)
{
	struct fplinux_ui_screen *form = current(ui, "Brightness");
	size_t item = row_named(form, "Level");

	form->rows[item].value = value;
	assert(form->change);
	form->change(ui, form, item, form->context);
}

static void close_notice(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *alert = ui->stack[--ui->depth];

	assert(alert->message[0] && alert->command_count == 1);
	assert(!strcmp(alert->commands[0].label, "Close"));
	/* The real alert leaves the stack before invoking its listener. */
	alert->command(ui, alert, alert->commands[0].id, alert->context);
	free(alert);
}

static void test_errors(struct fplinux_ui *ui)
{
	static const struct {
		enum fplinux_ui_setting_kind kind;
		enum fplinux_ui_setting_operation operation;
		union fplinux_ui_setting_value value;
		const char *reason;
		const char *title;
		const char *text;
		bool requery;
	} cases[] = {
		{ FPLINUX_UI_SETTING_SCREEN_OFF,
		  FPLINUX_UI_SETTING_SET,
		  { .seconds = 30 },
		  "unavailable",
		  "Screen timeout",
		  "This setting is unavailable now. Try again later.",
		  true },
		{ FPLINUX_UI_SETTING_AUTO_LOCK,
		  FPLINUX_UI_SETTING_SET,
		  { .seconds = 5 },
		  "failed",
		  "Auto-lock",
		  "The setting was not changed. Try again.",
		  true },
		{ FPLINUX_UI_SETTING_LOCALE,
		  FPLINUX_UI_SETTING_SET,
		  { .locale = "ru" },
		  "failed",
		  "Language",
		  "The setting was not changed. Try again.",
		  true },
		{ FPLINUX_UI_SETTING_INPUT_LOCALE,
		  FPLINUX_UI_SETTING_SET,
		  { .locale = "en" },
		  "failed",
		  "Input language",
		  "The setting was not changed. Try again.",
		  true },
		{ FPLINUX_UI_SETTING_THEME,
		  FPLINUX_UI_SETTING_RESULT,
		  { .theme = FPLINUX_UI_SESSION_THEME_DARK },
		  "save-failed",
		  "Theme",
		  "The setting is applied for this session. It was not saved.\nStorage input/output error",
		  false },
		{ FPLINUX_UI_SETTING_BRIGHTNESS,
		  FPLINUX_UI_SETTING_SET,
		  { .level = 7 },
		  "failed",
		  "Brightness",
		  "The setting was not changed. Try again.",
		  false },
		{ FPLINUX_UI_SETTING_TIME,
		  FPLINUX_UI_SETTING_SET,
		  { .time = { .year = 2026, .month = 10, .day = 2, .hour = 12 } },
		  "failed",
		  "Date and time",
		  "Check the date and time. Try again.",
		  false },
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		size_t sent = ui->sent_count;
		struct fplinux_ui_screen *alert;

		reply(ui, cases[i].kind, cases[i].operation, cases[i].value,
		      cases[i].reason);
		alert = current(ui, cases[i].title);
		assert(!strcmp(alert->message, cases[i].text));
		if (cases[i].requery) {
			assert(ui->sent_count == sent + 1);
			expect_sent(ui, sent, cases[i].kind,
				    FPLINUX_UI_SETTING_GET);
		} else {
			assert(ui->sent_count == sent);
		}
		close_notice(ui);
	}
}

static const struct appearance_choice {
	enum fplinux_ui_setting_kind kind;
	const char *group;
	const char *title;
	const char *before;
	const char *after;
	union fplinux_ui_setting_value old_value;
	union fplinux_ui_setting_value new_value;
} theme_choice = {
	.kind = FPLINUX_UI_SETTING_THEME,
	.group = "Display",
	.title = "Theme",
	.before = "Light",
	.after = "Dark",
	.old_value = { .theme = FPLINUX_UI_SESSION_THEME_LIGHT },
	.new_value = { .theme = FPLINUX_UI_SESSION_THEME_DARK },
}, locale_choice = {
	.kind = FPLINUX_UI_SETTING_LOCALE,
	.group = "Time & language",
	.title = "Language",
	.before = "English",
	.after = "Français",
	.old_value = { .locale = "en" },
	.new_value = { .locale = "fr" },
};

static void expect_choice_sent(const struct fplinux_ui *ui, size_t index,
			       const struct appearance_choice *choice)
{
	const union fplinux_ui_setting_value *value =
		expect_sent(ui, index, choice->kind, FPLINUX_UI_SETTING_SET);

	if (choice->kind == FPLINUX_UI_SETTING_THEME)
		assert(value->theme == choice->new_value.theme);
	else
		assert(!strcmp(value->locale, choice->new_value.locale));
}

static void test_notice_survives_reply(struct fplinux_ui *ui, bool theme)
{
	const struct appearance_choice *choice = theme ? &theme_choice :
							 &locale_choice;
	const char *title = choice->title;

	open_row(ui, choice->group);
	open_row(ui, title);
	choose_row(ui, choice->after);
	assert(!current(ui, title)->message[0]);
	assert(ui->depth == 3);
	reply(ui, choice->kind, FPLINUX_UI_SETTING_RESULT, choice->new_value,
	      "save-failed");
	assert(ui->depth == 3);
	assert(!strcmp(ui->stack[1]->title, choice->group));
	assert(!strcmp(ui->stack[1]->rows[theme ? 3 : 1].detail,
		       choice->after));
	assert(!strcmp(
		current(ui, title)->message,
		"The setting is applied for this session. It was not saved.\nStorage input/output error"));
	reply_result(ui, choice->kind, choice->new_value);
	assert(!strcmp(
		current(ui, title)->message,
		"The setting is applied for this session. It was not saved.\nStorage input/output error"));
	close_notice(ui);
	current(ui, choice->group);
	assert(ui->depth == 2);
	/* A later successful update must not recreate the old notice. */
	reply_result(ui, choice->kind, choice->new_value);
	current(ui, choice->group);
}

enum setting_outcome {
	SETTING_APPLIED,
	SETTING_FAILED,
	SETTING_SAVE_FAILED,
};

static void test_choice_reply(struct fplinux_ui *ui, bool theme,
			      enum setting_outcome outcome, bool queued_back)
{
	const struct appearance_choice *choice = theme ? &theme_choice :
							 &locale_choice;
	const char *group = choice->group;
	const char *title = choice->title;
	const char *before = choice->before;
	const char *after = choice->after;
	struct fplinux_ui_screen *selector;
	struct fplinux_ui_screen *list;
	size_t sent = ui->sent_count;
	bool failed = outcome == SETTING_FAILED;
	int back_id;

	open_row(ui, group);
	open_row(ui, title);
	choose_row(ui, before);
	current(ui, group);
	assert(ui->sent_count == sent);
	open_row(ui, title);
	command(ui, FPLINUX_UI_COMMAND_BACK);
	current(ui, group);
	assert(ui->sent_count == sent);
	open_row(ui, title);
	selector = current(ui, title);
	back_id = selector->commands[0].id;
	choose_row(ui, after);
	assert(current(ui, title) == selector && ui->depth == 3);
	assert(ui->sent_count == sent + 1);
	assert(selector->rows[row_named(selector, before)].selected);
	assert(!selector->rows[row_named(selector, after)].selected);
	expect_choice_sent(ui, sent, choice);
	choose_row(ui, after);
	assert(current(ui, title) == selector && ui->sent_count == sent + 1);
	if (queued_back) {
		/* Input may drain Select and both Back keys before a reply. */
		assert(selector->command_count == 0);
		assert(!selector->select_label[0]);
		assert(!strcmp(selector->header_status, "Applying…"));
		choose_row(ui, before);
		assert(selector->rows[row_named(selector, before)].selected);
		assert(!selector->rows[row_named(selector, after)].selected);
		selector->command(ui, selector, back_id, selector->context);
		selector->command(ui, selector, back_id, selector->context);
		assert(current(ui, title) == selector && ui->depth == 3);
		assert(ui->sent_count == sent + 1);
	}
	if (outcome != SETTING_APPLIED) {
		const char *notice =
			failed ?
				"The setting was not changed. Try again." :
				"The setting is applied for this session. It was not saved.\nStorage input/output error";

		reply(ui, choice->kind,
		      failed ? FPLINUX_UI_SETTING_SET :
			       FPLINUX_UI_SETTING_RESULT,
		      choice->new_value, failed ? "failed" : "save-failed");
		assert(!strcmp(current(ui, title)->message, notice));
		if (failed)
			expect_sent(ui, sent + 1, choice->kind,
				    FPLINUX_UI_SETTING_GET);
		else
			assert(ui->sent_count == sent + 1);
		/* An applied value and the query reply both leave the notice. */
		reply_result(ui, choice->kind,
			     failed ? choice->old_value : choice->new_value);
		assert(!strcmp(current(ui, title)->message, notice));
		if (!failed) {
			reply_result(ui, choice->kind, choice->new_value);
			assert(!strcmp(current(ui, title)->message, notice));
		}
		close_notice(ui);
	} else {
		reply_result(ui, choice->kind, choice->new_value);
	}
	list = current(ui, group);
	assert(ui->depth == 2 && list->focused == row_named(list, title));
	assert(!strcmp(detail(ui, group, title), failed ? before : after));
	open_row(ui, title);
	list = current(ui, title);
	assert(list->rows[row_named(list, failed ? before : after)].selected);
	assert(!list->rows[row_named(list, failed ? after : before)].selected);
	assert(list->focused == row_named(list, failed ? before : after));
	if (queued_back) {
		command(ui, FPLINUX_UI_COMMAND_BACK);
		current(ui, group);
		command(ui, FPLINUX_UI_COMMAND_BACK);
		current(ui, "Settings");
		assert(ui->depth == 1);
	}
}

static void test_choice_home_before_request(struct fplinux_ui *ui, bool theme)
{
	const struct appearance_choice *choice = theme ? &theme_choice :
							 &locale_choice;
	const char *group = choice->group;
	const char *title = choice->title;
	const char *after = choice->after;
	struct fplinux_ui_screen *selector;
	size_t sent;
	unsigned int alerts;

	session_boundary->flush(session_boundary->context, ui);
	open_row(ui, group);
	open_row(ui, title);
	selector = current(ui, title);
	choose_row(ui, after);
	alerts = ui->alerts;
	sent = ui->sent_count;
	expect_choice_sent(ui, sent - 1, choice);
	command(ui, FPLINUX_UI_COMMAND_BACK);
	assert(current(ui, title) == selector);
	/* Home travels separately and reaches the manager before this outbox. */
	session_boundary->home(session_boundary->context);
	session_boundary->flush(session_boundary->context, ui);
	assert(ui->lifecycle == FPLINUX_UI_BACKGROUND && !ui->visible);
	assert(ui->alerts == alerts + 1);
	assert(!strcmp(current(ui, title)->message,
		       "The setting was not changed. Try again."));
	close_notice(ui);
	/* A rejected background query must not leave this selector waiting. */
	session_boundary->resume(session_boundary->context);
	session_boundary->flush(session_boundary->context, ui);
	assert(ui->lifecycle == FPLINUX_UI_FOREGROUND && ui->visible);
	if (ui->depth == 3)
		command(ui, FPLINUX_UI_COMMAND_BACK);
	current(ui, group);
	assert(ui->depth == 2);
	assert(!strcmp(detail(ui, group, title), choice->before));
	open_row(ui, title);
	sent = ui->sent_count;
	choose_row(ui, after);
	assert(ui->sent_count == sent + 1);
	expect_choice_sent(ui, sent, choice);
	/* The second selection retains the visual barrier until its reply. */
	selector = current(ui, title);
	command(ui, FPLINUX_UI_COMMAND_BACK);
	assert(current(ui, title) == selector && ui->depth == 3);
}

static void test_change_warning_can_cancel(struct fplinux_ui *ui, bool theme)
{
	const char *title = theme ? "Theme" : "Language";
	const char *before = theme ? "Light" : "English";
	size_t sent = ui->sent_count;

	open_row(ui, theme ? "Display" : "Time & language");
	open_row(ui, title);
	select_row(ui, theme ? "Dark" : "Français");
	assert(ui->sent_count == sent);
	assert(!strcmp(
		current(ui, title)->message,
		"Changing this setting closes other apps. Unsaved changes may be lost."));
	command(ui, FPLINUX_UI_COMMAND_CANCEL);
	struct fplinux_ui_screen *selector = current(ui, title);

	assert(ui->depth == 3 &&
	       selector->focused == row_named(selector, before));
	assert(selector->rows[row_named(selector, before)].selected);
	assert(ui->sent_count == sent);
}

static void
test_pending_choice_recovers_after_visibility_only(struct fplinux_ui *ui,
						   bool theme)
{
	const struct appearance_choice *choice = theme ? &theme_choice :
							 &locale_choice;
	const char *group = choice->group;
	const char *title = choice->title;

	open_row(ui, group);
	open_row(ui, title);
	choose_row(ui, choice->after);
	size_t sent = ui->sent_count;

	set_visible(ui, false);
	reply(ui, choice->kind, FPLINUX_UI_SETTING_SET, choice->new_value,
	      "not-foreground");
	assert(ui->lifecycle == FPLINUX_UI_FOREGROUND);
	assert(ui->sent_count == sent);
	close_notice(ui);
	command(ui, FPLINUX_UI_COMMAND_BACK);
	assert(ui->depth == 3);
	set_visible(ui, true);
	assert(ui->sent_count == sent + 1);
	expect_sent(ui, sent, choice->kind, FPLINUX_UI_SETTING_GET);
	reply_result(ui, choice->kind, choice->old_value);
	current(ui, group);
	assert(ui->depth == 2);
}

static void test_brightness_save_retries_current_value(struct fplinux_ui *ui)
{
	open_brightness(ui);
	preview(ui, 8);
	command(ui, FPLINUX_UI_COMMAND_OK);
	reply(ui, FPLINUX_UI_SETTING_BRIGHTNESS, FPLINUX_UI_SETTING_RESULT,
	      (union fplinux_ui_setting_value){ .level = 8 }, "save-failed");
	assert(!strcmp(ui->stack[1]->rows[0].detail, "8"));
	close_notice(ui);
	open_row(ui, "Brightness");
	size_t sent = ui->sent_count;

	command(ui, FPLINUX_UI_COMMAND_OK);
	assert(ui->sent_count == sent + 1);
	expect_level_sent(ui, sent, FPLINUX_UI_SETTING_BRIGHTNESS,
			  FPLINUX_UI_SETTING_SET, 8);
}

static void test_sound_controls(struct fplinux_ui *ui, bool headphones)
{
	size_t sent = ui->sent_count;
	struct fplinux_ui_screen *form;
	enum fplinux_audio_route route =
		headphones ? FPLINUX_AUDIO_ROUTE_HEADPHONES :
			     FPLINUX_AUDIO_ROUTE_SPEAKER;

	open_row(ui, "Sound");
	assert(has_query(ui, sent, FPLINUX_UI_SETTING_AUDIO_OUTPUT));
	assert(has_query(ui, sent, FPLINUX_UI_SETTING_AUDIO_OUTPUTS));
	reply_result(ui, FPLINUX_UI_SETTING_VOLUME,
		     (union fplinux_ui_setting_value){ .level = 0 });
	reply_result(ui, FPLINUX_UI_SETTING_ALARM_VOLUME,
		     (union fplinux_ui_setting_value){ .level = 8 });
	reply_result(ui, FPLINUX_UI_SETTING_AUDIO_OUTPUTS,
		     (union fplinux_ui_setting_value){
			     .routes = FPLINUX_UI_AUDIO_OUTPUT(
					       FPLINUX_AUDIO_ROUTE_AUTO) |
				       FPLINUX_UI_AUDIO_OUTPUT(route),
		     });
	reply_result(ui, FPLINUX_UI_SETTING_AUDIO_OUTPUT,
		     (union fplinux_ui_setting_value){
			     .route = FPLINUX_AUDIO_ROUTE_AUTO,
		     });
	assert(!strcmp(detail(ui, "Sound", "Media volume"), "0"));
	assert(!strcmp(detail(ui, "Sound", "Alarm volume"), "8"));
	assert(!strcmp(detail(ui, "Sound", "Output"), "Automatic"));
	open_row(ui, "Media volume");
	form = current(ui, "Media volume");
	assert(form->rows[0].value == 0);
	form->rows[0].value = 1;
	form->change(ui, form, 0, form->context);
	expect_level_sent(ui, ui->sent_count - 1,
			  FPLINUX_UI_SETTING_VOLUME_PREVIEW,
			  FPLINUX_UI_SETTING_PREVIEW, 1);
	reply_result(ui, FPLINUX_UI_SETTING_VOLUME_PREVIEW,
		     (union fplinux_ui_setting_value){ .level = 2 });
	assert(form->rows[0].value == 2);
	command(ui, FPLINUX_UI_COMMAND_OK);
	expect_sent(ui, ui->sent_count - 1, FPLINUX_UI_SETTING_VOLUME_COMMIT,
		    FPLINUX_UI_SETTING_COMMIT);
	assert(current(ui, "Media volume") == form);
	reply_result(ui, FPLINUX_UI_SETTING_VOLUME,
		     (union fplinux_ui_setting_value){ .level = 2 });
	current(ui, "Sound");
	open_row(ui, "Alarm volume");
	form = current(ui, "Alarm volume");
	assert(form->rows[0].value == 8);
	form->rows[0].value = 0;
	form->change(ui, form, 0, form->context);
	expect_level_sent(ui, ui->sent_count - 1,
			  FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW,
			  FPLINUX_UI_SETTING_PREVIEW, 0);
	command(ui, FPLINUX_UI_COMMAND_CANCEL);
	expect_sent(ui, ui->sent_count - 1,
		    FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW,
		    FPLINUX_UI_SETTING_CANCEL);
	current(ui, "Sound");
	open_row(ui, "Output");
	form = current(ui, "Output");
	assert(form->count == 2 && has_row(form, "Automatic"));
	assert(form->rows[row_named(form, "Automatic")].selected);
	assert(has_row(form, headphones ? "Wired headphones" : "Speaker"));
	assert(!has_row(form, headphones ? "Speaker" : "Wired headphones"));
	select_row(ui, headphones ? "Wired headphones" : "Speaker");
	assert(expect_sent(ui, ui->sent_count - 1,
			   FPLINUX_UI_SETTING_AUDIO_OUTPUT,
			   FPLINUX_UI_SETTING_SET)
		       ->route == route);
	reply_result(ui, FPLINUX_UI_SETTING_AUDIO_OUTPUT,
		     (union fplinux_ui_setting_value){ .route = route });
	assert(!strcmp(detail(ui, "Sound", "Output"),
		       headphones ? "Wired headphones" : "Speaker"));
}

static void test_automatic_sleep(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *display;
	struct fplinux_ui_screen *selector;
	const unsigned int normal = 1U << FPLINUX_UI_AUTOSLEEP_NORMAL;
	const unsigned int deep = 1U << FPLINUX_UI_AUTOSLEEP_DEEP;

	assert(has_query(ui, 0, FPLINUX_UI_SETTING_AUTOSLEEP));
	assert(has_query(ui, 0, FPLINUX_UI_SETTING_AUTOSLEEP_MODES));
	open_row(ui, "Display");
	display = current(ui, "Display");
	reply_result(ui, FPLINUX_UI_SETTING_AUTOSLEEP,
		     (union fplinux_ui_setting_value){
			     .autosleep = FPLINUX_UI_AUTOSLEEP_OFF,
		     });
	assert(!has_row(display, "Automatic sleep"));
	reply_result(ui, FPLINUX_UI_SETTING_AUTOSLEEP_MODES,
		     (union fplinux_ui_setting_value){ .autosleep_modes =
							       normal });
	assert(!strcmp(detail(ui, "Display", "Automatic sleep"), "Off"));
	open_row(ui, "Automatic sleep");
	selector = current(ui, "Automatic sleep");
	assert(has_row(selector, "Normal"));
	assert(!has_row(selector, "Deep (experimental)"));
	assert(selector->rows[row_named(selector, "Off")].selected);
	select_row(ui, "Normal");
	assert(expect_sent(ui, ui->sent_count - 1, FPLINUX_UI_SETTING_AUTOSLEEP,
			   FPLINUX_UI_SETTING_SET)
		       ->autosleep == FPLINUX_UI_AUTOSLEEP_NORMAL);
	assert(!strcmp(detail(ui, "Display", "Automatic sleep"), "Off"));
	reply_result(ui, FPLINUX_UI_SETTING_AUTOSLEEP,
		     (union fplinux_ui_setting_value){
			     .autosleep = FPLINUX_UI_AUTOSLEEP_NORMAL,
		     });
	assert(!strcmp(detail(ui, "Display", "Automatic sleep"), "Normal"));

	reply_result(ui, FPLINUX_UI_SETTING_AUTOSLEEP_MODES,
		     (union fplinux_ui_setting_value){ .autosleep_modes =
							       deep });
	open_row(ui, "Automatic sleep");
	selector = current(ui, "Automatic sleep");
	assert(has_row(selector, "Off"));
	assert(!has_row(selector, "Normal"));
	assert(has_row(selector, "Deep (experimental)"));
	reply_result(ui, FPLINUX_UI_SETTING_AUTOSLEEP_MODES,
		     (union fplinux_ui_setting_value){
			     .autosleep_modes = normal | deep,
		     });
	assert(has_row(selector, "Normal"));
	assert(selector->rows[row_named(selector, "Normal")].selected);
	select_row(ui, "Deep (experimental)");
	assert(expect_sent(ui, ui->sent_count - 1, FPLINUX_UI_SETTING_AUTOSLEEP,
			   FPLINUX_UI_SETTING_SET)
		       ->autosleep == FPLINUX_UI_AUTOSLEEP_DEEP);
	reply_result(ui, FPLINUX_UI_SETTING_AUTOSLEEP,
		     (union fplinux_ui_setting_value){
			     .autosleep = FPLINUX_UI_AUTOSLEEP_DEEP,
		     });
	assert(!strcmp(detail(ui, "Display", "Automatic sleep"),
		       "Deep (experimental)"));
	reply_result(ui, FPLINUX_UI_SETTING_AUTOSLEEP_MODES,
		     (union fplinux_ui_setting_value){ .autosleep_modes = 0 });
	assert(!has_row(display, "Automatic sleep"));
}

static void
test_save_failure_preserves_state_and_cause(struct fplinux_ui *ui,
					    enum fplinux_storage_state state,
					    int error, const char *expected)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_ERROR,
		.applied = true,
		.storage_state = state,
		.storage_error = error,
		.setting = {
			.kind = FPLINUX_UI_SETTING_THEME,
			.operation = FPLINUX_UI_SETTING_RESULT,
			.value = { .theme = FPLINUX_UI_SESSION_THEME_DARK },
		},
		.reason = "save-failed",
	};

	open_row(ui, "Display");
	open_row(ui, "Theme");
	choose_row(ui, "Dark");
	size_t sent = ui->sent_count;

	deliver_reply(ui, &message);
	assert(ui->sent_count == sent);
	assert(!strcmp(current(ui, "Theme")->message, expected));
	assert(!strcmp(ui->stack[1]->rows[3].detail, "Dark"));
	/* An unchanged locale reply preserves the current group and its error. */
	reply_result(ui, FPLINUX_UI_SETTING_LOCALE,
		     (union fplinux_ui_setting_value){ .locale = "en" });
	assert(ui->depth == 3 && !strcmp(ui->stack[1]->title, "Display"));
	assert(!strcmp(ui->stack[1]->rows[3].detail, "Dark"));
	assert(!strcmp(current(ui, "Theme")->message, expected));
	assert(ui->sent_count == sent);
	close_notice(ui);
	current(ui, "Display");
	assert(!strcmp(detail(ui, "Display", "Theme"), "Dark"));
}

static void test_session_save_failure_rebuilds_before_ack(struct fplinux_ui *ui)
{
	session_boundary->flush(session_boundary->context, ui);
	open_row(ui, "Display");
	open_row(ui, "Theme");
	choose_row(ui, "Dark");
	size_t sent = ui->sent_count;

	session_boundary->flush(session_boundary->context, ui);
	assert(ui->theme.kind == FPLINUX_UI_THEME_DARK);
	assert(ui->sent_count == sent);
	assert(ui->depth == 3 && !strcmp(ui->stack[1]->title, "Display"));
	assert(!strcmp(ui->stack[1]->rows[3].detail, "Dark"));
	assert(!strcmp(
		current(ui, "Theme")->message,
		"The setting is applied for this session. It was not saved.\nStorage input/output error"));
}

static void test_session_preview_cancel_preserves_retry(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *form;
	size_t sent;

	session_boundary->flush(session_boundary->context, ui);
	open_row(ui, "Display");
	open_row(ui, "Screen timeout");
	select_row(ui, "1 min");
	session_boundary->flush(session_boundary->context, ui);
	current(ui, "Screen timeout");
	close_notice(ui);
	assert(!strcmp(detail(ui, "Display", "Screen timeout"), "1 min"));
	open_row(ui, "Brightness");
	form = current(ui, "Brightness");
	assert(form->rows[row_named(form, "Level")].value == 7);
	preview(ui, 8);
	session_boundary->flush(session_boundary->context, ui);
	command(ui, FPLINUX_UI_COMMAND_CANCEL);
	session_boundary->flush(session_boundary->context, ui);
	assert(!strcmp(detail(ui, "Display", "Brightness"), "7"));
	session_boundary->recover_storage(session_boundary->context);
	open_row(ui, "Screen timeout");
	sent = ui->sent_count;
	select_row(ui, "1 min");
	assert(ui->sent_count == sent + 1);
	assert(expect_sent(ui, sent, FPLINUX_UI_SETTING_SCREEN_OFF,
			   FPLINUX_UI_SETTING_SET)
		       ->seconds == 60);
	session_boundary->flush(session_boundary->context, ui);
	open_row(ui, "Screen timeout");
	sent = ui->sent_count;
	select_row(ui, "1 min");
	assert(ui->sent_count == sent);
	current(ui, "Display");
}

bool settings_session_next_request(struct fplinux_ui *ui, size_t *index,
				   struct fplinux_ui_session_message *message)
{
	if (*index == ui->sent_count)
		return false;
	assert(*index < ui->sent_count);
	*message = ui->sent[(*index)++];
	return true;
}

void settings_session_receive(struct fplinux_ui *ui,
			      const struct fplinux_ui_session_message *message)
{
	if (message->type == FPLINUX_UI_SESSION_ACTIVATION) {
		const struct fplinux_ui_event event = {
			.type = FPLINUX_UI_EVENT_ACTIVATION,
			.activation =
				message->activation ==
						FPLINUX_UI_SESSION_ACTIVATION_OPEN ?
					FPLINUX_UI_ACTIVATION_OPEN :
					FPLINUX_UI_ACTIVATION_RESUME,
		};
		const struct fplinux_ui_session_message ack = {
			.type = FPLINUX_UI_SESSION_ACTIVATION_ACK,
			.serial = message->serial,
		};

		ui->event(ui, &event, ui->context);
		assert(fplinux_ui_send(ui, &ack));
	} else if (message->type == FPLINUX_UI_SESSION_LIFECYCLE) {
		enum fplinux_ui_lifecycle lifecycle =
			message->lifecycle == FPLINUX_UI_SESSION_FOREGROUND ?
				FPLINUX_UI_FOREGROUND :
				FPLINUX_UI_BACKGROUND;

		set_lifecycle(ui, lifecycle);
	} else if (message->type == FPLINUX_UI_SESSION_VISIBILITY) {
		set_visible(ui, message->visible);
	} else if (message->type == FPLINUX_UI_SESSION_SETTING ||
		   message->type == FPLINUX_UI_SESSION_ERROR ||
		   message->type == FPLINUX_UI_SESSION_SYSTEM_LEVELS) {
		deliver_reply(ui, message);
	}
}

static void test_preview_failure(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *form;
	size_t sent;

	open_brightness(ui);
	form = current(ui, "Brightness");
	preview(ui, 7);
	sent = ui->sent_count;
	expect_level_sent(ui, sent - 1, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
			  FPLINUX_UI_SETTING_PREVIEW, 7);
	reply(ui, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
	      FPLINUX_UI_SETTING_PREVIEW,
	      (union fplinux_ui_setting_value){ .level = 7 }, "unavailable");
	assert(form->rows[row_named(form, "Level")].value == 4);
	assert(!strcmp(current(ui, "Brightness")->message,
		       "This setting is unavailable now. Try again later."));
	assert(ui->sent_count == sent + 1);
	expect_sent(ui, sent, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
		    FPLINUX_UI_SETTING_CANCEL);
	assert(ui->alerts == 1);
	/* Replies for already queued preview steps do not add more notices. */
	reply(ui, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
	      FPLINUX_UI_SETTING_PREVIEW,
	      (union fplinux_ui_setting_value){ .level = 8 }, "unavailable");
	reply(ui, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
	      FPLINUX_UI_SETTING_CANCEL, (union fplinux_ui_setting_value){ 0 },
	      "unavailable");
	assert(ui->alerts == 1 && ui->sent_count == sent + 1);
	close_notice(ui);
	command(ui, FPLINUX_UI_COMMAND_CANCEL);
	assert(ui->sent_count == sent + 1);
	assert(!strcmp(detail(ui, "Display", "Brightness"), "4"));
}

static void test_brightness_finish(struct fplinux_ui *ui, bool save)
{
	size_t sent;

	open_brightness(ui);
	preview(ui, 8);
	sent = ui->sent_count;
	expect_level_sent(ui, sent - 1, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
			  FPLINUX_UI_SETTING_PREVIEW, 8);
	command(ui, save ? FPLINUX_UI_COMMAND_OK : FPLINUX_UI_COMMAND_CANCEL);
	assert(ui->sent_count == sent + 1);
	if (save)
		expect_level_sent(ui, sent, FPLINUX_UI_SETTING_BRIGHTNESS,
				  FPLINUX_UI_SETTING_SET, 8);
	else
		expect_sent(ui, sent, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
			    FPLINUX_UI_SETTING_CANCEL);
	current(ui, "Display");
	/* The stored level changes only with a manager reply. */
	assert(!strcmp(detail(ui, "Display", "Brightness"), "4"));
	if (save) {
		reply_result(ui, FPLINUX_UI_SETTING_BRIGHTNESS,
			     (union fplinux_ui_setting_value){ .level = 8 });
		assert(!strcmp(detail(ui, "Display", "Brightness"), "8"));
	}
}

static void test_brightness_background(struct fplinux_ui *ui, bool save)
{
	struct fplinux_ui_screen *form;
	size_t sent;

	open_brightness(ui);
	form = current(ui, "Brightness");
	preview(ui, 8);
	expect_level_sent(ui, ui->sent_count - 1,
			  FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
			  FPLINUX_UI_SETTING_PREVIEW, 8);
	set_lifecycle(ui, FPLINUX_UI_BACKGROUND);
	assert(form->rows[row_named(form, "Level")].value == 4);
	/* An acknowledgement already in flight cannot revive the preview. */
	reply_result(ui, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
		     (union fplinux_ui_setting_value){ .level = 8 });
	set_visible(ui, false);
	set_lifecycle(ui, FPLINUX_UI_FOREGROUND);
	set_visible(ui, true);
	assert(current(ui, "Brightness") == form && ui->depth == 3);
	assert(form->rows[row_named(form, "Level")].value == 4);
	sent = ui->sent_count;
	command(ui, save ? FPLINUX_UI_COMMAND_OK : FPLINUX_UI_COMMAND_CANCEL);
	assert(ui->sent_count == sent + (save ? 1 : 0));
	if (save)
		expect_level_sent(ui, sent, FPLINUX_UI_SETTING_BRIGHTNESS,
				  FPLINUX_UI_SETTING_SET, 4);
	assert(!strcmp(detail(ui, "Display", "Brightness"), "4"));
}

static void test_brightness_hidden(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *form;
	size_t sent;

	open_brightness(ui);
	form = current(ui, "Brightness");
	preview(ui, 8);
	sent = ui->sent_count;
	/* A temporary overlay or lock hides the foreground task. */
	set_visible(ui, false);
	assert(fplinux_ui_lifecycle(ui) == FPLINUX_UI_FOREGROUND);
	reply_result(ui, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
		     (union fplinux_ui_setting_value){ .level = 8 });
	set_visible(ui, true);
	assert(current(ui, "Brightness") == form && ui->depth == 3);
	assert(form->rows[row_named(form, "Level")].value == 8);
	assert(ui->sent_count == sent);
	command(ui, FPLINUX_UI_COMMAND_OK);
	assert(ui->sent_count == sent + 1);
	expect_level_sent(ui, sent, FPLINUX_UI_SETTING_BRIGHTNESS,
			  FPLINUX_UI_SETTING_SET, 8);
}

static void test_input_language(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *list;
	size_t sent = ui->sent_count;

	assert(has_query(ui, 0, FPLINUX_UI_SETTING_INPUT_LOCALE));
	open_row(ui, "Input");
	assert(!strcmp(detail(ui, "Input", "Input language"), "Русский"));
	open_row(ui, "Input language");
	list = current(ui, "Input language");
	/* System-only, unavailable and unusable-map definitions are omitted. */
	assert(list->count == 2);
	assert(!strcmp(list->rows[0].text, "English"));
	assert(!strcmp(list->rows[1].text, "Русский"));
	assert(!list->rows[0].selected && list->rows[1].selected);
	assert(list->focused == 1);
	choose_row(ui, "Русский");
	current(ui, "Input");
	assert(ui->sent_count == sent);
	open_row(ui, "Input language");
	choose_row(ui, "English");
	assert(ui->sent_count == sent + 1);
	assert(!strcmp(expect_sent(ui, sent, FPLINUX_UI_SETTING_INPUT_LOCALE,
				   FPLINUX_UI_SETTING_SET)
			       ->locale,
		       "en"));
	assert(!strcmp(fplinux_ui_locale(ui), "en"));
	assert(!strcmp(fplinux_ui_input_locale(ui), "ru"));
	reply(ui, FPLINUX_UI_SETTING_INPUT_LOCALE, FPLINUX_UI_SETTING_SET,
	      (union fplinux_ui_setting_value){ .locale = "en" }, "failed");
	assert(!strcmp(current(ui, "Input language")->message,
		       "The setting was not changed. Try again."));
	expect_sent(ui, sent + 1, FPLINUX_UI_SETTING_INPUT_LOCALE,
		    FPLINUX_UI_SETTING_GET);
	close_notice(ui);
	reply(ui, FPLINUX_UI_SETTING_INPUT_LOCALE, FPLINUX_UI_SETTING_GET,
	      (union fplinux_ui_setting_value){ 0 }, "unavailable");
	assert(!strcmp(detail(ui, "Input", "Input language"), "Unavailable"));
	reply_result(ui, FPLINUX_UI_SETTING_INPUT_LOCALE,
		     (union fplinux_ui_setting_value){ .locale = "en" });
	assert(!strcmp(detail(ui, "Input", "Input language"), "English"));
	open_row(ui, "Input language");
	list = current(ui, "Input language");
	assert(list->count == 2);
	assert(!strcmp(list->rows[0].text, "English"));
	assert(!strcmp(list->rows[1].text, "Русский"));
	assert(list->rows[0].selected && !list->rows[1].selected);
	assert(list->focused == 0);
	command(ui, FPLINUX_UI_COMMAND_BACK);
	command(ui, FPLINUX_UI_COMMAND_BACK);
	open_row(ui, "Time & language");
	open_row(ui, "Language");
	list = current(ui, "Language");
	assert(list->count == 2);
	assert(!strcmp(list->rows[0].text, "English"));
	assert(!strcmp(list->rows[1].text, "Français"));
}

static void test_about(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *root = current(ui, "Settings");
	struct fplinux_ui_screen *form;
	size_t sent = ui->sent_count;
	size_t about = row_named(root, "About");
	bool missing_logo = !strcmp(scenario, "about-missing-logo");

	open_row(ui, "About");
	form = current(ui, "About");
	assert(ui->depth == 2 && form->is_form && !form->change);
	assert(form->image_attempts == 1);
	assert(!strcmp(form->image_source, expected_logo));
	assert(form->rows[0].image == !missing_logo);
	assert(form->rows[row_named(form, "System")].detail[0]);
	assert(form->rows[row_named(form, "Kernel")].detail[0]);
	assert(form->rows[row_named(form, "Free memory")].detail[0]);
	if (!strcmp(scenario, "about-model"))
		assert(!strcmp(form->rows[row_named(form, "Model")].detail,
			       "Example Phone 42"));
	else
		assert(!has_row(form, "Model"));
	for (size_t i = 0; i < form->count; i++)
		if (!form->rows[i].image)
			printf("%s: %s\n", form->rows[i].text,
			       form->rows[i].detail);
	command(ui, FPLINUX_UI_COMMAND_BACK);
	assert(current(ui, "Settings") == root && ui->depth == 1);
	assert(root->focused == about && ui->sent_count == sent);
}

struct fplinux_ui *fplinux_ui_open(const char *app_id,
				   fplinux_ui_event_cb callback, void *context)
{
	struct fplinux_ui *ui = calloc(1, sizeof(*ui));

	assert(!strcmp(app_id, "org.fplinux.settings"));
	resources_opened = true;
	assert(ui);
	ui->event = callback;
	ui->context = context;
	copy_text(ui->locale, sizeof(ui->locale), "en");
	copy_text(ui->input_locale, sizeof(ui->input_locale), "ru");
	ui->theme.kind = dark_theme ? FPLINUX_UI_THEME_DARK :
				      FPLINUX_UI_THEME_LIGHT;
	ui->metrics.profile = selected_profile;
	ui->visible = true;
	ui->lifecycle = FPLINUX_UI_FOREGROUND;
	for (unsigned int i = 0; i < FPLINUX_SYSTEM_LEVEL_COUNT; ++i)
		ui->system_levels.level[i].maximum = 10;
	ui->system_levels.level[FPLINUX_SYSTEM_LEVEL_BRIGHTNESS].minimum = 1;
	return ui;
}

static const union fplinux_ui_setting_value february_29_0845 = {
	.time = { .year = 2024, .month = 2, .day = 29, .hour = 8, .minute = 45 },
};

static const union fplinux_ui_setting_value february_29_0900 = {
	.time = { .year = 2024, .month = 2, .day = 29, .hour = 9 },
};

static void expect_time_sent(const struct fplinux_ui *ui, size_t index,
			     struct fplinux_ui_setting_time expected)
{
	const struct fplinux_ui_setting_time *time =
		&expect_sent(ui, index, FPLINUX_UI_SETTING_TIME,
			     FPLINUX_UI_SETTING_SET)
			 ->time;

	assert(time->year == expected.year);
	assert(time->month == expected.month);
	assert(time->day == expected.day);
	assert(time->hour == expected.hour);
	assert(time->minute == expected.minute);
	assert(time->second == expected.second);
}

static void test_date_save_retains_draft(struct fplinux_ui *ui,
					 const char *outcome)
{
	struct fplinux_ui_screen *form;
	union fplinux_ui_setting_value result = february_29_0845;
	size_t sent = ui->sent_count;
	bool editing = !strcmp(outcome, "editing");
	bool success = !strcmp(outcome, "success");
	bool partial = !strcmp(outcome, "partial");

	open_row(ui, "Time & language");
	open_row(ui, "Date and time");
	form = current(ui, "Date and time");
	form->rows[0].date = 1709164800; /* 2024-02-29 */
	form->rows[1].date = 1704098700; /* 08:45 UTC */
	form->focused = 1;
	form->change(ui, form, 0, form->context);
	form->change(ui, form, 1, form->context);
	activate_form_row(ui, "Save");
	assert(current(ui, "Date and time") == form);
	assert(!strcmp(form->rows[1].text, "Time (UTC)"));
	expect_time_sent(ui, sent, february_29_0845.time);
	assert(form->command_count == 0);
	assert(form->rows[row_named(form, "Save")].hidden);
	assert(!strcmp(form->header_status, "Saving…"));
	form->editing = editing;
	set_lifecycle(ui, FPLINUX_UI_BACKGROUND);
	set_visible(ui, false);
	assert(form->rows[0].date == 1709164800);
	assert(form->rows[1].date == 1704098700 && form->focused == 1);
	if (success)
		result.time.second = 1;
	if (success || editing)
		reply_result(ui, FPLINUX_UI_SETTING_TIME, result);
	else
		reply(ui, FPLINUX_UI_SETTING_TIME,
		      partial ? FPLINUX_UI_SETTING_RESULT :
				FPLINUX_UI_SETTING_SET,
		      result,
		      !strcmp(outcome, "not-foreground") ? "not-foreground" :
							   "failed");
	assert(ui->lifecycle == FPLINUX_UI_BACKGROUND && !ui->visible);
	assert(ui->sent_count == sent + 1);
	set_lifecycle(ui, FPLINUX_UI_FOREGROUND);
	assert(ui->sent_count == sent + 1);
	sent = ui->sent_count;
	set_visible(ui, true);
	if (editing) {
		assert(current(ui, "Date and time") == form && form->editing);
		form->editing = false;
		assert(ui->prepare_close(ui, ui->close_context) ==
		       FPLINUX_UI_CLOSE_READY);
		activate_form_row(ui, "Save");
		current(ui, "Time & language");
		assert(ui->sent_count == sent);
		return;
	}
	if (success) {
		current(ui, "Time & language");
		return;
	}
	close_notice(ui);
	assert(current(ui, "Date and time") == form);
	assert(form->rows[0].date == 1709164800);
	assert(form->rows[1].date == 1704098700 && form->focused == 1);
	activate_form_row(ui, "Save");
	expect_time_sent(ui, sent, february_29_0845.time);
	reply_result(ui, FPLINUX_UI_SETTING_TIME, february_29_0845);
	current(ui, "Time & language");
}

static void test_date_prepare_close(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *form;

	assert(ui->prepare_close);
	assert(ui->prepare_close(ui, ui->close_context) ==
	       FPLINUX_UI_CLOSE_READY);
	open_row(ui, "Time & language");
	open_row(ui, "Date and time");
	form = current(ui, "Date and time");
	form->editing = true;
	assert(ui->prepare_close(ui, ui->close_context) ==
	       FPLINUX_UI_CLOSE_WAIT);
	command(ui, FPLINUX_UI_COMMAND_CANCEL);
	assert(ui->close_response == FPLINUX_UI_CLOSE_CANCEL);
	assert(current(ui, "Date and time") == form && form->editing);
	form->editing = false;
	form->change(ui, form, 0, form->context);
	assert(ui->prepare_close(ui, ui->close_context) ==
	       FPLINUX_UI_CLOSE_WAIT);
	set_lifecycle(ui, FPLINUX_UI_BACKGROUND);
	set_visible(ui, false);
	assert(ui->depth == 4);
	set_lifecycle(ui, FPLINUX_UI_FOREGROUND);
	set_visible(ui, true);
	command(ui, FPLINUX_UI_COMMAND_CANCEL);
	assert(ui->close_response == FPLINUX_UI_CLOSE_CANCEL);
	assert(current(ui, "Date and time") == form);
	assert(ui->prepare_close(ui, ui->close_context) ==
	       FPLINUX_UI_CLOSE_WAIT);
	command(ui, FPLINUX_UI_COMMAND_SCREEN);
	assert(ui->close_response == FPLINUX_UI_CLOSE_READY);
}

static void activate(struct fplinux_ui *ui,
		     enum fplinux_ui_activation activation)
{
	const struct fplinux_ui_event event = {
		.type = FPLINUX_UI_EVENT_ACTIVATION,
		.activation = activation,
	};

	ui->event(ui, &event, ui->context);
}

static void test_activation_navigation(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *root = current(ui, "Settings");
	struct fplinux_ui_screen *selector;
	size_t sent = ui->sent_count;

	open_row(ui, "Display");
	open_row(ui, "Auto-lock");
	selector = current(ui, "Auto-lock");
	selector->focused = 2;
	set_lifecycle(ui, FPLINUX_UI_BACKGROUND);
	set_visible(ui, false);
	set_lifecycle(ui, FPLINUX_UI_FOREGROUND);
	assert(ui->sent_count == sent);
	sent = ui->sent_count;
	set_visible(ui, true);
	activate(ui, FPLINUX_UI_ACTIVATION_RESUME);
	assert(current(ui, "Auto-lock") == selector && selector->focused == 2);
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	assert(current(ui, "Settings") == root && ui->depth == 1);
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	assert(current(ui, "Settings") == root && ui->sent_count == sent);
	/* Late appearance and input replies update values at the new destination. */
	reply_result(ui, FPLINUX_UI_SETTING_LOCALE,
		     (union fplinux_ui_setting_value){ .locale = "fr" });
	current(ui, "Settings");
	assert(ui->depth == 1 && !strcmp(ui->locale, "fr"));
	reply_result(ui, FPLINUX_UI_SETTING_THEME,
		     (union fplinux_ui_setting_value){
			     .theme = FPLINUX_UI_SESSION_THEME_DARK,
		     });
	current(ui, "Settings");
	assert(ui->depth == 1 && ui->theme.kind == FPLINUX_UI_THEME_DARK);
	reply_result(ui, FPLINUX_UI_SETTING_INPUT_LOCALE,
		     (union fplinux_ui_setting_value){ .locale = "en" });
	current(ui, "Settings");
	assert(ui->depth == 1 && !strcmp(ui->input_locale, "en"));
	open_row(ui, "Input");
	assert(!strcmp(detail(ui, "Input", "Input language"), "English"));
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	current(ui, "Settings");
}

static void test_activation_date_draft(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *form;
	struct fplinux_ui_screen *question;
	unsigned int alerts;
	size_t sent = ui->sent_count;

	open_row(ui, "Time & language");
	open_row(ui, "Date and time");
	form = current(ui, "Date and time");
	form->rows[0].date = 1709164800;
	form->focused = 1;
	form->editing = true;
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	question = current(ui, "Date and time");
	assert(!strcmp(question->message,
		       "Return to the start without saving?"));
	alerts = ui->alerts;
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	activate(ui, FPLINUX_UI_ACTIVATION_RESUME);
	assert(current(ui, "Date and time") == question &&
	       ui->alerts == alerts);
	command(ui, FPLINUX_UI_COMMAND_CANCEL);
	assert(current(ui, "Date and time") == form && form->editing);
	assert(form->focused == 1 && form->rows[0].date == 1709164800);
	form->editing = false;
	form->change(ui, form, 0, form->context);
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	command(ui, FPLINUX_UI_COMMAND_SCREEN);
	current(ui, "Settings");
	assert(ui->depth == 1 && ui->sent_count == sent);
	/* An existing system close decision keeps its own continuation. */
	open_row(ui, "Time & language");
	open_row(ui, "Date and time");
	form = current(ui, "Date and time");
	form->editing = true;
	assert(ui->prepare_close(ui, ui->close_context) ==
	       FPLINUX_UI_CLOSE_WAIT);
	question = current(ui, "Date and time");
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	assert(current(ui, "Date and time") == question);
	command(ui, FPLINUX_UI_COMMAND_SCREEN);
	assert(ui->close_response == FPLINUX_UI_CLOSE_READY);
	assert(current(ui, "Date and time") == form);
}

static void test_activation_pending_date(struct fplinux_ui *ui, bool failed,
					 bool changed)
{
	struct fplinux_ui_screen *form;
	size_t sent = ui->sent_count;

	open_row(ui, "Time & language");
	open_row(ui, "Date and time");
	form = current(ui, "Date and time");
	form->rows[0].date = 1709164800;
	form->rows[1].date = 1704098700;
	form->change(ui, form, 0, form->context);
	form->change(ui, form, 1, form->context);
	activate_form_row(ui, "Save");
	expect_time_sent(ui, sent, february_29_0845.time);
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	assert(current(ui, "Date and time") == form &&
	       ui->sent_count == sent + 1);
	if (changed) {
		form->rows[1].date = 1704099600;
		form->change(ui, form, 1, form->context);
	}
	reply(ui, FPLINUX_UI_SETTING_TIME,
	      failed ? FPLINUX_UI_SETTING_SET : FPLINUX_UI_SETTING_RESULT,
	      february_29_0845, failed ? "failed" : "");
	if (failed) {
		struct fplinux_ui_screen *error = current(ui, "Date and time");

		assert(error != form && error->message[0]);
		activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
		assert(current(ui, "Date and time") == error);
		close_notice(ui);
		assert(current(ui, "Date and time") == form);
		assert(form->rows[1].date == 1704098700);
	} else if (changed) {
		assert(!strcmp(current(ui, "Date and time")->message,
			       "Return to the start without saving?"));
		command(ui, FPLINUX_UI_COMMAND_CANCEL);
		assert(current(ui, "Date and time") == form);
		assert(form->rows[1].date == 1704099600);
		assert(ui->sent_count == sent + 1);
		reply_result(ui, FPLINUX_UI_SETTING_INPUT_LOCALE,
			     (union fplinux_ui_setting_value){ .locale =
								       "ru" });
		assert(current(ui, "Date and time") == form);
		activate_form_row(ui, "Save");
		expect_time_sent(ui, sent + 1, february_29_0900.time);
		reply_result(ui, FPLINUX_UI_SETTING_TIME, february_29_0900);
		current(ui, "Time & language");
		assert(ui->depth == 2 && ui->sent_count == sent + 2);
		return;
	} else {
		current(ui, "Settings");
		assert(ui->depth == 1);
	}
	assert(ui->sent_count == sent + 1);
}

static void test_activation_pending_choice(struct fplinux_ui *ui, bool theme,
					   bool failed)
{
	const struct appearance_choice *choice = theme ? &theme_choice :
							 &locale_choice;
	const char *title = choice->title;
	const char *group = choice->group;
	struct fplinux_ui_screen *selector;
	struct fplinux_ui_screen *question;
	size_t sent = ui->sent_count;

	open_row(ui, group);
	open_row(ui, title);
	selector = current(ui, title);
	select_row(ui, choice->after);
	question = current(ui, title);
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	assert(current(ui, title) == question && ui->sent_count == sent);
	command(ui, FPLINUX_UI_COMMAND_SCREEN);
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
	assert(current(ui, title) == selector && ui->sent_count == sent + 1);
	reply(ui, choice->kind,
	      failed ? FPLINUX_UI_SETTING_SET : FPLINUX_UI_SETTING_RESULT,
	      choice->new_value, failed ? "failed" : "");
	if (failed) {
		question = current(ui, title);
		activate(ui, FPLINUX_UI_ACTIVATION_OPEN);
		assert(current(ui, title) == question && question->message[0]);
		reply_result(ui, choice->kind, choice->old_value);
		close_notice(ui);
		current(ui, group);
	} else {
		current(ui, "Settings");
		assert(ui->depth == 1);
		reply_result(ui, choice->kind, choice->new_value);
		current(ui, "Settings");
		assert(ui->depth == 1 && ui->sent_count == sent + 1);
	}
}

static uint32_t expect_ssh_request(const struct fplinux_ui *ui, size_t index,
				   enum fplinux_ui_ssh_action action)
{
	const struct fplinux_ui_session_message *message = &ui->sent[index];

	assert(ui->sent_count == index + 1);
	assert(message->type == FPLINUX_UI_SESSION_SSH_REQUEST);
	assert(message->ssh_request.action == action);
	assert(message->serial);
	return message->serial;
}

static void reply_ssh(struct fplinux_ui *ui, uint32_t serial,
		      struct fplinux_ui_ssh_state state)
{
	const struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SSH_STATE,
		.serial = serial,
		.ssh_state = state,
	};

	deliver_reply(ui, &message);
}

static void choose_ssh_key(struct fplinux_ui *ui, const char *row,
			   const char *path)
{
	struct fplinux_ui_file_picker *picker;

	activate_form_row(ui, row);
	picker = ui->picker;
	assert(picker);
	picker->callback(picker, FPLINUX_UI_FILE_PICKER_SELECTED, path, 0,
			 picker->context);
	assert(!ui->picker);
}

static void test_ssh_access(struct fplinux_ui *ui)
{
	struct fplinux_ui_ssh_state state = {
		.available = true,
		.wifi_available = true,
	};
	struct fplinux_ui_screen *form;
	size_t sent = ui->sent_count;
	size_t auth, status, address, fingerprint;
	uint32_t serial;

	open_row(ui, "Access");
	form = current(ui, "Access");
	assert(ui->depth == 2);
	status = row_named(form, "Status");
	auth = row_named(form, "Authentication");
	address = row_named(form, "IP address");
	fingerprint = row_named(form, "Server fingerprint");
	serial = expect_ssh_request(ui, sent++, FPLINUX_UI_SSH_STATUS);
	reply_ssh(ui, serial, state);
	assert(!strcmp(form->rows[status].detail, "Disabled"));
	assert(!strcmp(form->rows[auth].choices[0], "Password"));
	assert(!strcmp(form->rows[auth].choices[1], "Key"));
	assert(!strcmp(form->rows[auth].choices[2], "Key or password"));
	form->rows[auth].value = 1;
	form->change(ui, form, auth, form->context);
	assert(form->rows[auth].value == 0);
	serial = expect_ssh_request(ui, sent, FPLINUX_UI_SSH_SET_AUTH);
	assert(ui->sent[sent++].ssh_request.auth == FPLINUX_UI_SSH_KEY);
	state.auth = FPLINUX_UI_SSH_KEY;
	reply_ssh(ui, serial, state);
	assert(form->rows[auth].value == 1);

	activate_form_row(ui, "Remote access");
	serial = expect_ssh_request(ui, sent, FPLINUX_UI_SSH_SET_ENABLED);
	assert(ui->sent[sent++].ssh_request.enabled);
	state.enabled = true;
	reply_ssh(ui, serial, state);
	assert(!strcmp(form->rows[status].detail, "Credentials required"));
	assert(!strcmp(form->rows[row_named(form, "")].detail,
		       "Add a public key to allow SSH access."));
	assert(form->rows[address].hidden);

	choose_ssh_key(ui, "Public key", valid_public_key_path);
	serial = expect_ssh_request(ui, sent, FPLINUX_UI_SSH_SET_KEY);
	assert(!ui->sent[sent].ssh_request.root);
	assert(!strcmp(
		ui->sent[sent++].ssh_request.value,
		"ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
	state.has_key = true;
	state.listening = true;
	strcpy(state.address, "192.0.2.10");
	strcpy(state.fingerprint, "SHA256:example-fingerprint");
	reply_ssh(ui, serial, state);
	assert(!strcmp(form->rows[status].detail, "Available"));
	assert(!form->rows[address].hidden);
	assert(!strcmp(form->rows[address].detail, "192.0.2.10"));
	assert(!form->rows[fingerprint].hidden);
	assert(!strcmp(form->rows[fingerprint].detail,
		       "SHA256:example-fingerprint"));

	choose_ssh_key(ui, "Public key", invalid_public_key_path);
	assert(ui->sent_count == sent);
	assert(!strcmp(form->rows[row_named(form, "")].detail,
		       "Choose an Ed25519 public key (.pub)"));
	assert(!strcmp(form->rows[status].detail, "Available"));

	choose_ssh_key(ui, "Public key", valid_public_key_path);
	serial = expect_ssh_request(ui, sent++, FPLINUX_UI_SSH_SET_KEY);
	state.request_error = EROFS;
	reply_ssh(ui, serial, state);
	assert(strstr(form->rows[row_named(form, "")].detail,
		      "Access change failed"));
	assert(!strcmp(form->rows[status].detail, "Available"));
	assert(!strcmp(form->rows[address].detail, "192.0.2.10"));
	state.request_error = 0;

	assert(form->rows[row_named(form, "Root public key")].hidden);
	activate_form_row(ui, "Root login");
	serial = expect_ssh_request(ui, sent, FPLINUX_UI_SSH_SET_ROOT);
	assert(ui->sent[sent++].ssh_request.enabled);
	state.allow_root = true;
	reply_ssh(ui, serial, state);
	assert(!form->rows[row_named(form, "Root public key")].hidden);
	choose_ssh_key(ui, "Root public key", valid_public_key_path);
	serial = expect_ssh_request(ui, sent, FPLINUX_UI_SSH_SET_KEY);
	assert(ui->sent[sent++].ssh_request.root);
	state.root_has_key = true;
	reply_ssh(ui, serial, state);
	assert(!strcmp(form->rows[row_named(form, "Root public key")].detail,
		       "Configured"));

	state.listening = false;
	state.address[0] = '\0';
	reply_ssh(ui, 0, state);
	assert(!strcmp(form->rows[status].detail, "Waiting for Wi-Fi"));
	assert(form->rows[address].hidden && !form->rows[address].detail[0]);

	state.error = EADDRINUSE;
	reply_ssh(ui, 0, state);
	assert(!strcmp(form->rows[status].detail, "Error"));
	activate_form_row(ui, "Remote access");
	serial = expect_ssh_request(ui, sent, FPLINUX_UI_SSH_SET_ENABLED);
	assert(!ui->sent[sent++].ssh_request.enabled);
	state.enabled = false;
	state.error = 0;
	reply_ssh(ui, serial, state);
	assert(!strcmp(form->rows[status].detail, "Disabled"));
	command(ui, FPLINUX_UI_COMMAND_BACK);
	assert(current(ui, "Settings") && ui->depth == 1);
}

static void test_ssh_password(struct fplinux_ui *ui)
{
	struct fplinux_ui_ssh_state state = { .available = true };
	struct fplinux_ui_screen *form;
	char password[101];
	char too_long[103];
	size_t sent = ui->sent_count;
	size_t field;
	uint32_t serial;

	open_row(ui, "Access");
	serial = expect_ssh_request(ui, sent++, FPLINUX_UI_SSH_STATUS);
	reply_ssh(ui, serial, state);
	form = current(ui, "Access");
	assert(form->rows[row_named(form, "Remote access")].hidden);
	assert(!form->rows[row_named(form, "fplinux password")].hidden);
	activate_form_row(ui, "fplinux password");
	form = current(ui, "fplinux password");
	field = row_named(form, "New password");
	assert(form->rows[field].constraint & FPLINUX_UI_TEXT_PASSWORD);
	for (size_t i = 0; i < sizeof(too_long) - 1; i += 2) {
		too_long[i] = (char)0xc3;
		too_long[i + 1] = (char)0xa9;
	}
	too_long[sizeof(too_long) - 1] = '\0';
	assert(fplinux_ui_form_set_text(form, field, too_long));
	command(ui, FPLINUX_UI_COMMAND_OK);
	assert(current(ui, "fplinux password") == form &&
	       ui->sent_count == sent);
	assert(!strcmp(form->rows[row_named(form, "")].detail,
		       "Enter a password of 1–100 bytes."));

	set_visible(ui, false);
	assert(current(ui, "Access") && ui->sent_count == sent);
	set_visible(ui, true);
	serial = expect_ssh_request(ui, sent++, FPLINUX_UI_SSH_STATUS);
	reply_ssh(ui, serial, state);
	activate_form_row(ui, "fplinux password");
	form = current(ui, "fplinux password");
	field = row_named(form, "New password");
	assert(!*fplinux_ui_form_get_text(form, field));
	memset(password, 'x', sizeof(password) - 1);
	password[0] = password[99] = ' ';
	password[100] = '\0';
	assert(fplinux_ui_form_set_text(form, field, password));
	command(ui, FPLINUX_UI_COMMAND_OK);
	serial = expect_ssh_request(ui, sent, FPLINUX_UI_SSH_SET_PASSWORD);
	assert(!ui->sent[sent].ssh_request.root);
	assert(!strcmp(ui->sent[sent++].ssh_request.value, password));
	form = current(ui, "Access");
	field = row_named(form, "fplinux password");
	assert(!strcmp(form->rows[field].detail, "Not set"));
	state.has_password = true;
	reply_ssh(ui, serial, state);
	assert(!strcmp(form->rows[field].detail, "Configured"));
}

int fplinux_ui_run(struct fplinux_ui *ui)
{
	struct fplinux_ui_event close = { .type = FPLINUX_UI_EVENT_CLOSE };
	struct fplinux_ui_session_message levels = {
		.type = FPLINUX_UI_SESSION_SYSTEM_LEVELS,
		.system_levels = ui->system_levels,
	};

	deliver_reply(ui, &levels);

	if (!strcmp(scenario, "activation-navigation"))
		test_activation_navigation(ui);
	else if (!strcmp(scenario, "activation-date-draft"))
		test_activation_date_draft(ui);
	else if (!strncmp(scenario, "activation-date-pending-", 24))
		test_activation_pending_date(ui,
					     !strcmp(scenario + 24, "failed"),
					     !strcmp(scenario + 24, "changed"));
	else if (!strncmp(scenario, "activation-choice-", 18))
		test_activation_pending_choice(
			ui, strstr(scenario + 18, "theme") != NULL,
			strstr(scenario + 18, "failed") != NULL);
	else if (session_boundary && !strcmp(scenario, "save-failed-session"))
		test_session_save_failure_rebuilds_before_ack(ui);
	else if (session_boundary && !strcmp(scenario, "preview-cancel-retry"))
		test_session_preview_cancel_preserves_retry(ui);
	else if (session_boundary)
		test_choice_home_before_request(ui, !strcmp(scenario, "theme"));
	else if (!strncmp(scenario, "about", 5))
		test_about(ui);
	else if (!strncmp(scenario, "date-save-", 10))
		test_date_save_retains_draft(ui, scenario + 10);
	else if (!strcmp(scenario, "date-close"))
		test_date_prepare_close(ui);
	else if (!strcmp(scenario, "errors"))
		test_errors(ui);
	else if (!strcmp(scenario, "preview-failure"))
		test_preview_failure(ui);
	else if (!strcmp(scenario, "cancel"))
		test_brightness_finish(ui, false);
	else if (!strcmp(scenario, "save"))
		test_brightness_finish(ui, true);
	else if (!strcmp(scenario, "preview-background-save"))
		test_brightness_background(ui, true);
	else if (!strcmp(scenario, "preview-background-cancel"))
		test_brightness_background(ui, false);
	else if (!strcmp(scenario, "preview-hidden"))
		test_brightness_hidden(ui);
	else if (!strcmp(scenario, "input"))
		test_input_language(ui);
	else if (!strcmp(scenario, "automatic-sleep"))
		test_automatic_sleep(ui);
	else if (!strcmp(scenario, "ssh-access"))
		test_ssh_access(ui);
	else if (!strcmp(scenario, "ssh-password"))
		test_ssh_password(ui);
	else if (!strcmp(scenario, "brightness-retry-current"))
		test_brightness_save_retries_current_value(ui);
	else if (!strcmp(scenario, "sound-speaker") ||
		 !strcmp(scenario, "sound-headphones"))
		test_sound_controls(ui, !strcmp(scenario, "sound-headphones"));
	else if (!strcmp(scenario, "save-failed-no-space"))
		test_save_failure_preserves_state_and_cause(
			ui, FPLINUX_STORAGE_UNPUBLISHED, ENOSPC,
			"The setting is applied for this session. It was not saved.\nNot enough storage space");
	else if (!strcmp(scenario, "save-failed-read-only"))
		test_save_failure_preserves_state_and_cause(
			ui, FPLINUX_STORAGE_UNPUBLISHED, EROFS,
			"The setting is applied for this session. It was not saved.\nStorage is read-only");
	else if (!strcmp(scenario, "save-failed-published"))
		test_save_failure_preserves_state_and_cause(
			ui, FPLINUX_STORAGE_PUBLISHED_UNSYNCED, EIO,
			"The setting is applied. Saving is not confirmed.\nStorage input/output error");
	else if (!strcmp(scenario, "theme-warning-cancel"))
		test_change_warning_can_cancel(ui, true);
	else if (!strcmp(scenario, "locale-warning-cancel"))
		test_change_warning_can_cancel(ui, false);
	else if (!strcmp(scenario, "theme-visibility-recovery"))
		test_pending_choice_recovers_after_visibility_only(ui, true);
	else if (!strcmp(scenario, "locale-visibility-recovery"))
		test_pending_choice_recovers_after_visibility_only(ui, false);
	else if (!strcmp(scenario, "theme-save-failed"))
		test_notice_survives_reply(ui, true);
	else if (!strcmp(scenario, "locale-save-failed"))
		test_notice_survives_reply(ui, false);
	else if (!strcmp(scenario, "theme-applied"))
		test_choice_reply(ui, true, SETTING_APPLIED, false);
	else if (!strcmp(scenario, "locale-applied"))
		test_choice_reply(ui, false, SETTING_APPLIED, false);
	else if (!strcmp(scenario, "theme-failed"))
		test_choice_reply(ui, true, SETTING_FAILED, false);
	else if (!strcmp(scenario, "locale-failed"))
		test_choice_reply(ui, false, SETTING_FAILED, false);
	else if (!strcmp(scenario, "theme-pending-back-applied"))
		test_choice_reply(ui, true, SETTING_APPLIED, true);
	else if (!strcmp(scenario, "locale-pending-back-applied"))
		test_choice_reply(ui, false, SETTING_APPLIED, true);
	else if (!strcmp(scenario, "theme-pending-back-failed"))
		test_choice_reply(ui, true, SETTING_FAILED, true);
	else if (!strcmp(scenario, "locale-pending-back-failed"))
		test_choice_reply(ui, false, SETTING_FAILED, true);
	else if (!strcmp(scenario, "theme-pending-back-save-failed"))
		test_choice_reply(ui, true, SETTING_SAVE_FAILED, true);
	else if (!strcmp(scenario, "locale-pending-back-save-failed"))
		test_choice_reply(ui, false, SETTING_SAVE_FAILED, true);
	else
		assert(!"unknown scenario");
	ui->event(ui, &close, ui->context);
	return 0;
}

int settings_session_save_failure_test(
	const struct settings_session_boundary *boundary)
{
	char *arguments[] = { "fplinux-settings", NULL };

	scenario = "save-failed-session";
	session_boundary = boundary;
	int result = fplinux_settings_main(1, arguments);

	session_boundary = NULL;
	return result;
}

int settings_session_preview_retry_test(
	const struct settings_session_boundary *boundary)
{
	char *arguments[] = { "fplinux-settings", NULL };
	int result;

	scenario = "preview-cancel-retry";
	session_boundary = boundary;
	result = fplinux_settings_main(1, arguments);
	session_boundary = NULL;
	return result;
}

int settings_session_test(bool theme,
			  const struct settings_session_boundary *boundary)
{
	char *arguments[] = { "fplinux-settings", NULL };
	int result;

	scenario = theme ? "theme" : "locale";
	session_boundary = boundary;
	result = fplinux_settings_main(1, arguments);
	session_boundary = NULL;
	return result;
}

void fplinux_ui_close(struct fplinux_ui *ui)
{
	while (ui->depth)
		free(ui->stack[--ui->depth]);
	free(ui);
}

void fplinux_ui_menu_close(struct fplinux_ui *ui)
{
	(void)ui;
}

void fplinux_ui_set_close_handler(struct fplinux_ui *ui,
				  fplinux_ui_close_cb callback, void *context)
{
	ui->prepare_close = callback;
	ui->close_context = context;
}

bool fplinux_ui_close_reply(struct fplinux_ui *ui,
			    enum fplinux_ui_close_response response)
{
	ui->close_response = response;
	return true;
}

void fplinux_ui_set_document_handler(struct fplinux_ui *ui,
				     fplinux_ui_document_cb callback,
				     void *context)
{
	(void)ui;
	(void)callback;
	(void)context;
}

bool fplinux_ui_document_reply(struct fplinux_ui *ui, uint32_t request_id,
			       enum fplinux_ui_document_status status,
			       int error)
{
	(void)ui;
	(void)request_id;
	(void)status;
	(void)error;
	return true;
}

uint64_t fplinux_ui_now_ms(void)
{
	return 0;
}

struct fplinux_ui_screen *fplinux_ui_current(const struct fplinux_ui *ui)
{
	return ui->depth ? ui->stack[ui->depth - 1] : NULL;
}

bool fplinux_ui_form_is_editing(const struct fplinux_ui_screen *form)
{
	return form->is_form && form->editing;
}

const struct fplinux_ui_theme *fplinux_ui_theme(const struct fplinux_ui *ui)
{
	return &ui->theme;
}

/* The controlled UI boundary supplies the common error copy used by the app. */
const char *fplinux_ui_storage_error(struct fplinux_storage_result result)
{
	switch (result.error) {
	case ENOSPC:
		return "Not enough storage space";
	case EROFS:
		return "Storage is read-only";
	case EIO:
		return "Storage input/output error";
	default:
		assert(!"unexpected storage error at controlled UI boundary");
		return "";
	}
}

const struct fplinux_ui_metrics *fplinux_ui_metrics(const struct fplinux_ui *ui)
{
	return &ui->metrics;
}

const char *fplinux_ui_locale(const struct fplinux_ui *ui)
{
	return ui->locale;
}

const char *fplinux_ui_input_locale(const struct fplinux_ui *ui)
{
	return ui->input_locale;
}

bool fplinux_ui_is_visible(const struct fplinux_ui *ui)
{
	return ui->visible;
}

enum fplinux_ui_lifecycle fplinux_ui_lifecycle(const struct fplinux_ui *ui)
{
	return ui->lifecycle;
}

const void *fplinux_ui_glyph(struct fplinux_ui *ui, const char *name,
			     enum fplinux_ui_glyph_size size)
{
	(void)ui;
	assert(size == FPLINUX_UI_GLYPH_ROW);
	return name;
}

bool fplinux_ui_send(struct fplinux_ui *ui,
		     const struct fplinux_ui_session_message *message)
{
	assert(ui->sent_count < 64);
	ui->sent[ui->sent_count++] = *message;
	return true;
}

bool fplinux_ui_push(struct fplinux_ui *ui, struct fplinux_ui_screen *screen)
{
	assert(ui->depth < 8);
	ui->stack[ui->depth++] = screen;
	return true;
}

bool fplinux_ui_pop(struct fplinux_ui *ui)
{
	if (ui->depth <= 1)
		return false;
	free(ui->stack[--ui->depth]);
	return true;
}

bool fplinux_ui_pop_to(struct fplinux_ui *ui, struct fplinux_ui_screen *target)
{
	for (size_t depth = ui->depth; depth > 0; --depth) {
		if (ui->stack[depth - 1] != target)
			continue;
		while (ui->depth > depth)
			assert(fplinux_ui_pop(ui));
		return true;
	}
	return false;
}

void fplinux_ui_set_storage_handler(struct fplinux_ui *ui,
				    fplinux_ui_storage_cb callback,
				    void *context)
{
	(void)ui;
	(void)callback;
	(void)context;
}

struct fplinux_ui_file_picker *fplinux_ui_file_picker_open(
	struct fplinux_ui *ui,
	const struct fplinux_ui_file_picker_options *options,
	fplinux_ui_file_picker_cb callback, void *context)
{
	struct fplinux_ui_file_picker *picker = malloc(sizeof(*picker));
	char home[1024];

	assert(picker && !ui->picker);
	assert(options->mode == FPLINUX_UI_FILE_PICKER_FILE);
	assert(!strcmp(options->extensions[0], "pub") &&
	       !options->extensions[1]);
	snprintf(home, sizeof(home), "%s/Files", getenv("HOME"));
	assert(!strcmp(options->home, home));
	*picker = (struct fplinux_ui_file_picker){
		.ui = ui,
		.callback = callback,
		.context = context,
	};
	ui->picker = picker;
	return picker;
}

void fplinux_ui_file_picker_close(struct fplinux_ui_file_picker *picker)
{
	if (picker) {
		picker->ui->picker = NULL;
		free(picker);
	}
}

void fplinux_ui_file_picker_storage_result(
	struct fplinux_ui_file_picker *picker,
	const struct fplinux_volume_result *result)
{
	(void)picker;
	(void)result;
}

bool fplinux_ui_replace(struct fplinux_ui *ui, struct fplinux_ui_screen *screen)
{
	assert(ui->depth);
	free(ui->stack[ui->depth - 1]);
	ui->stack[ui->depth - 1] = screen;
	return true;
}

void fplinux_ui_go_back(struct fplinux_ui *ui)
{
	(void)fplinux_ui_pop(ui);
}

struct fplinux_ui_screen *fplinux_ui_list_new(struct fplinux_ui *ui,
					      const char *title,
					      enum fplinux_ui_list_kind kind)
{
	(void)ui;
	(void)kind;
	return new_screen(title);
}

size_t fplinux_ui_list_append(struct fplinux_ui_screen *list, const char *text,
			      const char *detail)
{
	size_t index = list->count++;

	assert(index < 16);
	copy_text(list->rows[index].text, sizeof(list->rows[index].text), text);
	copy_text(list->rows[index].detail, sizeof(list->rows[index].detail),
		  detail);
	return index;
}

size_t fplinux_ui_list_insert(struct fplinux_ui_screen *list, size_t index,
			      const char *text, const char *detail)
{
	assert(index <= list->count && list->count < 16);
	memmove(&list->rows[index + 1], &list->rows[index],
		(list->count - index) * sizeof(list->rows[0]));
	memset(&list->rows[index], 0, sizeof(list->rows[index]));
	++list->count;
	return fplinux_ui_list_set(list, index, text, detail) ? index :
								SIZE_MAX;
}

bool fplinux_ui_list_delete(struct fplinux_ui_screen *list, size_t index)
{
	assert(index < list->count);
	--list->count;
	memmove(&list->rows[index], &list->rows[index + 1],
		(list->count - index) * sizeof(list->rows[0]));
	return true;
}

void fplinux_ui_list_delete_all(struct fplinux_ui_screen *list)
{
	memset(list->rows, 0, sizeof(list->rows));
	list->count = 0;
	list->focused = 0;
}

bool fplinux_ui_list_set(struct fplinux_ui_screen *list, size_t index,
			 const char *text, const char *detail)
{
	assert(index < list->count);
	copy_text(list->rows[index].text, sizeof(list->rows[index].text), text);
	copy_text(list->rows[index].detail, sizeof(list->rows[index].detail),
		  detail);
	return true;
}

void fplinux_ui_list_set_focused(struct fplinux_ui_screen *list, size_t index)
{
	assert(index < list->count);
	list->focused = index;
}

size_t fplinux_ui_list_get_focused(const struct fplinux_ui_screen *list)
{
	return list->focused;
}

void fplinux_ui_list_set_selected(struct fplinux_ui_screen *list, size_t index,
				  bool selected)
{
	assert(index < list->count);
	list->rows[index].selected = selected;
}

bool fplinux_ui_list_is_selected(const struct fplinux_ui_screen *list,
				 size_t index)
{
	return index < list->count && list->rows[index].selected;
}

bool fplinux_ui_list_set_select_label(struct fplinux_ui_screen *list,
				      const char *label)
{
	copy_text(list->select_label, sizeof(list->select_label), label);
	return true;
}

bool fplinux_ui_screen_set_header_status(struct fplinux_ui_screen *screen,
					 const char *full, const char *compact)
{
	(void)compact;
	copy_text(screen->header_status, sizeof(screen->header_status), full);
	return true;
}

/*
 * No system bus is part of this boundary: Settings has no Bluetooth adapter,
 * so it neither watches a descriptor nor waits for a change.
 */
struct fplinux_bluez_adapter *fplinux_bluez_adapter_open(
	const struct fplinux_bluez_adapter_listener *listener)
{
	(void)listener;
	errno = ENOENT;
	return NULL;
}

void fplinux_bluez_adapter_close(struct fplinux_bluez_adapter *adapter)
{
	assert(!adapter);
}

static void no_adapter(const void *argument)
{
	(void)argument;
	assert(!"Settings used Bluetooth without an adapter");
	abort();
}

int fplinux_bluez_adapter_fd(const struct fplinux_bluez_adapter *adapter)
{
	no_adapter(adapter);
	return -1;
}

void fplinux_bluez_adapter_connect(struct fplinux_bluez_adapter *adapter)
{
	no_adapter(adapter);
}

void fplinux_bluez_adapter_dispatch(struct fplinux_bluez_adapter *adapter)
{
	no_adapter(adapter);
}

bool fplinux_bluez_adapter_present(const struct fplinux_bluez_adapter *adapter)
{
	no_adapter(adapter);
	return false;
}

bool fplinux_bluez_adapter_powered(const struct fplinux_bluez_adapter *adapter)
{
	no_adapter(adapter);
	return false;
}

size_t
fplinux_bluez_adapter_device_count(const struct fplinux_bluez_adapter *adapter)
{
	no_adapter(adapter);
	return 0;
}

const struct fplinux_bluez_device *
fplinux_bluez_adapter_device_at(const struct fplinux_bluez_adapter *adapter,
				size_t index)
{
	(void)index;
	no_adapter(adapter);
	return NULL;
}

/* The Bluetooth controller is exercised by the native private-bus tests. */
struct fplinux_settings_bluetooth *
fplinux_settings_bluetooth_new(struct fplinux_ui *ui,
			       struct fplinux_bluez_adapter *adapter)
{
	(void)ui;
	no_adapter(adapter);
	return NULL;
}

void fplinux_settings_bluetooth_free(
	struct fplinux_settings_bluetooth *bluetooth)
{
	no_adapter(bluetooth);
}

void fplinux_settings_bluetooth_show(
	struct fplinux_settings_bluetooth *bluetooth)
{
	no_adapter(bluetooth);
}

bool fplinux_settings_bluetooth_shown(
	const struct fplinux_settings_bluetooth *bluetooth)
{
	no_adapter(bluetooth);
	return false;
}

void fplinux_settings_bluetooth_changed(
	struct fplinux_settings_bluetooth *bluetooth)
{
	no_adapter(bluetooth);
}

void fplinux_settings_bluetooth_finished(
	struct fplinux_settings_bluetooth *bluetooth, bool applied)
{
	(void)applied;
	no_adapter(bluetooth);
}

void fplinux_settings_bluetooth_audio_result(
	struct fplinux_settings_bluetooth *bluetooth,
	const struct fplinux_ui_session_message *message)
{
	(void)message;
	assert(!bluetooth);
}

void fplinux_settings_bluetooth_event(
	struct fplinux_settings_bluetooth *bluetooth,
	const struct fplinux_ui_event *event)
{
	(void)event;
	no_adapter(bluetooth);
}

void fplinux_settings_bluetooth_receive_status(
	struct fplinux_settings_bluetooth *bluetooth, bool ready)
{
	(void)ready;
	no_adapter(bluetooth);
}

void fplinux_settings_bluetooth_receive_result(
	struct fplinux_settings_bluetooth *bluetooth,
	const struct fplinux_ui_session_message *message)
{
	(void)message;
	no_adapter(bluetooth);
}

void fplinux_settings_bluetooth_receive_power(
	struct fplinux_settings_bluetooth *bluetooth,
	const struct fplinux_ui_session_message *message)
{
	assert(!bluetooth);
	assert(!message->bluetooth_power.available);
}

bool fplinux_settings_bluetooth_available(
	const struct fplinux_settings_bluetooth *bluetooth)
{
	assert(!bluetooth);
	return false;
}

const char *fplinux_settings_bluetooth_power_value(
	const struct fplinux_settings_bluetooth *bluetooth)
{
	no_adapter(bluetooth);
	assert(!"the synthetic Settings boundary has no Bluetooth power");
	return NULL;
}

bool fplinux_settings_bluetooth_send(
	struct fplinux_settings_bluetooth *bluetooth, const char *path)
{
	(void)path;
	no_adapter(bluetooth);
	return false;
}

void fplinux_settings_bluetooth_reset(
	struct fplinux_settings_bluetooth *bluetooth)
{
	no_adapter(bluetooth);
}

enum fplinux_ui_close_response fplinux_settings_bluetooth_prepare_close(
	struct fplinux_settings_bluetooth *bluetooth)
{
	no_adapter(bluetooth);
	return FPLINUX_UI_CLOSE_CANCEL;
}

/* The native keyboard fixture exercises the Wi-Fi controller. */
struct fplinux_settings_wifi *fplinux_settings_wifi_new(struct fplinux_ui *ui)
{
	(void)ui;
	assert(!"the synthetic Settings boundary has no Wi-Fi Session");
	return NULL;
}

void fplinux_settings_wifi_free(struct fplinux_settings_wifi *wifi)
{
	assert(!wifi);
}

void fplinux_settings_wifi_show(struct fplinux_settings_wifi *wifi)
{
	assert(!wifi);
}

void fplinux_settings_wifi_reset(struct fplinux_settings_wifi *wifi)
{
	assert(!wifi);
}

void fplinux_settings_wifi_background(struct fplinux_settings_wifi *wifi)
{
	assert(!wifi);
}

void fplinux_settings_wifi_foreground(struct fplinux_settings_wifi *wifi)
{
	assert(!wifi);
}

bool fplinux_settings_wifi_shown(const struct fplinux_settings_wifi *wifi)
{
	assert(!wifi);
	return false;
}

enum fplinux_ui_wifi_power
fplinux_settings_wifi_power(const struct fplinux_settings_wifi *wifi)
{
	assert(!wifi);
	return FPLINUX_UI_WIFI_UNAVAILABLE;
}

const char *
fplinux_settings_wifi_power_value(const struct fplinux_settings_wifi *wifi)
{
	assert(!wifi);
	assert(!"the synthetic Settings boundary has no Wi-Fi power");
	return NULL;
}

void fplinux_settings_wifi_receive(
	struct fplinux_settings_wifi *wifi,
	const struct fplinux_ui_session_message *message)
{
	(void)wifi;
	(void)message;
	assert(!"the synthetic Settings boundary has no Wi-Fi Session");
}

bool fplinux_ui_watch_fd(struct fplinux_ui *ui, int fd, short events,
			 fplinux_ui_fd_cb callback, void *context)
{
	(void)fd;
	(void)events;
	(void)callback;
	(void)context;
	no_adapter(ui);
	return false;
}

bool fplinux_ui_list_set_value_details(struct fplinux_ui_screen *list)
{
	assert(list && !list->is_form && !list->count);
	return true;
}

bool fplinux_ui_list_set_icon(struct fplinux_ui_screen *list, size_t index,
			      const void *src,
			      enum fplinux_ui_list_icon_kind kind)
{
	(void)list;
	(void)index;
	(void)src;
	assert(kind == FPLINUX_UI_LIST_ICON_IMAGE);
	return true;
}

bool fplinux_ui_screen_add_command(struct fplinux_ui_screen *screen,
				   const struct fplinux_ui_command *command)
{
	for (size_t i = 0; i < screen->command_count; ++i)
		if (screen->commands[i].id == command->id) {
			screen->commands[i] = *command;
			return true;
		}
	assert(screen->command_count < 4);
	if (command->label && !strcmp(command->label, "Save"))
		assert(command->icon && !strcmp(command->icon, "save"));
	if (command->label && !strcmp(command->label, "Change"))
		assert(command->icon && !strcmp(command->icon, "edit"));
	if (command->type == FPLINUX_UI_COMMAND_CANCEL)
		assert(command->icon && !strcmp(command->icon, "cancel"));
	screen->commands[screen->command_count++] = *command;
	return true;
}

void fplinux_ui_screen_remove_command(struct fplinux_ui_screen *screen, int id)
{
	for (size_t i = 0; i < screen->command_count; ++i)
		if (screen->commands[i].id == id) {
			--screen->command_count;
			memmove(&screen->commands[i], &screen->commands[i + 1],
				(screen->command_count - i) *
					sizeof(screen->commands[0]));
			return;
		}
}

void fplinux_ui_screen_set_listener(struct fplinux_ui_screen *screen,
				    fplinux_ui_command_cb command,
				    fplinux_ui_change_cb change, void *context)
{
	screen->command = command;
	screen->change = change;
	screen->context = context;
}

struct fplinux_ui_screen *fplinux_ui_form_new(struct fplinux_ui *ui,
					      const char *title)
{
	struct fplinux_ui_screen *form = new_screen(title);

	(void)ui;
	form->is_form = true;
	return form;
}

size_t fplinux_ui_form_append_image(struct fplinux_ui_screen *form,
				    const char *label, const void *src)
{
	size_t item;

	assert(form->is_form && src);
	form->image_attempts++;
	copy_text(form->image_source, sizeof(form->image_source), src);
	if (!strcmp(scenario, "about-missing-logo")) {
		errno = ENOENT;
		return SIZE_MAX;
	}
	item = fplinux_ui_list_append(form, label, NULL);
	form->rows[item].image = true;
	return item;
}

size_t fplinux_ui_form_append_gauge(struct fplinux_ui_screen *form,
				    const char *label, int minimum, int maximum,
				    int value, bool interactive)
{
	size_t index = fplinux_ui_list_append(form, label, NULL);

	assert((minimum == 0 || minimum == 1) && maximum == 10 && interactive);
	form->rows[index].value = value;
	form->rows[index].interactive = interactive;
	return index;
}

size_t fplinux_ui_form_append_string(struct fplinux_ui_screen *form,
				     const char *label, const char *text)
{
	return fplinux_ui_list_append(form, label, text);
}

size_t fplinux_ui_form_append_property(struct fplinux_ui_screen *form,
				       const char *label, const char *text)
{
	return fplinux_ui_form_append_string(form, label, text);
}

size_t fplinux_ui_form_append_value(struct fplinux_ui_screen *form,
				    const char *label, const char *value)
{
	return fplinux_ui_list_append(form, label, value);
}

bool fplinux_ui_form_set_value_text(struct fplinux_ui_screen *form, size_t item,
				    const char *value)
{
	return fplinux_ui_form_set_string(form, item, value);
}

size_t fplinux_ui_form_append_choice(struct fplinux_ui_screen *form,
				     const char *label,
				     enum fplinux_ui_choice_kind kind,
				     const char *const *choices, size_t count)
{
	size_t item = fplinux_ui_list_append(form, label, NULL);
	struct row *row = &form->rows[item];

	assert(kind == FPLINUX_UI_CHOICE_POPUP);
	assert(count <= sizeof(row->choices) / sizeof(row->choices[0]));
	row->interactive = true;
	for (size_t i = 0; i < count; ++i)
		row->choices[i] = choices[i];
	return item;
}

size_t fplinux_ui_form_get_choice(const struct fplinux_ui_screen *form,
				  size_t item)
{
	assert(item < form->count);
	return (size_t)form->rows[item].value;
}

void fplinux_ui_form_set_choice(struct fplinux_ui_screen *form, size_t item,
				size_t index)
{
	assert(item < form->count && index < 3 &&
	       form->rows[item].choices[index]);
	form->rows[item].value = (int)index;
}

size_t fplinux_ui_form_append_text_field(
	struct fplinux_ui_screen *form, const char *label, const char *text,
	size_t max_chars, enum fplinux_ui_text_constraint constraint)
{
	size_t item = fplinux_ui_list_append(form, label, text);

	(void)max_chars;
	form->rows[item].constraint = constraint;
	form->rows[item].interactive = true;
	return item;
}

const char *fplinux_ui_form_get_text(const struct fplinux_ui_screen *form,
				     size_t item)
{
	assert(item < form->count);
	return form->rows[item].detail;
}

bool fplinux_ui_form_set_text(struct fplinux_ui_screen *form, size_t item,
			      const char *text)
{
	return fplinux_ui_form_set_string(form, item, text);
}

bool fplinux_ui_form_add_item_command(struct fplinux_ui_screen *form,
				      size_t item,
				      const struct fplinux_ui_command *command)
{
	assert(item < form->count);
	form->rows[item].action = *command;
	form->rows[item].interactive = true;
	return true;
}

bool fplinux_ui_form_set_hidden(struct fplinux_ui_screen *form, size_t item,
				bool hidden)
{
	assert(item < form->count);
	form->rows[item].hidden = hidden;
	if (!hidden || form->focused != item)
		return true;
	form->focused = SIZE_MAX;
	for (size_t next = item + 1; next < form->count; ++next)
		if (form->rows[next].interactive && !form->rows[next].hidden) {
			form->focused = next;
			return true;
		}
	for (size_t previous = item; previous-- > 0;)
		if (form->rows[previous].interactive &&
		    !form->rows[previous].hidden) {
			form->focused = previous;
			break;
		}
	return true;
}

bool fplinux_ui_form_set_string(struct fplinux_ui_screen *form, size_t item,
				const char *text)
{
	assert(item < form->count);
	copy_text(form->rows[item].detail, sizeof(form->rows[item].detail),
		  text);
	return true;
}

int fplinux_ui_form_get_value(const struct fplinux_ui_screen *form, size_t item)
{
	assert(item < form->count);
	return form->rows[item].value;
}

void fplinux_ui_form_set_value(struct fplinux_ui_screen *form, size_t item,
			       int value)
{
	assert(item < form->count);
	form->rows[item].value = value;
}

size_t fplinux_ui_form_append_date(struct fplinux_ui_screen *form,
				   const char *label,
				   enum fplinux_ui_date_mode mode, time_t value)
{
	size_t item = fplinux_ui_list_append(form, label, NULL);

	(void)mode;
	form->rows[item].date = value;
	form->rows[item].interactive = true;
	return item;
}

time_t fplinux_ui_form_get_date(const struct fplinux_ui_screen *form,
				size_t item)
{
	assert(item < form->count);
	return form->rows[item].date;
}

void fplinux_ui_form_set_date(struct fplinux_ui_screen *form, size_t item,
			      time_t value)
{
	assert(item < form->count);
	form->rows[item].date = value;
}

struct fplinux_ui_screen *fplinux_ui_alert_new(struct fplinux_ui *ui,
					       enum fplinux_ui_alert_kind kind,
					       const char *title,
					       const char *text,
					       unsigned int timeout_ms)
{
	struct fplinux_ui_screen *alert = new_screen(title);

	(void)kind;
	assert(timeout_ms == 0);
	ui->alerts++;
	copy_text(alert->message, sizeof(alert->message), text);
	return alert;
}

bool fplinux_ui_format_date(const struct fplinux_ui *ui, time_t when,
			    enum fplinux_ui_date_style style, char *out,
			    size_t size)
{
	(void)ui;
	(void)when;
	copy_text(out, size,
		  style == FPLINUX_UI_DATE_CLOCK ? "00:17" : "10/02/2026");
	return true;
}

bool fplinux_ui_format_number(const struct fplinux_ui *ui, double value,
			      int decimals, char *out, size_t size)
{
	int length;

	(void)ui;
	assert(decimals == 1);
	length = snprintf(out, size, "%.1f", value);
	return length >= 0 && (size_t)length < size;
}

/* The real multi-tap loader validates these controlled installed definitions. */
bool fplinux_language_load(const char *directory, const char *code,
			   struct fplinux_language *language)
{
	(void)directory;
	memset(language, 0, sizeof(*language));
	if (!strcmp(code, "xx"))
		return false;
	copy_text(language->code, sizeof(language->code), code);
	if (!strcmp(code, "en")) {
		copy_text(language->name, sizeof(language->name), "English");
		language->system = true;
		language->input = true;
	} else if (!strcmp(code, "ru")) {
		copy_text(language->name, sizeof(language->name), "Русский");
		language->input = true;
	} else if (!strcmp(code, "fr")) {
		copy_text(language->name, sizeof(language->name), "Français");
		language->system = true;
	} else if (!strcmp(code, "de")) {
		copy_text(language->name, sizeof(language->name), "Deutsch");
		language->input = true;
	} else {
		assert(!"unknown controlled language");
	}
	for (unsigned int key = 0; key < 10; key++)
		snprintf(language->multitap[key],
			 sizeof(language->multitap[key]), "%u", key);
	if (!strcmp(code, "de"))
		copy_text(language->multitap[2], sizeof(language->multitap[2]),
			  "abc");
	return true;
}

size_t fplinux_language_list(const char *directory,
			     char codes[][FPLINUX_LANGUAGE_CODE_BYTES],
			     size_t capacity)
{
	static const char *const installed[] = { "de", "en", "fr", "ru", "xx" };

	(void)directory;
	for (size_t i = 0; i < 5 && i < capacity; i++)
		copy_text(codes[i], FPLINUX_LANGUAGE_CODE_BYTES, installed[i]);
	return 5;
}

void fplinux_language_english(struct fplinux_language *language)
{
	assert(fplinux_language_load(NULL, "en", language));
}

lv_timer_t *lv_timer_create(lv_timer_cb_t callback, uint32_t period, void *data)
{
	lv_timer_t *timer = malloc(sizeof(*timer));

	(void)callback;
	(void)period;
	assert(timer);
	timer->data = data;
	return timer;
}

void *lv_timer_get_user_data(lv_timer_t *timer)
{
	return timer->data;
}

void lv_timer_delete(lv_timer_t *timer)
{
	free(timer);
}

void lv_timer_pause(lv_timer_t *timer)
{
	(void)timer;
}

void lv_timer_resume(lv_timer_t *timer)
{
	(void)timer;
}

void lv_timer_reset(lv_timer_t *timer)
{
	(void)timer;
}

void lv_timer_set_period(lv_timer_t *timer, uint32_t period)
{
	(void)timer;
	(void)period;
}

int main(int argc, char **argv)
{
	char *application_argv[] = { "fplinux-settings", NULL };
	int result;

	if (argc > 1 && !strcmp(argv[1], "cli")) {
		result = fplinux_settings_main(argc - 1, argv + 1);
		assert(!resources_opened);
		return result;
	}
	assert(argc >= 2);
	assert(setenv("TZ", "UTC", 1) == 0);
	tzset();
	scenario = argv[1];
	if (!strncmp(scenario, "about", 5)) {
		assert(argc == 5);
		selected_profile = atoi(argv[2]);
		assert(selected_profile >= 0 && selected_profile < 5);
		assert(!strcmp(argv[3], "light") || !strcmp(argv[3], "dark"));
		dark_theme = !strcmp(argv[3], "dark");
		expected_logo = argv[4];
	} else if (!strcmp(scenario, "ssh-access")) {
		assert(argc == 4);
		valid_public_key_path = argv[2];
		invalid_public_key_path = argv[3];
	} else {
		assert(argc == 2);
	}
	assert(fplinux_settings_main(1, application_argv) == 0);
	printf("settings-app: %s passed\n", scenario);
	return 0;
}
