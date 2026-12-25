/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-clock-cbor.h"
#include "fplinux-ui-session-scene.h"

#include <string.h>
#include <tinycbor/cbor.h>

#include "fplinux-utf8.h"

enum {
	SCENE_FIELDS = 25,
	STATUS_FIELDS = 5,
	CLOCK_FIELDS = 7,
	PROMPT_FIELDS = 8,
};

static bool enter_array(const CborValue *item, CborValue *fields, size_t count)
{
	size_t length;

	return cbor_value_is_array(item) &&
	       cbor_value_get_array_length(item, &length) == CborNoError &&
	       length == count &&
	       cbor_value_enter_container(item, fields) == CborNoError;
}

static bool leave_array(CborValue *item, const CborValue *fields)
{
	return cbor_value_at_end(fields) &&
	       cbor_value_leave_container(item, fields) == CborNoError;
}

static bool read_uint(CborValue *item, uint64_t maximum, uint64_t *value)
{
	return cbor_value_is_unsigned_integer(item) &&
	       cbor_value_get_uint64(item, value) == CborNoError &&
	       *value <= maximum &&
	       cbor_value_advance_fixed(item) == CborNoError;
}

static bool read_int(CborValue *item, int64_t min, int64_t max, int64_t *value)
{
	return cbor_value_is_integer(item) &&
	       cbor_value_get_int64_checked(item, value) == CborNoError &&
	       *value >= min && *value <= max &&
	       cbor_value_advance_fixed(item) == CborNoError;
}

static bool read_bool(CborValue *item, bool *value)
{
	return cbor_value_is_boolean(item) &&
	       cbor_value_get_boolean(item, value) == CborNoError &&
	       cbor_value_advance_fixed(item) == CborNoError;
}

static bool write_text(CborEncoder *fields, const char *text, size_t capacity)
{
	const char *end = memchr(text, 0, capacity);

	return end &&
	       cbor_encode_text_string(fields, text, (size_t)(end - text)) ==
		       CborNoError;
}

static bool write_bytes(CborEncoder *fields, const char *text, size_t capacity)
{
	const char *end = memchr(text, 0, capacity);

	return end &&
	       cbor_encode_byte_string(fields, (const uint8_t *)text,
				       (size_t)(end - text)) == CborNoError;
}

static bool read_string(CborValue *item, char *text, size_t capacity,
			bool bytes)
{
	CborValue next;
	size_t length;
	CborError error;

	if (bytes ? !cbor_value_is_byte_string(item) :
		    !cbor_value_is_text_string(item))
		return false;
	if (cbor_value_get_string_length(item, &length) != CborNoError ||
	    length >= capacity)
		return false;
	size_t available = capacity;
	if (bytes)
		error = cbor_value_copy_byte_string(item, (uint8_t *)text,
						    &available, &next);
	else
		error = cbor_value_copy_text_string(item, text, &available,
						    &next);
	if (error != CborNoError || available != length ||
	    memchr(text, 0, length))
		return false;
	if (!bytes) {
		const unsigned char *cursor = (const unsigned char *)text;
		const unsigned char *end = cursor + length;
		uint32_t scalar;

		while (cursor != end)
			if (!fplinux_utf8_next(&cursor, end, &scalar))
				return false;
	}
	text[length] = '\0';
	*item = next;
	return true;
}

static bool locale_valid(const char *locale)
{
	size_t length = strlen(locale);

	if (length != 0 && length != 2 && length != 3)
		return false;
	for (size_t i = 0; i < length; ++i)
		if (locale[i] < 'a' || locale[i] > 'z')
			return false;
	return true;
}

static bool encode_status(CborEncoder *parent,
			  const struct fplinux_ui_status_bar *bar)
{
	CborEncoder fields;

	return bar->battery >= -1 && bar->battery <= 100 &&
	       cbor_encoder_create_array(parent, &fields, STATUS_FIELDS) ==
		       CborNoError &&
	       cbor_encode_int(&fields, bar->battery) == CborNoError &&
	       cbor_encode_boolean(&fields, bar->charging) == CborNoError &&
	       cbor_encode_boolean(&fields, bar->wifi) == CborNoError &&
	       cbor_encode_boolean(&fields, bar->alarm) == CborNoError &&
	       cbor_encode_boolean(&fields, bar->background_playing) ==
		       CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool decode_status(CborValue *item, struct fplinux_ui_status_bar *bar)
{
	CborValue fields;
	int64_t battery;

	if (!enter_array(item, &fields, STATUS_FIELDS) ||
	    !read_int(&fields, -1, 100, &battery) ||
	    !read_bool(&fields, &bar->charging) ||
	    !read_bool(&fields, &bar->wifi) ||
	    !read_bool(&fields, &bar->alarm) ||
	    !read_bool(&fields, &bar->background_playing) ||
	    !leave_array(item, &fields))
		return false;
	bar->battery = (int)battery;
	return true;
}

static bool
clock_valid(const struct fplinux_ui_session_clock_presentation *clock)
{
	const char *end =
		memchr(clock->alarm_label, 0, sizeof(clock->alarm_label));

	if (!end || clock->alarm_utc < 0 ||
	    (clock->alarm_utc && clock->snooze_deadline_ms) ||
	    (clock->timer_deadline_ms && clock->timer_remaining_ms) ||
	    (clock->alarm_label[0] && !clock->alarm_utc &&
	     !clock->snooze_deadline_ms))
		return false;
	for (const char *byte = clock->alarm_label; byte != end; ++byte)
		if ((unsigned char)*byte < 0x20 || *byte == 0x7f)
			return false;
	return true;
}

static bool
encode_clock(CborEncoder *parent,
	     const struct fplinux_ui_session_clock_presentation *clock)
{
	CborEncoder fields;

	return clock_valid(clock) &&
	       cbor_encoder_create_array(parent, &fields, CLOCK_FIELDS) ==
		       CborNoError &&
	       cbor_encode_boolean(&fields, clock->analog) == CborNoError &&
	       cbor_encode_int(&fields, clock->alarm_utc) == CborNoError &&
	       cbor_encode_uint(&fields, clock->snooze_deadline_ms) ==
		       CborNoError &&
	       write_text(&fields, clock->alarm_label,
			  sizeof(clock->alarm_label)) &&
	       cbor_encode_uint(&fields, clock->timer_deadline_ms) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, clock->timer_remaining_ms) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, clock->missed_total) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool decode_clock(CborValue *item,
			 struct fplinux_ui_session_clock_presentation *clock)
{
	CborValue fields;

	return enter_array(item, &fields, CLOCK_FIELDS) &&
	       read_bool(&fields, &clock->analog) &&
	       read_int(&fields, 0, INT64_MAX, &clock->alarm_utc) &&
	       read_uint(&fields, UINT64_MAX, &clock->snooze_deadline_ms) &&
	       read_string(&fields, clock->alarm_label,
			   sizeof(clock->alarm_label), false) &&
	       read_uint(&fields, UINT64_MAX, &clock->timer_deadline_ms) &&
	       read_uint(&fields, UINT64_MAX, &clock->timer_remaining_ms) &&
	       read_uint(&fields, UINT64_MAX, &clock->missed_total) &&
	       clock_valid(clock) && leave_array(item, &fields);
}

static bool prompt_valid(const struct fplinux_ui_bluetooth_prompt *prompt)
{
	return (unsigned int)prompt->phase <= FPLINUX_UI_BLUETOOTH_FAILED &&
	       ((prompt->phase == FPLINUX_UI_BLUETOOTH_IDLE) == !prompt->id) &&
	       (prompt->phase != FPLINUX_UI_BLUETOOTH_IDLE ||
		(!prompt->transferred_bytes && !prompt->total_bytes &&
		 !prompt->total_known && !prompt->can_open &&
		 !prompt->peer[0] && !prompt->filename[0])) &&
	       (prompt->phase == FPLINUX_UI_BLUETOOTH_IDLE ||
		prompt->filename[0]) &&
	       (!prompt->can_open ||
		prompt->phase == FPLINUX_UI_BLUETOOTH_COMPLETE);
}

static bool encode_prompt(CborEncoder *parent,
			  const struct fplinux_ui_bluetooth_prompt *prompt)
{
	CborEncoder fields;

	return prompt_valid(prompt) &&
	       cbor_encoder_create_array(parent, &fields, PROMPT_FIELDS) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, prompt->phase) == CborNoError &&
	       cbor_encode_uint(&fields, prompt->id) == CborNoError &&
	       cbor_encode_uint(&fields, prompt->transferred_bytes) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, prompt->total_bytes) == CborNoError &&
	       cbor_encode_boolean(&fields, prompt->total_known) ==
		       CborNoError &&
	       cbor_encode_boolean(&fields, prompt->can_open) == CborNoError &&
	       write_bytes(&fields, prompt->peer, sizeof(prompt->peer)) &&
	       write_bytes(&fields, prompt->filename,
			   sizeof(prompt->filename)) &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool decode_prompt(CborValue *item,
			  struct fplinux_ui_bluetooth_prompt *prompt)
{
	CborValue fields;
	uint64_t phase, id;

	if (!enter_array(item, &fields, PROMPT_FIELDS) ||
	    !read_uint(&fields, FPLINUX_UI_BLUETOOTH_FAILED, &phase) ||
	    !read_uint(&fields, UINT32_MAX, &id) ||
	    !read_uint(&fields, UINT64_MAX, &prompt->transferred_bytes) ||
	    !read_uint(&fields, UINT64_MAX, &prompt->total_bytes) ||
	    !read_bool(&fields, &prompt->total_known) ||
	    !read_bool(&fields, &prompt->can_open) ||
	    !read_string(&fields, prompt->peer, sizeof(prompt->peer), true) ||
	    !read_string(&fields, prompt->filename, sizeof(prompt->filename),
			 true) ||
	    !leave_array(item, &fields))
		return false;
	prompt->phase = (enum fplinux_ui_bluetooth_phase)phase;
	prompt->id = (uint32_t)id;
	return prompt_valid(prompt);
}

static bool encode_modem(CborEncoder *fields,
			 const struct fplinux_ui_session_modem *modem)
{
	CborEncoder array;
	size_t length = strnlen(modem->operator_name,
				sizeof(modem->operator_name));

	if (modem->signal < -1 || modem->signal > 5 ||
	    length == sizeof(modem->operator_name) ||
	    cbor_encoder_create_array(fields, &array, 2) != CborNoError ||
	    cbor_encode_int(&array, modem->signal) != CborNoError ||
	    cbor_encode_text_string(&array, modem->operator_name, length) !=
		    CborNoError ||
	    cbor_encoder_close_container_checked(fields, &array) != CborNoError)
		return false;
	return true;
}

static bool decode_modem(CborValue *item, struct fplinux_ui_session_modem *modem)
{
	CborValue fields;
	int64_t signal;

	if (!enter_array(item, &fields, 2) ||
	    !read_int(&fields, -1, 5, &signal) ||
	    !read_string(&fields, modem->operator_name,
			 sizeof(modem->operator_name), false) ||
	    !leave_array(item, &fields))
		return false;
	modem->signal = (int)signal;
	return true;
}

bool fplinux_ui_session_scene_encode(CborEncoder *parent,
				     const struct fplinux_launcher_scene *scene)
{
	CborEncoder fields;

	return (unsigned int)scene->display <= FPLINUX_UI_SESSION_DISPLAY_OFF &&
	       (unsigned int)scene->theme <= FPLINUX_UI_SESSION_THEME_DARK &&
	       (unsigned int)scene->launcher_view <=
		       FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE &&
	       (unsigned int)scene->launcher_catalogue <=
		       FPLINUX_UI_LAUNCHER_CATALOGUE_LIST &&
	       cbor_encoder_create_array(parent, &fields, SCENE_FIELDS) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, scene->serial) == CborNoError &&
	       cbor_encode_uint(&fields, scene->token) == CborNoError &&
	       cbor_encode_uint(&fields, scene->display) == CborNoError &&
	       cbor_encode_uint(&fields, scene->theme) == CborNoError &&
	       cbor_encode_uint(&fields, scene->launcher_view) == CborNoError &&
	       cbor_encode_uint(&fields, scene->launcher_catalogue) ==
		       CborNoError &&
	       cbor_encode_boolean(&fields, scene->locked) == CborNoError &&
	       cbor_encode_boolean(&fields, scene->enabled) == CborNoError &&
	       cbor_encode_boolean(&fields, scene->tasks_view) == CborNoError &&
	       write_text(&fields, scene->app_id, sizeof(scene->app_id)) &&
	       write_text(&fields, scene->active_id,
			  sizeof(scene->active_id)) &&
	       write_text(&fields, scene->selected_id,
			  sizeof(scene->selected_id)) &&
	       write_text(&fields, scene->title, sizeof(scene->title)) &&
	       write_text(&fields, scene->left, sizeof(scene->left)) &&
	       write_text(&fields, scene->centre, sizeof(scene->centre)) &&
	       write_text(&fields, scene->right, sizeof(scene->right)) &&
	       write_text(&fields, scene->reason, sizeof(scene->reason)) &&
	       write_text(&fields, scene->notice, sizeof(scene->notice)) &&
	       write_text(&fields, scene->locale, sizeof(scene->locale)) &&
	       write_text(&fields, scene->input_locale,
			  sizeof(scene->input_locale)) &&
	       encode_status(&fields, &scene->status_bar) &&
	       encode_clock(&fields, &scene->clock_presentation) &&
	       encode_prompt(&fields, &scene->bluetooth_prompt) &&
	       (scene->ring.snooze_minutes ?
			clock_cbor_ring_encode_item(&fields, &scene->ring) :
			cbor_encode_null(&fields) == CborNoError) &&
	       encode_modem(&fields, &scene->modem) &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

bool fplinux_ui_session_scene_decode(CborValue *item,
				     struct fplinux_launcher_scene *scene)
{
	struct fplinux_launcher_scene value = { 0 };
	CborValue fields;
	uint64_t serial, token, display, theme, view, catalogue;

	if (!enter_array(item, &fields, SCENE_FIELDS) ||
	    !read_uint(&fields, UINT32_MAX, &serial) ||
	    !read_uint(&fields, UINT32_MAX, &token) ||
	    !read_uint(&fields, FPLINUX_UI_SESSION_DISPLAY_OFF, &display) ||
	    !read_uint(&fields, FPLINUX_UI_SESSION_THEME_DARK, &theme) ||
	    !read_uint(&fields, FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE, &view) ||
	    !read_uint(&fields, FPLINUX_UI_LAUNCHER_CATALOGUE_LIST,
		       &catalogue) ||
	    !read_bool(&fields, &value.locked) ||
	    !read_bool(&fields, &value.enabled) ||
	    !read_bool(&fields, &value.tasks_view) ||
	    !read_string(&fields, value.app_id, sizeof(value.app_id), false) ||
	    !read_string(&fields, value.active_id, sizeof(value.active_id),
			 false) ||
	    !read_string(&fields, value.selected_id, sizeof(value.selected_id),
			 false) ||
	    !read_string(&fields, value.title, sizeof(value.title), false) ||
	    !read_string(&fields, value.left, sizeof(value.left), false) ||
	    !read_string(&fields, value.centre, sizeof(value.centre), false) ||
	    !read_string(&fields, value.right, sizeof(value.right), false) ||
	    !read_string(&fields, value.reason, sizeof(value.reason), false) ||
	    !read_string(&fields, value.notice, sizeof(value.notice), false) ||
	    !read_string(&fields, value.locale, sizeof(value.locale), false) ||
	    !read_string(&fields, value.input_locale,
			 sizeof(value.input_locale), false) ||
	    !locale_valid(value.locale) || !locale_valid(value.input_locale) ||
	    !decode_status(&fields, &value.status_bar) ||
	    !decode_clock(&fields, &value.clock_presentation) ||
	    !decode_prompt(&fields, &value.bluetooth_prompt) ||
	    !(cbor_value_is_null(&fields) ?
		      cbor_value_advance_fixed(&fields) == CborNoError :
		      clock_cbor_ring_decode_item(&fields, &value.ring)) ||
	    !decode_modem(&fields, &value.modem) ||
	    !leave_array(item, &fields))
		return false;
	value.serial = (uint32_t)serial;
	value.token = (uint32_t)token;
	value.display = (enum fplinux_ui_session_display)display;
	value.theme = (enum fplinux_ui_session_theme)theme;
	value.launcher_view = (enum fplinux_ui_launcher_view)view;
	value.launcher_catalogue =
		(enum fplinux_ui_launcher_catalogue)catalogue;
	*scene = value;
	return true;
}
