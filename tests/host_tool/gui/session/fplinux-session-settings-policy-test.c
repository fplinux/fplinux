/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
/*
 * Host unit test of settings, time, language and file policy.
 */
#include "session-power.h"
#include "session-settings.h"

#include <tinycbor/cbor.h>

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static unsigned int failures;
/* Language files: en, ru and ast are system languages, kk is input only. */
static char languages[] = "/tmp/fplinux-session-languages-XXXXXX";

static void check(bool condition, const char *message)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", message);
		++failures;
	}
}

static void test_setting_values(void)
{
	static const char *const valid_brightness[] = { "1", "7", "10" };
	static const char *const invalid_brightness[] = {
		"0", "11", "01", "+5", " 5", "5 ", "", "five",
	};
	static const char *const invalid_screen_off[] = { "45", "030", "0",
							  "-30" };
	static const char *const invalid_auto_lock[] = { "OFF", "-1", "10",
							 "05" };
	/* Missing, input-only, misspelt or path-like codes. */
	static const char *const invalid_locale[] = {
		"de", "kk", "EN", "e", "enus", "", "../ru", "ru/", "r1",
	};
	static const char *const invalid_theme[] = {
		"Dark", "LIGHT", "", " dark", "dark ", "blue", "0", "1",
	};
	struct fplinux_session_settings settings;
	struct fplinux_language language;
	char value[32];
	unsigned int i;

	fplinux_session_settings_defaults(&settings, languages);
	check(!settings.has_brightness && settings.screen_off_seconds == 30 &&
		      settings.auto_lock_seconds == 5 &&
		      !strcmp(settings.locale, "en") &&
		      !strcmp(settings.input_locale, "en") &&
		      !strcmp(settings.lang, "en_US.UTF-8") &&
		      settings.theme == FPLINUX_UI_SESSION_THEME_LIGHT,
	      "defaults are 30 s, auto-lock 5 s, English and the light theme");
	check(fplinux_session_setting_find("screen_off_seconds") ==
			      FPLINUX_SESSION_SETTING_SCREEN_OFF &&
		      fplinux_session_setting_find("time") ==
			      FPLINUX_SESSION_SETTING_TIME &&
		      fplinux_session_setting_find("theme") ==
			      FPLINUX_SESSION_SETTING_THEME &&
		      fplinux_session_setting_find("input_locale") ==
			      FPLINUX_SESSION_SETTING_INPUT_LOCALE &&
		      fplinux_session_setting_find("bogus") ==
			      FPLINUX_SESSION_SETTING_UNKNOWN &&
		      fplinux_session_setting_find("") ==
			      FPLINUX_SESSION_SETTING_UNKNOWN,
	      "setting names are exact");
	for (i = 0; i < sizeof(valid_brightness) / sizeof(*valid_brightness);
	     ++i)
		check(fplinux_session_settings_parse(
			      &settings, languages,
			      FPLINUX_SESSION_SETTING_BRIGHTNESS,
			      valid_brightness[i]),
		      "brightness 1...10 is accepted");
	check(settings.has_brightness && settings.brightness == 10,
	      "brightness is stored");
	for (i = 0;
	     i < sizeof(invalid_brightness) / sizeof(*invalid_brightness); ++i)
		check(!fplinux_session_settings_parse(
			      &settings, languages,
			      FPLINUX_SESSION_SETTING_BRIGHTNESS,
			      invalid_brightness[i]),
		      "brightness outside 1...10 or non-canonical is rejected");
	check(fplinux_session_settings_parse(&settings, languages,
					     FPLINUX_SESSION_SETTING_SCREEN_OFF,
					     "120") &&
		      settings.screen_off_seconds == 120,
	      "screen timeout 120 is accepted");
	for (i = 0;
	     i < sizeof(invalid_screen_off) / sizeof(*invalid_screen_off); ++i)
		check(!fplinux_session_settings_parse(
			      &settings, languages,
			      FPLINUX_SESSION_SETTING_SCREEN_OFF,
			      invalid_screen_off[i]),
		      "screen timeout outside the list is rejected");
	check(fplinux_session_settings_parse(&settings, languages,
					     FPLINUX_SESSION_SETTING_AUTO_LOCK,
					     "off") &&
		      settings.auto_lock_seconds ==
			      FPLINUX_SESSION_AUTO_LOCK_OFF,
	      "auto-lock off is accepted");
	check(fplinux_session_settings_format(&settings,
					      FPLINUX_SESSION_SETTING_AUTO_LOCK,
					      value, sizeof(value)) &&
		      !strcmp(value, "off"),
	      "auto-lock off is reported as off");
	check(fplinux_session_settings_parse(&settings, languages,
					     FPLINUX_SESSION_SETTING_AUTO_LOCK,
					     "0") &&
		      settings.auto_lock_seconds == 0,
	      "auto-lock 0 is accepted");
	for (i = 0; i < sizeof(invalid_auto_lock) / sizeof(*invalid_auto_lock);
	     ++i)
		check(!fplinux_session_settings_parse(
			      &settings, languages,
			      FPLINUX_SESSION_SETTING_AUTO_LOCK,
			      invalid_auto_lock[i]),
		      "auto-lock outside the list is rejected");
	check(fplinux_session_settings_parse(&settings, languages,
					     FPLINUX_SESSION_SETTING_LOCALE,
					     "ast") &&
		      !strcmp(settings.locale, "ast") &&
		      !strcmp(settings.lang, "ast_ES.UTF-8"),
	      "an installed system language is a locale with its LANG");
	check(fplinux_session_settings_parse(&settings, languages,
					     FPLINUX_SESSION_SETTING_LOCALE,
					     "en") &&
		      !strcmp(settings.lang, "en_US.UTF-8"),
	      "English is a locale with its LANG");
	check(fplinux_language_load(languages, "kk", &language) &&
		      !language.system,
	      "the input-only language file is valid");
	for (i = 0; i < sizeof(invalid_locale) / sizeof(*invalid_locale); ++i)
		check(!fplinux_session_settings_parse(
			      &settings, languages,
			      FPLINUX_SESSION_SETTING_LOCALE,
			      invalid_locale[i]),
		      "a locale needs a system language file");
	check(!strcmp(settings.locale, "en") &&
		      !strcmp(settings.lang, "en_US.UTF-8"),
	      "a rejected locale keeps the current language");
	check(!fplinux_session_settings_parse(
		      &settings, NULL, FPLINUX_SESSION_SETTING_LOCALE, "ru"),
	      "no locale can be chosen without language files");
	check(!strcmp(settings.input_locale, "en"),
	      "changing the UI language keeps the input language");
	check(fplinux_session_settings_parse(
		      &settings, languages,
		      FPLINUX_SESSION_SETTING_INPUT_LOCALE, "kk") &&
		      !strcmp(settings.input_locale, "kk") &&
		      !strcmp(settings.locale, "en") &&
		      !strcmp(settings.lang, "en_US.UTF-8"),
	      "an input-only language changes input without changing UI or LANG");
	check(fplinux_session_settings_format(
		      &settings, FPLINUX_SESSION_SETTING_INPUT_LOCALE, value,
		      sizeof(value)) &&
		      !strcmp(value, "kk"),
	      "input language is formatted as its code");
	{
		static const char *const invalid_input[] = {
			"ast", "de",	"EN",  "e",  "enus",
			"",    "../ru", "ru/", "r1",
		};
		for (i = 0; i < sizeof(invalid_input) / sizeof(*invalid_input);
		     ++i)
			check(!fplinux_session_settings_parse(
				      &settings, languages,
				      FPLINUX_SESSION_SETTING_INPUT_LOCALE,
				      invalid_input[i]),
			      "input language needs an installed input-enabled definition");
	}
	check(!strcmp(settings.input_locale, "kk"),
	      "a rejected input language keeps the selected one");
	check(fplinux_session_settings_parse(
		      &settings, NULL, FPLINUX_SESSION_SETTING_INPUT_LOCALE,
		      "en") &&
		      !strcmp(settings.input_locale, "en"),
	      "built-in English input is available without language files");
	check(!fplinux_session_settings_parse(&settings, languages,
					      FPLINUX_SESSION_SETTING_TIME,
					      "2026-10-01 12:00"),
	      "time is not a persistent setting");
	check(fplinux_session_settings_parse(&settings, languages,
					     FPLINUX_SESSION_SETTING_THEME,
					     "dark") &&
		      settings.theme == FPLINUX_UI_SESSION_THEME_DARK &&
		      fplinux_session_settings_format(
			      &settings, FPLINUX_SESSION_SETTING_THEME, value,
			      sizeof(value)) &&
		      !strcmp(value, "dark"),
	      "the dark theme is accepted and reported as dark");
	for (i = 0; i < sizeof(invalid_theme) / sizeof(*invalid_theme); ++i)
		check(!fplinux_session_settings_parse(
			      &settings, languages,
			      FPLINUX_SESSION_SETTING_THEME, invalid_theme[i]),
		      "a theme is exactly light or dark");
	check(settings.theme == FPLINUX_UI_SESSION_THEME_DARK,
	      "a rejected theme keeps the current one");
	check(fplinux_session_settings_parse(&settings, languages,
					     FPLINUX_SESSION_SETTING_THEME,
					     "light") &&
		      settings.theme == FPLINUX_UI_SESSION_THEME_LIGHT &&
		      fplinux_session_settings_format(
			      &settings, FPLINUX_SESSION_SETTING_THEME, value,
			      sizeof(value)) &&
		      !strcmp(value, "light"),
	      "the light theme is accepted and reported as light");
}

static void test_time_values(void)
{
	static const struct fplinux_ui_setting_time invalid[] = {
		{ 2026, 2, 29, 10, 0, 0 },  { 1979, 12, 31, 23, 59, 0 },
		{ 2100, 1, 1, 0, 0, 0 },    { 2026, 10, 1, 24, 0, 0 },
		{ 2026, 10, 1, 12, 60, 0 }, { 2026, 0, 10, 10, 0, 0 },
		{ 2026, 4, 31, 10, 0, 0 },  { 2026, 10, 1, 12, 34, 60 },
	};
	struct fplinux_ui_setting_time value = { 2026, 10, 1, 12, 34, 0 };
	time_t seconds = 0;
	unsigned int i;

	setenv("TZ", "UTC0", 1);
	tzset();
	check(fplinux_session_time_setpoint(&value, &seconds) &&
		      seconds == 1790858040,
	      "local time without a zone is UTC");
	value.second = 56;
	check(fplinux_session_time_setpoint(&value, &seconds) &&
		      seconds == 1790858040 + 56,
	      "seconds are accepted, so a date-only edit keeps them");
	value = (struct fplinux_ui_setting_time){ 2024, 2, 29, 10, 0, 0 };
	check(fplinux_session_time_setpoint(&value, &seconds) &&
		      seconds == 1709200800,
	      "a leap day is accepted");
	for (i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
		check(!fplinux_session_time_setpoint(&invalid[i], &seconds),
		      "malformed or out-of-range time is rejected");
}

static void test_autosleep_values(void)
{
	static const struct {
		const char *name;
		enum fplinux_ui_autosleep_mode mode;
	} modes[] = {
		{ "off", FPLINUX_UI_AUTOSLEEP_OFF },
		{ "normal", FPLINUX_UI_AUTOSLEEP_NORMAL },
		{ "deep", FPLINUX_UI_AUTOSLEEP_DEEP },
	};
	struct fplinux_session_settings settings;
	struct fplinux_ui_setting request = {
		.kind = FPLINUX_UI_SETTING_AUTOSLEEP,
		.operation = FPLINUX_UI_SETTING_SET,
	};
	char value[16];

	fplinux_session_settings_defaults(&settings, languages);
	for (size_t i = 0; i < sizeof(modes) / sizeof(*modes); ++i) {
		check(fplinux_session_settings_parse(
			      &settings, languages,
			      FPLINUX_SESSION_SETTING_AUTOSLEEP,
			      modes[i].name) &&
			      settings.autosleep == modes[i].mode,
		      "session.conf spelling selects the matching autosleep mode");
		settings.autosleep = modes[i].mode == FPLINUX_UI_AUTOSLEEP_OFF ?
					     FPLINUX_UI_AUTOSLEEP_DEEP :
					     FPLINUX_UI_AUTOSLEEP_OFF;
		request.value.autosleep = modes[i].mode;
		check(fplinux_session_settings_apply(&settings, languages,
						     &request) &&
			      fplinux_session_settings_value(&settings,
							     request.kind)
					      .autosleep == modes[i].mode &&
			      fplinux_session_settings_format(
				      &settings,
				      FPLINUX_SESSION_SETTING_AUTOSLEEP, value,
				      sizeof(value)) &&
			      !strcmp(value, modes[i].name),
		      "the typed setting round-trips with its canonical spelling");
	}
	request.value.autosleep = FPLINUX_UI_AUTOSLEEP_COUNT;
	check(!fplinux_session_settings_apply(&settings, languages, &request) &&
		      settings.autosleep == FPLINUX_UI_AUTOSLEEP_DEEP,
	      "a rejected mode keeps the stored preference");
}

static bool file_is(const char *path, const void *expected, size_t length)
{
	unsigned char text[512];
	size_t bytes;
	FILE *file = fopen(path, "rb");

	if (!file)
		return false;
	bytes = fread(text, 1, sizeof(text), file);
	fclose(file);
	return bytes == length && !memcmp(text, expected, length);
}

static void write_bytes(const char *path, const void *data, size_t length)
{
	FILE *file = fopen(path, "wb");

	if (!file || fwrite(data, 1, length, file) != length || fclose(file)) {
		fprintf(stderr, "FAIL: cannot write %s\n", path);
		exit(1);
	}
}

/* Build a language record independently from the production reader. */
static void write_language(const char *directory, const char *code,
			   const char *name, const char *lang, bool system,
			   bool input)
{
	unsigned char data[2048];
	CborEncoder encoder, map, array;
	char path[PATH_MAX];
	char text[32];

#define ENCODE(expression)                                                   \
	do {                                                                 \
		if ((expression) != CborNoError) {                           \
			fprintf(stderr, "FAIL: cannot encode language %s\n", \
				code);                                       \
			exit(1);                                             \
		}                                                            \
	} while (0)

	cbor_encoder_init(&encoder, data, sizeof(data), 0);
	ENCODE(cbor_encoder_create_map(&encoder, &map, input ? 11 : 10));
	ENCODE(cbor_encode_text_stringz(&map, "name"));
	ENCODE(cbor_encode_text_stringz(&map, name));
	ENCODE(cbor_encode_text_stringz(&map, "lang"));
	ENCODE(cbor_encode_text_stringz(&map, lang));
	ENCODE(cbor_encode_text_stringz(&map, "system"));
	ENCODE(cbor_encode_boolean(&map, system));
	ENCODE(cbor_encode_text_stringz(&map, "input"));
	ENCODE(cbor_encode_boolean(&map, input));
	ENCODE(cbor_encode_text_stringz(&map, "decimal"));
	ENCODE(cbor_encode_text_stringz(&map, ","));
	ENCODE(cbor_encode_text_stringz(&map, "date.long"));
	ENCODE(cbor_encode_text_stringz(&map,
					"{weekday}, {day} {month.genitive}"));
	ENCODE(cbor_encode_text_stringz(&map, "date.short"));
	ENCODE(cbor_encode_text_stringz(&map, "{dd}.{mm}.{yyyy}"));
	if (input) {
		bool english = !strcmp(code, "en");

		ENCODE(cbor_encode_text_stringz(&map, "input.indicator"));
		ENCODE(cbor_encoder_create_array(&map, &array, 3));
		ENCODE(cbor_encode_text_stringz(&array,
						english ? "Abc" : "Абв"));
		ENCODE(cbor_encode_text_stringz(&array,
						english ? "abc" : "абв"));
		ENCODE(cbor_encode_text_stringz(&array,
						english ? "ABC" : "АБВ"));
		ENCODE(cbor_encoder_close_container(&map, &array));
	}
	ENCODE(cbor_encode_text_stringz(&map, "weekday"));
	ENCODE(cbor_encoder_create_array(&map, &array, 7));
	for (int i = 0; i < 7; ++i) {
		snprintf(text, sizeof(text), "day %d", i);
		ENCODE(cbor_encode_text_stringz(&array, text));
	}
	ENCODE(cbor_encoder_close_container(&map, &array));
	for (int genitive = 0; genitive < 2; ++genitive) {
		ENCODE(cbor_encode_text_stringz(
			&map, genitive ? "month.genitive" : "month"));
		ENCODE(cbor_encoder_create_array(&map, &array, 12));
		for (int i = 1; i <= 12; ++i) {
			snprintf(text, sizeof(text),
				 genitive ? "of %d" : "month %d", i);
			ENCODE(cbor_encode_text_stringz(&array, text));
		}
		ENCODE(cbor_encoder_close_container(&map, &array));
	}
	ENCODE(cbor_encoder_close_container(&encoder, &map));
#undef ENCODE

	snprintf(path, sizeof(path), "%s/%s", directory, code);
	write_bytes(path, data, cbor_encoder_get_buffer_size(&encoder, data));
}

static void make_languages(void)
{
	if (!mkdtemp(languages)) {
		fprintf(stderr, "FAIL: cannot create a languages directory\n");
		exit(1);
	}
	write_language(languages, "en", "English", "en_US.UTF-8", true, true);
	write_language(languages, "ru", "Русский", "ru_RU.UTF-8", true, true);
	write_language(languages, "ast", "Asturianu", "ast_ES.UTF-8", true,
		       false);
	write_language(languages, "kk", "Қазақ", "kk_KZ.UTF-8", false, true);
}

static void remove_languages(void)
{
	static const char *const codes[] = { "en", "ru", "ast", "kk" };
	char path[PATH_MAX];
	unsigned int i;

	for (i = 0; i < sizeof(codes) / sizeof(*codes); ++i) {
		snprintf(path, sizeof(path), "%s/%s", languages, codes[i]);
		unlink(path);
	}
	rmdir(languages);
}

static void test_default_language(void)
{
	char english_only[] = "/tmp/fplinux-session-english-XXXXXX";
	struct fplinux_session_settings settings;
	char path[PATH_MAX];

	if (!mkdtemp(english_only)) {
		fprintf(stderr, "FAIL: cannot create a languages directory\n");
		exit(1);
	}
	/* Its LANG differs from the built-in English to tell the two apart. */
	write_language(english_only, "en", "English", "en_GB.UTF-8", true,
		       false);
	fplinux_session_settings_defaults(&settings, english_only);
	check(!strcmp(settings.locale, "en") &&
		      !strcmp(settings.lang, "en_GB.UTF-8") &&
		      !strcmp(settings.input_locale, "en"),
	      "the default uses the installed English definition");
	check(!fplinux_session_settings_parse(
		      &settings, english_only,
		      FPLINUX_SESSION_SETTING_INPUT_LOCALE, "en"),
	      "an installed English definition with input disabled is rejected");
	write_language(english_only, "ru", "Русский", "ru_RU.UTF-8", true,
		       false);
	fplinux_session_settings_defaults(&settings, english_only);
	check(!strcmp(settings.locale, "en") &&
		      !strcmp(settings.lang, "en_GB.UTF-8") &&
		      !strcmp(settings.input_locale, "en"),
	      "English precedes Russian when both are installed");
	snprintf(path, sizeof(path), "%s/en", english_only);
	unlink(path);
	fplinux_session_settings_defaults(&settings, english_only);
	check(!strcmp(settings.locale, "ru") &&
		      !strcmp(settings.input_locale, "en"),
	      "a UI language with input disabled defaults input to English");
	snprintf(path, sizeof(path), "%s/ru", english_only);
	unlink(path);
	check(fplinux_session_settings_parse(
		      &settings, english_only,
		      FPLINUX_SESSION_SETTING_INPUT_LOCALE, "en") &&
		      !strcmp(settings.input_locale, "en"),
	      "missing English input uses the built-in definition");
	rmdir(english_only);
	fplinux_session_settings_defaults(&settings, NULL);
	check(!strcmp(settings.locale, "en") &&
		      !strcmp(settings.lang, "en_US.UTF-8") &&
		      !strcmp(settings.input_locale, "en"),
	      "without language files the default is the built-in English");
}

/* Literal definite-length CBOR maps, independent of the settings encoder. */
#define SETTINGS_FIELDS(locale, input, theme) \
	"\x6c"                                \
	"audio_output"                        \
	"\x64"                                \
	"AUTO"                                \
	"\x72"                                \
	"screen_off_seconds"                  \
	"\x62"                                \
	"30"                                  \
	"\x71"                                \
	"auto_lock_seconds"                   \
	"\x61"                                \
	"5"                                   \
	"\x66"                                \
	"locale" locale "\x6c"                \
	"input_locale" input "\x65"           \
	"theme" theme "\x6e"                  \
	"midi_soundfont"                      \
	"\x67"                                \
	"default"                             \
	"\x6c"                                \
	"wifi_enabled"                        \
	"\x61"                                \
	"0"                                   \
	"\x71"                                \
	"bluetooth_enabled"                   \
	"\x61"                                \
	"0"                                   \
	"\x71"                                \
	"bluetooth_receive"                   \
	"\x61"                                \
	"1"
#define WRITE_LITERAL(path, literal) \
	write_bytes(path, literal, sizeof(literal) - 1)

static void test_settings_file(void)
{
	char directory[] = "/tmp/fplinux-session-settings-XXXXXX";
	char path[PATH_MAX];
	struct fplinux_session_settings settings;
	struct fplinux_session_settings loaded;
	struct stat status;
	struct dirent *entry;
	unsigned int entries = 0;
	DIR *listing;

	if (!mkdtemp(directory)) {
		fprintf(stderr, "FAIL: cannot create a test directory\n");
		exit(1);
	}
	snprintf(path, sizeof(path), "%s/session.conf", directory);
	check(fplinux_session_settings_load(&settings, languages, path) &&
		      settings.screen_off_seconds == 30 &&
		      !strcmp(settings.locale, "en") &&
		      !strcmp(settings.input_locale, "en") &&
		      !strcmp(settings.midi_soundfont, "default"),
	      "a missing file selects the defaults");
	WRITE_LITERAL(path, "\xaa" SETTINGS_FIELDS("\x62"
						   "ru",
						   "\x62"
						   "ru",
						   "\x65"
						   "light"));
	check(fplinux_session_settings_load(&settings, languages, path) &&
		      !strcmp(settings.locale, "ru") &&
		      !strcmp(settings.input_locale, "ru") &&
		      !strcmp(settings.lang, "ru_RU.UTF-8"),
	      "saved Russian selections override the English defaults");
	WRITE_LITERAL(path, "\xaa" SETTINGS_FIELDS("\x63"
						   "ast",
						   "\x62"
						   "en",
						   "\x65"
						   "light"));
	check(fplinux_session_settings_load(&settings, languages, path) &&
		      !strcmp(settings.locale, "ast") &&
		      !strcmp(settings.lang, "ast_ES.UTF-8"),
	      "a saved system language is restored with its LANG");
	WRITE_LITERAL(path, "\xaa" SETTINGS_FIELDS("\x63"
						   "ast",
						   "\x62"
						   "kk",
						   "\x65"
						   "light"));
	check(fplinux_session_settings_load(&settings, languages, path) &&
		      !strcmp(settings.locale, "ast") &&
		      !strcmp(settings.input_locale, "kk"),
	      "saved UI and input languages are loaded independently");
	WRITE_LITERAL(path, "\xaa" SETTINGS_FIELDS("\x62"
						   "en",
						   "\x63"
						   "ast",
						   "\x65"
						   "light"));
	check(fplinux_session_settings_load(&settings, languages, path) &&
		      !strcmp(settings.input_locale, "en"),
	      "an invalid saved input language keeps the default");
	WRITE_LITERAL(path, "\xaa" SETTINGS_FIELDS("\x62"
						   "de",
						   "\x62"
						   "en",
						   "\x65"
						   "light"));
	check(fplinux_session_settings_load(&settings, languages, path) &&
		      !strcmp(settings.locale, "en") &&
		      !strcmp(settings.lang, "en_US.UTF-8"),
	      "a saved language that is no longer installed is the default");
	WRITE_LITERAL(path, "\xaa" SETTINGS_FIELDS("\x62"
						   "en",
						   "\x62"
						   "en",
						   "\x64"
						   "dark"));
	check(fplinux_session_settings_load(&settings, languages, path) &&
		      settings.theme == FPLINUX_UI_SESSION_THEME_DARK &&
		      !settings.wifi_enabled && !settings.bluetooth_enabled,
	      "settings without radio keys keep both radios off");
	check(settings.autosleep == FPLINUX_UI_AUTOSLEEP_OFF,
	      "settings saved without an autosleep key keep automatic sleep off");
	WRITE_LITERAL(path, "\xaa" SETTINGS_FIELDS("\x62"
						   "en",
						   "\x62"
						   "en",
						   "\x64"
						   "blue"));
	check(!fplinux_session_settings_load(&settings, languages, path) &&
		      settings.theme == FPLINUX_UI_SESSION_THEME_LIGHT,
	      "an invalid saved theme rejects the file and retains defaults");
	WRITE_LITERAL(path, "locale=ru\n");
	check(!fplinux_session_settings_load(&settings, languages, path),
	      "the legacy text format is rejected");
	WRITE_LITERAL(path, "\xa0");
	check(!fplinux_session_settings_load(&settings, languages, path),
	      "a map missing required settings is rejected");

	fplinux_session_settings_defaults(&settings, languages);
	check(fplinux_session_settings_save(&settings, path).state ==
			      FPLINUX_STORAGE_DURABLE &&
		      fplinux_session_settings_load(&loaded, languages, path) &&
		      !loaded.has_autosleep &&
		      loaded.autosleep == FPLINUX_UI_AUTOSLEEP_OFF,
	      "an unset autosleep preference stays unset after save");
	check(fplinux_session_settings_parse(&settings, languages,
					     FPLINUX_SESSION_SETTING_AUTOSLEEP,
					     "off") &&
		      fplinux_session_settings_save(&settings, path).state ==
			      FPLINUX_STORAGE_DURABLE &&
		      fplinux_session_settings_load(&loaded, languages, path) &&
		      loaded.has_autosleep &&
		      loaded.autosleep == FPLINUX_UI_AUTOSLEEP_OFF,
	      "an explicit autosleep off preference stays explicit after save");

	fplinux_session_settings_defaults(&settings, languages);
	settings.has_brightness = true;
	settings.brightness = 4;
	settings.screen_off_seconds = 120;
	settings.auto_lock_seconds = FPLINUX_SESSION_AUTO_LOCK_OFF;
	settings.autosleep = FPLINUX_UI_AUTOSLEEP_DEEP;
	settings.has_autosleep = true;
	strcpy(settings.locale, "en");
	strcpy(settings.input_locale, "kk");
	settings.theme = FPLINUX_UI_SESSION_THEME_DARK;
	settings.wifi_enabled = true;
	settings.bluetooth_enabled = true;
	strcpy(settings.midi_soundfont, "fm1gm");
	umask(0077);
	check(fplinux_session_settings_save(&settings, path).state ==
		      FPLINUX_STORAGE_DURABLE,
	      "settings are saved");
	{
		static const char expected[] = "\xac"
					       "\x6a"
					       "brightness"
					       "\x61"
					       "4"
					       "\x6c"
					       "audio_output"
					       "\x64"
					       "AUTO"
					       "\x72"
					       "screen_off_seconds"
					       "\x63"
					       "120"
					       "\x71"
					       "auto_lock_seconds"
					       "\x63"
					       "off"
					       "\x69"
					       "autosleep"
					       "\x64"
					       "deep"
					       "\x66"
					       "locale"
					       "\x62"
					       "en"
					       "\x6c"
					       "input_locale"
					       "\x62"
					       "kk"
					       "\x65"
					       "theme"
					       "\x64"
					       "dark"
					       "\x6e"
					       "midi_soundfont"
					       "\x65"
					       "fm1gm"
					       "\x6c"
					       "wifi_enabled"
					       "\x61"
					       "1"
					       "\x71"
					       "bluetooth_enabled"
					       "\x61"
					       "1"
					       "\x71"
					       "bluetooth_receive"
					       "\x61"
					       "1";

		check(file_is(path, expected, sizeof(expected) - 1),
		      "saved bytes match the CBOR settings map");
	}
	check(stat(path, &status) == 0 && (status.st_mode & 0777) == 0644,
	      "the file is readable 0644 regardless of umask");
	check(fplinux_session_settings_load(&loaded, languages, path) &&
		      loaded.wifi_enabled && loaded.bluetooth_enabled &&
		      loaded.has_brightness && loaded.brightness == 4 &&
		      loaded.screen_off_seconds == 120 &&
		      loaded.auto_lock_seconds ==
			      FPLINUX_SESSION_AUTO_LOCK_OFF &&
		      loaded.autosleep == FPLINUX_UI_AUTOSLEEP_DEEP &&
		      loaded.has_autosleep && !strcmp(loaded.locale, "en") &&
		      !strcmp(loaded.input_locale, "kk") &&
		      !strcmp(loaded.lang, "en_US.UTF-8") &&
		      loaded.theme == FPLINUX_UI_SESSION_THEME_DARK &&
		      !strcmp(loaded.midi_soundfont, "fm1gm"),
	      "saved settings load unchanged");
	listing = opendir(directory);
	while (listing && (entry = readdir(listing)))
		if (entry->d_name[0] != '.')
			++entries;
	if (listing)
		closedir(listing);
	check(entries == 1, "no temporary file remains");
	unlink(path);
	rmdir(directory);
}

int main(void)
{
	make_languages();
	test_setting_values();
	test_autosleep_values();
	test_time_values();
	test_default_language();
	test_settings_file();
	remove_languages();
	if (failures) {
		fprintf(stderr, "%u checks failed\n", failures);
		return 1;
	}
	puts("PASS: setting validation, theme, time parsing, default language, settings file");
	return 0;
}
