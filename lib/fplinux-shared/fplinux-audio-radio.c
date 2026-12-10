// SPDX-License-Identifier: LGPL-2.1-or-later
#include "fplinux-audio-radio.h"
#include "fplinux-audio-cbor.h"

#include <errno.h>
#include <limits.h>
#include <sys/socket.h>

/* Array headers, type, 206 uint16 frequencies and an errno. */
#define RADIO_PACKET_BYTES (16 + 3 * FPLINUX_AUDIO_FM_CHANNEL_COUNT)

static const uint8_t radio_fields[] = {
	[FPLINUX_AUDIO_RADIO_SCAN] = 1,	   [FPLINUX_AUDIO_RADIO_PLAY] = 2,
	[FPLINUX_AUDIO_RADIO_READY] = 1,   [FPLINUX_AUDIO_RADIO_ERROR] = 2,
	[FPLINUX_AUDIO_RADIO_SCANNED] = 3, [FPLINUX_AUDIO_RADIO_SEEK] = 3,
	[FPLINUX_AUDIO_RADIO_FOUND] = 2,   [FPLINUX_AUDIO_RADIO_CANCEL] = 1,
};

int fplinux_audio_radio_send(int fd, const struct fplinux_audio_radio *message)
{
	uint8_t packet[RADIO_PACKET_BYTES];
	CborEncoder encoder, fields, frequencies;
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
	case FPLINUX_AUDIO_RADIO_FOUND:
		if (message->frequency < FPLINUX_AUDIO_FM_LOW_100KHZ ||
		    message->frequency > FPLINUX_AUDIO_FM_HIGH_100KHZ ||
		    cbor_encode_uint(&fields, message->frequency))
			goto invalid;
		break;
	case FPLINUX_AUDIO_RADIO_SEEK:
		if (message->seek.frequency < FPLINUX_AUDIO_FM_LOW_100KHZ ||
		    message->seek.frequency > FPLINUX_AUDIO_FM_HIGH_100KHZ ||
		    message->seek.upward > 1 ||
		    cbor_encode_uint(&fields, message->seek.frequency) ||
		    cbor_encode_uint(&fields, message->seek.upward))
			goto invalid;
		break;
	case FPLINUX_AUDIO_RADIO_ERROR:
		if (message->error <= 0 ||
		    cbor_encode_uint(&fields, message->error))
			goto invalid;
		break;
	case FPLINUX_AUDIO_RADIO_SCANNED:
		if (message->scanned.count > FPLINUX_AUDIO_FM_CHANNEL_COUNT ||
		    cbor_encoder_create_array(&fields, &frequencies,
					      message->scanned.count))
			goto invalid;
		for (unsigned int i = 0; i < message->scanned.count; ++i) {
			unsigned int frequency =
				message->scanned.frequencies[i];

			if (frequency < FPLINUX_AUDIO_FM_LOW_100KHZ ||
			    frequency > FPLINUX_AUDIO_FM_HIGH_100KHZ ||
			    cbor_encode_uint(&frequencies, frequency))
				goto invalid;
		}
		if (cbor_encoder_close_container(&fields, &frequencies) ||
		    message->scanned.error < 0 ||
		    cbor_encode_uint(&fields, message->scanned.error))
			goto invalid;
		break;
	case FPLINUX_AUDIO_RADIO_SCAN:
	case FPLINUX_AUDIO_RADIO_READY:
	case FPLINUX_AUDIO_RADIO_CANCEL:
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
	CborValue root, fields, frequencies;
	uint64_t type, value;
	size_t count;

	if (bytes <= 0)
		return (int)bytes;
	if ((size_t)bytes > sizeof(packet) ||
	    !fplinux_audio_cbor_read_array(packet, bytes, &parser, &root,
					   &fields) ||
	    !fplinux_audio_cbor_read_uint(&fields, 1, sizeof(radio_fields) - 1,
					  &type) ||
	    (direction == FPLINUX_AUDIO_RADIO_REQUEST) !=
		    (type == FPLINUX_AUDIO_RADIO_SCAN ||
		     type == FPLINUX_AUDIO_RADIO_PLAY ||
		     type == FPLINUX_AUDIO_RADIO_SEEK ||
		     type == FPLINUX_AUDIO_RADIO_CANCEL))
		goto invalid;
	*message = (struct fplinux_audio_radio){ .type = type };
	if (type == FPLINUX_AUDIO_RADIO_PLAY ||
	    type == FPLINUX_AUDIO_RADIO_FOUND) {
		if (!fplinux_audio_cbor_read_uint(
			    &fields, FPLINUX_AUDIO_FM_LOW_100KHZ,
			    FPLINUX_AUDIO_FM_HIGH_100KHZ, &value))
			goto invalid;
		message->frequency = (unsigned int)value;
	} else if (type == FPLINUX_AUDIO_RADIO_SEEK) {
		if (!fplinux_audio_cbor_read_uint(
			    &fields, FPLINUX_AUDIO_FM_LOW_100KHZ,
			    FPLINUX_AUDIO_FM_HIGH_100KHZ, &value))
			goto invalid;
		message->seek.frequency = (unsigned int)value;
		if (!fplinux_audio_cbor_read_uint(&fields, 0, 1, &value))
			goto invalid;
		message->seek.upward = (unsigned int)value;
	} else if (type == FPLINUX_AUDIO_RADIO_ERROR) {
		if (!fplinux_audio_cbor_read_uint(&fields, 1, INT_MAX, &value))
			goto invalid;
		message->error = (int)value;
	} else if (type == FPLINUX_AUDIO_RADIO_SCANNED) {
		if (!cbor_value_is_array(&fields) ||
		    !cbor_value_is_length_known(&fields) ||
		    cbor_value_get_array_length(&fields, &count) ||
		    count > FPLINUX_AUDIO_FM_CHANNEL_COUNT ||
		    cbor_value_enter_container(&fields, &frequencies))
			goto invalid;
		for (size_t i = 0; i < count; ++i) {
			if (!fplinux_audio_cbor_read_uint(
				    &frequencies, FPLINUX_AUDIO_FM_LOW_100KHZ,
				    FPLINUX_AUDIO_FM_HIGH_100KHZ, &value))
				goto invalid;
			message->scanned.frequencies[i] = (unsigned int)value;
		}
		message->scanned.count = (unsigned int)count;
		if (!cbor_value_at_end(&frequencies) ||
		    cbor_value_leave_container(&fields, &frequencies) ||
		    !fplinux_audio_cbor_read_uint(&fields, 0, INT_MAX, &value))
			goto invalid;
		message->scanned.error = (int)value;
	}
	if (fplinux_audio_cbor_read_end(&root, &fields, packet + bytes))
		return 1;

invalid:
	errno = EPROTO;
	return -1;
}
