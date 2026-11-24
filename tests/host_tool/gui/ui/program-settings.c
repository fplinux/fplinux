/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "fplinux-ui-program-settings.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const char app_id[] = "org.fplinux.test";
static const char program_id[] = "0123456789abcdef0123456789abcdef"
				 "0123456789abcdef0123456789abcdef";
static const char other_program_id[] = "abcdef0123456789abcdef0123456789"
				       "abcdef0123456789abcdef0123456789";

enum sync_failure {
	SYNC_SUCCEEDS,
	FAIL_FILE_SYNC,
	FAIL_DIRECTORY_SYNC,
};

static enum sync_failure sync_failure;
static size_t publications;
static size_t directories_synced;

int __real_fsync(int fd);
int __real_rename(const char *old, const char *new);

int __wrap_fsync(int fd)
{
	struct stat status;
	int result;

	assert(fstat(fd, &status) == 0);
	if ((sync_failure == FAIL_FILE_SYNC && S_ISREG(status.st_mode)) ||
	    (sync_failure == FAIL_DIRECTORY_SYNC && S_ISDIR(status.st_mode))) {
		errno = EIO;
		return -1;
	}
	result = __real_fsync(fd);
	if (result == 0 && S_ISDIR(status.st_mode))
		++directories_synced;
	return result;
}

int __wrap_rename(const char *old, const char *new)
{
	int result = __real_rename(old, new);

	if (result == 0)
		++publications;
	return result;
}

static void expect_durable(struct fplinux_ui_program_settings_result result)
{
	assert(result.applied);
	assert(result.storage.state == FPLINUX_STORAGE_DURABLE);
	assert(result.storage.error == 0);
}

static void expect_view(const struct fplinux_ui_prefs *prefs,
			const struct fplinux_ui_view_settings *fallback,
			enum fplinux_rgb565_scale scale,
			enum fplinux_rgb565_rotation rotation)
{
	struct fplinux_ui_view_settings view;

	assert(fplinux_ui_view_settings_load(&view, prefs, fallback));
	assert(view.scale == scale);
	assert(view.rotation == rotation);
}

static void set_view(struct fplinux_ui_prefs **prefs, bool program,
		     enum fplinux_ui_view_setting field, size_t choice)
{
	const struct fplinux_ui_program_settings_change change = {
		.action = FPLINUX_UI_PROGRAM_SETTING_SET,
		.program = program,
		.field = field,
		.choice = choice,
	};

	expect_durable(fplinux_ui_program_settings_save(prefs, 0, &change, NULL,
							NULL));
}

static void check_scope_and_inherit(void)
{
	struct fplinux_ui_prefs *global = fplinux_ui_prefs_open(app_id);
	struct fplinux_ui_prefs *program =
		fplinux_ui_program_prefs_open(app_id, program_id);
	struct fplinux_ui_prefs *other;
	const struct fplinux_ui_view_settings defaults = {
		.scale = FPLINUX_RGB565_FIT,
		.rotation = FPLINUX_RGB565_ROTATE_0,
	};
	const struct fplinux_ui_program_settings_change inherit_scale = {
		.action = FPLINUX_UI_PROGRAM_SETTING_INHERIT,
		.program = true,
		.field = FPLINUX_UI_VIEW_SCALE,
	};
	struct fplinux_ui_view_settings global_view;

	assert(global && program);
	assert(fplinux_ui_view_settings_store(&defaults, global));
	assert(fplinux_ui_prefs_save(global).state == FPLINUX_STORAGE_DURABLE);
	expect_view(program, &defaults, FPLINUX_RGB565_FIT,
		    FPLINUX_RGB565_ROTATE_0);
	set_view(&program, true, FPLINUX_UI_VIEW_SCALE, FPLINUX_RGB565_FIT);
	set_view(&program, true, FPLINUX_UI_VIEW_ROTATION,
		 FPLINUX_RGB565_ROTATE_270);
	set_view(&global, false, FPLINUX_UI_VIEW_SCALE, FPLINUX_RGB565_INTEGER);
	fplinux_ui_prefs_close(global);
	fplinux_ui_prefs_close(program);
	global = fplinux_ui_prefs_open(app_id);
	program = fplinux_ui_program_prefs_open(app_id, program_id);
	assert(global && program);
	assert(fplinux_ui_view_settings_load(&global_view, global, &defaults));
	assert(global_view.scale == FPLINUX_RGB565_INTEGER);
	assert(global_view.rotation == FPLINUX_RGB565_ROTATE_0);
	expect_view(program, &global_view, FPLINUX_RGB565_FIT,
		    FPLINUX_RGB565_ROTATE_270);

	expect_durable(fplinux_ui_program_settings_save(
		&program, 0, &inherit_scale, NULL, NULL));
	fplinux_ui_prefs_close(program);
	program = fplinux_ui_program_prefs_open(app_id, program_id);
	assert(program);
	expect_view(program, &global_view, FPLINUX_RGB565_INTEGER,
		    FPLINUX_RGB565_ROTATE_270);
	other = fplinux_ui_program_prefs_open(app_id, other_program_id);
	assert(other);
	expect_view(other, &global_view, FPLINUX_RGB565_INTEGER,
		    FPLINUX_RGB565_ROTATE_0);
	fplinux_ui_prefs_close(other);
	fplinux_ui_prefs_close(program);
	fplinux_ui_prefs_close(global);
}

static const struct fplinux_ui_program_settings_change reset_program = {
	.action = FPLINUX_UI_PROGRAM_SETTINGS_RESET,
	.program = true,
};

static struct fplinux_ui_prefs *open_with_overrides(void)
{
	struct fplinux_ui_prefs *prefs =
		fplinux_ui_program_prefs_open(app_id, program_id);
	const struct fplinux_ui_view_settings view = {
		.scale = FPLINUX_RGB565_ONE_TO_ONE,
		.rotation = FPLINUX_RGB565_ROTATE_90,
	};

	assert(prefs);
	assert(fplinux_ui_view_settings_store(&view, prefs));
	assert(fplinux_ui_prefs_set(prefs, "guest-keypad", "numeric"));
	assert(fplinux_ui_prefs_set(prefs, "unrelated", "keep"));
	assert(fplinux_ui_prefs_save(prefs).state == FPLINUX_STORAGE_DURABLE);
	return prefs;
}

static void expect_overrides(const struct fplinux_ui_prefs *prefs, bool present)
{
	const struct fplinux_ui_view_settings fallback = {
		.scale = FPLINUX_RGB565_INTEGER,
		.rotation = FPLINUX_RGB565_ROTATE_270,
	};
	const char *keypad = fplinux_ui_prefs_get(prefs, "guest-keypad", NULL);
	const char *unrelated = fplinux_ui_prefs_get(prefs, "unrelated", NULL);

	assert(unrelated && !strcmp(unrelated, "keep"));
	if (present) {
		assert(keypad && !strcmp(keypad, "numeric"));
		expect_view(prefs, &fallback, FPLINUX_RGB565_ONE_TO_ONE,
			    FPLINUX_RGB565_ROTATE_90);
	} else {
		assert(!keypad);
		assert(!fplinux_ui_prefs_get(prefs, "view-settings", NULL));
		expect_view(prefs, &fallback, FPLINUX_RGB565_INTEGER,
			    FPLINUX_RGB565_ROTATE_270);
	}
}

static void expect_persisted_overrides(bool present)
{
	struct fplinux_ui_prefs *reopened =
		fplinux_ui_program_prefs_open(app_id, program_id);

	assert(reopened);
	expect_overrides(reopened, present);
	fplinux_ui_prefs_close(reopened);
}

static bool
remove_extra(struct fplinux_ui_prefs *prefs,
	     const struct fplinux_ui_program_settings_change *change,
	     void *context)
{
	const bool *fail_edit = context;

	assert(change->action == FPLINUX_UI_PROGRAM_SETTINGS_RESET);
	assert(change->program);
	assert(fplinux_ui_prefs_remove(prefs, "guest-keypad"));
	if (fail_edit && *fail_edit) {
		errno = ENOMEM;
		return false;
	}
	return true;
}

static void check_reset_is_atomic(void)
{
	struct fplinux_ui_prefs *prefs = open_with_overrides();
	struct fplinux_ui_program_settings_result result;
	bool fail_edit = true;

	publications = 0;
	result = fplinux_ui_program_settings_save(&prefs, 0, &reset_program,
						  remove_extra, &fail_edit);
	assert(!result.applied &&
	       result.storage.state == FPLINUX_STORAGE_UNPUBLISHED);
	assert(result.storage.error == ENOMEM);
	assert(publications == 0);
	expect_overrides(prefs, true);
	expect_persisted_overrides(true);

	expect_durable(fplinux_ui_program_settings_save(
		&prefs, 0, &reset_program, remove_extra, NULL));
	assert(publications == 1);
	expect_overrides(prefs, false);
	expect_persisted_overrides(false);
	fplinux_ui_prefs_close(prefs);
}

static void check_reset_retry(enum sync_failure failure,
			      enum fplinux_storage_state expected_state)
{
	struct fplinux_ui_prefs *prefs = open_with_overrides();
	struct fplinux_ui_program_settings_result result;

	publications = 0;
	sync_failure = failure;
	result = fplinux_ui_program_settings_save(&prefs, 0, &reset_program,
						  remove_extra, NULL);
	assert(result.applied && result.storage.state == expected_state);
	assert(result.storage.error == EIO);
	expect_overrides(prefs, false);
	expect_persisted_overrides(expected_state ==
				   FPLINUX_STORAGE_UNPUBLISHED);

	sync_failure = SYNC_SUCCEEDS;
	directories_synced = 0;
	expect_durable(fplinux_ui_program_settings_save(
		&prefs, 0, &reset_program, remove_extra, NULL));
	assert(publications == 1);
	assert(directories_synced > 0);
	expect_persisted_overrides(false);
	fplinux_ui_prefs_close(prefs);
}

int main(int argc, char **argv)
{
	assert(argc == 3);
	assert(setenv("XDG_STATE_HOME", argv[2], 1) == 0);
	if (!strcmp(argv[1], "scope-inherit"))
		check_scope_and_inherit();
	else if (!strcmp(argv[1], "atomic-reset"))
		check_reset_is_atomic();
	else if (!strcmp(argv[1], "unpublished-reset"))
		check_reset_retry(FAIL_FILE_SYNC, FPLINUX_STORAGE_UNPUBLISHED);
	else if (!strcmp(argv[1], "unsynced-reset"))
		check_reset_retry(FAIL_DIRECTORY_SYNC,
				  FPLINUX_STORAGE_PUBLISHED_UNSYNCED);
	else
		assert(!"unknown program settings scenario");
	return 0;
}
