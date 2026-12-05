/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _GNU_SOURCE
#include "fplinux-ui-prefs-internal.h"
#include "fplinux-utf8.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <tinycbor/cbor.h>
#include <unistd.h>

#define KEY_MAX_BYTES 63U
#define VALUE_MAX_BYTES 65535U
/* Covers the nested records of the structured preferences owners. */
#define CBOR_MAX_CONTAINERS 8

static bool state_directory_path(const char *app_id, char *path,
				 size_t capacity)
{
	const char *root = getenv("XDG_STATE_HOME");
	const char *home = getenv("HOME");
	char base[PATH_MAX];

	if (!app_id || !app_id[0] || strchr(app_id, '/') ||
	    !strcmp(app_id, ".") || !strcmp(app_id, "..")) {
		errno = EINVAL;
		return false;
	}
	if (root && root[0] == '/') {
		if (snprintf(base, sizeof(base), "%s", root) >=
		    (int)sizeof(base)) {
			errno = ENAMETOOLONG;
			return false;
		}
	} else {
		if (!home || home[0] != '/') {
			errno = EINVAL;
			return false;
		}
		if (snprintf(base, sizeof(base), "%s/.local/state", home) >=
		    (int)sizeof(base)) {
			errno = ENAMETOOLONG;
			return false;
		}
	}
	if (snprintf(path, capacity, "%s/fplinux/%s", base, app_id) >=
	    (int)capacity) {
		errno = ENAMETOOLONG;
		return false;
	}
	return true;
}

bool fplinux_ui_state_dir(const char *app_id, char *path, size_t capacity)
{
	struct stat status;
	size_t length;

	if (!state_directory_path(app_id, path, capacity))
		return false;
	length = strlen(path);
	for (size_t i = 1; i <= length; ++i) {
		char saved = path[i];

		if (saved && saved != '/')
			continue;
		path[i] = '\0';
		if (mkdir(path, 0700) < 0 && errno != EEXIST) {
			path[i] = saved;
			return false;
		}
		if (stat(path, &status) < 0 || !S_ISDIR(status.st_mode)) {
			path[i] = saved;
			errno = ENOTDIR;
			return false;
		}
		path[i] = saved;
	}
	return true;
}

struct fplinux_ui_prefs *fplinux_ui_prefs_open(const char *app_id)
{
	char directory[PATH_MAX];

	if (!state_directory_path(app_id, directory, sizeof(directory)))
		return NULL;
	return fplinux_ui_prefs_open_directory(directory);
}

struct fplinux_ui_prefs *fplinux_ui_program_prefs_open(const char *app_id,
						       const char *identity_key)
{
	char directory[PATH_MAX];
	size_t length;

	if (!identity_key || strlen(identity_key) != 64) {
		errno = EINVAL;
		return NULL;
	}
	for (size_t i = 0; i < 64; ++i) {
		char c = identity_key[i];

		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
			errno = EINVAL;
			return NULL;
		}
	}
	if (!state_directory_path(app_id, directory, sizeof(directory)))
		return NULL;
	length = strlen(directory);
	if (snprintf(directory + length, sizeof(directory) - length,
		     "/programs/%s",
		     identity_key) >= (int)(sizeof(directory) - length)) {
		errno = ENAMETOOLONG;
		return NULL;
	}
	return fplinux_ui_prefs_open_directory(directory);
}

enum preference_type {
	PREF_TEXT,
	PREF_INT,
	PREF_BOOL,
	PREF_CBOR,
};

struct preference {
	char *key;
	char *data;
	size_t length;
	int64_t number;
	enum preference_type type;
};

struct fplinux_ui_prefs {
	char directory[PATH_MAX];
	char path[PATH_MAX];
	struct preference *items;
	size_t count;
	size_t capacity;
	size_t parent_sync_stop;
	bool changed;
	bool pending_sync;
	bool parents_unsynced;
};

/* ASCII letters, digits, '.', '_' and '-'; independent of the C locale. */
static bool key_byte(char byte)
{
	return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
	       (byte >= '0' && byte <= '9') || byte == '.' || byte == '_' ||
	       byte == '-';
}

static bool valid_key(const char *key)
{
	size_t length = 0;

	if (!key)
		return false;
	for (; key[length]; ++length)
		if (length == KEY_MAX_BYTES || !key_byte(key[length]))
			return false;
	return length > 0;
}

static bool valid_utf8(const char *text, size_t length)
{
	const unsigned char *cursor = (const unsigned char *)text;
	const unsigned char *end = cursor + length;

	while (cursor < end) {
		uint32_t code;

		if (!fplinux_utf8_next(&cursor, end, &code))
			return false;
	}
	return true;
}

static struct preference *find(const struct fplinux_ui_prefs *prefs,
			       const char *key)
{
	for (size_t i = 0; i < prefs->count; ++i)
		if (!strcmp(prefs->items[i].key, key))
			return &prefs->items[i];
	return NULL;
}

/* Sets an already validated value; false with errno on allocation failure. */
static bool store(struct fplinux_ui_prefs *prefs, const char *key,
		  enum preference_type type, const void *data, size_t length,
		  int64_t number)
{
	struct preference *item = find(prefs, key);
	char *copy;

	if (item && item->type == type && item->length == length &&
	    !memcmp(item->data, data, length))
		return true;
	copy = malloc(length + 1);
	if (!copy)
		return false;
	memcpy(copy, data, length);
	copy[length] = '\0';
	if (item) {
		free(item->data);
	} else {
		if (prefs->count == prefs->capacity) {
			size_t capacity =
				prefs->capacity ? 2 * prefs->capacity : 8;
			struct preference *items = reallocarray(
				prefs->items, capacity, sizeof(*items));

			if (!items) {
				free(copy);
				return false;
			}
			prefs->items = items;
			prefs->capacity = capacity;
		}
		item = &prefs->items[prefs->count];
		item->key = strdup(key);
		if (!item->key) {
			free(copy);
			return false;
		}
		++prefs->count;
	}
	item->data = copy;
	item->length = length;
	item->number = number;
	item->type = type;
	prefs->changed = true;
	return true;
}

static bool store_number(struct fplinux_ui_prefs *prefs, const char *key,
			 enum preference_type type, int64_t number)
{
	char text[32];
	int length = snprintf(text, sizeof(text), "%lld", (long long)number);

	return store(prefs, key, type, text, (size_t)length, number);
}

static bool read_text(CborValue *value, const char **text, size_t *length)
{
	return cbor_value_is_text_string(value) &&
	       cbor_value_is_length_known(value) &&
	       !cbor_value_begin_string_iteration(value) &&
	       !cbor_value_get_text_string_chunk(value, text, length, value) &&
	       !cbor_value_finish_string_iteration(value) &&
	       !memchr(*text, '\0', *length) && valid_utf8(*text, *length);
}

/* The domain owner checks the meaning and shape of its embedded record. */
static bool advance_cbor(CborValue *value, unsigned int containers_left)
{
	if (cbor_value_is_container(value)) {
		CborValue child;

		if (!containers_left || !cbor_value_is_length_known(value) ||
		    cbor_value_enter_container(value, &child))
			return false;
		while (!cbor_value_at_end(&child))
			if (!advance_cbor(&child, containers_left - 1))
				return false;
		return !cbor_value_leave_container(value, &child);
	}
	if (cbor_value_is_text_string(value)) {
		const char *text;
		size_t length;

		return read_text(value, &text, &length);
	}
	if (cbor_value_is_byte_string(value))
		return cbor_value_is_length_known(value) &&
		       !cbor_value_advance(value);
	return (cbor_value_is_integer(value) || cbor_value_is_boolean(value) ||
		cbor_value_is_null(value) || cbor_value_is_double(value)) &&
	       !cbor_value_advance_fixed(value);
}

static bool read_value(struct fplinux_ui_prefs *prefs, const char *key,
		       CborValue *value)
{
	if (cbor_value_is_container(value)) {
		const uint8_t *data = cbor_value_get_next_byte(value);
		size_t length;

		if (!advance_cbor(value, CBOR_MAX_CONTAINERS))
			goto invalid;
		length = (size_t)(cbor_value_get_next_byte(value) - data);
		if (length > FPLINUX_UI_PREFS_CBOR_MAX_BYTES)
			goto invalid;
		return store(prefs, key, PREF_CBOR, data, length, 0);
	}
	if (cbor_value_is_text_string(value)) {
		const char *text;
		size_t length;

		if (!read_text(value, &text, &length) ||
		    length > VALUE_MAX_BYTES)
			goto invalid;
		return store(prefs, key, PREF_TEXT, text, length, 0);
	}
	if (cbor_value_is_integer(value)) {
		int64_t number;

		if (cbor_value_get_int64_checked(value, &number) ||
		    cbor_value_advance_fixed(value))
			goto invalid;
		return store_number(prefs, key, PREF_INT, number);
	}
	if (cbor_value_is_boolean(value)) {
		bool enabled;

		if (cbor_value_get_boolean(value, &enabled) ||
		    cbor_value_advance_fixed(value))
			goto invalid;
		return store_number(prefs, key, PREF_BOOL, enabled);
	}
invalid:
	errno = EINVAL;
	return false;
}

static bool parse(struct fplinux_ui_prefs *prefs, const uint8_t *data,
		  size_t length)
{
	CborParser parser;
	CborValue map, entry;

	if (cbor_parser_init(data, length, 0, &parser, &map) ||
	    !cbor_value_is_map(&map) || !cbor_value_is_length_known(&map) ||
	    cbor_value_enter_container(&map, &entry))
		goto invalid;
	while (!cbor_value_at_end(&entry)) {
		char key[KEY_MAX_BYTES + 1];
		const char *text;
		size_t key_length;

		if (!read_text(&entry, &text, &key_length) ||
		    key_length > KEY_MAX_BYTES || cbor_value_at_end(&entry))
			goto invalid;
		memcpy(key, text, key_length);
		key[key_length] = '\0';
		if (!valid_key(key) || find(prefs, key))
			goto invalid;
		if (!read_value(prefs, key, &entry))
			return false;
	}
	if (cbor_value_leave_container(&map, &entry) ||
	    cbor_value_get_next_byte(&map) != data + length)
		goto invalid;
	prefs->changed = false;
	return true;
invalid:
	errno = EINVAL;
	return false;
}

static bool load(struct fplinux_ui_prefs *prefs)
{
	FILE *file = fopen(prefs->path, "re");
	struct stat status;
	uint8_t *data = NULL;
	size_t length;
	int error = 0;

	if (!file)
		return errno == ENOENT;
	if (fstat(fileno(file), &status) < 0) {
		error = errno;
		goto done;
	}
	if (!S_ISREG(status.st_mode)) {
		error = S_ISDIR(status.st_mode) ? EISDIR : EINVAL;
		goto done;
	}
	if (status.st_size < 0 || (uintmax_t)status.st_size > PTRDIFF_MAX) {
		error = EFBIG;
		goto done;
	}
	length = (size_t)status.st_size;
	data = malloc(length ? length : 1);
	if (!data) {
		error = errno;
		goto done;
	}
	errno = 0;
	if (fread(data, 1, length, file) != length || fgetc(file) != EOF ||
	    ferror(file)) {
		error = ferror(file) ? (errno ? errno : EIO) : EINVAL;
		goto done;
	}
	if (!parse(prefs, data, length))
		error = errno;
done:
	free(data);
	if (fclose(file) && !error)
		error = errno ? errno : EIO;
	errno = error;
	return !error;
}

struct fplinux_ui_prefs *fplinux_ui_prefs_open_directory(const char *directory)
{
	struct fplinux_ui_prefs *prefs;
	struct stat status;
	int error;
	int fd;

	if (!directory || !directory[0]) {
		errno = EINVAL;
		return NULL;
	}
	prefs = calloc(1, sizeof(*prefs));
	if (!prefs)
		return NULL;
	if (snprintf(prefs->directory, sizeof(prefs->directory), "%s",
		     directory) >= (int)sizeof(prefs->directory) ||
	    snprintf(prefs->path, sizeof(prefs->path), "%s/preferences",
		     directory) >= (int)sizeof(prefs->path)) {
		error = ENAMETOOLONG;
		goto fail;
	}
	fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0) {
		if (errno == ENOENT)
			return prefs;
		error = errno;
		goto fail;
	}
	if (fstat(fd, &status) < 0) {
		error = errno;
		close(fd);
		goto fail;
	}
	close(fd);
	if (status.st_uid != geteuid() || (status.st_mode & 0077)) {
		error = EACCES;
		goto fail;
	}
	if (!load(prefs)) {
		error = errno;
		goto fail;
	}
	return prefs;
fail:
	fplinux_ui_prefs_close(prefs);
	errno = error;
	return NULL;
}

struct fplinux_ui_prefs *
fplinux_ui_prefs_copy(const struct fplinux_ui_prefs *prefs)
{
	struct fplinux_ui_prefs *copy;
	int error;

	if (!prefs) {
		errno = EINVAL;
		return NULL;
	}
	copy = malloc(sizeof(*copy));
	if (!copy)
		return NULL;
	*copy = *prefs;
	copy->items = NULL;
	copy->capacity = prefs->count;
	copy->count = 0;
	if (!prefs->count)
		return copy;
	copy->items = calloc(prefs->count, sizeof(*copy->items));
	if (!copy->items)
		goto fail;
	for (size_t i = 0; i < prefs->count; ++i) {
		const struct preference *original = &prefs->items[i];
		struct preference *item = &copy->items[copy->count++];

		item->key = strdup(original->key);
		if (!item->key)
			goto fail;
		item->data = malloc(original->length + 1);
		if (!item->data)
			goto fail;
		memcpy(item->data, original->data, original->length + 1);
		item->length = original->length;
		item->type = original->type;
		item->number = original->number;
	}
	return copy;
fail:
	error = errno;
	fplinux_ui_prefs_close(copy);
	errno = error;
	return NULL;
}

void fplinux_ui_prefs_close(struct fplinux_ui_prefs *prefs)
{
	if (!prefs)
		return;
	for (size_t i = 0; i < prefs->count; ++i) {
		free(prefs->items[i].key);
		free(prefs->items[i].data);
	}
	free(prefs->items);
	free(prefs);
}

const char *fplinux_ui_prefs_get(const struct fplinux_ui_prefs *prefs,
				 const char *key, const char *fallback)
{
	const struct preference *item;

	if (!prefs || !valid_key(key))
		return fallback;
	item = find(prefs, key);
	return item && item->type != PREF_CBOR ? item->data : fallback;
}

/* The whole value must be a decimal number within long long. */
long long fplinux_ui_prefs_get_int(const struct fplinux_ui_prefs *prefs,
				   const char *key, long long fallback)
{
	const struct preference *item;
	const char *text;
	long long value;
	int saved = errno;
	char *end;

	if (!prefs || !valid_key(key))
		return fallback;
	item = find(prefs, key);
	if (!item || item->type == PREF_CBOR)
		return fallback;
	if (item->type != PREF_TEXT)
		return item->number;
	text = item->data;
	if (!text[0] || isspace((unsigned char)text[0]))
		return fallback;
	errno = 0;
	value = strtoll(text, &end, 10);
	if (errno == ERANGE || *end)
		value = fallback;
	errno = saved;
	return value;
}

long long fplinux_ui_prefs_get_int_strict(const struct fplinux_ui_prefs *prefs,
					  const char *key, long long fallback)
{
	const struct preference *item;

	if (!prefs || !valid_key(key))
		return fallback;
	item = find(prefs, key);
	return item && item->type == PREF_INT ? item->number : fallback;
}

long long fplinux_ui_prefs_get_int_range(const struct fplinux_ui_prefs *prefs,
					 const char *key, long long fallback,
					 long long minimum, long long maximum)
{
	long long value = fplinux_ui_prefs_get_int(prefs, key, fallback);

	return value >= minimum && value <= maximum ? value : fallback;
}

bool fplinux_ui_prefs_get_bool(const struct fplinux_ui_prefs *prefs,
			       const char *key, bool fallback)
{
	return fplinux_ui_prefs_get_int_range(prefs, key, fallback, 0, 1) == 1;
}

bool fplinux_ui_prefs_set(struct fplinux_ui_prefs *prefs, const char *key,
			  const char *value)
{
	size_t length;

	if (!prefs || !valid_key(key) || !value) {
		errno = EINVAL;
		return false;
	}
	length = strlen(value);
	if (length > VALUE_MAX_BYTES) {
		errno = E2BIG;
		return false;
	}
	if (!valid_utf8(value, length)) {
		errno = EILSEQ;
		return false;
	}
	return store(prefs, key, PREF_TEXT, value, length, 0);
}

bool fplinux_ui_prefs_set_int(struct fplinux_ui_prefs *prefs, const char *key,
			      long long value)
{
	if (!prefs || !valid_key(key)) {
		errno = EINVAL;
		return false;
	}
	return store_number(prefs, key, PREF_INT, value);
}

bool fplinux_ui_prefs_set_bool(struct fplinux_ui_prefs *prefs, const char *key,
			       bool value)
{
	if (!prefs || !valid_key(key)) {
		errno = EINVAL;
		return false;
	}
	return store_number(prefs, key, PREF_BOOL, value);
}

const uint8_t *fplinux_ui_prefs_get_cbor(const struct fplinux_ui_prefs *prefs,
					 const char *key, size_t *length)
{
	const struct preference *item;

	if (!prefs || !valid_key(key) || !length) {
		errno = EINVAL;
		return NULL;
	}
	item = find(prefs, key);
	if (!item || item->type != PREF_CBOR) {
		errno = item ? EINVAL : ENOENT;
		return NULL;
	}
	*length = item->length;
	return (const uint8_t *)item->data;
}

bool fplinux_ui_prefs_set_cbor(struct fplinux_ui_prefs *prefs, const char *key,
			       const uint8_t *data, size_t length)
{
	CborParser parser;
	CborValue value;

	if (!prefs || !valid_key(key) || !data || !length) {
		errno = EINVAL;
		return false;
	}
	if (length > FPLINUX_UI_PREFS_CBOR_MAX_BYTES) {
		errno = E2BIG;
		return false;
	}
	if (cbor_parser_init(data, length, 0, &parser, &value) ||
	    !cbor_value_is_container(&value) ||
	    !advance_cbor(&value, CBOR_MAX_CONTAINERS) ||
	    cbor_value_get_next_byte(&value) != data + length) {
		errno = EINVAL;
		return false;
	}
	return store(prefs, key, PREF_CBOR, data, length, 0);
}

/* Removing a key that is not there succeeds. */
bool fplinux_ui_prefs_remove(struct fplinux_ui_prefs *prefs, const char *key)
{
	struct preference *item;
	size_t index;

	if (!prefs || !valid_key(key)) {
		errno = EINVAL;
		return false;
	}
	item = find(prefs, key);
	if (!item)
		return true;
	index = (size_t)(item - prefs->items);
	free(item->key);
	free(item->data);
	memmove(item, item + 1,
		(prefs->count - index - 1) * sizeof(*prefs->items));
	--prefs->count;
	prefs->changed = true;
	return true;
}

static CborError write_bytes(void *stream, const void *data, size_t length,
			     CborEncoderAppendType type)
{
	(void)type;
	return fwrite(data, 1, length, stream) == length ? CborNoError :
							   CborErrorIO;
}

static CborError write_value(CborEncoder *encoder,
			     const struct preference *item)
{
	switch (item->type) {
	case PREF_TEXT:
		return cbor_encode_text_string(encoder, item->data,
					       item->length);
	case PREF_INT:
		return cbor_encode_int(encoder, item->number);
	case PREF_BOOL:
		return cbor_encode_boolean(encoder, item->number);
	case PREF_CBOR:
		return cbor_encode_raw(encoder, (const uint8_t *)item->data,
				       item->length);
	}
	return CborErrorInternalError;
}

static bool write_items(FILE *file, const struct fplinux_ui_prefs *prefs)
{
	CborEncoder encoder, map;

	/*
	 * Write the definite map header, then stream exactly one key and one
	 * value per entry. TinyCBOR appends embedded values without counting
	 * them as items, so the entries are encoded separately from the header.
	 */
	cbor_encoder_init_writer(&encoder, write_bytes, file);
	if (cbor_encoder_create_map(&encoder, &map, prefs->count))
		return false;
	for (size_t i = 0; i < prefs->count; ++i) {
		const struct preference *item = &prefs->items[i];

		cbor_encoder_init_writer(&encoder, write_bytes, file);
		if (cbor_encode_text_stringz(&encoder, item->key) ||
		    write_value(&encoder, item))
			return false;
	}
	return !ferror(file) && !fflush(file);
}

/* Makes the rename itself durable. */
static bool sync_directory(const char *path)
{
	int directory = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	int error;

	if (directory < 0)
		return false;
	if (fsync(directory) < 0) {
		error = errno;
		close(directory);
		errno = error;
		return false;
	}
	close(directory);
	return true;
}

/* Zero denotes the current directory for a relative first component. */
static size_t parent_length(const char *path, size_t length)
{
	while (length > 1 && path[length - 1] == '/')
		--length;
	while (length && path[length - 1] != '/')
		--length;
	while (length > 1 && path[length - 1] == '/')
		--length;
	return length;
}

static bool prepare_directory(struct fplinux_ui_prefs *prefs)
{
	char path[PATH_MAX];
	struct stat status;
	size_t length;
	int error;
	int fd;

	strcpy(path, prefs->directory);
	length = strlen(path);
	for (size_t i = 1; i <= length; ++i) {
		char saved = path[i];

		if (saved && saved != '/')
			continue;
		path[i] = '\0';
		if (stat(path, &status) < 0) {
			if (errno != ENOENT)
				return false;
			if (mkdir(path, 0700) < 0) {
				if (errno != EEXIST)
					return false;
			} else if (!prefs->parents_unsynced) {
				prefs->parent_sync_stop =
					parent_length(path, i);
				prefs->parents_unsynced = true;
			}
			if (stat(path, &status) < 0)
				return false;
		}
		if (!S_ISDIR(status.st_mode)) {
			errno = ENOTDIR;
			return false;
		}
		path[i] = saved;
	}
	fd = open(prefs->directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return false;
	if (fstat(fd, &status) < 0) {
		error = errno;
		goto fail;
	}
	if (status.st_uid != geteuid()) {
		error = EACCES;
		goto fail;
	}
	if ((status.st_mode & 07777) != 0700 && fchmod(fd, 0700) < 0) {
		error = errno;
		goto fail;
	}
	close(fd);
	return true;
fail:
	close(fd);
	errno = error;
	return false;
}

/* Newly created directory entries also need their parents synchronized. */
static bool sync_publication(struct fplinux_ui_prefs *prefs)
{
	char path[PATH_MAX];
	size_t length;

	strcpy(path, prefs->directory);
	length = strlen(path);
	while (length > 1 && path[length - 1] == '/')
		path[--length] = '\0';
	for (;;) {
		if (!sync_directory(path))
			return false;
		if (!prefs->parents_unsynced ||
		    length == prefs->parent_sync_stop)
			break;
		length = parent_length(path, length);
		if (!length)
			return sync_directory(".");
		path[length] = '\0';
	}
	return true;
}

static struct fplinux_storage_result
save_result(enum fplinux_storage_state state, int error)
{
	if (error)
		errno = error;
	return (struct fplinux_storage_result){ .state = state,
						.error = error };
}

/*
 * A new mode-0600 file in the same directory replaces the old one by rename,
 * so a crash leaves either the previous or the new preferences.
 */
struct fplinux_storage_result
fplinux_ui_prefs_save(struct fplinux_ui_prefs *prefs)
{
	char temporary[PATH_MAX];
	FILE *file;
	int error;
	int fd;

	if (!prefs)
		return save_result(FPLINUX_STORAGE_UNPUBLISHED, EINVAL);
	if (!prefs->changed) {
		if (prefs->pending_sync)
			goto synchronize;
		return save_result(FPLINUX_STORAGE_DURABLE, 0);
	}
	if (!prepare_directory(prefs))
		return save_result(FPLINUX_STORAGE_UNPUBLISHED, errno);
	if (snprintf(temporary, sizeof(temporary), "%s/.preferences.XXXXXX",
		     prefs->directory) >= (int)sizeof(temporary)) {
		return save_result(FPLINUX_STORAGE_UNPUBLISHED, ENAMETOOLONG);
	}
	fd = mkostemp(temporary, O_CLOEXEC);
	if (fd < 0)
		return save_result(FPLINUX_STORAGE_UNPUBLISHED, errno);
	if (fchmod(fd, 0600) < 0) {
		error = errno;
		close(fd);
		goto fail;
	}
	file = fdopen(fd, "w");
	if (!file) {
		error = errno;
		close(fd);
		goto fail;
	}
	errno = 0;
	if (!write_items(file, prefs) || fsync(fd) < 0) {
		error = errno ? errno : EIO;
		fclose(file);
		goto fail;
	}
	if (fclose(file)) {
		error = errno;
		goto fail;
	}
	if (rename(temporary, prefs->path) < 0) {
		error = errno;
		goto fail;
	}
	prefs->changed = false;
	prefs->pending_sync = true;
synchronize:
	if (!sync_publication(prefs))
		return save_result(FPLINUX_STORAGE_PUBLISHED_UNSYNCED, errno);
	prefs->pending_sync = false;
	prefs->parents_unsynced = false;
	return save_result(FPLINUX_STORAGE_DURABLE, 0);
fail:
	unlink(temporary);
	return save_result(FPLINUX_STORAGE_UNPUBLISHED, error);
}
