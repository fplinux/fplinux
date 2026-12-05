// SPDX-License-Identifier: LGPL-2.1-or-later
#include "fplinux-audio-radio.h"
#include "fplinux-audio-cbor.h"

#include <errno.h>
#include <limits.h>
#include <sys/socket.h>

/* An array header and up to two unsigned integers. */
#define RADIO_PACKET_BYTES (3 * 9)

static const uint8_t radio_fields[] = {
	[FPLINUX_AUDIO_RADIO_SCAN] = 1,
	[FPLINUX_AUDIO_RADIO_PLAY] = 2,
	[FPLINUX_AUDIO_RADIO_READY] = 1,
	[FPLINUX_AUDIO_RADIO_ERROR] = 2,
};

int fplinux_audio_radio_send(int fd, const struct fplinux_audio_radio *message)
{
	uint8_t packet[RADIO_PACKET_BYTES];
	CborEncoder encoder, fields;
	unsigned int type = message->type;
	ssize_t bytes;
	size_t size;

	if (!type || type >= sizeof(radio_fields))
		goto invalid;
	cbor_encoder_init(&encoder, packet, sizeof(packet), 0);
	if (cbor_encoder_create_array(&encoder, &fields, radio_fields[type]) ||
	    cbor_encode_uint(&fields, type))
		goto invalid;

	switch (message->type) {
	case FPLINUX_AUDIO_RADIO_PLAY:
		if (message->frequency < FPLINUX_AUDIO_FM_LOW_100KHZ ||
		    message->frequency > FPLINUX_AUDIO_FM_HIGH_100KHZ ||
		    cbor_encode_uint(&fields, message->frequency))
			goto invalid;
		break;
	case FPLINUX_AUDIO_RADIO_ERROR:
		if (message->error <= 0 ||
		    cbor_encode_uint(&fields, message->error))
			goto invalid;
		break;
	case FPLINUX_AUDIO_RADIO_SCAN:
	case FPLINUX_AUDIO_RADIO_READY:
		break;
	}
	if (cbor_encoder_close_container(&encoder, &fields))
		goto invalid;
	size = cbor_encoder_get_buffer_size(&encoder, packet);
	bytes = send(fd, packet, size, MSG_NOSIGNAL);
	if (bytes == (ssize_t)size)
		return 0;
	if (bytes >= 0)
		errno = EIO;
	return -1;

invalid:
	errno = EINVAL;
	return -1;
}

int fplinux_audio_radio_receive(int fd,
				enum fplinux_audio_radio_direction direction,
				struct fplinux_audio_radio *message)
{
	uint8_t packet[RADIO_PACKET_BYTES];
	ssize_t bytes = recv(fd, packet, sizeof(packet), MSG_TRUNC);
	CborParser parser;
	CborValue root, fields;
	uint64_t type, value;

	if (bytes <= 0)
		return (int)bytes;
	if ((size_t)bytes > sizeof(packet) ||
	    !fplinux_audio_cbor_read_array(packet, bytes, &parser, &root,
					   &fields) ||
	    !fplinux_audio_cbor_read_uint(&fields, 1, sizeof(radio_fields) - 1,
					  &type) ||
	    (direction == FPLINUX_AUDIO_RADIO_REQUEST) !=
		    (type <= FPLINUX_AUDIO_RADIO_PLAY))
		goto invalid;
	*message = (struct fplinux_audio_radio){ .type = type };
	if (type == FPLINUX_AUDIO_RADIO_PLAY) {
		if (!fplinux_audio_cbor_read_uint(
			    &fields, FPLINUX_AUDIO_FM_LOW_100KHZ,
			    FPLINUX_AUDIO_FM_HIGH_100KHZ, &value))
			goto invalid;
		message->frequency = (unsigned int)value;
	} else if (type == FPLINUX_AUDIO_RADIO_ERROR) {
		if (!fplinux_audio_cbor_read_uint(&fields, 1, INT_MAX, &value))
			goto invalid;
		message->error = (int)value;
	}
	if (fplinux_audio_cbor_read_end(&root, &fields, packet + bytes))
		return 1;

invalid:
	errno = EPROTO;
	return -1;
}
