// SPDX-License-Identifier: GPL-2.0-only
/*
 * phoneME: open a JAR and run its MIDlet in the in-process VM.
 *
 * The app is integrated. Its own screens are the MIDlet chooser
 * of a suite, the suite screen and alerts. Once a MIDlet is chosen, the
 * suite screen stays at the bottom of the stack and the MIDlet's screens go
 * over it. The VM runs in slices from the vm_tick timer on the runtime
 * thread; fplinux-pm-lifecycle.c decides when.
 */
#define _XOPEN_SOURCE 700

#include "fplinux-pm-app.h"
#include "fplinux-cli.h"
#include "fplinux-pm-lifecycle.h"
#include "fplinux-pm-store.h"
#include "../canvas/fplinux-pm-canvas-core.h"
#include "../canvas/fplinux-pm-canvas.h"
#include "../files/fplinux-pm-files.h"
#include "../../vm/fplinux-pm-vm.h"
#include "../../midp/port/fplinux-pm-bluetooth-notice.h"
#include "../bluetooth-bcc/fplinux-pm-bcc-ui.h"

#include <errno.h>
#include <fplinux/fplinux-ui-screen.h>
#include <fplinux/fplinux-ui-session.h>
#include <fplinux/fplinux-ui-file-picker.h>
#include <fplinux/fplinux-ui-prefs.h>
#include <fplinux/fplinux-ui-program-settings.h>
#include <fplinux/fplinux-ui-recent.h>
#include <fplinux/fplinux-ui-view-settings.h>
#include <fplinux/fplinux-ui.h>
#include <libintl.h>
#include <limits.h>
#include <linux/magic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/vfs.h>
#include <tinycbor/cbor.h>
#include <time.h>
#include <unistd.h>

#define _(text) gettext(text)
#define N_(text) text
/* A MIDlet icon is a small PNG; larger ones are not shown. */
#define ICON_MAX_BYTES (64u * 1024u)
#define MESSAGE_BYTES 1024

enum command {
	COMMAND_BACK = 1,
	COMMAND_CLOSE,
	COMMAND_CANCEL,
	COMMAND_CONFIRM_REPLACE,
	COMMAND_REMOVE,
	COMMAND_GAME_SETTINGS,
	COMMAND_RETRY_SAVE,
	COMMAND_SAVE_SIZE,
};

enum picker_action { PICKER_NONE, PICKER_OPEN, PICKER_CONFIGURE };

enum pm_document_origin {
	PM_DOCUMENT_EXTERNAL,
	PM_DOCUMENT_HOME,
	PM_DOCUMENT_RECENT,
};

enum {
	SETTING_SIZE = FPLINUX_UI_PROGRAM_SETTINGS_VIEW_COUNT,
	SETTING_VM_MODE,
	SETTING_HEAP_SIZE,
	SETTING_NUMERIC_KEYS,
	SETTING_SOFT_KEYS,
	SETTING_CANVAS_TEMPO,
};

enum pm_vm_mode {
	PM_VM_USE_DEFAULT = -1,
	PM_VM_INTERPRETER,
	PM_VM_JIT,
};

/* The first choice inherits the global setting or the system default. */
static const struct {
	unsigned int mib;
	const char *label;
} heap_choices[] = {
	{ 0, N_("Use default") },
	{ 4, N_("4 MiB") },
	{ 8, N_("8 MiB") },
	{ 16, N_("16 MiB") },
};
#define HEAP_CHOICE_COUNT (sizeof(heap_choices) / sizeof(heap_choices[0]))

static const char *const size_labels[] = {
	N_("Auto"), "128x128", "128x160", "176x208",
	"176x220",  "240x320", "320x240",
};
#define SIZE_CHOICE_COUNT (sizeof(size_labels) / sizeof(size_labels[0]))
#define SIZE_INHERIT (SIZE_CHOICE_COUNT + 1)

static const struct {
	unsigned int fps;
	const char *label;
} tempo_choices[] = {
	{ 0, N_("Off") },
	{ 15, "15" },
	{ 30, "30" },
	{ 60, "60" },
};
#define TEMPO_CHOICE_COUNT (sizeof(tempo_choices) / sizeof(tempo_choices[0]))

struct pm_canvas_size {
	unsigned int preset;
	int width, height;
};

struct pm_launch_settings {
	struct pm_canvas_size size;
	unsigned int heap_kib;
	unsigned int fps;
	bool jit, numeric_keys, motorola_soft_keys;
};

struct pm_vm_edit {
	struct fplinux_ui_prefs **target;
	struct fplinux_ui_prefs *candidate;
	struct fplinux_storage_result result;
};

struct pm_app {
	struct fplinux_ui *ui;
	struct fplinux_pm_lifecycle lifecycle;
	lv_timer_t *tick;
	/* A slice runs: its result covers wakeups, so they ready no timer. */
	bool in_slice;
	bool busy;
	bool loaded;
	uint32_t document_id;
	uint32_t replacement_id;
	/* Deferred resource reads keep the containing filesystem in use. */
	int jar_directory;
	/* Retain the selected JAD or JAR as the Recent entry. */
	char document_path[PATH_MAX];
	struct fplinux_pm_suite suite;
	const struct fplinux_pm_midlet *midlet;
	char *storage;
	char home_path[PATH_MAX];
	struct fplinux_ui_file_picker *picker;
	enum picker_action picker_action;
	struct fplinux_ui_screen *home, *recent_screen, *size_form;
	struct fplinux_ui_program_settings *editor;
	struct fplinux_pm_display_size settings_display_size;
	bool size_form_program;
	size_t width_item, height_item;
	struct fplinux_ui_prefs *prefs, *program_prefs;
	struct fplinux_ui_prefs *profile_prefs;
	char program_key[FPLINUX_PM_STORE_KEY_SIZE];
	struct pm_vm_edit vm_edit;
	struct fplinux_ui_recent recent;
	struct fplinux_ui_view_settings settings;
	struct pm_launch_settings launch;
	bool guest_active;
	bool guest_fullscreen;
	uint32_t open_request;
	enum pm_document_origin pending_origin, launch_origin;
	char pending_path[PATH_MAX];
	uint32_t storage_request;
	bool prefs_error, program_prefs_error, profile_error;
	int prefs_read_error, view_read_error, program_prefs_read_error;
	fplinux_pm_app_resize_fn resize;
	void *resize_context;
};

static struct pm_app app = { .jar_directory = -1 };

static const struct fplinux_ui_command back_command = {
	.id = COMMAND_BACK,
	.type = FPLINUX_UI_COMMAND_BACK,
};

static void show_home(struct pm_app *app);
static void show_recent(struct pm_app *app);
static void sync_visibility(struct pm_app *app);
static void show_alert(struct pm_app *app, const char *title, const char *text);
static void close_settings(struct pm_app *app);
static void open_game_settings(struct pm_app *app, const char *path);

static void close_picker(struct pm_app *app)
{
	app->picker_action = PICKER_NONE;
	fplinux_ui_file_picker_close(app->picker);
	app->picker = NULL;
}

static struct fplinux_ui_prefs **settings_target(struct pm_app *app,
						 bool program)
{
	if (!program)
		return &app->prefs;
	return app->profile_prefs ? &app->profile_prefs : &app->program_prefs;
}

static enum pm_vm_mode vm_mode_setting(const struct fplinux_ui_prefs *prefs)
{
	return fplinux_ui_prefs_get_int_range(prefs, "jit", PM_VM_USE_DEFAULT,
					      PM_VM_INTERPRETER, PM_VM_JIT);
}

static bool jit_enabled(const struct pm_app *app,
			const struct fplinux_ui_prefs *program)
{
	enum pm_vm_mode mode = vm_mode_setting(program);

	if (mode == PM_VM_USE_DEFAULT)
		mode = vm_mode_setting(app->prefs);
	return mode == PM_VM_JIT;
}

static bool has_preferences_error(const struct pm_app *app, bool program)
{
	if (program)
		return app->program_prefs_error ||
		       app->program_prefs_read_error;
	return app->prefs_error || app->prefs_read_error ||
	       app->view_read_error;
}

static void update_preferences_status(struct pm_app *app,
				      const struct fplinux_ui_prefs *prefs,
				      bool program, bool failed)
{
	if (prefs && prefs == app->profile_prefs)
		app->profile_error = failed;
	else if (program)
		app->program_prefs_error = failed;
	else
		app->prefs_error = failed;
	if (app->home)
		fplinux_ui_screen_set_header_status(
			app->home,
			has_preferences_error(app, false) ||
					has_preferences_error(app, true) ?
				_("Unsaved") :
				NULL,
			NULL);
}

static void save_preferences(struct pm_app *app, struct fplinux_ui_prefs *prefs,
			     int error, bool program)
{
	struct fplinux_storage_result result = { FPLINUX_STORAGE_UNPUBLISHED,
						 error };
	bool failed;

	if (!error && prefs)
		result = fplinux_ui_prefs_save(prefs);
	else if (!error)
		result.error = EIO;
	failed = result.state != FPLINUX_STORAGE_DURABLE;
	update_preferences_status(app, prefs, program, failed);
	if (failed)
		show_alert(app,
			   result.state == FPLINUX_STORAGE_PUBLISHED_UNSYNCED ?
				   _("Saving not confirmed") :
				   _("Cannot save"),
			   fplinux_ui_storage_error(result));
}

static void document_reply(struct pm_app *app,
			   enum fplinux_ui_document_status status, int error)
{
	if (!app->document_id)
		return;
	if (!fplinux_ui_document_reply(app->ui, app->document_id, status,
				       error))
		perror("fplinux-phoneme: document reply");
	app->document_id = 0;
}

/* The manager owns the delayed indicator, including cancellation during IO. */
static void set_busy(struct pm_app *app, const char *title)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_BUSY,
		.enabled = title != NULL,
	};

	if (!app->ui || (!title && !app->busy))
		return;
	if (title) {
		app->loaded = false;
		size_t length = strlen(title);

		if (length >= sizeof(message.title)) {
			length = sizeof(message.title) - 1;
			while (length &&
			       ((unsigned char)title[length] & 0xc0) == 0x80)
				--length;
		}
		for (size_t i = 0; i < length; ++i) {
			unsigned char c = (unsigned char)title[i];

			message.title[i] = c < 0x20 || c == 0x7f ? ' ' :
								   title[i];
		}
	}
	app->busy = message.enabled;
	if (!fplinux_ui_send(app->ui, &message))
		perror("fplinux-phoneme: busy notification");
}

void fplinux_pm_app_loaded(void)
{
	if (!app.loaded) {
		char *path = realpath(app.document_path, NULL);

		if (path) {
			bool stored =
				app.prefs && !app.prefs_read_error &&
				fplinux_ui_recent_record(
					&app.recent, path,
					app.suite.name[0] ? app.suite.name :
							    NULL) &&
				fplinux_ui_recent_store(&app.recent, app.prefs);

			int error = stored ? 0 :
				    app.prefs && !app.prefs_read_error ?
					     errno :
					     app.prefs_read_error;

			save_preferences(&app, app.prefs, error, false);
			free(path);
		}
	}
	app.loaded = true;
	document_reply(&app, FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
	if (app.ui && fplinux_ui_is_visible(app.ui))
		set_busy(&app, NULL);
}

struct fplinux_ui *fplinux_pm_app_ui(void)
{
	return app.ui;
}

bool fplinux_pm_app_set_fullscreen(bool fullscreen)
{
	if (!app.ui || !fplinux_ui_set_fullscreen(app.ui, fullscreen))
		return false;
	app.guest_fullscreen = fullscreen;
	return true;
}

bool fplinux_pm_app_fixed_canvas_size(int *width, int *height)
{
	if (app.launch.size.preset != SIZE_CHOICE_COUNT)
		return fplinux_pm_canvas_preset(app.launch.size.preset, width,
						height);
	*width = app.launch.size.width;
	*height = app.launch.size.height;
	return true;
}

bool fplinux_pm_app_numeric_keys(void)
{
	return app.launch.numeric_keys;
}

bool fplinux_pm_app_motorola_soft_keys(void)
{
	return app.launch.motorola_soft_keys;
}

struct fplinux_ui_view_settings fplinux_pm_app_view_settings(void)
{
	return app.settings;
}

void fplinux_pm_app_set_resize_handler(fplinux_pm_app_resize_fn handler,
				       void *context)
{
	app.resize = handler;
	app.resize_context = context;
}

/* Alerts */

/* Close returns to the screen below, or leaves after a selected-file error. */
static void show_alert(struct pm_app *app, const char *title, const char *text)
{
	set_busy(app, NULL);
	struct fplinux_ui_screen *alert = fplinux_ui_alert_new(
		app->ui, FPLINUX_UI_ALERT_ERROR, title, text, 0);

	if (alert)
		fplinux_ui_push(app->ui, alert);
}

/* §3.3.6 notice for a radio-requiring request while Bluetooth is off. */
static void bluetooth_radio_off(void *context)
{
	struct pm_app *app = context;

	if (app->ui && app->midlet)
		show_alert(
			app, _("Bluetooth"),
			_("Turn Bluetooth on in Settings to search for devices."));
}

static void leave_command(struct fplinux_ui *ui,
			  struct fplinux_ui_screen *screen, int command_id,
			  void *context)
{
	(void)screen;
	(void)command_id;
	(void)context;
	fplinux_ui_back(ui);
}

/*
 * Once the VM cannot go on, the MIDlet's screens go and an alert explains
 * why over the suite screen at the bottom of the stack. Close leaves the
 * app, because one VM runs per process.
 */
static void show_final_alert(struct pm_app *app, const char *title,
			     const char *text)
{
	set_busy(app, NULL);
	const struct fplinux_ui_command close = {
		.id = COMMAND_CLOSE,
		.type = FPLINUX_UI_COMMAND_BACK,
		.label = _("Close"),
	};
	struct fplinux_ui_screen *alert = fplinux_ui_alert_new(
		app->ui, FPLINUX_UI_ALERT_ERROR, title, text, 0);

	if (!alert) {
		fplinux_ui_quit(app->ui);
		return;
	}
	fplinux_ui_screen_add_command(alert, &close);
	fplinux_ui_screen_set_listener(alert, leave_command, NULL, app);
	while (fplinux_ui_pop(app->ui))
		;
	fplinux_ui_push(app->ui, alert);
}

static void show_jar_problem(struct pm_app *app,
			     enum fplinux_pm_jar_status status)
{
	switch (status) {
	case FPLINUX_PM_JAR_IO:
		show_alert(app, _("File unreadable"),
			   _("phoneME cannot read this file."));
		break;
	case FPLINUX_PM_JAR_NO_ENTRY:
	case FPLINUX_PM_JAR_NO_MIDLETS:
		show_alert(app, _("No MIDlets"),
			   _("The JAR file has no MIDlets. It may be a program "
			     "for a computer."));
		break;
	case FPLINUX_PM_JAR_NO_MEMORY:
		show_alert(app, _("Out of memory"),
			   _("Close phoneME and open it again."));
		break;
	case FPLINUX_PM_JAR_FORMAT:
	case FPLINUX_PM_JAR_TOO_LARGE:
	case FPLINUX_PM_JAR_OK:
	default:
		show_alert(app, _("File damaged"),
			   _("The JAR file is damaged."));
		break;
	}
}

/*
 * A PNG resource of the JAR, such as a MIDlet icon, as an image source for
 * the runtime, which decodes it once and keeps its own copy. Returns the
 * data for the caller to free, or NULL without an icon.
 */
static unsigned char *read_icon(struct pm_app *app, const char *path,
				lv_image_dsc_t *image)
{
	static const unsigned char signature[8] = { 0x89, 'P',	'N',  'G',
						    '\r', '\n', 0x1a, '\n' };
	unsigned char *png = NULL;
	size_t size = 0;

	if (!path[0] ||
	    fplinux_pm_jar_read_entry(app->suite.jar_path, path, ICON_MAX_BYTES,
				      &png, &size) != FPLINUX_PM_JAR_OK)
		return NULL;
	/* The signature, then IHDR with a width and height below 65536. */
	if (size < 24 || memcmp(png, signature, sizeof(signature)) ||
	    memcmp(png + 12, "IHDR", 4) || png[16] || png[17] || png[20] ||
	    png[21]) {
		free(png);
		return NULL;
	}
	*image = (lv_image_dsc_t){
		.header = {
			.magic = LV_IMAGE_HEADER_MAGIC,
			.cf = LV_COLOR_FORMAT_RAW_ALPHA,
			.w = (uint32_t)png[18] << 8 | png[19],
			.h = (uint32_t)png[22] << 8 | png[23],
		},
		.data_size = (uint32_t)size,
		.data = png,
	};
	return png;
}

/* Record stores */

/* The VM */

static void apply(struct pm_app *app, struct fplinux_pm_schedule schedule,
		  bool in_tick)
{
	if (!app->tick)
		return;
	switch (schedule.timer) {
	case FPLINUX_PM_TIMER_PAUSE:
		lv_timer_pause(app->tick);
		break;
	case FPLINUX_PM_TIMER_RUN:
		lv_timer_set_period(app->tick,
				    schedule.delay_ms ? schedule.delay_ms : 1);
		lv_timer_resume(app->tick);
		if (!in_tick && !schedule.delay_ms)
			lv_timer_ready(app->tick);
		/* A positive VM delay begins after this slice returns. */
		else if (schedule.delay_ms)
			lv_timer_reset(app->tick);
		break;
	case FPLINUX_PM_TIMER_KEEP:
		break;
	}
}

static void vm_wakeup(void *context)
{
	struct pm_app *app = context;

	if (fplinux_pm_lifecycle_wakeup(&app->lifecycle) && !app->in_slice &&
	    !app->replacement_id)
		apply(app,
		      (struct fplinux_pm_schedule){ FPLINUX_PM_TIMER_RUN, 0 },
		      false);
}

static void restore_launch_origin(struct pm_app *app)
{
	enum pm_document_origin origin = app->launch_origin;

	app->launch_origin = PM_DOCUMENT_EXTERNAL;
	app->home = NULL;
	app->recent_screen = NULL;
	while (fplinux_ui_pop(app->ui))
		;
	fplinux_ui_set_fullscreen(app->ui, false);
	show_home(app);
	if (!app->home)
		return;
	fplinux_ui_list_set_focused(app->home,
				    origin == PM_DOCUMENT_RECENT ? 1 : 0);
	if (origin != PM_DOCUMENT_RECENT)
		return;
	show_recent(app);
	if (!app->recent_screen)
		return;
	for (size_t i = 0; i < app->recent.count; ++i) {
		if (!strcmp(app->recent.items[i].path, app->document_path)) {
			fplinux_ui_list_set_focused(app->recent_screen, i);
			break;
		}
	}
}

static void vm_finished(struct pm_app *app, bool started)
{
	char text[MESSAGE_BYTES];
	int code = fplinux_pm_vm_exit_code();

	fplinux_pm_bcc_ui_set_visible(false);
	fplinux_pm_bluetooth_set_notice(NULL, NULL);
	set_busy(app, NULL);
	close_picker(app);
	close_settings(app);

	if (app->tick) {
		lv_timer_delete(app->tick);
		app->tick = NULL;
	}
	fprintf(stderr, "fplinux-phoneme: VM exited with status %d\n", code);
	if (started && !code) {
		document_reply(app, FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
		if (app->launch_origin == PM_DOCUMENT_EXTERNAL) {
			fplinux_ui_back_after_document(app->ui);
		} else {
			if (app->jar_directory >= 0)
				close(app->jar_directory);
			app->jar_directory = -1;
			restore_launch_origin(app);
		}
		return;
	}
	document_reply(app, FPLINUX_UI_DOCUMENT_ERROR, EIO);
	if (app->launch_origin != PM_DOCUMENT_EXTERNAL && !app->loaded) {
		if (app->jar_directory >= 0)
			close(app->jar_directory);
		app->jar_directory = -1;
		restore_launch_origin(app);
		show_alert(app,
			   started ? _("MIDlet stopped") : _("Not started"),
			   app->midlet->name);
		return;
	}
	if (!started) {
		snprintf(text, sizeof(text),
			 _("“%s” could not start. Open phoneME again."),
			 app->midlet->name);
		show_final_alert(app, _("Not started"), text);
		return;
	}
	snprintf(text, sizeof(text),
		 _("The MIDlet “%s” ended with an error. Open phoneME again."),
		 app->midlet->name);
	show_final_alert(app, _("MIDlet stopped"), text);
}

static unsigned int default_heap_kib(void)
{
	struct statfs root;

	/* Both system-card boot paths mount ext4 at /. */
	if (statfs("/", &root) == 0 && root.f_type == EXT4_SUPER_MAGIC)
		return 8192u;
	return FPLINUX_PM_VM_HEAP_KIB_DEFAULT;
}

static size_t heap_choice_for_mib(long long mib)
{
	for (size_t i = 1; i < HEAP_CHOICE_COUNT; ++i)
		if (heap_choices[i].mib == mib)
			return i;
	return 0;
}

static size_t heap_setting(const struct fplinux_ui_prefs *prefs)
{
	return heap_choice_for_mib(fplinux_ui_prefs_get_int(prefs, "heap", 0));
}

static bool parse_dimension(const char *text, char **end, int *dimension)
{
	if (!text || *text < '0' || *text > '9')
		return false;
	long value = strtol(text, end, 10);

	if (value > INT_MAX)
		return false;
	*dimension = (int)value;
	return true;
}

static struct pm_canvas_size
canvas_setting(const struct fplinux_ui_prefs *prefs,
	       struct pm_canvas_size fallback)
{
	long long preset =
		fplinux_ui_prefs_get_int_strict(prefs, "canvas-size", -1);
	const uint8_t *data;
	size_t length, count;
	CborParser parser;
	CborValue array, element;
	int64_t width, height;

	if (preset >= 0 && preset < (long long)SIZE_CHOICE_COUNT)
		return (struct pm_canvas_size){ .preset = preset };
	data = fplinux_ui_prefs_get_cbor(prefs, "canvas-size", &length);
	if (data && !cbor_parser_init(data, length, 0, &parser, &array) &&
	    cbor_value_is_array(&array) &&
	    !cbor_value_get_array_length(&array, &count) && count == 2 &&
	    !cbor_value_enter_container(&array, &element) &&
	    cbor_value_is_integer(&element) &&
	    !cbor_value_get_int64_checked(&element, &width) &&
	    !cbor_value_advance(&element) && cbor_value_is_integer(&element) &&
	    !cbor_value_get_int64_checked(&element, &height) && width >= 64 &&
	    width <= 640 && height >= 64 && height <= 640 &&
	    fplinux_pm_canvas_custom_size_valid((int)width, (int)height))
		return (struct pm_canvas_size){ SIZE_CHOICE_COUNT, width,
						height };
	return fallback;
}

static bool canvas_setting_invalid(const struct fplinux_ui_prefs *prefs)
{
	struct pm_canvas_size size = canvas_setting(
		prefs, (struct pm_canvas_size){ .preset = SIZE_INHERIT });
	size_t length;

	if (!prefs || size.preset != SIZE_INHERIT)
		return false;
	return fplinux_ui_prefs_get(prefs, "canvas-size", NULL) ||
	       fplinux_ui_prefs_get_cbor(prefs, "canvas-size", &length);
}

static size_t tempo_setting(const struct fplinux_ui_prefs *prefs)
{
	long long fps = fplinux_ui_prefs_get_int(prefs, "canvas-tempo", -1);

	for (size_t i = 0; i < TEMPO_CHOICE_COUNT; ++i)
		if (tempo_choices[i].fps == fps)
			return i;
	return TEMPO_CHOICE_COUNT;
}

static int bool_setting(const struct fplinux_ui_prefs *prefs, const char *key)
{
	return fplinux_ui_prefs_get_int_range(prefs, key, -1, 0, 1);
}

static void load_display_preferences(struct pm_app *app)
{
	struct fplinux_ui_view_settings defaults =
		fplinux_ui_view_settings_defaults();

	if (app->prefs)
		app->view_read_error =
			fplinux_ui_view_settings_load(&defaults, app->prefs,
						      &defaults) ?
				0 :
				errno;
	app->settings = defaults;
	if (app->program_prefs)
		app->program_prefs_read_error =
			fplinux_ui_view_settings_load(
				&app->settings, app->program_prefs, &defaults) ?
				0 :
				errno;
}

static unsigned int effective_heap_kib(const struct pm_app *app,
				       const struct fplinux_ui_prefs *program)
{
	size_t choice = heap_setting(program);

	if (choice == 0)
		choice = heap_setting(app->prefs);
	if (choice == 0)
		return default_heap_kib();
	return heap_choices[choice].mib * 1024U;
}

static struct pm_canvas_size
effective_canvas_size(const struct pm_app *app,
		      const struct fplinux_ui_prefs *program)
{
	struct pm_canvas_size defaults =
		canvas_setting(app->prefs, (struct pm_canvas_size){ 0 });

	return canvas_setting(program, defaults);
}

static struct pm_canvas_size
resolve_auto_size(struct pm_canvas_size size,
		  struct fplinux_pm_display_size original)
{
	if (size.preset == 0 && fplinux_pm_canvas_custom_size_valid(
					original.width, original.height))
		return (struct pm_canvas_size){ SIZE_CHOICE_COUNT,
						original.width,
						original.height };
	return size;
}

static struct pm_launch_settings launch_settings(const struct pm_app *app)
{
	size_t tempo = tempo_setting(app->program_prefs);
	int numeric = bool_setting(app->program_prefs, "numeric-keys");
	int motorola = bool_setting(app->program_prefs, "motorola-soft-keys");

	if (tempo == TEMPO_CHOICE_COUNT)
		tempo = tempo_setting(app->prefs);
	if (numeric < 0)
		numeric = bool_setting(app->prefs, "numeric-keys");
	if (motorola < 0)
		motorola = bool_setting(app->prefs, "motorola-soft-keys");
	return (struct pm_launch_settings){
		.size = resolve_auto_size(
			effective_canvas_size(app, app->program_prefs),
			app->suite.original_display_size),
		.heap_kib = effective_heap_kib(app, app->program_prefs),
		.fps = tempo < TEMPO_CHOICE_COUNT ? tempo_choices[tempo].fps :
						    0,
		.jit = jit_enabled(app, app->program_prefs),
		.numeric_keys = numeric == 1,
		.motorola_soft_keys = motorola == 1,
	};
}

static void start_vm(struct pm_app *app)
{
	struct fplinux_pm_vm_config config = {
		.jar_path = app->suite.jar_path,
		.descriptor = app->suite.descriptor,
		.descriptor_size = app->suite.descriptor_size,
		.midlet_class = app->midlet->class_name,
		.heap_kib = app->launch.heap_kib,
		.enable_jit = app->launch.jit,
		.canvas_fps = app->launch.fps,
		.storage_dir = app->storage,
		.wakeup = vm_wakeup,
		.wakeup_context = app,
	};
	bool started;

	fprintf(stderr, "fplinux-phoneme: starting %s from %s\n",
		config.midlet_class, config.jar_path);
	fplinux_pm_bluetooth_set_notice(bluetooth_radio_off, app);
	started = fplinux_pm_vm_start(&config);
	apply(app, fplinux_pm_lifecycle_started(&app->lifecycle, started),
	      true);
	if (!started)
		vm_finished(app, false);
}

static void run_slice(struct pm_app *app)
{
	uint64_t now_ms = 0;
	int result;

	app->in_slice = true;
	fplinux_pm_lifecycle_slice_begin(&app->lifecycle);
	result = fplinux_pm_vm_slice();
	app->in_slice = false;
	if (fplinux_pm_files_take_refresh_request() && app->lifecycle.visible &&
	    !app->storage_request && !app->picker)
		app->storage_request = fplinux_ui_storage_request(
			app->ui, FPLINUX_VOLUME_REFRESH, 0);
	if (app->lifecycle.phase == FPLINUX_PM_PHASE_HIDING)
		now_ms = fplinux_ui_now_ms();
	apply(app, fplinux_pm_lifecycle_slice(&app->lifecycle, result, now_ms),
	      true);
	if (app->lifecycle.phase == FPLINUX_PM_PHASE_EXITED)
		vm_finished(app, true);
}

static void vm_tick(lv_timer_t *timer)
{
	struct pm_app *app = lv_timer_get_user_data(timer);

	if (app->replacement_id) {
		lv_timer_pause(timer);
		return;
	}
	switch (app->lifecycle.phase) {
	case FPLINUX_PM_PHASE_LOADING:
		/* The starting screen is drawn before the VM takes the thread. */
		lv_refr_now(NULL);
		apply(app, fplinux_pm_lifecycle_loaded(&app->lifecycle), true);
		break;
	case FPLINUX_PM_PHASE_STARTING:
		start_vm(app);
		break;
	case FPLINUX_PM_PHASE_RUNNING:
	case FPLINUX_PM_PHASE_HIDING:
		run_slice(app);
		break;
	case FPLINUX_PM_PHASE_PICKING:
	case FPLINUX_PM_PHASE_HIDDEN:
	case FPLINUX_PM_PHASE_EXITED:
		lv_timer_pause(timer);
		break;
	}
}

static void sleep_ms(uint32_t milliseconds)
{
	struct timespec delay = {
		.tv_sec = milliseconds / 1000,
		.tv_nsec = (long)(milliseconds % 1000) * 1000000L,
	};

	while (nanosleep(&delay, &delay) && errno == EINTR)
		;
}

/*
 * CLOSE: destroyApp(true) within FPLINUX_PM_CLOSE_BUDGET_MS. A MIDlet that
 * does not finish in time is left behind: the process exits anyway.
 */
static void close_vm(struct pm_app *app)
{
	enum fplinux_pm_close_step step;
	uint32_t wait_ms;

	if (!fplinux_pm_lifecycle_close_begin(&app->lifecycle,
					      fplinux_ui_now_ms()))
		return;
	if (app->tick)
		lv_timer_pause(app->tick);
	app->in_slice = true;
	fplinux_pm_vm_request_destroy();
	do {
		int result;

		fplinux_pm_lifecycle_slice_begin(&app->lifecycle);
		result = fplinux_pm_vm_slice();
		step = fplinux_pm_lifecycle_close_step(
			&app->lifecycle, result, fplinux_ui_now_ms(), &wait_ms);
		if (step == FPLINUX_PM_CLOSE_WAIT)
			sleep_ms(wait_ms);
	} while (step == FPLINUX_PM_CLOSE_CONTINUE ||
		 step == FPLINUX_PM_CLOSE_WAIT);
	app->in_slice = false;
	fprintf(stderr, "fplinux-phoneme: %s\n",
		step == FPLINUX_PM_CLOSE_DONE ?
			"MIDlet destroyed" :
			"MIDlet did not finish destroyApp in time; exiting");
}

static void loading_command(struct fplinux_ui *ui,
			    struct fplinux_ui_screen *screen, int command_id,
			    void *context)
{
	struct pm_app *app = context;

	if (app->launch_origin == PM_DOCUMENT_EXTERNAL ||
	    (app->lifecycle.phase != FPLINUX_PM_PHASE_LOADING &&
	     app->lifecycle.phase != FPLINUX_PM_PHASE_STARTING)) {
		leave_command(ui, screen, command_id, context);
		return;
	}
	set_busy(app, NULL);
	document_reply(app, FPLINUX_UI_DOCUMENT_CANCELLED, 0);
	if (app->tick)
		lv_timer_delete(app->tick);
	app->tick = NULL;
	fplinux_pm_lifecycle_init(&app->lifecycle, false);
	app->midlet = NULL;
	fplinux_pm_suite_cleanup(&app->suite);
	if (app->jar_directory >= 0)
		close(app->jar_directory);
	app->jar_directory = -1;
	restore_launch_origin(app);
}

/*
 * The suite screen replaces the chooser and stays at the
 * bottom of the stack while the MIDlet runs: the loading alert and then the
 * MIDlet's screens go over it, so that an alert always dims a real screen.
 * Back on it, should it ever be on top, leaves the app.
 */
static struct fplinux_ui_screen *
create_suite_screen(struct pm_app *app, const struct fplinux_pm_midlet *midlet)
{
	struct fplinux_ui_screen *form =
		fplinux_ui_form_new(app->ui, midlet->name);
	lv_image_dsc_t image;
	unsigned char *png;

	if (!form)
		return NULL;
	png = read_icon(app, midlet->icon, &image);
	if (png)
		fplinux_ui_form_append_image(form, NULL, &image);
	free(png);
	if (app->suite.vendor[0])
		fplinux_ui_form_append_property(form, _("Vendor"),
						app->suite.vendor);
	if (app->suite.version[0])
		fplinux_ui_form_append_property(form, _("Version"),
						app->suite.version);
	fplinux_ui_screen_add_command(form, &back_command);
	fplinux_ui_screen_set_listener(form, leave_command, NULL, app);
	return form;
}

/*
 * The MIDlet's first Display.setCurrent() replaces the loading alert, the
 * top screen, and leaves the suite screen under it.
 */
static int start_midlet(struct pm_app *app,
			const struct fplinux_pm_midlet *midlet)
{
	struct fplinux_ui_screen *suite;
	struct fplinux_ui_screen *loading;
	const struct fplinux_ui_command cancel = {
		.id = COMMAND_CANCEL,
		.type = FPLINUX_UI_COMMAND_CANCEL,
	};

	app->tick = lv_timer_create(vm_tick, 1, app);
	suite = app->tick ? create_suite_screen(app, midlet) : NULL;
	if (!suite) {
		if (app->tick)
			lv_timer_delete(app->tick);
		app->tick = NULL;
		return ENOMEM;
	}
	app->midlet = midlet;
	close_settings(app);
	while (fplinux_ui_pop(app->ui))
		;
	app->home = NULL;
	app->recent_screen = NULL;
	app->guest_active = true;
	fplinux_ui_replace(app->ui, suite);
	loading = fplinux_ui_alert_new(app->ui, FPLINUX_UI_ALERT_INFO,
				       _("Starting"), midlet->name, 0);
	if (loading) {
		/* The manager owns the delayed spinner; this is its underlying screen. */
		fplinux_ui_screen_add_command(loading, &cancel);
		fplinux_ui_screen_set_listener(loading, loading_command, NULL,
					       app);
		fplinux_ui_push(app->ui, loading);
	}
	sync_visibility(app);
	apply(app, fplinux_pm_lifecycle_load(&app->lifecycle), false);
	return 0;
}

/* The JAR and its MIDlets */

/* "com.example.Game" -> "com/example/Game.class". */
static bool class_entry(const char *class_name, char *entry, size_t capacity)
{
	size_t length = strlen(class_name);

	if (!length || length + sizeof(".class") > capacity ||
	    strchr(class_name, '/'))
		return false;
	for (size_t i = 0; i < length; ++i)
		entry[i] = class_name[i] == '.' ? '/' : class_name[i];
	memcpy(entry + length, ".class", sizeof(".class"));
	return true;
}

static int check_midlet_class(const char *jar_path,
			      const struct fplinux_pm_midlet *midlet)
{
	enum fplinux_pm_jar_status status = FPLINUX_PM_JAR_NO_ENTRY;
	char entry[PATH_MAX];
	unsigned char *data = NULL;
	size_t size = 0;
	int error;

	if (class_entry(midlet->class_name, entry, sizeof(entry)))
		status = fplinux_pm_jar_read_entry(jar_path, entry, 0, &data,
						   &size);
	error = errno;
	free(data);
	if (status == FPLINUX_PM_JAR_OK || status == FPLINUX_PM_JAR_TOO_LARGE)
		return 0;
	return status == FPLINUX_PM_JAR_IO	  ? (error ? error : EIO) :
	       status == FPLINUX_PM_JAR_NO_MEMORY ? ENOMEM :
						    ENOEXEC;
}

static int check_suite_classes(const struct fplinux_pm_suite *suite)
{
	for (size_t i = 0; i < suite->midlet_count; ++i) {
		int error =
			check_midlet_class(suite->jar_path, &suite->midlets[i]);

		if (error)
			return error;
	}
	return 0;
}

/* Check the class before the VM starts, so a broken suite stays in the GUI. */
static int choose_midlet(struct pm_app *app, size_t index)
{
	const struct fplinux_pm_midlet *midlet = &app->suite.midlets[index];
	int error;

	set_busy(app, midlet->name);
	error = check_midlet_class(app->suite.jar_path, midlet);
	if (!error) {
		struct fplinux_pm_store store;
		char state_root[PATH_MAX];

		free(app->storage);
		app->storage = NULL;
		if (!fplinux_ui_state_dir(FPLINUX_PM_APP_ID, state_root,
					  sizeof(state_root)) ||
		    !fplinux_pm_store_open(state_root, &app->suite,
					   app->suite.jar_path, &store))
			return errno ? errno : EIO;
		app->storage = store.rms_path;
		memcpy(app->program_key, store.prefs_key,
		       sizeof(app->program_key));
		fplinux_ui_prefs_close(app->program_prefs);
		app->program_prefs = fplinux_ui_program_prefs_open(
			FPLINUX_PM_APP_ID, store.prefs_key);
		app->program_prefs_error = false;
		app->program_prefs_read_error = app->program_prefs ? 0 : errno;
		load_display_preferences(app);
		app->launch = launch_settings(app);
		return start_midlet(app, midlet);
	}
	set_busy(app, NULL);
	return error;
}

/* A PNG icon from the JAR beside a chooser row; the runtime keeps a copy. */
static void set_midlet_icon(struct pm_app *app, struct fplinux_ui_screen *list,
			    size_t index, const char *icon)
{
	lv_image_dsc_t image;
	unsigned char *png = read_icon(app, icon, &image);

	if (png)
		fplinux_ui_list_set_icon(list, index, &image,
					 FPLINUX_UI_LIST_ICON_IMAGE);
	free(png);
}

static void chooser_command(struct fplinux_ui *ui,
			    struct fplinux_ui_screen *list, int command_id,
			    void *context)
{
	struct pm_app *app = context;
	size_t index = fplinux_ui_list_get_focused(list);

	if (command_id == FPLINUX_UI_SELECT_COMMAND &&
	    index < app->suite.midlet_count) {
		int error = choose_midlet(app, index);

		if (error) {
			document_reply(app, FPLINUX_UI_DOCUMENT_ERROR, error);
			if (error == ENOEXEC || error == ENOMEM)
				show_jar_problem(
					app, error == ENOMEM ?
						     FPLINUX_PM_JAR_NO_MEMORY :
						     FPLINUX_PM_JAR_FORMAT);
			else
				show_alert(app, _("Cannot start"),
					   strerror(error));
		}
	} else if (command_id == COMMAND_BACK) {
		/* The runtime deletes the chooser; its rows are copies. */
		if (app->launch_origin == PM_DOCUMENT_EXTERNAL)
			fplinux_ui_go_back(ui);
		document_reply(app, FPLINUX_UI_DOCUMENT_CANCELLED, 0);
		fplinux_pm_suite_cleanup(&app->suite);
		if (app->jar_directory >= 0)
			close(app->jar_directory);
		app->jar_directory = -1;
		if (app->launch_origin != PM_DOCUMENT_EXTERNAL)
			restore_launch_origin(app);
	}
}

static bool show_chooser(struct pm_app *app)
{
	const char *title = app->suite.name[0] ?
				    app->suite.name :
				    strrchr(app->suite.jar_path, '/') + 1;
	struct fplinux_ui_screen *list =
		fplinux_ui_list_new(app->ui, title, FPLINUX_UI_LIST_IMPLICIT);

	if (!list)
		return false;
	for (size_t i = 0; i < app->suite.midlet_count; ++i) {
		fplinux_ui_list_append(list, app->suite.midlets[i].name, NULL);
		set_midlet_icon(app, list, i, app->suite.midlets[i].icon);
	}
	fplinux_ui_list_set_select_label(list, _("Start"));
	fplinux_ui_screen_add_command(list, &back_command);
	fplinux_ui_screen_set_listener(list, chooser_command, NULL, app);
	fplinux_ui_push(app->ui, list);
	set_busy(app, NULL);
	return true;
}

static int jar_error(enum fplinux_pm_jar_status status)
{
	if (status == FPLINUX_PM_JAR_IO)
		return errno ? errno : EIO;
	if (status == FPLINUX_PM_JAR_BAD_DESCRIPTOR)
		return EBADMSG;
	return status == FPLINUX_PM_JAR_NO_MEMORY ? ENOMEM : ENOEXEC;
}

static bool reply_replacement(struct pm_app *app,
			      enum fplinux_ui_document_status status)
{
	uint32_t id = app->replacement_id;

	app->replacement_id = 0;
	if (fplinux_ui_document_reply(app->ui, id, status, 0))
		return true;
	perror("fplinux-phoneme: document reply");
	return false;
}

static void replacement_command(struct fplinux_ui *ui,
				struct fplinux_ui_screen *screen,
				int command_id, void *context)
{
	struct pm_app *app = context;
	bool confirmed = command_id == COMMAND_CONFIRM_REPLACE;
	enum fplinux_ui_document_status status =
		confirmed ? FPLINUX_UI_DOCUMENT_RESTART_REQUIRED :
			    FPLINUX_UI_DOCUMENT_CANCELLED;

	(void)ui;
	(void)screen;
	if (!app->replacement_id)
		return;
	if (reply_replacement(app, status) && confirmed)
		return;
	if (app->tick && app->lifecycle.visible)
		apply(app,
		      (struct fplinux_pm_schedule){ FPLINUX_PM_TIMER_RUN, 0 },
		      false);
}

static int ask_replace(struct pm_app *app, uint32_t request_id)
{
	const struct fplinux_ui_command confirm = {
		.id = COMMAND_CONFIRM_REPLACE,
		.type = FPLINUX_UI_COMMAND_OK,
		.label = _("Close"),
	};
	const struct fplinux_ui_command cancel = {
		.id = COMMAND_CANCEL,
		.type = FPLINUX_UI_COMMAND_CANCEL,
	};
	struct fplinux_ui_screen *alert = fplinux_ui_alert_new(
		app->ui, FPLINUX_UI_ALERT_CONFIRMATION, _("Close MIDlet?"),
		_("Close the running MIDlet?"), 0);

	if (!alert)
		return ENOMEM;
	fplinux_ui_screen_add_command(alert, &confirm);
	fplinux_ui_screen_add_command(alert, &cancel);
	fplinux_ui_screen_set_listener(alert, replacement_command, NULL, app);
	if (!fplinux_ui_push(app->ui, alert))
		return errno;
	app->replacement_id = request_id;
	if (app->tick)
		lv_timer_pause(app->tick);
	return 0;
}

/* Validate the new suite before asking to close the current VM. */
static struct fplinux_ui_document_result
open_document(struct fplinux_ui *ui,
	      const struct fplinux_ui_document_request *request, void *context)
{
	struct pm_app *app = context;
	struct fplinux_ui_document_result result = {
		.request_id = request->request_id,
		.status = FPLINUX_UI_DOCUMENT_ERROR,
		.error = EINVAL,
	};
	struct fplinux_pm_suite suite = { 0 };
	enum fplinux_pm_jar_status status;
	size_t length;
	int descriptor;
	int error;

	if (app->lifecycle.phase == FPLINUX_PM_PHASE_PICKING) {
		app->launch_origin = PM_DOCUMENT_EXTERNAL;
		if (request->origin == PM_DOCUMENT_HOME ||
		    request->origin == PM_DOCUMENT_RECENT)
			app->launch_origin = request->origin;
		else if (request->path && app->open_request &&
			 !strcmp(app->pending_path, request->path))
			app->launch_origin = app->pending_origin;
	}
	if (!request->path || request->path[0] != '/')
		return result;
	length = strlen(request->path);
	if (length >= sizeof(app->document_path)) {
		result.error = ENAMETOOLONG;
		return result;
	}
	if (app->lifecycle.phase == FPLINUX_PM_PHASE_PICKING)
		memcpy(app->document_path, request->path, length + 1);
	status = fplinux_pm_suite_open(request->path, &suite, &descriptor);
	if (status != FPLINUX_PM_JAR_OK) {
		result.error = jar_error(status);
		if (request->origin &&
		    app->launch_origin != PM_DOCUMENT_EXTERNAL) {
			restore_launch_origin(app);
			show_alert(
				app, _("Open"),
				result.error == EBADMSG ?
					_("The JAD is invalid or does not match a local JAR.") :
					strerror(result.error));
		}
		return result;
	}
	if (app->lifecycle.phase != FPLINUX_PM_PHASE_PICKING) {
		int class_error = check_suite_classes(&suite);

		fplinux_pm_suite_cleanup(&suite);
		close(descriptor);
		if (class_error) {
			result.error = class_error;
			return result;
		}
		if (fplinux_pm_vm_get_state() == FPLINUX_PM_VM_RUNNING) {
			result.error = ask_replace(app, request->request_id);
			if (result.error)
				return result;
			result.status = FPLINUX_UI_DOCUMENT_WAIT;
		} else {
			result.status = FPLINUX_UI_DOCUMENT_RESTART_REQUIRED;
		}
		result.error = 0;
		return result;
	}
	document_reply(app, FPLINUX_UI_DOCUMENT_CANCELLED, 0);
	close_picker(app);
	close_settings(app);
	while (fplinux_ui_pop(ui))
		;
	app->home = NULL;
	app->recent_screen = NULL;
	fplinux_pm_suite_cleanup(&app->suite);
	if (app->jar_directory >= 0)
		close(app->jar_directory);
	app->jar_directory = descriptor;
	app->suite = suite;
	memcpy(app->document_path, request->path, length + 1);
	app->loaded = false;
	if (suite.midlet_count == 1)
		error = choose_midlet(app, 0);
	else
		error = show_chooser(app) ? 0 : ENOMEM;
	if (error) {
		set_busy(app, NULL);
		if (app->launch_origin != PM_DOCUMENT_EXTERNAL) {
			fplinux_pm_suite_cleanup(&app->suite);
			close(app->jar_directory);
			app->jar_directory = -1;
			restore_launch_origin(app);
			if (request->origin)
				show_alert(app, _("Open"), strerror(error));
		}
		result.error = error;
		return result;
	}
	app->document_id = request->request_id;
	result.status = FPLINUX_UI_DOCUMENT_WAIT;
	result.error = 0;
	return result;
}

static void add_command(struct pm_app *app, struct fplinux_ui_screen *screen,
			int id, enum fplinux_ui_command_type type,
			const char *label, const char *glyph)
{
	const struct fplinux_ui_command command = {
		.id = id,
		.type = type,
		.label = label,
		.icon = fplinux_ui_glyph(app->ui, glyph, FPLINUX_UI_GLYPH_ROW),
	};

	fplinux_ui_screen_add_command(screen, &command);
}

static void open_path(struct pm_app *app, const char *path,
		      enum pm_document_origin origin)
{
	if (app->open_request)
		return;
	if (strlen(path) >= sizeof(app->pending_path)) {
		show_alert(app, _("Open"), strerror(ENAMETOOLONG));
		return;
	}
	app->open_request =
		fplinux_ui_open_file_with_origin(app->ui, path, origin);
	if (app->open_request) {
		strcpy(app->pending_path, path);
		app->pending_origin = origin;
	}
	if (!app->open_request)
		show_alert(app, _("Open"), strerror(errno));
}

static bool home_is_current(const struct pm_app *app)
{
	return app->home && fplinux_ui_current(app->ui) == app->home;
}

static void picker_result(struct fplinux_ui_file_picker *picker,
			  enum fplinux_ui_file_picker_status status,
			  const char *path, int error, void *context)
{
	struct pm_app *app = context;
	enum picker_action action = app->picker_action;
	const char *title =
		action == PICKER_CONFIGURE ? _("Configure JAR/JAD") : _("Open");
	char *selected;

	if (picker != app->picker)
		return;
	selected = path ? strdup(path) : NULL;
	close_picker(app);
	if (action == PICKER_NONE || !home_is_current(app)) {
		free(selected);
		return;
	}
	if (status == FPLINUX_UI_FILE_PICKER_SELECTED) {
		if (!selected)
			show_alert(app, title, _("Not enough memory."));
		else if (action == PICKER_CONFIGURE)
			open_game_settings(app, selected);
		else
			open_path(app, selected, PM_DOCUMENT_HOME);
	} else if (status == FPLINUX_UI_FILE_PICKER_ERROR) {
		show_alert(app, title, strerror(error));
	}
	free(selected);
}

static void open_picker(struct pm_app *app, enum picker_action action)
{
	static const char *const extensions[] = { "jar", "jad", NULL };
	const struct fplinux_ui_file_picker_options options = {
		.mode = FPLINUX_UI_FILE_PICKER_FILE,
		.home = app->home_path,
		.title = action == PICKER_CONFIGURE ? _("Configure JAR/JAD") :
						      _("Open"),
		.extensions = extensions,
	};

	if (app->picker || app->editor || !home_is_current(app))
		return;
	app->picker_action = action;
	if (app->storage_request)
		return;
	app->picker = fplinux_ui_file_picker_open(app->ui, &options,
						  picker_result, app);
	if (!app->picker) {
		app->picker_action = PICKER_NONE;
		show_alert(app, options.title, strerror(errno));
	}
}

static void storage_result(struct fplinux_ui *ui,
			   const struct fplinux_volume_result *result,
			   void *context)
{
	struct pm_app *app = context;

	(void)ui;
	fplinux_pm_files_volumes(&result->snapshot);
	if (app->picker)
		fplinux_ui_file_picker_storage_result(app->picker, result);
	if (result->request_id == app->storage_request &&
	    app->storage_request) {
		app->storage_request = 0;
		if (!app->picker && app->picker_action != PICKER_NONE) {
			enum picker_action action = app->picker_action;

			app->picker_action = PICKER_NONE;
			open_picker(app, action);
		}
	}
}

static void home_command(struct fplinux_ui *ui,
			 struct fplinux_ui_screen *screen, int command_id,
			 void *context);

static void show_recent(struct pm_app *app)
{
	struct fplinux_ui_screen *screen = fplinux_ui_list_new(
		app->ui, _("Recent"), FPLINUX_UI_LIST_IMPLICIT);

	if (!screen)
		return;
	for (size_t i = 0; i < app->recent.count; ++i) {
		struct fplinux_ui_recent_entry *entry = &app->recent.items[i];
		const char *name = strrchr(entry->path, '/');

		fplinux_ui_list_append(screen,
				       entry->title ? entry->title : name + 1,
				       access(entry->path, R_OK) == 0 ?
					       entry->path :
					       _("Unavailable"));
	}
	if (app->recent.count) {
		add_command(app, screen, COMMAND_GAME_SETTINGS,
			    FPLINUX_UI_COMMAND_SCREEN, _("Game settings"),
			    "settings");
		add_command(app, screen, COMMAND_REMOVE,
			    FPLINUX_UI_COMMAND_SCREEN, _("Remove"), "delete");
	}
	fplinux_ui_screen_add_command(screen, &back_command);
	fplinux_ui_screen_set_listener(screen, home_command, NULL, app);
	if (fplinux_ui_push(app->ui, screen))
		app->recent_screen = screen;
}

static const char *size_label(size_t size)
{
	return size == SIZE_CHOICE_COUNT ? N_("Custom") : size_labels[size];
}

static const char *vm_mode_label(size_t choice)
{
	return choice == PM_VM_JIT ? N_("JIT (experimental)") :
				     N_("Interpreter");
}

static const char *heap_label(size_t choice)
{
	return heap_choices[choice].label;
}

static const char *numeric_label(size_t choice)
{
	return choice ? N_("On") : N_("Off");
}

static const char *soft_keys_label(size_t choice)
{
	return choice ? "Motorola" : "Nokia";
}

static const char *tempo_label(size_t choice)
{
	return tempo_choices[choice].label;
}

static const struct fplinux_ui_program_settings_field settings_fields[] = {
	{
		.label = N_("Size"),
		.glyph = "display",
		.count = SIZE_CHOICE_COUNT + 1,
		.choice_label = size_label,
	},
	{
		.label = "JIT",
		.glyph = "settings",
		.choice_title = N_("VM mode"),
		.count = 2,
		.choice_label = vm_mode_label,
	},
	{
		.label = N_("Java memory"),
		.glyph = "settings",
		.count = HEAP_CHOICE_COUNT,
		.choice_label = heap_label,
		.first_program_choice = 1,
	},
	{
		.label = N_("D-pad and OK as digits"),
		.glyph = "keyboard",
		.count = 2,
		.choice_label = numeric_label,
	},
	{
		.label = N_("Soft keys"),
		.glyph = "keyboard",
		.count = 2,
		.choice_label = soft_keys_label,
	},
	{
		.label = N_("Canvas tempo"),
		.glyph = "timer",
		.count = TEMPO_CHOICE_COUNT,
		.choice_label = tempo_label,
	},
};

static const struct fplinux_ui_prefs *settings_prefs(void *context,
						     bool program)
{
	return *settings_target(context, program);
}

static void read_setting(void *context, bool program, size_t field,
			 struct fplinux_ui_program_settings_value *value)
{
	const struct fplinux_ui_prefs *prefs = settings_prefs(context, program);
	struct pm_app *app = context;

	switch (field) {
	case SETTING_SIZE: {
		struct pm_canvas_size size =
			canvas_setting(prefs, (struct pm_canvas_size){
						      .preset = SIZE_INHERIT });

		value->inherited = size.preset == SIZE_INHERIT;
		if (value->inherited)
			size = effective_canvas_size(app, NULL);
		value->choice = size.preset;
		if (program)
			size = resolve_auto_size(size,
						 app->settings_display_size);
		if (size.preset == SIZE_CHOICE_COUNT) {
			if (value->choice == 0)
				snprintf(value->text, sizeof(value->text),
					 "%s (%dx%d)", _(size_label(0)),
					 size.width, size.height);
			else
				snprintf(value->text, sizeof(value->text),
					 "%dx%d", size.width, size.height);
		}
		break;
	}
	case SETTING_VM_MODE:
		value->inherited = vm_mode_setting(prefs) == PM_VM_USE_DEFAULT;
		value->choice = jit_enabled(app, program ? prefs : NULL);
		snprintf(value->text, sizeof(value->text), "%s",
			 _(numeric_label(value->choice)));
		break;
	case SETTING_HEAP_SIZE:
		value->choice = heap_setting(prefs);
		value->inherited = value->choice == 0;
		if (value->inherited) {
			size_t effective = heap_choice_for_mib(
				effective_heap_kib(app, NULL) / 1024U);

			if (program)
				value->choice = effective;
			else
				snprintf(value->text, sizeof(value->text), "%s",
					 _(heap_label(effective)));
		}
		break;
	case SETTING_NUMERIC_KEYS:
	case SETTING_SOFT_KEYS: {
		const char *key = field == SETTING_SOFT_KEYS ?
					  "motorola-soft-keys" :
					  "numeric-keys";
		int enabled = bool_setting(prefs, key);

		value->inherited = enabled < 0;
		if (program && value->inherited)
			enabled = bool_setting(app->prefs, key);
		value->choice = enabled == 1;
		break;
	}
	case SETTING_CANVAS_TEMPO:
		value->choice = tempo_setting(prefs);
		value->inherited = value->choice == TEMPO_CHOICE_COUNT;
		if (program && value->inherited)
			value->choice = tempo_setting(app->prefs);
		if (value->choice == TEMPO_CHOICE_COUNT)
			value->choice = 0;
		break;
	}
}

static void settings_closed(void *context)
{
	struct pm_app *app = context;

	app->editor = NULL;
	app->size_form = NULL;
	fplinux_ui_prefs_close(app->profile_prefs);
	app->profile_prefs = NULL;
	app->profile_error = false;
}

static bool settings_unsaved(void *context, bool program)
{
	struct pm_app *app = context;
	const struct fplinux_ui_prefs *prefs = settings_prefs(context, program);

	if (program && app->profile_prefs) {
		struct fplinux_ui_view_settings view =
			fplinux_ui_view_settings_defaults();

		return app->profile_error || canvas_setting_invalid(prefs) ||
		       !fplinux_ui_view_settings_load(&view, app->profile_prefs,
						      &view);
	}
	return has_preferences_error(app, program) ||
	       canvas_setting_invalid(prefs);
}

static void show_restart_notice(struct pm_app *app, const char *message)
{
	struct fplinux_ui_screen *alert;

	if (app->lifecycle.phase == FPLINUX_PM_PHASE_PICKING ||
	    app->lifecycle.phase == FPLINUX_PM_PHASE_EXITED)
		return;
	alert = fplinux_ui_alert_new(app->ui, FPLINUX_UI_ALERT_INFO,
				     _("Restart program"), message, 0);
	if (alert)
		fplinux_ui_push(app->ui, alert);
}

static void settle_vm_edit(struct pm_app *app)
{
	struct pm_vm_edit *edit = &app->vm_edit;

	if (!edit->candidate)
		return;
	if (edit->result.state != FPLINUX_STORAGE_UNPUBLISHED) {
		/* Keep the published snapshot, including a pending directory sync. */
		fplinux_ui_prefs_close(*edit->target);
		*edit->target = edit->candidate;
		edit->candidate = NULL;
		update_preferences_status(
			app, *edit->target, edit->target != &app->prefs,
			edit->result.state != FPLINUX_STORAGE_DURABLE);
	}
	fplinux_ui_prefs_close(edit->candidate);
	*edit = (struct pm_vm_edit){ 0 };
}

static void close_settings(struct pm_app *app)
{
	settle_vm_edit(app);
	if (app->editor)
		fplinux_ui_program_settings_close(app->editor);
}

static void write_vm_edit(struct pm_app *app);

static void vm_save_command(struct fplinux_ui *ui,
			    struct fplinux_ui_screen *screen, int command_id,
			    void *context)
{
	struct pm_app *app = context;

	(void)ui;
	(void)screen;
	if (!app->vm_edit.candidate)
		return;
	if (command_id == COMMAND_RETRY_SAVE) {
		write_vm_edit(app);
		return;
	}
	settle_vm_edit(app);
	fplinux_ui_program_settings_refresh(app->editor);
}

static void write_vm_edit(struct pm_app *app)
{
	struct pm_vm_edit *edit = &app->vm_edit;
	bool jit_before = jit_enabled(app, app->program_prefs);
	struct fplinux_ui_screen *alert;
	bool published;

	edit->result = fplinux_ui_prefs_save(edit->candidate);
	if (edit->result.state == FPLINUX_STORAGE_DURABLE) {
		settle_vm_edit(app);
		fplinux_ui_program_settings_refresh(app->editor);
		bool jit_after = jit_enabled(app, app->program_prefs);

		if (jit_after != jit_before && jit_after != app->launch.jit)
			show_restart_notice(
				app,
				_("The VM mode takes effect when the program starts again."));
		return;
	}
	published = edit->result.state == FPLINUX_STORAGE_PUBLISHED_UNSYNCED;
	const struct fplinux_ui_command retry = {
		.id = COMMAND_RETRY_SAVE,
		.type = FPLINUX_UI_COMMAND_OK,
		.label = _("Retry"),
	};
	const struct fplinux_ui_command cancel = {
		.id = COMMAND_CANCEL,
		.type = FPLINUX_UI_COMMAND_CANCEL,
		.label = published ? _("Close") : NULL,
	};

	alert = fplinux_ui_alert_new(app->ui, FPLINUX_UI_ALERT_ERROR,
				     published ? _("Saving not confirmed") :
						 _("Cannot save"),
				     fplinux_ui_storage_error(edit->result), 0);
	if (alert && fplinux_ui_push(app->ui, alert)) {
		if (fplinux_ui_screen_add_command(alert, &retry) &&
		    fplinux_ui_screen_add_command(alert, &cancel)) {
			fplinux_ui_screen_set_listener(alert, vm_save_command,
						       NULL, app);
			return;
		}
		fplinux_ui_pop(app->ui);
	}
	vm_save_command(app->ui, NULL, COMMAND_CANCEL, app);
}

static void
save_vm_mode(struct pm_app *app, struct fplinux_ui_prefs **target,
	     const struct fplinux_ui_program_settings_change *change)
{
	struct fplinux_ui_prefs *candidate = NULL;
	int error;

	if (*target) {
		candidate = fplinux_ui_prefs_copy(*target);
		if (candidate &&
		    (change->action == FPLINUX_UI_PROGRAM_SETTING_INHERIT ?
			     fplinux_ui_prefs_remove(candidate, "jit") :
			     fplinux_ui_prefs_set_bool(candidate, "jit",
						       change->choice ==
							       PM_VM_JIT))) {
			app->vm_edit.target = target;
			app->vm_edit.candidate = candidate;
			write_vm_edit(app);
			return;
		}
		error = errno;
	} else {
		error = change->program ? app->program_prefs_read_error :
					  app->prefs_read_error;
	}
	fplinux_ui_prefs_close(candidate);
	show_alert(app, _("Cannot save"), strerror(error ? error : EIO));
}

static bool
store_setting(struct fplinux_ui_prefs *prefs,
	      const struct fplinux_ui_program_settings_change *change,
	      void *context)
{
	static const char *const keys[] = {
		[SETTING_SIZE] = "canvas-size",
		[SETTING_VM_MODE] = "jit",
		[SETTING_HEAP_SIZE] = "heap",
		[SETTING_NUMERIC_KEYS] = "numeric-keys",
		[SETTING_SOFT_KEYS] = "motorola-soft-keys",
		[SETTING_CANVAS_TEMPO] = "canvas-tempo",
	};
	const char *key;

	if (change->action == FPLINUX_UI_PROGRAM_SETTINGS_RESET) {
		for (size_t i = SETTING_SIZE;
		     i < sizeof(keys) / sizeof(keys[0]); ++i)
			if (!fplinux_ui_prefs_remove(prefs, keys[i]))
				return false;
		return true;
	}
	key = keys[change->field];
	if (change->action == FPLINUX_UI_PROGRAM_SETTING_INHERIT ||
	    (change->field == SETTING_HEAP_SIZE && change->choice == 0))
		return fplinux_ui_prefs_remove(prefs, key);
	switch (change->field) {
	case SETTING_SIZE:
		if (context) {
			const struct pm_canvas_size *size = context;
			CborEncoder encoder, array;
			uint8_t data[16];

			if (!fplinux_pm_canvas_custom_size_valid(
				    size->width, size->height)) {
				errno = EINVAL;
				return false;
			}
			cbor_encoder_init(&encoder, data, sizeof(data), 0);
			if (cbor_encoder_create_array(&encoder, &array, 2) ||
			    cbor_encode_int(&array, size->width) ||
			    cbor_encode_int(&array, size->height) ||
			    cbor_encoder_close_container(&encoder, &array)) {
				errno = E2BIG;
				return false;
			}
			return fplinux_ui_prefs_set_cbor(
				prefs, key, data,
				cbor_encoder_get_buffer_size(&encoder, data));
		}
		return fplinux_ui_prefs_set_int(prefs, key, change->choice);
	case SETTING_HEAP_SIZE:
		return fplinux_ui_prefs_set_int(
			prefs, key, heap_choices[change->choice].mib);
	case SETTING_NUMERIC_KEYS:
	case SETTING_SOFT_KEYS:
		return fplinux_ui_prefs_set_bool(prefs, key, change->choice);
	case SETTING_CANVAS_TEMPO:
		return fplinux_ui_prefs_set_int(
			prefs, key, tempo_choices[change->choice].fps);
	}
	errno = EINVAL;
	return false;
}

static void reload_view(struct pm_app *app)
{
	struct fplinux_ui_view_settings before = app->settings;

	load_display_preferences(app);
	if (!app->midlet || (before.scale == app->settings.scale &&
			     before.rotation == app->settings.rotation))
		return;
	fplinux_pm_keys_cancel();
	fplinux_pm_canvas_view_changed();
}

static bool same_size(struct pm_canvas_size a, struct pm_canvas_size b)
{
	return a.preset == b.preset && a.width == b.width &&
	       a.height == b.height;
}

static size_t
retry_launch_field(struct pm_app *app,
		   const struct fplinux_ui_program_settings_change *change)
{
	struct fplinux_ui_program_settings_value program_value = { 0 };

	if (change->action == FPLINUX_UI_PROGRAM_SETTINGS_RESET)
		return SIZE_MAX;
	if (change->program)
		return app->program_prefs_error ? change->field : SIZE_MAX;
	if (!app->prefs_error)
		return SIZE_MAX;
	read_setting(app, true, change->field, &program_value);
	return program_value.inherited ? change->field : SIZE_MAX;
}

static void report_launch_change(struct pm_app *app,
				 const struct pm_launch_settings *before,
				 size_t retry_field)
{
	struct pm_launch_settings after = launch_settings(app);
	const struct pm_launch_settings *run = &app->launch;

	if (((!same_size(after.size, before->size) ||
	      retry_field == SETTING_SIZE) &&
	     !same_size(after.size, run->size)) ||
	    ((after.heap_kib != before->heap_kib ||
	      retry_field == SETTING_HEAP_SIZE) &&
	     after.heap_kib != run->heap_kib) ||
	    ((after.numeric_keys != before->numeric_keys ||
	      retry_field == SETTING_NUMERIC_KEYS) &&
	     after.numeric_keys != run->numeric_keys) ||
	    ((after.motorola_soft_keys != before->motorola_soft_keys ||
	      retry_field == SETTING_SOFT_KEYS) &&
	     after.motorola_soft_keys != run->motorola_soft_keys) ||
	    ((after.fps != before->fps ||
	      retry_field == SETTING_CANVAS_TEMPO) &&
	     after.fps != run->fps))
		show_restart_notice(
			app,
			_("The change takes effect when the program starts again."));
	else if (after.jit != before->jit && after.jit != run->jit)
		show_restart_notice(
			app,
			_("The VM mode takes effect when the program starts again."));
}

static void
save_setting(struct pm_app *app,
	     const struct fplinux_ui_program_settings_change *change,
	     struct pm_canvas_size *custom)
{
	struct fplinux_ui_prefs **target =
		settings_target(app, change->program);
	bool reset = change->action == FPLINUX_UI_PROGRAM_SETTINGS_RESET;
	bool changes_launch = target != &app->profile_prefs && app->midlet &&
			      (reset || change->field >= SETTING_SIZE);
	struct pm_launch_settings before;
	struct fplinux_ui_program_settings_result result;
	size_t retry_field = SIZE_MAX;
	int error = 0;

	if (!reset && change->field == SETTING_VM_MODE) {
		save_vm_mode(app, target, change);
		return;
	}
	if (!*target)
		error = change->program ? app->program_prefs_read_error :
					  app->prefs_read_error;
	if (changes_launch) {
		before = launch_settings(app);
		retry_field = retry_launch_field(app, change);
	}
	result = fplinux_ui_program_settings_save(target, error, change,
						  store_setting, custom);
	if (result.applied && target != &app->profile_prefs &&
	    (reset || change->field < SETTING_SIZE))
		reload_view(app);
	update_preferences_status(app, *target, change->program,
				  result.storage.state !=
					  FPLINUX_STORAGE_DURABLE);
	fplinux_ui_program_settings_report(app->editor, result.storage);
	if (changes_launch && result.storage.state == FPLINUX_STORAGE_DURABLE)
		report_launch_change(app, &before, retry_field);
}

static void open_custom_size(struct pm_app *app, bool program)
{
	struct pm_canvas_size size = effective_canvas_size(
		app, program ? settings_prefs(app, true) : NULL);
	struct fplinux_ui_screen *form =
		fplinux_ui_form_new(app->ui, _("Custom size"));
	char width[16], height[16];

	if (!form)
		return;
	if (program)
		size = resolve_auto_size(size, app->settings_display_size);
	if (size.preset != SIZE_CHOICE_COUNT &&
	    !fplinux_pm_canvas_preset(size.preset, &size.width, &size.height)) {
		const struct fplinux_ui_metrics *metrics =
			fplinux_ui_metrics(app->ui);

		size.width = metrics->screen_width;
		size.height = metrics->screen_height;
	}
	snprintf(width, sizeof(width), "%d", size.width);
	snprintf(height, sizeof(height), "%d", size.height);
	app->width_item = fplinux_ui_form_append_text_field(
		form, _("Width"), width, 3, FPLINUX_UI_TEXT_NUMERIC);
	app->height_item = fplinux_ui_form_append_text_field(
		form, _("Height"), height, 3, FPLINUX_UI_TEXT_NUMERIC);
	add_command(app, form, COMMAND_SAVE_SIZE, FPLINUX_UI_COMMAND_OK,
		    _("Save"), "check");
	fplinux_ui_screen_add_command(form, &back_command);
	fplinux_ui_screen_set_listener(form, home_command, NULL, app);
	if (!fplinux_ui_push(app->ui, form))
		return;
	if (app->width_item == SIZE_MAX || app->height_item == SIZE_MAX) {
		fplinux_ui_pop(app->ui);
		show_alert(app, _("Custom size"), _("Not enough memory."));
		return;
	}
	app->size_form = form;
	app->size_form_program = program;
}

static bool read_size_field(struct fplinux_ui_screen *form, size_t item,
			    int *dimension)
{
	const char *text = fplinux_ui_form_get_text(form, item);
	char *end;

	return parse_dimension(text, &end, dimension) && !*end;
}

static void save_custom_size(struct pm_app *app)
{
	struct pm_canvas_size size = { .preset = SIZE_CHOICE_COUNT };

	if (!read_size_field(app->size_form, app->width_item, &size.width) ||
	    !read_size_field(app->size_form, app->height_item, &size.height) ||
	    !fplinux_pm_canvas_custom_size_valid(size.width, size.height)) {
		show_alert(
			app, _("Invalid Canvas size"),
			_("Use 64 to 640 pixels per side, up to 230,400 pixels total."));
		return;
	}
	const struct fplinux_ui_program_settings_change change = {
		.action = FPLINUX_UI_PROGRAM_SETTING_SET,
		.program = app->size_form_program,
		.field = SETTING_SIZE,
		.choice = SIZE_CHOICE_COUNT,
	};

	app->size_form = NULL;
	fplinux_ui_pop(app->ui);
	save_setting(app, &change, &size);
}

static void
change_setting(void *context,
	       const struct fplinux_ui_program_settings_change *change)
{
	struct pm_app *app = context;

	if (change->action == FPLINUX_UI_PROGRAM_SETTING_SET &&
	    change->field == SETTING_SIZE &&
	    change->choice == SIZE_CHOICE_COUNT)
		open_custom_size(app, change->program);
	else
		save_setting(app, change, NULL);
}

static void open_settings(struct pm_app *app,
			  enum fplinux_ui_program_settings_scope scope,
			  const char *program_title,
			  struct fplinux_pm_display_size original_display_size)
{
	static const struct fplinux_ui_program_settings_ops ops = {
		.fields = settings_fields,
		.field_count =
			sizeof(settings_fields) / sizeof(settings_fields[0]),
		.prefs = settings_prefs,
		.read = read_setting,
		.change = change_setting,
		.unsaved = settings_unsaved,
		.closed = settings_closed,
	};

	app->settings_display_size = original_display_size;
	app->editor = fplinux_ui_program_settings_open(app->ui, &ops, app,
						       scope, program_title);
	if (!app->editor)
		settings_closed(app);
}

static void open_game_settings(struct pm_app *app, const char *path)
{
	struct fplinux_pm_suite suite = { 0 };
	struct fplinux_pm_display_size original_display_size;
	char key[FPLINUX_PM_STORE_KEY_SIZE];
	enum fplinux_pm_jar_status status;
	int fd, error;

	status = fplinux_pm_suite_open(path, &suite, &fd);
	if (status != FPLINUX_PM_JAR_OK) {
		show_jar_problem(app, status);
		return;
	}
	error = check_suite_classes(&suite);
	original_display_size = suite.original_display_size;
	if (!error && !fplinux_pm_store_key(&suite, suite.jar_path, key))
		error = errno;
	fplinux_pm_suite_cleanup(&suite);
	close(fd);
	if (error == ENOEXEC) {
		show_jar_problem(app, FPLINUX_PM_JAR_FORMAT);
		return;
	}
	if (!error && (!app->program_prefs || strcmp(key, app->program_key))) {
		app->profile_prefs =
			fplinux_ui_program_prefs_open(FPLINUX_PM_APP_ID, key);
		if (!app->profile_prefs)
			error = errno ? errno : EIO;
	}
	if (error) {
		show_alert(app, _("Game settings"), strerror(error));
		return;
	}
	open_settings(app, FPLINUX_UI_PROGRAM_SETTINGS_THIS, _("Game settings"),
		      original_display_size);
}

static void leave_home(struct pm_app *app)
{
	if (!app->home)
		return;
	close_settings(app);
	fplinux_ui_pop_to(app->ui, app->home);
	fplinux_ui_pop(app->ui);
	app->home = NULL;
	app->recent_screen = NULL;
	app->picker_action = PICKER_NONE;
	app->guest_active = true;
	fplinux_ui_set_fullscreen(app->ui, app->guest_fullscreen);
	if (app->resize)
		app->resize(app->resize_context);
	sync_visibility(app);
}

static void home_command(struct fplinux_ui *ui,
			 struct fplinux_ui_screen *screen, int command_id,
			 void *context)
{
	struct pm_app *app = context;
	bool guest = app->lifecycle.phase != FPLINUX_PM_PHASE_PICKING &&
		     app->lifecycle.phase != FPLINUX_PM_PHASE_EXITED;

	if (screen == app->home) {
		if (!home_is_current(app))
			return;
		app->picker_action = PICKER_NONE;
		if (command_id == FPLINUX_UI_SELECT_COMMAND) {
			size_t row = fplinux_ui_list_get_focused(screen);

			if (guest && row == 0) {
				leave_home(app);
				return;
			}
			if (guest && row != SIZE_MAX)
				--row;
			if (row == 0)
				open_picker(app, PICKER_OPEN);
			else if (row == 1)
				show_recent(app);
			else if (row == 2)
				open_settings(
					app,
					guest ? FPLINUX_UI_PROGRAM_SETTINGS_CHOOSE_SCOPE :
						FPLINUX_UI_PROGRAM_SETTINGS_ALL,
					NULL, app->suite.original_display_size);
			else if (row == 3)
				open_picker(app, PICKER_CONFIGURE);
		} else if (command_id == COMMAND_BACK) {
			if (guest)
				leave_home(app);
			else
				fplinux_ui_back(ui);
		}
		return;
	}
	if (screen == app->size_form) {
		if (command_id == COMMAND_SAVE_SIZE)
			save_custom_size(app);
		else if (command_id == COMMAND_BACK) {
			app->size_form = NULL;
			fplinux_ui_pop(ui);
		}
		return;
	}
	if (screen != app->recent_screen)
		return;
	if (command_id == FPLINUX_UI_SELECT_COMMAND) {
		size_t row = fplinux_ui_list_get_focused(screen);

		if (row < app->recent.count) {
			char *path = strdup(app->recent.items[row].path);

			if (path) {
				open_path(app, path, PM_DOCUMENT_RECENT);
				free(path);
			}
		}
	} else if (command_id == COMMAND_GAME_SETTINGS) {
		size_t row = fplinux_ui_list_get_focused(screen);

		if (row < app->recent.count)
			open_game_settings(app, app->recent.items[row].path);
	} else if (command_id == COMMAND_REMOVE) {
		size_t row = fplinux_ui_list_get_focused(screen);

		if (fplinux_ui_recent_remove(&app->recent, row)) {
			fplinux_ui_list_delete(screen, row);
			if (!app->recent.count) {
				fplinux_ui_screen_remove_command(
					screen, COMMAND_REMOVE);
				fplinux_ui_screen_remove_command(
					screen, COMMAND_GAME_SETTINGS);
			}
			bool stored = fplinux_ui_recent_store(&app->recent,
							      app->prefs);

			save_preferences(app, app->prefs, stored ? 0 : errno,
					 false);
		}
	} else if (command_id == COMMAND_BACK) {
		app->recent_screen = NULL;
		fplinux_ui_pop(ui);
	}
}

static void append_home_row(struct pm_app *app,
			    struct fplinux_ui_screen *screen, const char *label,
			    const char *glyph)
{
	size_t row = fplinux_ui_list_append(screen, label, NULL);

	if (row != SIZE_MAX)
		fplinux_ui_list_set_icon(screen, row,
					 fplinux_ui_glyph(app->ui, glyph,
							  FPLINUX_UI_GLYPH_ROW),
					 FPLINUX_UI_LIST_ICON_IMAGE);
}

static void show_home(struct pm_app *app)
{
	bool guest = app->lifecycle.phase != FPLINUX_PM_PHASE_PICKING &&
		     app->lifecycle.phase != FPLINUX_PM_PHASE_EXITED;
	struct fplinux_ui_screen *screen;

	if (app->home)
		return;
	screen = fplinux_ui_list_new(app->ui, "phoneME",
				     FPLINUX_UI_LIST_IMPLICIT);
	if (!screen)
		return;
	if (guest) {
		append_home_row(app, screen, _("Continue"), "play");
		if (app->midlet)
			set_midlet_icon(app, screen, 0, app->midlet->icon);
	}
	append_home_row(app, screen, _("Open"), "folder");
	append_home_row(app, screen, _("Recent"), "history");
	append_home_row(app, screen, _("Settings"), "settings");
	append_home_row(app, screen, _("Configure JAR/JAD"), "settings");
	if (has_preferences_error(app, false) ||
	    has_preferences_error(app, true))
		fplinux_ui_screen_set_header_status(screen, _("Unsaved"), NULL);
	fplinux_ui_screen_add_command(screen, &back_command);
	fplinux_ui_screen_set_listener(screen, home_command, NULL, app);
	app->home = screen;
	fplinux_pm_keys_cancel();
	app->guest_active = false;
	sync_visibility(app);
	if (guest) {
		fplinux_ui_set_fullscreen(app->ui, false);
		fplinux_ui_push(app->ui, screen);
	} else {
		fplinux_ui_replace(app->ui, screen);
	}
	if (!app->storage_request && !app->picker)
		app->storage_request = fplinux_ui_storage_request(
			app->ui, FPLINUX_VOLUME_REFRESH, 0);
}

/* Events */

static void sync_visibility(struct pm_app *app)
{
	bool bcc_visible =
		app->guest_active && fplinux_ui_is_visible(app->ui) &&
		fplinux_ui_lifecycle(app->ui) == FPLINUX_UI_FOREGROUND;
	struct fplinux_pm_visibility visibility =
		fplinux_pm_lifecycle_visibility(&app->lifecycle, bcc_visible,
						fplinux_ui_now_ms());

	fplinux_pm_device_visibility(app->lifecycle.visible);
	fplinux_pm_bcc_ui_set_visible(bcc_visible && app->lifecycle.visible);
	if (visibility.notify_vm) {
		fplinux_pm_vm_set_visible(app->lifecycle.visible);
		if (app->lifecycle.visible && !app->storage_request)
			app->storage_request = fplinux_ui_storage_request(
				app->ui, FPLINUX_VOLUME_REFRESH, 0);
	}
	if (!app->replacement_id)
		apply(app, visibility.schedule, false);
	if (app->lifecycle.visible && app->loaded)
		set_busy(app, NULL);
}

static void handle_event(struct fplinux_ui *ui,
			 const struct fplinux_ui_event *event, void *context)
{
	struct pm_app *app = context;
	(void)ui;
	switch (event->type) {
	case FPLINUX_UI_EVENT_VISIBILITY:
	case FPLINUX_UI_EVENT_LIFECYCLE:
		sync_visibility(app);
		break;
	case FPLINUX_UI_EVENT_CLOSE:
		set_busy(app, NULL);
		close_picker(app);
		document_reply(app, FPLINUX_UI_DOCUMENT_CANCELLED, 0);
		if (app->replacement_id)
			reply_replacement(app, FPLINUX_UI_DOCUMENT_CANCELLED);
		close_settings(app);
		close_vm(app);
		break;
	case FPLINUX_UI_EVENT_ACTIVATION:
		if (event->activation == FPLINUX_UI_ACTIVATION_OPEN &&
		    !app->document_id && !app->open_request)
			show_home(app);
		break;
	case FPLINUX_UI_EVENT_DOCUMENT_RESULT:
		if (event->document_result.request_id == app->document_id &&
		    event->document_result.status ==
			    FPLINUX_UI_DOCUMENT_CANCELLED &&
		    app->launch_origin != PM_DOCUMENT_EXTERNAL &&
		    (app->lifecycle.phase == FPLINUX_PM_PHASE_LOADING ||
		     app->lifecycle.phase == FPLINUX_PM_PHASE_STARTING))
			loading_command(ui, NULL, COMMAND_CANCEL, app);
		if (event->document_result.request_id == app->open_request &&
		    event->document_result.status != FPLINUX_UI_DOCUMENT_WAIT) {
			app->open_request = 0;
			app->pending_origin = PM_DOCUMENT_EXTERNAL;
			app->pending_path[0] = '\0';
			if (event->document_result.status ==
			    FPLINUX_UI_DOCUMENT_ERROR)
				show_alert(
					app, _("Open"),
					event->document_result.error ==
							EBADMSG ?
						_("The JAD is invalid or does not match a local JAR.") :
						strerror(event->document_result
								 .error));
		}
		break;
	case FPLINUX_UI_EVENT_RESIZE:
		if (app->guest_active && app->resize)
			app->resize(app->resize_context);
		break;
	case FPLINUX_UI_EVENT_INPUT_CANCEL:
		fplinux_pm_keys_cancel();
		break;
	case FPLINUX_UI_EVENT_SESSION:
		fplinux_pm_device_session(event->session);
		break;
	case FPLINUX_UI_EVENT_KEY:
	default:
		break;
	}
}

int main(int argc, char **argv)
{
	struct fplinux_cli cli = {
		.program = "fplinux-phoneme",
		.description = "Run a MIDlet JAR or a local JAD.",
	};
	const char *home;
	int result;

	result = fplinux_cli_parse(&cli, argc, argv);
	if (result != FPLINUX_CLI_READY)
		return result;
	/* MIDlet output reaches the session log line by line. */
	setvbuf(stdout, NULL, _IOLBF, 0);
	app.ui = fplinux_ui_open(FPLINUX_PM_APP_ID, handle_event, &app);
	if (!app.ui) {
		perror("fplinux-phoneme: open UI");
		return EXIT_FAILURE;
	}
	fplinux_pm_bcc_ui_open(app.ui);
	fplinux_pm_bcc_ui_set_wake(vm_wakeup, &app);
	fplinux_pm_lifecycle_init(&app.lifecycle, false);
	fplinux_ui_set_document_handler(app.ui, open_document, &app);
	fplinux_ui_set_storage_handler(app.ui, storage_result, &app);
	app.prefs = fplinux_ui_prefs_open(FPLINUX_PM_APP_ID);
	if (!app.prefs || !fplinux_ui_recent_load(&app.recent, app.prefs))
		app.prefs_read_error = errno;
	load_display_preferences(&app);
	home = getenv("HOME");
	if (!home || home[0] != '/' ||
	    snprintf(app.home_path, sizeof(app.home_path), "%s/Files", home) >=
		    (int)sizeof(app.home_path)) {
		result = -1;
		goto cleanup;
	}
	show_home(&app);
	result = fplinux_ui_run(app.ui);
cleanup:
	if (app.tick)
		lv_timer_delete(app.tick);
	app.tick = NULL;
	close_picker(&app);
	close_settings(&app);
	fplinux_pm_bcc_ui_close();
	fplinux_ui_close(app.ui);
	app.ui = NULL;
	free(app.storage);
	fplinux_ui_prefs_close(app.program_prefs);
	fplinux_ui_prefs_close(app.prefs);
	fplinux_ui_recent_cleanup(&app.recent);
	if (app.jar_directory >= 0)
		close(app.jar_directory);
	fplinux_pm_suite_cleanup(&app.suite);
	return result < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
