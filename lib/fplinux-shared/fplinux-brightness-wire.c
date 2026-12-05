// SPDX-License-Identifier: GPL-2.0-only
#include "fplinux-brightness-wire.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <sys/socket.h>
#include <tinycbor/cbor.h>

/* The array header, operation and optional value each take at most 9 bytes. */
#define PACKET_CAPACITY (3 * 9)

static size_t encode(uint8_t *packet,
		     const struct fplinux_brightness_message *message)
{
	CborEncoder encoder, fields;
	uint64_t value = 0;
	size_t count = 1;

	switch (message->type) {
	case FPLINUX_BRIGHTNESS_SET:
	case FPLINUX_BRIGHTNESS_SHOW:
	case FPLINUX_BRIGHTNESS_LEVEL:
		if (message->level > FPLINUX_BRIGHTNESS_LEVEL_MAX)
			return 0;
		value = message->level;
		count = 2;
		break;
	case FPLINUX_BRIGHTNESS_ERROR:
		if (message->error <= 0)
			return 0;
		value = message->error;
		count = 2;
		break;
	case FPLINUX_BRIGHTNESS_GET:
	case FPLINUX_BRIGHTNESS_CLAIM:
	case FPLINUX_BRIGHTNESS_RELEASE:
	case FPLINUX_BRIGHTNESS_OK:
		break;
	default:
		return 0;
	}

	cbor_encoder_init(&encoder, packet, PACKET_CAPACITY, 0);
	if (cbor_encoder_create_array(&encoder, &fields, count) ||
	    cbor_encode_uint(&fields, message->type) ||
	    (count == 2 && cbor_encode_uint(&fields, value)) ||
	    cbor_encoder_close_container_checked(&encoder, &fields))
		return 0;
	return cbor_encoder_get_buffer_size(&encoder, packet);
}

static bool read_uint(CborValue *fields, uint64_t *value)
{
	return cbor_value_is_unsigned_integer(fields) &&
	       !cbor_value_get_uint64(fields, value) &&
	       !cbor_value_advance_fixed(fields);
}

static bool decode(const uint8_t *packet, size_t size,
		   enum fplinux_brightness_direction direction,
		   struct fplinux_brightness_message *message)
{
	struct fplinux_brightness_message decoded = { 0 };
	CborParser parser;
	CborValue root, fields;
	uint64_t type, value;

	if (cbor_parser_init(packet, size, 0, &parser, &root) ||
	    !cbor_value_is_array(&root) || !cbor_value_is_length_known(&root) ||
	    cbor_value_enter_container(&root, &fields) ||
	    !read_uint(&fields, &type) || type < FPLINUX_BRIGHTNESS_GET ||
	    type > FPLINUX_BRIGHTNESS_ERROR ||
	    (direction == FPLINUX_BRIGHTNESS_REQUEST) !=
		    (type <= FPLINUX_BRIGHTNESS_RELEASE))
		return false;

	decoded.type = type;
	switch (decoded.type) {
	case FPLINUX_BRIGHTNESS_SET:
	case FPLINUX_BRIGHTNESS_SHOW:
	case FPLINUX_BRIGHTNESS_LEVEL:
		if (!read_uint(&fields, &value) ||
		    value > FPLINUX_BRIGHTNESS_LEVEL_MAX)
			return false;
		decoded.level = value;
		break;
	case FPLINUX_BRIGHTNESS_ERROR:
		if (!read_uint(&fields, &value) || !value || value > INT_MAX)
			return false;
		decoded.error = value;
		break;
	default:
		break;
	}
	if (!cbor_value_at_end(&fields) ||
	    cbor_value_leave_container(&root, &fields) ||
	    cbor_value_get_next_byte(&root) != packet + size)
		return false;

	*message = decoded;
	return true;
}

int fplinux_brightness_wire_send(
	int fd, const struct fplinux_brightness_message *message)
{
	uint8_t packet[PACKET_CAPACITY];
	size_t size = encode(packet, message);
	ssize_t bytes;

	if (!size) {
		errno = EINVAL;
		return -1;
	}
	do {
		bytes = send(fd, packet, size, MSG_NOSIGNAL);
	} while (bytes < 0 && errno == EINTR);
	if (bytes == (ssize_t)size)
		return 0;
	if (bytes >= 0)
		errno = EIO;
	return -1;
}

int fplinux_brightness_wire_receive(int fd,
				    enum fplinux_brightness_direction direction,
				    struct fplinux_brightness_message *message)
{
	uint8_t packet[PACKET_CAPACITY];
	struct iovec buffer = { .iov_base = packet, .iov_len = sizeof(packet) };
	struct msghdr header = { .msg_iov = &buffer, .msg_iovlen = 1 };
	ssize_t bytes = recvmsg(fd, &header, 0);

	if (bytes < 0)
		return (int)bytes;
	/* The kernel discards ancillary data when no control buffer is given. */
	if (header.msg_flags & (MSG_TRUNC | MSG_CTRUNC) ||
	    (bytes && !decode(packet, bytes, direction, message))) {
		errno = EPROTO;
		return -1;
	}
	return bytes > 0;
}
