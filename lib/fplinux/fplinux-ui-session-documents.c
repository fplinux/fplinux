/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _POSIX_C_SOURCE 200809L
#include "fplinux-ui-session-documents.h"

#include <limits.h>
#include <string.h>
#include <tinycbor/cbor.h>

#include "fplinux-utf8.h"

static bool array_count(const CborValue *item, size_t *count)
{
	return cbor_value_is_array(item) &&
	       cbor_value_get_array_length(item, count) == CborNoError;
}

static bool enter_array(const CborValue *item, CborValue *fields, size_t count)
{
	size_t length;

	return array_count(item, &length) && length == count &&
	       cbor_value_enter_container(item, fields) == CborNoError;
}

static bool leave_array(CborValue *item, const CborValue *fields)
{
	CborValue next = *item;

	if (!cbor_value_at_end(fields) ||
	    cbor_value_leave_container(&next, fields) != CborNoError)
		return false;
	*item = next;
	return true;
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

static bool read_text(CborValue *item, char *text, size_t capacity)
{
	size_t length, copied = capacity;
	CborValue next;

	if (!cbor_value_is_text_string(item) ||
	    cbor_value_get_string_length(item, &length) != CborNoError ||
	    length >= capacity ||
	    cbor_value_copy_text_string(item, text, &copied, &next) !=
		    CborNoError ||
	    copied != length || memchr(text, 0, length))
		return false;
	text[length] = '\0';
	*item = next;
	return true;
}

static bool read_path(CborValue *item, const uint8_t **bytes, size_t *length,
		      size_t capacity)
{
	return cbor_value_is_byte_string(item) &&
	       cbor_value_is_length_known(item) &&
	       cbor_value_begin_string_iteration(item) == CborNoError &&
	       cbor_value_get_byte_string_chunk(item, bytes, length, item) ==
		       CborNoError &&
	       cbor_value_finish_string_iteration(item) == CborNoError &&
	       *length < capacity && !memchr(*bytes, 0, *length);
}

static bool text_valid(const char *text, size_t capacity)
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

static bool app_id_valid(const char *id)
{
	static const char alphabet[] =
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-";
	size_t length = strnlen(id, FPLINUX_UI_SESSION_ID_BYTES);

	return length && length < FPLINUX_UI_SESSION_ID_BYTES &&
	       strspn(id, alphabet) == length;
}

static bool document_path_valid(const char *path, size_t length)
{
	const unsigned char *cursor = (const unsigned char *)path;
	const unsigned char *end = cursor + length;
	uint32_t scalar;

	if (!length || path[0] != '/')
		return false;
	while (cursor != end)
		if (!fplinux_utf8_next(&cursor, end, &scalar))
			return false;
	return true;
}

bool fplinux_ui_session_document_path_encode(CborEncoder *parent,
					     uint32_t serial, uint32_t origin,
					     const char *path)
{
	CborEncoder fields;
	size_t length;

	if (!serial || !path || path[0] != '/')
		return false;
	length = strnlen(path, FPLINUX_UI_SESSION_PATH_BYTES);
	return length < FPLINUX_UI_SESSION_PATH_BYTES &&
	       document_path_valid(path, length) &&
	       cbor_encoder_create_array(parent, &fields, 3) == CborNoError &&
	       cbor_encode_uint(&fields, serial) == CborNoError &&
	       cbor_encode_byte_string(&fields, (const uint8_t *)path,
				       length) == CborNoError &&
	       cbor_encode_uint(&fields, origin) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

bool fplinux_ui_session_document_path_decode(
	CborValue *item, uint32_t *serial, uint32_t *origin,
	char path[FPLINUX_UI_SESSION_PATH_BYTES])
{
	const uint8_t *bytes;
	size_t length;
	CborValue fields;
	uint32_t request_id, decoded_origin;

	if (!enter_array(item, &fields, 3) ||
	    !read_uint(&fields, UINT32_MAX, &request_id) || !request_id ||
	    !read_path(&fields, &bytes, &length,
		       FPLINUX_UI_SESSION_PATH_BYTES) ||
	    !document_path_valid((const char *)bytes, length) ||
	    !read_uint(&fields, UINT32_MAX, &decoded_origin) ||
	    !leave_array(item, &fields))
		return false;
	*serial = request_id;
	*origin = decoded_origin;
	memcpy(path, bytes, length);
	path[length] = '\0';
	return true;
}

static bool
choice_valid(const struct fplinux_ui_session_document_choice *choice)
{
	return app_id_valid(choice->app_id) && choice->title[0] &&
	       text_valid(choice->title, sizeof(choice->title)) &&
	       text_valid(choice->icon, sizeof(choice->icon));
}

static bool
encode_choice(CborEncoder *parent,
	      const struct fplinux_ui_session_document_choice *choice)
{
	CborEncoder fields;

	return choice_valid(choice) &&
	       cbor_encoder_create_array(parent, &fields, 3) == CborNoError &&
	       cbor_encode_text_stringz(&fields, choice->app_id) ==
		       CborNoError &&
	       cbor_encode_text_stringz(&fields, choice->title) ==
		       CborNoError &&
	       cbor_encode_text_stringz(&fields, choice->icon) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool decode_choice(CborValue *item,
			  struct fplinux_ui_session_document_choice *choice)
{
	CborValue fields;

	return enter_array(item, &fields, 3) &&
	       read_text(&fields, choice->app_id, sizeof(choice->app_id)) &&
	       read_text(&fields, choice->title, sizeof(choice->title)) &&
	       read_text(&fields, choice->icon, sizeof(choice->icon)) &&
	       choice_valid(choice) && leave_array(item, &fields);
}

bool fplinux_ui_session_document_choices_encode(
	CborEncoder *parent,
	const struct fplinux_ui_session_document_choices *choices)
{
	CborEncoder fields, rows;

	if (!choices->request_id || !choices->count ||
	    choices->count > FPLINUX_UI_SESSION_DOCUMENT_CHOICE_MAX ||
	    cbor_encoder_create_array(parent, &fields, 2) != CborNoError ||
	    cbor_encode_uint(&fields, choices->request_id) != CborNoError ||
	    cbor_encoder_create_array(&fields, &rows, choices->count) !=
		    CborNoError)
		return false;
	for (size_t i = 0; i < choices->count; ++i)
		if (!encode_choice(&rows, &choices->choices[i]))
			return false;
	return cbor_encoder_close_container_checked(&fields, &rows) ==
		       CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

bool fplinux_ui_session_document_choices_decode(
	CborValue *item, struct fplinux_ui_session_document_choices *choices)
{
	struct fplinux_ui_session_document_choices value = { 0 };
	CborValue fields, rows;

	if (!enter_array(item, &fields, 2) ||
	    !read_uint(&fields, UINT32_MAX, &value.request_id) ||
	    !value.request_id || !array_count(&fields, &value.count) ||
	    !value.count ||
	    value.count > FPLINUX_UI_SESSION_DOCUMENT_CHOICE_MAX ||
	    cbor_value_enter_container(&fields, &rows) != CborNoError)
		return false;
	for (size_t i = 0; i < value.count; ++i)
		if (!decode_choice(&rows, &value.choices[i]))
			return false;
	if (!leave_array(&fields, &rows) || !leave_array(item, &fields))
		return false;
	*choices = value;
	return true;
}

bool fplinux_ui_session_document_choice_encode(CborEncoder *parent,
					       uint32_t serial,
					       const char *app_id)
{
	CborEncoder fields;

	return serial && app_id && (!app_id[0] || app_id_valid(app_id)) &&
	       cbor_encoder_create_array(parent, &fields, 2) == CborNoError &&
	       cbor_encode_uint(&fields, serial) == CborNoError &&
	       cbor_encode_text_stringz(&fields, app_id) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

bool fplinux_ui_session_document_choice_decode(
	CborValue *item, uint32_t *serial,
	char app_id[FPLINUX_UI_SESSION_ID_BYTES])
{
	char decoded[FPLINUX_UI_SESSION_ID_BYTES];
	CborValue fields;
	uint32_t request_id;

	if (!enter_array(item, &fields, 2) ||
	    !read_uint(&fields, UINT32_MAX, &request_id) || !request_id ||
	    !read_text(&fields, decoded, sizeof(decoded)) ||
	    (decoded[0] && !app_id_valid(decoded)) ||
	    !leave_array(item, &fields))
		return false;
	*serial = request_id;
	strcpy(app_id, decoded);
	return true;
}

static bool
storage_request_valid(const struct fplinux_ui_session_storage_request *request)
{
	return request->request_id &&
	       (unsigned int)request->operation <= FPLINUX_VOLUME_EJECT &&
	       (request->operation == FPLINUX_VOLUME_REFRESH ?
			!request->volume_id :
			request->volume_id != 0);
}

bool fplinux_ui_session_storage_request_encode(
	CborEncoder *parent,
	const struct fplinux_ui_session_storage_request *request)
{
	CborEncoder fields;

	return storage_request_valid(request) &&
	       cbor_encoder_create_array(parent, &fields, 3) == CborNoError &&
	       cbor_encode_uint(&fields, request->request_id) == CborNoError &&
	       cbor_encode_uint(&fields, request->operation) == CborNoError &&
	       cbor_encode_uint(&fields, request->volume_id) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

bool fplinux_ui_session_storage_request_decode(
	CborValue *item, struct fplinux_ui_session_storage_request *request)
{
	struct fplinux_ui_session_storage_request value;
	CborValue fields;
	uint32_t operation;

	if (!enter_array(item, &fields, 3) ||
	    !read_uint(&fields, UINT32_MAX, &value.request_id) ||
	    !read_uint(&fields, FPLINUX_VOLUME_EJECT, &operation) ||
	    !read_uint(&fields, UINT32_MAX, &value.volume_id))
		return false;
	value.operation = operation;
	if (!storage_request_valid(&value) || !leave_array(item, &fields))
		return false;
	*request = value;
	return true;
}

static bool volume_valid(const struct fplinux_volume *volume)
{
	if (!volume->id ||
	    (unsigned int)volume->state > FPLINUX_VOLUME_PROTECTED ||
	    (unsigned int)volume->protection > FPLINUX_VOLUME_OTHER_MOUNT ||
	    !volume->label[0] ||
	    !text_valid(volume->label, sizeof(volume->label)) ||
	    ((volume->state == FPLINUX_VOLUME_PROTECTED) !=
	     (volume->protection != FPLINUX_VOLUME_UNPROTECTED)))
		return false;
	if (volume->state != FPLINUX_VOLUME_MOUNTED)
		return !volume->path[0] && !volume->mount_id;
	return volume->mount_id && volume->path[0] == '/' &&
	       strnlen(volume->path, sizeof(volume->path)) <
		       sizeof(volume->path);
}

static bool encode_volume(CborEncoder *parent,
			  const struct fplinux_volume *volume)
{
	CborEncoder fields;

	return cbor_encoder_create_array(parent, &fields, 8) == CborNoError &&
	       cbor_encode_uint(&fields, volume->id) == CborNoError &&
	       cbor_encode_uint(&fields, volume->mount_id) == CborNoError &&
	       cbor_encode_uint(&fields, volume->state) == CborNoError &&
	       cbor_encode_uint(&fields, volume->protection) == CborNoError &&
	       cbor_encode_boolean(&fields, volume->read_only) == CborNoError &&
	       cbor_encode_boolean(&fields, volume->shared_system_files) ==
		       CborNoError &&
	       cbor_encode_text_stringz(&fields, volume->label) ==
		       CborNoError &&
	       cbor_encode_byte_string(&fields, (const uint8_t *)volume->path,
				       strlen(volume->path)) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool decode_volume(CborValue *item, struct fplinux_volume *volume)
{
	const uint8_t *path;
	size_t path_length;
	CborValue fields;
	uint32_t state, protection;

	if (!enter_array(item, &fields, 8) ||
	    !read_uint(&fields, UINT32_MAX, &volume->id) ||
	    !read_uint(&fields, UINT32_MAX, &volume->mount_id) ||
	    !read_uint(&fields, FPLINUX_VOLUME_PROTECTED, &state) ||
	    !read_uint(&fields, FPLINUX_VOLUME_OTHER_MOUNT, &protection) ||
	    !read_bool(&fields, &volume->read_only) ||
	    !read_bool(&fields, &volume->shared_system_files) ||
	    !read_text(&fields, volume->label, sizeof(volume->label)) ||
	    !read_path(&fields, &path, &path_length, sizeof(volume->path)) ||
	    !leave_array(item, &fields))
		return false;
	volume->state = state;
	volume->protection = protection;
	memcpy(volume->path, path, path_length);
	volume->path[path_length] = '\0';
	return true;
}

static bool snapshot_valid(const struct fplinux_volume_snapshot *snapshot)
{
	for (size_t i = 0; i < snapshot->count; ++i) {
		if (!volume_valid(&snapshot->volumes[i]))
			return false;
		for (size_t j = 0; j < i; ++j)
			if (snapshot->volumes[i].id == snapshot->volumes[j].id)
				return false;
	}
	return true;
}

bool fplinux_ui_session_storage_result_encode(
	CborEncoder *parent, const struct fplinux_volume_result *result)
{
	const struct fplinux_volume_snapshot *snapshot = &result->snapshot;
	CborEncoder fields, rows;

	if (!result->request_id || result->error < 0 ||
	    snapshot->count > FPLINUX_VOLUME_MAX || !snapshot_valid(snapshot) ||
	    cbor_encoder_create_array(parent, &fields, 4) != CborNoError ||
	    cbor_encode_uint(&fields, result->request_id) != CborNoError ||
	    cbor_encode_uint(&fields, result->error) != CborNoError ||
	    cbor_encode_boolean(&fields, snapshot->home_persistent) !=
		    CborNoError ||
	    cbor_encoder_create_array(&fields, &rows, snapshot->count) !=
		    CborNoError)
		return false;
	for (size_t i = 0; i < snapshot->count; ++i)
		if (!encode_volume(&rows, &snapshot->volumes[i]))
			return false;
	return cbor_encoder_close_container_checked(&fields, &rows) ==
		       CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

bool fplinux_ui_session_storage_result_decode(
	CborValue *item, struct fplinux_volume_result *result)
{
	struct fplinux_volume_result value = { 0 };
	struct fplinux_volume_snapshot *snapshot = &value.snapshot;
	CborValue fields, rows;
	uint32_t error;

	if (!enter_array(item, &fields, 4) ||
	    !read_uint(&fields, UINT32_MAX, &value.request_id) ||
	    !value.request_id || !read_uint(&fields, INT_MAX, &error) ||
	    !read_bool(&fields, &snapshot->home_persistent) ||
	    !array_count(&fields, &snapshot->count) ||
	    snapshot->count > FPLINUX_VOLUME_MAX ||
	    cbor_value_enter_container(&fields, &rows) != CborNoError)
		return false;
	for (size_t i = 0; i < snapshot->count; ++i)
		if (!decode_volume(&rows, &snapshot->volumes[i]))
			return false;
	if (!snapshot_valid(snapshot) || !leave_array(&fields, &rows) ||
	    !leave_array(item, &fields))
		return false;
	value.error = (int)error;
	*result = value;
	return true;
}
