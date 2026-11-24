/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _POSIX_C_SOURCE 200809L
#include "fplinux-ui-program-settings.h"
#include "fplinux-ui-screen-model.h"
#include "fplinux-ui-screen.h"

#include <errno.h>
#include <libintl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const char *program_text(const char *text)
{
	const char *translated = dgettext(FPLINUX_UI_TEXT_DOMAIN, text);

	return strcmp(translated, text) ? translated : gettext(text);
}

#define _(text) program_text(text)

enum command {
	PROGRAM_SETTINGS_BACK = 1,
	PROGRAM_SETTINGS_RESET,
};

struct fplinux_ui_program_settings {
	struct fplinux_ui *ui;
	const struct fplinux_ui_program_settings_ops *ops;
	void *context;
	struct fplinux_ui_screen *base, *scope, *settings, *choice;
	char *program_title;
	size_t field, first_choice, inherit_row;
	bool program;
};

static void settings_command(struct fplinux_ui *ui,
			     struct fplinux_ui_screen *screen, int command,
			     void *context);

static bool add_back(struct fplinux_ui_screen *screen)
{
	const struct fplinux_ui_command back = {
		.id = PROGRAM_SETTINGS_BACK,
		.type = FPLINUX_UI_COMMAND_BACK,
	};

	return fplinux_ui_screen_add_command(screen, &back);
}

static struct fplinux_ui_view_settings
view_settings(const struct fplinux_ui_program_settings *editor, bool program)
{
	struct fplinux_ui_view_settings value =
		fplinux_ui_view_settings_defaults();
	const struct fplinux_ui_prefs *prefs =
		editor->ops->prefs(editor->context, false);

	if (prefs)
		fplinux_ui_view_settings_load(&value, prefs, &value);
	if (program) {
		prefs = editor->ops->prefs(editor->context, true);
		if (prefs)
			fplinux_ui_view_settings_load(&value, prefs, &value);
	}
	return value;
}

static void update_details(struct fplinux_ui_program_settings *editor,
			   struct fplinux_ui_screen *list, bool program)
{
	const struct fplinux_ui_program_settings_ops *ops = editor->ops;

	for (size_t i = 0; i < ops->field_count; ++i) {
		const struct fplinux_ui_program_settings_field *field =
			&ops->fields[i];
		struct fplinux_ui_program_settings_value value = { 0 };
		size_t row = FPLINUX_UI_PROGRAM_SETTINGS_VIEW_COUNT + i;
		const char *text = NULL;

		ops->read(editor->context, program, row, &value);
		if (value.text[0])
			text = value.text;
		else if (value.choice < field->count)
			text = gettext(field->choice_label(value.choice));
		fplinux_ui_list_set_trailing_value(list, row, text);
	}
	bool unsaved = ops->unsaved && ops->unsaved(editor->context, program);

	fplinux_ui_screen_set_header_status(list, unsaved ? _("Unsaved") : NULL,
					    NULL);
}

static bool show_list(struct fplinux_ui_program_settings *editor, bool program)
{
	const struct fplinux_ui_program_settings_ops *ops = editor->ops;
	struct fplinux_ui_view_settings view = view_settings(editor, program);
	const char *title =
		program ? (editor->program_title ? editor->program_title :
						   _("This program")) :
			  (editor->scope ? _("All programs") : _("Settings"));
	struct fplinux_ui_screen *list =
		fplinux_ui_view_settings_list_new(editor->ui, title, &view);

	if (!list)
		return false;
	for (size_t i = 0; i < ops->field_count; ++i) {
		const struct fplinux_ui_program_settings_field *field =
			&ops->fields[i];
		size_t row = fplinux_ui_list_append(list, gettext(field->label),
						    NULL);

		if (row == SIZE_MAX)
			return false;
		if (field->glyph)
			fplinux_ui_list_set_icon(
				list, row,
				fplinux_ui_glyph(editor->ui, field->glyph,
						 FPLINUX_UI_GLYPH_ROW),
				FPLINUX_UI_LIST_ICON_IMAGE);
	}
	if (program) {
		const struct fplinux_ui_command reset = {
			.id = PROGRAM_SETTINGS_RESET,
			.type = FPLINUX_UI_COMMAND_SCREEN,
			.label = _("Reset"),
			.icon = fplinux_ui_glyph(editor->ui, "refresh",
						 FPLINUX_UI_GLYPH_ROW),
		};

		if (!fplinux_ui_screen_add_command(list, &reset))
			return false;
	}
	if (!add_back(list))
		return false;
	fplinux_ui_screen_set_listener(list, settings_command, NULL, editor);
	update_details(editor, list, program);
	if (!fplinux_ui_navigate(editor->ui, list))
		return false;
	editor->settings = list;
	editor->program = program;
	return true;
}

void fplinux_ui_program_settings_refresh(
	struct fplinux_ui_program_settings *editor)
{
	if (!editor || !editor->settings ||
	    fplinux_ui_current(editor->ui) != editor->settings)
		return;
	struct fplinux_ui_view_settings view =
		view_settings(editor, editor->program);

	fplinux_ui_view_settings_list_update(editor->settings, &view);
	update_details(editor, editor->settings, editor->program);
}

static void choose_value(struct fplinux_ui *ui,
			 struct fplinux_ui_screen *screen, size_t selected,
			 void *context)
{
	struct fplinux_ui_program_settings *editor = context;
	const struct fplinux_ui_program_settings_change change = {
		.action = selected == editor->inherit_row ?
				  FPLINUX_UI_PROGRAM_SETTING_INHERIT :
				  FPLINUX_UI_PROGRAM_SETTING_SET,
		.program = editor->program,
		.field = editor->field,
		.choice = selected + editor->first_choice,
	};

	if (screen != editor->choice || !fplinux_ui_pop(ui))
		return;
	editor->choice = NULL;
	editor->ops->change(editor->context, &change);
}

static void show_choice(struct fplinux_ui_program_settings *editor,
			size_t field)
{
	struct fplinux_ui_program_settings_value value = { 0 };
	struct fplinux_ui_screen *list;
	size_t first = 0;
	size_t inherit_row = SIZE_MAX;

	if (field < FPLINUX_UI_PROGRAM_SETTINGS_VIEW_COUNT) {
		struct fplinux_ui_view_settings view =
			view_settings(editor, editor->program);

		value.choice = field == FPLINUX_UI_VIEW_SCALE ? view.scale :
								view.rotation;
		if (editor->program)
			value.inherited = !fplinux_ui_view_settings_has_override(
				editor->ops->prefs(editor->context, true),
				field);
		list = fplinux_ui_view_settings_choice_new(editor->ui, field,
							   &view);
	} else {
		size_t index = field - FPLINUX_UI_PROGRAM_SETTINGS_VIEW_COUNT;
		const struct fplinux_ui_program_settings_field *extra;

		if (index >= editor->ops->field_count)
			return;
		extra = &editor->ops->fields[index];
		editor->ops->read(editor->context, editor->program, field,
				  &value);
		first = editor->program ? extra->first_program_choice : 0;
		list = fplinux_ui_list_new(editor->ui,
					   gettext(extra->choice_title ?
							   extra->choice_title :
							   extra->label),
					   FPLINUX_UI_LIST_EXCLUSIVE);
		if (!list)
			return;
		for (size_t i = first; i < extra->count; ++i)
			if (fplinux_ui_list_append(
				    list, gettext(extra->choice_label(i)),
				    NULL) == SIZE_MAX)
				return;
		if (value.choice < first || value.choice >= extra->count)
			value.choice = first;
	}
	if (!list)
		return;
	if (editor->program) {
		inherit_row =
			fplinux_ui_list_append(list, _("Use default"), NULL);
		if (inherit_row == SIZE_MAX)
			return;
	}
	size_t selected = editor->program && value.inherited ?
				  inherit_row :
				  value.choice - first;
	fplinux_ui_list_set_selected(list, selected, true);
	fplinux_ui_list_set_focused(list, selected);
	if (!add_back(list))
		return;
	fplinux_ui_screen_set_listener(list, settings_command, choose_value,
				       editor);
	if (!fplinux_ui_navigate(editor->ui, list))
		return;
	editor->field = field;
	editor->choice = list;
	editor->first_choice = first;
	editor->inherit_row = inherit_row;
}

static void destroy_editor(struct fplinux_ui_program_settings *editor)
{
	if (editor->ops->closed)
		editor->ops->closed(editor->context);
	free(editor->program_title);
	free(editor);
}

static void settings_command(struct fplinux_ui *ui,
			     struct fplinux_ui_screen *screen, int command,
			     void *context)
{
	struct fplinux_ui_program_settings *editor = context;

	if (command == PROGRAM_SETTINGS_BACK) {
		if (screen == editor->choice) {
			editor->choice = NULL;
			fplinux_ui_go_back(ui);
		} else if (screen == editor->settings && editor->scope) {
			editor->settings = NULL;
			fplinux_ui_go_back(ui);
		} else {
			fplinux_ui_go_back(ui);
			destroy_editor(editor);
		}
	} else if (command == FPLINUX_UI_SELECT_COMMAND) {
		size_t row = fplinux_ui_list_get_focused(screen);

		if (screen == editor->scope && row < 2)
			show_list(editor, row == 0);
		else if (screen == editor->settings)
			show_choice(editor, row);
	} else if (command == PROGRAM_SETTINGS_RESET &&
		   screen == editor->settings && editor->program) {
		const struct fplinux_ui_program_settings_change change = {
			.action = FPLINUX_UI_PROGRAM_SETTINGS_RESET,
			.program = true,
		};

		editor->ops->change(editor->context, &change);
	}
}

static bool show_scope(struct fplinux_ui_program_settings *editor)
{
	struct fplinux_ui_screen *list = fplinux_ui_list_new(
		editor->ui, _("Settings"), FPLINUX_UI_LIST_IMPLICIT);

	if (!list ||
	    fplinux_ui_list_append(list, _("This program"), NULL) == SIZE_MAX ||
	    fplinux_ui_list_append(list, _("All programs"), NULL) == SIZE_MAX ||
	    !add_back(list))
		return false;
	fplinux_ui_screen_set_listener(list, settings_command, NULL, editor);
	if (!fplinux_ui_navigate(editor->ui, list))
		return false;
	editor->scope = list;
	return true;
}

struct fplinux_ui_program_settings *fplinux_ui_program_settings_open(
	struct fplinux_ui *ui,
	const struct fplinux_ui_program_settings_ops *ops, void *context,
	enum fplinux_ui_program_settings_scope scope, const char *program_title)
{
	struct fplinux_ui_program_settings *editor;
	struct fplinux_ui_screen *base;

	if (!ui || !ops || !ops->prefs || !ops->change ||
	    (ops->field_count && (!ops->fields || !ops->read)) ||
	    (unsigned int)scope > FPLINUX_UI_PROGRAM_SETTINGS_THIS ||
	    !(base = fplinux_ui_current(ui))) {
		errno = EINVAL;
		return NULL;
	}
	for (size_t i = 0; i < ops->field_count; ++i) {
		const struct fplinux_ui_program_settings_field *field =
			&ops->fields[i];

		if (!field->label || !field->choice_label ||
		    field->first_program_choice >= field->count) {
			errno = EINVAL;
			return NULL;
		}
	}
	editor = calloc(1, sizeof(*editor));
	if (!editor)
		return NULL;
	editor->ui = ui;
	editor->ops = ops;
	editor->context = context;
	editor->base = base;
	if (program_title) {
		editor->program_title = strdup(program_title);
		if (!editor->program_title)
			goto failed;
	}
	if (scope == FPLINUX_UI_PROGRAM_SETTINGS_CHOOSE_SCOPE ?
		    show_scope(editor) :
		    show_list(editor,
			      scope == FPLINUX_UI_PROGRAM_SETTINGS_THIS))
		return editor;

failed:
	free(editor->program_title);
	free(editor);
	return NULL;
}

void fplinux_ui_program_settings_close(
	struct fplinux_ui_program_settings *editor)
{
	if (!editor)
		return;
	fplinux_ui_pop_to(editor->ui, editor->base);
	destroy_editor(editor);
}

void fplinux_ui_program_settings_report(
	struct fplinux_ui_program_settings *editor,
	struct fplinux_storage_result result)
{
	if (!editor)
		return;
	fplinux_ui_program_settings_refresh(editor);
	if (result.state == FPLINUX_STORAGE_DURABLE)
		return;
	const char *title = result.state == FPLINUX_STORAGE_PUBLISHED_UNSYNCED ?
				    _("Saving not confirmed") :
				    _("Cannot save");
	struct fplinux_ui_screen *alert =
		fplinux_ui_alert_new(editor->ui, FPLINUX_UI_ALERT_ERROR, title,
				     fplinux_ui_storage_error(result), 0);

	if (alert)
		fplinux_ui_push(editor->ui, alert);
}

static bool
store_change(struct fplinux_ui_prefs *prefs,
	     const struct fplinux_ui_program_settings_change *change,
	     fplinux_ui_program_settings_store_cb store_extra, void *context)
{
	if (change->action == FPLINUX_UI_PROGRAM_SETTINGS_RESET)
		return fplinux_ui_view_settings_reset(prefs) &&
		       (!store_extra || store_extra(prefs, change, context));
	if (change->field >= FPLINUX_UI_PROGRAM_SETTINGS_VIEW_COUNT) {
		if (store_extra)
			return store_extra(prefs, change, context);
		errno = EINVAL;
		return false;
	}
	switch (change->action) {
	case FPLINUX_UI_PROGRAM_SETTING_SET:
		return fplinux_ui_view_settings_store_one(prefs, change->field,
							  change->choice);
	case FPLINUX_UI_PROGRAM_SETTING_INHERIT:
		return fplinux_ui_view_settings_reset_one(prefs, change->field);
	case FPLINUX_UI_PROGRAM_SETTINGS_RESET:
		break;
	}
	errno = EINVAL;
	return false;
}

struct fplinux_ui_program_settings_result fplinux_ui_program_settings_save(
	struct fplinux_ui_prefs **target, int read_error,
	const struct fplinux_ui_program_settings_change *change,
	fplinux_ui_program_settings_store_cb store_extra, void *context)
{
	struct fplinux_ui_program_settings_result result = {
		.storage = {
			.state = FPLINUX_STORAGE_UNPUBLISHED,
			.error = read_error ? read_error : EIO,
		},
	};
	struct fplinux_ui_prefs *candidate;
	bool reset;

	if (!target || !change ||
	    (unsigned int)change->action > FPLINUX_UI_PROGRAM_SETTINGS_RESET ||
	    (change->action != FPLINUX_UI_PROGRAM_SETTING_SET &&
	     !change->program)) {
		result.storage.error = EINVAL;
		return result;
	}
	if (!*target)
		return result;
	reset = change->action == FPLINUX_UI_PROGRAM_SETTINGS_RESET;
	candidate = reset ? fplinux_ui_prefs_copy(*target) : *target;
	if (!candidate ||
	    !store_change(candidate, change, store_extra, context)) {
		result.storage.error = errno ? errno : EIO;
		if (reset)
			fplinux_ui_prefs_close(candidate);
		return result;
	}
	if (reset) {
		fplinux_ui_prefs_close(*target);
		*target = candidate;
	}
	result.applied = true;
	result.storage = fplinux_ui_prefs_save(candidate);
	return result;
}
