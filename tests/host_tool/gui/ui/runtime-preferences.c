/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "fplinux-ui-prefs-internal.h"
#include "fplinux-ui-recent.h"
#include "fplinux-ui-view-settings.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool fail_directory_sync;

int __real_fsync(int fd);

int __wrap_fsync(int fd)
{
	struct stat status;

	assert(fstat(fd, &status) == 0);
	if (fail_directory_sync && S_ISDIR(status.st_mode)) {
		errno = EIO;
		return -1;
	}
	return __real_fsync(fd);
}

static void check_recent(struct fplinux_ui_prefs *prefs)
{
	struct fplinux_ui_recent recent = { 0 }, loaded = { 0 };
	char path[32], title[32];

	assert(fplinux_ui_recent_load(&recent, prefs));
	assert(recent.count == 0);
	for (int i = 0; i < 11; ++i) {
		snprintf(path, sizeof(path), "/missing/%d.jar", i);
		snprintf(title, sizeof(title), "Program %d", i);
		assert(fplinux_ui_recent_record(&recent, path, title));
	}
	assert(recent.count == 10);
	assert(!strcmp(recent.items[0].path, "/missing/10.jar"));
	assert(!strcmp(recent.items[9].path, "/missing/1.jar"));
	assert(fplinux_ui_recent_record(&recent, "/missing/5.jar", "Renamed"));
	assert(recent.count == 10);
	assert(!strcmp(recent.items[0].title, "Renamed"));
	assert(!strcmp(recent.items[1].path, "/missing/10.jar"));
	assert(fplinux_ui_recent_remove(&recent, 1));
	assert(fplinux_ui_recent_store(&recent, prefs));
	assert(fplinux_ui_recent_load(&loaded, prefs));
	assert(loaded.count == 9);
	assert(!strcmp(loaded.items[0].path, "/missing/5.jar"));
	assert(!strcmp(loaded.items[0].title, "Renamed"));
	assert(!strcmp(loaded.items[1].path, "/missing/9.jar"));
	assert(!strcmp(loaded.items[8].path, "/missing/1.jar"));
	fplinux_ui_recent_cleanup(&recent);
	fplinux_ui_recent_cleanup(&loaded);
}

static void check_recent_byte_paths(const char *directory)
{
	static const uint8_t fixture[] = "\xa1\x70"
					 "recent-documents"
					 "\x82\xa2\x64"
					 "path"
					 "\x43/\xff"
					 "a"
					 "\x65"
					 "title"
					 "\x65"
					 "First"
					 "\xa1\x64"
					 "path"
					 "\x42/b";
	static const uint8_t invalid[] = "\x81\xa1\x64"
					 "path"
					 "\x42/\0";
	uint8_t saved[sizeof(fixture)];
	struct fplinux_ui_recent recent = { 0 };
	struct fplinux_ui_prefs *prefs;
	char path[4096];
	FILE *file;

	assert(mkdir(directory, 0700) == 0);
	assert(snprintf(path, sizeof(path), "%s/preferences", directory) <
	       (int)sizeof(path));
	file = fopen(path, "wb");
	assert(file);
	assert(fwrite(fixture, 1, sizeof(fixture) - 1, file) ==
	       sizeof(fixture) - 1);
	assert(fclose(file) == 0);

	prefs = fplinux_ui_prefs_open_directory(directory);
	assert(prefs && fplinux_ui_recent_load(&recent, prefs));
	assert(recent.count == 2);
	assert(!strcmp(recent.items[0].path, "/\xff"
					     "a"));
	assert(!strcmp(recent.items[0].title, "First"));
	assert(!strcmp(recent.items[1].path, "/b"));
	assert(!recent.items[1].title);
	assert(fplinux_ui_prefs_set_cbor(prefs, "recent-documents", invalid,
					 sizeof(invalid) - 1));
	assert(!fplinux_ui_recent_load(&recent, prefs) && errno == EINVAL);
	assert(recent.count == 2 && !strcmp(recent.items[0].path, "/\xff"
								  "a"));

	assert(fplinux_ui_recent_store(&recent, prefs));
	assert(fplinux_ui_prefs_save(prefs).state == FPLINUX_STORAGE_DURABLE);
	fplinux_ui_recent_cleanup(&recent);
	fplinux_ui_prefs_close(prefs);
	file = fopen(path, "rb");
	assert(file);
	assert(fread(saved, 1, sizeof(saved), file) == sizeof(fixture) - 1);
	assert(!ferror(file) && !memcmp(saved, fixture, sizeof(fixture) - 1));
	assert(fclose(file) == 0);
}

static void check_view(struct fplinux_ui_prefs *prefs)
{
	static const uint8_t rotation_only[] = "\xa1\x68"
					       "rotation"
					       "\x63"
					       "270";
	static const uint8_t unknown_scale[] = "\xa2\x65"
					       "scale"
					       "\x67"
					       "unknown"
					       "\x68"
					       "rotation"
					       "\x63"
					       "270";
	static const uint8_t invalid_rotation[] = "\xa2\x65"
						  "scale"
						  "\x6a"
						  "one-to-one"
						  "\x68"
						  "rotation"
						  "\x18\x5a";
	static const uint8_t empty_array[] = { 0x80 };
	static const uint8_t explicit_view[] = "\xa2\x65"
					       "scale"
					       "\x6a"
					       "one-to-one"
					       "\x68"
					       "rotation"
					       "\x63"
					       "270";
	struct fplinux_ui_view_settings defaults =
		fplinux_ui_view_settings_defaults();
	struct fplinux_ui_view_settings loaded, global;
	const uint8_t *stored;
	size_t length;

	assert(defaults.scale == FPLINUX_RGB565_FIT);
	assert(defaults.rotation == FPLINUX_RGB565_ROTATE_0);
	assert(fplinux_ui_view_settings_store_one(prefs, FPLINUX_UI_VIEW_SCALE,
						  defaults.scale));
	assert(fplinux_ui_view_settings_has_override(prefs,
						     FPLINUX_UI_VIEW_SCALE));
	global = defaults;
	global.scale = FPLINUX_RGB565_INTEGER;
	assert(fplinux_ui_view_settings_load(&loaded, prefs, &global));
	assert(loaded.scale == defaults.scale);
	assert(fplinux_ui_view_settings_reset(prefs));
	global = defaults;
	global.scale = FPLINUX_RGB565_INTEGER;
	global.rotation = FPLINUX_RGB565_ROTATE_90;
	assert(fplinux_ui_view_settings_store(&global, prefs));
	assert(fplinux_ui_view_settings_has_override(prefs,
						     FPLINUX_UI_VIEW_SCALE));
	assert(fplinux_ui_view_settings_has_override(prefs,
						     FPLINUX_UI_VIEW_ROTATION));
	assert(fplinux_ui_view_settings_load(&loaded, prefs, &defaults));
	assert(loaded.scale == FPLINUX_RGB565_INTEGER);
	assert(loaded.rotation == FPLINUX_RGB565_ROTATE_90);
	assert(fplinux_ui_prefs_set_cbor(prefs, "view-settings", rotation_only,
					 sizeof(rotation_only) - 1));
	assert(fplinux_ui_view_settings_load(&loaded, prefs, &global));
	assert(loaded.scale == FPLINUX_RGB565_INTEGER);
	assert(loaded.rotation == FPLINUX_RGB565_ROTATE_270);
	assert(fplinux_ui_prefs_set_cbor(prefs, "view-settings", unknown_scale,
					 sizeof(unknown_scale) - 1));
	assert(fplinux_ui_view_settings_load(&loaded, prefs, &global));
	assert(loaded.scale == FPLINUX_RGB565_INTEGER);
	assert(loaded.rotation == FPLINUX_RGB565_ROTATE_270);
	assert(fplinux_ui_prefs_set_cbor(prefs, "view-settings",
					 invalid_rotation,
					 sizeof(invalid_rotation) - 1));
	assert(fplinux_ui_view_settings_load(&loaded, prefs, &global));
	assert(loaded.scale == FPLINUX_RGB565_ONE_TO_ONE);
	assert(loaded.rotation == FPLINUX_RGB565_ROTATE_90);
	assert(fplinux_ui_prefs_set_cbor(prefs, "view-settings", empty_array,
					 sizeof(empty_array)));
	assert(!fplinux_ui_view_settings_load(&loaded, prefs, &global));
	assert(errno == EINVAL && loaded.scale == FPLINUX_RGB565_INTEGER &&
	       loaded.rotation == FPLINUX_RGB565_ROTATE_90);
	assert(fplinux_ui_prefs_set_cbor(prefs, "view-settings", explicit_view,
					 sizeof(explicit_view) - 1));
	assert(fplinux_ui_view_settings_reset_one(prefs,
						  FPLINUX_UI_VIEW_SCALE));
	assert(!fplinux_ui_view_settings_has_override(prefs,
						      FPLINUX_UI_VIEW_SCALE));
	assert(fplinux_ui_view_settings_has_override(prefs,
						     FPLINUX_UI_VIEW_ROTATION));
	stored = fplinux_ui_prefs_get_cbor(prefs, "view-settings", &length);
	assert(stored && length == sizeof(rotation_only) - 1);
	assert(!memcmp(stored, rotation_only, length));
	global.scale = FPLINUX_RGB565_FIT;
	assert(fplinux_ui_view_settings_load(&loaded, prefs, &global));
	assert(loaded.scale == FPLINUX_RGB565_FIT);
	assert(loaded.rotation == FPLINUX_RGB565_ROTATE_270);
	assert(fplinux_ui_view_settings_reset_one(prefs,
						  FPLINUX_UI_VIEW_ROTATION));
	assert(!fplinux_ui_prefs_get_cbor(prefs, "view-settings", &length));
	assert(errno == ENOENT);
	assert(fplinux_ui_view_settings_reset(prefs));
	assert(fplinux_ui_view_settings_load(&loaded, prefs, &global));
	assert(loaded.scale == global.scale &&
	       loaded.rotation == global.rotation);
}

static void check_view_structure(struct fplinux_ui_prefs *prefs,
				 const char *directory)
{
	static const uint8_t empty_map[] = "\xa0";
	static const uint8_t invalid_scale[] = "\xa2\x65"
					       "scale"
					       "\x81\x01\x68"
					       "rotation"
					       "\x63"
					       "270";
	static const uint8_t unknown_key[] = "\xa2\x65"
					     "scale"
					     "\x63"
					     "fit"
					     "\x61"
					     "x"
					     "\x01";
	static const uint8_t duplicate_key[] = "\xa2\x65"
					       "scale"
					       "\x63"
					       "fit"
					       "\x65"
					       "scale"
					       "\x67"
					       "integer";
	static const uint8_t nontext_key[] = "\xa2\x68"
					     "rotation"
					     "\x63"
					     "270"
					     "\x01\x01";
	static const struct {
		const uint8_t *data;
		size_t length;
	} invalid_maps[] = {
		{ unknown_key, sizeof(unknown_key) - 1 },
		{ duplicate_key, sizeof(duplicate_key) - 1 },
		{ nontext_key, sizeof(nontext_key) - 1 },
	};
	const struct fplinux_ui_view_settings defaults = {
		FPLINUX_RGB565_ONE_TO_ONE, FPLINUX_RGB565_ROTATE_90
	};
	struct fplinux_ui_view_settings loaded;
	struct fplinux_ui_prefs *reopened;

	assert(fplinux_ui_prefs_set_cbor(prefs, "view-settings", empty_map,
					 sizeof(empty_map) - 1));
	assert(fplinux_ui_view_settings_load(&loaded, prefs, &defaults));
	assert(loaded.scale == defaults.scale &&
	       loaded.rotation == defaults.rotation);
	assert(fplinux_ui_prefs_set_cbor(prefs, "view-settings", invalid_scale,
					 sizeof(invalid_scale) - 1));
	assert(fplinux_ui_view_settings_load(&loaded, prefs, &defaults));
	assert(loaded.scale == defaults.scale &&
	       loaded.rotation == FPLINUX_RGB565_ROTATE_270);
	assert(!fplinux_ui_view_settings_has_override(prefs,
						      FPLINUX_UI_VIEW_SCALE));
	assert(fplinux_ui_view_settings_has_override(prefs,
						     FPLINUX_UI_VIEW_ROTATION));
	for (size_t i = 0; i < sizeof(invalid_maps) / sizeof(invalid_maps[0]);
	     ++i) {
		assert(fplinux_ui_prefs_set_cbor(prefs, "view-settings",
						 invalid_maps[i].data,
						 invalid_maps[i].length));
		errno = 0;
		assert(!fplinux_ui_view_settings_load(&loaded, prefs,
						      &defaults));
		assert(errno == EINVAL && loaded.scale == defaults.scale &&
		       loaded.rotation == defaults.rotation);
		assert(fplinux_ui_view_settings_store_one(
			prefs, FPLINUX_UI_VIEW_ROTATION,
			FPLINUX_RGB565_ROTATE_270));
		assert(fplinux_ui_view_settings_load(&loaded, prefs,
						     &defaults));
		assert(loaded.scale == defaults.scale &&
		       loaded.rotation == FPLINUX_RGB565_ROTATE_270);
	}
	assert(fplinux_ui_prefs_set(prefs, "view-settings", "not a map"));
	assert(!fplinux_ui_view_settings_load(&loaded, prefs, &defaults));
	assert(errno == EINVAL && loaded.scale == defaults.scale &&
	       loaded.rotation == defaults.rotation);
	assert(fplinux_ui_view_settings_store_one(prefs, FPLINUX_UI_VIEW_SCALE,
						  FPLINUX_RGB565_FIT));
	assert(fplinux_ui_view_settings_load(&loaded, prefs, &defaults));
	assert(loaded.scale == FPLINUX_RGB565_FIT &&
	       loaded.rotation == defaults.rotation);
	assert(fplinux_ui_prefs_save(prefs).state == FPLINUX_STORAGE_DURABLE);
	reopened = fplinux_ui_prefs_open_directory(directory);
	assert(reopened);
	assert(fplinux_ui_view_settings_load(&loaded, reopened, &defaults));
	assert(loaded.scale == FPLINUX_RGB565_FIT &&
	       loaded.rotation == defaults.rotation);
	fplinux_ui_prefs_close(reopened);
}

static void check_view_record_types(const char *directory)
{
	static const uint8_t supported[] =
		"\xa1\x6d"
		"view-settings"
		"\xa2\x65"
		"scale"
		"\xfb\x3f\xf0\x00\x00\x00\x00\x00\x00"
		"\x68"
		"rotation"
		"\x63"
		"270";
	static const uint8_t unsupported[] = "\xa1\x6d"
					     "view-settings"
					     "\xa2\x65"
					     "scale"
					     "\xf9\x3c\x00"
					     "\x68"
					     "rotation"
					     "\x63"
					     "270";
	const struct fplinux_ui_view_settings defaults = {
		FPLINUX_RGB565_INTEGER, FPLINUX_RGB565_ROTATE_90
	};
	struct fplinux_ui_view_settings loaded;
	struct fplinux_ui_prefs *prefs;
	char path[4096];
	FILE *file;

	assert(mkdir(directory, 0700) == 0);
	assert(snprintf(path, sizeof(path), "%s/preferences", directory) <
	       (int)sizeof(path));
	file = fopen(path, "wb");
	assert(file);
	assert(fwrite(supported, 1, sizeof(supported) - 1, file) ==
	       sizeof(supported) - 1);
	assert(fclose(file) == 0);
	prefs = fplinux_ui_prefs_open_directory(directory);
	assert(prefs);
	assert(fplinux_ui_view_settings_load(&loaded, prefs, &defaults));
	assert(loaded.scale == FPLINUX_RGB565_INTEGER &&
	       loaded.rotation == FPLINUX_RGB565_ROTATE_270);
	fplinux_ui_prefs_close(prefs);

	file = fopen(path, "wb");
	assert(file);
	assert(fwrite(unsupported, 1, sizeof(unsupported) - 1, file) ==
	       sizeof(unsupported) - 1);
	assert(fclose(file) == 0);
	errno = 0;
	prefs = fplinux_ui_prefs_open_directory(directory);
	assert(!prefs && errno == EINVAL);
}

static void check_program_preferences(const char *state)
{
	const char *app_id = "org.fplinux.test";
	const char *program_digest = "0123456789abcdef0123456789abcdef"
				     "0123456789abcdef0123456789abcdef";
	struct fplinux_ui_prefs *prefs;
	char directory[4096];

	assert(setenv("XDG_STATE_HOME", state, 1) == 0);
	prefs = fplinux_ui_prefs_open("org.example.Case");
	assert(prefs && fplinux_ui_prefs_set(prefs, "value", "upper"));
	assert(fplinux_ui_prefs_save(prefs).state == FPLINUX_STORAGE_DURABLE);
	fplinux_ui_prefs_close(prefs);
	prefs = fplinux_ui_prefs_open("org.example.case");
	assert(prefs && !fplinux_ui_prefs_get(prefs, "value", NULL));
	fplinux_ui_prefs_close(prefs);
	prefs = fplinux_ui_prefs_open("org.example.Case");
	assert(prefs &&
	       !strcmp(fplinux_ui_prefs_get(prefs, "value", ""), "upper"));
	fplinux_ui_prefs_close(prefs);
	assert(snprintf(directory, sizeof(directory), "%s/fplinux/%s", state,
			app_id) < (int)sizeof(directory));
	prefs = fplinux_ui_program_prefs_open(app_id, program_digest);
	assert(prefs);
	assert(access(directory, F_OK) < 0 && errno == ENOENT);
	assert(fplinux_ui_prefs_set(prefs, "test-value", "kept"));
	assert(fplinux_ui_prefs_save(prefs).state == FPLINUX_STORAGE_DURABLE);
	fplinux_ui_prefs_close(prefs);
	prefs = fplinux_ui_program_prefs_open(app_id, program_digest);
	assert(prefs);
	assert(!strcmp(fplinux_ui_prefs_get(prefs, "test-value", ""), "kept"));
	fplinux_ui_prefs_close(prefs);
}

int main(int argc, char **argv)
{
	struct fplinux_ui_prefs *prefs, *reopened;
	struct fplinux_storage_result result;
	struct fplinux_ui_recent recent = { 0 };
	struct fplinux_ui_view_settings defaults =
		fplinux_ui_view_settings_defaults();
	struct fplinux_ui_view_settings global = { FPLINUX_RGB565_INTEGER,
						   FPLINUX_RGB565_ROTATE_90 };
	struct fplinux_ui_view_settings loaded;
	char blocked[4096], child[4096], byte_paths[4096], view_types[4096];
	FILE *file;

	assert(argc == 2);
	prefs = fplinux_ui_prefs_open_directory(argv[1]);
	assert(prefs);
	assert(fplinux_ui_prefs_set(prefs, "unrelated", "kept"));
	check_recent(prefs);
	check_view(prefs);
	check_view_structure(prefs, argv[1]);
	assert(fplinux_ui_view_settings_store(&global, prefs));
	fail_directory_sync = true;
	result = fplinux_ui_prefs_save(prefs);
	assert(result.state == FPLINUX_STORAGE_PUBLISHED_UNSYNCED);
	assert(result.error == EIO);
	fail_directory_sync = false;
	result = fplinux_ui_prefs_save(prefs);
	assert(result.state == FPLINUX_STORAGE_DURABLE && !result.error);
	fplinux_ui_prefs_close(prefs);
	reopened = fplinux_ui_prefs_open_directory(argv[1]);
	assert(reopened);
	assert(!strcmp(fplinux_ui_prefs_get(reopened, "unrelated", ""),
		       "kept"));
	assert(fplinux_ui_recent_load(&recent, reopened));
	assert(recent.count == 9);
	assert(!strcmp(recent.items[0].path, "/missing/5.jar"));
	assert(fplinux_ui_view_settings_load(&loaded, reopened, &defaults));
	assert(loaded.scale == FPLINUX_RGB565_INTEGER);
	assert(loaded.rotation == FPLINUX_RGB565_ROTATE_90);
	fplinux_ui_recent_cleanup(&recent);
	fplinux_ui_prefs_close(reopened);
	assert(snprintf(blocked, sizeof(blocked), "%s-blocked", argv[1]) <
	       (int)sizeof(blocked));
	assert(snprintf(child, sizeof(child), "%s/child", blocked) <
	       (int)sizeof(child));
	prefs = fplinux_ui_prefs_open_directory(child);
	assert(prefs);
	assert(fplinux_ui_prefs_set(prefs, "unrelated", "still in memory"));
	file = fopen(blocked, "w");
	assert(file && fclose(file) == 0);
	result = fplinux_ui_prefs_save(prefs);
	assert(result.state == FPLINUX_STORAGE_UNPUBLISHED &&
	       result.error == ENOTDIR);
	assert(!strcmp(fplinux_ui_prefs_get(prefs, "unrelated", ""),
		       "still in memory"));
	assert(unlink(blocked) == 0);
	result = fplinux_ui_prefs_save(prefs);
	assert(result.state == FPLINUX_STORAGE_DURABLE && !result.error);
	fplinux_ui_prefs_close(prefs);
	check_program_preferences(argv[1]);
	assert(snprintf(byte_paths, sizeof(byte_paths), "%s-byte-paths",
			argv[1]) < (int)sizeof(byte_paths));
	check_recent_byte_paths(byte_paths);
	assert(snprintf(view_types, sizeof(view_types), "%s-view-types",
			argv[1]) < (int)sizeof(view_types));
	check_view_record_types(view_types);
	puts("runtime-preferences: ok");
	return 0;
}
