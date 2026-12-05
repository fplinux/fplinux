/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _GNU_SOURCE
#include "fplinux-ui-recent.h"
#include "fplinux-ui-prefs-internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <tinycbor/cbor.h>

#define RECENT_KEY "recent-documents"

void fplinux_ui_recent_cleanup(struct fplinux_ui_recent *recent)
{
	if (!recent)
		return;
	for (size_t i = 0; i < recent->count; ++i) {
		free(recent->items[i].path);
		free(recent->items[i].title);
	}
	memset(recent, 0, sizeof(*recent));
}

bool fplinux_ui_recent_remove(struct fplinux_ui_recent *recent, size_t index)
{
	if (!recent || index >= recent->count) {
		errno = EINVAL;
		return false;
	}
	free(recent->items[index].path);
	free(recent->items[index].title);
	--recent->count;
	memmove(&recent->items[index], &recent->items[index + 1],
		(recent->count - index) * sizeof(recent->items[0]));
	memset(&recent->items[recent->count], 0, sizeof(recent->items[0]));
	return true;
}

bool fplinux_ui_recent_record(struct fplinux_ui_recent *recent,
			      const char *path, const char *title)
{
	char *path_copy, *title_copy = NULL;

	if (!recent || !path || path[0] != '/') {
		errno = EINVAL;
		return false;
	}
	path_copy = strdup(path);
	if (!path_copy)
		return false;
	if (title && !(title_copy = strdup(title))) {
		free(path_copy);
		return false;
	}
	for (size_t i = 0; i < recent->count; ++i) {
		if (!strcmp(recent->items[i].path, path)) {
			fplinux_ui_recent_remove(recent, i);
			break;
		}
	}
	if (recent->count == FPLINUX_UI_RECENT_MAX)
		fplinux_ui_recent_remove(recent, recent->count - 1);
	for (size_t i = recent->count; i > 0; --i)
		recent->items[i] = recent->items[i - 1];
	recent->items[0] =
		(struct fplinux_ui_recent_entry){ path_copy, title_copy };
	++recent->count;
	return true;
}

static bool read_entry(const CborValue *item,
		       struct fplinux_ui_recent_entry *entry)
{
	CborValue path, title;
	uint8_t *bytes;
	char *text;
	size_t count, length;
	CborError error;

	if (!cbor_value_is_map(item) ||
	    cbor_value_get_map_length(item, &count) || count < 1 || count > 2 ||
	    cbor_value_map_find_value(item, "path", &path) ||
	    !cbor_value_is_byte_string(&path) ||
	    cbor_value_map_find_value(item, "title", &title) ||
	    (count == 2 ? !cbor_value_is_text_string(&title) :
			  cbor_value_is_valid(&title))) {
		errno = EINVAL;
		return false;
	}
	error = cbor_value_dup_byte_string(&path, &bytes, &length, NULL);
	if (error) {
		errno = error == CborErrorOutOfMemory ? ENOMEM : EINVAL;
		return false;
	}
	entry->path = (char *)bytes;
	if (!length || entry->path[0] != '/' ||
	    memchr(entry->path, '\0', length)) {
		errno = EINVAL;
		return false;
	}
	if (count == 2) {
		error = cbor_value_dup_text_string(&title, &text, &length,
						   NULL);
		if (error) {
			errno = error == CborErrorOutOfMemory ? ENOMEM : EINVAL;
			return false;
		}
		entry->title = text;
	}
	return true;
}

bool fplinux_ui_recent_load(struct fplinux_ui_recent *recent,
			    const struct fplinux_ui_prefs *prefs)
{
	struct fplinux_ui_recent loaded = { 0 };
	CborParser parser;
	CborValue array, item;
	const uint8_t *data;
	size_t length, count;
	int error;

	if (!recent || !prefs) {
		errno = EINVAL;
		return false;
	}
	data = fplinux_ui_prefs_get_cbor(prefs, RECENT_KEY, &length);
	if (!data) {
		if (errno != ENOENT)
			return false;
		fplinux_ui_recent_cleanup(recent);
		return true;
	}
	if (cbor_parser_init(data, length, 0, &parser, &array) ||
	    !cbor_value_is_array(&array) ||
	    cbor_value_get_array_length(&array, &count) ||
	    count > FPLINUX_UI_RECENT_MAX ||
	    cbor_value_enter_container(&array, &item)) {
		errno = EINVAL;
		return false;
	}
	while (!cbor_value_at_end(&item)) {
		size_t index = loaded.count++;
		struct fplinux_ui_recent_entry *entry = &loaded.items[index];

		if (!read_entry(&item, entry)) {
			error = errno;
			goto fail;
		}
		/* Keep the most recent entry for each normalized path. */
		for (size_t i = 0; i < index; ++i) {
			if (!strcmp(loaded.items[i].path, entry->path)) {
				fplinux_ui_recent_remove(&loaded, index);
				break;
			}
		}
		if (cbor_value_advance(&item)) {
			error = EINVAL;
			goto fail;
		}
	}
	fplinux_ui_recent_cleanup(recent);
	*recent = loaded;
	return true;
fail:
	fplinux_ui_recent_cleanup(&loaded);
	errno = error;
	return false;
}

static bool encode_entry(CborEncoder *array,
			 const struct fplinux_ui_recent_entry *entry)
{
	CborEncoder map;

	if (cbor_encoder_create_map(array, &map, entry->title ? 2 : 1) ||
	    cbor_encode_text_stringz(&map, "path") ||
	    cbor_encode_byte_string(&map, (const uint8_t *)entry->path,
				    strlen(entry->path)))
		return false;
	if (entry->title && (cbor_encode_text_stringz(&map, "title") ||
			     cbor_encode_text_stringz(&map, entry->title)))
		return false;
	return !cbor_encoder_close_container(array, &map);
}

bool fplinux_ui_recent_store(const struct fplinux_ui_recent *recent,
			     struct fplinux_ui_prefs *prefs)
{
	const size_t limit = FPLINUX_UI_PREFS_CBOR_MAX_BYTES;
	size_t capacity = 1;
	CborEncoder encoder, array;
	uint8_t *data;
	bool result = false;

	if (!recent || !prefs || recent->count > FPLINUX_UI_RECENT_MAX) {
		errno = EINVAL;
		return false;
	}
	for (size_t i = 0; i < recent->count; ++i) {
		const struct fplinux_ui_recent_entry *entry = &recent->items[i];
		size_t path, title = 0;

		if (!entry->path || entry->path[0] != '/') {
			errno = EINVAL;
			return false;
		}
		path = strnlen(entry->path, limit + 1);
		if (entry->title)
			title = strnlen(entry->title, limit + 1);
		if (path + title > limit) {
			errno = E2BIG;
			return false;
		}
		/* Map header, both field names and up to two string headers. */
		capacity += 18 + path + title;
	}
	if (capacity > limit)
		capacity = limit;
	data = malloc(capacity);
	if (!data)
		return false;
	cbor_encoder_init(&encoder, data, capacity, 0);
	if (cbor_encoder_create_array(&encoder, &array, recent->count))
		goto too_large;
	for (size_t i = 0; i < recent->count; ++i)
		if (!encode_entry(&array, &recent->items[i]))
			goto too_large;
	if (cbor_encoder_close_container(&encoder, &array))
		goto too_large;
	result = fplinux_ui_prefs_set_cbor(
		prefs, RECENT_KEY, data,
		cbor_encoder_get_buffer_size(&encoder, data));
	goto done;
too_large:
	errno = E2BIG;
done:
	free(data);
	return result;
}
