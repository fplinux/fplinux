/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "apidemo-observer.h"
#include "fplinux-ui-profile.h"
#include "screen-frame.h"
#include "ui-frame-peer.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <json-c/json.h>
#include <linux/input-event-codes.h>
#include <lvgl/lvgl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

struct capture {
	struct fplinux_ui_frame_peer peer;
	struct apidemo_frame_observation frame;
	int listener;
	int session;
	int observer;
	int frame_observer;
	pid_t application;
	uint32_t serial;
	char **arguments;
	const char *directory;
	const char *locale;
	const char *theme;
	char left[FPLINUX_UI_SESSION_TEXT_BYTES];
	char centre[FPLINUX_UI_SESSION_TEXT_BYTES];
	char right[FPLINUX_UI_SESSION_TEXT_BYTES];
	bool legends_seen;
	unsigned int alerts;
};

static int dimension(const char *text)
{
	char *end;
	long value = strtol(text, &end, 10);

	assert(*text && !*end && value > 0 && value <= 1024);
	return (int)value;
}

static void wait_frame(struct capture *capture, unsigned int previous)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;

	while ((capture->peer.commits <= previous ||
		capture->peer.configure_pending) &&
	       fplinux_ui_frame_now_ms() < deadline)
		fplinux_ui_frame_pump(&capture->peer);
	assert(capture->peer.commits > previous &&
	       !capture->peer.configure_pending);
}

static struct apidemo_observation
wait_observation(struct capture *capture, enum apidemo_observation_kind kind,
		 const char *expected)
{
	for (;;) {
		struct apidemo_observation observation;
		const char *text;

		fplinux_ui_frame_wait_readable(&capture->peer,
					       capture->observer);
		assert(recv(capture->observer, &observation,
			    sizeof(observation),
			    0) == (ssize_t)sizeof(observation));
		if (observation.kind == APIDEMO_ALERT)
			++capture->alerts;
		text = kind == APIDEMO_LABEL ? observation.text :
					       observation.title;
		if (observation.kind == kind &&
		    (kind == APIDEMO_LABEL && !expected[0] ?
			     !strcmp(observation.title, "Raw text") &&
				     !text[0] :
			     strstr(text, expected) != NULL)) {
			printf("apidemo-observed %d: %s\n", kind, expected);
			return observation;
		}
	}
}

static void send_press(struct capture *capture, unsigned int code)
{
	fplinux_ui_frame_send_key(&capture->peer.keyboards[1], code, true);
	fplinux_ui_frame_send_key(&capture->peer.keyboards[1], code, false);
}

static void press(struct capture *capture, unsigned int code)
{
	unsigned int previous = capture->peer.commits;

	send_press(capture, code);
	wait_frame(capture, previous);
}

static void tap_character(struct capture *capture, unsigned int digit,
			  unsigned int taps)
{
	for (unsigned int index = 0; index < taps; ++index)
		send_press(capture, digit);
	/* Commit now so another character on the same key starts a new cycle. */
	press(capture, KEY_RIGHT);
}

static void type_uppercase(struct capture *capture, const char *text)
{
	static const char *const letters[] = {
		"ABC", "DEF", "GHI", "JKL", "MNO", "PQRS", "TUV", "WXYZ",
	};

	press(capture, KEY_NUMERIC_POUND);
	press(capture, KEY_NUMERIC_POUND);
	for (; *text; ++text) {
		unsigned int digit;
		const char *letter = NULL;

		if (*text == ' ') {
			tap_character(capture, KEY_NUMERIC_0, 1);
			continue;
		}
		if (*text == '_') {
			/* The punctuation key cycles to underscore on tap 14. */
			tap_character(capture, KEY_NUMERIC_1, 14);
			continue;
		}
		for (digit = 0; digit < sizeof(letters) / sizeof(letters[0]);
		     ++digit) {
			letter = strchr(letters[digit], *text);
			if (letter)
				break;
		}
		assert(letter);
		tap_character(capture, KEY_NUMERIC_2 + digit,
			      (unsigned int)(letter - letters[digit]) + 1);
	}
	/* The retained field starts the next input in sentence case again. */
	press(capture, KEY_NUMERIC_POUND);
}

static void redraw(struct capture *capture)
{
	struct fplinux_ui_session_message setting = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.applied = true,
		.serial = ++capture->serial,
		.setting = { .kind = FPLINUX_UI_SETTING_THEME,
			     .operation = FPLINUX_UI_SETTING_RESULT,
			     .value.theme =
				     !strcmp(capture->theme, "dark") ?
					     FPLINUX_UI_SESSION_THEME_DARK :
					     FPLINUX_UI_SESSION_THEME_LIGHT },
	};

	assert(fplinux_ui_session_send(capture->session, &setting));
	for (;;) {
		struct fplinux_ui_session_message message =
			fplinux_ui_frame_wait_message(&capture->peer,
						      capture->session);

		assert(message.type != FPLINUX_UI_SESSION_EXIT);
		if (message.type == FPLINUX_UI_SESSION_SOFTKEYS) {
			strcpy(capture->left, message.left);
			strcpy(capture->centre, message.centre);
			strcpy(capture->right, message.right);
			capture->legends_seen = true;
		}
		if (message.type == FPLINUX_UI_SESSION_REDRAW_ACK) {
			assert(message.serial == setting.serial);
			fplinux_ui_frame_wait_readable(&capture->peer,
						       capture->frame_observer);
			assert(recv(capture->frame_observer, &capture->frame,
				    sizeof(capture->frame),
				    0) == (ssize_t)sizeof(capture->frame));
			assert(capture->frame.serial == setting.serial);
			return;
		}
	}
}

static void activate(struct capture *capture,
		     enum fplinux_ui_session_activation activation)
{
	const struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_ACTIVATION,
		.serial = ++capture->serial,
		.activation = activation,
	};
	unsigned int previous = capture->peer.commits;

	assert(fplinux_ui_session_send(capture->session, &request));
	for (;;) {
		struct fplinux_ui_session_message reply =
			fplinux_ui_frame_wait_message(&capture->peer,
						      capture->session);

		assert(reply.type != FPLINUX_UI_SESSION_EXIT);
		if (reply.type == FPLINUX_UI_SESSION_SOFTKEYS) {
			strcpy(capture->left, reply.left);
			strcpy(capture->centre, reply.centre);
			strcpy(capture->right, reply.right);
			capture->legends_seen = true;
		}
		if (reply.type == FPLINUX_UI_SESSION_ACTIVATION_ACK) {
			assert(reply.serial == request.serial);
			assert(capture->peer.commits > previous);
			return;
		}
	}
}

static struct json_object *rectangle_json(struct apidemo_rectangle rectangle)
{
	struct json_object *array = json_object_new_array();

	json_object_array_add(array, json_object_new_int(rectangle.left));
	json_object_array_add(array, json_object_new_int(rectangle.top));
	json_object_array_add(array, json_object_new_int(rectangle.width));
	json_object_array_add(array, json_object_new_int(rectangle.height));
	return array;
}

static void save_geometry(struct capture *capture, const char *name)
{
	struct json_object *root = json_object_new_object();
	struct json_object *images = json_object_new_array();
	struct json_object *menu = json_object_new_array();
	struct json_object *canvas_objects = json_object_new_array();
	struct json_object *legends = json_object_new_array();
	char path[512];

	json_object_object_add(root, "picker",
			       rectangle_json(capture->frame.picker));
	for (size_t index = 0; index < capture->frame.image_count; ++index) {
		const struct apidemo_image_observation *image =
			&capture->frame.images[index];
		struct json_object *entry = json_object_new_object();
		struct json_object *source = json_object_new_array();

		json_object_object_add(entry, "bounds",
				       rectangle_json(image->bounds));
		json_object_object_add(entry, "frame",
				       rectangle_json(image->frame));
		json_object_object_add(entry, "viewport",
				       rectangle_json(image->viewport));
		json_object_array_add(source,
				      json_object_new_int(image->source_width));
		json_object_array_add(
			source, json_object_new_int(image->source_height));
		json_object_object_add(entry, "source", source);
		json_object_array_add(images, entry);
	}
	for (size_t index = 0; index < capture->frame.menu_count; ++index) {
		const struct apidemo_menu_observation *row =
			&capture->frame.menu[index];
		struct json_object *entry = json_object_new_object();
		char alpha[sizeof(row->alpha) * 2 + 1];
		size_t pixels =
			(size_t)row->icon_width * (size_t)row->icon_height;

		for (size_t pixel = 0; pixel < pixels; ++pixel)
			snprintf(alpha + 2 * pixel, 3, "%02x",
				 row->alpha[pixel]);
		alpha[2 * pixels] = '\0';

		json_object_object_add(entry, "text",
				       json_object_new_string(row->text));
		json_object_object_add(entry, "bounds",
				       rectangle_json(row->bounds));
		json_object_object_add(entry, "icon",
				       json_object_new_boolean(row->icon));
		json_object_object_add(entry, "alpha",
				       json_object_new_string(alpha));
		json_object_array_add(menu, entry);
	}
	json_object_object_add(root, "images", images);
	json_object_object_add(root, "menu", menu);
	json_object_object_add(root, "canvas",
			       rectangle_json(capture->frame.canvas));
	for (size_t index = 0; index < capture->frame.canvas_object_count;
	     ++index) {
		const struct apidemo_canvas_object_observation *item =
			&capture->frame.canvas_objects[index];
		struct json_object *entry = json_object_new_object();
		struct json_object *padding = json_object_new_array();

		json_object_object_add(entry, "parent",
				       json_object_new_int(item->parent));
		json_object_object_add(entry, "bounds",
				       rectangle_json(item->bounds));
		json_object_object_add(entry, "content",
				       rectangle_json(item->content));
		json_object_object_add(entry, "border",
				       json_object_new_int(item->border));
		for (size_t side = 0; side < 4; ++side)
			json_object_array_add(
				padding,
				json_object_new_int(item->padding[side]));
		json_object_object_add(entry, "padding", padding);
		json_object_object_add(entry, "scroll_y",
				       json_object_new_int(item->scroll_y));
		json_object_object_add(entry, "line_height",
				       json_object_new_int(item->line_height));
		json_object_object_add(entry, "max_height",
				       json_object_new_int(item->max_height));
		json_object_object_add(entry, "text",
				       json_object_new_string(item->text));
		json_object_array_add(canvas_objects, entry);
	}
	json_object_object_add(root, "canvas_objects", canvas_objects);
	for (int slot = 0; slot < 3; ++slot)
		json_object_array_add(
			legends,
			json_object_new_string(capture->frame.legends[slot]));
	json_object_object_add(root, "legends", legends);
	json_object_object_add(root, "legend_bar",
			       rectangle_json(capture->frame.legend_bar));
	json_object_object_add(
		root, "legends_fit",
		json_object_new_boolean(capture->frame.legends_fit));
	assert(snprintf(path, sizeof(path), "%s/%s.json", capture->directory,
			name) < (int)sizeof(path));
	assert(json_object_to_file_ext(path, root, JSON_C_TO_STRING_PRETTY) ==
	       0);
	json_object_put(root);
}

static void save_frame(struct capture *capture, const char *name)
{
	char path[512];

	redraw(capture);
	assert(snprintf(path, sizeof(path), "%s/%s.rgb565", capture->directory,
			name) < (int)sizeof(path));
	assert(screen_frame_write(path, capture->peer.pixels,
				  capture->peer.width, capture->peer.height,
				  capture->peer.width *
					  sizeof(*capture->peer.pixels)));
	printf("%s: %dx%d\n", name, capture->peer.width, capture->peer.height);
	save_geometry(capture, name);
}

static void start(struct capture *capture, const char *input_locale)
{
	char **arguments = capture->arguments;
	struct fplinux_ui_session_message config = {
		.type = FPLINUX_UI_SESSION_CONFIG,
		.mode = FPLINUX_UI_SESSION_INTEGRATED,
		.theme = FPLINUX_UI_SESSION_THEME_DARK,
		.screen_width = dimension(arguments[1]),
		.screen_height = dimension(arguments[2]),
		.audio_available = strncmp(arguments[8], "limited-", 8) != 0,
		.vibration = !strcmp(arguments[8], "limited-motor"),
	};
	const struct fplinux_ui_profile_spec *profile = fplinux_ui_profile_spec(
		fplinux_ui_profile_for_screen(config.screen_width,
					      config.screen_height));
	struct fplinux_ui_session_message hello;
	int wayland[2], observer[2], frame_observer[2];
	int buffer_bytes = 1024 * 1024;

	assert(profile);
	config.theme = !strcmp(capture->theme, "light") ?
			       FPLINUX_UI_SESSION_THEME_LIGHT :
			       FPLINUX_UI_SESSION_THEME_DARK;
	capture->alerts = 0;
	capture->centre[0] = '\0';
	capture->right[0] = '\0';
	capture->legends_seen = false;
	capture->frame = (struct apidemo_frame_observation){ 0 };
	capture->listener = fplinux_ui_frame_listen_session(arguments[5]);
	fplinux_ui_frame_socketpair(wayland);
	assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, observer) == 0);
	assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, frame_observer) == 0);
	assert(setsockopt(observer[1], SOL_SOCKET, SO_SNDBUF, &buffer_bytes,
			  sizeof(buffer_bytes)) == 0);
	capture->application = fork();
	assert(capture->application >= 0);
	if (!capture->application) {
		char descriptor[32], state[512], catalogues[512],
			failure_path[512];
		const char *slash = strrchr(arguments[3], '/');
		const char *language = !strcmp(capture->locale, "ru") ?
					       "ru_RU.UTF-8" :
					       "en_US.UTF-8";

		assert(slash);
		close(capture->listener);
		close(wayland[0]);
		close(observer[0]);
		close(frame_observer[0]);
		fplinux_ui_frame_client_environment(wayland[1], arguments[5]);
		snprintf(descriptor, sizeof(descriptor), "%d", observer[1]);
		assert(setenv("FPLINUX_APIDEMO_OBSERVER_FD", descriptor, 1) ==
		       0);
		snprintf(descriptor, sizeof(descriptor), "%d",
			 frame_observer[1]);
		assert(setenv("FPLINUX_APIDEMO_FRAME_FD", descriptor, 1) == 0);
		assert(snprintf(state, sizeof(state), "%s/state",
				capture->directory) < (int)sizeof(state));
		assert(snprintf(catalogues, sizeof(catalogues), "%.*s/locale",
				(int)(slash - arguments[3]),
				arguments[3]) < (int)sizeof(catalogues));
		assert(setenv("FPLINUX_APIDEMO_LOCALE_DIR", catalogues, 1) ==
		       0);
		assert(snprintf(catalogues, sizeof(catalogues),
				"%.*s/icons/usr/share/fplinux/glyphs",
				(int)(slash - arguments[3]),
				arguments[3]) < (int)sizeof(catalogues));
		if (access(catalogues, R_OK) == 0)
			assert(setenv("FPLINUX_NATIVE_GLYPHS", catalogues, 1) ==
			       0);
		assert(setenv("XDG_STATE_HOME", state, 1) == 0);
		assert(snprintf(failure_path, sizeof(failure_path),
				"%s/save-failure", capture->directory) <
		       (int)sizeof(failure_path));
		assert(setenv("FPLINUX_APIDEMO_SAVE_FAILURE", failure_path,
			      1) == 0);
		assert(setenv("LANG", language, 1) == 0);
		assert(setenv("LC_ALL", language, 1) == 0);
		assert(unsetenv("LANGUAGE") == 0);
		execl(arguments[3], arguments[3], (char *)NULL);
		_exit(127);
	}
	close(wayland[1]);
	close(observer[1]);
	close(frame_observer[1]);
	capture->observer = observer[0];
	capture->frame_observer = frame_observer[0];
	fplinux_ui_frame_init(&capture->peer, wayland[0], config.screen_width,
			      config.screen_height - profile->status_height -
				      profile->softkey_height,
			      arguments[4]);
	capture->session = fplinux_ui_frame_accept_session(&capture->peer,
							   capture->listener);
	hello = fplinux_ui_frame_wait_message(&capture->peer, capture->session);
	assert(hello.type == FPLINUX_UI_SESSION_HELLO);
	assert(!strcmp(hello.app_id, "org.fplinux.example.apidemo"));
	strcpy(config.locale, capture->locale);
	strcpy(config.input_locale, input_locale);
	assert(fplinux_ui_session_send(capture->session, &config));
	wait_observation(capture, APIDEMO_LIST,
			 !strcmp(capture->locale, "ru") ? "Демо API" :
							  "API Demos");
	wait_frame(capture, 0);
	assert(capture->peer.keyboards[1].keyboard);
	fplinux_ui_frame_focus_keyboard(&capture->peer.keyboards[1]);
}

static void close_and_reap(struct capture *capture)
{
	struct fplinux_ui_session_message close_message = {
		.type = FPLINUX_UI_SESSION_CLOSE,
	};
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;
	pid_t finished;
	int status;

	strcpy(close_message.reason, "capture-complete");
	assert(fplinux_ui_session_send(capture->session, &close_message));
	do {
		fplinux_ui_frame_pump(&capture->peer);
		finished = waitpid(capture->application, &status, WNOHANG);
		assert(finished >= 0);
	} while (!finished && fplinux_ui_frame_now_ms() < deadline);
	assert(finished == capture->application);
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	close(capture->observer);
	close(capture->frame_observer);
	close(capture->session);
	close(capture->listener);
	fplinux_ui_frame_cleanup(&capture->peer);
	assert(unlink(capture->arguments[5]) == 0);
}

static void search_query(struct capture *capture, const char *query,
			 const char *title, enum apidemo_observation_kind kind)
{
	char results[128];

	type_uppercase(capture, query);
	press(capture, KEY_OK);
	snprintf(results, sizeof(results),
		 !strcmp(capture->locale, "ru") ? "Поиск: %s" : "Search: %s",
		 query);
	wait_observation(capture, APIDEMO_LIST, results);
	press(capture, KEY_OK);
	wait_observation(capture, kind, title);
}

static void open_search(struct capture *capture, const char *query,
			const char *title, enum apidemo_observation_kind kind)
{
	start(capture, "en");
	press(capture, KEY_F13);
	wait_observation(capture, APIDEMO_FORM,
			 !strcmp(capture->locale, "ru") ? "Поиск" : "Search");
	search_query(capture, query, title, kind);
}

/* The preceding demo has returned to its results; reuse the search editor. */
static void next_demo(struct capture *capture, const char *previous_query,
		      const char *query, const char *title,
		      enum apidemo_observation_kind kind)
{
	press(capture, KEY_F14);
	for (size_t index = 0; index < strlen(previous_query); ++index)
		press(capture, KEY_F14);
	search_query(capture, query, title, kind);
}

static void catalogue_and_virtual(struct capture *capture)
{
	struct apidemo_observation selected;

	start(capture, "en");
	save_frame(capture, "apidemo-catalogue");
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LIST, "Lists");
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LIST, "Exclusive list");
	press(capture, KEY_F14);
	/* Returning preserves the category's focused example. */
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LIST, "Exclusive list");
	press(capture, KEY_F14);
	press(capture, KEY_F14);
	/* Search remains available after browsing the catalogue. */
	press(capture, KEY_F13);
	wait_observation(capture, APIDEMO_FORM, "Search");
	type_uppercase(capture, "ZZZ");
	save_frame(capture, "apidemo-search");
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LABEL, "No demo matches the search.");
	save_frame(capture, "apidemo-no-results");
	press(capture, KEY_F14);
	/* A nonempty field keeps Clear; Back is the sole Options action. */
	press(capture, KEY_F13);
	press(capture, KEY_OK);
	press(capture, KEY_F13);
	wait_observation(capture, APIDEMO_FORM, "Search");
	/* The query survived leaving and reopening the search screen. */
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LABEL, "No demo matches the search.");
	close_and_reap(capture);

	open_search(capture, "LIST", "List actions", APIDEMO_LIST);
	press(capture, KEY_F14);
	save_frame(capture, "apidemo-search-results");
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LIST, "Exclusive list");
	press(capture, KEY_F14);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LIST, "Exclusive list");
	press(capture, KEY_F14);
	press(capture, KEY_F14);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LIST, "Search: LIST");
	close_and_reap(capture);

	open_search(capture, "VIRTUAL", "Virtual list", APIDEMO_LIST);
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	selected = wait_observation(capture, APIDEMO_ALERT, "Selected");
	assert(strstr(selected.text, "Index 1: Message 999."));
	save_frame(capture, "apidemo-virtual-selection");
	close_and_reap(capture);
	puts("apidemo: root and search remain available; category and result focus preserved; query reused; virtual row 2 selected");
}

/* Frames of each focus step down count rows of the shown list and back. */
static void list_steps(struct capture *capture, const char *prefix,
		       unsigned int count)
{
	char name[64];

	for (unsigned int row = 0; row < count; ++row) {
		if (row)
			press(capture, KEY_DOWN);
		snprintf(name, sizeof(name), "%s-down-%02u", prefix, row);
		save_frame(capture, name);
	}
	for (unsigned int row = count - 1; row-- > 0;) {
		press(capture, KEY_UP);
		snprintf(name, sizeof(name), "%s-up-%02u", prefix, row);
		save_frame(capture, name);
	}
}

static void list_rows(struct capture *capture)
{
	start(capture, "en");
	list_steps(capture, "apidemo-rows-catalogue", 8);
	close_and_reap(capture);
	open_search(capture, "VIRTUAL", "Virtual list", APIDEMO_LIST);
	list_steps(capture, "apidemo-rows-virtual", 12);
	close_and_reap(capture);
	puts("apidemo-rows: catalogue and virtual inbox focus moved down and back");
}

static void form_choice(struct capture *capture)
{
	open_search(capture, "FORM_APPEND_CHOICE", "Choices", APIDEMO_FORM);
	press(capture, KEY_DOWN);
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LABEL, "Item 1: Large");
	save_frame(capture, "apidemo-choice");
	press(capture, KEY_F14);
	close_and_reap(capture);
	puts("apidemo: API-name search; real form choice changed to Large");
}

static void preferences(struct capture *capture)
{
	for (int expected = 1; expected <= 2; ++expected) {
		char value[64];
		struct fplinux_ui_session_message visibility = {
			.type = FPLINUX_UI_SESSION_VISIBILITY,
		};

		open_search(capture, "PREFERENCES", "Preferences",
			    APIDEMO_FORM);
		press(capture, KEY_DOWN);
		press(capture, KEY_RIGHT);
		/* Stored may be below the viewport: its value is the save barrier. */
		send_press(capture, KEY_OK);
		snprintf(value, sizeof(value), "locale.count = %d", expected);
		wait_observation(capture, APIDEMO_LABEL, value);
		assert(fplinux_ui_session_send(capture->session, &visibility));
		visibility.visible = true;
		assert(fplinux_ui_session_send(capture->session, &visibility));
		redraw(capture);
		if (expected == 2)
			save_frame(capture, "apidemo-preferences");
		close_and_reap(capture);
	}
	puts("apidemo: preferences reopened at 1; saved 2; hidden/show/close preserved state");
}

static void wait_preference(struct capture *capture, const char *label,
			    const char *expected)
{
	struct apidemo_observation observation =
		wait_observation(capture, APIDEMO_PREFERENCE, label);

	assert(strstr(observation.text, expected));
}

static void preferences_path(const struct capture *capture, char *path,
			     size_t size)
{
	assert(snprintf(
		       path, size,
		       "%s/state/fplinux/org.fplinux.example.apidemo/preferences",
		       capture->directory) < (int)size);
}

static ino_t preferences_inode(const char *path)
{
	struct stat status;

	assert(!stat(path, &status));
	return status.st_ino;
}

static void preference_round_trip(struct capture *capture)
{
	char path[512];
	ino_t original;

	preferences_path(capture, path, sizeof(path));
	original = preferences_inode(path);
	open_search(capture, "PREFERENCES", "Preferences", APIDEMO_FORM);
	wait_preference(capture, "Stored",
			"locale.name = \"KEPT\"\nlocale.count = 0\n"
			"locale.format-errors = 1");
	wait_preference(capture, "Save result", "No save attempted");
	assert(preferences_inode(path) == original);
	press(capture, KEY_DOWN);
	press(capture, KEY_RIGHT);
	press(capture, KEY_F14);
	close_and_reap(capture);
	assert(preferences_inode(path) == original);

	open_search(capture, "PREFERENCES", "Preferences", APIDEMO_FORM);
	wait_preference(capture, "Stored", "locale.count = 0");
	wait_preference(capture, "Save result", "No save attempted");
	press(capture, KEY_DOWN);
	press(capture, KEY_RIGHT);
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LIST, "Show number format errors");
	press(capture, KEY_UP);
	press(capture, KEY_OK);
	press(capture, KEY_UP);
	send_press(capture, KEY_OK);
	wait_preference(capture, "Stored",
			"locale.name = \"KEPT\"\nlocale.count = 1\n"
			"locale.format-errors = 0");
	wait_preference(capture, "Save result", "FPLINUX_STORAGE_DURABLE");
	close_and_reap(capture);

	open_search(capture, "PREFERENCES", "Preferences", APIDEMO_FORM);
	wait_preference(capture, "Stored",
			"locale.count = 1\nlocale.format-errors = 0");
	wait_preference(capture, "Save result", "No save attempted");
	press(capture, KEY_DOWN);
	press(capture, KEY_RIGHT);
	press(capture, KEY_F13);
	redraw(capture);
	assert(capture->frame.menu_count == 1);
	assert(!strcmp(capture->frame.menu[0].text, "Reset error examples"));
	send_press(capture, KEY_OK);
	wait_preference(capture, "Stored",
			"locale.name = \"KEPT\"\nlocale.count = 1\n"
			"locale.format-errors = 1");
	wait_preference(capture, "Save result", "FPLINUX_STORAGE_DURABLE");
	close_and_reap(capture);
	puts("apidemo-preferences: cancel kept the existing file; count and bool survived restart; reset kept the name and count");
}

static void set_save_failure(const char *path, char mode)
{
	FILE *file = fopen(path, "w");

	assert(file && fputc(mode, file) == mode && !fclose(file));
}

static void preference_storage_failure(struct capture *capture)
{
	char failure_path[512];
	char path[512];
	ino_t original, published;
	struct apidemo_observation alert;
	struct fplinux_ui_session_message visibility = {
		.type = FPLINUX_UI_SESSION_VISIBILITY,
	};

	assert(snprintf(failure_path, sizeof(failure_path), "%s/save-failure",
			capture->directory) < (int)sizeof(failure_path));
	preferences_path(capture, path, sizeof(path));
	open_search(capture, "PREFERENCES", "Preferences", APIDEMO_FORM);
	wait_preference(capture, "Stored", "locale.count = 0");
	wait_preference(capture, "Save result", "No save attempted");
	assert(access(path, F_OK) < 0 && errno == ENOENT);
	type_uppercase(capture, "BASE");
	press(capture, KEY_DOWN);
	press(capture, KEY_RIGHT);
	send_press(capture, KEY_OK);
	wait_preference(capture, "In memory", "locale.count = 1");
	wait_preference(capture, "Stored",
			"locale.name = \"BASE\"\nlocale.count = 1");
	wait_preference(capture, "Save result", "FPLINUX_STORAGE_DURABLE");
	original = preferences_inode(path);

	set_save_failure(failure_path, 'p');
	press(capture, KEY_UP);
	type_uppercase(capture, "X");
	press(capture, KEY_DOWN);
	press(capture, KEY_RIGHT);
	send_press(capture, KEY_OK);
	alert = wait_observation(capture, APIDEMO_ALERT, "");
	assert(strstr(alert.text, "Preparing preferences failed: ENOMEM"));
	press(capture, KEY_F14);
	assert(fplinux_ui_session_send(capture->session, &visibility));
	visibility.visible = true;
	assert(fplinux_ui_session_send(capture->session, &visibility));
	redraw(capture);
	assert(preferences_inode(path) == original);
	close_and_reap(capture);
	assert(preferences_inode(path) == original);

	open_search(capture, "PREFERENCES", "Preferences", APIDEMO_FORM);
	wait_preference(capture, "Stored",
			"locale.name = \"BASE\"\nlocale.count = 1");
	wait_preference(capture, "Save result", "No save attempted");
	set_save_failure(failure_path, 'f');
	press(capture, KEY_DOWN);
	press(capture, KEY_RIGHT);
	send_press(capture, KEY_OK);
	wait_preference(capture, "In memory", "locale.count = 2");
	wait_preference(capture, "Stored", "locale.count = 1");
	wait_preference(capture, "Save result",
			"FPLINUX_STORAGE_UNPUBLISHED, ENOSPC");
	assert(capture->alerts == 1);
	activate(capture, FPLINUX_UI_SESSION_ACTIVATION_OPEN);
	activate(capture, FPLINUX_UI_SESSION_ACTIVATION_RESUME);
	assert(!strcmp(capture->right, "Close"));
	press(capture, KEY_F14);
	for (int attempt = 0; attempt < 2; ++attempt) {
		visibility.visible = false;
		assert(fplinux_ui_session_send(capture->session, &visibility));
		visibility.visible = true;
		assert(fplinux_ui_session_send(capture->session, &visibility));
		redraw(capture);
		wait_preference(capture, "In memory", "locale.count = 2");
		wait_preference(capture, "Stored", "locale.count = 1");
		wait_preference(capture, "Save result",
				"FPLINUX_STORAGE_UNPUBLISHED, ENOSPC");
		assert(capture->alerts == 1);
	}
	set_save_failure(failure_path, 'u');
	send_press(capture, KEY_OK);
	wait_preference(capture, "In memory", "locale.count = 2");
	wait_preference(capture, "Stored", "locale.count = 2");
	wait_preference(capture, "Save result",
			"FPLINUX_STORAGE_PUBLISHED_UNSYNCED, EIO");
	published = preferences_inode(path);
	assert(published != original);
	assert(capture->alerts == 2);
	press(capture, KEY_F14);
	redraw(capture);
	assert(!strcmp(capture->centre, "Retry"));
	press(capture, KEY_F14);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_FORM, "Preferences");
	wait_preference(capture, "In memory", "locale.count = 2");
	wait_preference(capture, "Stored", "locale.count = 2");
	wait_preference(capture, "Save result",
			"FPLINUX_STORAGE_PUBLISHED_UNSYNCED, EIO");
	redraw(capture);
	assert(!strcmp(capture->centre, "Retry"));
	assert(unlink(failure_path) == 0);
	send_press(capture, KEY_OK);
	wait_preference(capture, "In memory", "locale.count = 2");
	wait_preference(capture, "Stored", "locale.count = 2");
	wait_preference(capture, "Save result", "FPLINUX_STORAGE_DURABLE");
	assert(preferences_inode(path) == published);
	assert(capture->alerts == 2);
	close_and_reap(capture);
	open_search(capture, "PREFERENCES", "Preferences", APIDEMO_FORM);
	wait_preference(capture, "Stored", "locale.count = 2");
	close_and_reap(capture);
	puts("apidemo-storage: failed preparation preserved the file through hide and close; retry confirmed the published file without replacing it");
}

static void profile_metrics(struct capture *capture)
{
	static const struct {
		int width;
		int height;
		const char *name;
	} profiles[] = {
		{ 128, 128, "FPLINUX_UI_PROFILE_128X128" },
		{ 128, 160, "FPLINUX_UI_PROFILE_128X160" },
		{ 176, 220, "FPLINUX_UI_PROFILE_176X220" },
		{ 240, 320, "FPLINUX_UI_PROFILE_240X320" },
		{ 320, 240, "FPLINUX_UI_PROFILE_320X240" },
	};
	int width = dimension(capture->arguments[1]);
	int height = dimension(capture->arguments[2]);
	const char *expected = NULL;

	for (size_t index = 0; index < sizeof(profiles) / sizeof(profiles[0]);
	     ++index)
		if (profiles[index].width == width &&
		    profiles[index].height == height)
			expected = profiles[index].name;
	assert(expected);
	open_search(capture, "METRICS", "Metrics", APIDEMO_FORM);
	wait_observation(capture, APIDEMO_LABEL, expected);
	save_frame(capture, "apidemo-metrics");
	close_and_reap(capture);
	printf("apidemo: Metrics reports %s\n", expected);
}

/*
 * The sizes of a full-screen and an integrated surface of this capture's
 * screen.
 */
static void mode_size(const struct capture *capture, bool fullscreen,
		      int *width, int *height)
{
	const struct fplinux_ui_profile_spec *profile;

	*width = dimension(capture->arguments[1]);
	*height = dimension(capture->arguments[2]);
	profile = fplinux_ui_profile_spec(
		fplinux_ui_profile_for_screen(*width, *height));
	if (!fullscreen)
		*height -= profile->status_height + profile->softkey_height;
}

/*
 * The key pressed after commit number previous asked for a mode. Nothing is
 * committed from then until the peer configures that mode, even a while
 * after the request, and the first frame then has the new size.
 */
static void expect_mode_frame(struct capture *capture, unsigned int previous,
			      bool fullscreen)
{
	uint64_t quiet;
	int width;
	int height;

	for (;;) {
		struct fplinux_ui_session_message message =
			fplinux_ui_frame_wait_message(&capture->peer,
						      capture->session);

		assert(message.type != FPLINUX_UI_SESSION_EXIT);
		if (message.type != FPLINUX_UI_SESSION_MODE)
			continue;
		assert(message.mode == (fullscreen ?
						FPLINUX_UI_SESSION_FULLSCREEN :
						FPLINUX_UI_SESSION_INTEGRATED));
		break;
	}
	quiet = fplinux_ui_frame_now_ms() + 300;
	while (fplinux_ui_frame_now_ms() < quiet) {
		fplinux_ui_frame_pump(&capture->peer);
		assert(capture->peer.commits == previous);
	}
	mode_size(capture, fullscreen, &width, &height);
	fplinux_ui_frame_configure(&capture->peer, width, height, fullscreen);
	wait_frame(capture, previous);
	assert(capture->peer.width == width && capture->peer.height == height);
}

/* Options' mode command, chosen after the menu has shown. */
static void configure_mode(struct capture *capture, bool fullscreen, int width,
			   int height, int content_height)
{
	unsigned int previous;
	char expected[192];

	press(capture, KEY_F13);
	previous = capture->peer.commits;
	send_press(capture, KEY_OK);
	expect_mode_frame(capture, previous, fullscreen);
	assert(capture->peer.width == width && capture->peer.height == height);
	snprintf(expected, sizeof(expected),
		 "Surface: %d × %d\u00a0px\nFull screen: %s\n"
		 "Content area: %d × %d\u00a0px",
		 width, height, fullscreen ? "Yes" : "No", width,
		 content_height);
	wait_observation(capture, APIDEMO_LABEL, expected);
}

static void fullscreen_canvas(struct capture *capture)
{
	static const struct {
		int width;
		int height;
		int normal_height;
		int normal_content;
		int fullscreen_content;
	} geometry[] = {
		{ 128, 128, 96, 71, 87 },    { 128, 160, 126, 104, 120 },
		{ 176, 220, 177, 151, 170 }, { 240, 320, 268, 240, 260 },
		{ 320, 240, 199, 171, 190 },
	};
	int width = dimension(capture->arguments[1]);
	int height = dimension(capture->arguments[2]);
	size_t index;

	for (index = 0; index < sizeof(geometry) / sizeof(geometry[0]); ++index)
		if (geometry[index].width == width &&
		    geometry[index].height == height)
			break;
	assert(index < sizeof(geometry) / sizeof(geometry[0]));
	open_search(capture, "FULL SCREEN", "Full screen", APIDEMO_CANVAS);
	configure_mode(capture, true, width, height,
		       geometry[index].fullscreen_content);
	save_frame(capture, "apidemo-fullscreen");
	configure_mode(capture, false, width, geometry[index].normal_height,
		       geometry[index].normal_content);
	save_frame(capture, "apidemo-normal-view");
	press(capture, KEY_F14);
	close_and_reap(capture);
	puts("apidemo: Canvas full screen and normal view keep content geometry and soft keys");
}

static void frames_and_errors(struct capture *capture)
{
	struct fplinux_ui_session_message error = {
		.type = FPLINUX_UI_SESSION_ERROR,
	};

	open_search(capture, "FRAME_PRESENT", "Direct drawing", APIDEMO_CANVAS);
	press(capture, KEY_F14);
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_CANVAS, "Interrupted painting");
	save_frame(capture, "apidemo-frames");
	press(capture, KEY_F14);
	close_and_reap(capture);

	open_search(capture, "TONE", "Tone", APIDEMO_FORM);
	press(capture, KEY_F13);
	send_press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LABEL, "ENOTSUP");
	save_frame(capture, "apidemo-audio-unavailable");
	press(capture, KEY_F14);
	close_and_reap(capture);

	open_search(capture, "PATTERNS", "Patterns", APIDEMO_FORM);
	strcpy(error.name, "vibration");
	strcpy(error.reason, "controlled device error");
	assert(fplinux_ui_session_send(capture->session, &error));
	wait_observation(capture, APIDEMO_LABEL,
			 "Vibration request failed: controlled device error");
	save_frame(capture, "apidemo-vibration-error");
	close_and_reap(capture);
	puts("apidemo: interrupted frames; unavailable audio; asynchronous vibration error; close cleanup");
}

static void limited_search_absent(struct capture *capture, const char *query)
{
	start(capture, "en");
	press(capture, KEY_F13);
	wait_observation(capture, APIDEMO_FORM, "Search");
	type_uppercase(capture, query);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LABEL, "No demo matches the search.");
	close_and_reap(capture);
}

static void limited_examples(struct capture *capture, bool motor)
{
	limited_search_absent(capture, "TONE");
	if (motor) {
		open_search(capture, "PATTERNS", "Patterns", APIDEMO_FORM);
		close_and_reap(capture);
	} else {
		limited_search_absent(capture, "PATTERNS");
	}
	open_search(capture, "LIST", "List actions", APIDEMO_LIST);
	close_and_reap(capture);
	puts("apidemo: limited search keeps independent examples");
}

static void expect_legends(struct capture *capture, const char *centre,
			   const char *right)
{
	redraw(capture);
	assert(capture->legends_seen && !strcmp(capture->centre, centre) &&
	       !strcmp(capture->right, right));
}

static const char *word(const struct capture *capture, const char *english,
			const char *russian)
{
	return !strcmp(capture->locale, "ru") ? russian : english;
}

static void picker_capture(struct capture *capture, const char *name)
{
	press(capture, KEY_NUMERIC_STAR);
	save_frame(capture, name);
	assert(capture->frame.picker.width > 0);
	expect_legends(capture, word(capture, "Insert", "Вставить"),
		       word(capture, "Cancel", "Отмена"));
	press(capture, KEY_F14);
	redraw(capture);
	assert(capture->frame.picker.width == 0);
}

/* Real app routes share one process, including the two raw field owners. */
static void popup_routes(struct capture *capture)
{
	struct apidemo_observation result;

	open_search(capture, "TEXT EDITOR",
		    word(capture, "Text editor", "Редактор текста"),
		    APIDEMO_TEXT_BOX);
	picker_capture(capture, "apidemo-picker-textbox");
	type_uppercase(capture, "A");
	press(capture, KEY_F13);
	save_frame(capture, "apidemo-text-options");
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	result = wait_observation(capture, APIDEMO_ALERT,
				  word(capture, "Text", "Текст"));
	assert(!strcmp(result.text,
		       word(capture, "1 character:\nA", "1 символ:\nA")));
	press(capture, KEY_F14);
	press(capture, KEY_F13);
	/* Back has the first priority in the editor's Options. */
	press(capture, KEY_OK);
	next_demo(capture, "TEXT EDITOR", "TEXT FIELDS",
		  word(capture, "Text fields", "Поля ввода"), APIDEMO_FORM);
	picker_capture(capture, "apidemo-picker-form-top");
	for (unsigned int index = 0; index < 4; ++index)
		press(capture, KEY_DOWN);
	picker_capture(capture, "apidemo-picker-form-scrolled");
	press(capture, KEY_F14);
	next_demo(capture, "TEXT FIELDS", "CANVAS FIELDS",
		  word(capture, "Canvas fields", "Поля на холсте"),
		  APIDEMO_CANVAS);
	picker_capture(capture, "apidemo-picker-canvas-first");
	press(capture, KEY_DOWN);
	picker_capture(capture, "apidemo-picker-canvas-second");
	press(capture, KEY_F14);
	next_demo(capture, "CANVAS FIELDS", "LINKS AND BUTTONS",
		  word(capture, "Links and buttons", "Ссылки и кнопки"),
		  APIDEMO_FORM);
	press(capture, KEY_DOWN);
	press(capture, KEY_DOWN);
	save_frame(capture, "apidemo-image-link");
	press(capture, KEY_DOWN);
	save_frame(capture, "apidemo-image-button");
	press(capture, KEY_F13);
	save_frame(capture, "apidemo-links-options");
	press(capture, KEY_F14);
	press(capture, KEY_OK);
	result = wait_observation(capture, APIDEMO_ALERT,
				  word(capture, "View", "Посмотреть"));
	assert(!strcmp(
		result.text,
		word(capture, "Item 3 ran “View”.\nget_focus() = 3",
		     "Элемент 3 выполнил «Посмотреть».\nget_focus() = 3")));
	press(capture, KEY_F14);
	press(capture, KEY_F14);
	next_demo(capture, "LINKS AND BUTTONS", "OPTIONS MENU WITH ICONS",
		  word(capture, "Options menu with icons", "Меню со значками"),
		  APIDEMO_FORM);
	press(capture, KEY_F13);
	save_frame(capture, "apidemo-long-options");
	for (unsigned int index = 0; index < 6; ++index)
		press(capture, KEY_DOWN);
	save_frame(capture, "apidemo-long-options-end");
	press(capture, KEY_OK);
	result = wait_observation(capture, APIDEMO_ALERT,
				  word(capture, "Rename", "Переименовать"));
	assert(!strcmp(result.text, word(capture, "The listener received id 7.",
					 "Обработчик получил id 7.")));
	close_and_reap(capture);
	puts("apidemo: real text, Form and both Canvas pickers; framed source images; Options icons and original callbacks");
}

static void compact_menu_layout(struct capture *capture)
{
	bool russian = !strcmp(capture->locale, "ru");

	open_search(capture, "MENU ON A CANVAS",
		    russian ? "Меню на холсте" : "Menu on a canvas",
		    APIDEMO_CANVAS);
	save_frame(capture, "apidemo-menu-before");
	press(capture, KEY_F13);
	expect_legends(capture, russian ? "Выбрать" : "Select",
		       russian ? "Назад" : "Back");
	save_frame(capture, "apidemo-menu-open");
	press(capture, KEY_F14);
	expect_legends(capture, "", russian ? "Назад" : "Back");
	save_frame(capture, "apidemo-menu-after");
	close_and_reap(capture);
	puts("apidemo: compact menu keeps background placement and restores Canvas legends");
}

static void help_returns_to_options(struct capture *capture)
{
	open_search(capture, "HELP COMMAND", "Help command", APIDEMO_FORM);
	press(capture, KEY_F13);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_ALERT, "Help");
	press(capture, KEY_F14);
	expect_legends(capture, "Select", "Back");
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_ALERT, "Help");
	press(capture, KEY_F14);
	expect_legends(capture, "Select", "Back");
	press(capture, KEY_F14);
	expect_legends(capture, "", "Back");
	close_and_reap(capture);

	open_search(capture, "OPTIONS MENU WITH ICONS",
		    "Options menu with icons", APIDEMO_FORM);
	press(capture, KEY_F13);
	for (unsigned int index = 0; index < 7; ++index)
		press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_ALERT, "Help");
	press(capture, KEY_F14);
	expect_legends(capture, "Select", "Back");
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_ALERT, "Help");
	press(capture, KEY_F14);
	for (unsigned int index = 0; index < 7; ++index)
		press(capture, KEY_UP);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_ALERT, "Save");
	press(capture, KEY_F14);
	expect_legends(capture, "", "Back");
	close_and_reap(capture);
	puts("apidemo: Help Close restores selected Options; result Close returns to its screen");
}

static void russian_search(struct capture *capture)
{
	start(capture, "ru");
	save_frame(capture, "apidemo-catalogue");
	press(capture, KEY_F13);
	wait_observation(capture, APIDEMO_FORM, "Поиск");
	press(capture, KEY_NUMERIC_POUND);
	press(capture, KEY_NUMERIC_POUND);
	/* СПИСОК on the Russian keypad. */
	tap_character(capture, KEY_NUMERIC_6, 2);
	tap_character(capture, KEY_NUMERIC_5, 4);
	tap_character(capture, KEY_NUMERIC_4, 1);
	tap_character(capture, KEY_NUMERIC_6, 2);
	tap_character(capture, KEY_NUMERIC_5, 3);
	tap_character(capture, KEY_NUMERIC_4, 3);
	press(capture, KEY_NUMERIC_POUND);
	save_frame(capture, "apidemo-search");
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LIST, "Поиск: СПИСОК");
	save_frame(capture, "apidemo-search-results");
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LIST, "Одиночный список");
	save_frame(capture, "apidemo-russian-search");
	close_and_reap(capture);
	puts("apidemo: Cyrillic uppercase search found translated list title");
}

static void confirmation_title_pass(struct capture *capture)
{
	uint64_t deadline;
	bool reverse = false;
	bool moved = false;
	int first_value;

	open_search(capture, "CONFIRMATION", "Подтверждение", APIDEMO_ALERT);
	save_frame(capture, "apidemo-confirmation-title-scroll");
	assert(capture->frame.confirmation_title.present);
	assert(capture->frame.confirmation_title.bounds.height ==
	       capture->frame.confirmation_title.line_height);
	assert(capture->frame.confirmation_title.text_width >
	       capture->frame.confirmation_title.bounds.width);
	assert(!strcmp(capture->frame.confirmation_title.text,
		       "Подтверждение"));
	assert(capture->frame.confirmation_title.long_mode ==
	       LV_LABEL_LONG_MODE_SCROLL);
	assert(capture->frame.confirmation_title.animated);
	first_value = capture->frame.confirmation_title.animation_value;
	deadline = fplinux_ui_frame_now_ms() + 20000;
	while (fplinux_ui_frame_now_ms() < deadline) {
		uint64_t sample = fplinux_ui_frame_now_ms() + 50;

		while (fplinux_ui_frame_now_ms() < sample)
			fplinux_ui_frame_pump(&capture->peer);
		redraw(capture);
		assert(capture->frame.confirmation_title.present);
		assert(capture->frame.confirmation_title.bounds.height ==
		       capture->frame.confirmation_title.line_height);
		if (capture->frame.confirmation_title.long_mode ==
		    LV_LABEL_LONG_MODE_DOTS)
			break;
		assert(capture->frame.confirmation_title.long_mode ==
		       LV_LABEL_LONG_MODE_SCROLL);
		assert(capture->frame.confirmation_title.animated);
		if (reverse)
			assert(capture->frame.confirmation_title.reverse);
		reverse |= capture->frame.confirmation_title.reverse;
		moved |= capture->frame.confirmation_title.animation_value !=
			 first_value;
	}
	assert(reverse && moved);
	assert(capture->frame.confirmation_title.long_mode ==
	       LV_LABEL_LONG_MODE_DOTS);
	assert(!capture->frame.confirmation_title.animated);
	assert(strstr(capture->frame.confirmation_title.text, "..."));
	save_frame(capture, "apidemo-confirmation-title-dots");
	deadline = fplinux_ui_frame_now_ms() + 1500;
	while (fplinux_ui_frame_now_ms() < deadline)
		fplinux_ui_frame_pump(&capture->peer);
	redraw(capture);
	assert(capture->frame.confirmation_title.long_mode ==
	       LV_LABEL_LONG_MODE_DOTS);
	assert(!capture->frame.confirmation_title.animated);
	close_and_reap(capture);
	puts("apidemo: Russian confirmation title scrolls once and rests with dots");
}

static void duration_edit(struct capture *capture)
{
	struct apidemo_observation values;

	open_search(capture, "APPEND_DURATION", "Dates and times",
		    APIDEMO_FORM);
	for (unsigned int index = 0; index < 3; index++)
		press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	press(capture, KEY_RIGHT);
	press(capture, KEY_UP);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LABEL, "Duration: 150 s");
	press(capture, KEY_F13);
	press(capture, KEY_DOWN);
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	press(capture, KEY_F13);
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	values = wait_observation(capture, APIDEMO_ALERT, "Values");
	assert(strstr(values.text, "Duration: 90 s"));
	save_frame(capture, "apidemo-duration");
	close_and_reap(capture);
	puts("apidemo: Duration edits elapsed seconds and Reset restores 90 s");
}

static void numeric_field_legend(struct capture *capture)
{
	open_search(capture, "CANVAS FIELDS", "Canvas fields", APIDEMO_CANVAS);
	press(capture, KEY_DOWN);
	press(capture, KEY_F13);
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LABEL,
			 "Several lines, no limit: NUMERIC");
	redraw(capture);
	printf("apidemo numeric field centre=\"%s\"\n", capture->centre);
	assert(capture->legends_seen && !strcmp(capture->centre, ""));
	save_frame(capture, "apidemo-numeric-field");
	close_and_reap(capture);
	puts("apidemo: numeric Canvas field offers no New line command");
}

static void whole_surface_back(struct capture *capture)
{
	open_search(capture, "WHOLE SURFACE", "", APIDEMO_CANVAS);
	press(capture, KEY_F14);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_CANVAS, "");
	close_and_reap(capture);
	puts("apidemo: phone Back leaves Whole surface");
}

static void sketch_cursor(struct capture *capture)
{
	open_search(capture, "SKETCH", word(capture, "Sketch pad", "Рисунок"),
		    APIDEMO_CANVAS);
	expect_legends(capture, word(capture, "Paint", "Рисовать"),
		       word(capture, "Back", "Назад"));
	save_frame(capture, "apidemo-sketch-empty");
	press(capture, KEY_OK);
	expect_legends(capture, word(capture, "Erase", "Стереть"),
		       word(capture, "Back", "Назад"));
	save_frame(capture, "apidemo-sketch-painted");
	press(capture, KEY_RIGHT);
	expect_legends(capture, word(capture, "Paint", "Рисовать"),
		       word(capture, "Back", "Назад"));
	save_frame(capture, "apidemo-sketch-neighbour");
	press(capture, KEY_LEFT);
	press(capture, KEY_OK);
	save_frame(capture, "apidemo-sketch-erased");
	press(capture, KEY_F14);
	close_and_reap(capture);
	puts("apidemo: Sketch Paint, move, return and Erase preserve the cursor frame");
}

static void preview_resize(struct capture *capture, bool fullscreen)
{
	unsigned int previous;

	redraw(capture);
	assert(!strcmp(capture->left, word(capture, "Options", "Опции")));
	press(capture, KEY_F13);
	previous = capture->peer.commits;
	send_press(capture, KEY_OK);
	expect_mode_frame(capture, previous, fullscreen);
}

/*
 * The application's Back in full screen: the integrated mode returns with
 * its surface size and the same screen.
 */
static void back_from_fullscreen(struct capture *capture)
{
	unsigned int previous = capture->peer.commits;

	send_press(capture, KEY_F14);
	expect_mode_frame(capture, previous, false);
	save_frame(capture, "apidemo-preview-back");
}

static void softkey_preview(struct capture *capture)
{
	open_search(capture, "SET_FULLSCREEN_BAR",
		    word(capture, "Soft-key preview",
			 "Просмотр подписей клавиш"),
		    APIDEMO_CANVAS);
	save_frame(capture, "apidemo-preview-top");
	for (int index = 0; index < 12; ++index)
		send_press(capture, KEY_DOWN);
	save_frame(capture, "apidemo-preview-end");
	send_press(capture, KEY_OK);
	expect_legends(capture, word(capture, "Restore", "Вернуть"),
		       word(capture, "Back", "Назад"));
	save_frame(capture, "apidemo-preview-changed");
	preview_resize(capture, true);
	expect_legends(capture, word(capture, "Restore", "Вернуть"),
		       word(capture, "Back", "Назад"));
	save_frame(capture, "apidemo-preview-fullscreen");
	preview_resize(capture, false);
	save_frame(capture, "apidemo-preview-normal");
	/*
	 * Back in the integrated screen returns to the results, which show
	 * again without a new observation; OK opens the example once more.
	 */
	press(capture, KEY_F14);
	save_frame(capture, "apidemo-preview-results");
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_CANVAS,
			 word(capture, "Soft-key preview",
			      "Просмотр подписей клавиш"));
	preview_resize(capture, true);
	back_from_fullscreen(capture);
	close_and_reap(capture);
	puts("apidemo: Soft-key preview accepts navigation, changes legends, leaves full screen by its mode and by Back");
}

static void move_shape(struct capture *capture, unsigned int horizontal,
		       int horizontal_steps, unsigned int vertical,
		       int vertical_steps)
{
	for (int step = 0; step < horizontal_steps || step < vertical_steps;
	     ++step) {
		if (step < horizontal_steps)
			send_press(capture, horizontal);
		if (step < vertical_steps)
			send_press(capture, vertical);
		/* An outward press at the edge may leave the frame unchanged. */
		redraw(capture);
	}
}

static void save_shape_after_edge(struct capture *capture,
				  unsigned int horizontal,
				  unsigned int vertical, const char *name)
{
	move_shape(capture, horizontal, 1, vertical, 1);
	/* Refresh the layout after the first ACK drains the Wayland keys. */
	redraw(capture);
	save_geometry(capture, name);
}

static void moving_shape_corners(struct capture *capture)
{
	struct apidemo_rectangle grid = { 0 };
	struct apidemo_rectangle square = { 0 };
	int field_index = -1;

	open_search(capture, "MOVING SHAPES",
		    word(capture, "Moving shapes", "Перемещение фигур"),
		    APIDEMO_CANVAS);
	redraw(capture);
	for (size_t index = 0; index < capture->frame.canvas_object_count;
	     ++index) {
		const struct apidemo_canvas_object_observation *item =
			&capture->frame.canvas_objects[index];

		if (item->border == 2) {
			grid = item->content;
			field_index = (int)index;
		} else if (field_index >= 0 && item->parent == field_index) {
			square = item->bounds;
			break;
		}
	}
	assert(square.width > 0 && square.height > 0);

	move_shape(capture, KEY_LEFT, (square.left - grid.left) / square.width,
		   KEY_UP, (square.top - grid.top) / square.height);
	save_frame(capture, "apidemo-moving-first");
	save_shape_after_edge(capture, KEY_LEFT, KEY_UP,
			      "apidemo-moving-first-after-edge");

	move_shape(capture, KEY_RIGHT, grid.width / square.width - 1, KEY_DOWN,
		   grid.height / square.height - 1);
	save_frame(capture, "apidemo-moving-last");
	save_shape_after_edge(capture, KEY_RIGHT, KEY_DOWN,
			      "apidemo-moving-last-after-edge");
	close_and_reap(capture);
}

static void canvas_geometry(struct capture *capture)
{
	open_search(capture, "WHOLE SURFACE", "", APIDEMO_CANVAS);
	save_frame(capture, "apidemo-whole-geometry");
	close_and_reap(capture);
	moving_shape_corners(capture);
	open_search(capture, "CANVAS FIELDS",
		    word(capture, "Canvas fields", "Поля на холсте"),
		    APIDEMO_CANVAS);
	save_frame(capture, "apidemo-fields-geometry");
	close_and_reap(capture);
	puts("apidemo: titled and untitled Canvas bounds keep fields and Moving shapes inside");
}

static void canvas_scroll_observation(struct capture *capture, const char *name)
{
	redraw(capture);
	for (size_t index = 0; index < capture->frame.canvas_object_count;
	     ++index) {
		const struct apidemo_canvas_object_observation *label =
			&capture->frame.canvas_objects[index];
		const struct apidemo_canvas_object_observation *viewport;

		if (!label->text[0] || label->parent < 0)
			continue;
		viewport = &capture->frame.canvas_objects[label->parent];
		printf("%s %d %d %d %d\n", name, viewport->scroll_y,
		       viewport->content.height, label->bounds.height,
		       label->line_height);
		return;
	}
	assert(!"Scrolling canvas label missing");
}

static void whole_scroll(struct capture *capture)
{
	open_search(capture, "WHOLE SURFACE", "", APIDEMO_CANVAS);
	canvas_scroll_observation(capture, "whole-scroll");
	for (int index = 0; index < 8; ++index) {
		send_press(capture, KEY_DOWN);
		canvas_scroll_observation(capture, "whole-scroll");
	}
	for (int index = 0; index < 8; ++index) {
		send_press(capture, KEY_UP);
		canvas_scroll_observation(capture, "whole-scroll");
	}
	for (int index = 0; index < 2; ++index) {
		send_press(capture, KEY_RIGHT);
		canvas_scroll_observation(capture, "whole-scroll");
	}
	for (int index = 0; index < 2; ++index) {
		send_press(capture, KEY_LEFT);
		canvas_scroll_observation(capture, "whole-scroll");
	}
	close_and_reap(capture);
}

static void reader_pages(struct capture *capture)
{
	open_search(capture, "SCROLLING TEXT", "Scrolling text",
		    APIDEMO_CANVAS);
	canvas_scroll_observation(capture, "reader-page");
	for (int direction = 0; direction < 2; ++direction) {
		unsigned int code = direction ? KEY_LEFT : KEY_RIGHT;

		for (int index = 0; index < 24; ++index) {
			send_press(capture, code);
			canvas_scroll_observation(capture, "reader-page");
		}
	}
	close_and_reap(capture);
}

static void canvas_field_clear_hold(struct capture *capture)
{
	uint64_t deadline;

	open_search(capture, "CANVAS FIELDS", "Canvas fields", APIDEMO_CANVAS);
	type_uppercase(capture, "ABC");
	fplinux_ui_frame_send_key(&capture->peer.keyboards[1], KEY_F14, true);
	deadline = fplinux_ui_frame_now_ms() + 1500;
	while (fplinux_ui_frame_now_ms() < deadline)
		fplinux_ui_frame_pump(&capture->peer);
	fplinux_ui_frame_send_key(&capture->peer.keyboards[1], KEY_F14, false);
	/* A held Clear and its release must leave the empty field open. */
	press(capture, KEY_F13);
	for (int index = 0; index < 3; ++index)
		press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_LABEL, "Text: “”\nEmpty: true");
	press(capture, KEY_F14);
	/* A new, separate Back press now leaves the empty field. */
	press(capture, KEY_F14);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_CANVAS, "Canvas fields");
	close_and_reap(capture);
	puts("apidemo: held Clear empties Canvas field; release stays; next Back leaves");
}

static unsigned int timer_descriptors(pid_t application)
{
	char directory[64];
	struct dirent *entry;
	unsigned int count = 0;
	DIR *descriptors;

	assert(snprintf(directory, sizeof(directory), "/proc/%ld/fd",
			(long)application) < (int)sizeof(directory));
	descriptors = opendir(directory);
	assert(descriptors);
	while ((entry = readdir(descriptors))) {
		char path[512];
		char target[128];
		ssize_t length;

		if (entry->d_name[0] == '.')
			continue;
		assert(snprintf(path, sizeof(path), "%s/%s", directory,
				entry->d_name) < (int)sizeof(path));
		length = readlink(path, target, sizeof(target) - 1);
		assert(length >= 0);
		target[length] = '\0';
		if (!strcmp(target, "anon_inode:[timerfd]"))
			++count;
	}
	assert(!closedir(descriptors));
	return count;
}

static void search_from_root(struct capture *capture, const char *previous,
			     const char *query, const char *title,
			     enum apidemo_observation_kind kind)
{
	redraw(capture);
	assert(!strcmp(capture->left, "Search"));
	assert(!strcmp(capture->centre, "Open"));
	press(capture, KEY_F13);
	wait_observation(capture, APIDEMO_FORM, "Search");
	for (size_t index = 0; index < strlen(previous); ++index)
		press(capture, KEY_F14);
	search_query(capture, query, title, kind);
}

static void activation_root_and_owned_resources(struct capture *capture)
{
	pid_t application;
	size_t bytes;
	uint16_t *confirmation;

	open_search(capture, "WATCHED", "Watched descriptor", APIDEMO_FORM);
	application = capture->application;
	assert(timer_descriptors(application) == 1);
	activate(capture, FPLINUX_UI_SESSION_ACTIVATION_RESUME);
	assert(timer_descriptors(application) == 1);
	activate(capture, FPLINUX_UI_SESSION_ACTIVATION_OPEN);
	assert(timer_descriptors(application) == 0);
	assert(capture->application == application &&
	       kill(application, 0) == 0);
	/* Keep the backdrop title short so its marquee cannot change pixels. */
	search_from_root(capture, "WATCHED", "CONF", "Confirmation",
			 APIDEMO_ALERT);
	redraw(capture);
	bytes = (size_t)capture->peer.width * capture->peer.height *
		sizeof(*capture->peer.pixels);
	confirmation = malloc(bytes);
	assert(confirmation);
	memcpy(confirmation, capture->peer.pixels, bytes);
	activate(capture, FPLINUX_UI_SESSION_ACTIVATION_RESUME);
	assert(!memcmp(confirmation, capture->peer.pixels, bytes));
	activate(capture, FPLINUX_UI_SESSION_ACTIVATION_OPEN);
	assert(!memcmp(confirmation, capture->peer.pixels, bytes));
	free(confirmation);
	press(capture, KEY_OK);
	wait_observation(capture, APIDEMO_ALERT, "Stay chosen");
	activate(capture, FPLINUX_UI_SESSION_ACTIVATION_OPEN);
	search_from_root(capture, "CONF", "PREFERENCES", "Preferences",
			 APIDEMO_FORM);
	type_uppercase(capture, "DRAFT");
	press(capture, KEY_DOWN);
	press(capture, KEY_RIGHT);
	activate(capture, FPLINUX_UI_SESSION_ACTIVATION_OPEN);
	search_from_root(capture, "PREFERENCES", "PREFERENCES", "Preferences",
			 APIDEMO_FORM);
	wait_preference(capture, "In memory", "locale.count = 0");
	wait_preference(capture, "Stored", "locale.count = 0");
	send_press(capture, KEY_OK);
	wait_preference(capture, "In memory", "locale.count = 1");
	wait_preference(capture, "Stored", "locale.name = \"DRAFT\"");
	activate(capture, FPLINUX_UI_SESSION_ACTIVATION_OPEN);
	activate(capture, FPLINUX_UI_SESSION_ACTIVATION_OPEN);
	redraw(capture);
	assert(!strcmp(capture->left, "Search") &&
	       !strcmp(capture->centre, "Open"));
	assert(capture->application == application &&
	       kill(application, 0) == 0);
	close_and_reap(capture);
	puts("apidemo-activation: same process; Resume kept watcher; Open released timerfd; confirmation and preference draft survived");
}

int main(int argc, char **argv)
{
	struct capture capture = { .arguments = argv };

	assert(setvbuf(stdout, NULL, _IONBF, 0) == 0);
	if (argc != 9 && argc != 10) {
		fprintf(stderr,
			"usage: %s WIDTH HEIGHT APP KEYMAP SESSION OUTPUT LOCALE SCENARIO [THEME]\n",
			argv[0]);
		return 2;
	}
	capture.directory = argv[6];
	capture.locale = argv[7];
	capture.theme = argc == 10 ? argv[9] : "dark";
	assert(!strcmp(capture.theme, "light") ||
	       !strcmp(capture.theme, "dark"));
	if (!strcmp(argv[8], "activation")) {
		activation_root_and_owned_resources(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "confirmation-title")) {
		confirmation_title_pass(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "navigation")) {
		if (!strcmp(capture.locale, "ru"))
			russian_search(&capture);
		else
			catalogue_and_virtual(&capture);
		popup_routes(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "rows")) {
		list_rows(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "menu-layout")) {
		compact_menu_layout(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "storage-failure")) {
		preference_storage_failure(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "preferences-round-trip")) {
		preference_round_trip(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "duration")) {
		duration_edit(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "numeric")) {
		numeric_field_legend(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "whole-phone-back")) {
		whole_surface_back(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "canvas-clear-hold")) {
		canvas_field_clear_hold(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "sketch-cursor")) {
		sketch_cursor(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "softkey-preview")) {
		softkey_preview(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "canvas-geometry")) {
		canvas_geometry(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "whole-scroll")) {
		whole_scroll(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "reader-pages")) {
		reader_pages(&capture);
		return 0;
	}
	if (!strcmp(argv[8], "limited-motor") ||
	    !strcmp(argv[8], "limited-no-motor")) {
		limited_examples(&capture, !strcmp(argv[8], "limited-motor"));
		return 0;
	}
	assert(!strcmp(argv[8], "examples"));
	assert(!strcmp(capture.locale, "en"));
	form_choice(&capture);
	preferences(&capture);
	profile_metrics(&capture);
	fullscreen_canvas(&capture);
	frames_and_errors(&capture);
	help_returns_to_options(&capture);
	return 0;
}
