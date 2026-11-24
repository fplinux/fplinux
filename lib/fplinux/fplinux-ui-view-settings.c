/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "fplinux-ui-view-settings.h"
#include "fplinux-ui-screen-model.h"
#include "fplinux-ui-screen.h"

#include <errno.h>
#include <json-c/json.h>
#include <libintl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define VIEW_KEY "view-settings"

static const char *const scale_values[] = { "fit", "one-to-one", "integer" };
static const char *const rotation_values[] = { "0", "90", "270" };

static bool valid(const struct fplinux_ui_view_settings *settings)
{
	return settings && (unsigned int)settings->scale < 3 &&
	       (unsigned int)settings->rotation < 3;
}

struct fplinux_ui_view_settings fplinux_ui_view_settings_defaults(void)
{
	return (struct fplinux_ui_view_settings){ FPLINUX_RGB565_FIT,
						  FPLINUX_RGB565_ROTATE_0 };
}

static int read_field(struct json_object *object, const char *name,
		      const char *const *values, int fallback)
{
	struct json_object *field;
	const char *text;

	if (!json_object_object_get_ex(object, name, &field) ||
	    !json_object_is_type(field, json_type_string))
		return fallback;
	text = json_object_get_string(field);
	if (strlen(text) != (size_t)json_object_get_string_len(field))
		return fallback;
	for (int i = 0; i < 3; ++i)
		if (!strcmp(text, values[i]))
			return i;
	return fallback;
}

static struct json_object *parse_settings(const char *text)
{
	struct json_tokener *tokener = json_tokener_new();
	struct json_object *object;
	enum json_tokener_error error;

	if (!tokener)
		return NULL;
	json_tokener_set_flags(tokener, JSON_TOKENER_STRICT);
	object = json_tokener_parse_ex(tokener, text, -1);
	error = json_tokener_get_error(tokener);
	json_tokener_free(tokener);
	if (error != json_tokener_success || !object ||
	    !json_object_is_type(object, json_type_object)) {
		json_object_put(object);
		errno = error == json_tokener_error_memory ? ENOMEM : EINVAL;
		return NULL;
	}
	return object;
}

bool fplinux_ui_view_settings_load(
	struct fplinux_ui_view_settings *settings,
	const struct fplinux_ui_prefs *prefs,
	const struct fplinux_ui_view_settings *defaults)
{
	struct json_object *object;
	const char *text;

	if (!settings || !prefs || !valid(defaults)) {
		errno = EINVAL;
		return false;
	}
	*settings = *defaults;
	text = fplinux_ui_prefs_get(prefs, VIEW_KEY, NULL);
	if (!text)
		return true;
	object = parse_settings(text);
	if (!object)
		return false;
	settings->scale =
		read_field(object, "scale", scale_values, settings->scale);
	settings->rotation = read_field(object, "rotation", rotation_values,
					settings->rotation);
	json_object_put(object);
	return true;
}

bool fplinux_ui_view_settings_has_override(const struct fplinux_ui_prefs *prefs,
					   enum fplinux_ui_view_setting setting)
{
	const char *text = fplinux_ui_prefs_get(prefs, VIEW_KEY, NULL);
	int saved = errno;
	int value = -1;
	struct json_object *object = text ? parse_settings(text) : NULL;

	if (object) {
		if (setting == FPLINUX_UI_VIEW_SCALE)
			value = read_field(object, "scale", scale_values, -1);
		else if (setting == FPLINUX_UI_VIEW_ROTATION)
			value = read_field(object, "rotation", rotation_values,
					   -1);
		json_object_put(object);
	}
	errno = saved;
	return value >= 0;
}

/* A negative index omits the field so it continues to inherit. */
static bool store_fields(struct fplinux_ui_prefs *prefs, int scale,
			 int rotation)
{
	char value[80];

	if (scale < 0 && rotation < 0)
		return fplinux_ui_prefs_remove(prefs, VIEW_KEY);
	if (scale < 0)
		snprintf(value, sizeof(value), "{\"rotation\":\"%s\"}",
			 rotation_values[rotation]);
	else if (rotation < 0)
		snprintf(value, sizeof(value), "{\"scale\":\"%s\"}",
			 scale_values[scale]);
	else
		snprintf(value, sizeof(value),
			 "{\"scale\":\"%s\",\"rotation\":\"%s\"}",
			 scale_values[scale], rotation_values[rotation]);
	return fplinux_ui_prefs_set(prefs, VIEW_KEY, value);
}

bool fplinux_ui_view_settings_store(
	const struct fplinux_ui_view_settings *settings,
	struct fplinux_ui_prefs *prefs)
{
	if (!valid(settings) || !prefs) {
		errno = EINVAL;
		return false;
	}
	return store_fields(prefs, settings->scale, settings->rotation);
}

static bool store_one(struct fplinux_ui_prefs *prefs,
		      enum fplinux_ui_view_setting setting, int value)
{
	struct json_object *object = NULL;
	const char *text;
	int scale = -1, rotation = -1;

	if (!prefs || (unsigned int)setting > FPLINUX_UI_VIEW_ROTATION) {
		errno = EINVAL;
		return false;
	}
	text = fplinux_ui_prefs_get(prefs, VIEW_KEY, NULL);
	if (text) {
		object = parse_settings(text);
		/* Allow an edit to replace invalid data. */
		if (!object && errno != EINVAL)
			return false;
	}
	if (setting == FPLINUX_UI_VIEW_SCALE) {
		scale = value;
		if (object)
			rotation = read_field(object, "rotation",
					      rotation_values, -1);
	} else {
		rotation = value;
		if (object)
			scale = read_field(object, "scale", scale_values, -1);
	}
	json_object_put(object);
	return store_fields(prefs, scale, rotation);
}

bool fplinux_ui_view_settings_store_one(struct fplinux_ui_prefs *prefs,
					enum fplinux_ui_view_setting setting,
					size_t selected)
{
	if (selected >= 3) {
		errno = EINVAL;
		return false;
	}
	return store_one(prefs, setting, selected);
}

bool fplinux_ui_view_settings_reset_one(struct fplinux_ui_prefs *prefs,
					enum fplinux_ui_view_setting setting)
{
	return store_one(prefs, setting, -1);
}

bool fplinux_ui_view_settings_reset(struct fplinux_ui_prefs *prefs)
{
	return fplinux_ui_prefs_remove(prefs, VIEW_KEY);
}

static const char *setting_label(enum fplinux_ui_view_setting setting)
{
	if (setting == FPLINUX_UI_VIEW_SCALE)
		return dgettext(FPLINUX_UI_TEXT_DOMAIN, "Scale");
	return dgettext(FPLINUX_UI_TEXT_DOMAIN, "Rotation");
}

static const char *setting_value(enum fplinux_ui_view_setting setting,
				 size_t value)
{
	static const char *const rotations[] = { "0°", "90°", "270°" };

	if (setting == FPLINUX_UI_VIEW_ROTATION)
		return rotations[value];
	if (value == 0)
		return dgettext(FPLINUX_UI_TEXT_DOMAIN, "Fit");
	if (value == 1)
		return "1:1";
	return dgettext(FPLINUX_UI_TEXT_DOMAIN, "Integer");
}

struct fplinux_ui_screen *fplinux_ui_view_settings_list_new(
	struct fplinux_ui *ui, const char *title,
	const struct fplinux_ui_view_settings *settings)
{
	struct fplinux_ui_screen *list;
	const char *glyphs[] = { "fullscreen", "rotate" };

	if (!valid(settings)) {
		errno = EINVAL;
		return NULL;
	}
	list = fplinux_ui_list_new(ui, title, FPLINUX_UI_LIST_IMPLICIT);
	if (!list)
		return NULL;
	for (size_t i = 0; i < 2; ++i) {
		size_t row =
			fplinux_ui_list_append(list, setting_label(i), NULL);

		if (row == SIZE_MAX ||
		    !fplinux_ui_list_set_icon(
			    list, row,
			    fplinux_ui_glyph(ui, glyphs[i],
					     FPLINUX_UI_GLYPH_ROW),
			    FPLINUX_UI_LIST_ICON_IMAGE))
			return NULL;
	}
	return fplinux_ui_view_settings_list_update(list, settings) ? list :
								      NULL;
}

bool fplinux_ui_view_settings_list_update(
	struct fplinux_ui_screen *list,
	const struct fplinux_ui_view_settings *settings)
{
	if (!valid(settings)) {
		errno = EINVAL;
		return false;
	}
	return fplinux_ui_list_set_trailing_value(
		       list, FPLINUX_UI_VIEW_SCALE,
		       setting_value(FPLINUX_UI_VIEW_SCALE, settings->scale)) &&
	       fplinux_ui_list_set_trailing_value(
		       list, FPLINUX_UI_VIEW_ROTATION,
		       setting_value(FPLINUX_UI_VIEW_ROTATION,
				     settings->rotation));
}

struct fplinux_ui_screen *fplinux_ui_view_settings_choice_new(
	struct fplinux_ui *ui, enum fplinux_ui_view_setting setting,
	const struct fplinux_ui_view_settings *settings)
{
	struct fplinux_ui_screen *list;
	size_t current;

	if (!valid(settings) ||
	    (unsigned int)setting > FPLINUX_UI_VIEW_ROTATION) {
		errno = EINVAL;
		return NULL;
	}
	list = fplinux_ui_list_new(ui, setting_label(setting),
				   FPLINUX_UI_LIST_EXCLUSIVE);
	if (!list)
		return NULL;
	for (size_t i = 0; i < 3; ++i)
		if (fplinux_ui_list_append(list, setting_value(setting, i),
					   NULL) == SIZE_MAX)
			return NULL;
	current = setting == FPLINUX_UI_VIEW_SCALE ? settings->scale :
						     settings->rotation;
	fplinux_ui_list_set_selected(list, current, true);
	fplinux_ui_list_set_focused(list, current);
	return list;
}
