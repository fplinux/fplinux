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

#include <errno.h>
#include <fplinux/fplinux-ui-screen.h>
#include <fplinux/fplinux-ui-session.h>
#include <fplinux/fplinux-ui-file-picker.h>
#include <fplinux/fplinux-ui-prefs.h>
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
	COMMAND_RESET,
	COMMAND_GAME_SETTINGS,
	COMMAND_RETRY_SAVE,
	COMMAND_SAVE_SIZE,
};

enum picker_action { PICKER_NONE, PICKER_OPEN, PICKER_CONFIGURE };

enum {
	SETTING_SIZE = 2,
	SETTING_VM_MODE,
	SETTING_HEAP_SIZE,
	SETTING_NUMERIC_KEYS,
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

static const struct {
	unsigned int fps;
	const char *label;
} tempo_choices[] = {
	{ 0, N_("Off") },
	{ 30, "30" },
	{ 60, "60" },
};
#define TEMPO_CHOICE_COUNT (sizeof(tempo_choices) / sizeof(tempo_choices[0]))

struct pm_canvas_size {
	unsigned int preset;
	int width, height;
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
	struct fplinux_ui_screen *home, *recent_screen, *settings_screen;
	struct fplinux_ui_screen *settings_scope, *settings_choice, *size_form;
	size_t width_item, height_item;
	struct fplinux_ui_prefs *prefs, *program_prefs;
	struct fplinux_ui_prefs *profile_prefs;
	char program_key[FPLINUX_PM_STORE_KEY_SIZE];
	struct pm_vm_edit vm_edit;
	struct fplinux_ui_recent recent;
	struct fplinux_ui_view_settings defaults, settings;
	size_t setting_row;
	struct pm_canvas_size run_size;
	bool run_numeric_keys;
	bool program_settings, external_settings;
	bool guest_active;
	bool guest_fullscreen;
	uint32_t open_request;
	uint32_t storage_request;
	bool prefs_error, program_prefs_error, profile_error;
	int prefs_read_error, view_read_error, program_prefs_read_error;
	int profile_view_error;
	fplinux_pm_app_resize_fn resize;
	void *resize_context;
};

static struct pm_app app = { .jar_directory = -1 };

static const struct fplinux_ui_command back_command = {
	.id = COMMAND_BACK,
	.type = FPLINUX_UI_COMMAND_BACK,
};

static void show_home(struct pm_app *app);
static void show_settings(struct pm_app *app, bool program);
static void sync_visibility(struct pm_app *app);
static void show_alert(struct pm_app *app, const char *title, const char *text);
static void settle_vm_edit(struct pm_app *app);
static void close_profile_settings(struct pm_app *app);
static void open_game_settings(struct pm_app *app, const char *path);

static struct fplinux_ui_prefs **settings_target(struct pm_app *app,
						 bool program)
{
	if (!program)
		return &app->prefs;
	return app->profile_prefs ? &app->profile_prefs : &app->program_prefs;
}

static enum pm_vm_mode vm_mode_setting(const struct fplinux_ui_prefs *prefs,
				       bool program)
{
	return fplinux_ui_prefs_get_int_range(
		prefs, "jit", program ? PM_VM_USE_DEFAULT : PM_VM_INTERPRETER,
		PM_VM_INTERPRETER, PM_VM_JIT);
}

static bool jit_enabled(const struct pm_app *app,
			const struct fplinux_ui_prefs *program)
{
	enum pm_vm_mode mode = vm_mode_setting(program, true);

	if (mode == PM_VM_USE_DEFAULT)
		mode = vm_mode_setting(app->prefs, false);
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
	if (app->settings_screen)
		fplinux_ui_screen_set_header_status(
			app->settings_screen,
			(app->profile_prefs ?
				 app->profile_error || app->profile_view_error :
				 has_preferences_error(app,
						       app->program_settings)) ?
				_("Unsaved") :
				NULL,
			NULL);
}

static bool save_preferences(struct pm_app *app, struct fplinux_ui_prefs *prefs,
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
	return !failed;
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
				app.prefs &&
				fplinux_ui_recent_record(
					&app.recent, path,
					app.suite.name[0] ? app.suite.name :
							    NULL) &&
				fplinux_ui_recent_store(&app.recent, app.prefs);

			int error = stored    ? 0 :
				    app.prefs ? errno :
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
	if (app.run_size.preset != SIZE_CHOICE_COUNT)
		return fplinux_pm_canvas_preset(app.run_size.preset, width,
						height);
	*width = app.run_size.width;
	*height = app.run_size.height;
	return true;
}

bool fplinux_pm_app_numeric_keys(void)
{
	return app.run_numeric_keys;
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

static void vm_finished(struct pm_app *app, bool started)
{
	char text[MESSAGE_BYTES];
	int code = fplinux_pm_vm_exit_code();

	set_busy(app, NULL);

	if (app->tick) {
		lv_timer_delete(app->tick);
		app->tick = NULL;
	}
	fprintf(stderr, "fplinux-phoneme: VM exited with status %d\n", code);
	if (started && !code) {
		document_reply(app, FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
		fplinux_ui_back_after_document(app->ui);
		return;
	}
	document_reply(app, FPLINUX_UI_DOCUMENT_ERROR, EIO);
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
	long long preset = fplinux_ui_prefs_get_int_range(
		prefs, "canvas-size", -1, 0, SIZE_CHOICE_COUNT - 1);
	const char *text;
	char *end;
	int width, height;

	if (preset >= 0)
		return (struct pm_canvas_size){ .preset = preset };
	text = fplinux_ui_prefs_get(prefs, "canvas-size", NULL);
	if (parse_dimension(text, &end, &width) && *end == 'x' &&
	    parse_dimension(end + 1, &end, &height) && !*end &&
	    fplinux_pm_canvas_custom_size_valid(width, height))
		return (struct pm_canvas_size){ SIZE_CHOICE_COUNT, width,
						height };
	return fallback;
}

static size_t tempo_setting(const struct fplinux_ui_prefs *prefs)
{
	long long fps = fplinux_ui_prefs_get_int(prefs, "canvas-tempo", 0);

	for (size_t i = 1; i < TEMPO_CHOICE_COUNT; ++i)
		if (tempo_choices[i].fps == fps)
			return i;
	return 0;
}

static void load_display_preferences(struct pm_app *app)
{
	app->defaults = fplinux_ui_view_settings_defaults();
	if (app->prefs)
		app->view_read_error =
			fplinux_ui_view_settings_load(
				&app->defaults, app->prefs, &app->defaults) ?
				0 :
				errno;
	app->settings = app->defaults;
	if (app->program_prefs)
		app->program_prefs_read_error =
			fplinux_ui_view_settings_load(&app->settings,
						      app->program_prefs,
						      &app->defaults) ?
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

static void start_vm(struct pm_app *app)
{
	struct fplinux_pm_vm_config config = {
		.jar_path = app->suite.jar_path,
		.descriptor = app->suite.descriptor,
		.descriptor_size = app->suite.descriptor_size,
		.midlet_class = app->midlet->class_name,
		.heap_kib = effective_heap_kib(app, app->program_prefs),
		.enable_jit = jit_enabled(app, app->program_prefs),
		.canvas_fps =
			tempo_choices[tempo_setting(app->program_prefs)].fps,
		.storage_dir = app->storage,
		.wakeup = vm_wakeup,
		.wakeup_context = app,
	};
	bool started;

	fprintf(stderr, "fplinux-phoneme: starting %s from %s\n",
		config.midlet_class, config.jar_path);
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
	while (fplinux_ui_pop(app->ui))
		;
	app->home = NULL;
	app->recent_screen = NULL;
	app->settings_scope = app->settings_screen = app->settings_choice =
		NULL;
	app->size_form = NULL;
	app->guest_active = true;
	fplinux_ui_replace(app->ui, suite);
	loading = fplinux_ui_alert_new(app->ui, FPLINUX_UI_ALERT_INFO,
				       _("Starting"), midlet->name, 0);
	if (loading) {
		/* The manager owns the delayed spinner; this is its underlying screen. */
		fplinux_ui_screen_add_command(loading, &cancel);
		fplinux_ui_screen_set_listener(loading, leave_command, NULL,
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
		struct pm_canvas_size default_size = canvas_setting(
			app->prefs, (struct pm_canvas_size){ 0 });

		app->run_size =
			canvas_setting(app->program_prefs, default_size);
		app->run_numeric_keys = fplinux_ui_prefs_get_bool(
			app->program_prefs, "numeric-keys", false);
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
		fplinux_ui_go_back(ui);
		document_reply(app, FPLINUX_UI_DOCUMENT_CANCELLED, 0);
		fplinux_pm_suite_cleanup(&app->suite);
		if (app->jar_directory >= 0)
			close(app->jar_directory);
		app->jar_directory = -1;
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

	if (!request->path || request->path[0] != '/')
		return result;
	length = strlen(request->path);
	if (length >= sizeof(app->document_path)) {
		result.error = ENAMETOOLONG;
		return result;
	}
	status = fplinux_pm_suite_open(request->path, &suite, &descriptor);
	if (status != FPLINUX_PM_JAR_OK) {
		result.error = jar_error(status);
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
	settle_vm_edit(app);
	close_profile_settings(app);
	while (fplinux_ui_pop(ui))
		;
	app->home = NULL;
	app->recent_screen = NULL;
	app->settings_scope = app->settings_screen = app->settings_choice =
		NULL;
	app->size_form = NULL;
	app->picker_action = PICKER_NONE;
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

static void open_path(struct pm_app *app, const char *path)
{
	if (app->open_request)
		return;
	app->open_request = fplinux_ui_open_file(app->ui, path);
	if (!app->open_request)
		show_alert(app, _("Open"), strerror(errno));
}

static void picker_result(struct fplinux_ui_file_picker *picker,
			  enum fplinux_ui_file_picker_status status,
			  const char *path, int error, void *context)
{
	struct pm_app *app = context;
	char *selected = path ? strdup(path) : NULL;
	enum picker_action action = app->picker_action;
	const char *title =
		action == PICKER_CONFIGURE ? _("Configure JAR/JAD") : _("Open");

	app->picker = NULL;
	app->picker_action = PICKER_NONE;
	fplinux_ui_file_picker_close(picker);
	if (status == FPLINUX_UI_FILE_PICKER_SELECTED) {
		if (!selected)
			show_alert(app, title, _("Not enough memory."));
		else if (action == PICKER_CONFIGURE)
			open_game_settings(app, selected);
		else
			open_path(app, selected);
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

	if (app->picker)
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
		if (app->picker_action != PICKER_NONE && app->home)
			open_picker(app, app->picker_action);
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

static const char *size_label(unsigned int size)
{
	return size == SIZE_CHOICE_COUNT ? _("Custom") : _(size_labels[size]);
}

static const char *vm_mode_label(enum pm_vm_mode mode)
{
	if (mode == PM_VM_USE_DEFAULT)
		return _("Use default");
	return mode == PM_VM_JIT ? _("JIT (experimental)") : _("Interpreter");
}

static const char *jit_status(enum pm_vm_mode mode)
{
	if (mode == PM_VM_USE_DEFAULT)
		return _("Use default");
	return mode == PM_VM_JIT ? _("On") : _("Off");
}

static bool store_vm_mode(struct fplinux_ui_prefs *prefs, bool program,
			  size_t selected)
{
	if (program && selected == 0)
		return fplinux_ui_prefs_remove(prefs, "jit");
	return fplinux_ui_prefs_set_bool(prefs, "jit", selected - program);
}

static struct fplinux_ui_screen *
vm_mode_choice_new(struct pm_app *app, const struct fplinux_ui_prefs *prefs,
		   bool program)
{
	enum pm_vm_mode first = program ? PM_VM_USE_DEFAULT : PM_VM_INTERPRETER;
	size_t selected = vm_mode_setting(prefs, program) - first;
	struct fplinux_ui_screen *list = fplinux_ui_list_new(
		app->ui, _("VM mode"), FPLINUX_UI_LIST_EXCLUSIVE);

	if (!list)
		return NULL;
	for (enum pm_vm_mode mode = first; mode <= PM_VM_JIT; ++mode)
		fplinux_ui_list_append(list, vm_mode_label(mode), NULL);
	fplinux_ui_list_set_selected(list, selected, true);
	fplinux_ui_list_set_focused(list, selected);
	return list;
}

static const char *heap_status(const struct fplinux_ui_prefs *prefs,
			       bool program)
{
	size_t choice = heap_setting(prefs);

	if (!program && choice == 0)
		choice = heap_choice_for_mib(default_heap_kib() / 1024U);
	return _(heap_choices[choice].label);
}

static bool store_heap_choice(struct fplinux_ui_prefs *prefs, size_t selected)
{
	if (selected == 0)
		return fplinux_ui_prefs_remove(prefs, "heap");
	return fplinux_ui_prefs_set_int(prefs, "heap",
					heap_choices[selected].mib);
}

static struct fplinux_ui_screen *
heap_choice_new(struct pm_app *app, const struct fplinux_ui_prefs *prefs)
{
	struct fplinux_ui_screen *list = fplinux_ui_list_new(
		app->ui, _("Java memory"), FPLINUX_UI_LIST_EXCLUSIVE);
	size_t selected = heap_setting(prefs);

	if (!list)
		return NULL;
	for (size_t i = 0; i < HEAP_CHOICE_COUNT; ++i)
		fplinux_ui_list_append(list, _(heap_choices[i].label), NULL);
	fplinux_ui_list_set_selected(list, selected, true);
	fplinux_ui_list_set_focused(list, selected);
	return list;
}

static void close_profile_settings(struct pm_app *app)
{
	fplinux_ui_prefs_close(app->profile_prefs);
	app->profile_prefs = NULL;
	app->profile_error = false;
	app->profile_view_error = 0;
	app->external_settings = false;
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
	if (app->settings_screen)
		show_settings(app, app->program_settings);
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
		if (app->settings_screen)
			show_settings(app, app->program_settings);
		if (jit_before != jit_enabled(app, app->program_prefs))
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

static void save_vm_mode(struct pm_app *app, struct fplinux_ui_prefs **target,
			 bool program, size_t selected)
{
	struct fplinux_ui_prefs *candidate = NULL;
	int error;

	if (*target) {
		candidate = fplinux_ui_prefs_copy(*target);
		if (candidate && store_vm_mode(candidate, program, selected)) {
			app->vm_edit.target = target;
			app->vm_edit.candidate = candidate;
			write_vm_edit(app);
			return;
		}
		error = errno;
	} else {
		error = program ? app->program_prefs_read_error :
				  app->prefs_read_error;
	}
	fplinux_ui_prefs_close(candidate);
	show_alert(app, _("Cannot save"), strerror(error ? error : EIO));
}

static void open_game_settings(struct pm_app *app, const char *path)
{
	struct fplinux_pm_suite suite = { 0 };
	char key[FPLINUX_PM_STORE_KEY_SIZE];
	enum fplinux_pm_jar_status status;
	int fd, error;

	status = fplinux_pm_suite_open(path, &suite, &fd);
	if (status != FPLINUX_PM_JAR_OK) {
		show_jar_problem(app, status);
		return;
	}
	error = check_suite_classes(&suite);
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
			error = errno;
	}
	if (error) {
		show_alert(app, _("Game settings"), strerror(error));
		return;
	}
	app->external_settings = true;
	show_settings(app, true);
	if (!app->settings_screen)
		close_profile_settings(app);
}

static void show_settings(struct pm_app *app, bool program)
{
	const struct fplinux_ui_prefs *prefs = *settings_target(app, program);
	struct pm_canvas_size default_size =
		canvas_setting(app->prefs, (struct pm_canvas_size){ 0 });
	struct pm_canvas_size size =
		program ? canvas_setting(prefs, default_size) : default_size;
	struct fplinux_ui_view_settings shown = program ? app->settings :
							  app->defaults;
	const char *title = app->external_settings ? _("Game settings") :
			    program		   ? _("This program") :
			    app->settings_scope	   ? _("All programs") :
						     _("Settings");
	struct fplinux_ui_screen *screen;
	bool replacing = app->settings_screen != NULL;
	char dimensions[32];
	const char *size_description = size_label(size.preset);
	size_t row;

	if (app->profile_prefs)
		app->profile_view_error =
			fplinux_ui_view_settings_load(&shown, prefs,
						      &app->defaults) ?
				0 :
				errno;
	screen = fplinux_ui_view_settings_list_new(app->ui, title, &shown);
	if (!screen)
		return;
	if (size.preset == SIZE_CHOICE_COUNT) {
		snprintf(dimensions, sizeof(dimensions), "%dx%d", size.width,
			 size.height);
		size_description = dimensions;
	}
	row = fplinux_ui_list_append(screen, _("Size"), NULL);
	fplinux_ui_list_set_icon(screen, row,
				 fplinux_ui_glyph(app->ui, "display",
						  FPLINUX_UI_GLYPH_ROW),
				 FPLINUX_UI_LIST_ICON_IMAGE);
	fplinux_ui_list_set_trailing_value(screen, row, size_description);
	row = fplinux_ui_list_append(screen, "JIT", NULL);
	fplinux_ui_list_set_icon(screen, row,
				 fplinux_ui_glyph(app->ui, "settings",
						  FPLINUX_UI_GLYPH_ROW),
				 FPLINUX_UI_LIST_ICON_IMAGE);
	fplinux_ui_list_set_trailing_value(
		screen, row, jit_status(vm_mode_setting(prefs, program)));
	row = fplinux_ui_list_append(screen, _("Java memory"), NULL);
	fplinux_ui_list_set_icon(screen, row,
				 fplinux_ui_glyph(app->ui, "settings",
						  FPLINUX_UI_GLYPH_ROW),
				 FPLINUX_UI_LIST_ICON_IMAGE);
	fplinux_ui_list_set_trailing_value(screen, row,
					   heap_status(prefs, program));
	if (program) {
		row = fplinux_ui_list_append(screen,
					     _("D-pad and OK as digits"), NULL);
		fplinux_ui_list_set_trailing_value(
			screen, row,
			fplinux_ui_prefs_get_bool(prefs, "numeric-keys",
						  false) ?
				_("On") :
				_("Off"));
		row = fplinux_ui_list_append(screen, _("Canvas tempo"), NULL);
		fplinux_ui_list_set_trailing_value(
			screen, row,
			_(tempo_choices[tempo_setting(prefs)].label));
		add_command(app, screen, COMMAND_RESET,
			    FPLINUX_UI_COMMAND_SCREEN, _("Reset"), "refresh");
	}
	fplinux_ui_screen_add_command(screen, &back_command);
	fplinux_ui_screen_set_listener(screen, home_command, NULL, app);
	if (app->profile_prefs ? app->profile_error || app->profile_view_error :
				 has_preferences_error(app, program))
		fplinux_ui_screen_set_header_status(screen, _("Unsaved"), NULL);
	if (replacing)
		fplinux_ui_list_set_focused(screen, app->setting_row);
	app->program_settings = program;
	if (replacing ? fplinux_ui_replace(app->ui, screen) :
			fplinux_ui_push(app->ui, screen))
		app->settings_screen = screen;
}

static void show_settings_scope(struct pm_app *app)
{
	struct fplinux_ui_screen *screen = fplinux_ui_list_new(
		app->ui, _("Settings"), FPLINUX_UI_LIST_IMPLICIT);

	if (!screen)
		return;
	fplinux_ui_list_append(screen, _("This program"), NULL);
	fplinux_ui_list_append(screen, _("All programs"), NULL);
	fplinux_ui_screen_add_command(screen, &back_command);
	fplinux_ui_screen_set_listener(screen, home_command, NULL, app);
	app->settings_scope = screen;
	fplinux_ui_push(app->ui, screen);
}

static bool store_settings(struct pm_app *app, struct fplinux_ui_prefs *prefs,
			   bool reset_all, size_t selected,
			   const char *custom_size)
{
	if (reset_all)
		return fplinux_ui_view_settings_reset(prefs) &&
		       fplinux_ui_prefs_remove(prefs, "canvas-size") &&
		       fplinux_ui_prefs_remove(prefs, "jit") &&
		       fplinux_ui_prefs_remove(prefs, "heap") &&
		       fplinux_ui_prefs_remove(prefs, "numeric-keys") &&
		       fplinux_ui_prefs_remove(prefs, "canvas-tempo");
	if (app->setting_row == SETTING_HEAP_SIZE)
		return store_heap_choice(prefs, selected);
	if (app->setting_row == SETTING_NUMERIC_KEYS)
		return fplinux_ui_prefs_set_bool(prefs, "numeric-keys",
						 selected);
	if (app->setting_row == SETTING_CANVAS_TEMPO)
		return fplinux_ui_prefs_set_int(prefs, "canvas-tempo",
						tempo_choices[selected].fps);
	if (app->setting_row == SETTING_SIZE) {
		if (custom_size)
			return fplinux_ui_prefs_set(prefs, "canvas-size",
						    custom_size);
		if (selected > SIZE_CHOICE_COUNT)
			return fplinux_ui_prefs_remove(prefs, "canvas-size");
		return fplinux_ui_prefs_set_int(prefs, "canvas-size", selected);
	}
	if (selected == 3)
		return fplinux_ui_view_settings_reset_one(prefs,
							  app->setting_row);
	return fplinux_ui_view_settings_store_one(prefs, app->setting_row,
						  selected);
}

static void save_settings(struct pm_app *app, bool reset_all, size_t selected,
			  const char *custom_size)
{
	bool program = app->program_settings;
	struct fplinux_ui_prefs **target = settings_target(app, program);
	bool jit_before = jit_enabled(app, app->program_prefs);
	unsigned int heap_before = effective_heap_kib(app, app->program_prefs);
	int error = 0;

	if (!reset_all && app->setting_row == SETTING_VM_MODE) {
		save_vm_mode(app, target, program, selected);
		return;
	}
	if (*target) {
		struct fplinux_ui_prefs *candidate =
			reset_all ? fplinux_ui_prefs_copy(*target) : *target;

		if (candidate && store_settings(app, candidate, reset_all,
						selected, custom_size)) {
			if (reset_all) {
				fplinux_ui_prefs_close(*target);
				*target = candidate;
			}
			if (target != &app->profile_prefs &&
			    (reset_all || app->setting_row < SETTING_SIZE)) {
				fplinux_pm_keys_cancel(FPLINUX_UI_KEY_PHONE);
				fplinux_pm_keys_cancel(FPLINUX_UI_KEY_KEYBOARD);
				load_display_preferences(app);
				fplinux_pm_canvas_view_changed();
			}
		} else {
			error = errno ? errno : EIO;
			if (reset_all)
				fplinux_ui_prefs_close(candidate);
		}
	} else {
		error = program ? app->program_prefs_read_error :
				  app->prefs_read_error;
	}
	show_settings(app, program);
	if (!save_preferences(app, *target, error, program))
		return;
	if (target == &app->profile_prefs)
		return;
	if (heap_before != effective_heap_kib(app, app->program_prefs))
		show_restart_notice(
			app,
			_("The change takes effect when the program starts again."));
	else if (jit_before != jit_enabled(app, app->program_prefs))
		show_restart_notice(
			app,
			_("The VM mode takes effect when the program starts again."));
	else if (!reset_all && app->setting_row >= SETTING_NUMERIC_KEYS)
		show_restart_notice(
			app,
			_("The change takes effect when the program starts again."));
}

static void open_custom_size(struct pm_app *app)
{
	const struct fplinux_ui_prefs *prefs =
		*settings_target(app, app->program_settings);
	struct pm_canvas_size size =
		canvas_setting(app->prefs, (struct pm_canvas_size){ 0 });
	struct fplinux_ui_screen *form =
		fplinux_ui_form_new(app->ui, _("Custom size"));
	char width[16], height[16];

	if (!form)
		return;
	size = canvas_setting(prefs, size);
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
	int width, height;
	char value[32];

	if (!read_size_field(app->size_form, app->width_item, &width) ||
	    !read_size_field(app->size_form, app->height_item, &height) ||
	    !fplinux_pm_canvas_custom_size_valid(width, height)) {
		show_alert(
			app, _("Invalid Canvas size"),
			_("Use 64 to 640 pixels per side, up to 230,400 pixels total."));
		return;
	}
	snprintf(value, sizeof(value), "%dx%d", width, height);
	app->size_form = NULL;
	fplinux_ui_pop(app->ui);
	save_settings(app, false, SIZE_CHOICE_COUNT, value);
}

static void settings_changed(struct fplinux_ui *ui,
			     struct fplinux_ui_screen *list, size_t selected,
			     void *context)
{
	struct pm_app *app = context;
	size_t choices = 3;

	if (app->setting_row == SETTING_SIZE)
		choices = SIZE_CHOICE_COUNT + 1 + app->program_settings;
	else if (app->setting_row == SETTING_VM_MODE && !app->program_settings)
		choices = 2;
	else if (app->setting_row == SETTING_HEAP_SIZE)
		choices = HEAP_CHOICE_COUNT;
	else if (app->setting_row == SETTING_NUMERIC_KEYS)
		choices = 2;
	else if (app->setting_row == SETTING_CANVAS_TEMPO)
		choices = TEMPO_CHOICE_COUNT;
	else if (app->setting_row < SETTING_SIZE && app->program_settings)
		++choices;
	if (list != app->settings_choice || selected >= choices)
		return;
	app->settings_choice = NULL;
	fplinux_ui_pop(ui);
	if (app->setting_row == SETTING_SIZE && selected == SIZE_CHOICE_COUNT)
		open_custom_size(app);
	else
		save_settings(app, false, selected, NULL);
}

static void open_settings_choice(struct pm_app *app)
{
	const struct fplinux_ui_prefs *prefs =
		*settings_target(app, app->program_settings);
	struct fplinux_ui_view_settings shown =
		app->program_settings ? app->settings : app->defaults;
	struct fplinux_ui_screen *list;

	app->setting_row = fplinux_ui_list_get_focused(app->settings_screen);
	if (app->setting_row < SETTING_SIZE) {
		if (app->profile_prefs)
			fplinux_ui_view_settings_load(&shown, prefs,
						      &app->defaults);
		list = fplinux_ui_view_settings_choice_new(
			app->ui, app->setting_row, &shown);
	} else if (app->setting_row == SETTING_SIZE) {
		struct pm_canvas_size size = canvas_setting(
			app->prefs, (struct pm_canvas_size){ 0 });

		size = canvas_setting(prefs, size);
		list = fplinux_ui_list_new(app->ui, _("Size"),
					   FPLINUX_UI_LIST_EXCLUSIVE);
		if (list) {
			for (unsigned int i = 0; i <= SIZE_CHOICE_COUNT; ++i)
				fplinux_ui_list_append(list, size_label(i),
						       NULL);
			fplinux_ui_list_set_selected(list, size.preset, true);
			fplinux_ui_list_set_focused(list, size.preset);
		}
	} else if (app->setting_row == SETTING_VM_MODE)
		list = vm_mode_choice_new(app, prefs, app->program_settings);
	else if (app->setting_row == SETTING_HEAP_SIZE)
		list = heap_choice_new(app, prefs);
	else if (app->setting_row == SETTING_NUMERIC_KEYS) {
		bool selected =
			fplinux_ui_prefs_get_bool(prefs, "numeric-keys", false);

		list = fplinux_ui_list_new(app->ui, _("D-pad and OK as digits"),
					   FPLINUX_UI_LIST_EXCLUSIVE);
		if (list) {
			fplinux_ui_list_append(list, _("Off"), NULL);
			fplinux_ui_list_append(list, _("On"), NULL);
			fplinux_ui_list_set_selected(list, selected, true);
			fplinux_ui_list_set_focused(list, selected);
		}
	} else if (app->setting_row == SETTING_CANVAS_TEMPO) {
		size_t selected = tempo_setting(prefs);

		list = fplinux_ui_list_new(app->ui, _("Canvas tempo"),
					   FPLINUX_UI_LIST_EXCLUSIVE);
		if (list) {
			for (size_t i = 0; i < TEMPO_CHOICE_COUNT; ++i)
				fplinux_ui_list_append(
					list, _(tempo_choices[i].label), NULL);
			fplinux_ui_list_set_selected(list, selected, true);
			fplinux_ui_list_set_focused(list, selected);
		}
	} else
		return;
	if (!list)
		return;
	if (app->program_settings && app->setting_row <= SETTING_SIZE)
		fplinux_ui_list_append(list, _("Use default"), NULL);
	fplinux_ui_screen_add_command(list, &back_command);
	fplinux_ui_screen_set_listener(list, home_command, settings_changed,
				       app);
	if (fplinux_ui_push(app->ui, list))
		app->settings_choice = list;
}

static void leave_home(struct pm_app *app)
{
	if (!app->home)
		return;
	fplinux_ui_pop_to(app->ui, app->home);
	fplinux_ui_pop(app->ui);
	settle_vm_edit(app);
	close_profile_settings(app);
	app->home = NULL;
	app->recent_screen = NULL;
	app->settings_scope = app->settings_screen = app->settings_choice =
		NULL;
	app->size_form = NULL;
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
			else if (row == 2) {
				if (guest)
					show_settings_scope(app);
				else
					show_settings(app, false);
			} else if (row == 3)
				open_picker(app, PICKER_CONFIGURE);
		} else if (command_id == COMMAND_BACK) {
			if (guest)
				leave_home(app);
			else
				fplinux_ui_back(ui);
		}
		return;
	}
	if (screen == app->settings_scope) {
		if (command_id == FPLINUX_UI_SELECT_COMMAND)
			show_settings(app,
				      fplinux_ui_list_get_focused(screen) == 0);
		else if (command_id == COMMAND_BACK) {
			app->settings_scope = NULL;
			fplinux_ui_pop(ui);
		}
		return;
	}
	if (screen == app->settings_choice) {
		if (command_id == COMMAND_BACK) {
			app->settings_choice = NULL;
			fplinux_ui_pop(ui);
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
	if (screen == app->settings_screen) {
		if (command_id == FPLINUX_UI_SELECT_COMMAND)
			open_settings_choice(app);
		else if (command_id == COMMAND_RESET && app->program_settings)
			save_settings(app, true, 0, NULL);
		else if (command_id == COMMAND_BACK) {
			app->settings_screen = NULL;
			close_profile_settings(app);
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

			app->recent_screen = NULL;
			fplinux_ui_pop(ui);
			if (path) {
				open_path(app, path);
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
	fplinux_pm_keys_cancel(FPLINUX_UI_KEY_PHONE);
	fplinux_pm_keys_cancel(FPLINUX_UI_KEY_KEYBOARD);
	app->guest_active = false;
	sync_visibility(app);
	if (guest)
		fplinux_ui_set_fullscreen(app->ui, false);
	fplinux_ui_push(app->ui, screen);
	if (!app->storage_request && !app->picker)
		app->storage_request = fplinux_ui_storage_request(
			app->ui, FPLINUX_VOLUME_REFRESH, 0);
}

/* Events */

static void sync_visibility(struct pm_app *app)
{
	struct fplinux_pm_visibility visibility =
		fplinux_pm_lifecycle_visibility(
			&app->lifecycle,
			app->guest_active && fplinux_ui_is_visible(app->ui) &&
				fplinux_ui_lifecycle(app->ui) ==
					FPLINUX_UI_FOREGROUND,
			fplinux_ui_now_ms());

	fplinux_pm_device_visibility(app->lifecycle.visible);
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
		app->picker_action = PICKER_NONE;
		if (app->picker) {
			fplinux_ui_file_picker_close(app->picker);
			app->picker = NULL;
		}
		document_reply(app, FPLINUX_UI_DOCUMENT_CANCELLED, 0);
		if (app->replacement_id)
			reply_replacement(app, FPLINUX_UI_DOCUMENT_CANCELLED);
		close_vm(app);
		break;
	case FPLINUX_UI_EVENT_ACTIVATION:
		if (event->activation == FPLINUX_UI_ACTIVATION_OPEN &&
		    !app->document_id && !app->open_request)
			show_home(app);
		break;
	case FPLINUX_UI_EVENT_DOCUMENT_RESULT:
		if (event->document_result.request_id == app->open_request &&
		    event->document_result.status != FPLINUX_UI_DOCUMENT_WAIT) {
			app->open_request = 0;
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
		fplinux_pm_keys_cancel(event->key.source);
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
	fplinux_ui_close(app.ui);
	app.ui = NULL;
	free(app.storage);
	fplinux_ui_prefs_close(app.vm_edit.candidate);
	close_profile_settings(&app);
	fplinux_ui_prefs_close(app.program_prefs);
	fplinux_ui_prefs_close(app.prefs);
	fplinux_ui_recent_cleanup(&app.recent);
	if (app.jar_directory >= 0)
		close(app.jar_directory);
	fplinux_pm_suite_cleanup(&app.suite);
	return result < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
