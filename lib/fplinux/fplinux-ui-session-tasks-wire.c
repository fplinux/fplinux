/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _POSIX_C_SOURCE 200809L
#include "fplinux-ui-session-tasks-wire.h"

#include <string.h>
#include <tinycbor/cbor.h>

#include "fplinux-utf8.h"

static bool array_length(const CborValue *item, size_t *length)
{
	return cbor_value_is_array(item) &&
	       cbor_value_get_array_length(item, length) == CborNoError;
}

static bool enter_array(const CborValue *item, CborValue *fields,
			size_t expected)
{
	size_t length;

	return array_length(item, &length) && length == expected &&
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

static bool task_valid(const struct fplinux_ui_session_task *task)
{
	static const char alphabet[] =
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-";
	size_t id_length = strnlen(task->app_id, sizeof(task->app_id));

	return id_length && id_length < sizeof(task->app_id) &&
	       strspn(task->app_id, alphabet) == id_length && task->title[0] &&
	       text_valid(task->title, sizeof(task->title)) && task->token &&
	       (unsigned int)task->lifecycle <= FPLINUX_UI_SESSION_CLOSING &&
	       (unsigned int)task->playback <=
		       FPLINUX_UI_SESSION_PLAYBACK_PLAYING;
}

static bool task_unique(const struct fplinux_ui_session_task *tasks,
			size_t index)
{
	for (size_t i = 0; i < index; ++i)
		if (!strcmp(tasks[index].app_id, tasks[i].app_id) ||
		    tasks[index].token == tasks[i].token)
			return false;
	return true;
}

static bool encode_task(CborEncoder *parent,
			const struct fplinux_ui_session_task *task)
{
	CborEncoder fields;

	return task_valid(task) &&
	       cbor_encoder_create_array(parent, &fields, 5) == CborNoError &&
	       cbor_encode_text_stringz(&fields, task->app_id) == CborNoError &&
	       cbor_encode_text_stringz(&fields, task->title) == CborNoError &&
	       cbor_encode_uint(&fields, task->lifecycle) == CborNoError &&
	       cbor_encode_uint(&fields, task->playback) == CborNoError &&
	       cbor_encode_uint(&fields, task->token) == CborNoError &&
	       cbor_encoder_close_container_checked(parent, &fields) ==
		       CborNoError;
}

static bool decode_task(CborValue *item, struct fplinux_ui_session_task *task)
{
	CborValue fields;
	uint32_t lifecycle, playback;

	if (!enter_array(item, &fields, 5) ||
	    !read_text(&fields, task->app_id, sizeof(task->app_id)) ||
	    !read_text(&fields, task->title, sizeof(task->title)) ||
	    !read_uint(&fields, FPLINUX_UI_SESSION_CLOSING, &lifecycle) ||
	    !read_uint(&fields, FPLINUX_UI_SESSION_PLAYBACK_PLAYING,
		       &playback) ||
	    !read_uint(&fields, UINT32_MAX, &task->token) ||
	    !leave_array(item, &fields))
		return false;
	task->lifecycle = (enum fplinux_ui_session_lifecycle)lifecycle;
	task->playback = (enum fplinux_ui_session_playback)playback;
	return task_valid(task);
}

bool fplinux_ui_session_tasks_encode(
	CborEncoder *parent, const struct fplinux_ui_session_message *message)
{
	CborEncoder fields, snapshot;

	if (message->task_count > FPLINUX_UI_SESSION_TASK_MAX ||
	    (!message->has_tasks && message->task_count) ||
	    cbor_encoder_create_array(parent, &fields, 1) != CborNoError)
		return false;
	if (message->has_tasks) {
		if (cbor_encoder_create_array(&fields, &snapshot,
					      message->task_count) !=
		    CborNoError)
			return false;
		for (size_t i = 0; i < message->task_count; ++i)
			if (!encode_task(&snapshot, &message->tasks[i]) ||
			    !task_unique(message->tasks, i))
				return false;
		if (cbor_encoder_close_container_checked(&fields, &snapshot) !=
		    CborNoError)
			return false;
	} else if (cbor_encode_null(&fields) != CborNoError) {
		return false;
	}
	return cbor_encoder_close_container_checked(parent, &fields) ==
	       CborNoError;
}

bool fplinux_ui_session_tasks_decode(CborValue *item,
				     struct fplinux_ui_session_message *message)
{
	struct fplinux_ui_session_task tasks[FPLINUX_UI_SESSION_TASK_MAX] = {
		0
	};
	CborValue payload = *item;
	CborValue fields, rows;
	size_t count = 0;
	bool has_tasks;

	if (!enter_array(&payload, &fields, 1))
		return false;
	has_tasks = !cbor_value_is_null(&fields);
	if (has_tasks) {
		if (!array_length(&fields, &count) ||
		    count > FPLINUX_UI_SESSION_TASK_MAX ||
		    cbor_value_enter_container(&fields, &rows) != CborNoError)
			return false;
		for (size_t i = 0; i < count; ++i)
			if (!decode_task(&rows, &tasks[i]) ||
			    !task_unique(tasks, i))
				return false;
		if (!leave_array(&fields, &rows))
			return false;
	} else if (cbor_value_advance_fixed(&fields) != CborNoError) {
		return false;
	}
	if (!leave_array(&payload, &fields))
		return false;
	*item = payload;
	message->has_tasks = has_tasks;
	message->task_count = (unsigned int)count;
	memcpy(message->tasks, tasks, sizeof(tasks));
	return true;
}

static bool frame_dimensions_valid(int width, int height)
{
	return width > 0 && width <= FPLINUX_UI_SESSION_FRAME_MAX_WIDTH &&
	       height > 0 && height <= FPLINUX_UI_SESSION_FRAME_MAX_HEIGHT &&
	       (size_t)width * (size_t)height <=
		       FPLINUX_UI_SESSION_FRAME_MAX_PIXELS;
}

bool fplinux_ui_session_launch_encode(
	CborEncoder *parent, const struct fplinux_ui_session_message *message)
{
	CborEncoder fields, frame;

	if (!text_valid(message->app_id, sizeof(message->app_id)) ||
	    cbor_encoder_create_array(parent, &fields, 2) != CborNoError ||
	    cbor_encode_text_stringz(&fields, message->app_id) != CborNoError)
		return false;
	if (message->has_frame) {
		if (!frame_dimensions_valid(message->width, message->height) ||
		    cbor_encoder_create_array(&fields, &frame, 2) !=
			    CborNoError ||
		    cbor_encode_uint(&frame, (unsigned int)message->width) !=
			    CborNoError ||
		    cbor_encode_uint(&frame, (unsigned int)message->height) !=
			    CborNoError ||
		    cbor_encoder_close_container_checked(&fields, &frame) !=
			    CborNoError)
			return false;
	} else if (cbor_encode_null(&fields) != CborNoError) {
		return false;
	}
	return cbor_encoder_close_container_checked(parent, &fields) ==
	       CborNoError;
}

bool fplinux_ui_session_launch_decode(
	CborValue *item, struct fplinux_ui_session_message *message)
{
	CborValue payload = *item;
	CborValue fields, frame;
	char app_id[FPLINUX_UI_SESSION_ID_BYTES] = { 0 };
	uint32_t width = 0, height = 0;
	bool has_frame;

	if (!enter_array(&payload, &fields, 2) ||
	    !read_text(&fields, app_id, sizeof(app_id)) ||
	    !text_valid(app_id, sizeof(app_id)))
		return false;
	has_frame = !cbor_value_is_null(&fields);
	if (has_frame) {
		if (!enter_array(&fields, &frame, 2) ||
		    !read_uint(&frame, FPLINUX_UI_SESSION_FRAME_MAX_WIDTH,
			       &width) ||
		    !read_uint(&frame, FPLINUX_UI_SESSION_FRAME_MAX_HEIGHT,
			       &height) ||
		    !frame_dimensions_valid((int)width, (int)height) ||
		    !leave_array(&fields, &frame))
			return false;
	} else if (cbor_value_advance_fixed(&fields) != CborNoError) {
		return false;
	}
	if (!leave_array(&payload, &fields))
		return false;
	*item = payload;
	memcpy(message->app_id, app_id, sizeof(app_id));
	message->has_frame = has_frame;
	message->width = (int)width;
	message->height = (int)height;
	return true;
}
