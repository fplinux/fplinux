/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "session-wifi-dhcp-records.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <tinycbor/cbor.h>
#include <unistd.h>

#define DHCP_CIDR_BYTES (INET_ADDRSTRLEN + sizeof("/32") - 1)

struct dhcp_record {
	uint8_t *data;
	size_t size;
	CborParser parser;
	CborValue value;
};

static bool is_ipv4(const char *text)
{
	struct in_addr address;

	return inet_pton(AF_INET, text, &address) == 1;
}

static bool parse_uint(const char *text, uint32_t limit, uint32_t *number)
{
	unsigned long parsed;

	if (!*text || text[strspn(text, "0123456789")])
		return false;
	errno = 0;
	parsed = strtoul(text, NULL, 10);
	if (errno || parsed > limit)
		return false;
	*number = (uint32_t)parsed;
	return true;
}

static bool is_cidr(const char *text)
{
	char address[INET_ADDRSTRLEN];
	const char *slash = strchr(text, '/');
	size_t length;
	uint32_t prefix;

	if (!slash)
		return false;
	length = (size_t)(slash - text);
	if (length >= sizeof(address) || (slash[1] == '0' && slash[2]) ||
	    !parse_uint(slash + 1, 32, &prefix))
		return false;
	memcpy(address, text, length);
	address[length] = '\0';
	return is_ipv4(address);
}

static bool is_destination(const char *text)
{
	return !strcmp(text, "default") || is_cidr(text);
}

static bool record_open(const char *path, struct dhcp_record *record)
{
	struct stat info;
	FILE *file = fopen(path, "re");
	uint8_t *data = NULL;
	size_t size;
	int error;

	if (!file)
		return false;
	if (fstat(fileno(file), &info) < 0)
		goto fail;
	if (info.st_size <= 0 || (uintmax_t)info.st_size > SIZE_MAX) {
		errno = EINVAL;
		goto fail;
	}
	size = (size_t)info.st_size;
	data = malloc(size);
	if (!data)
		goto fail;
	if (fread(data, 1, size, file) != size || fgetc(file) != EOF ||
	    ferror(file) ||
	    cbor_parser_init(data, size, 0, &record->parser, &record->value)) {
		errno = EINVAL;
		goto fail;
	}
	fclose(file);
	record->data = data;
	record->size = size;
	return true;

fail:
	error = errno;
	free(data);
	fclose(file);
	errno = error;
	return false;
}

static bool record_finish(struct dhcp_record *record, bool parsed)
{
	bool complete = parsed && cbor_value_get_next_byte(&record->value) ==
					  record->data + record->size;

	free(record->data);
	if (!complete)
		errno = EINVAL;
	return complete;
}

static bool read_text(CborValue *value, char *text, size_t capacity)
{
	size_t length;

	if (!cbor_value_is_text_string(value) ||
	    cbor_value_get_string_length(value, &length) ||
	    length >= capacity ||
	    cbor_value_copy_text_string(value, text, &capacity, value) ||
	    memchr(text, '\0', length))
		return false;
	text[length] = '\0';
	return true;
}

static bool parse_status(CborValue *value, char address[INET_ADDRSTRLEN])
{
	CborValue fields;
	size_t count;

	if (cbor_value_is_null(value))
		return !cbor_value_advance_fixed(value);
	return cbor_value_is_array(value) &&
	       !cbor_value_get_array_length(value, &count) && count == 1 &&
	       !cbor_value_enter_container(value, &fields) &&
	       read_text(&fields, address, INET_ADDRSTRLEN) &&
	       is_ipv4(address) && !cbor_value_leave_container(value, &fields);
}

bool fplinux_session_wifi_dhcp_status_read(const char *path,
					   char address[INET_ADDRSTRLEN])
{
	struct dhcp_record record = { 0 };
	char parsed[INET_ADDRSTRLEN] = { 0 };
	char *error_path;
	int result, error;

	if (asprintf(&error_path, "%s.error", path) < 0)
		return false;
	result = access(error_path, F_OK);
	error = errno;
	free(error_path);
	if (result == 0) {
		errno = EIO;
		return false;
	}
	if (error != ENOENT) {
		errno = error;
		return false;
	}

	if (!record_open(path, &record) ||
	    !record_finish(&record, parse_status(&record.value, parsed)))
		return false;
	strcpy(address, parsed);
	return true;
}

static bool print_routes(CborValue *value)
{
	CborValue routes, fields;
	char destination[DHCP_CIDR_BYTES], gateway[INET_ADDRSTRLEN];
	uint64_t metric;
	size_t count;

	if (!cbor_value_is_array(value) || !cbor_value_is_length_known(value) ||
	    cbor_value_enter_container(value, &routes))
		return false;
	while (!cbor_value_at_end(&routes)) {
		if (!cbor_value_is_array(&routes) ||
		    cbor_value_get_array_length(&routes, &count) ||
		    count != 3 ||
		    cbor_value_enter_container(&routes, &fields) ||
		    !read_text(&fields, destination, sizeof(destination)) ||
		    !is_destination(destination) ||
		    !read_text(&fields, gateway, sizeof(gateway)) ||
		    !is_ipv4(gateway) ||
		    !cbor_value_is_unsigned_integer(&fields) ||
		    cbor_value_get_uint64(&fields, &metric) ||
		    metric > UINT32_MAX || cbor_value_advance_fixed(&fields) ||
		    cbor_value_leave_container(&routes, &fields))
			return false;
		if (printf("%s %s %" PRIu64 "\n", destination, gateway,
			   metric) < 0)
			return false;
	}
	return !cbor_value_leave_container(value, &routes);
}

bool fplinux_session_wifi_dhcp_record_print(
	const char *path, enum fplinux_session_wifi_dhcp_record kind)
{
	struct dhcp_record record = { 0 };
	char address[DHCP_CIDR_BYTES];
	bool parsed;

	if (!record_open(path, &record))
		return false;
	switch (kind) {
	case FPLINUX_SESSION_WIFI_DHCP_ADDRESS_RECORD:
		parsed = read_text(&record.value, address, sizeof(address)) &&
			 is_cidr(address);
		return record_finish(&record, parsed) && puts(address) != EOF;
	case FPLINUX_SESSION_WIFI_DHCP_ROUTES_RECORD:
		return record_finish(&record, print_routes(&record.value));
	default:
		return record_finish(&record, false);
	}
}

static CborError write_bytes(void *token, const void *data, size_t size,
			     CborEncoderAppendType type)
{
	(void)type;
	return fwrite(data, 1, size, token) == size ? CborNoError : CborErrorIO;
}

static bool write_routes(CborEncoder *encoder, size_t count,
			 char *const fields[])
{
	CborEncoder routes, route;
	uint32_t metric;

	if (count % 3 || cbor_encoder_create_array(encoder, &routes, count / 3))
		return false;
	for (size_t i = 0; i < count; i += 3) {
		if (!is_destination(fields[i]) || !is_ipv4(fields[i + 1]) ||
		    !parse_uint(fields[i + 2], UINT32_MAX, &metric) ||
		    cbor_encoder_create_array(&routes, &route, 3) ||
		    cbor_encode_text_stringz(&route, fields[i]) ||
		    cbor_encode_text_stringz(&route, fields[i + 1]) ||
		    cbor_encode_uint(&route, metric) ||
		    cbor_encoder_close_container_checked(&routes, &route))
			return false;
	}
	return !cbor_encoder_close_container_checked(encoder, &routes);
}

static bool write_record(FILE *file, enum fplinux_session_wifi_dhcp_record kind,
			 size_t count, char *const fields[])
{
	CborEncoder encoder, status;

	cbor_encoder_init_writer(&encoder, write_bytes, file);
	switch (kind) {
	case FPLINUX_SESSION_WIFI_DHCP_STATUS_RECORD:
		if (count == 0)
			return !cbor_encode_null(&encoder);
		return count == 1 && is_ipv4(fields[0]) &&
		       !cbor_encoder_create_array(&encoder, &status, 1) &&
		       !cbor_encode_text_stringz(&status, fields[0]) &&
		       !cbor_encoder_close_container_checked(&encoder, &status);
	case FPLINUX_SESSION_WIFI_DHCP_ADDRESS_RECORD:
		return count == 1 && is_cidr(fields[0]) &&
		       !cbor_encode_text_stringz(&encoder, fields[0]);
	case FPLINUX_SESSION_WIFI_DHCP_ROUTES_RECORD:
		return write_routes(&encoder, count, fields);
	}
	return false;
}

bool fplinux_session_wifi_dhcp_record_write(
	const char *path, enum fplinux_session_wifi_dhcp_record kind,
	size_t count, char *const fields[])
{
	char *temporary;
	FILE *file;
	bool written;

	if (asprintf(&temporary, "%s.new", path) < 0)
		return false;
	file = fopen(temporary, "we");
	if (!file) {
		free(temporary);
		return false;
	}
	written = write_record(file, kind, count, fields);
	if (fclose(file) != 0)
		written = false;
	if (written)
		written = rename(temporary, path) == 0;
	if (!written)
		unlink(temporary);
	free(temporary);
	return written;
}
