// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L
#include "fplinux-bluetooth-receive.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <tinycbor/cbor.h>

#define EVENT_BYTES (64 + 256 + 256 + FPLINUX_BLUETOOTH_RECEIVE_PATH_BYTES)
#define COMMAND_BYTES 16
#define TRANSFER_FIELDS 8

static bool send_packet(int fd, const uint8_t *packet, size_t length)
{
	ssize_t sent;

	do {
		sent = send(fd, packet, length, MSG_NOSIGNAL);
	} while (sent < 0 && errno == EINTR);
	if (sent < 0)
		return false;
	if ((size_t)sent == length)
		return true;
	errno = EIO;
	return false;
}

static ssize_t receive_packet(int fd, uint8_t *packet, size_t capacity)
{
	struct iovec iov = { .iov_base = packet, .iov_len = capacity };
	struct msghdr message = { .msg_iov = &iov, .msg_iovlen = 1 };
	ssize_t bytes;

	do {
		bytes = recvmsg(fd, &message, MSG_TRUNC);
	} while (bytes < 0 && errno == EINTR);
	if (bytes < 0 || ((size_t)bytes <= capacity &&
			  !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC))))
		return bytes;
	errno = EPROTO;
	return -1;
}

static bool enter_packet(const uint8_t *packet, size_t length,
			 CborParser *parser, CborValue *root, CborValue *field,
			 size_t *count)
{
	return cbor_parser_init(packet, length, 0, parser, root) ==
		       CborNoError &&
	       cbor_value_is_array(root) &&
	       cbor_value_get_array_length(root, count) == CborNoError &&
	       cbor_value_enter_container(root, field) == CborNoError;
}

static bool finish_packet(CborValue *root, const CborValue *field,
			  const uint8_t *end)
{
	return cbor_value_at_end(field) &&
	       cbor_value_leave_container(root, field) == CborNoError &&
	       cbor_value_get_next_byte(root) == end;
}

static bool read_unsigned(CborValue *field, uint64_t max, uint64_t *number)
{
	return cbor_value_is_unsigned_integer(field) &&
	       cbor_value_get_uint64(field, number) == CborNoError &&
	       *number <= max && cbor_value_advance_fixed(field) == CborNoError;
}

static bool read_bool(CborValue *field, bool *value)
{
	return cbor_value_is_boolean(field) &&
	       cbor_value_get_boolean(field, value) == CborNoError &&
	       cbor_value_advance_fixed(field) == CborNoError;
}

static bool read_string(CborValue *field, char *text, size_t capacity,
			bool path)
{
	CborValue next;
	size_t length = capacity;
	CborError error;

	if (!cbor_value_is_length_known(field))
		return false;
	if (path && cbor_value_is_byte_string(field)) {
		error = cbor_value_copy_byte_string(field, (uint8_t *)text,
						    &length, &next);
	} else if (!path && cbor_value_is_text_string(field)) {
		if (cbor_value_validate(field, CborValidateUtf8) != CborNoError)
			return false;
		error = cbor_value_copy_text_string(field, text, &length,
						    &next);
	} else {
		return false;
	}
	if (error != CborNoError || length >= capacity ||
	    memchr(text, 0, length))
		return false;
	text[length] = '\0';
	*field = next;
	return true;
}

static bool write_transfer(CborEncoder *item,
			   const struct fplinux_session_bluetooth_event *event)
{
	size_t peer = strnlen(event->peer, sizeof(event->peer));
	size_t name = strnlen(event->filename, sizeof(event->filename));
	size_t path = strnlen(event->path, sizeof(event->path));

	return event->id && peer < sizeof(event->peer) && name &&
	       name < sizeof(event->filename) && path < sizeof(event->path) &&
	       (event->state == FPLINUX_SESSION_BLUETOOTH_COMPLETE ?
			event->path[0] == '/' :
			!path) &&
	       cbor_encode_uint(item, event->id) == CborNoError &&
	       cbor_encode_uint(item, event->transferred_bytes) ==
		       CborNoError &&
	       cbor_encode_uint(item, event->total_bytes) == CborNoError &&
	       cbor_encode_boolean(item, event->total_known) == CborNoError &&
	       cbor_encode_text_string(item, event->peer, peer) ==
		       CborNoError &&
	       cbor_encode_text_string(item, event->filename, name) ==
		       CborNoError &&
	       cbor_encode_byte_string(item, (const uint8_t *)event->path,
				       path) == CborNoError;
}

bool fplinux_bluetooth_event_send(
	int fd, const struct fplinux_session_bluetooth_event *event)
{
	uint8_t packet[EVENT_BYTES];
	CborEncoder encoder, fields;
	CborParser parser;
	CborValue root;
	bool transfer = event->state >= FPLINUX_SESSION_BLUETOOTH_OFFER;

	cbor_encoder_init(&encoder, packet, sizeof(packet), 0);
	if ((unsigned int)event->state > FPLINUX_SESSION_BLUETOOTH_CLEARED ||
	    cbor_encoder_create_array(&encoder, &fields,
				      transfer ? TRANSFER_FIELDS : 1) !=
		    CborNoError ||
	    cbor_encode_uint(&fields, event->state) != CborNoError ||
	    (transfer && !write_transfer(&fields, event)) ||
	    cbor_encoder_close_container_checked(&encoder, &fields) !=
		    CborNoError) {
		errno = EINVAL;
		return false;
	}
	size_t length = cbor_encoder_get_buffer_size(&encoder, packet);
	if (cbor_parser_init(packet, length, 0, &parser, &root) !=
		    CborNoError ||
	    cbor_value_validate(&root, CborValidateUtf8) != CborNoError) {
		errno = EINVAL;
		return false;
	}
	return send_packet(fd, packet, length);
}

static bool read_transfer(CborValue *field,
			  struct fplinux_session_bluetooth_event *event)
{
	uint64_t id;

	if (!read_unsigned(field, UINT32_MAX, &id) || !id ||
	    !read_unsigned(field, UINT64_MAX, &event->transferred_bytes) ||
	    !read_unsigned(field, UINT64_MAX, &event->total_bytes) ||
	    !read_bool(field, &event->total_known) ||
	    !read_string(field, event->peer, sizeof(event->peer), false) ||
	    !read_string(field, event->filename, sizeof(event->filename),
			 false) ||
	    !event->filename[0] ||
	    !read_string(field, event->path, sizeof(event->path), true) ||
	    (event->state == FPLINUX_SESSION_BLUETOOTH_COMPLETE ?
		     event->path[0] != '/' :
		     event->path[0]))
		return false;
	event->id = (uint32_t)id;
	return true;
}

int fplinux_bluetooth_event_receive(
	int fd, struct fplinux_session_bluetooth_event *event)
{
	uint8_t packet[EVENT_BYTES];
	struct fplinux_session_bluetooth_event decoded = { 0 };
	CborParser parser;
	CborValue root, field;
	size_t count;
	uint64_t state;
	ssize_t length = receive_packet(fd, packet, sizeof(packet));

	if (length <= 0)
		return (int)length;
	if (!enter_packet(packet, (size_t)length, &parser, &root, &field,
			  &count) ||
	    !read_unsigned(&field, FPLINUX_SESSION_BLUETOOTH_CLEARED, &state))
		goto invalid;
	decoded.state = (enum fplinux_session_bluetooth_state)state;
	if (state >= FPLINUX_SESSION_BLUETOOTH_OFFER) {
		if (count != TRANSFER_FIELDS ||
		    !read_transfer(&field, &decoded))
			goto invalid;
	} else if (count != 1) {
		goto invalid;
	}
	if (!finish_packet(&root, &field, packet + length))
		goto invalid;
	*event = decoded;
	return 1;
invalid:
	errno = EPROTO;
	return -1;
}

bool fplinux_bluetooth_command_send(
	int fd, const struct fplinux_bluetooth_receive_command *command)
{
	uint8_t packet[COMMAND_BYTES];
	CborEncoder encoder, fields;
	bool settings = command->type == FPLINUX_BLUETOOTH_RECEIVE_POLICY;

	cbor_encoder_init(&encoder, packet, sizeof(packet), 0);
	if ((!settings &&
	     (command->type != FPLINUX_BLUETOOTH_RECEIVE_DECISION ||
	      !command->id)) ||
	    cbor_encoder_create_array(&encoder, &fields, 3) != CborNoError ||
	    cbor_encode_uint(&fields, command->type) != CborNoError ||
	    cbor_encode_uint(&fields, settings ? command->previous_id :
						 command->id) != CborNoError ||
	    cbor_encode_boolean(&fields, command->accept) != CborNoError ||
	    cbor_encoder_close_container_checked(&encoder, &fields) !=
		    CborNoError) {
		errno = EINVAL;
		return false;
	}
	return send_packet(fd, packet,
			   cbor_encoder_get_buffer_size(&encoder, packet));
}

int fplinux_bluetooth_command_receive(
	int fd, struct fplinux_bluetooth_receive_command *command)
{
	uint8_t packet[COMMAND_BYTES];
	CborParser parser;
	CborValue root, field;
	size_t count;
	uint64_t type, id;
	bool accept;
	ssize_t length = receive_packet(fd, packet, sizeof(packet));

	if (length <= 0)
		return (int)length;
	if (!enter_packet(packet, (size_t)length, &parser, &root, &field,
			  &count) ||
	    count != 3 ||
	    !read_unsigned(&field, FPLINUX_BLUETOOTH_RECEIVE_DECISION, &type) ||
	    !read_unsigned(&field, UINT32_MAX, &id) ||
	    (type == FPLINUX_BLUETOOTH_RECEIVE_DECISION && !id) ||
	    !read_bool(&field, &accept) ||
	    !finish_packet(&root, &field, packet + length)) {
		errno = EPROTO;
		return -1;
	}
	*command = (struct fplinux_bluetooth_receive_command){
		.type = (enum fplinux_bluetooth_receive_command_type)type,
		.id = type == FPLINUX_BLUETOOTH_RECEIVE_DECISION ?
			      (uint32_t)id :
			      0,
		.previous_id = type == FPLINUX_BLUETOOTH_RECEIVE_POLICY ?
				       (uint32_t)id :
				       0,
		.accept = accept,
	};
	return 1;
}
