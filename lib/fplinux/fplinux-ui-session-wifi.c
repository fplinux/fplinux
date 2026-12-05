/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _GNU_SOURCE
#include "fplinux-ui-session-wifi.h"

#include <string.h>
#include <tinycbor/cbor.h>

#include "fplinux-utf8.h"

enum {
	WIFI_REQUEST_FIELDS = 8,
	WIFI_STATE_FIELDS = 10,
	WIFI_RESULT_FIELDS = 2,
	WIFI_STATUS_FIELDS = 4,
	WIFI_NETWORK_FIELDS = 4,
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

static bool read_uint(CborValue *item, uint32_t maximum, uint32_t *value)
{
	uint64_t integer;

	if (!cbor_value_is_unsigned_integer(item) ||
	    cbor_value_get_uint64(item, &integer) != CborNoError ||
	    integer > maximum || cbor_value_advance_fixed(item) != CborNoError)
		return false;
	*value = (uint32_t)integer;
	return true;
}

static bool read_bool(CborValue *item, bool *value)
{
	return cbor_value_is_boolean(item) &&
	       cbor_value_get_boolean(item, value) == CborNoError &&
	       cbor_value_advance_fixed(item) == CborNoError;
}

static bool read_string(CborValue *item, CborType type, char *text,
			size_t capacity)
{
	size_t length, copied = capacity;
	CborError error;
	CborValue next;

	if (cbor_value_get_type(item) != type ||
	    cbor_value_get_string_length(item, &length) != CborNoError ||
	    length >= capacity)
		return false;
	if (type == CborByteStringType)
		error = cbor_value_copy_byte_string(item, (uint8_t *)text,
						    &copied, &next);
	else
		error = cbor_value_copy_text_string(item, text, &copied, &next);
	if (error != CborNoError || copied != length || memchr(text, 0, length))
		return false;
	text[length] = '\0';
	*item = next;
	return true;
}

static bool wifi_text_valid(const char *text, size_t capacity)
{
	const unsigned char *cursor = (const unsigned char *)text;
	size_t length = strnlen(text, capacity);
	const unsigned char *end = cursor + length;
	uint32_t scalar;

	if (length == capacity)
		return false;
	while (cursor != end)
		if (!fplinux_utf8_next(&cursor, end, &scalar) ||
		    scalar < 0x20 || scalar == 0x7f)
			return false;
	return true;
}

static bool wifi_request_valid(const struct fplinux_ui_wifi_request *request)
{
	if (!wifi_text_valid(request->ssid, sizeof(request->ssid)) ||
	    !wifi_text_valid(request->key, sizeof(request->key)) ||
	    (unsigned int)request->security > FPLINUX_UI_WIFI_WPA2 ||
	    (request->action != FPLINUX_UI_WIFI_CONNECT_HIDDEN &&
	     request->ssid[0]) ||
	    (request->action != FPLINUX_UI_WIFI_CONNECT_HIDDEN &&
	     request->action != FPLINUX_UI_WIFI_CONNECT &&
	     request->action != FPLINUX_UI_WIFI_CONNECT_SAVED &&
	     (request->key[0] || request->save)))
		return false;
	switch (request->action) {
	case FPLINUX_UI_WIFI_CONNECT_HIDDEN:
		return !request->target && request->ssid[0];
	case FPLINUX_UI_WIFI_CONNECT:
	case FPLINUX_UI_WIFI_CONNECT_SAVED:
	case FPLINUX_UI_WIFI_CANCEL:
	case FPLINUX_UI_WIFI_FORGET:
		return request->target != 0;
	case FPLINUX_UI_WIFI_SET_POWER:
	case FPLINUX_UI_WIFI_SCAN:
	case FPLINUX_UI_WIFI_DISCONNECT:
	case FPLINUX_UI_WIFI_RETRY_ADDRESS:
		return !request->target;
	}
	return false;
}

bool fplinux_ui_session_wifi_request_encode(
	CborEncoder *parent, uint32_t serial,
	const struct fplinux_ui_wifi_request *request)
{
	CborEncoder fields;

	return serial && wifi_request_valid(request) &&
	       cbor_encoder_create_array(parent, &fields,
					 WIFI_REQUEST_FIELDS) == CborNoError &&
	       cbor_encode_uint(&fields, serial) == CborNoError &&
	       cbor_encode_uint(&fields, request->action) == CborNoError &&
	       cbor_encode_uint(&fields, request->target) == CborNoError &&
	       cbor_encode_boolean(&fields, request->enabled) == CborNoError &&
	       cbor_encode_boolean(&fields, request->save) == CborNoError &&
	       cbor_encode_uint(&fields, request->security) == CborNoError &&
	       cbor_encode_byte_string(&fields, (const uint8_t *)request->ssid,
				       strlen(request->ssid)) == CborNoError &&
	       cbor_encode_text_stringz(&fields, request->key) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

bool fplinux_ui_session_wifi_request_decode(
	CborValue *item, uint32_t *serial,
	struct fplinux_ui_wifi_request *request)
{
	struct fplinux_ui_wifi_request value = { 0 };
	CborValue fields;
	uint32_t correlation, action, security;
	bool decoded = false;

	if (!enter_array(item, &fields, WIFI_REQUEST_FIELDS) ||
	    !read_uint(&fields, UINT32_MAX, &correlation) || !correlation ||
	    !read_uint(&fields, FPLINUX_UI_WIFI_FORGET, &action) ||
	    !read_uint(&fields, UINT32_MAX, &value.target) ||
	    !read_bool(&fields, &value.enabled) ||
	    !read_bool(&fields, &value.save) ||
	    !read_uint(&fields, FPLINUX_UI_WIFI_WPA2, &security) ||
	    !read_string(&fields, CborByteStringType, value.ssid,
			 sizeof(value.ssid)) ||
	    !read_string(&fields, CborTextStringType, value.key,
			 sizeof(value.key)))
		goto clear;
	value.action = action;
	value.security = security;
	if (wifi_request_valid(&value) && leave_array(item, &fields)) {
		*serial = correlation;
		*request = value;
		decoded = true;
	}
clear:
	explicit_bzero(value.key, sizeof(value.key));
	return decoded;
}

static bool wifi_network_valid(const struct fplinux_ui_wifi_network *network)
{
	return network->id && network->name[0] &&
	       wifi_text_valid(network->name, sizeof(network->name)) &&
	       (unsigned int)network->security <= FPLINUX_UI_WIFI_UNSUPPORTED;
}

static bool wifi_rows_valid(const struct fplinux_ui_wifi_network *rows,
			    size_t count, bool saved)
{
	if (count > FPLINUX_UI_WIFI_ROW_COUNT)
		return false;
	for (size_t i = 0; i < count; ++i) {
		if (!wifi_network_valid(&rows[i]) ||
		    (saved && rows[i].profile_id != rows[i].id))
			return false;
		for (size_t j = 0; j < i; ++j)
			if (rows[i].id == rows[j].id)
				return false;
	}
	return true;
}

static bool wifi_state_valid(const struct fplinux_ui_wifi_state *state)
{
	return (unsigned int)state->power <= FPLINUX_UI_WIFI_STOPPING &&
	       (unsigned int)state->scan <= FPLINUX_UI_WIFI_SCAN_FAILED &&
	       (unsigned int)state->link <= FPLINUX_UI_WIFI_NO_ADDRESS &&
	       (state->link == FPLINUX_UI_WIFI_DISCONNECTED ||
		(state->power == FPLINUX_UI_WIFI_ON &&
		 wifi_network_valid(&state->current))) &&
	       (state->link != FPLINUX_UI_WIFI_CONNECTED ||
		state->address[0]) &&
	       wifi_text_valid(state->address, sizeof(state->address)) &&
	       wifi_rows_valid(state->available, state->available_count,
			       false) &&
	       wifi_rows_valid(state->saved, state->saved_count, true);
}

static bool write_network(CborEncoder *parent,
			  const struct fplinux_ui_wifi_network *network)
{
	CborEncoder fields;

	return cbor_encoder_create_array(parent, &fields,
					 WIFI_NETWORK_FIELDS) == CborNoError &&
	       cbor_encode_uint(&fields, network->id) == CborNoError &&
	       cbor_encode_uint(&fields, network->profile_id) == CborNoError &&
	       cbor_encode_uint(&fields, network->security) == CborNoError &&
	       cbor_encode_text_stringz(&fields, network->name) ==
		       CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool read_network(CborValue *item,
			 struct fplinux_ui_wifi_network *network)
{
	CborValue fields;
	uint32_t security;

	if (!enter_array(item, &fields, WIFI_NETWORK_FIELDS) ||
	    !read_uint(&fields, UINT32_MAX, &network->id) ||
	    !read_uint(&fields, UINT32_MAX, &network->profile_id) ||
	    !read_uint(&fields, FPLINUX_UI_WIFI_UNSUPPORTED, &security) ||
	    !read_string(&fields, CborTextStringType, network->name,
			 sizeof(network->name)) ||
	    !leave_array(item, &fields))
		return false;
	network->security = security;
	return true;
}

static bool write_rows(CborEncoder *parent,
		       const struct fplinux_ui_wifi_network *rows, size_t count)
{
	CborEncoder array;

	if (cbor_encoder_create_array(parent, &array, count) != CborNoError)
		return false;
	for (size_t i = 0; i < count; ++i)
		if (!write_network(&array, &rows[i]))
			return false;
	return cbor_encoder_close_container_checked(parent, &array) ==
	       CborNoError;
}

static bool read_rows(CborValue *item, struct fplinux_ui_wifi_network *rows,
		      size_t *count)
{
	CborValue array;

	if (!cbor_value_is_array(item) ||
	    cbor_value_get_array_length(item, count) != CborNoError ||
	    *count > FPLINUX_UI_WIFI_ROW_COUNT ||
	    cbor_value_enter_container(item, &array) != CborNoError)
		return false;
	for (size_t i = 0; i < *count; ++i)
		if (!read_network(&array, &rows[i]))
			return false;
	return leave_array(item, &array);
}

bool fplinux_ui_session_wifi_state_encode(
	CborEncoder *parent, const struct fplinux_ui_wifi_state *state)
{
	CborEncoder fields;

	return wifi_state_valid(state) &&
	       cbor_encoder_create_array(parent, &fields, WIFI_STATE_FIELDS) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, state->power) == CborNoError &&
	       cbor_encode_uint(&fields, state->scan) == CborNoError &&
	       cbor_encode_uint(&fields, state->link) == CborNoError &&
	       cbor_encode_boolean(&fields, state->open_supported) ==
		       CborNoError &&
	       cbor_encode_boolean(&fields, state->power_timed_out) ==
		       CborNoError &&
	       cbor_encode_boolean(&fields, state->saved_profiles_error) ==
		       CborNoError &&
	       (state->link == FPLINUX_UI_WIFI_DISCONNECTED ?
			cbor_encode_null(&fields) == CborNoError :
			write_network(&fields, &state->current)) &&
	       cbor_encode_text_stringz(&fields, state->address) ==
		       CborNoError &&
	       write_rows(&fields, state->available, state->available_count) &&
	       write_rows(&fields, state->saved, state->saved_count) &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

bool fplinux_ui_session_wifi_state_decode(CborValue *item,
					  struct fplinux_ui_wifi_state *state)
{
	struct fplinux_ui_wifi_state value = { 0 };
	CborValue fields;
	uint32_t power, scan, link;

	if (!enter_array(item, &fields, WIFI_STATE_FIELDS) ||
	    !read_uint(&fields, FPLINUX_UI_WIFI_STOPPING, &power) ||
	    !read_uint(&fields, FPLINUX_UI_WIFI_SCAN_FAILED, &scan) ||
	    !read_uint(&fields, FPLINUX_UI_WIFI_NO_ADDRESS, &link) ||
	    !read_bool(&fields, &value.open_supported) ||
	    !read_bool(&fields, &value.power_timed_out) ||
	    !read_bool(&fields, &value.saved_profiles_error))
		return false;
	value.power = power;
	value.scan = scan;
	value.link = link;
	if (value.link == FPLINUX_UI_WIFI_DISCONNECTED) {
		if (!cbor_value_is_null(&fields) ||
		    cbor_value_advance_fixed(&fields) != CborNoError)
			return false;
	} else if (!read_network(&fields, &value.current)) {
		return false;
	}
	if (!read_string(&fields, CborTextStringType, value.address,
			 sizeof(value.address)) ||
	    !read_rows(&fields, value.available, &value.available_count) ||
	    !read_rows(&fields, value.saved, &value.saved_count) ||
	    !wifi_state_valid(&value) || !leave_array(item, &fields))
		return false;
	*state = value;
	return true;
}

bool fplinux_ui_session_wifi_result_encode(CborEncoder *parent, uint32_t serial,
					   enum fplinux_ui_wifi_result result)
{
	CborEncoder fields;

	return serial &&
	       (unsigned int)result <= FPLINUX_UI_WIFI_POWER_TIMEOUT &&
	       cbor_encoder_create_array(parent, &fields, WIFI_RESULT_FIELDS) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, serial) == CborNoError &&
	       cbor_encode_uint(&fields, result) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

bool fplinux_ui_session_wifi_result_decode(CborValue *item, uint32_t *serial,
					   enum fplinux_ui_wifi_result *result)
{
	CborValue fields;
	uint32_t correlation, code;

	if (!enter_array(item, &fields, WIFI_RESULT_FIELDS) ||
	    !read_uint(&fields, UINT32_MAX, &correlation) || !correlation ||
	    !read_uint(&fields, FPLINUX_UI_WIFI_POWER_TIMEOUT, &code) ||
	    !leave_array(item, &fields))
		return false;
	*serial = correlation;
	*result = code;
	return true;
}

static bool wifi_status_valid(const struct fplinux_ui_wifi_status *status)
{
	return (unsigned int)status->power <= FPLINUX_UI_WIFI_STOPPING &&
	       (unsigned int)status->link <= FPLINUX_UI_WIFI_NO_ADDRESS &&
	       wifi_text_valid(status->name, sizeof(status->name)) &&
	       (status->link == FPLINUX_UI_WIFI_DISCONNECTED ?
			!status->name[0] :
			status->power == FPLINUX_UI_WIFI_ON && status->name[0]);
}

bool fplinux_ui_session_wifi_status_encode(
	CborEncoder *parent, const struct fplinux_ui_wifi_status *status)
{
	CborEncoder fields;

	return wifi_status_valid(status) &&
	       cbor_encoder_create_array(parent, &fields, WIFI_STATUS_FIELDS) ==
		       CborNoError &&
	       cbor_encode_uint(&fields, status->power) == CborNoError &&
	       cbor_encode_uint(&fields, status->link) == CborNoError &&
	       cbor_encode_boolean(&fields, status->power_timed_out) ==
		       CborNoError &&
	       cbor_encode_text_stringz(&fields, status->name) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

bool fplinux_ui_session_wifi_status_decode(
	CborValue *item, struct fplinux_ui_wifi_status *status)
{
	struct fplinux_ui_wifi_status value = { 0 };
	CborValue fields;
	uint32_t power, link;

	if (!enter_array(item, &fields, WIFI_STATUS_FIELDS) ||
	    !read_uint(&fields, FPLINUX_UI_WIFI_STOPPING, &power) ||
	    !read_uint(&fields, FPLINUX_UI_WIFI_NO_ADDRESS, &link) ||
	    !read_bool(&fields, &value.power_timed_out) ||
	    !read_string(&fields, CborTextStringType, value.name,
			 sizeof(value.name)))
		return false;
	value.power = power;
	value.link = link;
	if (!wifi_status_valid(&value) || !leave_array(item, &fields))
		return false;
	*status = value;
	return true;
}
