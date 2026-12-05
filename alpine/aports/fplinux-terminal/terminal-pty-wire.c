/* SPDX-License-Identifier: GPL-2.0-only */
#include "terminal-pty-wire.h"

#include <errno.h>
#include <limits.h>
#include <string.h>
#include <tinycbor/cbor.h>
#include <unistd.h>

void fplinux_terminal_pty_write_report(
	int fd, enum fplinux_terminal_pty_report_type type, int value)
{
	uint8_t packet[FPLINUX_TERMINAL_PTY_REPORT_BYTES];
	CborEncoder encoder, fields;
	size_t length;

	cbor_encoder_init(&encoder, packet, sizeof(packet), 0);
	if (cbor_encoder_create_array(&encoder, &fields, 2) ||
	    cbor_encode_uint(&fields, type) ||
	    cbor_encode_uint(&fields, value) ||
	    cbor_encoder_close_container_checked(&encoder, &fields))
		return;
	length = cbor_encoder_get_buffer_size(&encoder, packet);

	/* Each blocking pipe write is atomic because the report fits in PIPE_BUF. */
	while (write(fd, packet, length) < 0 && errno == EINTR)
		;
}

static CborError read_uint(CborValue *fields, uint64_t *value)
{
	CborError error;

	if (!cbor_value_is_unsigned_integer(fields))
		return CborErrorIllegalType;
	error = cbor_value_get_uint64(fields, value);
	return error ? error : cbor_value_advance_fixed(fields);
}

static CborError decode_report(const uint8_t *packet, size_t length,
			       struct fplinux_terminal_pty_report *report,
			       size_t *consumed)
{
	CborParser parser;
	CborValue root, fields;
	CborError error;
	uint64_t type, value;
	size_t count;

	error = cbor_parser_init(packet, length, 0, &parser, &root);
	if (error)
		return error;
	if (!cbor_value_is_array(&root) ||
	    cbor_value_get_array_length(&root, &count) || count != 2)
		return CborErrorIllegalType;

	error = cbor_value_enter_container(&root, &fields);
	if (!error)
		error = read_uint(&fields, &type);
	if (!error)
		error = read_uint(&fields, &value);
	if (!error)
		error = cbor_value_leave_container(&root, &fields);
	if (error)
		return error;
	if (type > FPLINUX_TERMINAL_PTY_SETUP || value > INT_MAX ||
	    (!value && (type == FPLINUX_TERMINAL_PTY_READY ||
			type == FPLINUX_TERMINAL_PTY_ERROR)))
		return CborErrorIllegalType;

	*consumed = cbor_value_get_next_byte(&root) - packet;
	*report = (struct fplinux_terminal_pty_report){ .type = type,
							.value = value };
	return CborNoError;
}

int fplinux_terminal_pty_read_report(
	int fd, struct fplinux_terminal_pty_report_reader *reader,
	struct fplinux_terminal_pty_report *report)
{
	for (;;) {
		ssize_t count;

		if (reader->length) {
			size_t consumed;
			CborError error = decode_report(reader->pending,
							reader->length, report,
							&consumed);

			if (!error) {
				reader->length -= consumed;
				memmove(reader->pending,
					reader->pending + consumed,
					reader->length);
				return 1;
			}
			if (error != CborErrorUnexpectedEOF ||
			    reader->length == sizeof(reader->pending))
				break;
		}

		do {
			count = read(fd, reader->pending + reader->length,
				     sizeof(reader->pending) - reader->length);
		} while (count < 0 && errno == EINTR);
		if (count < 0 || (!count && !reader->length))
			return (int)count;
		if (!count)
			break;
		reader->length += count;
	}

	errno = EPROTO;
	return -1;
}
