/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef FPLINUX_UI_PROGRAM_SETTINGS_H
#define FPLINUX_UI_PROGRAM_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>

#include "fplinux-ui-prefs.h"
#include "fplinux-ui-view-settings.h"

struct fplinux_ui;
struct fplinux_ui_program_settings;

#define FPLINUX_UI_PROGRAM_SETTINGS_VIEW_COUNT 2

enum fplinux_ui_program_settings_scope {
	FPLINUX_UI_PROGRAM_SETTINGS_CHOOSE_SCOPE,
	FPLINUX_UI_PROGRAM_SETTINGS_ALL,
	FPLINUX_UI_PROGRAM_SETTINGS_THIS,
};

enum fplinux_ui_program_settings_action {
	FPLINUX_UI_PROGRAM_SETTING_SET,
	FPLINUX_UI_PROGRAM_SETTING_INHERIT,
	FPLINUX_UI_PROGRAM_SETTINGS_RESET,
};

struct fplinux_ui_program_settings_change {
	enum fplinux_ui_program_settings_action action;
	bool program;
	size_t field;
	size_t choice;
	const char *custom;
};

/* Strings are translated in the application's catalogue at display time. */
struct fplinux_ui_program_settings_field {
	const char *label;
	const char *glyph;
	size_t count;
	const char *(*choice_label)(size_t choice);
	const char *choice_title;
	size_t first_program_choice;
};

struct fplinux_ui_program_settings_value {
	size_t choice;
	bool inherited;
	/* Optional display value in place of the selected choice's label. */
	char text[32];
};

struct fplinux_ui_program_settings_ops {
	const struct fplinux_ui_program_settings_field *fields;
	size_t field_count;
	const struct fplinux_ui_prefs *(*prefs)(void *context, bool program);
	void (*read)(void *context, bool program, size_t field,
		     struct fplinux_ui_program_settings_value *value);
	void (*change)(void *context,
		       const struct fplinux_ui_program_settings_change *change);
	bool (*unsaved)(void *context, bool program);
	void (*closed)(void *context);
};

/* Scale and rotation use fplinux_ui_view_setting numbers. Other fields use
 * VIEW_COUNT plus their index in ops->fields. Ops and context must outlive
 * the editor. The caller closes it before discarding the originating screen.
 */
struct fplinux_ui_program_settings *fplinux_ui_program_settings_open(
	struct fplinux_ui *ui,
	const struct fplinux_ui_program_settings_ops *ops, void *context,
	enum fplinux_ui_program_settings_scope scope,
	const char *program_title);
void fplinux_ui_program_settings_close(
	struct fplinux_ui_program_settings *editor);
void fplinux_ui_program_settings_refresh(
	struct fplinux_ui_program_settings *editor);
void fplinux_ui_program_settings_report(
	struct fplinux_ui_program_settings *editor,
	struct fplinux_storage_result result);

struct fplinux_ui_program_settings_result {
	struct fplinux_storage_result storage;
	bool applied;
};

/* On RESET, store_extra removes this runtime's specific overrides only.
 * On other actions it receives only a runtime-specific field.
 */
typedef bool (*fplinux_ui_program_settings_store_cb)(
	struct fplinux_ui_prefs *prefs,
	const struct fplinux_ui_program_settings_change *change, void *context);

/* Keep applied values in memory when durability fails. RESET changes an
 * editable copy and publishes all affected keys in one save.
 */
struct fplinux_ui_program_settings_result fplinux_ui_program_settings_save(
	struct fplinux_ui_prefs **target, int read_error,
	const struct fplinux_ui_program_settings_change *change,
	fplinux_ui_program_settings_store_cb store_extra, void *context);

#endif
