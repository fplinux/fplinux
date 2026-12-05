// SPDX-License-Identifier: LGPL-2.1-or-later
#include "fplinux-audio-control.h"
#include "fplinux-audio-cbor.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>

/* The widest record is an array header and four unsigned integers. */
#define CONTROL_PACKET_BYTES (5 * 9)
#define CONTROL_ERROR_MAX 4095
#define BLUETOOTH_ADDRESS_LENGTH (FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES - 1)

static const uint8_t control_fields[] = {
	[FPLINUX_AUDIO_SET_VOLUME] = 3,
	[FPLINUX_AUDIO_SET_OUTPUT] = 2,
	[FPLINUX_AUDIO_CONTROL_APP] = 4,
	[FPLINUX_AUDIO_CONTROL_CLOCK] = 3,
	[FPLINUX_AUDIO_CONTROL_GONE] = 2,
	[FPLINUX_AUDIO_CONTROL_ELIGIBLE] = 3,
	[FPLINUX_AUDIO_CONTROL_SYNC] = 1,
	[FPLINUX_AUDIO_VOLUME_APPLIED] = 3,
	[FPLINUX_AUDIO_OUTPUT_APPLIED] = 2,
	[FPLINUX_AUDIO_OUTPUT_ERROR] = 2,
	[FPLINUX_AUDIO_CONTROL_ACTIVITY] = 4,
	[FPLINUX_AUDIO_SET_BLUETOOTH] = 2,
	[FPLINUX_AUDIO_BLUETOOTH_LOST] = 1,
	[FPLINUX_AUDIO_HEADPHONE_JACK] = 2,
};

static const char *const route_names[] = {
	[FPLINUX_AUDIO_ROUTE_AUTO] = "AUTO",
	[FPLINUX_AUDIO_ROUTE_SPEAKER] = "SPEAKER",
	[FPLINUX_AUDIO_ROUTE_HEADPHONES] = "HEADPHONES",
	[FPLINUX_AUDIO_ROUTE_BLUETOOTH] = "BLUETOOTH",
};

const char *fplinux_audio_route_name(enum fplinux_audio_route route)
{
	if ((unsigned int)route >= sizeof(route_names) / sizeof(route_names[0]))
		return NULL;
	return route_names[route];
}

bool fplinux_audio_route_parse(const char *name,
			       enum fplinux_audio_route *route)
{
	for (unsigned int i = 0;
	     i < sizeof(route_names) / sizeof(route_names[0]); ++i)
		if (!strcmp(name, route_names[i])) {
			*route = i;
			return true;
		}
	return false;
}

static bool read_pid(CborValue *field, pid_t *pid)
{
	uint64_t value;

	if (!fplinux_audio_cbor_read_uint(field, 1, INT32_MAX, &value) ||
	    (uintmax_t)(pid_t)value != value)
		return false;
	*pid = (pid_t)value;
	return true;
}

static bool read_uid(CborValue *field, uid_t *uid)
{
	uint64_t value;

	if (!fplinux_audio_cbor_read_uint(field, 0, UINT32_MAX - 1, &value) ||
	    (uintmax_t)(uid_t)value != value || (uid_t)value == (uid_t)-1)
		return false;
	*uid = (uid_t)value;
	return true;
}

static bool write_pid(CborEncoder *fields, pid_t pid)
{
	return pid > 0 && (uintmax_t)pid <= INT32_MAX &&
	       !cbor_encode_uint(fields, pid);
}

static bool write_uid(CborEncoder *fields, uid_t uid)
{
	uint32_t value = (uint32_t)uid;

	return (uid_t)value == uid && uid != (uid_t)-1 && value != UINT32_MAX &&
	       !cbor_encode_uint(fields, value);
}

static unsigned int route_limit(enum fplinux_audio_control_type type)
{
	return type == FPLINUX_AUDIO_SET_OUTPUT ?
		       FPLINUX_AUDIO_ROUTE_HEADPHONES :
		       FPLINUX_AUDIO_ROUTE_BLUETOOTH;
}

static bool read_address(CborValue *field, char *address)
{
	CborValue next;
	size_t length = FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES;

	if (!cbor_value_is_text_string(field) ||
	    !cbor_value_is_length_known(field) ||
	    cbor_value_copy_text_string(field, address, &length, &next) ||
	    length != BLUETOOTH_ADDRESS_LENGTH)
		return false;
	address[length] = '\0';
	*field = next;
	return fplinux_audio_bluetooth_address_valid(address);
}

static bool write_fields(CborEncoder *fields,
			 const struct fplinux_audio_control *message)
{
	switch (message->type) {
	case FPLINUX_AUDIO_SET_VOLUME:
	case FPLINUX_AUDIO_VOLUME_APPLIED:
		return (message->volume.class == FPLINUX_AUDIO_MEDIA ||
			message->volume.class == FPLINUX_AUDIO_ALARM) &&
		       message->volume.level <= FPLINUX_AUDIO_VOLUME_MAX &&
		       !cbor_encode_uint(fields, message->volume.class) &&
		       !cbor_encode_uint(fields, message->volume.level);
	case FPLINUX_AUDIO_SET_OUTPUT:
	case FPLINUX_AUDIO_OUTPUT_APPLIED:
		return (unsigned int)message->route <=
			       route_limit(message->type) &&
		       !cbor_encode_uint(fields, message->route);
	case FPLINUX_AUDIO_CONTROL_APP:
		return write_pid(fields, message->app.pid) &&
		       write_uid(fields, message->app.uid) &&
		       !cbor_encode_boolean(fields, message->app.background);
	case FPLINUX_AUDIO_CONTROL_CLOCK:
		return write_pid(fields, message->clock.pid) &&
		       write_uid(fields, message->clock.uid);
	case FPLINUX_AUDIO_CONTROL_GONE:
		return write_pid(fields, message->gone);
	case FPLINUX_AUDIO_CONTROL_ELIGIBLE:
		return write_pid(fields, message->eligible.pid) &&
		       !cbor_encode_boolean(fields, message->eligible.enabled);
	case FPLINUX_AUDIO_CONTROL_SYNC:
	case FPLINUX_AUDIO_BLUETOOTH_LOST:
		return true;
	case FPLINUX_AUDIO_HEADPHONE_JACK:
		return !cbor_encode_boolean(fields,
					    message->headphones_plugged);
	case FPLINUX_AUDIO_SET_BLUETOOTH:
		return fplinux_audio_bluetooth_address_valid(
			       message->bluetooth_address) &&
		       !cbor_encode_text_string(fields,
						message->bluetooth_address,
						BLUETOOTH_ADDRESS_LENGTH);
	case FPLINUX_AUDIO_OUTPUT_ERROR:
		return message->error > 0 &&
		       message->error <= CONTROL_ERROR_MAX &&
		       !cbor_encode_uint(fields, message->error);
	case FPLINUX_AUDIO_CONTROL_ACTIVITY:
		return (unsigned int)message->activity.state <=
			       FPLINUX_AUDIO_ACTIVITY_PLAYING &&
		       write_pid(fields, message->activity.pid) &&
		       write_uid(fields, message->activity.uid) &&
		       !cbor_encode_uint(fields, message->activity.state);
	}
	return false;
}

static bool read_fields(CborValue *fields,
			struct fplinux_audio_control *message)
{
	uint64_t value, level;

	switch (message->type) {
	case FPLINUX_AUDIO_SET_VOLUME:
	case FPLINUX_AUDIO_VOLUME_APPLIED:
		if (!fplinux_audio_cbor_read_uint(fields, FPLINUX_AUDIO_MEDIA,
						  FPLINUX_AUDIO_ALARM,
						  &value) ||
		    !fplinux_audio_cbor_read_uint(
			    fields, 0, FPLINUX_AUDIO_VOLUME_MAX, &level))
			return false;
		message->volume.class = (enum fplinux_audio_class)value;
		message->volume.level = level;
		return true;
	case FPLINUX_AUDIO_SET_OUTPUT:
	case FPLINUX_AUDIO_OUTPUT_APPLIED:
		if (!fplinux_audio_cbor_read_uint(
			    fields, 0, route_limit(message->type), &value))
			return false;
		message->route = (enum fplinux_audio_route)value;
		return true;
	case FPLINUX_AUDIO_CONTROL_APP:
		return read_pid(fields, &message->app.pid) &&
		       read_uid(fields, &message->app.uid) &&
		       fplinux_audio_cbor_read_bool(fields,
						    &message->app.background);
	case FPLINUX_AUDIO_CONTROL_CLOCK:
		return read_pid(fields, &message->clock.pid) &&
		       read_uid(fields, &message->clock.uid);
	case FPLINUX_AUDIO_CONTROL_GONE:
		return read_pid(fields, &message->gone);
	case FPLINUX_AUDIO_CONTROL_ELIGIBLE:
		return read_pid(fields, &message->eligible.pid) &&
		       fplinux_audio_cbor_read_bool(fields,
						    &message->eligible.enabled);
	case FPLINUX_AUDIO_CONTROL_SYNC:
	case FPLINUX_AUDIO_BLUETOOTH_LOST:
		return true;
	case FPLINUX_AUDIO_HEADPHONE_JACK:
		return fplinux_audio_cbor_read_bool(
			fields, &message->headphones_plugged);
	case FPLINUX_AUDIO_SET_BLUETOOTH:
		return read_address(fields, message->bluetooth_address);
	case FPLINUX_AUDIO_OUTPUT_ERROR:
		if (!fplinux_audio_cbor_read_uint(fields, 1, CONTROL_ERROR_MAX,
						  &value))
			return false;
		message->error = value;
		return true;
	case FPLINUX_AUDIO_CONTROL_ACTIVITY:
		if (!read_pid(fields, &message->activity.pid) ||
		    !read_uid(fields, &message->activity.uid) ||
		    !fplinux_audio_cbor_read_uint(
			    fields, 0, FPLINUX_AUDIO_ACTIVITY_PLAYING, &value))
			return false;
		message->activity.state = (enum fplinux_audio_activity)value;
		return true;
	}
	return false;
}

static enum fplinux_audio_control_direction
control_direction(enum fplinux_audio_control_type type)
{
	if (type <= FPLINUX_AUDIO_CONTROL_SYNC ||
	    type == FPLINUX_AUDIO_SET_BLUETOOTH)
		return FPLINUX_AUDIO_TO_SERVICE;
	return FPLINUX_AUDIO_TO_MANAGER;
}

int fplinux_audio_control_send(int fd,
			       const struct fplinux_audio_control *message)
{
	uint8_t packet[CONTROL_PACKET_BYTES];
	unsigned int type = message->type;
	CborEncoder encoder, fields;
	ssize_t bytes;
	size_t size;

	cbor_encoder_init(&encoder, packet, sizeof(packet), 0);
	if (type >= sizeof(control_fields) || !control_fields[type] ||
	    cbor_encoder_create_array(&encoder, &fields,
				      control_fields[type]) ||
	    cbor_encode_uint(&fields, type) ||
	    !write_fields(&fields, message) ||
	    cbor_encoder_close_container_checked(&encoder, &fields)) {
		errno = EINVAL;
		return -1;
	}
	size = cbor_encoder_get_buffer_size(&encoder, packet);
	do {
		bytes = send(fd, packet, size, MSG_DONTWAIT | MSG_NOSIGNAL);
	} while (bytes < 0 && errno == EINTR);
	if (bytes == (ssize_t)size)
		return 0;
	if (bytes >= 0)
		errno = EIO;
	return -1;
}

int fplinux_audio_control_receive(int fd,
				  enum fplinux_audio_control_direction direction,
				  struct fplinux_audio_control *message)
{
	struct fplinux_audio_control decoded = { 0 };
	uint8_t packet[CONTROL_PACKET_BYTES];
	CborParser parser;
	CborValue root, fields;
	uint64_t type;
	ssize_t bytes =
		recv(fd, packet, sizeof(packet), MSG_DONTWAIT | MSG_TRUNC);

	if (bytes <= 0)
		return (int)bytes;
	if ((size_t)bytes > sizeof(packet) ||
	    !fplinux_audio_cbor_read_array(packet, bytes, &parser, &root,
					   &fields) ||
	    !fplinux_audio_cbor_read_uint(&fields, 1,
					  sizeof(control_fields) - 1, &type) ||
	    control_direction(type) != direction)
		goto invalid;
	decoded.type = (enum fplinux_audio_control_type)type;
	if (!read_fields(&fields, &decoded) ||
	    !fplinux_audio_cbor_read_end(&root, &fields, packet + bytes))
		goto invalid;
	*message = decoded;
	return 1;

invalid:
	errno = EPROTO;
	return -1;
}
