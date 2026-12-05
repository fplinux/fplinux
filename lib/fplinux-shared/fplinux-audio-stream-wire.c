// SPDX-License-Identifier: LGPL-2.1-or-later
#include "fplinux-audio-protocol.h"
#include "fplinux-audio-cbor.h"

#include <limits.h>

static const uint8_t stream_fields[] = {
	[FPLINUX_AUDIO_HELLO] = 1,  [FPLINUX_AUDIO_OPEN] = 3,
	[FPLINUX_AUDIO_OPENED] = 4, [FPLINUX_AUDIO_ERROR] = 2,
	[FPLINUX_AUDIO_CLOSE] = 2,  [FPLINUX_AUDIO_KICK] = 2,
	[FPLINUX_AUDIO_PAUSE] = 3,
};

static bool read_stream_field(CborValue *field, uint32_t *value)
{
	uint64_t number;

	if (!fplinux_audio_cbor_read_uint(field, 0, UINT32_MAX, &number))
		return false;
	*value = (uint32_t)number;
	return true;
}

static bool read_format(CborValue *field,
			struct fplinux_audio_stream_format *format)
{
	return read_stream_field(field, &format->rate) &&
	       read_stream_field(field, &format->channels);
}

static bool read_fields(CborValue *fields,
			struct fplinux_audio_message *message)
{
	uint64_t error;

	switch (message->type) {
	case FPLINUX_AUDIO_HELLO:
		return true;
	case FPLINUX_AUDIO_OPEN:
		return read_format(fields, &message->open);
	case FPLINUX_AUDIO_OPENED:
		return read_stream_field(fields, &message->opened.stream) &&
		       message->opened.stream &&
		       read_format(fields, &message->opened.format);
	case FPLINUX_AUDIO_ERROR:
		if (!fplinux_audio_cbor_read_uint(fields, 1, INT_MAX, &error))
			return false;
		message->error = (int)error;
		return true;
	case FPLINUX_AUDIO_CLOSE:
	case FPLINUX_AUDIO_KICK:
		return read_stream_field(fields, &message->stream);
	case FPLINUX_AUDIO_PAUSE:
		return read_stream_field(fields, &message->pause.stream) &&
		       fplinux_audio_cbor_read_bool(fields,
						    &message->pause.paused);
	default:
		return false;
	}
}

static bool write_format(CborEncoder *fields,
			 const struct fplinux_audio_stream_format *format)
{
	return !cbor_encode_uint(fields, format->rate) &&
	       !cbor_encode_uint(fields, format->channels);
}

static bool write_fields(CborEncoder *fields,
			 const struct fplinux_audio_message *message)
{
	switch (message->type) {
	case FPLINUX_AUDIO_HELLO:
		return true;
	case FPLINUX_AUDIO_OPEN:
		return write_format(fields, &message->open);
	case FPLINUX_AUDIO_OPENED:
		return message->opened.stream &&
		       !cbor_encode_uint(fields, message->opened.stream) &&
		       write_format(fields, &message->opened.format);
	case FPLINUX_AUDIO_ERROR:
		return message->error > 0 &&
		       !cbor_encode_uint(fields, message->error);
	case FPLINUX_AUDIO_CLOSE:
	case FPLINUX_AUDIO_KICK:
		return !cbor_encode_uint(fields, message->stream);
	case FPLINUX_AUDIO_PAUSE:
		return !cbor_encode_uint(fields, message->pause.stream) &&
		       !cbor_encode_boolean(fields, message->pause.paused);
	default:
		return false;
	}
}

size_t fplinux_audio_stream_encode(const struct fplinux_audio_message *message,
				   uint8_t *packet, size_t capacity)
{
	CborEncoder encoder, fields;
	unsigned int type = message->type;

	if (!type || type >= sizeof(stream_fields))
		return 0;
	cbor_encoder_init(&encoder, packet, capacity, 0);
	if (cbor_encoder_create_array(&encoder, &fields, stream_fields[type]) ||
	    cbor_encode_uint(&fields, type) ||
	    !write_fields(&fields, message) ||
	    cbor_encoder_close_container(&encoder, &fields))
		return 0;
	return cbor_encoder_get_buffer_size(&encoder, packet);
}

bool fplinux_audio_stream_decode(const uint8_t *packet, size_t size,
				 enum fplinux_audio_stream_direction direction,
				 struct fplinux_audio_message *message)
{
	CborParser parser;
	CborValue root, fields;
	uint64_t type;
	bool reply;

	if (!size || size > FPLINUX_AUDIO_STREAM_PACKET_BYTES ||
	    !fplinux_audio_cbor_read_array(packet, size, &parser, &root,
					   &fields) ||
	    !fplinux_audio_cbor_read_uint(&fields, 1, sizeof(stream_fields) - 1,
					  &type))
		return false;
	reply = type == FPLINUX_AUDIO_OPENED || type == FPLINUX_AUDIO_ERROR;
	if (reply != (direction == FPLINUX_AUDIO_STREAM_REPLY))
		return false;
	*message = (struct fplinux_audio_message){ .type = type };
	return read_fields(&fields, message) &&
	       fplinux_audio_cbor_read_end(&root, &fields, packet + size);
}
