/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <libintl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fplinux-language.h"
#include "fplinux-ui-prefs.h"
#include "fplinux-ui.h"

#include <lvgl/lvgl.h>

char *__real_libintl_bindtextdomain(const char *domain, const char *directory);
struct fplinux_storage_result
__real_fplinux_ui_prefs_save(struct fplinux_ui_prefs *prefs);
bool __real_fplinux_language_load(const char *directory, const char *code,
				  struct fplinux_language *language);
int radio_test_socket_fd(void);

int __real_poll(struct pollfd *descriptors, nfds_t count, int timeout);

/*
 * Test-only ordering gate. The peer waits for this notification and only
 * then queues a session message and the radio reply, so __real_poll sees
 * both descriptors ready in one pass. Inert unless the peer sets the env.
 */
int __wrap_poll(struct pollfd *descriptors, nfds_t count, int timeout)
{
	static bool gated;
	const char *enabled = getenv("FPLINUX_RADIO_POLL_GATE");
	const char *notify = getenv("FPLINUX_RADIO_POLL_NOTIFY_FD");
	const char *release = getenv("FPLINUX_RADIO_POLL_RELEASE_FD");
	int radio = radio_test_socket_fd();

	if (!gated && enabled && notify && release && radio >= 0) {
		for (nfds_t i = 0; i < count; ++i) {
			char byte = 1;

			if (descriptors[i].fd != radio ||
			    !(descriptors[i].events & POLLIN))
				continue;
			gated = true;
			assert(write(atoi(notify), &byte, 1) == 1);
			assert(read(atoi(release), &byte, 1) == 1);
			break;
		}
	}
	return __real_poll(descriptors, count, timeout);
}

char *__wrap_libintl_bindtextdomain(const char *domain, const char *directory)
{
	const char *catalogues = getenv("FPLINUX_UI_LOCALE_DIRECTORY");

	return __real_libintl_bindtextdomain(domain, catalogues ? catalogues :
								  directory);
}

bool __wrap_fplinux_language_load(const char *directory, const char *code,
				  struct fplinux_language *language)
{
	const char *languages = getenv("FPLINUX_RADIO_LANGUAGE_DIRECTORY");

	return __real_fplinux_language_load(
		languages && !strcmp(directory, FPLINUX_LANGUAGE_DIRECTORY) ?
			languages :
			directory,
		code, language);
}

/* A test-only object-tree snapshot for objective geometry checks. */
static void json_text(FILE *file, const char *text)
{
	fputc('"', file);
	for (const unsigned char *cursor = (const unsigned char *)text;
	     cursor && *cursor; ++cursor) {
		if (*cursor == '"' || *cursor == '\\')
			fprintf(file, "\\%c", *cursor);
		else if (*cursor < 0x20)
			fprintf(file, "\\u%04x", *cursor);
		else
			fputc(*cursor, file);
	}
	fputc('"', file);
}

static int dump_object(FILE *file, lv_obj_t *object, int parent, int *next)
{
	lv_area_t area;
	const lv_font_t *font;
	const char *text = NULL;
	lv_point_t text_size = { 0, 0 };
	bool label = lv_obj_check_type(object, &lv_label_class);
	int id;

	if (lv_obj_is_hidden(object))
		return -1;
	lv_obj_get_coords(object, &area);
	font = lv_obj_get_style_text_font(object, 0);
	if (label) {
		text = lv_label_get_text(object);
		if (text && text[0])
			lv_text_get_size(&text_size, text, font, 0, 0,
					 LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	}
	id = (*next)++;
	fprintf(file,
		"%s{\"id\":%d,\"parent\":%d,\"label\":%s,"
		"\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,"
		"\"radius\":%d,\"border\":%d,"
		"\"font_line\":%d,\"text_w\":%d,\"text_h\":%d,\"text\":",
		*next > 1 ? "," : "", id, parent, label ? "true" : "false",
		area.x1, area.y1, area.x2 - area.x1 + 1, area.y2 - area.y1 + 1,
		lv_obj_get_style_radius(object, 0),
		lv_obj_get_style_border_width(object, 0),
		font ? lv_font_get_line_height(font) : 0, text_size.x,
		text_size.y);
	json_text(file, text ? text : "");
	fputc('}', file);
	return id;
}

static void dump_children(FILE *file, lv_obj_t *object, int parent, int *next)
{
	uint32_t count = lv_obj_get_child_count(object);

	for (uint32_t i = 0; i < count; ++i) {
		lv_obj_t *child = lv_obj_get_child(object, (int32_t)i);
		int id = dump_object(file, child, parent, next);

		if (id < 0)
			continue;
		dump_children(file, child, id, next);
	}
}

static void write_metrics(struct fplinux_ui *ui)
{
	const char *path = getenv("FPLINUX_RADIO_METRICS_FILE");
	lv_obj_t *screen;
	char temporary[512];
	FILE *file;
	int next = 0;

	if (!path)
		return;
	if (snprintf(temporary, sizeof(temporary), "%s.tmp", path) >=
	    (int)sizeof(temporary))
		return;
	file = fopen(temporary, "w");
	if (!file)
		return;
	screen = lv_display_get_screen_active(lv_display_get_default());
	fprintf(file, "{\"surface\":{\"w\":%d,\"h\":%d},\"objects\":[",
		fplinux_ui_width(ui), fplinux_ui_height(ui));
	if (screen)
		dump_children(file, screen, -1, &next);
	fprintf(file, "]}\n");
	if (fclose(file) == 0)
		rename(temporary, path);
}

static struct fplinux_ui *metrics_ui;
static lv_timer_t *metrics_timer;

static void metrics_timer_cb(lv_timer_t *timer)
{
	(void)timer;
	if (metrics_ui)
		write_metrics(metrics_ui);
}

int __real_fplinux_ui_run(struct fplinux_ui *ui);

int __wrap_fplinux_ui_run(struct fplinux_ui *ui)
{
	int result;

	if (getenv("FPLINUX_RADIO_METRICS_FILE")) {
		metrics_ui = ui;
		metrics_timer = lv_timer_create(metrics_timer_cb, 100, NULL);
	}
	result = __real_fplinux_ui_run(ui);
	if (metrics_timer) {
		lv_timer_delete(metrics_timer);
		metrics_timer = NULL;
	}
	metrics_ui = NULL;
	return result;
}

struct fplinux_storage_result
__wrap_fplinux_ui_prefs_save(struct fplinux_ui_prefs *prefs)
{
	const char *unsynced = getenv("FPLINUX_RADIO_SAVE_UNSYNCED");
	const char *marker = getenv("FPLINUX_RADIO_SAVE_FAILURE");

	if (unsynced && access(unsynced, F_OK) == 0)
		return (struct fplinux_storage_result){
			.state = FPLINUX_STORAGE_PUBLISHED_UNSYNCED,
			.error = EIO,
		};
	if (marker && access(marker, F_OK) == 0)
		return (struct fplinux_storage_result){
			.state = FPLINUX_STORAGE_UNPUBLISHED,
			.error = EIO,
		};
	return __real_fplinux_ui_prefs_save(prefs);
}
