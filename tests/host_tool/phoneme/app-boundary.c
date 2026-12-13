/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <kni.h>
#include <midpEvents.h>
#include <fplinux/fplinux-ui-screen.h>
#include <fplinux/fplinux-ui-session.h>
#include <fplinux/fplinux-ui-file-picker.h>
#include <fplinux/fplinux-ui-prefs.h>
#include <fplinux/fplinux-volumes.h>
#include <linux/magic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>

#include "fplinux-pm-app.h"
#include "fplinux-pm-bcc.h"
#include "fplinux-pm-bcc-ui.h"
#include "fplinux-pm-bluetooth-notice.h"
#include "fplinux-pm-vm.h"

struct fplinux_ui {
	fplinux_ui_event_cb event;
	fplinux_ui_document_cb document;
	fplinux_ui_close_cb close;
	void *context;
	void *document_context;
	void *close_context;
	bool visible;
	enum fplinux_ui_lifecycle lifecycle;
};

struct fplinux_ui_screen {
	bool alert;
	bool exclusive;
	char title[256];
	char text[512];
	char status[128];
	char rows[16][128];
	char details[16][128];
	bool icons[16];
	bool selected[16];
	size_t row_count;
	size_t focused;
	struct fplinux_ui_command commands[4];
	size_t command_count;
	fplinux_ui_command_cb command;
	fplinux_ui_change_cb change;
	void *context;
	void *data;
};

struct lv_timer {
	lv_timer_cb_t callback;
	void *context;
	uint32_t period_ms;
	uint32_t last_run_ms;
	bool paused;
};

static struct fplinux_ui runtime = {
	.visible = true,
	.lifecycle = FPLINUX_UI_FOREGROUND,
};
static struct fplinux_ui_screen *stack[16];
static size_t depth;
static lv_timer_t *tick;
static uint32_t timer_clock_ms, vm_work_ms;
static int vm_delay_ms = FPLINUX_PM_VM_SLICE_IDLE;
static enum fplinux_pm_vm_state vm_state;
static bool vm_exits;
static int vm_exit_status;
static unsigned int starts, destroys, hide_events, show_events, replies;
static unsigned int busy_notifications, quit_requests, back_requests;
static bool busy, fail_file_sync, fail_directory_sync;
static unsigned int directory_syncs;
static unsigned int resize_notifications;
static unsigned int view_changes, key_cancellations;
static int navigation_error;
static struct fplinux_ui_document_result reply;
static char running_jar[4096], running_class[256];
static const char *scenario;
static fplinux_ui_file_picker_cb picker_callback;
static void *picker_context;
static char requested_path[4096];
static uint32_t requested_origin;
static fplinux_ui_storage_cb storage_callback;
static void *storage_context;
static const int system_glyph;
static const struct fplinux_ui_metrics metrics = {
	.screen_width = 128,
	.screen_height = 160,
};

/* The app harness has no BCC dialog or VM authorization requests. */
void fplinux_pm_bluetooth_set_notice(fplinux_pm_bluetooth_notice_fn notice,
				     void *context)
{
	(void)notice;
	(void)context;
}

void fplinux_pm_bcc_ui_open(struct fplinux_ui *ui)
{
	(void)ui;
}

void fplinux_pm_bcc_ui_close(void)
{
}

void fplinux_pm_bcc_ui_set_wake(void (*wake)(void *), void *context)
{
	(void)wake;
	(void)context;
}

void fplinux_pm_bcc_ui_set_visible(bool visible)
{
	(void)visible;
}

bool fplinux_pm_bcc_ui_modal(void)
{
	return false;
}

bool fplinux_pm_bcc_present_next(void)
{
	return false;
}

const struct fplinux_ui_metrics *fplinux_ui_metrics(const struct fplinux_ui *ui)
{
	assert(ui == &runtime);
	return &metrics;
}

int __real_fsync(int fd);

int __wrap_fsync(int fd)
{
	struct stat status;

	assert(fstat(fd, &status) == 0);
	if (S_ISDIR(status.st_mode))
		++directory_syncs;
	if ((fail_file_sync && S_ISREG(status.st_mode)) ||
	    (fail_directory_sync && S_ISDIR(status.st_mode))) {
		errno = EIO;
		return -1;
	}
	return __real_fsync(fd);
}

const char *fplinux_ui_storage_error(struct fplinux_storage_result result)
{
	if (scenario && !strcmp(scenario, "recent-read-error")) {
		assert(result.error == EINVAL);
		return "Invalid settings";
	}
	assert(result.error == EIO);
	return "Storage input/output error";
}

static void resized(void *context)
{
	assert(context == &resize_notifications);
	++resize_notifications;
}

jint fplinux_pm_test_parameters[5];

bool Java_javax_microedition_lcdui_LFNative_attach0(void);
bool Java_javax_microedition_lcdui_LFNative_alive0(void);
bool Java_javax_microedition_lcdui_LFNative_replace0(void);
bool Java_javax_microedition_lcdui_LFNative_push0(void);
jint Java_javax_microedition_lcdui_LFNative_current0(void);

static struct fplinux_ui_screen *new_screen(const char *title)
{
	struct fplinux_ui_screen *screen = calloc(1, sizeof(*screen));

	assert(screen);
	snprintf(screen->title, sizeof(screen->title), "%s",
		 title ? title : "");
	return screen;
}

bool __wrap_fplinux_ui_state_dir(const char *id, char *path, size_t capacity)
{
	const char *root = getenv("FPLINUX_PM_TEST_ROOT");

	(void)id;
	return root && snprintf(path, capacity, "%s", root) < (int)capacity;
}

struct fplinux_ui_prefs *__wrap_fplinux_ui_prefs_open(const char *id)
{
	char path[4096];

	return __wrap_fplinux_ui_state_dir(id, path, sizeof(path)) ?
		       fplinux_ui_prefs_open_directory(path) :
		       NULL;
}

struct fplinux_ui_prefs *
__wrap_fplinux_ui_program_prefs_open(const char *id, const char *identity_key)
{
	const char *root = getenv("FPLINUX_PM_TEST_ROOT");
	char path[4096];

	assert(root && !strcmp(id, "org.fplinux.phoneme"));
	assert(snprintf(path, sizeof(path), "%s/programs/%s", root,
			identity_key) < (int)sizeof(path));
	return fplinux_ui_prefs_open_directory(path);
}

void fplinux_ui_set_storage_handler(struct fplinux_ui *ui,
				    fplinux_ui_storage_cb callback,
				    void *context)
{
	(void)ui;
	storage_callback = callback;
	storage_context = context;
}

uint32_t fplinux_ui_storage_request(struct fplinux_ui *ui,
				    enum fplinux_volume_operation operation,
				    uint32_t volume_id)
{
	(void)ui;
	assert(operation == FPLINUX_VOLUME_REFRESH && !volume_id);
	return scenario && !strncmp(scenario, "storage-", 8) ? 42 : 0;
}

struct fplinux_ui_file_picker *fplinux_ui_file_picker_open(
	struct fplinux_ui *ui,
	const struct fplinux_ui_file_picker_options *options,
	fplinux_ui_file_picker_cb callback, void *context)
{
	(void)ui;
	assert(options->mode == FPLINUX_UI_FILE_PICKER_FILE);
	assert(!strcmp(options->extensions[0], "jar"));
	assert(!strcmp(options->extensions[1], "jad"));
	picker_callback = callback;
	picker_context = context;
	return (struct fplinux_ui_file_picker *)&runtime;
}

void fplinux_ui_file_picker_close(struct fplinux_ui_file_picker *picker)
{
	(void)picker;
}

void fplinux_ui_file_picker_storage_result(
	struct fplinux_ui_file_picker *picker,
	const struct fplinux_volume_result *result)
{
	(void)picker;
	(void)result;
}

uint32_t fplinux_ui_open_file(struct fplinux_ui *ui, const char *path)
{
	(void)ui;
	snprintf(requested_path, sizeof(requested_path), "%s", path);
	return 77;
}

uint32_t fplinux_ui_open_file_with_origin(struct fplinux_ui *ui,
					  const char *path, uint32_t origin)
{
	requested_origin = origin;
	return fplinux_ui_open_file(ui, path);
}

void fplinux_pm_canvas_view_changed(void)
{
	++view_changes;
}

struct fplinux_ui *fplinux_ui_open(const char *id, fplinux_ui_event_cb callback,
				   void *context)
{
	assert(!strcmp(id, "org.fplinux.phoneme"));
	runtime.event = callback;
	runtime.context = context;
	scenario = getenv("FPLINUX_PM_TEST_SCENARIO");
	return &runtime;
}

void fplinux_ui_set_document_handler(struct fplinux_ui *ui,
				     fplinux_ui_document_cb callback,
				     void *context)
{
	ui->document = callback;
	ui->document_context = context;
}

void fplinux_ui_set_close_handler(struct fplinux_ui *ui,
				  fplinux_ui_close_cb callback, void *context)
{
	ui->close = callback;
	ui->close_context = context;
}

bool fplinux_ui_document_reply(struct fplinux_ui *ui, uint32_t id,
			       enum fplinux_ui_document_status status,
			       int error)
{
	(void)ui;
	reply = (struct fplinux_ui_document_result){ id, status, error };
	++replies;
	return true;
}

bool fplinux_ui_close_reply(struct fplinux_ui *ui,
			    enum fplinux_ui_close_response response)
{
	(void)ui;
	(void)response;
	return true;
}

bool fplinux_ui_send(struct fplinux_ui *ui,
		     const struct fplinux_ui_session_message *message)
{
	(void)ui;
	assert(message->type == FPLINUX_UI_SESSION_BUSY);
	++busy_notifications;
	busy = message->enabled;
	return true;
}

void fplinux_ui_close(struct fplinux_ui *ui)
{
	(void)ui;
	while (depth)
		free(stack[--depth]);
}

bool fplinux_ui_is_visible(const struct fplinux_ui *ui)
{
	return ui->visible;
}

enum fplinux_ui_lifecycle fplinux_ui_lifecycle(const struct fplinux_ui *ui)
{
	return ui->lifecycle;
}

bool fplinux_ui_set_fullscreen(struct fplinux_ui *ui, bool full)
{
	(void)ui;
	(void)full;
	return true;
}

uint64_t fplinux_ui_now_ms(void)
{
	return 1000;
}

void fplinux_ui_quit(struct fplinux_ui *ui)
{
	(void)ui;
	++quit_requests;
}

bool fplinux_ui_back(struct fplinux_ui *ui)
{
	(void)ui;
	return true;
}

bool fplinux_ui_back_after_document(struct fplinux_ui *ui)
{
	(void)ui;
	++back_requests;
	return true;
}

bool fplinux_ui_pop(struct fplinux_ui *ui)
{
	(void)ui;
	if (depth < 2)
		return false;
	free(stack[--depth]);
	return true;
}

bool fplinux_ui_remove(struct fplinux_ui *ui, struct fplinux_ui_screen *screen)
{
	(void)ui;
	if (!screen) {
		errno = EINVAL;
		return false;
	}
	for (size_t i = 0; i < depth; ++i) {
		if (stack[i] != screen)
			continue;
		free(screen);
		memmove(&stack[i], &stack[i + 1],
			(depth - i - 1) * sizeof(stack[0]));
		--depth;
		return true;
	}
	errno = ENOENT;
	return false;
}

bool fplinux_ui_pop_to(struct fplinux_ui *ui, struct fplinux_ui_screen *target)
{
	while (depth && stack[depth - 1] != target)
		assert(fplinux_ui_pop(ui));
	return depth != 0;
}

void fplinux_ui_go_back(struct fplinux_ui *ui)
{
	fplinux_ui_pop(ui);
}

bool fplinux_ui_push(struct fplinux_ui *ui, struct fplinux_ui_screen *screen)
{
	(void)ui;
	if (navigation_error) {
		errno = navigation_error;
		return false;
	}
	assert(depth < 16);
	stack[depth++] = screen;
	return true;
}

bool fplinux_ui_navigate(struct fplinux_ui *ui,
			 struct fplinux_ui_screen *screen)
{
	return fplinux_ui_push(ui, screen);
}

bool fplinux_ui_replace(struct fplinux_ui *ui, struct fplinux_ui_screen *screen)
{
	if (navigation_error) {
		errno = navigation_error;
		return false;
	}
	if (depth)
		free(stack[--depth]);
	return fplinux_ui_push(ui, screen);
}

struct fplinux_ui_screen *fplinux_ui_current(const struct fplinux_ui *ui)
{
	(void)ui;
	return depth ? stack[depth - 1] : NULL;
}

void fplinux_ui_screen_set_data(struct fplinux_ui_screen *screen, void *data)
{
	screen->data = data;
}

void *fplinux_ui_screen_get_data(const struct fplinux_ui_screen *screen)
{
	return screen->data;
}

bool fplinux_ui_screen_set_title(struct fplinux_ui_screen *screen,
				 const char *title)
{
	snprintf(screen->title, sizeof(screen->title), "%s",
		 title ? title : "");
	return true;
}

bool fplinux_ui_screen_set_header_status(struct fplinux_ui_screen *screen,
					 const char *full, const char *compact)
{
	(void)compact;
	snprintf(screen->status, sizeof(screen->status), "%s",
		 full ? full : "");
	return true;
}

void fplinux_ui_screen_remove_command(struct fplinux_ui_screen *screen, int id)
{
	for (size_t i = 0; i < screen->command_count; ++i) {
		if (screen->commands[i].id == id) {
			--screen->command_count;
			memmove(&screen->commands[i], &screen->commands[i + 1],
				(screen->command_count - i) *
					sizeof(screen->commands[0]));
			return;
		}
	}
}

bool fplinux_ui_screen_get_content_size(const struct fplinux_ui_screen *screen,
					int *width, int *height)
{
	(void)screen;
	(void)width;
	(void)height;
	abort();
}

size_t
fplinux_ui_screen_get_command_item(const struct fplinux_ui_screen *screen)
{
	(void)screen;
	return SIZE_MAX;
}

lv_obj_t *fplinux_ui_canvas_object(struct fplinux_ui_screen *screen)
{
	(void)screen;
	return NULL;
}

struct fplinux_ui_screen *fplinux_ui_form_new(struct fplinux_ui *ui,
					      const char *title)
{
	(void)ui;
	return new_screen(title);
}

size_t fplinux_ui_form_append_string(struct fplinux_ui_screen *form,
				     const char *label, const char *text)
{
	(void)label;
	snprintf(form->text, sizeof(form->text), "%s", text);
	return 0;
}

size_t fplinux_ui_form_append_property(struct fplinux_ui_screen *form,
				       const char *label, const char *text)
{
	return fplinux_ui_form_append_string(form, label, text);
}

size_t fplinux_ui_form_append_text_field(
	struct fplinux_ui_screen *form, const char *label, const char *text,
	size_t max_chars, enum fplinux_ui_text_constraint constraint)
{
	assert(max_chars == 3 && constraint == FPLINUX_UI_TEXT_NUMERIC);
	return fplinux_ui_list_append(form, label, text);
}

const char *fplinux_ui_form_get_text(const struct fplinux_ui_screen *form,
				     size_t item)
{
	assert(item < form->row_count);
	return form->details[item];
}

size_t fplinux_ui_form_append_image(struct fplinux_ui_screen *form,
				    const char *label, const void *image)
{
	(void)form;
	(void)label;
	(void)image;
	return 0;
}

struct fplinux_ui_screen *
fplinux_ui_alert_new(struct fplinux_ui *ui, enum fplinux_ui_alert_kind kind,
		     const char *title, const char *text, unsigned int timeout)
{
	struct fplinux_ui_screen *screen = new_screen(title);

	(void)ui;
	(void)kind;
	(void)timeout;
	screen->alert = true;
	snprintf(screen->text, sizeof(screen->text), "%s", text);
	return screen;
}

bool fplinux_ui_screen_add_command(struct fplinux_ui_screen *screen,
				   const struct fplinux_ui_command *command)
{
	assert(screen->command_count < 4);
	screen->commands[screen->command_count++] = *command;
	return true;
}

void fplinux_ui_screen_set_listener(struct fplinux_ui_screen *screen,
				    fplinux_ui_command_cb callback,
				    fplinux_ui_change_cb change, void *context)
{
	screen->command = callback;
	screen->change = change;
	screen->context = context;
}

struct fplinux_ui_screen *fplinux_ui_list_new(struct fplinux_ui *ui,
					      const char *title,
					      enum fplinux_ui_list_kind kind)
{
	struct fplinux_ui_screen *screen = new_screen(title);

	(void)ui;
	assert(kind == FPLINUX_UI_LIST_IMPLICIT ||
	       kind == FPLINUX_UI_LIST_EXCLUSIVE);
	screen->exclusive = kind == FPLINUX_UI_LIST_EXCLUSIVE;
	return screen;
}

size_t fplinux_ui_list_append(struct fplinux_ui_screen *list, const char *text,
			      const char *detail)
{
	size_t index = list->row_count++;

	assert(index < 16);
	snprintf(list->rows[index], sizeof(list->rows[index]), "%s",
		 text ? text : "");
	snprintf(list->details[index], sizeof(list->details[index]), "%s",
		 detail ? detail : "");
	return index;
}

size_t fplinux_ui_list_get_focused(const struct fplinux_ui_screen *list)
{
	return list->focused;
}

bool fplinux_ui_list_set_select_label(struct fplinux_ui_screen *list,
				      const char *label)
{
	(void)list;
	assert(!strcmp(label, "Start"));
	return true;
}

bool fplinux_ui_list_set_icon(struct fplinux_ui_screen *list, size_t index,
			      const void *source,
			      enum fplinux_ui_list_icon_kind kind)
{
	const lv_image_dsc_t *image = source;

	assert(index < list->row_count);
	if (source != &system_glyph) {
		assert(image->header.w == 1 && image->header.h == 1);
		assert(image->data_size >= 24 && image->data[0] == 0x89);
	}
	list->icons[index] = true;
	assert(kind == FPLINUX_UI_LIST_ICON_IMAGE);
	return true;
}

const void *fplinux_ui_glyph(struct fplinux_ui *ui, const char *name,
			     enum fplinux_ui_glyph_size size)
{
	(void)ui;
	assert(name && size == FPLINUX_UI_GLYPH_ROW);
	return &system_glyph;
}

bool fplinux_ui_list_set_trailing_value(struct fplinux_ui_screen *list,
					size_t index, const char *value)
{
	assert(index < list->row_count);
	snprintf(list->details[index], sizeof(list->details[index]), "%s",
		 value);
	return true;
}

/* Only navigation is under test; unused widget calls fail explicitly. */
size_t fplinux_ui_list_insert(struct fplinux_ui_screen *list, size_t index,
			      const char *text, const char *detail)
{
	(void)list;
	(void)index;
	(void)text;
	(void)detail;
	abort();
}

bool fplinux_ui_list_delete(struct fplinux_ui_screen *list, size_t index)
{
	assert(index < list->row_count);
	--list->row_count;
	memmove(&list->rows[index], &list->rows[index + 1],
		(list->row_count - index) * sizeof(list->rows[0]));
	memmove(&list->details[index], &list->details[index + 1],
		(list->row_count - index) * sizeof(list->details[0]));
	memmove(&list->icons[index], &list->icons[index + 1],
		(list->row_count - index) * sizeof(list->icons[0]));
	return true;
}

void fplinux_ui_list_delete_all(struct fplinux_ui_screen *list)
{
	(void)list;
	abort();
}

bool fplinux_ui_list_set(struct fplinux_ui_screen *list, size_t index,
			 const char *text, const char *detail)
{
	assert(index < list->row_count);
	snprintf(list->rows[index], sizeof(list->rows[index]), "%s", text);
	snprintf(list->details[index], sizeof(list->details[index]), "%s",
		 detail ? detail : "");
	return true;
}

size_t fplinux_ui_list_size(const struct fplinux_ui_screen *list)
{
	return list->row_count;
}

void fplinux_ui_list_set_focused(struct fplinux_ui_screen *list, size_t index)
{
	list->focused = index;
}

bool fplinux_ui_list_is_selected(const struct fplinux_ui_screen *list,
				 size_t index)
{
	assert(index < list->row_count);
	return list->selected[index];
}

void fplinux_ui_list_set_selected(struct fplinux_ui_screen *list, size_t index,
				  bool selected)
{
	assert(index < list->row_count);
	if (selected && list->exclusive)
		memset(list->selected, 0, sizeof(list->selected));
	list->selected[index] = selected;
}

bool fplinux_ui_alert_set_text(struct fplinux_ui_screen *alert,
			       const char *text)
{
	(void)alert;
	(void)text;
	abort();
}

bool fplinux_ui_alert_set_progress(struct fplinux_ui_screen *alert, int value,
				   int maximum)
{
	(void)alert;
	(void)value;
	(void)maximum;
	abort();
}

void StoreMIDPEventInVmThread(MidpEvent event, int isolate)
{
	(void)event;
	(void)isolate;
	abort();
}

lv_timer_t *lv_timer_create(lv_timer_cb_t callback, uint32_t period,
			    void *context)
{
	assert(!tick);
	tick = calloc(1, sizeof(*tick));
	assert(tick);
	tick->callback = callback;
	tick->context = context;
	tick->period_ms = period;
	tick->last_run_ms = timer_clock_ms;
	return tick;
}

void lv_timer_pause(lv_timer_t *timer)
{
	timer->paused = true;
}
void lv_timer_resume(lv_timer_t *timer)
{
	timer->paused = false;
}
void lv_timer_ready(lv_timer_t *timer)
{
	timer->last_run_ms = timer_clock_ms - timer->period_ms;
}
void lv_timer_reset(lv_timer_t *timer)
{
	timer->last_run_ms = timer_clock_ms;
}
void lv_timer_set_period(lv_timer_t *timer, uint32_t period)
{
	timer->period_ms = period;
}
void *lv_timer_get_user_data(lv_timer_t *timer)
{
	return timer->context;
}
void lv_refr_now(void *display)
{
	(void)display;
}
void lv_timer_delete(lv_timer_t *timer)
{
	assert(timer == tick);
	tick = NULL;
	free(timer);
}

bool fplinux_pm_vm_start(const struct fplinux_pm_vm_config *config)
{
	struct stat directory;

	assert(vm_state == FPLINUX_PM_VM_IDLE);
	assert(config->storage_dir && !stat(config->storage_dir, &directory));
	assert(S_ISDIR(directory.st_mode) &&
	       (directory.st_mode & 0777) == 0700);
	printf("storage %s\n", config->storage_dir);
	if (getenv("FPLINUX_PM_TEST_ROOT_FS"))
		printf("heap-kib=%u\n", config->heap_kib);
	if (!strcmp(scenario, "single"))
		assert(!config->enable_jit);
	if (!strncmp(scenario, "vm-settings-", 12))
		printf("VM mode %s\n",
		       config->enable_jit ? "JIT" : "Interpreter");
	if (!strcmp(scenario, "game-profile-launch")) {
		bool motorola = fplinux_pm_app_motorola_soft_keys();
		int width, height;

		if (fplinux_pm_app_fixed_canvas_size(&width, &height))
			printf("Canvas %dx%d", width, height);
		else
			printf("Canvas Auto");
		printf(", %u, numeric=%d\n", config->canvas_fps,
		       fplinux_pm_app_numeric_keys());
		printf("Soft keys %s\n", motorola ? "Motorola" : "Nokia");
	}
	if (!strcmp(scenario, "jad-local")) {
		assert(config->descriptor && config->descriptor_size);
		printf("JAR %s\n", config->jar_path);
	} else if (!strcmp(scenario, "unmatched-companion")) {
		assert(!config->descriptor && !config->descriptor_size);
		puts("unmatched companion ignored");
	}
	if (!strcmp(scenario, "recent-remove-last")) {
		char path[4096];
		FILE *file;

		assert(snprintf(path, sizeof(path), "%s/record",
				config->storage_dir) < (int)sizeof(path));
		file = fopen(path, "w");
		assert(file && fputs("saved data", file) >= 0);
		assert(fclose(file) == 0);
	}
	++starts;
	snprintf(running_jar, sizeof(running_jar), "%s", config->jar_path);
	snprintf(running_class, sizeof(running_class), "%s",
		 config->midlet_class);
	vm_state = !strcmp(scenario, "start-failure") ? FPLINUX_PM_VM_EXITED :
							FPLINUX_PM_VM_RUNNING;
	return vm_state == FPLINUX_PM_VM_RUNNING;
}

int __wrap_statfs(const char *path, struct statfs *root)
{
	const char *filesystem = getenv("FPLINUX_PM_TEST_ROOT_FS");

	assert(!strcmp(path, "/"));
	if (filesystem && !strcmp(filesystem, "unavailable")) {
		errno = EIO;
		return -1;
	}
	*root = (struct statfs){ 0 };
	root->f_type = filesystem && !strcmp(filesystem, "ext4") ?
			       EXT4_SUPER_MAGIC :
			       OVERLAYFS_SUPER_MAGIC;
	return 0;
}

int fplinux_pm_vm_slice(void)
{
	if (vm_exits || vm_state == FPLINUX_PM_VM_DESTROYING) {
		vm_state = FPLINUX_PM_VM_EXITED;
		return FPLINUX_PM_VM_SLICE_EXITED;
	}
	timer_clock_ms += vm_work_ms;
	return vm_delay_ms;
}

void fplinux_pm_vm_request_destroy(void)
{
	++destroys;
	vm_state = FPLINUX_PM_VM_DESTROYING;
}

void fplinux_pm_vm_set_visible(bool visible)
{
	if (visible)
		++show_events;
	else
		++hide_events;
}

void fplinux_pm_device_visibility(bool visible)
{
	(void)visible;
}

void fplinux_pm_device_session(const struct fplinux_ui_session_message *reply)
{
	(void)reply;
}

void fplinux_pm_files_volumes(const struct fplinux_volume_snapshot *snapshot)
{
	(void)snapshot;
}

bool fplinux_pm_files_take_refresh_request(void)
{
	return false;
}

enum fplinux_pm_vm_state fplinux_pm_vm_get_state(void)
{
	return vm_state;
}
int fplinux_pm_vm_exit_code(void)
{
	return vm_exit_status;
}

void fplinux_pm_keys_cancel(void)
{
	++key_cancellations;
}

static void advance(void)
{
	assert(tick && !tick->paused);
	/* LVGL records the start of its callback as the timer origin. */
	tick->last_run_ms = timer_clock_ms;
	tick->callback(tick);
}

static void send_event(enum fplinux_ui_event_type type)
{
	struct fplinux_ui_event event = { .type = type };

	runtime.event(&runtime, &event, runtime.context);
}

static struct fplinux_ui_document_result
document_with_origin(uint32_t id, const char *path, uint32_t origin)
{
	struct fplinux_ui_document_request request = {
		.request_id = id,
		.path = path,
		.origin = origin,
	};

	return runtime.document(&runtime, &request, runtime.document_context);
}

static struct fplinux_ui_document_result document(uint32_t id, const char *path)
{
	return document_with_origin(id, path, 0);
}

static void command(enum fplinux_ui_command_type type)
{
	struct fplinux_ui_screen *screen = fplinux_ui_current(&runtime);

	for (size_t i = 0; i < screen->command_count; ++i)
		if (screen->commands[i].type == type) {
			bool alert = screen->alert;

			/* Alert leaves the stack before its listener, and stays readable. */
			if (alert)
				--depth;
			screen->command(&runtime, screen,
					screen->commands[i].id,
					screen->context);
			if (alert) {
				bool stacked = false;

				for (size_t j = 0; j < depth; ++j)
					if (stack[j] == screen)
						stacked = true;
				if (!stacked)
					free(screen);
			}
			return;
		}
	abort();
}

static bool has_remove(const struct fplinux_ui_screen *screen)
{
	for (size_t i = 0; i < screen->command_count; ++i)
		if (screen->commands[i].label &&
		    !strcmp(screen->commands[i].label, "Remove"))
			return true;
	return false;
}

static void named_screen_command(const char *label)
{
	struct fplinux_ui_screen *screen = fplinux_ui_current(&runtime);

	for (size_t i = 0; i < screen->command_count; ++i) {
		const struct fplinux_ui_command *item = &screen->commands[i];

		if (item->type == FPLINUX_UI_COMMAND_SCREEN && item->label &&
		    !strcmp(item->label, label)) {
			screen->command(&runtime, screen, item->id,
					screen->context);
			return;
		}
	}
	abort();
}

static void attach_peer(struct fplinux_ui_screen *screen, int serial)
{
	fplinux_pm_test_parameters[0] = (jint)(intptr_t)screen;
	fplinux_pm_test_parameters[1] = serial;
	fplinux_pm_test_parameters[2] = screen->alert;
	assert(Java_javax_microedition_lcdui_LFNative_attach0());
}

static void select_row(size_t row)
{
	struct fplinux_ui_screen *screen = fplinux_ui_current(&runtime);

	assert(row < screen->row_count);
	screen->focused = row;
	screen->command(&runtime, screen, FPLINUX_UI_SELECT_COMMAND,
			screen->context);
}

static void choose_value(size_t value)
{
	struct fplinux_ui_screen *choice = fplinux_ui_current(&runtime);

	assert(value < choice->row_count);
	choice->focused = value;
	assert(choice->change);
	choice->change(&runtime, choice, value, choice->context);
}

static void choose_setting(size_t row, size_t value)
{
	select_row(row);
	choose_value(value);
}

static size_t named_row(const char *label)
{
	const struct fplinux_ui_screen *screen = fplinux_ui_current(&runtime);

	for (size_t i = 0; i < screen->row_count; ++i)
		if (!strcmp(screen->rows[i], label))
			return i;
	abort();
}

static void fill_size(const char *width, const char *height)
{
	struct fplinux_ui_screen *form = fplinux_ui_current(&runtime);
	size_t width_item = named_row("Width"),
	       height_item = named_row("Height");

	snprintf(form->details[width_item], sizeof(form->details[width_item]),
		 "%s", width);
	snprintf(form->details[height_item], sizeof(form->details[height_item]),
		 "%s", height);
}

static void configure_game(const char *path, bool cancelled)
{
	unsigned int starts_before = starts;

	select_row(named_row("Configure JAR/JAD"));
	assert(picker_callback);
	picker_callback((struct fplinux_ui_file_picker *)&runtime,
			cancelled ? FPLINUX_UI_FILE_PICKER_CANCELLED :
				    FPLINUX_UI_FILE_PICKER_SELECTED,
			cancelled ? NULL : path, 0, picker_context);
	assert(starts == starts_before && !requested_path[0]);
}

static void choose_soft_keys(const char *current, const char *mapping)
{
	const struct fplinux_ui_screen *screen;

	select_row(named_row("Soft keys"));
	screen = fplinux_ui_current(&runtime);
	assert(screen->selected[named_row(current)]);
	choose_value(named_row(mapping));
}

static void exercise_game_profile(const char *path)
{
	configure_game(path, true);
	assert(!strcmp(fplinux_ui_current(&runtime)->title, "phoneME"));
	configure_game(path, false);
	assert(!strcmp(fplinux_ui_current(&runtime)->title, "Game settings"));
	select_row(named_row("Size"));
	choose_value(named_row("Custom"));
	fill_size("640", "640");
	command(FPLINUX_UI_COMMAND_OK);
	assert(fplinux_ui_current(&runtime)->alert);
	assert(!strcmp(fplinux_ui_current(&runtime)->title,
		       "Invalid Canvas size"));
	assert(fplinux_ui_pop(&runtime));
	fill_size("63", "64");
	command(FPLINUX_UI_COMMAND_OK);
	assert(fplinux_ui_current(&runtime)->alert);
	assert(fplinux_ui_pop(&runtime));
	fill_size("641", "64");
	command(FPLINUX_UI_COMMAND_OK);
	assert(fplinux_ui_current(&runtime)->alert);
	assert(fplinux_ui_pop(&runtime));
	fill_size("64", "64");
	command(FPLINUX_UI_COMMAND_OK);
	assert(!strcmp(fplinux_ui_current(&runtime)->details[named_row("Size")],
		       "64x64"));
	select_row(named_row("Size"));
	choose_value(named_row("Custom"));
	fill_size("640", "360");
	command(FPLINUX_UI_COMMAND_OK);
	assert(!strcmp(fplinux_ui_current(&runtime)->details[named_row("Size")],
		       "640x360"));
	select_row(named_row("Size"));
	choose_value(named_row("Custom"));
	fill_size("132", "176");
	command(FPLINUX_UI_COMMAND_BACK);
	assert(!strcmp(fplinux_ui_current(&runtime)->details[named_row("Size")],
		       "640x360"));
	select_row(named_row("D-pad and OK as digits"));
	choose_value(named_row("On"));
	choose_soft_keys("Use default", "Motorola");
	select_row(named_row("Canvas tempo"));
	choose_value(named_row("30"));
	command(FPLINUX_UI_COMMAND_BACK);
	assert(!strcmp(fplinux_ui_current(&runtime)->title, "phoneME"));
}

static void choose_pacing(const char *current_keys, const char *keys,
			  const char *current_tempo, const char *tempo)
{
	struct fplinux_ui_screen *choice;

	select_row(named_row("D-pad and OK as digits"));
	choice = fplinux_ui_current(&runtime);
	assert(choice->selected[named_row(current_keys)]);
	choose_value(named_row(keys));
	select_row(named_row("Canvas tempo"));
	choice = fplinux_ui_current(&runtime);
	assert(choice->selected[named_row(current_tempo)]);
	choose_value(named_row(tempo));
}

static void choose_vm_mode(const char *current, const char *mode)
{
	const struct fplinux_ui_screen *screen = fplinux_ui_current(&runtime);

	assert(!strcmp(screen->title, "VM mode"));
	assert(screen->selected[named_row(current)]);
	choose_value(named_row(mode));
}

static void choose_java_memory(const char *value)
{
	select_row(named_row("Java memory"));
	assert(!strcmp(fplinux_ui_current(&runtime)->title, "Java memory"));
	choose_value(named_row(value));
}

static void open_program_settings(struct fplinux_ui *ui)
{
	struct fplinux_ui_event activation = {
		.type = FPLINUX_UI_EVENT_ACTIVATION,
		.activation = FPLINUX_UI_ACTIVATION_OPEN,
	};

	runtime.event(ui, &activation, runtime.context);
	select_row(named_row("Settings"));
	select_row(named_row("This program"));
}

static void open_global_settings(void)
{
	select_row(3);
	assert(!strcmp(fplinux_ui_current(&runtime)->rows[1], "All programs"));
	select_row(1);
	assert(!strcmp(fplinux_ui_current(&runtime)->title, "All programs"));
}

static void exercise_live_and_external_view(struct fplinux_ui *ui)
{
	const char *other = getenv("FPLINUX_PM_TEST_SECOND_JAR");
	unsigned int cancelled;
	struct fplinux_ui_view_settings view;

	assert(other);
	open_program_settings(ui);
	cancelled = key_cancellations;
	select_row(named_row("Rotation"));
	assert(fplinux_ui_current(ui)->selected[named_row("Use default")]);
	choose_value(named_row("0°"));
	assert(!view_changes && key_cancellations == cancelled);

	command(FPLINUX_UI_COMMAND_BACK);
	select_row(named_row("All programs"));
	select_row(named_row("Rotation"));
	choose_value(named_row("90°"));
	assert(!view_changes && key_cancellations == cancelled);
	assert(fplinux_pm_app_view_settings().rotation ==
	       FPLINUX_RGB565_ROTATE_0);
	select_row(named_row("Scale"));
	choose_value(named_row("Integer"));
	assert(view_changes == 1 && key_cancellations == cancelled + 1);
	assert(fplinux_pm_app_view_settings().scale == FPLINUX_RGB565_INTEGER);

	command(FPLINUX_UI_COMMAND_BACK);
	select_row(named_row("This program"));
	select_row(named_row("Rotation"));
	assert(fplinux_ui_current(ui)->selected[named_row("0°")]);
	choose_value(named_row("Use default"));
	assert(view_changes == 2 && key_cancellations == cancelled + 2);
	assert(fplinux_pm_app_view_settings().rotation ==
	       FPLINUX_RGB565_ROTATE_90);

	command(FPLINUX_UI_COMMAND_BACK);
	command(FPLINUX_UI_COMMAND_BACK);
	configure_game(other, false);
	select_row(named_row("Rotation"));
	choose_value(named_row("270°"));
	select_row(named_row("D-pad and OK as digits"));
	choose_value(named_row("On"));
	assert(!fplinux_ui_current(ui)->alert);
	assert(view_changes == 2 && key_cancellations == cancelled + 2);
	view = fplinux_pm_app_view_settings();
	assert(view.rotation == FPLINUX_RGB565_ROTATE_90);
	assert(!fplinux_pm_app_numeric_keys());
	assert(starts == 1 && !destroys);
}

static void resolve_vm_save_fault(struct fplinux_ui *ui, bool program,
				  bool running)
{
	const char *fault = getenv("FPLINUX_PM_TEST_SAVE_FAULT");
	const char *decision = getenv("FPLINUX_PM_TEST_SAVE_DECISION");
	struct fplinux_ui_screen *screen;
	bool published, retry;
	unsigned int syncs_before;

	assert(fault && decision);
	published = !strcmp(fault, "directory");
	retry = !strcmp(decision, "retry");
	fail_file_sync = !published;
	fail_directory_sync = published;
	choose_vm_mode(program ? "Use default" : "Interpreter",
		       "JIT (experimental)");
	screen = fplinux_ui_current(ui);
	assert(screen->alert);
	assert(!strcmp(screen->title,
		       published ? "Saving not confirmed" : "Cannot save"));
	assert(!strcmp(screen->text, "Storage input/output error"));
	/* A post-publication retry must never write another temporary file. */
	fail_file_sync = published;
	fail_directory_sync = false;
	syncs_before = directory_syncs;
	command(retry ? FPLINUX_UI_COMMAND_OK : FPLINUX_UI_COMMAND_CANCEL);
	fail_file_sync = false;
	if (retry && published)
		assert(directory_syncs > syncs_before);
	screen = fplinux_ui_current(ui);
	if (running && retry) {
		assert(screen->alert &&
		       !strcmp(screen->title, "Restart program"));
	} else {
		assert(!screen->alert);
		if (running)
			assert(!strcmp(screen->details[named_row("JIT")],
				       published ? "On" : "Off"));
	}
}

static bool peer_alive(struct fplinux_ui_screen *screen, int serial)
{
	fplinux_pm_test_parameters[0] = (jint)(intptr_t)screen;
	fplinux_pm_test_parameters[1] = serial;
	return Java_javax_microedition_lcdui_LFNative_alive0();
}

static void refused_navigation(struct fplinux_ui *ui)
{
	struct fplinux_ui_screen *old = fplinux_ui_current(ui);
	struct fplinux_ui_screen *next =
		fplinux_ui_form_new(ui, "Next MIDlet screen");
	size_t old_depth = depth;
	unsigned int old_notifications = busy_notifications;
	bool replace = !strncmp(scenario, "replace-", 8);
	bool (*navigate)(void) =
		replace ? Java_javax_microedition_lcdui_LFNative_replace0 :
			  Java_javax_microedition_lcdui_LFNative_push0;
	char old_title[sizeof(old->title)];

	snprintf(old_title, sizeof(old_title), "%s", old->title);
	attach_peer(old, 41);
	attach_peer(next, 42);
	navigation_error = strstr(scenario, "busy") ? EBUSY : ENOENT;
	fplinux_pm_test_parameters[0] = (jint)(intptr_t)next;
	errno = 0;
	assert(!navigate() && errno == navigation_error);
	assert(Java_javax_microedition_lcdui_LFNative_current0() ==
	       (jint)(intptr_t)old);
	assert(depth == old_depth && !strcmp(old->title, old_title));
	assert(peer_alive(old, 41) && peer_alive(next, 42));
	assert(!replies && busy_notifications == old_notifications);
	assert(!destroys && !quit_requests && starts == 1);

	navigation_error = 0;
	fplinux_pm_test_parameters[0] = (jint)(intptr_t)next;
	assert(navigate());
	assert(Java_javax_microedition_lcdui_LFNative_current0() ==
	       (jint)(intptr_t)next);
	assert(depth == old_depth + (replace ? 0 : 1));
	assert(peer_alive(old, 41) == !replace && peer_alive(next, 42));
	assert(replies == 1 && reply.request_id == 17 &&
	       reply.status == FPLINUX_UI_DOCUMENT_ACCEPTED);
	assert(busy_notifications == old_notifications + 1);
	assert(!destroys && !quit_requests && starts == 1);
	printf("refused %s preserves peer and pending document; retry accepts\n",
	       replace ? "replace" : "push");
}

int fplinux_ui_run(struct fplinux_ui *ui)
{
	const char *jar = getenv("FPLINUX_PM_TEST_JAR");
	struct fplinux_ui_document_result result;
	struct fplinux_ui_screen *screen;
	struct fplinux_ui_screen *game;
	struct fplinux_ui_screen *suite;
	size_t game_depth;
	assert(ui->document);
	if (!scenario || !strcmp(scenario, "startup")) {
		assert(stack[0]->row_count == 4);
		assert(!strcmp(stack[0]->rows[0], "Open"));
		assert(!strcmp(stack[0]->rows[1], "Recent"));
		assert(!strcmp(stack[0]->rows[2], "Settings"));
		assert(!strcmp(stack[0]->rows[3], "Configure JAR/JAD"));
		puts("home offers JAR, recent and settings; no VM started");
		return 0;
	}
	if (!strcmp(scenario, "recent-empty")) {
		screen = fplinux_ui_current(ui);
		screen->focused = 1;
		screen->command(ui, screen, FPLINUX_UI_SELECT_COMMAND,
				screen->context);
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->title, "Recent") && !screen->row_count);
		assert(!has_remove(screen));
		puts("empty Recent has no Remove action");
		return 0;
	}
	if (!strcmp(scenario, "game-profile-configure")) {
		exercise_game_profile(jar);
		return 0;
	}
	if (!strcmp(scenario, "canvas-global-custom")) {
		select_row(named_row("Settings"));
		select_row(named_row("Size"));
		choose_value(named_row("Custom"));
		fill_size("320", "480");
		command(FPLINUX_UI_COMMAND_OK);
		assert(!strcmp(
			fplinux_ui_current(ui)->details[named_row("Size")],
			"320x480"));
		return 0;
	}
	if (!strcmp(scenario, "canvas-global-reset")) {
		select_row(named_row("Settings"));
		select_row(named_row("Size"));
		choose_value(named_row("Auto"));
		assert(!strcmp(
			fplinux_ui_current(ui)->details[named_row("Size")],
			"Auto"));
		return 0;
	}
	if (!strcmp(scenario, "invalid-view-settings")) {
		struct fplinux_ui_view_settings view =
			fplinux_pm_app_view_settings();

		assert(view.scale == FPLINUX_RGB565_FIT &&
		       view.rotation == FPLINUX_RGB565_ROTATE_0);
		assert(!strcmp(fplinux_ui_current(ui)->status, "Unsaved"));
		return 0;
	}
	if (!strcmp(scenario, "canvas-game-reset")) {
		configure_game(jar, false);
		named_screen_command("Reset");
		return 0;
	}
	if (!strcmp(scenario, "canvas-check-status")) {
		const char *scope = getenv("FPLINUX_PM_TEST_CANVAS_SCOPE");
		const char *status = getenv("FPLINUX_PM_TEST_CANVAS_STATUS");

		assert(scope && status);
		if (!strcmp(scope, "game"))
			configure_game(jar, false);
		else
			select_row(named_row("Settings"));
		assert(!strcmp(fplinux_ui_current(ui)->status, status));
		select_row(named_row("Size"));
		choose_value(named_row("176x208"));
		assert(!fplinux_ui_current(ui)->status[0]);
		return 0;
	}
	if (!strcmp(scenario, "game-profile-hint-override")) {
		configure_game(jar, false);
		assert(!strcmp(
			fplinux_ui_current(ui)->details[named_row("Size")],
			"Auto (176x208)"));
		select_row(named_row("Size"));
		choose_value(named_row("240x320"));
		return 0;
	}
	if (!strcmp(scenario, "game-profile-hint-auto")) {
		configure_game(jar, false);
		select_row(named_row("Size"));
		choose_value(named_row("Auto"));
		assert(!strcmp(
			fplinux_ui_current(ui)->details[named_row("Size")],
			"Auto (176x208)"));
		return 0;
	}
	if (!strcmp(scenario, "game-profile-reset")) {
		configure_game(jar, false);
		named_screen_command("Reset");
		assert(!strcmp(
			fplinux_ui_current(ui)->details[named_row("Size")],
			"176x208"));
		assert(!strcmp(fplinux_ui_current(ui)->details[named_row(
				       "D-pad and OK as digits")],
			       "Off"));
		assert(!strcmp(
			fplinux_ui_current(ui)->details[named_row("Soft keys")],
			"Nokia"));
		assert(!strcmp(fplinux_ui_current(ui)
				       ->details[named_row("Canvas tempo")],
			       "Off"));
		return 0;
	}
	if (!strcmp(scenario, "game-profile-pacing-defaults")) {
		select_row(named_row("Settings"));
		choose_pacing("Off", "On", "Off", "30");
		choose_soft_keys("Nokia", "Motorola");
		command(FPLINUX_UI_COMMAND_BACK);
		assert(!starts);
		return 0;
	}
	if (!strcmp(scenario, "game-profile-pacing-off")) {
		configure_game(jar, false);
		choose_pacing("Use default", "Off", "Use default", "Off");
		choose_soft_keys("Use default", "Nokia");
		command(FPLINUX_UI_COMMAND_BACK);
		return 0;
	}
	if (!strcmp(scenario, "game-profile-pacing-inherit")) {
		configure_game(jar, false);
		choose_pacing("Off", "Use default", "Off", "Use default");
		choose_soft_keys("Nokia", "Use default");
		command(FPLINUX_UI_COMMAND_BACK);
		return 0;
	}
	if (!strcmp(scenario, "game-profile-pacing-15")) {
		configure_game(jar, false);
		select_row(named_row("Canvas tempo"));
		choose_value(named_row("15"));
		return 0;
	}
	if (!strcmp(scenario, "storage-picker")) {
		struct fplinux_volume_result volume = {
			.request_id = 42,
			.snapshot.home_persistent = true,
		};

		screen = fplinux_ui_current(ui);
		assert(!screen->details[0][0]);
		screen->command(ui, screen, FPLINUX_UI_SELECT_COMMAND,
				screen->context);
		assert(!picker_callback);
		assert(storage_callback);
		storage_callback(ui, &volume, storage_context);
		assert(!screen->details[0][0] && picker_callback);
		puts("picker waits for the storage snapshot");
		return 0;
	}
	if (!strncmp(scenario, "storage-picker-settings", 23)) {
		struct fplinux_volume_result volume = { .request_id = 42 };
		struct fplinux_ui_screen *home = fplinux_ui_current(ui);
		bool back_first =
			!strcmp(scenario, "storage-picker-settings-back");

		select_row(named_row("Configure JAR/JAD"));
		assert(!picker_callback);
		select_row(named_row("Settings"));
		screen = fplinux_ui_current(ui);
		assert(screen != home && !strcmp(screen->title, "Settings"));
		if (back_first)
			command(FPLINUX_UI_COMMAND_BACK);
		assert(storage_callback);
		storage_callback(ui, &volume, storage_context);
		assert(!picker_callback);
		assert(fplinux_ui_current(ui) == (back_first ? home : screen));
		if (!back_first)
			command(FPLINUX_UI_COMMAND_BACK);
		assert(fplinux_ui_current(ui) == home);
		select_row(named_row("Configure JAR/JAD"));
		assert(picker_callback);
		puts("picker respects the latest Home action");
		return 0;
	}
	if (!strcmp(scenario, "picker-single")) {
		screen = fplinux_ui_current(ui);
		screen->command(ui, screen, FPLINUX_UI_SELECT_COMMAND,
				screen->context);
		assert(picker_callback);
		picker_callback((struct fplinux_ui_file_picker *)&runtime,
				FPLINUX_UI_FILE_PICKER_SELECTED, jar, 0,
				picker_context);
		assert(!strcmp(requested_path, jar));
	}
	if (!strcmp(scenario, "vm-settings-enable")) {
		select_row(named_row("Settings"));
		select_row(named_row("JIT"));
		choose_vm_mode("Interpreter", "JIT (experimental)");
		assert(!fplinux_ui_current(ui)->alert && !starts);
		command(FPLINUX_UI_COMMAND_BACK);
	}
	if (!strcmp(scenario, "heap-settings-global")) {
		const char *selection =
			getenv("FPLINUX_PM_TEST_HEAP_SELECTION");

		assert(selection);
		select_row(named_row("Settings"));
		choose_java_memory(selection);
		screen = fplinux_ui_current(ui);
		assert(!screen->alert && !starts);
		if (strcmp(selection, "Use default")) {
			size_t row = named_row("Java memory");

			assert(!strcmp(screen->details[row], selection));
		}
		command(FPLINUX_UI_COMMAND_BACK);
	}
	if (!strcmp(scenario, "vm-settings-recent-default")) {
		select_row(named_row("Recent"));
		screen = fplinux_ui_current(ui);
		assert(screen->row_count == 1 &&
		       !strcmp(screen->rows[0], "Example suite"));
		screen->focused = 0;
		named_screen_command("Game settings");
		select_row(named_row("JIT"));
		choose_vm_mode("Interpreter", "Use default");
		command(FPLINUX_UI_COMMAND_BACK);
		assert(fplinux_ui_current(ui) == screen && !starts);
		command(FPLINUX_UI_COMMAND_BACK);
	}
	if (!strcmp(scenario, "vm-settings-fault-global")) {
		select_row(named_row("Settings"));
		select_row(named_row("JIT"));
		resolve_vm_save_fault(ui, false, false);
		command(FPLINUX_UI_COMMAND_BACK);
	}
	if (!strcmp(scenario, "vm-settings-fault-recent")) {
		select_row(named_row("Recent"));
		screen = fplinux_ui_current(ui);
		assert(screen->row_count == 1);
		screen->focused = 0;
		named_screen_command("Game settings");
		select_row(named_row("JIT"));
		resolve_vm_save_fault(ui, true, false);
		command(FPLINUX_UI_COMMAND_BACK);
		assert(fplinux_ui_current(ui) == screen && !starts);
		command(FPLINUX_UI_COMMAND_BACK);
	}
	if (!strcmp(scenario, "origin-home")) {
		select_row(named_row("Open"));
		assert(picker_callback);
		picker_callback((struct fplinux_ui_file_picker *)&runtime,
				FPLINUX_UI_FILE_PICKER_SELECTED, jar, 0,
				picker_context);
		assert(requested_origin == 1 && !strcmp(requested_path, jar));
	} else if (!strcmp(scenario, "origin-recent") ||
		   !strcmp(scenario, "origin-recent-cancel") ||
		   !strcmp(scenario, "origin-recent-loading-cancel") ||
		   !strcmp(scenario, "origin-recent-loading-ipc") ||
		   !strcmp(scenario, "origin-recent-invalid")) {
		select_row(named_row("Recent"));
		select_row(named_row("Example suite"));
		assert(requested_origin == 2 && !strcmp(requested_path, jar));
	}
	result = document_with_origin(
		17, jar,
		!strncmp(scenario, "restart-home", 12)	 ? 1 :
		!strncmp(scenario, "restart-recent", 14) ? 2 :
							   0);
	if (!strcmp(scenario, "restart-recent-jad-error") ||
	    !strcmp(scenario, "restart-recent-rms-error")) {
		assert(result.status == FPLINUX_UI_DOCUMENT_ERROR &&
		       result.error);
		screen = fplinux_ui_current(ui);
		assert(screen->alert && !strcmp(screen->title, "Open"));
		assert(fplinux_ui_pop(ui));
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->title, "Recent"));
		assert(!strcmp(screen->rows[screen->focused], "Example suite"));
		assert(!starts && !back_requests);
		puts("restart failure reports error and restores Recent");
		return 0;
	}
	if (!strcmp(scenario, "invalid")) {
		assert(result.status == FPLINUX_UI_DOCUMENT_ERROR &&
		       result.error);
		assert(!starts && !replies);
		printf("document error %d; no VM started\n", result.error);
		return 0;
	}
	if (!strcmp(scenario, "origin-recent-invalid")) {
		assert(result.status == FPLINUX_UI_DOCUMENT_ERROR &&
		       result.error == ENOEXEC);
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->title, "Recent"));
		assert(!strcmp(screen->rows[screen->focused], "Example suite"));
		assert(!starts && !back_requests);
		puts("invalid suite restores the selected Recent entry");
		return 0;
	}
	assert(result.status == FPLINUX_UI_DOCUMENT_WAIT && !result.error);
	assert(!starts && !replies);
	if (!strcmp(scenario, "origin-recent-cancel")) {
		command(FPLINUX_UI_COMMAND_BACK);
		assert(reply.request_id == 17 &&
		       reply.status == FPLINUX_UI_DOCUMENT_CANCELLED);
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->title, "Recent"));
		assert(!strcmp(screen->rows[screen->focused], "Example suite"));
		assert(!starts && !back_requests);
		puts("chooser cancel restores the selected Recent entry");
		return 0;
	}
	if (!strcmp(scenario, "origin-recent-loading-cancel")) {
		command(FPLINUX_UI_COMMAND_CANCEL);
		assert(reply.request_id == 17 &&
		       reply.status == FPLINUX_UI_DOCUMENT_CANCELLED);
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->title, "Recent"));
		assert(!strcmp(screen->rows[screen->focused], "Example suite"));
		assert(!tick && !starts && !back_requests);
		puts("loading cancel restores the selected Recent entry");
		return 0;
	}
	if (!strcmp(scenario, "origin-recent-loading-ipc") ||
	    !strcmp(scenario, "restart-recent-loading-ipc")) {
		struct fplinux_ui_event cancel = {
			.type = FPLINUX_UI_EVENT_DOCUMENT_RESULT,
			.document_result = {
				.request_id = 17,
				.status = FPLINUX_UI_DOCUMENT_CANCELLED,
			},
		};

		advance();
		runtime.event(ui, &cancel, runtime.context);
		assert(reply.request_id == 17 &&
		       reply.status == FPLINUX_UI_DOCUMENT_CANCELLED);
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->title, "Recent"));
		assert(!strcmp(screen->rows[screen->focused], "Example suite"));
		assert(!tick && !starts && !back_requests);
		puts("session cancellation stops loading and restores Recent");
		return 0;
	}
	if (!strncmp(scenario, "chooser", 7)) {
		screen = fplinux_ui_current(ui);
		assert(screen->row_count == 2);
		assert(!strcmp(screen->rows[0], "First"));
		assert(!strcmp(screen->rows[1], "Second"));
		if (!strcmp(scenario, "chooser-cancel")) {
			command(FPLINUX_UI_COMMAND_BACK);
			assert(reply.request_id == 17 &&
			       reply.status == FPLINUX_UI_DOCUMENT_CANCELLED);
			assert(!starts);
			puts("chooser cancelled; no VM started");
			return 0;
		}
		screen->focused = 1;
		screen->command(ui, screen, FPLINUX_UI_SELECT_COMMAND,
				screen->context);
		if (!strcmp(scenario, "chooser-rms-failure")) {
			assert(replies == 1 &&
			       reply.status == FPLINUX_UI_DOCUMENT_ERROR);
			assert(reply.error == ENOTDIR && !busy && !starts);
			screen = fplinux_ui_current(ui);
			assert(screen->alert &&
			       !strcmp(screen->title, "Cannot start"));
			assert(!strcmp(screen->text, strerror(ENOTDIR)));
			puts("RMS failure clears busy and reports error without starting VM");
			return 0;
		}
	}
	advance();
	assert(!starts && !replies);
	if (!strcmp(scenario, "start-failure"))
		vm_exit_status = 1;
	advance();
	assert(starts == 1);
	if (!strcmp(scenario, "start-failure")) {
		assert(replies == 1 &&
		       reply.status == FPLINUX_UI_DOCUMENT_ERROR);
		assert(reply.request_id == 17 && reply.error == EIO);
		assert(!busy && !back_requests);
		puts("failed VM start reports error before acceptance");
		return 0;
	}
	assert(!replies);
	if (!strcmp(scenario, "early-exit") ||
	    !strcmp(scenario, "early-error")) {
		vm_exits = true;
		vm_exit_status = !strcmp(scenario, "early-error") ? 2 : 0;
		screen = fplinux_ui_current(ui);
		advance();
		assert(replies == 1 && reply.request_id == 17 && !busy &&
		       !tick);
		if (vm_exit_status) {
			assert(reply.status == FPLINUX_UI_DOCUMENT_ERROR &&
			       reply.error == EIO && !back_requests);
			screen = fplinux_ui_current(ui);
			assert(screen->alert &&
			       !strcmp(screen->title, "MIDlet stopped"));
			puts("MIDlet startup error reports document failure");
		} else {
			assert(reply.status == FPLINUX_UI_DOCUMENT_ACCEPTED &&
			       !reply.error && back_requests == 1);
			assert(fplinux_ui_current(ui) == screen);
			puts("successful MIDlet exit accepts document before the first screen");
		}
		return 0;
	}
	if (!strncmp(scenario, "replace-", 8) ||
	    !strncmp(scenario, "push-", 5)) {
		refused_navigation(ui);
		return 0;
	}
	/* The VM boundary presents a MIDlet screen over the production suite. */
	suite = stack[0];
	if (!strcmp(scenario, "jad-local"))
		assert(!strcmp(suite->title, "Named by JAD"));
	game = fplinux_ui_form_new(ui, "Running MIDlet");
	fplinux_ui_form_append_string(game, NULL, "Score: 42");
	fplinux_ui_replace(ui, game);
	game_depth = depth;
	if (!strcmp(scenario, "save-unpublished"))
		fail_file_sync = true;
	else if (!strcmp(scenario, "save-unsynced"))
		fail_directory_sync = true;
	fplinux_pm_app_loaded();
	assert(replies == 1 && reply.request_id == 17 &&
	       reply.status == FPLINUX_UI_DOCUMENT_ACCEPTED);
	if (!strcmp(scenario, "recent-read-error")) {
		screen = fplinux_ui_current(ui);
		assert(!reply.error && screen->alert &&
		       !strcmp(screen->title, "Cannot save") &&
		       !strcmp(screen->text, "Invalid settings"));
		puts("document accepted; Recent read error reported");
		return 0;
	}
	if (!strcmp(scenario, "origin-home") ||
	    !strcmp(scenario, "origin-recent") ||
	    !strcmp(scenario, "restart-home") ||
	    !strcmp(scenario, "restart-recent")) {
		bool recent = strstr(scenario, "recent") != NULL;
		const char *second = getenv("FPLINUX_PM_TEST_SECOND_JAR");
		struct fplinux_ui_event result_event = {
			.type = FPLINUX_UI_EVENT_DOCUMENT_RESULT,
			.document_result = { .request_id = 77,
					     .status =
						     FPLINUX_UI_DOCUMENT_ACCEPTED },
		};

		runtime.event(ui, &result_event, runtime.context);
		vm_exits = true;
		advance();
		assert(!tick && !back_requests);
		screen = fplinux_ui_current(ui);
		if (recent) {
			assert(!strcmp(screen->title, "Recent"));
			assert(!strcmp(screen->rows[screen->focused],
				       "Example suite"));
			command(FPLINUX_UI_COMMAND_BACK);
			screen = fplinux_ui_current(ui);
		}
		assert(!strcmp(screen->title, "phoneME"));
		assert(!strcmp(screen->rows[screen->focused],
			       recent ? "Recent" : "Open"));
		select_row(named_row("Open"));
		assert(picker_callback && second);
		picker_callback((struct fplinux_ui_file_picker *)&runtime,
				FPLINUX_UI_FILE_PICKER_SELECTED, second, 0,
				picker_context);
		assert(!strcmp(requested_path, second));
		result = document(18, second);
		assert(result.status == FPLINUX_UI_DOCUMENT_RESTART_REQUIRED);
		puts("MIDlet returns to its origin and can open another suite");
		return 0;
	}
	if (fail_file_sync || fail_directory_sync) {
		screen = fplinux_ui_current(ui);
		assert(screen->alert);
		assert(!strcmp(screen->title, fail_file_sync ?
						      "Cannot save" :
						      "Saving not confirmed"));
		assert(!strcmp(screen->text, "Storage input/output error"));
		puts(fail_file_sync ?
			     "unpublished save reports failure" :
			     "published save reports unconfirmed durability");
		return 0;
	}
	if (!strcmp(scenario, "chooser-start"))
		assert(!strcmp(running_class, "example.Second"));
	if (!strcmp(scenario, "game-profile-live-view")) {
		exercise_live_and_external_view(ui);
		return 0;
	}
	if (!strcmp(scenario, "soft-keys-settings-running")) {
		open_program_settings(ui);
		choose_soft_keys("Use default", "Motorola");
		screen = fplinux_ui_current(ui);
		assert(screen->alert &&
		       !strcmp(screen->title, "Restart program"));
		assert(!fplinux_pm_app_motorola_soft_keys());
		assert(starts == 1 && !destroys);
		return 0;
	}
	if (!strcmp(scenario, "vm-settings-override")) {
		open_program_settings(ui);
		select_row(named_row("JIT"));
		choose_vm_mode("Use default", "Interpreter");
		screen = fplinux_ui_current(ui);
		assert(screen->alert &&
		       !strcmp(screen->title, "Restart program"));
		assert(starts == 1 && !destroys);
	}
	if (!strcmp(scenario, "vm-settings-fault-program")) {
		open_program_settings(ui);
		select_row(named_row("JIT"));
		resolve_vm_save_fault(ui, true, true);
		assert(starts == 1 && !destroys);
	}
	if (!strcmp(scenario, "heap-settings-program")) {
		const char *selection =
			getenv("FPLINUX_PM_TEST_HEAP_SELECTION");

		assert(selection);
		open_program_settings(ui);
		choose_java_memory(selection);
		screen = fplinux_ui_current(ui);
		assert(screen->alert &&
		       !strcmp(screen->title, "Restart program"));
		assert(starts == 1 && !destroys);
	}
	if (!strncmp(scenario, "settings-save-", 14)) {
		struct fplinux_ui_event activation = {
			.type = FPLINUX_UI_EVENT_ACTIVATION,
			.activation = FPLINUX_UI_ACTIVATION_OPEN,
		};
		struct fplinux_ui_view_settings settings;
		struct fplinux_ui_prefs *disk;
		bool unpublished =
			!strcmp(scenario, "settings-save-unpublished");
		struct fplinux_ui_view_settings defaults =
			fplinux_ui_view_settings_defaults();
		size_t stored_length;

		runtime.event(ui, &activation, runtime.context);
		open_global_settings();
		fail_file_sync = unpublished;
		fail_directory_sync = !unpublished;
		choose_setting(0, 2);
		assert(fplinux_ui_current(ui)->alert);
		assert(fplinux_ui_pop(ui));
		choose_setting(1, 1);
		assert(fplinux_ui_current(ui)->alert);
		assert(fplinux_ui_pop(ui));
		choose_setting(2, 3);
		screen = fplinux_ui_current(ui);
		assert(screen->alert &&
		       !strcmp(screen->title, unpublished ?
						      "Cannot save" :
						      "Saving not confirmed"));
		assert(!strcmp(screen->text, "Storage input/output error"));
		settings = fplinux_pm_app_view_settings();
		assert(settings.scale == FPLINUX_RGB565_INTEGER &&
		       settings.rotation == FPLINUX_RGB565_ROTATE_90);
		int width, height;

		assert(!fplinux_pm_app_fixed_canvas_size(&width, &height));
		disk = fplinux_ui_prefs_open_directory(
			getenv("FPLINUX_PM_TEST_ROOT"));
		assert(disk);
		if (unpublished) {
			assert(!fplinux_ui_prefs_get_cbor(disk, "view-settings",
							  &stored_length));
			assert(errno == ENOENT);
		} else {
			assert(fplinux_ui_view_settings_load(&settings, disk,
							     &defaults));
			assert(fplinux_ui_view_settings_has_override(
				disk, FPLINUX_UI_VIEW_SCALE));
			assert(fplinux_ui_view_settings_has_override(
				disk, FPLINUX_UI_VIEW_ROTATION));
			assert(settings.scale == FPLINUX_RGB565_INTEGER &&
			       settings.rotation == FPLINUX_RGB565_ROTATE_90);
		}
		fplinux_ui_prefs_close(disk);
		assert(fplinux_ui_pop(ui));
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->status, "Unsaved"));
		assert(!strcmp(screen->details[0], "Integer") &&
		       !strcmp(screen->details[1], "90°") &&
		       !strcmp(screen->details[2], "176x208"));
		fail_file_sync = fail_directory_sync = false;
		choose_setting(2, 3);
		assert(fplinux_ui_current(ui)->alert &&
		       !strcmp(fplinux_ui_current(ui)->title,
			       "Restart program"));
		assert(fplinux_ui_pop(ui));
		assert(!fplinux_ui_current(ui)->status[0]);
		choose_setting(2, 3);
		assert(!fplinux_ui_current(ui)->alert);
		disk = fplinux_ui_prefs_open_directory(
			getenv("FPLINUX_PM_TEST_ROOT"));
		assert(disk &&
		       fplinux_ui_prefs_get_int(disk, "canvas-size", 0) == 3);
		assert(fplinux_ui_view_settings_load(&settings, disk,
						     &defaults));
		assert(fplinux_ui_view_settings_has_override(
			disk, FPLINUX_UI_VIEW_SCALE));
		assert(fplinux_ui_view_settings_has_override(
			disk, FPLINUX_UI_VIEW_ROTATION));
		assert(settings.scale == FPLINUX_RGB565_INTEGER &&
		       settings.rotation == FPLINUX_RGB565_ROTATE_90);
		fplinux_ui_prefs_close(disk);
		command(FPLINUX_UI_COMMAND_BACK);
		command(FPLINUX_UI_COMMAND_BACK);
		screen = fplinux_ui_current(ui);
		screen->focused = 2;
		screen->command(ui, screen, FPLINUX_UI_SELECT_COMMAND,
				screen->context);
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->title, "Recent") &&
		       screen->row_count == 1);
		named_screen_command("Remove");
		assert(!screen->row_count);
		command(FPLINUX_UI_COMMAND_BACK);
		open_global_settings();
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->details[0], "Integer") &&
		       !strcmp(screen->details[1], "90°") &&
		       !strcmp(screen->details[2], "176x208"));
		puts("settings remain consistent after save warning and Recent save");
		return 0;
	}
	if (!strcmp(scenario, "recent-remove-last")) {
		struct fplinux_ui_event activation = {
			.type = FPLINUX_UI_EVENT_ACTIVATION,
			.activation = FPLINUX_UI_ACTIVATION_OPEN,
		};

		runtime.event(ui, &activation, runtime.context);
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->rows[2], "Recent"));
		screen->focused = 2;
		screen->command(ui, screen, FPLINUX_UI_SELECT_COMMAND,
				screen->context);
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->title, "Recent") &&
		       screen->row_count == 1);
		assert(has_remove(screen));
		named_screen_command("Remove");
		assert(!screen->row_count && !has_remove(screen));
		assert(starts == 1 && !destroys);
		puts("removing last Recent entry removes its action");
		return 0;
	}
	if (!strcmp(scenario, "vm-post-slice-delay")) {
		timer_clock_ms = 1000;
		vm_work_ms = 11;
		vm_delay_ms = 30;
		advance();
		assert(!tick->paused &&
		       tick->last_run_ms + tick->period_ms == 1041);
		puts("VM timer starts its delay after the completed slice");
	} else if (!strcmp(scenario, "task-close")) {
		enum fplinux_ui_close_response response;

		ui->lifecycle = FPLINUX_UI_BACKGROUND;
		send_event(FPLINUX_UI_EVENT_LIFECYCLE);
		advance();
		response = ui->close ? ui->close(ui, ui->close_context) :
				       FPLINUX_UI_CLOSE_READY;
		assert(response == FPLINUX_UI_CLOSE_READY && !destroys);
		assert(depth == game_depth && fplinux_ui_current(ui) == game);
		puts("confirmed task close needs no second decision");
	} else if (!strcmp(scenario, "home-resume")) {
		ui->lifecycle = FPLINUX_UI_BACKGROUND;
		send_event(FPLINUX_UI_EVENT_LIFECYCLE);
		advance();
		assert(tick->paused && hide_events == 1);
		ui->lifecycle = FPLINUX_UI_FOREGROUND;
		send_event(FPLINUX_UI_EVENT_LIFECYCLE);
		assert(!tick->paused && show_events == 1 && starts == 1);
		puts("Home freezes VM; Resume continues same VM");
	} else if (!strcmp(scenario, "tile-continue") ||
		   !strcmp(scenario, "tile-icon") ||
		   !strcmp(scenario, "tile-resize") ||
		   !strcmp(scenario, "tile-picker-cancel")) {
		struct fplinux_ui_event activation = {
			.type = FPLINUX_UI_EVENT_ACTIVATION,
			.activation = FPLINUX_UI_ACTIVATION_OPEN,
		};

		runtime.event(ui, &activation, runtime.context);
		screen = fplinux_ui_current(ui);
		assert(!strcmp(screen->rows[0], "Continue"));
		assert(!strcmp(screen->rows[1], "Open"));
		if (!strcmp(scenario, "tile-icon"))
			assert(screen->icons[0]);
		if (!strcmp(scenario, "tile-resize")) {
			fplinux_pm_app_set_resize_handler(
				resized, &resize_notifications);
			send_event(FPLINUX_UI_EVENT_RESIZE);
			assert(!resize_notifications);
		}
		advance();
		assert(tick->paused && hide_events == 1);
		if (!strcmp(scenario, "tile-picker-cancel")) {
			screen->focused = 1;
			screen->command(ui, screen, FPLINUX_UI_SELECT_COMMAND,
					screen->context);
			assert(picker_callback);
			picker_callback(
				(struct fplinux_ui_file_picker *)&runtime,
				FPLINUX_UI_FILE_PICKER_CANCELLED, NULL, 0,
				picker_context);
			assert(!destroys && starts == 1 &&
			       fplinux_ui_current(ui) == screen);
			screen->focused = 0;
		}
		screen->command(ui, screen, FPLINUX_UI_SELECT_COMMAND,
				screen->context);
		assert(fplinux_ui_current(ui) == game);
		assert(!tick->paused && show_events == 1 && starts == 1);
		if (!strcmp(scenario, "tile-resize")) {
			assert(resize_notifications == 1);
			fplinux_pm_app_set_resize_handler(NULL, NULL);
			puts("Continue resynchronizes the guest surface after home resize");
			return 0;
		}
		if (!strcmp(scenario, "tile-icon")) {
			puts("Continue shows the running MIDlet icon");
			return 0;
		}
		puts(!strcmp(scenario, "tile-picker-cancel") ?
			     "picker cancellation preserves VM; Continue resumes it" :
			     "tile opens home; Continue resumes same VM");
	} else if (!strncmp(scenario, "self-replace-", 13)) {
		struct fplinux_ui_event activation = {
			.type = FPLINUX_UI_EVENT_ACTIVATION,
			.activation = FPLINUX_UI_ACTIVATION_OPEN,
		};
		const char *second = getenv("FPLINUX_PM_TEST_SECOND_JAR");
		bool cancel = !strcmp(scenario, "self-replace-cancel");

		runtime.event(ui, &activation, runtime.context);
		select_row(named_row("Recent"));
		select_row(named_row("Other suite"));
		assert(requested_origin == 2 &&
		       !strcmp(requested_path, second));
		result = document(18, second);
		assert(result.status == FPLINUX_UI_DOCUMENT_WAIT);
		command(cancel ? FPLINUX_UI_COMMAND_CANCEL :
				 FPLINUX_UI_COMMAND_OK);
		assert(reply.request_id == 18 &&
		       reply.status ==
			       (cancel ? FPLINUX_UI_DOCUMENT_CANCELLED :
					 FPLINUX_UI_DOCUMENT_RESTART_REQUIRED));
		assert(starts == 1 && !destroys);
		if (cancel) {
			screen = fplinux_ui_current(ui);
			assert(!strcmp(screen->title, "Recent"));
			assert(!strcmp(screen->rows[screen->focused],
				       "Other suite"));
		}
		puts(cancel ? "replacement cancel keeps Recent selection" :
			      "self replacement retains Recent origin");
		return 0;
	} else if (!strncmp(scenario, "restart-", 8)) {
		result = document(18, getenv("FPLINUX_PM_TEST_SECOND_JAR"));
		if (!strncmp(scenario, "restart-missing-class", 21)) {
			assert(result.status == FPLINUX_UI_DOCUMENT_ERROR &&
			       result.error == ENOEXEC);
			assert(starts == 1 && !destroys && !tick->paused &&
			       fplinux_ui_current(ui) == game);
			puts("missing MIDlet class preserves current VM");
			return 0;
		}
		if (!strcmp(scenario, "restart-invalid")) {
			assert(result.status == FPLINUX_UI_DOCUMENT_ERROR);
			assert(starts == 1 && !destroys &&
			       !strcmp(running_jar, jar));
			puts("invalid replacement preserves current VM");
			return 0;
		}
		assert(result.status == FPLINUX_UI_DOCUMENT_WAIT);
		assert(tick->paused);
		assert(depth == game_depth + 1);
		if (!strcmp(scenario, "restart-cancel")) {
			command(FPLINUX_UI_COMMAND_CANCEL);
			assert(reply.request_id == 18 &&
			       reply.status == FPLINUX_UI_DOCUMENT_CANCELLED &&
			       !tick->paused);
			assert(starts == 1 && !destroys &&
			       !strcmp(running_jar, jar));
			assert(depth == game_depth &&
			       fplinux_ui_current(ui) == game);
			assert(stack[0] == suite &&
			       !strcmp(suite->title, "First"));
			assert(!strcmp(game->title, "Running MIDlet"));
			assert(!strcmp(game->text, "Score: 42"));
			puts("one close confirmation; Cancel preserves current VM");
			return 0;
		}
		command(FPLINUX_UI_COMMAND_OK);
		assert(reply.request_id == 18 &&
		       reply.status == FPLINUX_UI_DOCUMENT_RESTART_REQUIRED);
		puts("one close confirmation; ready for process restart");
	} else if (!strcmp(scenario, "picker-single")) {
		puts("picker routes JAR to the document handler; one VM started");
	} else {
		puts("first MIDlet screen accepts document; one VM started");
	}
	send_event(FPLINUX_UI_EVENT_CLOSE);
	assert(destroys == 1 && vm_state == FPLINUX_PM_VM_EXITED);
	return 0;
}
