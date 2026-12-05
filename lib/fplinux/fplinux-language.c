/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _POSIX_C_SOURCE 200809L
#include "fplinux-language.h"
#include "fplinux-utf8.h"

#include <tinycbor/cbor.h>

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LANGUAGE_RECORD_BYTES 4096

enum language_field {
	LANGUAGE_NAME,
	LANGUAGE_LANG,
	LANGUAGE_SYSTEM,
	LANGUAGE_INPUT,
	LANGUAGE_DECIMAL,
	LANGUAGE_DATE_LONG,
	LANGUAGE_DATE_SHORT,
	LANGUAGE_INDICATOR,
	LANGUAGE_WEEKDAY,
	LANGUAGE_MONTH,
	LANGUAGE_MONTH_GENITIVE,
	LANGUAGE_MULTITAP,
	LANGUAGE_FIELD_COUNT,
};

static const char *const language_keys[LANGUAGE_FIELD_COUNT] = {
	[LANGUAGE_NAME] = "name",
	[LANGUAGE_LANG] = "lang",
	[LANGUAGE_SYSTEM] = "system",
	[LANGUAGE_INPUT] = "input",
	[LANGUAGE_DECIMAL] = "decimal",
	[LANGUAGE_DATE_LONG] = "date.long",
	[LANGUAGE_DATE_SHORT] = "date.short",
	[LANGUAGE_INDICATOR] = "input.indicator",
	[LANGUAGE_WEEKDAY] = "weekday",
	[LANGUAGE_MONTH] = "month",
	[LANGUAGE_MONTH_GENITIVE] = "month.genitive",
	[LANGUAGE_MULTITAP] = "multitap",
};

/* Placeholders of the date patterns, as fplinux_ui_format_date() uses them. */
static const char *const date_fields[] = {
	"weekday", "day", "dd", "month", "month.genitive", "mm", "yyyy",
};

static const struct fplinux_language english = {
	.code = "en",
	.name = "English",
	.lang = "en_US.UTF-8",
	.system = true,
	.input = true,
	.decimal = '.',
	.date_long = "{weekday}, {month} {day}",
	.date_short = "{mm}/{dd}/{yyyy}",
	.weekday = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday",
		     "Friday", "Saturday" },
	.month = { "January", "February", "March", "April", "May", "June",
		   "July", "August", "September", "October", "November",
		   "December" },
	.month_genitive = { "January", "February", "March", "April", "May",
			    "June", "July", "August", "September", "October",
			    "November", "December" },
	.indicator = {
		[FPLINUX_LANGUAGE_SENTENCE] = "Abc",
		[FPLINUX_LANGUAGE_LOWER] = "abc",
		[FPLINUX_LANGUAGE_UPPER] = "ABC",
	},
	.multitap = { " 0", ".,?!1@'\"-()/:_;+&%*=$#^", "abc2", "def3", "ghi4",
		      "jkl5", "mno6", "pqrs7", "tuv8", "wxyz9" },
};

void fplinux_language_english(struct fplinux_language *language)
{
	*language = english;
}

/* [a-z]{2,3}: a language code is also a file name. */
static bool is_code(const char *code)
{
	size_t length = strspn(code, "abcdefghijklmnopqrstuvwxyz");

	return (length == 2 || length == 3) && !code[length];
}

static bool read_text(CborValue *item, char *text, size_t capacity)
{
	const unsigned char *cursor;
	const unsigned char *end;
	size_t length;
	CborValue next;

	if (!cbor_value_is_text_string(item) ||
	    cbor_value_get_string_length(item, &length) != CborNoError ||
	    length >= capacity ||
	    cbor_value_copy_text_string(item, text, &capacity, &next) !=
		    CborNoError)
		return false;
	cursor = (const unsigned char *)text;
	end = cursor + length;
	/* C0, DEL and C1 have no place in language text. This includes NUL. */
	while (cursor < end) {
		uint32_t code;

		if (!fplinux_utf8_next(&cursor, end, &code) || code < 0x20 ||
		    (code >= 0x7f && code <= 0x9f))
			return false;
	}
	*item = next;
	return true;
}

static bool read_text_array(CborValue *item,
			    char texts[][FPLINUX_LANGUAGE_TEXT_BYTES],
			    size_t count)
{
	CborValue text;
	size_t length;

	if (!cbor_value_is_array(item) ||
	    cbor_value_get_array_length(item, &length) != CborNoError ||
	    length != count ||
	    cbor_value_enter_container(item, &text) != CborNoError)
		return false;
	for (size_t i = 0; i < count; ++i)
		if (!read_text(&text, texts[i], sizeof(*texts)))
			return false;
	return cbor_value_leave_container(item, &text) == CborNoError;
}

/* Literal text and the date_fields placeholders in braces. */
static bool is_date_pattern(const char *pattern)
{
	if (!pattern[0])
		return false;
	while (*pattern) {
		const char *close;
		size_t length;
		bool known = false;

		if (*pattern == '}')
			return false;
		if (*pattern != '{') {
			++pattern;
			continue;
		}
		close = strchr(pattern, '}');
		if (!close)
			return false;
		length = (size_t)(close - pattern - 1);
		for (size_t i = 0;
		     i < sizeof(date_fields) / sizeof(*date_fields); ++i)
			known = known ||
				(strlen(date_fields[i]) == length &&
				 !strncmp(pattern + 1, date_fields[i], length));
		if (!known)
			return false;
		pattern = close + 1;
	}
	return true;
}

/* A LANG value such as ru_RU.UTF-8 or sr_RS@latin. */
static bool is_lang(const char *lang)
{
	size_t length = strspn(lang,
			       "abcdefghijklmnopqrstuvwxyz"
			       "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._@-");

	return length && !lang[length];
}

/*
 * A system language needs everything that formats dates and numbers; an
 * input language its mode indicators. The key maps are checked by the
 * multi-tap engine, which knows what a usable map is.
 */
static bool finish(struct fplinux_language *language)
{
	if (!language->name[0])
		return false;
	if (!language->decimal && !language->system)
		language->decimal = '.';
	else if (language->decimal != '.' && language->decimal != ',')
		return false;
	if (language->system) {
		if (!is_lang(language->lang) ||
		    !is_date_pattern(language->date_long) ||
		    !is_date_pattern(language->date_short))
			return false;
		for (size_t i = 0; i < 7; ++i)
			if (!language->weekday[i][0])
				return false;
		for (size_t i = 0; i < 12; ++i)
			if (!language->month[i][0] ||
			    !language->month_genitive[i][0])
				return false;
	}
	if (language->input)
		for (size_t i = 0; i < 3; ++i)
			if (!language->indicator[i][0])
				return false;
	return true;
}

static bool read_field(CborValue *item, enum language_field field,
		       struct fplinux_language *language)
{
	const size_t text = FPLINUX_LANGUAGE_TEXT_BYTES;
	char decimal[2];
	bool *flag;

	switch (field) {
	case LANGUAGE_NAME:
		return read_text(item, language->name, text);
	case LANGUAGE_LANG:
		return read_text(item, language->lang, text);
	case LANGUAGE_SYSTEM:
	case LANGUAGE_INPUT:
		flag = field == LANGUAGE_SYSTEM ? &language->system :
						  &language->input;
		return cbor_value_is_boolean(item) &&
		       cbor_value_get_boolean(item, flag) == CborNoError &&
		       cbor_value_advance_fixed(item) == CborNoError;
	case LANGUAGE_DECIMAL:
		if (!read_text(item, decimal, sizeof(decimal)))
			return false;
		language->decimal = decimal[0];
		return true;
	case LANGUAGE_DATE_LONG:
		return read_text(item, language->date_long, text);
	case LANGUAGE_DATE_SHORT:
		return read_text(item, language->date_short, text);
	case LANGUAGE_INDICATOR:
		return read_text_array(item, language->indicator, 3);
	case LANGUAGE_WEEKDAY:
		return read_text_array(item, language->weekday, 7);
	case LANGUAGE_MONTH:
		return read_text_array(item, language->month, 12);
	case LANGUAGE_MONTH_GENITIVE:
		return read_text_array(item, language->month_genitive, 12);
	case LANGUAGE_MULTITAP:
		return read_text_array(item, language->multitap,
				       FPLINUX_LANGUAGE_KEYS);
	default:
		return false;
	}
}

static bool decode_language(const uint8_t *data, size_t length,
			    struct fplinux_language *language)
{
	CborParser parser;
	CborValue root;
	CborValue item;
	size_t count;
	unsigned int seen = 0;

	if (cbor_parser_init(data, length, 0, &parser, &root) != CborNoError ||
	    !cbor_value_is_map(&root) ||
	    cbor_value_get_map_length(&root, &count) != CborNoError ||
	    count > LANGUAGE_FIELD_COUNT ||
	    cbor_value_enter_container(&root, &item) != CborNoError)
		return false;
	while (!cbor_value_at_end(&item)) {
		char key[sizeof("input.indicator")];
		enum language_field field;

		if (!read_text(&item, key, sizeof(key)) ||
		    cbor_value_at_end(&item))
			return false;
		for (field = 0; field < LANGUAGE_FIELD_COUNT; ++field)
			if (!strcmp(key, language_keys[field]))
				break;
		if (field == LANGUAGE_FIELD_COUNT || (seen & (1U << field)) ||
		    !read_field(&item, field, language))
			return false;
		seen |= 1U << field;
	}
	return cbor_value_leave_container(&root, &item) == CborNoError &&
	       cbor_value_get_next_byte(&root) == data + length &&
	       finish(language);
}

static int read_file(FILE *file, struct fplinux_language *language)
{
	uint8_t data[LANGUAGE_RECORD_BYTES + 1];
	size_t length;

	errno = 0;
	length = fread(data, 1, sizeof(data), file);
	if (ferror(file))
		return errno ? errno : EIO;
	if (length > LANGUAGE_RECORD_BYTES ||
	    !decode_language(data, length, language))
		return EINVAL;
	return 0;
}

bool fplinux_language_load(const char *directory, const char *code,
			   struct fplinux_language *language)
{
	char path[PATH_MAX];
	FILE *file;
	int error;

	memset(language, 0, sizeof(*language));
	if (!directory || !code || !is_code(code)) {
		errno = EINVAL;
		return false;
	}
	if (snprintf(path, sizeof(path), "%s/%s", directory, code) >=
	    (int)sizeof(path)) {
		errno = ENAMETOOLONG;
		return false;
	}
	file = fopen(path, "re");
	if (!file)
		return false;
	error = read_file(file, language);
	fclose(file);
	if (error) {
		memset(language, 0, sizeof(*language));
		errno = error;
		return false;
	}
	strcpy(language->code, code);
	return true;
}

/* Lists codes whose files load, keeping the first capacity in byte order. */
size_t fplinux_language_list(const char *directory,
			     char codes[][FPLINUX_LANGUAGE_CODE_BYTES],
			     size_t capacity)
{
	struct fplinux_language language;
	struct dirent *entry;
	size_t count = 0;
	DIR *entries;

	if (!directory) {
		errno = EINVAL;
		return 0;
	}
	entries = opendir(directory);
	if (!entries)
		return 0;
	while ((entry = readdir(entries))) {
		size_t at;

		if (!is_code(entry->d_name) ||
		    !fplinux_language_load(directory, entry->d_name, &language))
			continue;
		at = count < capacity ? count : capacity;
		++count;
		/* Insertion in order; a code past the capacity drops out. */
		while (at && strcmp(entry->d_name, codes[at - 1]) < 0) {
			if (at < capacity)
				strcpy(codes[at], codes[at - 1]);
			--at;
		}
		if (at < capacity)
			strcpy(codes[at], entry->d_name);
	}
	closedir(entries);
	return count;
}
