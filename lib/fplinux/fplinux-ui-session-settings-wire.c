/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _POSIX_C_SOURCE 200809L
#include "fplinux-ui-session-settings-wire.h"

#include <string.h>
#include <tinycbor/cbor.h>

#include "fplinux-utf8.h"

enum {
	CONFIG_FIELDS = 15,
	REPLY_FIELDS = 4,
	STORAGE_FIELDS = 3,
	GENERIC_ERROR_FIELDS = 2,
	TYPED_SETTING_FIELDS = 3,
	TIME_FIELDS = 6,
	LEVEL_FIELDS = 5,
};

enum setting_value_type {
	SETTING_NO_VALUE,
	SETTING_LEVEL,
	SETTING_STEP,
	SETTING_SECONDS,
	SETTING_ROUTE,
	SETTING_ROUTES,
	SETTING_LOCALE,
	SETTING_TIME,
	SETTING_THEME,
	SETTING_ENABLED,
	SETTING_SOUNDFONT,
	SETTING_BLUETOOTH_ADDRESS,
	SETTING_AUTOSLEEP,
	SETTING_AUTOSLEEP_MODES,
};

struct settings_reply {
	uint32_t serial;
	bool applied;
	struct fplinux_storage_result storage;
	struct fplinux_ui_setting setting;
	char reason[FPLINUX_UI_SESSION_TEXT_BYTES];
	char name[FPLINUX_UI_SESSION_NAME_BYTES];
	char value[FPLINUX_UI_SESSION_TEXT_BYTES];
};

struct session_config {
	enum fplinux_ui_session_mode mode;
	enum fplinux_ui_session_theme theme;
	int screen_width;
	int screen_height;
	bool audio;
	bool background_audio;
	bool vibration;
	bool standby;
	bool audio_available;
	unsigned int light_effects;
	char app_id[FPLINUX_UI_SESSION_ID_BYTES];
	char selected_id[FPLINUX_UI_SESSION_ID_BYTES];
	char title[FPLINUX_UI_SESSION_TEXT_BYTES];
	char locale[FPLINUX_UI_SESSION_LOCALE_BYTES];
	char input_locale[FPLINUX_UI_SESSION_LOCALE_BYTES];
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

static bool read_uint(CborValue *item, uint32_t maximum, unsigned int *value)
{
	uint64_t integer;

	if (!cbor_value_is_unsigned_integer(item) ||
	    cbor_value_get_uint64(item, &integer) != CborNoError ||
	    integer > maximum || cbor_value_advance_fixed(item) != CborNoError)
		return false;
	*value = (unsigned int)integer;
	return true;
}

static bool read_int(CborValue *item, int *value)
{
	int64_t integer;

	if (!cbor_value_is_integer(item) ||
	    cbor_value_get_int64_checked(item, &integer) != CborNoError ||
	    integer < INT32_MIN || integer > INT32_MAX ||
	    cbor_value_advance_fixed(item) != CborNoError)
		return false;
	*value = (int)integer;
	return true;
}

static bool read_bool(CborValue *item, bool *value)
{
	return cbor_value_is_boolean(item) &&
	       cbor_value_get_boolean(item, value) == CborNoError &&
	       cbor_value_advance_fixed(item) == CborNoError;
}

static bool text_valid(const char *text, size_t length)
{
	const unsigned char *cursor = (const unsigned char *)text;
	const unsigned char *end = cursor + length;
	uint32_t scalar;

	while (cursor != end)
		if (!fplinux_utf8_next(&cursor, end, &scalar) ||
		    scalar < 0x20 || scalar == 0x7f)
			return false;
	return true;
}

static bool write_text(CborEncoder *item, const char *text, size_t capacity)
{
	size_t length = strnlen(text, capacity);

	return length < capacity && text_valid(text, length) &&
	       cbor_encode_text_string(item, text, length) == CborNoError;
}

static bool read_text(CborValue *item, char *text, size_t capacity)
{
	size_t length, copied = capacity;
	CborValue next;

	if (!cbor_value_is_text_string(item) ||
	    cbor_value_get_string_length(item, &length) != CborNoError ||
	    length >= capacity ||
	    cbor_value_copy_text_string(item, text, &copied, &next) !=
		    CborNoError ||
	    copied != length || !text_valid(text, length))
		return false;
	text[length] = '\0';
	*item = next;
	return true;
}

static bool input_locale_valid(const char *locale)
{
	size_t bytes = strnlen(locale, FPLINUX_UI_SESSION_LOCALE_BYTES);

	if (!bytes)
		return true;
	if (bytes != 2 && bytes != 3)
		return false;
	for (size_t i = 0; i < bytes; ++i)
		if (locale[i] < 'a' || locale[i] > 'z')
			return false;
	return true;
}

static bool write_config(CborEncoder *parent,
			 const struct fplinux_ui_session_message *config)
{
	CborEncoder fields;

	return (unsigned int)config->mode <= FPLINUX_UI_SESSION_FULLSCREEN &&
	       (unsigned int)config->theme <= FPLINUX_UI_SESSION_THEME_DARK &&
	       input_locale_valid(config->input_locale) &&
	       (!config->background_audio || config->audio) &&
	       config->light_effects <= 3 &&
	       cbor_encoder_create_array(parent, &fields, CONFIG_FIELDS) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, config->mode) == CborNoError &&
	       write_text(&fields, config->app_id, sizeof(config->app_id)) &&
	       write_text(&fields, config->selected_id,
			  sizeof(config->selected_id)) &&
	       write_text(&fields, config->title, sizeof(config->title)) &&
	       cbor_encode_int(&fields, config->screen_width) == CborNoError &&
	       cbor_encode_int(&fields, config->screen_height) == CborNoError &&
	       cbor_encode_uint(&fields, config->theme) == CborNoError &&
	       write_text(&fields, config->locale, sizeof(config->locale)) &&
	       write_text(&fields, config->input_locale,
			  sizeof(config->input_locale)) &&
	       cbor_encode_boolean(&fields, config->audio) == CborNoError &&
	       cbor_encode_boolean(&fields, config->background_audio) ==
		       CborNoError &&
	       cbor_encode_boolean(&fields, config->vibration) == CborNoError &&
	       cbor_encode_boolean(&fields, config->standby) == CborNoError &&
	       cbor_encode_boolean(&fields, config->audio_available) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, config->light_effects) ==
		       CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool read_config(CborValue *item, struct session_config *config)
{
	CborValue fields;
	unsigned int mode, theme;

	if (!enter_array(item, &fields, CONFIG_FIELDS) ||
	    !read_uint(&fields, FPLINUX_UI_SESSION_FULLSCREEN, &mode) ||
	    !read_text(&fields, config->app_id, sizeof(config->app_id)) ||
	    !read_text(&fields, config->selected_id,
		       sizeof(config->selected_id)) ||
	    !read_text(&fields, config->title, sizeof(config->title)) ||
	    !read_int(&fields, &config->screen_width) ||
	    !read_int(&fields, &config->screen_height) ||
	    !read_uint(&fields, FPLINUX_UI_SESSION_THEME_DARK, &theme) ||
	    !read_text(&fields, config->locale, sizeof(config->locale)) ||
	    !read_text(&fields, config->input_locale,
		       sizeof(config->input_locale)) ||
	    !input_locale_valid(config->input_locale) ||
	    !read_bool(&fields, &config->audio) ||
	    !read_bool(&fields, &config->background_audio) ||
	    (config->background_audio && !config->audio) ||
	    !read_bool(&fields, &config->vibration) ||
	    !read_bool(&fields, &config->standby) ||
	    !read_bool(&fields, &config->audio_available) ||
	    !read_uint(&fields, 3, &config->light_effects) ||
	    !leave_array(item, &fields))
		return false;
	config->mode = mode;
	config->theme = theme;
	return true;
}

static bool level_valid(const struct fplinux_system_level_state *level)
{
	if ((unsigned int)level->availability >
		    FPLINUX_SYSTEM_LEVEL_UNAVAILABLE ||
	    level->minimum >= level->maximum || level->maximum > UINT16_MAX)
		return false;
	if (level->availability == FPLINUX_SYSTEM_LEVEL_READY)
		return level->value >= level->minimum &&
		       level->value <= level->maximum;
	return !level->value &&
	       (level->availability != FPLINUX_SYSTEM_LEVEL_UNAVAILABLE ||
		!level->pending);
}

static bool write_level(CborEncoder *parent,
			const struct fplinux_system_level_state *level)
{
	CborEncoder fields;

	return level_valid(level) &&
	       cbor_encoder_create_array(parent, &fields, LEVEL_FIELDS) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, level->availability) == CborNoError &&
	       cbor_encode_uint(&fields, level->minimum) == CborNoError &&
	       cbor_encode_uint(&fields, level->maximum) == CborNoError &&
	       cbor_encode_uint(&fields, level->value) == CborNoError &&
	       cbor_encode_boolean(&fields, level->pending) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool write_levels(CborEncoder *parent,
			 const struct fplinux_system_levels *levels)
{
	CborEncoder fields;

	if (cbor_encoder_create_array(
		    parent, &fields, FPLINUX_SYSTEM_LEVEL_COUNT) != CborNoError)
		return false;
	for (size_t i = 0; i < FPLINUX_SYSTEM_LEVEL_COUNT; ++i)
		if (!write_level(&fields, &levels->level[i]))
			return false;
	return cbor_encoder_close_container_checked(parent, &fields) ==
	       CborNoError;
}

static bool read_level(CborValue *item,
		       struct fplinux_system_level_state *level)
{
	CborValue fields;
	unsigned int availability;

	if (!enter_array(item, &fields, LEVEL_FIELDS) ||
	    !read_uint(&fields, FPLINUX_SYSTEM_LEVEL_UNAVAILABLE,
		       &availability) ||
	    !read_uint(&fields, UINT16_MAX, &level->minimum) ||
	    !read_uint(&fields, UINT16_MAX, &level->maximum) ||
	    !read_uint(&fields, UINT16_MAX, &level->value) ||
	    !read_bool(&fields, &level->pending))
		return false;
	level->availability = availability;
	return level_valid(level) && leave_array(item, &fields);
}

static bool read_levels(CborValue *item, struct fplinux_system_levels *levels)
{
	CborValue fields;

	if (!enter_array(item, &fields, FPLINUX_SYSTEM_LEVEL_COUNT))
		return false;
	for (size_t i = 0; i < FPLINUX_SYSTEM_LEVEL_COUNT; ++i)
		if (!read_level(&fields, &levels->level[i]))
			return false;
	return leave_array(item, &fields);
}

static enum setting_value_type
setting_value_type(const struct fplinux_ui_setting *setting)
{
	switch (setting->operation) {
	case FPLINUX_UI_SETTING_GET:
	case FPLINUX_UI_SETTING_CANCEL:
	case FPLINUX_UI_SETTING_COMMIT:
	case FPLINUX_UI_SETTING_INVALID:
		return SETTING_NO_VALUE;
	case FPLINUX_UI_SETTING_STEP:
		return SETTING_STEP;
	default:
		break;
	}
	switch (setting->kind) {
	case FPLINUX_UI_SETTING_AUDIO_OUTPUT:
	case FPLINUX_UI_SETTING_AUDIO_OUTPUT_ACTIVE:
		return SETTING_ROUTE;
	case FPLINUX_UI_SETTING_AUDIO_OUTPUTS:
		return SETTING_ROUTES;
	case FPLINUX_UI_SETTING_BLUETOOTH_AUDIO:
		return SETTING_BLUETOOTH_ADDRESS;
	case FPLINUX_UI_SETTING_AUTOSLEEP:
		return SETTING_AUTOSLEEP;
	case FPLINUX_UI_SETTING_AUTOSLEEP_MODES:
		return SETTING_AUTOSLEEP_MODES;
	case FPLINUX_UI_SETTING_SCREEN_OFF:
	case FPLINUX_UI_SETTING_AUTO_LOCK:
		return SETTING_SECONDS;
	case FPLINUX_UI_SETTING_LOCALE:
	case FPLINUX_UI_SETTING_INPUT_LOCALE:
		return SETTING_LOCALE;
	case FPLINUX_UI_SETTING_TIME:
		return SETTING_TIME;
	case FPLINUX_UI_SETTING_THEME:
		return SETTING_THEME;
	case FPLINUX_UI_SETTING_WIFI:
	case FPLINUX_UI_SETTING_BLUETOOTH_RECEIVE:
		return SETTING_ENABLED;
	case FPLINUX_UI_SETTING_MIDI_SOUNDFONT:
		return SETTING_SOUNDFONT;
	default:
		return SETTING_LEVEL;
	}
}

static bool setting_operation_valid(const struct fplinux_ui_setting *setting)
{
	if (setting->kind == FPLINUX_UI_SETTING_UNKNOWN)
		return setting->operation == FPLINUX_UI_SETTING_INVALID;
	if (setting->operation == FPLINUX_UI_SETTING_RESULT ||
	    setting->operation == FPLINUX_UI_SETTING_INVALID)
		return true;
	switch (setting->kind) {
	case FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW:
	case FPLINUX_UI_SETTING_VOLUME_PREVIEW:
	case FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW:
		return setting->operation == FPLINUX_UI_SETTING_PREVIEW ||
		       setting->operation == FPLINUX_UI_SETTING_CANCEL;
	case FPLINUX_UI_SETTING_VOLUME_STEP:
	case FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP:
		return setting->operation == FPLINUX_UI_SETTING_STEP;
	case FPLINUX_UI_SETTING_VOLUME_COMMIT:
	case FPLINUX_UI_SETTING_ALARM_VOLUME_COMMIT:
		return setting->operation == FPLINUX_UI_SETTING_COMMIT;
	case FPLINUX_UI_SETTING_AUDIO_OUTPUTS:
	case FPLINUX_UI_SETTING_AUDIO_OUTPUT_ACTIVE:
	case FPLINUX_UI_SETTING_AUTOSLEEP_MODES:
		return setting->operation == FPLINUX_UI_SETTING_GET;
	default:
		return setting->operation == FPLINUX_UI_SETTING_GET ||
		       setting->operation == FPLINUX_UI_SETTING_SET;
	}
}

static bool setting_shape_valid(enum fplinux_ui_session_message_type type,
				bool applied,
				const struct fplinux_ui_setting *setting)
{
	unsigned int kind = setting->kind;
	bool result = setting->operation == FPLINUX_UI_SETTING_RESULT;

	return kind > FPLINUX_UI_SETTING_NONE &&
	       kind <= FPLINUX_UI_SETTING_UNKNOWN &&
	       setting_operation_valid(setting) && (!applied || result) &&
	       (type == FPLINUX_UI_SESSION_ERROR || !result || applied);
}

static bool storage_valid(enum fplinux_storage_state state, int error,
			  bool applied)
{
	if ((unsigned int)state > FPLINUX_STORAGE_DURABLE || error < 0)
		return false;
	if (state == FPLINUX_STORAGE_DURABLE)
		return applied && !error;
	if (state == FPLINUX_STORAGE_PUBLISHED_UNSYNCED)
		return applied && error;
	return true;
}

static bool generic_error_valid(enum fplinux_ui_session_message_type type,
				bool applied, const char *name)
{
	static const char *const setting_names[] = {
		"brightness",
		"brightness_preview",
		"volume",
		"volume_preview",
		"volume_step",
		"volume_commit",
		"media_volume_step",
		"alarm_volume",
		"alarm_volume_preview",
		"alarm_volume_commit",
		"audio_output",
		"audio_outputs",
		"audio_output_active",
		"screen_off_seconds",
		"auto_lock_seconds",
		"locale",
		"input_locale",
		"time",
		"theme",
		"wifi",
		"midi_soundfont",
		"bluetooth_audio",
		"bluetooth_receive",
		"autosleep",
		"autosleep_modes",
	};

	if (type != FPLINUX_UI_SESSION_ERROR || applied ||
	    strnlen(name, FPLINUX_UI_SESSION_NAME_BYTES) ==
		    FPLINUX_UI_SESSION_NAME_BYTES)
		return false;
	for (size_t i = 0; i < sizeof(setting_names) / sizeof(setting_names[0]);
	     ++i)
		if (!strcmp(name, setting_names[i]))
			return false;
	return true;
}

static bool time_shape_valid(const struct fplinux_ui_setting_time *time)
{
	return time->year >= 0 && time->year <= 9999 && time->month >= 0 &&
	       time->month <= 99 && time->day >= 0 && time->day <= 99 &&
	       time->hour >= 0 && time->hour <= 99 && time->minute >= 0 &&
	       time->minute <= 99 && time->second >= 0 && time->second <= 99;
}

static bool write_time(CborEncoder *parent,
		       const struct fplinux_ui_setting_time *time)
{
	CborEncoder fields;

	return time_shape_valid(time) &&
	       cbor_encoder_create_array(parent, &fields, TIME_FIELDS) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, time->year) == CborNoError &&
	       cbor_encode_uint(&fields, time->month) == CborNoError &&
	       cbor_encode_uint(&fields, time->day) == CborNoError &&
	       cbor_encode_uint(&fields, time->hour) == CborNoError &&
	       cbor_encode_uint(&fields, time->minute) == CborNoError &&
	       cbor_encode_uint(&fields, time->second) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool read_time(CborValue *item, struct fplinux_ui_setting_time *time)
{
	CborValue fields;

	return enter_array(item, &fields, TIME_FIELDS) &&
	       read_int(&fields, &time->year) &&
	       read_int(&fields, &time->month) &&
	       read_int(&fields, &time->day) &&
	       read_int(&fields, &time->hour) &&
	       read_int(&fields, &time->minute) &&
	       read_int(&fields, &time->second) && time_shape_valid(time) &&
	       leave_array(item, &fields);
}

static bool routes_valid(unsigned int routes)
{
	const unsigned int mask =
		FPLINUX_UI_AUDIO_OUTPUT(FPLINUX_AUDIO_ROUTE_AUTO) |
		FPLINUX_UI_AUDIO_OUTPUT(FPLINUX_AUDIO_ROUTE_SPEAKER) |
		FPLINUX_UI_AUDIO_OUTPUT(FPLINUX_AUDIO_ROUTE_HEADPHONES) |
		FPLINUX_UI_AUDIO_OUTPUT(FPLINUX_AUDIO_ROUTE_BLUETOOTH);

	return (routes & FPLINUX_UI_AUDIO_OUTPUT(FPLINUX_AUDIO_ROUTE_AUTO)) &&
	       !(routes & ~mask);
}

static bool bluetooth_address_valid(const struct fplinux_ui_setting *setting)
{
	const char *address = setting->value.bluetooth_address;

	return fplinux_audio_bluetooth_address_valid(address) ||
	       (setting->operation == FPLINUX_UI_SETTING_RESULT && !address[0]);
}

static bool write_setting_value(CborEncoder *item,
				const struct fplinux_ui_setting *setting)
{
	const union fplinux_ui_setting_value *value = &setting->value;

	switch (setting_value_type(setting)) {
	case SETTING_NO_VALUE:
		return cbor_encode_null(item) == CborNoError;
	case SETTING_LEVEL:
		return cbor_encode_int(item, value->level) == CborNoError;
	case SETTING_STEP:
		return (value->step == -1 || value->step == 1) &&
		       cbor_encode_int(item, value->step) == CborNoError;
	case SETTING_SECONDS:
		return cbor_encode_int(item, value->seconds) == CborNoError;
	case SETTING_ROUTE:
		return (unsigned int)value->route <=
			       FPLINUX_AUDIO_ROUTE_BLUETOOTH &&
		       cbor_encode_uint(item, value->route) == CborNoError;
	case SETTING_ROUTES:
		return routes_valid(value->routes) &&
		       cbor_encode_uint(item, value->routes) == CborNoError;
	case SETTING_AUTOSLEEP:
		return (unsigned int)value->autosleep <
			       FPLINUX_UI_AUTOSLEEP_COUNT &&
		       cbor_encode_uint(item, value->autosleep) == CborNoError;
	case SETTING_AUTOSLEEP_MODES:
		return !(value->autosleep_modes & ~6U) &&
		       cbor_encode_uint(item, value->autosleep_modes) ==
			       CborNoError;
	case SETTING_LOCALE:
		return value->locale[0] &&
		       write_text(item, value->locale, sizeof(value->locale));
	case SETTING_TIME:
		return write_time(item, &value->time);
	case SETTING_THEME:
		return (unsigned int)value->theme <=
			       FPLINUX_UI_SESSION_THEME_DARK &&
		       cbor_encode_uint(item, value->theme) == CborNoError;
	case SETTING_ENABLED:
		return cbor_encode_boolean(item, value->enabled) == CborNoError;
	case SETTING_SOUNDFONT:
		return value->soundfont[0] &&
		       write_text(item, value->soundfont,
				  sizeof(value->soundfont));
	case SETTING_BLUETOOTH_ADDRESS:
		return bluetooth_address_valid(setting) &&
		       write_text(item, value->bluetooth_address,
				  sizeof(value->bluetooth_address));
	}
	return false;
}

static bool read_setting_value(CborValue *item,
			       struct fplinux_ui_setting *setting)
{
	union fplinux_ui_setting_value *value = &setting->value;
	unsigned int choice;

	switch (setting_value_type(setting)) {
	case SETTING_NO_VALUE:
		return cbor_value_is_null(item) &&
		       cbor_value_advance_fixed(item) == CborNoError;
	case SETTING_LEVEL:
		return read_int(item, &value->level);
	case SETTING_STEP:
		return read_int(item, &value->step) &&
		       (value->step == -1 || value->step == 1);
	case SETTING_SECONDS:
		return read_int(item, &value->seconds);
	case SETTING_ROUTE:
		if (!read_uint(item, FPLINUX_AUDIO_ROUTE_BLUETOOTH, &choice))
			return false;
		value->route = choice;
		return true;
	case SETTING_ROUTES:
		return read_uint(item, UINT32_MAX, &value->routes) &&
		       routes_valid(value->routes);
	case SETTING_AUTOSLEEP:
		if (!read_uint(item, FPLINUX_UI_AUTOSLEEP_COUNT - 1, &choice))
			return false;
		value->autosleep = choice;
		return true;
	case SETTING_AUTOSLEEP_MODES:
		return read_uint(item, 6, &value->autosleep_modes) &&
		       !(value->autosleep_modes & ~6U);
	case SETTING_LOCALE:
		return read_text(item, value->locale, sizeof(value->locale)) &&
		       value->locale[0];
	case SETTING_TIME:
		return read_time(item, &value->time);
	case SETTING_THEME:
		if (!read_uint(item, FPLINUX_UI_SESSION_THEME_DARK, &choice))
			return false;
		value->theme = choice;
		return true;
	case SETTING_ENABLED:
		return read_bool(item, &value->enabled);
	case SETTING_SOUNDFONT:
		return read_text(item, value->soundfont,
				 sizeof(value->soundfont)) &&
		       value->soundfont[0];
	case SETTING_BLUETOOTH_ADDRESS:
		return read_text(item, value->bluetooth_address,
				 sizeof(value->bluetooth_address)) &&
		       bluetooth_address_valid(setting);
	}
	return false;
}

static bool write_reply_detail(CborEncoder *parent,
			       const struct fplinux_ui_session_message *message)
{
	const struct fplinux_ui_setting *setting = &message->setting;
	bool unknown = setting->kind == FPLINUX_UI_SETTING_UNKNOWN;
	CborEncoder fields;

	if (setting->kind == FPLINUX_UI_SETTING_NONE)
		return generic_error_valid(message->type, message->applied,
					   message->name) &&
		       cbor_encoder_create_array(parent, &fields,
						 GENERIC_ERROR_FIELDS) ==
			       CborNoError &&
		       write_text(&fields, message->name,
				  sizeof(message->name)) &&
		       write_text(&fields, message->value,
				  sizeof(message->value)) &&
		       cbor_encoder_close_container_checked(parent, &fields) ==
			       CborNoError;
	return setting_shape_valid(message->type, message->applied, setting) &&
	       (unknown || !message->name[0]) && !message->value[0] &&
	       cbor_encoder_create_array(parent, &fields,
					 TYPED_SETTING_FIELDS) == CborNoError &&
	       cbor_encode_uint(&fields, setting->kind) == CborNoError &&
	       cbor_encode_uint(&fields, setting->operation) == CborNoError &&
	       (unknown ? write_text(&fields, message->name,
				     sizeof(message->name)) :
			  write_setting_value(&fields, setting)) &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool read_typed_detail(CborValue *fields,
			      enum fplinux_ui_session_message_type type,
			      struct settings_reply *reply)
{
	unsigned int kind, operation;

	if (!read_uint(fields, FPLINUX_UI_SETTING_UNKNOWN, &kind) ||
	    !read_uint(fields, FPLINUX_UI_SETTING_INVALID, &operation))
		return false;
	reply->setting.kind = kind;
	reply->setting.operation = operation;
	if (!setting_shape_valid(type, reply->applied, &reply->setting))
		return false;
	if (kind == FPLINUX_UI_SETTING_UNKNOWN)
		return read_text(fields, reply->name, sizeof(reply->name));
	return read_setting_value(fields, &reply->setting);
}

static bool read_reply_detail(CborValue *item,
			      enum fplinux_ui_session_message_type type,
			      struct settings_reply *reply)
{
	CborValue fields;

	if (enter_array(item, &fields, GENERIC_ERROR_FIELDS))
		return read_text(&fields, reply->name, sizeof(reply->name)) &&
		       read_text(&fields, reply->value, sizeof(reply->value)) &&
		       generic_error_valid(type, reply->applied, reply->name) &&
		       leave_array(item, &fields);
	return enter_array(item, &fields, TYPED_SETTING_FIELDS) &&
	       read_typed_detail(&fields, type, reply) &&
	       leave_array(item, &fields);
}

static bool write_storage(CborEncoder *parent,
			  const struct fplinux_ui_session_message *message)
{
	CborEncoder fields;

	return storage_valid(message->storage_state, message->storage_error,
			     message->applied) &&
	       cbor_encoder_create_array(parent, &fields, STORAGE_FIELDS) ==
		       CborNoError &&
	       cbor_encode_boolean(&fields, message->applied) == CborNoError &&
	       cbor_encode_uint(&fields, message->storage_state) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, message->storage_error) ==
		       CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool read_storage(CborValue *item, struct settings_reply *reply)
{
	CborValue fields;
	unsigned int state, error;

	if (!enter_array(item, &fields, STORAGE_FIELDS) ||
	    !read_bool(&fields, &reply->applied) ||
	    !read_uint(&fields, FPLINUX_STORAGE_DURABLE, &state) ||
	    !read_uint(&fields, INT32_MAX, &error) ||
	    !storage_valid(state, (int)error, reply->applied) ||
	    !leave_array(item, &fields))
		return false;
	reply->storage.state = state;
	reply->storage.error = (int)error;
	return true;
}

static bool write_reply(CborEncoder *parent,
			const struct fplinux_ui_session_message *message)
{
	CborEncoder fields;

	return cbor_encoder_create_array(parent, &fields, REPLY_FIELDS) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, message->serial) == CborNoError &&
	       write_text(&fields, message->reason, sizeof(message->reason)) &&
	       write_storage(&fields, message) &&
	       write_reply_detail(&fields, message) &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool read_reply(CborValue *item,
		       struct fplinux_ui_session_message *message)
{
	struct settings_reply reply = { 0 };
	CborValue fields;
	unsigned int serial;

	if (!enter_array(item, &fields, REPLY_FIELDS) ||
	    !read_uint(&fields, UINT32_MAX, &serial) ||
	    !read_text(&fields, reply.reason, sizeof(reply.reason)) ||
	    !read_storage(&fields, &reply) ||
	    !read_reply_detail(&fields, message->type, &reply) ||
	    !leave_array(item, &fields))
		return false;
	message->serial = serial;
	message->applied = reply.applied;
	message->storage_state = reply.storage.state;
	message->storage_error = reply.storage.error;
	message->setting = reply.setting;
	memcpy(message->reason, reply.reason, sizeof(reply.reason));
	memcpy(message->name, reply.name, sizeof(reply.name));
	memcpy(message->value, reply.value, sizeof(reply.value));
	return true;
}

static bool decode_config(CborValue *item,
			  struct fplinux_ui_session_message *message)
{
	struct session_config config = { 0 };

	if (!read_config(item, &config))
		return false;
	message->mode = config.mode;
	message->theme = config.theme;
	message->screen_width = config.screen_width;
	message->screen_height = config.screen_height;
	message->audio = config.audio;
	message->background_audio = config.background_audio;
	message->vibration = config.vibration;
	message->standby = config.standby;
	message->audio_available = config.audio_available;
	message->light_effects = config.light_effects;
	memcpy(message->app_id, config.app_id, sizeof(config.app_id));
	memcpy(message->selected_id, config.selected_id,
	       sizeof(config.selected_id));
	memcpy(message->title, config.title, sizeof(config.title));
	memcpy(message->locale, config.locale, sizeof(config.locale));
	memcpy(message->input_locale, config.input_locale,
	       sizeof(config.input_locale));
	return true;
}

bool fplinux_ui_session_settings_encode(
	CborEncoder *parent, const struct fplinux_ui_session_message *message)
{
	switch (message->type) {
	case FPLINUX_UI_SESSION_CONFIG:
		return write_config(parent, message);
	case FPLINUX_UI_SESSION_ERROR:
	case FPLINUX_UI_SESSION_SETTING:
		return write_reply(parent, message);
	case FPLINUX_UI_SESSION_SYSTEM_LEVELS:
		return write_levels(parent, &message->system_levels);
	default:
		return false;
	}
}

bool fplinux_ui_session_settings_decode(
	CborValue *item, struct fplinux_ui_session_message *message)
{
	struct fplinux_system_levels levels = { 0 };

	switch (message->type) {
	case FPLINUX_UI_SESSION_CONFIG:
		return decode_config(item, message);
	case FPLINUX_UI_SESSION_ERROR:
	case FPLINUX_UI_SESSION_SETTING:
		return read_reply(item, message);
	case FPLINUX_UI_SESSION_SYSTEM_LEVELS:
		if (!read_levels(item, &levels))
			return false;
		message->system_levels = levels;
		return true;
	default:
		return false;
	}
}
