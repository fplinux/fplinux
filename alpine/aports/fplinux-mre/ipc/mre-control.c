/* SPDX-License-Identifier: 0BSD */
#include "mre-control.h"
#include "mre-ipc.h"
#include "text-codec.h"

#include <errno.h>
#include <string.h>
#include <tinycbor/cbor.h>
#include <unistd.h>

struct control_shape {
	enum mre_control_side sender;
	size_t items;
};

static const struct control_shape control_shapes[] = {
	[MRE_CONTROL_KEY] = { MRE_CONTROL_FRONTEND, 4 },
	[MRE_CONTROL_PEN] = { MRE_CONTROL_FRONTEND, 4 },
	[MRE_CONTROL_VISIBILITY] = { MRE_CONTROL_FRONTEND, 2 },
	[MRE_CONTROL_ACK] = { MRE_CONTROL_FRONTEND, 2 },
	[MRE_CONTROL_INPUT_DONE] = { MRE_CONTROL_FRONTEND, 1 },
	[MRE_CONTROL_INPUT_CANCEL] = { MRE_CONTROL_FRONTEND, 1 },
	[MRE_CONTROL_SELECT] = { MRE_CONTROL_FRONTEND, 2 },
	[MRE_CONTROL_SELECT_CANCEL] = { MRE_CONTROL_FRONTEND, 1 },
	[MRE_CONTROL_VFS_REPLY] = { MRE_CONTROL_FRONTEND, 2 },
	[MRE_CONTROL_SNAPSHOT_DONE] = { MRE_CONTROL_FRONTEND, 1 },
	[MRE_CONTROL_SNAPSHOT_ERROR] = { MRE_CONTROL_FRONTEND, 1 },
	[MRE_CONTROL_HTTP_ACCEPTED] = { MRE_CONTROL_FRONTEND, 3 },
	[MRE_CONTROL_HTTP_RESPONSE] = { MRE_CONTROL_FRONTEND, 2 },
	[MRE_CONTROL_AUDIO_REPLY] = { MRE_CONTROL_FRONTEND, 2 },
	[MRE_CONTROL_AUDIO_EVENT] = { MRE_CONTROL_FRONTEND, 3 },
	[MRE_CONTROL_DISPLAY] = { MRE_CONTROL_ENGINE, 3 },
	[MRE_CONTROL_FRAME] = { MRE_CONTROL_ENGINE, 2 },
	[MRE_CONTROL_POINTER_AVAILABLE] = { MRE_CONTROL_ENGINE, 2 },
	[MRE_CONTROL_INPUT] = { MRE_CONTROL_ENGINE, 1 },
	[MRE_CONTROL_SELECTOR] = { MRE_CONTROL_ENGINE, 1 },
	[MRE_CONTROL_VFS_REQUEST] = { MRE_CONTROL_ENGINE, 2 },
	[MRE_CONTROL_SNAPSHOT] = { MRE_CONTROL_ENGINE, 2 },
	[MRE_CONTROL_HTTP_REQUEST] = { MRE_CONTROL_ENGINE, 2 },
	[MRE_CONTROL_HTTP_CANCEL] = { MRE_CONTROL_ENGINE, 2 },
	[MRE_CONTROL_AUDIO_REQUEST] = { MRE_CONTROL_ENGINE, 2 },
	[MRE_CONTROL_VIEW_PICTURE] = { MRE_CONTROL_ENGINE, 1 },
	[MRE_CONTROL_END] = { MRE_CONTROL_ENGINE, 1 },
	[MRE_CONTROL_ERROR] = { MRE_CONTROL_ENGINE, 2 },
	[MRE_CONTROL_KEY_CANCEL] = { MRE_CONTROL_FRONTEND, 1 },
	[MRE_CONTROL_EDITOR_FOCUS] = { MRE_CONTROL_ENGINE, 2 },
	[MRE_CONTROL_INPUT_LOCALE] = { MRE_CONTROL_FRONTEND, 2 },
	[MRE_CONTROL_SOCKET_REQUEST] = { MRE_CONTROL_ENGINE, 2 },
	[MRE_CONTROL_SOCKET_REPLY] = { MRE_CONTROL_FRONTEND, 2 },
	[MRE_CONTROL_SOCKET_EVENT] = { MRE_CONTROL_FRONTEND, 3 },
	[MRE_CONTROL_HTTP_CONSUMED] = { MRE_CONTROL_ENGINE, 2 },
};

static size_t message_items(uint32_t opcode, enum mre_control_side sender)
{
	if (opcode >= sizeof(control_shapes) / sizeof(control_shapes[0]) ||
	    control_shapes[opcode].sender != sender)
		return 0;
	return control_shapes[opcode].items;
}

static bool key_event_valid(enum mre_key_event event)
{
	return event == MRE_KEY_EVENT_UP || event == MRE_KEY_EVENT_DOWN;
}

static bool pen_valid(enum mre_pen_event event, uint16_t x, uint16_t y)
{
	return event >= MRE_PEN_EVENT_TAP && event <= MRE_PEN_EVENT_MOVE &&
	       x < MRE_FRAME_WIDTH && y < MRE_FRAME_HEIGHT;
}

static bool span_valid(enum mre_control_opcode opcode, const char *data,
		       size_t length)
{
	if (length && !data)
		return false;
	if (opcode == MRE_CONTROL_INPUT_LOCALE) {
		if (length < 2 || length > 3)
			return false;
		for (size_t i = 0; i < length; ++i)
			if (data[i] < 'a' || data[i] > 'z')
				return false;
		return true;
	}
	if (opcode == MRE_CONTROL_ERROR)
		return length <= MRE_CONTROL_ERROR_BYTES &&
		       mre_utf8_decode((const unsigned char *)data, length,
				       NULL, 0, NULL);
	return data && length && length < MRE_VFS_PATH_BYTES &&
	       !memchr(data, 0, length);
}

static bool read_uint(CborValue *item, uint32_t limit, uint32_t *out)
{
	uint64_t value;

	if (!cbor_value_is_unsigned_integer(item) ||
	    cbor_value_get_uint64(item, &value) || value > limit ||
	    cbor_value_advance_fixed(item))
		return false;
	*out = (uint32_t)value;
	return true;
}

static bool read_int(CborValue *item, int32_t *out)
{
	int64_t value;

	if (!cbor_value_is_integer(item) ||
	    cbor_value_get_int64_checked(item, &value) || value < INT32_MIN ||
	    value > INT32_MAX || cbor_value_advance_fixed(item))
		return false;
	*out = (int32_t)value;
	return true;
}

static bool read_bool(CborValue *item, bool *out)
{
	return cbor_value_is_boolean(item) &&
	       !cbor_value_get_boolean(item, out) &&
	       !cbor_value_advance_fixed(item);
}

static bool read_span(CborValue *item, struct mre_control_message *message)
{
	bool is_error = message->opcode == MRE_CONTROL_ERROR;
	size_t length;

	if ((is_error ? !cbor_value_is_text_string(item) :
			!cbor_value_is_byte_string(item)) ||
	    cbor_value_get_string_length(item, &length) ||
	    cbor_value_advance(item))
		return false;

	/* Each definite string is the last field of its message. */
	const char *data =
		(const char *)cbor_value_get_next_byte(item) - length;

	if (!span_valid(message->opcode, data, length))
		return false;
	message->text.data = data;
	message->text.length = length;
	return true;
}

static bool decode_fields(CborValue *fields,
			  struct mre_control_message *message)
{
	uint32_t event, x, y;

	switch (message->opcode) {
	case MRE_CONTROL_KEY:
		if (!read_uint(fields, MRE_KEY_EVENT_DOWN, &event) ||
		    !key_event_valid(event))
			return false;
		message->input.key.event = event;
		return read_int(fields, &message->input.key.code) &&
		       cbor_value_is_unsigned_integer(fields) &&
		       !cbor_value_get_uint64(fields,
					      &message->input.key.time_ms) &&
		       !cbor_value_advance_fixed(fields);
	case MRE_CONTROL_PEN:
		if (!read_uint(fields, MRE_PEN_EVENT_MOVE, &event) ||
		    !read_uint(fields, MRE_FRAME_WIDTH - 1, &x) ||
		    !read_uint(fields, MRE_FRAME_HEIGHT - 1, &y) ||
		    !pen_valid(event, x, y))
			return false;
		message->input.pen.event = event;
		message->input.pen.x = x;
		message->input.pen.y = y;
		return true;
	case MRE_CONTROL_VISIBILITY:
		return read_bool(fields, &message->input.visible);
	case MRE_CONTROL_POINTER_AVAILABLE:
		return read_bool(fields, &message->pointer_available);
	case MRE_CONTROL_EDITOR_FOCUS:
		return read_bool(fields, &message->editor_focused);
	case MRE_CONTROL_DISPLAY:
		if (!read_uint(fields, MRE_FRAME_WIDTH, &x) ||
		    !read_uint(fields, MRE_FRAME_HEIGHT, &y) ||
		    x != MRE_FRAME_WIDTH || y != MRE_FRAME_HEIGHT)
			return false;
		message->display.width = x;
		message->display.height = y;
		return true;
	case MRE_CONTROL_ACK:
	case MRE_CONTROL_FRAME:
	case MRE_CONTROL_VFS_REQUEST:
	case MRE_CONTROL_VFS_REPLY:
	case MRE_CONTROL_AUDIO_REQUEST:
	case MRE_CONTROL_AUDIO_REPLY:
	case MRE_CONTROL_SOCKET_REQUEST:
	case MRE_CONTROL_SOCKET_REPLY:
		return read_uint(fields, UINT32_MAX, &message->sequence);
	case MRE_CONTROL_HTTP_REQUEST:
	case MRE_CONTROL_HTTP_CANCEL:
	case MRE_CONTROL_HTTP_CONSUMED:
	case MRE_CONTROL_HTTP_RESPONSE:
		return read_uint(fields, UINT32_MAX, &message->http_id);
	case MRE_CONTROL_HTTP_ACCEPTED:
		return read_uint(fields, UINT32_MAX,
				 &message->http_accepted.id) &&
		       read_int(fields, &message->http_accepted.result);
	case MRE_CONTROL_AUDIO_EVENT:
		return read_uint(fields, UINT32_MAX, &message->audio.handle) &&
		       read_int(fields, &message->audio.event);
	case MRE_CONTROL_SOCKET_EVENT:
		return read_uint(fields, UINT32_MAX, &message->socket.handle) &&
		       read_int(fields, &message->socket.event);
	case MRE_CONTROL_INPUT_LOCALE:
	case MRE_CONTROL_SELECT:
	case MRE_CONTROL_SNAPSHOT:
	case MRE_CONTROL_ERROR:
		return read_span(fields, message);
	default:
		return true;
	}
}

static bool decode(const uint8_t *body, size_t length,
		   enum mre_control_side sender,
		   struct mre_control_message *message)
{
	CborParser parser;
	CborValue root, fields;
	size_t items;
	uint32_t opcode;

	if (cbor_parser_init(body, length, 0, &parser, &root) ||
	    !cbor_value_is_array(&root) ||
	    cbor_value_get_array_length(&root, &items) || !items ||
	    cbor_value_enter_container(&root, &fields) ||
	    !read_uint(&fields, MRE_CONTROL_HTTP_CONSUMED, &opcode) ||
	    message_items(opcode, sender) != items)
		return false;

	struct mre_control_message decoded = { .opcode = opcode };

	if (!decode_fields(&fields, &decoded) || !cbor_value_at_end(&fields) ||
	    cbor_value_leave_container(&root, &fields) ||
	    cbor_value_get_next_byte(&root) != body + length)
		return false;
	*message = decoded;
	return true;
}

static bool encode_fields(CborEncoder *fields,
			  const struct mre_control_message *message)
{
	switch (message->opcode) {
	case MRE_CONTROL_KEY:
		return key_event_valid(message->input.key.event) &&
		       !cbor_encode_uint(fields, message->input.key.event) &&
		       !cbor_encode_int(fields, message->input.key.code) &&
		       !cbor_encode_uint(fields, message->input.key.time_ms);
	case MRE_CONTROL_PEN:
		return pen_valid(message->input.pen.event, message->input.pen.x,
				 message->input.pen.y) &&
		       !cbor_encode_uint(fields, message->input.pen.event) &&
		       !cbor_encode_uint(fields, message->input.pen.x) &&
		       !cbor_encode_uint(fields, message->input.pen.y);
	case MRE_CONTROL_VISIBILITY:
		return !cbor_encode_boolean(fields, message->input.visible);
	case MRE_CONTROL_POINTER_AVAILABLE:
		return !cbor_encode_boolean(fields, message->pointer_available);
	case MRE_CONTROL_EDITOR_FOCUS:
		return !cbor_encode_boolean(fields, message->editor_focused);
	case MRE_CONTROL_DISPLAY:
		return message->display.width == MRE_FRAME_WIDTH &&
		       message->display.height == MRE_FRAME_HEIGHT &&
		       !cbor_encode_uint(fields, message->display.width) &&
		       !cbor_encode_uint(fields, message->display.height);
	case MRE_CONTROL_ACK:
	case MRE_CONTROL_FRAME:
	case MRE_CONTROL_VFS_REQUEST:
	case MRE_CONTROL_VFS_REPLY:
	case MRE_CONTROL_AUDIO_REQUEST:
	case MRE_CONTROL_AUDIO_REPLY:
	case MRE_CONTROL_SOCKET_REQUEST:
	case MRE_CONTROL_SOCKET_REPLY:
		return !cbor_encode_uint(fields, message->sequence);
	case MRE_CONTROL_HTTP_REQUEST:
	case MRE_CONTROL_HTTP_CANCEL:
	case MRE_CONTROL_HTTP_CONSUMED:
	case MRE_CONTROL_HTTP_RESPONSE:
		return !cbor_encode_uint(fields, message->http_id);
	case MRE_CONTROL_HTTP_ACCEPTED:
		return !cbor_encode_uint(fields, message->http_accepted.id) &&
		       !cbor_encode_int(fields, message->http_accepted.result);
	case MRE_CONTROL_AUDIO_EVENT:
		return !cbor_encode_uint(fields, message->audio.handle) &&
		       !cbor_encode_int(fields, message->audio.event);
	case MRE_CONTROL_SOCKET_EVENT:
		return !cbor_encode_uint(fields, message->socket.handle) &&
		       !cbor_encode_int(fields, message->socket.event);
	case MRE_CONTROL_INPUT_LOCALE:
	case MRE_CONTROL_SELECT:
	case MRE_CONTROL_SNAPSHOT:
		return span_valid(message->opcode, message->text.data,
				  message->text.length) &&
		       !cbor_encode_byte_string(
			       fields, (const uint8_t *)message->text.data,
			       message->text.length);
	case MRE_CONTROL_ERROR:
		return span_valid(message->opcode, message->text.data,
				  message->text.length) &&
		       !cbor_encode_text_string(
			       fields,
			       message->text.length ? message->text.data : "",
			       message->text.length);
	default:
		return true;
	}
}

size_t mre_control_encode(const struct mre_control_message *message,
			  enum mre_control_side sender, uint8_t *out,
			  size_t capacity)
{
	size_t items = message_items(message->opcode, sender);
	CborEncoder encoder, fields;
	size_t length;

	if (!items || capacity < MRE_CONTROL_HEADER_BYTES)
		return 0;

	uint8_t *body = out + MRE_CONTROL_HEADER_BYTES;

	cbor_encoder_init(&encoder, body, capacity - MRE_CONTROL_HEADER_BYTES,
			  0);
	if (cbor_encoder_create_array(&encoder, &fields, items) ||
	    cbor_encode_uint(&fields, message->opcode) ||
	    !encode_fields(&fields, message) ||
	    cbor_encoder_close_container_checked(&encoder, &fields))
		return 0;
	length = cbor_encoder_get_buffer_size(&encoder, body);
	out[0] = (uint8_t)length;
	out[1] = (uint8_t)(length >> 8);
	return MRE_CONTROL_HEADER_BYTES + length;
}

enum mre_control_read_result
mre_control_read(struct mre_control_reader *reader, int fd,
		 enum mre_control_side sender,
		 struct mre_control_message *message)
{
	for (;;) {
		size_t needed = MRE_CONTROL_HEADER_BYTES;

		if (reader->used >= MRE_CONTROL_HEADER_BYTES) {
			size_t length = reader->bytes[0] |
					(size_t)reader->bytes[1] << 8;

			needed += length;
			if (length < 2 || needed > MRE_CONTROL_FRAME_BYTES)
				return MRE_CONTROL_INVALID;
			if (reader->used == needed) {
				reader->bytes[needed] = 0;
				reader->used = 0;
				return decode(reader->bytes +
						      MRE_CONTROL_HEADER_BYTES,
					      length, sender, message) ?
					       MRE_CONTROL_MESSAGE :
					       MRE_CONTROL_INVALID;
			}
		}
		ssize_t count = read(fd, reader->bytes + reader->used,
				     needed - reader->used);

		if (count > 0) {
			reader->used += (size_t)count;
			continue;
		}
		if (!count)
			return reader->used ? MRE_CONTROL_TRUNCATED :
					      MRE_CONTROL_EOF;
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK)
			return MRE_CONTROL_WAIT;
		return MRE_CONTROL_IO_ERROR;
	}
}

bool mre_control_flush(int fd, uint8_t *bytes, size_t *used)
{
	while (*used) {
		ssize_t count = write(fd, bytes, *used);

		if (count > 0) {
			*used -= (size_t)count;
			if (*used)
				memmove(bytes, bytes + count, *used);
			continue;
		}
		if (!count) {
			errno = EIO;
			return false;
		}
		if (errno == EINTR)
			continue;
		return errno == EAGAIN || errno == EWOULDBLOCK;
	}
	return true;
}
static bool compact_socket_input(struct mre_control_deferred *deferred,
				 const struct mre_control_message *message)
{
	struct mre_control_deferred_input
		events[sizeof(deferred->events) / sizeof(deferred->events[0]) +
		       1];
	size_t count = deferred->count;

	memcpy(events, deferred->events, count * sizeof(events[0]));
	events[count++] = (struct mre_control_deferred_input){
		.opcode = message->opcode,
		.payload = message->input,
	};
	for (size_t i = 0; i < count; ++i) {
		if (i && events[i].opcode == MRE_CONTROL_KEY_CANCEL &&
		    events[i - 1].opcode == MRE_CONTROL_KEY_CANCEL) {
			memmove(events + i, events + i + 1,
				(count - i - 1) * sizeof(events[0]));
			--count;
			break;
		}
		if (events[i].opcode == MRE_CONTROL_PEN &&
		    events[i].payload.pen.event == MRE_PEN_EVENT_MOVE) {
			memmove(events + i, events + i + 1,
				(count - i - 1) * sizeof(events[0]));
			--count;
			break;
		}
		if (events[i].opcode == MRE_CONTROL_PEN &&
		    events[i].payload.pen.event == MRE_PEN_EVENT_TAP) {
			for (size_t j = i + 1; j < count; ++j) {
				if (events[j].opcode != MRE_CONTROL_PEN)
					continue;
				if (events[j].payload.pen.event !=
				    MRE_PEN_EVENT_RELEASE)
					break;
				memmove(events + j, events + j + 1,
					(count - j - 1) * sizeof(events[0]));
				--count;
				memmove(events + i, events + i + 1,
					(count - i - 1) * sizeof(events[0]));
				--count;
				goto compacted;
			}
		}
		if (events[i].opcode == MRE_CONTROL_VISIBILITY) {
			for (size_t j = i + 1; j < count; ++j) {
				if (events[j].opcode != MRE_CONTROL_VISIBILITY)
					continue;
				memmove(events + i, events + i + 1,
					(count - i - 1) * sizeof(events[0]));
				--count;
				goto compacted;
			}
		}
		if (events[i].opcode != MRE_CONTROL_KEY ||
		    events[i].payload.key.event != MRE_KEY_EVENT_DOWN)
			continue;
		for (size_t j = i + 1; j < count; ++j) {
			if (events[j].opcode != MRE_CONTROL_KEY ||
			    events[j].payload.key.code !=
				    events[i].payload.key.code)
				continue;
			if (events[j].payload.key.event != MRE_KEY_EVENT_UP)
				break;
			/* The guest sees neither half; cancel editor key state. */
			events[i] = (struct mre_control_deferred_input){
				.opcode = MRE_CONTROL_KEY_CANCEL,
			};
			memmove(events + j, events + j + 1,
				(count - j - 1) * sizeof(events[0]));
			--count;
			goto compacted;
		}
	}
compacted:
	if (count > sizeof(deferred->events) / sizeof(deferred->events[0]))
		return false;
	memcpy(deferred->events, events, count * sizeof(events[0]));
	deferred->count = count;
	return true;
}

enum mre_control_reply_result
mre_control_route_reply(struct mre_control_deferred *deferred,
			const struct mre_control_message *message,
			const struct mre_control_message *expected,
			enum mre_control_opcode alternate)
{
	if (message->opcode == expected->opcode) {
		switch (message->opcode) {
		case MRE_CONTROL_ACK:
		case MRE_CONTROL_VFS_REPLY:
		case MRE_CONTROL_AUDIO_REPLY:
		case MRE_CONTROL_SOCKET_REPLY:
			if (message->sequence != expected->sequence)
				return MRE_CONTROL_REPLY_WRONG_IDENTITY;
			break;
		case MRE_CONTROL_HTTP_ACCEPTED:
			if (message->http_accepted.id !=
			    expected->http_accepted.id)
				return MRE_CONTROL_REPLY_WRONG_IDENTITY;
			break;
		default:
			break;
		}
		return MRE_CONTROL_REPLY_MATCH;
	}
	if (message->opcode == alternate)
		return MRE_CONTROL_REPLY_MATCH;
	switch (message->opcode) {
	case MRE_CONTROL_AUDIO_EVENT:
	case MRE_CONTROL_HTTP_RESPONSE:
	case MRE_CONTROL_INPUT_LOCALE:
	case MRE_CONTROL_SOCKET_EVENT:
		return MRE_CONTROL_REPLY_SERVICE;
	case MRE_CONTROL_KEY:
	case MRE_CONTROL_PEN:
	case MRE_CONTROL_VISIBILITY:
	case MRE_CONTROL_KEY_CANCEL:
		if (deferred->count ==
		    sizeof(deferred->events) / sizeof(deferred->events[0])) {
			if (expected->opcode == MRE_CONTROL_SOCKET_REPLY &&
			    compact_socket_input(deferred, message))
				return MRE_CONTROL_REPLY_DEFERRED;
			return MRE_CONTROL_REPLY_QUEUE_FULL;
		}
		deferred->events[deferred->count++] =
			(struct mre_control_deferred_input){
				.opcode = message->opcode,
				.payload = message->input,
			};
		return MRE_CONTROL_REPLY_DEFERRED;
	default:
		return MRE_CONTROL_REPLY_UNEXPECTED;
	}
}

bool mre_control_take_input(struct mre_control_deferred *deferred,
			    struct mre_control_message *message)
{
	if (!deferred->count)
		return false;
	message->opcode = deferred->events[0].opcode;
	message->input = deferred->events[0].payload;
	deferred->count--;
	memmove(deferred->events, deferred->events + 1,
		deferred->count * sizeof(deferred->events[0]));
	return true;
}
