/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "fplinux-ui-view-settings.h"
#include "fplinux-ui-prefs-internal.h"
#include "fplinux-ui-screen-model.h"
#include "fplinux-ui-screen.h"

#include <errno.h>
#include <libintl.h>
#include <stdint.h>
#include <tinycbor/cbor.h>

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

static int read_field(const CborValue *field, const char *const *values,
		      int fallback)
{
	if (!cbor_value_is_text_string(field))
		return fallback;
	for (int i = 0; i < 3; ++i) {
		bool matches;

		if (!cbor_value_text_string_equals(field, values[i],
						   &matches) &&
		    matches)
			return i;
	}
	return fallback;
}

static bool parse_settings(const struct fplinux_ui_prefs *prefs, int *scale,
			   int *rotation)
{
	CborParser parser;
	CborValue map, item;
	const uint8_t *data;
	size_t length;
	int parsed_scale = *scale, parsed_rotation = *rotation;
	bool seen_scale = false, seen_rotation = false;

	data = fplinux_ui_prefs_get_cbor(prefs, VIEW_KEY, &length);
	if (!data)
		return errno == ENOENT;
	if (cbor_parser_init(data, length, 0, &parser, &map) ||
	    !cbor_value_is_map(&map) || cbor_value_enter_container(&map, &item))
		goto invalid;
	while (!cbor_value_at_end(&item)) {
		bool is_scale = false, is_rotation = false;

		if (!cbor_value_is_text_string(&item) ||
		    cbor_value_text_string_equals(&item, "scale", &is_scale) ||
		    cbor_value_text_string_equals(&item, "rotation",
						  &is_rotation) ||
		    (!is_scale && !is_rotation) || (is_scale && seen_scale) ||
		    (is_rotation && seen_rotation) ||
		    cbor_value_advance(&item) || cbor_value_at_end(&item))
			goto invalid;
		if (is_scale) {
			seen_scale = true;
			parsed_scale =
				read_field(&item, scale_values, parsed_scale);
		} else {
			seen_rotation = true;
			parsed_rotation = read_field(&item, rotation_values,
						     parsed_rotation);
		}
		if (cbor_value_advance(&item))
			goto invalid;
	}
	if (cbor_value_leave_container(&map, &item) ||
	    cbor_value_get_next_byte(&map) != data + length)
		goto invalid;
	*scale = parsed_scale;
	*rotation = parsed_rotation;
	return true;

invalid:
	errno = EINVAL;
	return false;
}

bool fplinux_ui_view_settings_load(
	struct fplinux_ui_view_settings *settings,
	const struct fplinux_ui_prefs *prefs,
	const struct fplinux_ui_view_settings *defaults)
{
	int scale, rotation;

	if (!settings || !prefs || !valid(defaults)) {
		errno = EINVAL;
		return false;
	}
	*settings = *defaults;
	scale = defaults->scale;
	rotation = defaults->rotation;
	if (!parse_settings(prefs, &scale, &rotation))
		return false;
	settings->scale = scale;
	settings->rotation = rotation;
	return true;
}

bool fplinux_ui_view_settings_has_override(const struct fplinux_ui_prefs *prefs,
					   enum fplinux_ui_view_setting setting)
{
	int scale = -1, rotation = -1;
	int saved = errno;
	bool parsed = parse_settings(prefs, &scale, &rotation);

	errno = saved;
	if (!parsed)
		return false;
	if (setting == FPLINUX_UI_VIEW_SCALE)
		return scale >= 0;
	if (setting == FPLINUX_UI_VIEW_ROTATION)
		return rotation >= 0;
	return false;
}

/* A negative index omits the field so it continues to inherit. */
static bool store_fields(struct fplinux_ui_prefs *prefs, int scale,
			 int rotation)
{
	CborEncoder encoder, map;
	uint8_t data[32];

	if (scale < 0 && rotation < 0)
		return fplinux_ui_prefs_remove(prefs, VIEW_KEY);
	cbor_encoder_init(&encoder, data, sizeof(data), 0);
	if (cbor_encoder_create_map(&encoder, &map,
				    (scale >= 0) + (rotation >= 0)) ||
	    (scale >= 0 &&
	     (cbor_encode_text_stringz(&map, "scale") ||
	      cbor_encode_text_stringz(&map, scale_values[scale]))) ||
	    (rotation >= 0 &&
	     (cbor_encode_text_stringz(&map, "rotation") ||
	      cbor_encode_text_stringz(&map, rotation_values[rotation]))) ||
	    cbor_encoder_close_container(&encoder, &map)) {
		errno = E2BIG;
		return false;
	}
	return fplinux_ui_prefs_set_cbor(prefs, VIEW_KEY, data,
					 cbor_encoder_get_buffer_size(&encoder,
								      data));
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
	int scale = -1, rotation = -1;

	if (!prefs || (unsigned int)setting > FPLINUX_UI_VIEW_ROTATION) {
		errno = EINVAL;
		return false;
	}
	/* Allow an edit to replace an invalid view-settings entry. */
	if (!parse_settings(prefs, &scale, &rotation) && errno != EINVAL)
		return false;
	if (setting == FPLINUX_UI_VIEW_SCALE)
		scale = value;
	else
		rotation = value;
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
