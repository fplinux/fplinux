// SPDX-License-Identifier: LGPL-2.1-or-later
#include "fplinux-audio-status.h"
#include "fplinux-audio-cbor.h"

#include <errno.h>
#include <limits.h>
#include <sys/socket.h>

enum {
	STATUS_SNAPSHOT = 1,
	STATUS_FIELDS = 17,
	/* An array header, eight unsigned integers and nine booleans. */
	STATUS_PACKET_BYTES = 9 + 8 * 9 + 9,
};

static bool write_snapshot(CborEncoder *encoder,
			   const struct fplinux_audio_status *status)
{
	CborEncoder fields;

	return status->media_volume <= FPLINUX_AUDIO_VOLUME_MAX &&
	       status->alarm_volume <= FPLINUX_AUDIO_VOLUME_MAX &&
	       status->rate >= FPLINUX_AUDIO_RATE_MIN &&
	       status->rate <= FPLINUX_AUDIO_RATE_MAX &&
	       (unsigned int)status->route <= FPLINUX_AUDIO_ROUTE_BLUETOOTH &&
	       (unsigned int)status->applied_route <=
		       FPLINUX_AUDIO_ROUTE_BLUETOOTH &&
	       status->error >= 0 &&
	       !cbor_encoder_create_array(encoder, &fields, STATUS_FIELDS) &&
	       !cbor_encode_uint(&fields, STATUS_SNAPSHOT) &&
	       !cbor_encode_uint(&fields, status->media_volume) &&
	       !cbor_encode_uint(&fields, status->alarm_volume) &&
	       !cbor_encode_uint(&fields, status->rate) &&
	       !cbor_encode_uint(&fields, status->route) &&
	       !cbor_encode_uint(&fields, status->applied_route) &&
	       !cbor_encode_boolean(&fields, status->speaker) &&
	       !cbor_encode_boolean(&fields, status->headphones) &&
	       !cbor_encode_boolean(&fields, status->jack) &&
	       !cbor_encode_boolean(&fields, status->plugged) &&
	       !cbor_encode_boolean(&fields, status->fm) &&
	       !cbor_encode_boolean(&fields, status->fm_active) &&
	       !cbor_encode_boolean(&fields, status->clock) &&
	       !cbor_encode_boolean(&fields, status->foreground) &&
	       !cbor_encode_boolean(&fields, status->pcm) &&
	       !cbor_encode_uint(&fields, status->clipped) &&
	       !cbor_encode_uint(&fields, status->error) &&
	       !cbor_encoder_close_container_checked(encoder, &fields);
}

static bool read_snapshot(CborValue *fields,
			  struct fplinux_audio_status *status)
{
	uint64_t type, media, alarm, rate, route, applied, error;

	if (!fplinux_audio_cbor_read_uint(fields, STATUS_SNAPSHOT,
					  STATUS_SNAPSHOT, &type) ||
	    !fplinux_audio_cbor_read_uint(fields, 0, FPLINUX_AUDIO_VOLUME_MAX,
					  &media) ||
	    !fplinux_audio_cbor_read_uint(fields, 0, FPLINUX_AUDIO_VOLUME_MAX,
					  &alarm) ||
	    !fplinux_audio_cbor_read_uint(fields, FPLINUX_AUDIO_RATE_MIN,
					  FPLINUX_AUDIO_RATE_MAX, &rate) ||
	    !fplinux_audio_cbor_read_uint(
		    fields, 0, FPLINUX_AUDIO_ROUTE_BLUETOOTH, &route) ||
	    !fplinux_audio_cbor_read_uint(
		    fields, 0, FPLINUX_AUDIO_ROUTE_BLUETOOTH, &applied) ||
	    !fplinux_audio_cbor_read_bool(fields, &status->speaker) ||
	    !fplinux_audio_cbor_read_bool(fields, &status->headphones) ||
	    !fplinux_audio_cbor_read_bool(fields, &status->jack) ||
	    !fplinux_audio_cbor_read_bool(fields, &status->plugged) ||
	    !fplinux_audio_cbor_read_bool(fields, &status->fm) ||
	    !fplinux_audio_cbor_read_bool(fields, &status->fm_active) ||
	    !fplinux_audio_cbor_read_bool(fields, &status->clock) ||
	    !fplinux_audio_cbor_read_bool(fields, &status->foreground) ||
	    !fplinux_audio_cbor_read_bool(fields, &status->pcm) ||
	    !fplinux_audio_cbor_read_uint(fields, 0, UINT64_MAX,
					  &status->clipped) ||
	    !fplinux_audio_cbor_read_uint(fields, 0, INT_MAX, &error))
		return false;
	status->media_volume = media;
	status->alarm_volume = alarm;
	status->rate = rate;
	status->route = (enum fplinux_audio_route)route;
	status->applied_route = (enum fplinux_audio_route)applied;
	status->error = error;
	return true;
}

int fplinux_audio_status_send(int fd, const struct fplinux_audio_status *status)
{
	uint8_t packet[STATUS_PACKET_BYTES];
	CborEncoder encoder;
	size_t size;
	ssize_t bytes;

	cbor_encoder_init(&encoder, packet, sizeof(packet), 0);
	if (!write_snapshot(&encoder, status)) {
		errno = EINVAL;
		return -1;
	}
	size = cbor_encoder_get_buffer_size(&encoder, packet);
	bytes = send(fd, packet, size, MSG_DONTWAIT | MSG_NOSIGNAL);
	if (bytes == (ssize_t)size)
		return 0;
	if (bytes >= 0)
		errno = EIO;
	return -1;
}

int fplinux_audio_status_receive(int fd, struct fplinux_audio_status *status)
{
	struct fplinux_audio_status decoded = { 0 };
	uint8_t packet[STATUS_PACKET_BYTES];
	CborParser parser;
	CborValue root, fields;
	ssize_t bytes =
		recv(fd, packet, sizeof(packet), MSG_DONTWAIT | MSG_TRUNC);

	if (bytes < 0)
		return -1;
	if (!bytes || (size_t)bytes > sizeof(packet) ||
	    !fplinux_audio_cbor_read_array(packet, bytes, &parser, &root,
					   &fields) ||
	    !read_snapshot(&fields, &decoded) ||
	    !fplinux_audio_cbor_read_end(&root, &fields, packet + bytes)) {
		errno = EPROTO;
		return -1;
	}
	*status = decoded;
	return 0;
}
