/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "fplinux-language.h"

static void expect_invalid(const char *directory)
{
	struct fplinux_language language;

	errno = 0;
	assert(!fplinux_language_load(directory, "zz", &language));
	assert(errno == EINVAL);
	assert(!language.code[0] && !language.name[0]);
}

/* The Russian file that the fplinux-language aport ships. */
static void test_shipped_russian(const char *shipped)
{
	struct fplinux_language ru;

	assert(fplinux_language_load(shipped, "ru", &ru));
	assert(!strcmp(ru.code, "ru"));
	assert(!strcmp(ru.name, "Русский"));
	assert(!strcmp(ru.lang, "ru_RU.UTF-8"));
	assert(ru.system && ru.input && ru.decimal == ',');
	assert(!strcmp(ru.date_long, "{weekday}, {day} {month.genitive}"));
	assert(!strcmp(ru.date_short, "{dd}.{mm}.{yyyy}"));
	assert(!strcmp(ru.weekday[0], "воскресенье"));
	assert(!strcmp(ru.weekday[2], "вторник"));
	assert(!strcmp(ru.weekday[6], "суббота"));
	assert(!strcmp(ru.month[0], "январь"));
	assert(!strcmp(ru.month[11], "декабрь"));
	assert(!strcmp(ru.month_genitive[2], "марта"));
	assert(!strcmp(ru.month_genitive[7], "августа"));
	assert(!strcmp(ru.indicator[FPLINUX_LANGUAGE_SENTENCE], "Абв"));
	assert(!strcmp(ru.indicator[FPLINUX_LANGUAGE_LOWER], "абв"));
	assert(!strcmp(ru.indicator[FPLINUX_LANGUAGE_UPPER], "АБВ"));
	assert(!strcmp(ru.multitap[0], " 0"));
	assert(!strcmp(ru.multitap[1], ".,?!1@'\"-()/:_;+&%*=$#^"));
	assert(!strcmp(ru.multitap[2], "абвг2"));
	assert(!strcmp(ru.multitap[3], "деёжз3"));
	assert(!strcmp(ru.multitap[8], "шщъы8"));
	assert(!strcmp(ru.multitap[9], "ьэюя9"));
}

static bool same_language(const struct fplinux_language *a,
			  const struct fplinux_language *b)
{
	bool same = !strcmp(a->code, b->code) && !strcmp(a->name, b->name) &&
		    !strcmp(a->lang, b->lang) && a->system == b->system &&
		    a->input == b->input && a->decimal == b->decimal &&
		    !strcmp(a->date_long, b->date_long) &&
		    !strcmp(a->date_short, b->date_short);

	for (size_t i = 0; i < 7; ++i)
		same = same && !strcmp(a->weekday[i], b->weekday[i]);
	for (size_t i = 0; i < 12; ++i)
		same = same && !strcmp(a->month[i], b->month[i]) &&
		       !strcmp(a->month_genitive[i], b->month_genitive[i]);
	for (size_t i = 0; i < 3; ++i)
		same = same && !strcmp(a->indicator[i], b->indicator[i]);
	for (size_t i = 0; i < FPLINUX_LANGUAGE_KEYS; ++i)
		same = same && !strcmp(a->multitap[i], b->multitap[i]);
	return same;
}

/* Without a file the built-in English is what the shipped file says. */
static void test_english(const char *shipped)
{
	struct fplinux_language builtin;
	struct fplinux_language file;

	fplinux_language_english(&builtin);
	assert(!strcmp(builtin.code, "en"));
	assert(!strcmp(builtin.name, "English"));
	assert(!strcmp(builtin.lang, "en_US.UTF-8"));
	assert(builtin.system && builtin.input && builtin.decimal == '.');
	assert(!strcmp(builtin.date_long, "{weekday}, {month} {day}"));
	assert(!strcmp(builtin.date_short, "{mm}/{dd}/{yyyy}"));
	assert(!strcmp(builtin.weekday[2], "Tuesday"));
	assert(!strcmp(builtin.month[7], "August"));
	assert(!strcmp(builtin.month_genitive[7], "August"));
	assert(!strcmp(builtin.indicator[FPLINUX_LANGUAGE_SENTENCE], "Abc"));
	assert(!strcmp(builtin.multitap[1], ".,?!1@'\"-()/:_;+&%*=$#^"));
	assert(!strcmp(builtin.multitap[7], "pqrs7"));
	assert(fplinux_language_load(shipped, "en", &file));
	assert(same_language(&builtin, &file));
}

static void test_shipped_bangla(const char *shipped)
{
	struct fplinux_language language;
	char codes[3][FPLINUX_LANGUAGE_CODE_BYTES];

	assert(fplinux_language_load(shipped, "bn", &language));
	assert(!strcmp(language.code, "bn"));
	assert(!strcmp(language.name, "বাংলা"));
	assert(!strcmp(language.lang, "bn_BD.UTF-8"));
	assert(language.system && !language.input);
	assert(language.decimal == '.');
	assert(!strcmp(language.date_long, "{weekday}, {day} {month}"));
	assert(!strcmp(language.date_short, "{dd}/{mm}/{yyyy}"));
	assert(!strcmp(language.weekday[4], "বৃহস্পতিবার"));
	assert(!strcmp(language.month[1], "ফেব্রুয়ারি"));

	assert(fplinux_language_list(shipped, codes, 3) == 3);
	assert(!strcmp(codes[0], "bn"));
	assert(!strcmp(codes[1], "en"));
	assert(!strcmp(codes[2], "ru"));
}

static void test_input_language(const char *scratch)
{
	struct fplinux_language language;

	assert(fplinux_language_load(scratch, "xx", &language));
	assert(!strcmp(language.code, "xx"));
	assert(!strcmp(language.name, "Back\\slash=x"));
	assert(!language.system && language.input);
	assert(language.decimal == '.');
	assert(!language.lang[0] && !language.weekday[0][0]);
	assert(!strcmp(language.multitap[0], " 0"));
	assert(!strcmp(language.multitap[2], "ß€😀2"));
	assert(!language.multitap[3][0]);
	assert(!language.month[0][0]);
}

static void test_codes(const char *scratch)
{
	static const char *const invalid[] = { "RU",   "russ", "r",
					       "../x", "",     "r1" };
	struct fplinux_language language;

	for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
		errno = 0;
		assert(!fplinux_language_load(scratch, invalid[i], &language));
		assert(errno == EINVAL);
	}
	errno = 0;
	assert(!fplinux_language_load(scratch, "qq", &language));
	assert(errno == ENOENT);
}

/* Files that load, by code in byte order; the count includes all of them. */
static void test_list(const char *directory)
{
	char codes[3][FPLINUX_LANGUAGE_CODE_BYTES];

	assert(fplinux_language_list(directory, codes, 3) == 3);
	assert(!strcmp(codes[0], "en"));
	assert(!strcmp(codes[1], "kab"));
	assert(!strcmp(codes[2], "ru"));
	memset(codes, 0, sizeof(codes));
	assert(fplinux_language_list(directory, codes, 2) == 3);
	assert(!strcmp(codes[0], "en"));
	assert(!strcmp(codes[1], "kab"));
	assert(!codes[2][0]);
	assert(fplinux_language_list(directory, NULL, 0) == 3);
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "invalid")) {
		expect_invalid(argv[2]);
		return 0;
	}
	assert(argc == 4);
	test_shipped_russian(argv[1]);
	test_english(argv[1]);
	test_shipped_bangla(argv[1]);
	test_input_language(argv[2]);
	test_codes(argv[2]);
	test_list(argv[3]);
	puts("fplinux-language: OK");
	return 0;
}
