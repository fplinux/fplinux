// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tinycbor/cbor.h>
#include <unistd.h>

#define FIELD_COUNT 7
#define PACKET_BYTES 256
#define FIELD_BYTES 33

static bool field_valid(size_t index, const char *field, size_t size)
{
	size_t minimum = 7, maximum = 15;

	if (index == 0)
		minimum = maximum = 32;
	else if (index == 3)
		minimum = maximum = 15;
	else if (index >= 5)
		minimum = maximum = 17;
	if (size < minimum || size > maximum)
		return false;
	for (size_t i = 0; i < size; i++) {
		char c = field[i];

		if (c >= '0' && c <= '9')
			continue;
		if ((index == 0 || index >= 5) && c >= 'a' && c <= 'f')
			continue;
		if ((index >= 1 && index <= 4 && c == '.') ||
		    (index >= 5 && c == ':'))
			continue;
		return false;
	}
	return true;
}

static bool read_address(const char *path, struct in_addr *address)
{
	uint8_t packet[PACKET_BYTES + 1];
	char field[FIELD_BYTES];
	CborParser parser;
	CborValue value, fields, next;
	FILE *file = fopen(path, "re");
	size_t length, count;
	bool complete;

	if (!file)
		return false;
	length = fread(packet, 1, sizeof(packet), file);
	complete = feof(file) && !ferror(file);
	if (fclose(file))
		return false;
	if (!complete ||
	    cbor_parser_init(packet, length, 0, &parser, &value) !=
		    CborNoError ||
	    !cbor_value_is_array(&value) ||
	    cbor_value_get_array_length(&value, &count) != CborNoError ||
	    count != FIELD_COUNT ||
	    cbor_value_enter_container(&value, &fields) != CborNoError)
		goto invalid;
	for (size_t i = 0; i < FIELD_COUNT; i++) {
		size_t size = sizeof(field);

		if (!cbor_value_is_text_string(&fields) ||
		    !cbor_value_is_length_known(&fields) ||
		    cbor_value_copy_text_string(&fields, field, &size, &next) !=
			    CborNoError ||
		    size >= sizeof(field) || !field_valid(i, field, size) ||
		    (i == 1 && inet_pton(AF_INET, field, address) != 1))
			goto invalid;
		fields = next;
	}
	if (!cbor_value_at_end(&fields) ||
	    cbor_value_leave_container(&value, &fields) != CborNoError ||
	    cbor_value_get_next_byte(&value) != packet + length)
		goto invalid;
	return true;
invalid:
	errno = EINVAL;
	return false;
}

static bool write_record(const char *path, char **fields)
{
	uint8_t packet[PACKET_BYTES];
	CborEncoder encoder, array;
	struct in_addr address;
	size_t length, written = 0;
	int fd, error = 0;

	cbor_encoder_init(&encoder, packet, sizeof(packet), 0);
	if (cbor_encoder_create_array(&encoder, &array, FIELD_COUNT) !=
	    CborNoError)
		goto invalid;
	for (size_t i = 0; i < FIELD_COUNT; i++) {
		if (!field_valid(i, fields[i], strlen(fields[i])) ||
		    (i == 1 && inet_pton(AF_INET, fields[i], &address) != 1) ||
		    cbor_encode_text_stringz(&array, fields[i]) != CborNoError)
			goto invalid;
	}
	if (cbor_encoder_close_container(&encoder, &array) != CborNoError)
		goto invalid;
	length = cbor_encoder_get_buffer_size(&encoder, packet);
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0)
		return false;
	while (written < length) {
		ssize_t n = write(fd, packet + written, length - written);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			error = n < 0 ? errno : EIO;
			break;
		}
		written += (size_t)n;
	}
	if (close(fd) < 0 && !error)
		error = errno;
	if (!error)
		return true;
	unlink(path);
	errno = error;
	return false;
invalid:
	errno = EINVAL;
	return false;
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "read")) {
		struct in_addr address;
		char text[INET_ADDRSTRLEN];

		if (read_address(argv[2], &address) &&
		    inet_ntop(AF_INET, &address, text, sizeof(text)) &&
		    puts(text) >= 0)
			return 0;
	} else if (argc == 10 && !strcmp(argv[1], "write")) {
		if (write_record(argv[2], &argv[3]))
			return 0;
	} else {
		fputs("Usage: usb-session-record read FILE | write FILE FIELDS...\n",
		      stderr);
		return 2;
	}
	perror("usb-session-record");
	return 1;
}
