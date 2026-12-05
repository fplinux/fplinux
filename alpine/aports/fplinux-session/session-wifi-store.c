/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "session-wifi-store.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <tinycbor/cbor.h>

#define PROFILE_COUNT 64
#define PROFILE_BYTES 1024
#define STORE_BYTES ((PROFILE_COUNT + 1) * (PROFILE_BYTES + 64) + 8)

struct profile {
	uint32_t id;
	unsigned char ssid[32];
	size_t ssid_length;
	bool hidden;
	char fields[PROFILE_BYTES];
	size_t fields_length;
};

struct fplinux_session_wifi_store {
	struct profile globals;
	struct profile items[PROFILE_COUNT];
	size_t count;
};

static int hex_value(unsigned char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static bool parse_id(const char *text, uint32_t *id)
{
	uint32_t n = 0;

	if (strlen(text) != 18 || strncmp(text, "\"fplinux-", 9) ||
	    text[17] != '"')
		return false;
	for (size_t i = 9; i < 17; ++i) {
		int digit = hex_value(text[i]);

		if (digit < 0)
			return false;
		n = (n << 4) | digit;
	}
	*id = n;
	return n != 0;
}

static bool parse_ssid(const char *text, struct profile *p)
{
	size_t n = strlen(text);

	if (n >= 2 && text[0] == '"' && text[n - 1] == '"') {
		n -= 2;
		if (!n || n > sizeof(p->ssid))
			return false;
		memcpy(p->ssid, text + 1, n);
	} else {
		if (!n || n % 2 || n / 2 > sizeof(p->ssid))
			return false;
		n /= 2;
		for (size_t i = 0; i < n; ++i) {
			int a = hex_value(text[2 * i]);
			int b = hex_value(text[2 * i + 1]);

			if (a < 0 || b < 0)
				return false;
			p->ssid[i] = (a << 4) | b;
		}
	}
	p->ssid_length = n;
	return true;
}

static bool valid_name(const char *name)
{
	if (!*name)
		return false;
	for (; *name; ++name)
		if (!(*name >= 'a' && *name <= 'z') &&
		    !(*name >= '0' && *name <= '9') && *name != '_')
			return false;
	return true;
}

static bool add_field(struct profile *p, const char *name, const char *value)
{
	size_t name_size = strlen(name) + 1, value_size = strlen(value) + 1;

	if (!valid_name(name) || strchr(value, '\n') || strchr(value, '\r') ||
	    name_size + value_size > sizeof(p->fields) - p->fields_length)
		return false;
	memcpy(p->fields + p->fields_length, name, name_size);
	p->fields_length += name_size;
	memcpy(p->fields + p->fields_length, value, value_size);
	p->fields_length += value_size;
	return true;
}

static bool valid_globals(const struct profile *globals)
{
	bool update_config = false;

	for (size_t i = 0; i < globals->fields_length;) {
		const char *name = globals->fields + i;
		const char *value;

		i += strlen(name) + 1;
		value = globals->fields + i;
		i += strlen(value) + 1;
		if (!strcmp(name, "network"))
			return false;
		if (!strcmp(name, "update_config")) {
			if (update_config || strcmp(value, "1"))
				return false;
			update_config = true;
		}
	}
	return update_config;
}

static bool parse_config(FILE *input,
			 struct fplinux_session_wifi_store *profiles)
{
	char line[PROFILE_BYTES];
	struct profile *p = NULL;
	bool have_id = false, have_ssid = false, have_hidden = false;
	bool have_disabled = false, ok = false;

	while (fgets(line, sizeof(line), input)) {
		size_t n = strlen(line);
		char *value;

		if (!n || line[n - 1] != '\n')
			goto done;
		line[--n] = '\0';
		if (!p) {
			if (!strcmp(line, "network={")) {
				if (profiles->count == PROFILE_COUNT)
					goto done;
				p = &profiles->items[profiles->count];
				have_id = have_ssid = have_hidden = false;
				have_disabled = false;
			} else if (*line) {
				value = strchr(line, '=');
				if (!value)
					goto done;
				*value++ = '\0';
				if (!add_field(&profiles->globals, line, value))
					goto done;
			}
			continue;
		}
		if (!strcmp(line, "}")) {
			if (!have_id || !have_ssid || !have_disabled)
				goto done;
			for (size_t i = 0; i < profiles->count; ++i)
				if (profiles->items[i].id == p->id)
					goto done;
			++profiles->count;
			p = NULL;
			continue;
		}
		if (line[0] != '\t' || !(value = strchr(line + 1, '=')))
			goto done;
		*value++ = '\0';
		if (!strcmp(line + 1, "id_str")) {
			if (have_id || !parse_id(value, &p->id))
				goto done;
			have_id = true;
		} else if (!strcmp(line + 1, "ssid")) {
			if (have_ssid || !parse_ssid(value, p))
				goto done;
			have_ssid = true;
		} else if (!strcmp(line + 1, "scan_ssid")) {
			if (have_hidden ||
			    (strcmp(value, "0") && strcmp(value, "1")))
				goto done;
			have_hidden = true;
			p->hidden = !strcmp(value, "1");
		} else if (!strcmp(line + 1, "disabled")) {
			if (have_disabled || strcmp(value, "1"))
				goto done;
			have_disabled = true;
		} else if (!add_field(p, line + 1, value)) {
			goto done;
		}
	}
	ok = !p && !ferror(input) && valid_globals(&profiles->globals);
done:
	explicit_bzero(line, sizeof(line));
	return ok;
}

static bool encode_fields(CborEncoder *parent, const struct profile *p)
{
	CborEncoder fields;
	size_t count = 0;

	for (size_t i = 0; i < p->fields_length; ++count) {
		i += strlen(p->fields + i) + 1;
		i += strlen(p->fields + i) + 1;
	}
	if (cbor_encoder_create_array(parent, &fields, count))
		return false;
	for (size_t i = 0; i < p->fields_length;) {
		const char *name = p->fields + i;
		const char *value;
		CborEncoder field;

		i += strlen(name) + 1;
		value = p->fields + i;
		i += strlen(value) + 1;
		if (cbor_encoder_create_array(&fields, &field, 2) ||
		    cbor_encode_text_stringz(&field, name) ||
		    cbor_encode_byte_string(&field, (const uint8_t *)value,
					    strlen(value)) ||
		    cbor_encoder_close_container_checked(&fields, &field))
			return false;
	}
	return !cbor_encoder_close_container_checked(parent, &fields);
}

static bool encode_profile(CborEncoder *list, const struct profile *p)
{
	CborEncoder item;

	return !cbor_encoder_create_array(list, &item, 4) &&
	       !cbor_encode_uint(&item, p->id) &&
	       !cbor_encode_byte_string(&item, p->ssid, p->ssid_length) &&
	       !cbor_encode_boolean(&item, p->hidden) &&
	       encode_fields(&item, p) &&
	       !cbor_encoder_close_container_checked(list, &item);
}

bool fplinux_session_wifi_store_write(
	const struct fplinux_session_wifi_store *profiles, FILE *output)
{
	uint8_t *data = malloc(STORE_BYTES);
	CborEncoder root, document, list;
	size_t length;
	bool ok = false;

	if (!data)
		goto done;
	cbor_encoder_init(&root, data, STORE_BYTES, 0);
	if (cbor_encoder_create_array(&root, &document, 2) ||
	    !encode_fields(&document, &profiles->globals) ||
	    cbor_encoder_create_array(&document, &list, profiles->count))
		goto done;
	for (size_t i = 0; i < profiles->count; ++i)
		if (!encode_profile(&list, &profiles->items[i]))
			goto done;
	if (cbor_encoder_close_container_checked(&document, &list) ||
	    cbor_encoder_close_container_checked(&root, &document))
		goto done;
	length = cbor_encoder_get_buffer_size(&root, data);
	ok = fwrite(data, 1, length, output) == length;
done:
	if (data) {
		explicit_bzero(data, STORE_BYTES);
		free(data);
	}
	return ok;
}

bool fplinux_session_wifi_store_encode(FILE *config, FILE *output)
{
	struct fplinux_session_wifi_store *profiles =
		calloc(1, sizeof(*profiles));
	bool ok = profiles && parse_config(config, profiles) &&
		  fplinux_session_wifi_store_write(profiles, output);

	fplinux_session_wifi_store_free(profiles);
	return ok;
}

static bool decode_field(CborValue *fields, struct profile *p, bool global)
{
	char name[PROFILE_BYTES], value[PROFILE_BYTES];
	size_t count, name_length, value_length, capacity;
	CborValue field;
	bool ok;

	if (!cbor_value_is_array(fields) ||
	    cbor_value_get_array_length(fields, &count) || count != 2 ||
	    cbor_value_enter_container(fields, &field) ||
	    !cbor_value_is_text_string(&field) ||
	    cbor_value_get_string_length(&field, &name_length) ||
	    name_length >= sizeof(name))
		return false;
	capacity = sizeof(name);
	if (cbor_value_copy_text_string(&field, name, &capacity, &field) ||
	    memchr(name, '\0', name_length) || !valid_name(name) ||
	    (!global &&
	     (!strcmp(name, "id_str") || !strcmp(name, "ssid") ||
	      !strcmp(name, "scan_ssid") || !strcmp(name, "disabled"))) ||
	    !cbor_value_is_byte_string(&field) ||
	    cbor_value_get_string_length(&field, &value_length) ||
	    value_length >= sizeof(value))
		return false;
	capacity = sizeof(value) - 1;
	if (cbor_value_copy_byte_string(&field, (uint8_t *)value, &capacity,
					&field)) {
		explicit_bzero(value, sizeof(value));
		return false;
	}
	value[value_length] = '\0';
	ok = !memchr(value, '\0', value_length) && add_field(p, name, value) &&
	     !cbor_value_leave_container(fields, &field);
	explicit_bzero(value, sizeof(value));
	return ok;
}

static bool decode_fields(CborValue *item, struct profile *p, bool global)
{
	CborValue fields;

	if (!cbor_value_is_array(item) || !cbor_value_is_length_known(item) ||
	    cbor_value_enter_container(item, &fields))
		return false;
	while (!cbor_value_at_end(&fields))
		if (!decode_field(&fields, p, global))
			return false;
	return !cbor_value_leave_container(item, &fields);
}

static bool decode_profile(CborValue *list, struct profile *p)
{
	CborValue item;
	size_t count, length;
	uint64_t id;

	if (!cbor_value_is_array(list) ||
	    cbor_value_get_array_length(list, &count) || count != 4 ||
	    cbor_value_enter_container(list, &item) ||
	    !cbor_value_is_unsigned_integer(&item) ||
	    cbor_value_get_uint64(&item, &id) || !id || id > UINT32_MAX ||
	    cbor_value_advance_fixed(&item) ||
	    !cbor_value_is_byte_string(&item) ||
	    cbor_value_get_string_length(&item, &length) || !length ||
	    length > sizeof(p->ssid))
		return false;
	p->id = id;
	p->ssid_length = length;
	if (cbor_value_copy_byte_string(&item, p->ssid, &length, &item) ||
	    !cbor_value_is_boolean(&item) ||
	    cbor_value_get_boolean(&item, &p->hidden) ||
	    cbor_value_advance_fixed(&item) || !decode_fields(&item, p, false))
		return false;
	return !cbor_value_leave_container(list, &item);
}

static bool write_fields(FILE *output, const struct profile *p, bool global)
{
	for (size_t j = 0; j < p->fields_length;) {
		const char *name = p->fields + j;
		const char *value;

		j += strlen(name) + 1;
		value = p->fields + j;
		j += strlen(value) + 1;
		if (fprintf(output, "%s%s=%s\n", global ? "" : "\t", name,
			    value) < 0)
			return false;
	}
	return true;
}

static bool write_config(FILE *output,
			 const struct fplinux_session_wifi_store *profiles)
{
	if (!write_fields(output, &profiles->globals, true))
		return false;
	for (size_t i = 0; i < profiles->count; ++i) {
		const struct profile *p = &profiles->items[i];

		if (fprintf(output, "network={\n\tssid=") < 0)
			return false;
		for (size_t j = 0; j < p->ssid_length; ++j)
			if (fprintf(output, "%02x", p->ssid[j]) < 0)
				return false;
		if (fprintf(output,
			    "\n\tdisabled=1\n\tid_str=\"fplinux-%08x\"\n"
			    "\tscan_ssid=%u\n",
			    p->id, p->hidden) < 0)
			return false;
		if (!write_fields(output, p, false) || fputs("}\n", output) < 0)
			return false;
	}
	return true;
}

struct fplinux_session_wifi_store *fplinux_session_wifi_store_read(FILE *input)
{
	struct fplinux_session_wifi_store *profiles =
		calloc(1, sizeof(*profiles));
	uint8_t *data = malloc(STORE_BYTES + 1);
	CborParser parser;
	CborValue root, document, list;
	size_t length, count;
	bool ok = false;

	if (!profiles || !data)
		goto done;
	length = fread(data, 1, STORE_BYTES + 1, input);
	if (ferror(input) || length > STORE_BYTES ||
	    cbor_parser_init(data, length, 0, &parser, &root) ||
	    !cbor_value_is_array(&root) ||
	    cbor_value_get_array_length(&root, &count) || count != 2 ||
	    cbor_value_enter_container(&root, &document) ||
	    !decode_fields(&document, &profiles->globals, true) ||
	    !valid_globals(&profiles->globals) ||
	    !cbor_value_is_array(&document) ||
	    cbor_value_get_array_length(&document, &count) ||
	    count > PROFILE_COUNT ||
	    cbor_value_enter_container(&document, &list))
		goto done;
	for (size_t i = 0; i < count; ++i) {
		if (!decode_profile(&list, &profiles->items[i]))
			goto done;
		for (size_t j = 0; j < i; ++j)
			if (profiles->items[j].id == profiles->items[i].id)
				goto done;
	}
	if (cbor_value_leave_container(&document, &list) ||
	    cbor_value_leave_container(&root, &document) ||
	    cbor_value_get_next_byte(&root) != data + length)
		goto done;
	profiles->count = count;
	ok = true;
done:
	if (data) {
		explicit_bzero(data, STORE_BYTES + 1);
		free(data);
	}
	if (!ok) {
		fplinux_session_wifi_store_free(profiles);
		return NULL;
	}
	return profiles;
}

void fplinux_session_wifi_store_free(struct fplinux_session_wifi_store *profiles)
{
	if (profiles) {
		explicit_bzero(profiles, sizeof(*profiles));
		free(profiles);
	}
}

size_t fplinux_session_wifi_store_count(
	const struct fplinux_session_wifi_store *profiles)
{
	return profiles->count;
}

void fplinux_session_wifi_store_profile(
	const struct fplinux_session_wifi_store *profiles, size_t index,
	struct fplinux_session_wifi_saved *saved)
{
	const struct profile *profile = &profiles->items[index];

	saved->id = profile->id;
	saved->ssid_length = profile->ssid_length;
	memcpy(saved->ssid, profile->ssid, profile->ssid_length);
	saved->hidden = profile->hidden;
}

bool fplinux_session_wifi_store_forget(
	struct fplinux_session_wifi_store *profiles, uint32_t id)
{
	for (size_t i = 0; i < profiles->count; ++i) {
		if (profiles->items[i].id != id)
			continue;
		explicit_bzero(&profiles->items[i], sizeof(profiles->items[i]));
		memmove(&profiles->items[i], &profiles->items[i + 1],
			(profiles->count - i - 1) * sizeof(profiles->items[0]));
		--profiles->count;
		explicit_bzero(&profiles->items[profiles->count],
			       sizeof(profiles->items[0]));
		return true;
	}
	return false;
}

bool fplinux_session_wifi_store_config(
	const struct fplinux_session_wifi_store *profiles, FILE *config)
{
	return write_config(config, profiles);
}
