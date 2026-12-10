/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include "fplinux-ui-profile.h"
#include "screen-frame.h"
#include "ui-frame-peer.h"

#include <assert.h>
#include <errno.h>
#include <json-c/json.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <tinycbor/cbor.h>
#include <unistd.h>

static struct fplinux_ui_frame_peer peer;
static int session;
static int session_listener;
static int radio_listener;
static int radio = -1;
static pid_t application;
static const char *scenario;
static const char *locale = "en";
static const char *theme = "light";
static const char *session_path;
static const char *save_failure;
static const char *save_unsynced;
static const char *capture_dir;
static int gate_notify = -1;
static int gate_release = -1;

static void pump_for(unsigned int milliseconds)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + milliseconds;

	while (fplinux_ui_frame_now_ms() < deadline)
		fplinux_ui_frame_pump(&peer);
}

static void wait_poll_gate(void)
{
	char byte;

	assert(gate_notify >= 0);
	assert(read(gate_notify, &byte, 1) == 1);
}

static void release_poll_gate(void)
{
	char byte = 1;

	assert(gate_release >= 0);
	assert(write(gate_release, &byte, 1) == 1);
}

static void wait_commits_quiet(void)
{
	unsigned int commits = peer.commits;
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;
	uint64_t quiet = fplinux_ui_frame_now_ms() + 200;

	while (fplinux_ui_frame_now_ms() < deadline) {
		fplinux_ui_frame_pump(&peer);
		if (peer.commits != commits) {
			commits = peer.commits;
			quiet = fplinux_ui_frame_now_ms() + 200;
		}
		if (fplinux_ui_frame_now_ms() >= quiet)
			break;
	}
	assert(peer.commits);
}

static void save_surface(const char *name)
{
	char path[512];

	assert(capture_dir && *capture_dir);
	assert(snprintf(path, sizeof(path), "%s/%s.rgb565", capture_dir, name) <
	       (int)sizeof(path));
	assert(screen_frame_write(path, peer.pixels, peer.width, peer.height,
				  peer.width * sizeof(*peer.pixels)));
}

static void touch_marker(const char *path)
{
	FILE *file;

	if (!path)
		return;
	file = fopen(path, "w");
	assert(file);
	assert(fclose(file) == 0);
}

static void remove_marker(const char *path)
{
	if (path)
		assert(unlink(path) == 0);
}

static struct fplinux_ui_session_message wait_any(void)
{
	struct fplinux_ui_session_message message =
		fplinux_ui_frame_wait_message(&peer, session);

	assert(message.type != FPLINUX_UI_SESSION_EXIT);
	return message;
}

static const char *translated(const char *english)
{
	static const struct {
		const char *english;
		const char *russian;
	} labels[] = {
		{ "Options", "Опции" },	 { "Exit", "Выход" },
		{ "Cancel", "Отмена" },	 { "Frequency", "Частота" },
		{ "Listen", "Слушать" }, { "Back", "Назад" },
		{ "Clear", "Стереть" },	 { "Select", "Выбрать" },
	};

	if (strcmp(locale, "ru"))
		return english;
	for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i)
		if (!strcmp(english, labels[i].english))
			return labels[i].russian;
	return english;
}

static void wait_legends(const char *left, const char *centre,
			 const char *right)
{
	for (;;) {
		struct fplinux_ui_session_message message = wait_any();

		if (message.type != FPLINUX_UI_SESSION_SOFTKEYS)
			continue;
		if (!strcmp(message.left, translated(left)) &&
		    !strcmp(message.centre, translated(centre)) &&
		    !strcmp(message.right, translated(right)))
			return;
	}
}

static void send_message(const struct fplinux_ui_session_message *message)
{
	assert(fplinux_ui_session_send(session, message));
}

static void send_visibility(bool visible)
{
	const struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_VISIBILITY,
		.visible = visible,
	};

	send_message(&message);
}

static void send_lifecycle(enum fplinux_ui_session_lifecycle lifecycle)
{
	const struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_LIFECYCLE,
		.lifecycle = lifecycle,
	};

	send_message(&message);
}

static bool radio_pending(unsigned int milliseconds)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + milliseconds;

	do {
		struct pollfd waiting = { .fd = radio_listener,
					  .events = POLLIN };

		if (poll(&waiting, 1, 5) > 0 && (waiting.revents & POLLIN))
			return true;
		fplinux_ui_frame_pump(&peer);
	} while (fplinux_ui_frame_now_ms() < deadline);
	return false;
}

static bool radio_readable(unsigned int milliseconds)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + milliseconds;

	do {
		struct pollfd waiting = { .fd = radio, .events = POLLIN };

		if (radio >= 0 && poll(&waiting, 1, 5) > 0 &&
		    (waiting.revents & (POLLIN | POLLHUP | POLLERR)))
			return true;
		fplinux_ui_frame_pump(&peer);
	} while (fplinux_ui_frame_now_ms() < deadline);
	return false;
}

static void accept_radio(void)
{
	radio = fplinux_ui_frame_accept_session(&peer, radio_listener);
}

static void expect_packet(const uint8_t *expected, size_t size)
{
	uint8_t packet[32];
	ssize_t length;

	assert(size <= sizeof(packet));
	fplinux_ui_frame_wait_readable(&peer, radio);
	length = recv(radio, packet, sizeof(packet), MSG_TRUNC);
	assert(length == (ssize_t)size && !memcmp(packet, expected, size));
}

static size_t encode_play(uint8_t *packet, unsigned int frequency)
{
	packet[0] = 0x82;
	packet[1] = 2;
	packet[2] = 0x19;
	packet[3] = (uint8_t)(frequency >> 8);
	packet[4] = (uint8_t)frequency;
	return 5;
}

static void expect_play(unsigned int frequency)
{
	uint8_t packet[5];
	size_t size = encode_play(packet, frequency);

	expect_packet(packet, size);
}

static size_t encode_scanned(uint8_t *packet, size_t capacity,
			     const unsigned int *frequencies, size_t count,
			     int error)
{
	CborEncoder encoder, fields, list;

	cbor_encoder_init(&encoder, packet, capacity, 0);
	assert(!cbor_encoder_create_array(&encoder, &fields, 3));
	assert(!cbor_encode_uint(&fields, 5));
	assert(!cbor_encoder_create_array(&fields, &list, count));
	for (size_t i = 0; i < count; ++i)
		assert(!cbor_encode_uint(&list, frequencies[i]));
	assert(!cbor_encoder_close_container(&fields, &list));
	assert(!cbor_encode_uint(&fields, (uint64_t)error));
	assert(!cbor_encoder_close_container(&encoder, &fields));
	return cbor_encoder_get_buffer_size(&encoder, packet);
}

static void send_scanned(const unsigned int *frequencies, size_t count,
			 int error)
{
	uint8_t packet[128];
	size_t size = encode_scanned(packet, sizeof(packet), frequencies, count,
				     error);

	assert(send(radio, packet, size, MSG_NOSIGNAL) == (ssize_t)size);
}

static void expect_scan(void)
{
	static const uint8_t scan[] = { 0x81, 1 };

	expect_packet(scan, sizeof(scan));
}

static void expect_cancel(void)
{
	static const uint8_t cancel[] = { 0x81, 8 };

	expect_packet(cancel, sizeof(cancel));
}

static void send_ready(void)
{
	static const uint8_t ready[] = { 0x81, 3 };

	assert(send(radio, ready, sizeof(ready), MSG_NOSIGNAL) ==
	       (ssize_t)sizeof(ready));
}

static void send_error(int error)
{
	uint8_t packet[8];
	CborEncoder encoder, fields;
	size_t size;

	cbor_encoder_init(&encoder, packet, sizeof(packet), 0);
	assert(!cbor_encoder_create_array(&encoder, &fields, 2));
	assert(!cbor_encode_uint(&fields, 4));
	assert(!cbor_encode_uint(&fields, (uint64_t)error));
	assert(!cbor_encoder_close_container(&encoder, &fields));
	size = cbor_encoder_get_buffer_size(&encoder, packet);
	assert(send(radio, packet, size, MSG_NOSIGNAL) == (ssize_t)size);
}

/* Read the test-only object-tree snapshot written by radio-observer.c. */
static struct json_object *read_metrics(void)
{
	const char *path = getenv("FPLINUX_RADIO_METRICS_FILE");
	struct json_object *root;
	FILE *file;
	char *data;
	long size;

	assert(path && *path);
	file = fopen(path, "rb");
	assert(file);
	assert(fseek(file, 0, SEEK_END) == 0);
	size = ftell(file);
	assert(size > 0);
	rewind(file);
	data = malloc((size_t)size + 1);
	assert(data);
	assert(fread(data, 1, (size_t)size, file) == (size_t)size);
	assert(!fclose(file));
	data[size] = '\0';
	root = json_tokener_parse(data);
	free(data);
	assert(root);
	return root;
}

static bool visible_text(const char *text)
{
	struct json_object *root = read_metrics();
	struct json_object *objects;
	size_t count;
	bool found = false;

	assert(json_object_object_get_ex(root, "objects", &objects));
	count = json_object_array_length(objects);
	for (size_t i = 0; i < count && !found; ++i) {
		struct json_object *item =
			json_object_array_get_idx(objects, i);
		struct json_object *label, *value;

		if (!json_object_object_get_ex(item, "label", &label) ||
		    !json_object_get_boolean(label))
			continue;
		if (!json_object_object_get_ex(item, "text", &value))
			continue;
		found = !strcmp(json_object_get_string(value), text);
	}
	json_object_put(root);
	return found;
}

static void expect_station(size_t index, uint64_t frequency, const char *name,
			   uint64_t personal)
{
	const char *state = getenv("XDG_STATE_HOME");
	char path[512];
	char key[64];
	uint8_t data[65536];
	CborParser parser;
	CborValue map, value;
	FILE *file;
	size_t length;

	assert(state && snprintf(path, sizeof(path),
				 "%s/fplinux/org.fplinux.radio/preferences",
				 state) < (int)sizeof(path));
	file = fopen(path, "rb");
	assert(file);
	length = fread(data, 1, sizeof(data), file);
	assert(!ferror(file));
	assert(!fclose(file));
	assert(!cbor_parser_init(data, length, 0, &parser, &map));
	assert(cbor_value_is_map(&map));
	snprintf(key, sizeof(key), "station.%zu.frequency", index);
	assert(!cbor_value_map_find_value(&map, key, &value));
	assert(cbor_value_is_unsigned_integer(&value));
	{
		uint64_t saved;

		assert(!cbor_value_get_uint64(&value, &saved) &&
		       saved == frequency);
	}
	snprintf(key, sizeof(key), "station.%zu.name", index);
	assert(!cbor_value_map_find_value(&map, key, &value));
	{
		char saved[64];
		size_t saved_length = sizeof(saved);

		assert(cbor_value_is_text_string(&value));
		assert(!cbor_value_copy_text_string(&value, saved,
						    &saved_length, NULL));
		assert(!strcmp(saved, name));
	}
	snprintf(key, sizeof(key), "station.%zu.personal", index);
	assert(!cbor_value_map_find_value(&map, key, &value));
	{
		uint64_t saved;

		assert(cbor_value_is_unsigned_integer(&value));
		assert(!cbor_value_get_uint64(&value, &saved) &&
		       saved == personal);
	}
}

static bool preferences_at(const unsigned int *expected, size_t count)
{
	const char *state = getenv("XDG_STATE_HOME");
	char path[512];
	uint8_t data[65536];
	CborParser parser;
	CborValue map, value;
	FILE *file;
	size_t length;
	uint64_t saved;

	if (!state || snprintf(path, sizeof(path),
			       "%s/fplinux/org.fplinux.radio/preferences",
			       state) >= (int)sizeof(path))
		return false;
	file = fopen(path, "rb");
	if (!file)
		return false;
	length = fread(data, 1, sizeof(data), file);
	if (ferror(file) || fclose(file) || !length)
		return false;
	if (cbor_parser_init(data, length, 0, &parser, &map) ||
	    !cbor_value_is_map(&map) ||
	    cbor_value_map_find_value(&map, "station_count", &value) ||
	    !cbor_value_is_unsigned_integer(&value) ||
	    cbor_value_get_uint64(&value, &saved) || saved != count)
		return false;
	for (size_t i = 0; i < count; ++i) {
		char key[64];

		snprintf(key, sizeof(key), "station.%zu.frequency", i);
		if (cbor_value_map_find_value(&map, key, &value) ||
		    !cbor_value_is_unsigned_integer(&value) ||
		    cbor_value_get_uint64(&value, &saved) ||
		    saved != expected[i])
			return false;
	}
	return true;
}

static void expect_preferences(const unsigned int *expected, size_t count)
{
	assert(preferences_at(expected, count));
}

static void wait_preferences(const unsigned int *expected, size_t count)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;

	do {
		if (preferences_at(expected, count))
			return;
		fplinux_ui_frame_pump(&peer);
	} while (fplinux_ui_frame_now_ms() < deadline);
	assert(0 && "preferences did not reach the expected state");
}

static void close_radio(void)
{
	if (radio >= 0)
		close(radio);
	radio = -1;
}

static void expect_radio_closed(void)
{
	char byte;

	fplinux_ui_frame_wait_readable(&peer, radio);
	assert(recv(radio, &byte, sizeof(byte), 0) == 0);
	close_radio();
}

static void press(unsigned int code)
{
	fplinux_ui_frame_send_key(&peer.keyboards[1], code, true);
	fplinux_ui_frame_send_key(&peer.keyboards[1], code, false);
}

static void press_held(unsigned int code)
{
	fplinux_ui_frame_send_key(&peer.keyboards[1], code, true);
}

static void release(unsigned int code)
{
	fplinux_ui_frame_send_key(&peer.keyboards[1], code, false);
}

static void open_menu(void)
{
	press(KEY_F13);
	wait_legends("", "Select", "Back");
}

static void menu_down(unsigned int count)
{
	for (unsigned int i = 0; i < count; ++i)
		press(KEY_DOWN);
}

static void menu_select(void)
{
	press(KEY_OK);
}

static void wait_keyboard(void)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;

	while (!peer.keyboards[1].keyboard &&
	       fplinux_ui_frame_now_ms() < deadline)
		fplinux_ui_frame_pump(&peer);
	assert(peer.keyboards[1].keyboard);
}

static void start_app(const char *app)
{
	const struct fplinux_ui_session_message config = {
		.type = FPLINUX_UI_SESSION_CONFIG,
		.mode = FPLINUX_UI_SESSION_INTEGRATED,
		.screen_width = 240,
		.screen_height = 320,
	};
	struct fplinux_ui_session_message hello;
	struct fplinux_ui_session_message configured = config;
	const struct fplinux_ui_profile_spec *profile = fplinux_ui_profile_spec(
		fplinux_ui_profile_for_screen(config.screen_width,
					      config.screen_height));
	int wayland[2];
	char *arguments[] = { (char *)app, NULL };
	char gate_value[16];

	assert(profile);
	if (!strcmp(scenario, "close-same-poll")) {
		int notify[2];
		int release[2];

		assert(pipe(notify) == 0);
		assert(pipe(release) == 0);
		gate_notify = notify[0];
		gate_release = release[1];
		assert(snprintf(gate_value, sizeof(gate_value), "%d",
				notify[1]) > 0);
		assert(setenv("FPLINUX_RADIO_POLL_NOTIFY_FD", gate_value, 1) ==
		       0);
		assert(snprintf(gate_value, sizeof(gate_value), "%d",
				release[0]) > 0);
		assert(setenv("FPLINUX_RADIO_POLL_RELEASE_FD", gate_value, 1) ==
		       0);
		assert(setenv("FPLINUX_RADIO_POLL_GATE", "1", 1) == 0);
	}
	strcpy(configured.locale, locale);
	strcpy(configured.input_locale, "en");
	configured.theme = !strcmp(theme, "dark") ?
				   FPLINUX_UI_SESSION_THEME_DARK :
				   FPLINUX_UI_SESSION_THEME_LIGHT;
	radio_listener = fplinux_ui_frame_listen_session(
		getenv("FPLINUX_TEST_RADIO_SOCKET"));
	session_listener = fplinux_ui_frame_listen_session(session_path);
	fplinux_ui_frame_socketpair(wayland);
	application = fork();
	assert(application >= 0);
	if (!application) {
		close(radio_listener);
		close(session_listener);
		close(wayland[0]);
		fplinux_ui_frame_client_environment(wayland[1], session_path);
		assert(setenv("LC_ALL", "C", 1) == 0);
		execv(app, arguments);
		_exit(127);
	}
	close(wayland[1]);
	fplinux_ui_frame_init(&peer, wayland[0], config.screen_width,
			      config.screen_height - profile->status_height -
				      profile->softkey_height,
			      getenv("FPLINUX_TEST_KEYPAD"));
	session = fplinux_ui_frame_accept_session(&peer, session_listener);
	hello = wait_any();
	assert(hello.type == FPLINUX_UI_SESSION_HELLO);
	assert(fplinux_ui_session_send(session, &configured));
	send_lifecycle(FPLINUX_UI_SESSION_FOREGROUND);
	send_visibility(false);
	pump_for(200);
	wait_keyboard();
	fplinux_ui_frame_focus_keyboard(&peer.keyboards[1]);
}

static void reap_app(void)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;
	pid_t finished;
	int status;

	do {
		fplinux_ui_frame_pump(&peer);
		finished = waitpid(application, &status, WNOHANG);
		assert(finished >= 0);
	} while (!finished && fplinux_ui_frame_now_ms() < deadline);
	assert(finished == application);
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	close_radio();
	close(session);
	fplinux_ui_frame_cleanup(&peer);
	close(session_listener);
	close(radio_listener);
	assert(unlink(session_path) == 0);
}

static void finish_app(void)
{
	const struct fplinux_ui_session_message finish = {
		.type = FPLINUX_UI_SESSION_CLOSE,
	};

	send_message(&finish);
	reap_app();
}

static void scenario_clean(void)
{
	if (radio_pending(400))
		assert(0 && "radio request before visibility");
	send_visibility(true);
	accept_radio();
	expect_scan();
	wait_legends("", "", "Cancel");
	press(KEY_F14);
	expect_cancel();
	send_scanned((const unsigned int[]){ 975 }, 1, 0);
	expect_radio_closed();
	wait_legends("Frequency", "", "Exit");
	assert(!radio_pending(300));
	finish_app();
}

static void scenario_previsibility_close(void)
{
	finish_app();
}

static void scenario_reopen(void)
{
	send_visibility(true);
	wait_legends("Frequency", "", "Exit");
	assert(!radio_pending(500));
	finish_app();
}

static void play(unsigned int frequency)
{
	accept_radio();
	expect_play(frequency);
	send_ready();
	wait_legends("Options", "", "Exit");
}

static void stop_playing(void)
{
	press(KEY_OK);
	expect_radio_closed();
	pump_for(100);
}

static void scenario_scan(void)
{
	send_visibility(true);
	wait_legends("Frequency", "", "Exit");
	press(KEY_OK);
	accept_radio();
	expect_scan();
	send_scanned((const unsigned int[]){ 930, 980 }, 2, 0);
	expect_radio_closed();
	play(930);
	stop_playing();
	pump_for(200);

	/* A stopped selection changes without a request. */
	press(KEY_RIGHT);
	assert(!radio_pending(200));
	press(KEY_OK);
	accept_radio();
	expect_play(980);
	send_ready();
	pump_for(200);

	/* A step on the live lease reuses it; a held key after the reply is inert. */
	press(KEY_RIGHT);
	expect_play(930);
	press_held(KEY_RIGHT);
	send_ready();
	pump_for(250);
	release(KEY_RIGHT);
	assert(!radio_readable(200));
	stop_playing();
	finish_app();
}

static void scenario_close_same_poll(void)
{
	const struct fplinux_ui_session_message close = {
		.type = FPLINUX_UI_SESSION_CLOSE,
		.reason = "same-poll-close",
	};

	send_visibility(true);
	wait_legends("Frequency", "", "Exit");
	press(KEY_OK);
	accept_radio();
	expect_scan();
	/* The app is now blocked in poll with the reply fd waited on. */
	wait_poll_gate();
	send_message(&close);
	send_scanned((const unsigned int[]){ 1014, 1045 }, 2, 0);
	release_poll_gate();
	reap_app();
}

static void scenario_cancel_redraw(void)
{
	send_visibility(true);
	wait_legends("Options", "", "Exit");
	wait_commits_quiet();
	save_surface("pointer-before");

	open_menu();
	menu_down(2);
	menu_select();
	accept_radio();
	expect_scan();
	wait_legends("", "", "Cancel");
	wait_commits_quiet();
	save_surface("pointer-search");
	press(KEY_F14);
	expect_cancel();
	send_scanned((const unsigned int[]){ 1014 }, 1, 0);
	expect_radio_closed();
	wait_legends("Options", "", "Exit");
	wait_commits_quiet();
	save_surface("pointer-after");
	finish_app();
}

static void scenario_background(void)
{
	send_visibility(true);
	wait_legends("Frequency", "", "Exit");
	press(KEY_OK);
	accept_radio();
	expect_scan();
	send_lifecycle(FPLINUX_UI_SESSION_BACKGROUND);
	send_visibility(false);
	send_scanned((const unsigned int[]){ 1014, 1045 }, 2, 0);
	expect_radio_closed();
	assert(!radio_pending(300));
	send_visibility(true);
	send_lifecycle(FPLINUX_UI_SESSION_FOREGROUND);
	assert(!radio_pending(300));
	press(KEY_OK);
	accept_radio();
	expect_play(1014);
	send_ready();
	pump_for(250);
	finish_app();
}

static void scenario_merge(void)
{
	static const unsigned int expected[] = { 980, 1014, 1045 };

	send_visibility(true);
	wait_legends("Options", "", "Exit");
	open_menu();
	menu_down(2);
	menu_select();
	accept_radio();
	expect_scan();
	send_scanned((const unsigned int[]){ 1014, 1045 }, 2, 0);
	expect_radio_closed();
	expect_preferences(expected, 3);
	wait_legends("Options", "", "Exit");
	assert(!radio_pending(200));

	/* An empty result keeps the list; a partial result does too. */
	open_menu();
	menu_down(2);
	menu_select();
	accept_radio();
	expect_scan();
	send_scanned(NULL, 0, 0);
	expect_radio_closed();
	expect_preferences(expected, 3);
	wait_legends("Options", "", "Exit");
	open_menu();
	menu_down(2);
	menu_select();
	accept_radio();
	expect_scan();
	send_scanned((const unsigned int[]){ 1050 }, 1, 5);
	expect_radio_closed();
	expect_preferences(expected, 3);
	wait_legends("Options", "", "Exit");
	open_menu();
	menu_down(2);
	menu_select();
	accept_radio();
	expect_scan();
	send_error(EBUSY);
	expect_radio_closed();
	expect_preferences(expected, 3);
	pump_for(200);

	/* A failed publication keeps the old list and starts nothing. */
	assert(save_failure && *save_failure);
	FILE *marker = fopen(save_failure, "w");

	assert(marker);
	assert(fclose(marker) == 0);
	open_menu();
	menu_down(2);
	menu_select();
	accept_radio();
	expect_scan();
	send_scanned((const unsigned int[]){ 1060 }, 1, 0);
	expect_radio_closed();
	expect_preferences(expected, 3);
	assert(!radio_pending(300));
	pump_for(200);

	/* The failed write leaves the visible list and selection intact. */
	assert(visible_text("Storage input/output error"));
	wait_legends("", "", "Close");
	press(KEY_F14);
	wait_legends("Options", "", "Exit");
	pump_for(200);
	assert(visible_text("98.0"));
	assert(!radio_pending(300));
	open_menu();
	menu_select();
	wait_legends("Options", "Listen", "Back");
	pump_for(250);
	assert(visible_text("City"));
	assert(visible_text("98.0 MHz"));
	assert(visible_text("101.4 MHz"));
	assert(visible_text("104.5 MHz"));
	assert(!visible_text("106.0 MHz"));
	finish_app();
}

static void scenario_idle(void)
{
	send_visibility(true);
	wait_legends("Options", "", "Exit");
	assert(!radio_pending(400));
	finish_app();
}

static void scenario_rescan_warning(void)
{
	assert(save_unsynced && *save_unsynced);
	send_visibility(true);
	wait_legends("Options", "", "Exit");
	press(KEY_OK);
	accept_radio();
	expect_play(1080);
	send_ready();
	wait_legends("Options", "", "Exit");
	touch_marker(save_unsynced);
	pump_for(200);
	press(KEY_F13);
	wait_legends("", "Select", "Back");
	menu_down(2);
	menu_select();
	expect_scan();
	send_scanned((const unsigned int[]){ 1014 }, 1, 0);
	expect_radio_closed();
	remove_marker(save_unsynced);
	accept_radio();
	expect_play(1080);
	send_ready();
	/*
	 * The fake unsynced save did not reach disk; the restored READY save
	 * does. Wait for that real file effect while the warning is still open.
	 */
	wait_preferences((const unsigned int[]){ 1014, 1080 }, 2);
	wait_legends("", "", "Close");
	press(KEY_F14);
	wait_legends("Options", "", "Exit");
	press(KEY_OK);
	expect_radio_closed();
	press(KEY_OK);
	accept_radio();
	expect_play(1080);
	send_ready();
	pump_for(250);
	finish_app();
}

static void scenario_autoplay_warning(void)
{
	assert(save_unsynced && *save_unsynced);
	send_visibility(true);
	wait_legends("Frequency", "", "Exit");
	touch_marker(save_unsynced);
	press(KEY_OK);
	accept_radio();
	expect_scan();
	send_scanned((const unsigned int[]){ 980 }, 1, 0);
	expect_radio_closed();
	accept_radio();
	expect_play(980);
	send_error(EBUSY);
	expect_radio_closed();
	/* The storage warning was raised at publication and survives the failure. */
	pump_for(300);
	assert(visible_text("Saving not confirmed"));
	assert(visible_text("Storage input/output error"));
	remove_marker(save_unsynced);
	wait_legends("", "", "Close");
	press(KEY_F14);
	pump_for(200);
	press(KEY_OK);
	accept_radio();
	expect_play(980);
	send_ready();
	pump_for(250);
	finish_app();
}

static void scenario_fallback(void)
{
	send_visibility(true);
	wait_legends("Options", "", "Exit");
	assert(!radio_pending(400));
	press(KEY_OK);
	accept_radio();
	expect_play(980);
	send_ready();
	pump_for(250);
	finish_app();
}

static void scenario_legacy_order(void)
{
	send_visibility(true);
	wait_legends("Options", "", "Exit");
	press(KEY_OK);
	accept_radio();
	expect_play(1045);
	send_ready();
	pump_for(250);
	finish_app();
}

static void scenario_legacy(void)
{
	send_visibility(true);
	wait_legends("Options", "", "Exit");
	open_menu();
	menu_select();
	wait_any();
	for (unsigned int i = 0; i < 24; ++i)
		press(KEY_DOWN);
	press(KEY_OK);
	accept_radio();
	expect_play(1024);
	send_ready();
	wait_legends("Options", "", "Exit");
	finish_app();
}

static void clear_field(unsigned int count)
{
	for (unsigned int i = 0; i < count; ++i)
		press(KEY_F13);
}

static void choose_frequency(unsigned int frequency)
{
	open_menu();
	menu_down(1);
	menu_select();
	wait_legends("Clear", "Listen", "Back");
	clear_field(4);
	press(KEY_NUMERIC_1);
	press(KEY_NUMERIC_0);
	press(KEY_NUMERIC_4);
	press(KEY_NUMERIC_STAR);
	press(KEY_NUMERIC_5);
	press(KEY_OK);
	accept_radio();
	expect_play(frequency);
	send_ready();
	wait_legends("Options", "", "Exit");
}

static void scenario_controls(void)
{
	send_visibility(true);
	wait_legends("Options", "", "Exit");

	/* Direct entry: 1 0 4 * 5 and no list row is added. */
	choose_frequency(1045);
	stop_playing();

	/* An invalid 108.1 keeps the form; Back returns through Options. */
	open_menu();
	menu_down(1);
	menu_select();
	wait_legends("Clear", "Listen", "Back");
	clear_field(5);
	press(KEY_NUMERIC_1);
	press(KEY_NUMERIC_0);
	press(KEY_NUMERIC_8);
	press(KEY_NUMERIC_STAR);
	press(KEY_NUMERIC_1);
	press(KEY_OK);
	assert(!radio_pending(250));
	pump_for(150);
	press(KEY_F14);
	press(KEY_F14);
	pump_for(200);

	/* Frequency mode: 0.1 MHz steps stop at the band edges. */
	open_menu();
	menu_down(4);
	menu_select();
	wait_any();
	press(KEY_OK);
	wait_any();
	press(KEY_DOWN);
	press(KEY_OK);
	pump_for(200);
	open_menu();
	menu_down(1);
	menu_select();
	wait_legends("Clear", "Listen", "Back");
	clear_field(5);
	press(KEY_NUMERIC_1);
	press(KEY_NUMERIC_0);
	press(KEY_NUMERIC_8);
	press(KEY_NUMERIC_STAR);
	press(KEY_NUMERIC_0);
	press(KEY_OK);
	accept_radio();
	expect_play(1080);
	send_ready();
	wait_legends("Options", "", "Exit");
	press(KEY_RIGHT);
	assert(!radio_readable(250));
	stop_playing();

	/* A long hold gives one 0.1 MHz step. */
	open_menu();
	menu_down(1);
	menu_select();
	wait_legends("Clear", "Listen", "Back");
	clear_field(5);
	press(KEY_NUMERIC_1);
	press(KEY_NUMERIC_0);
	press(KEY_NUMERIC_0);
	press(KEY_NUMERIC_STAR);
	press(KEY_NUMERIC_0);
	press(KEY_OK);
	accept_radio();
	expect_play(1000);
	send_ready();
	wait_legends("Options", "", "Exit");
	stop_playing();
	press_held(KEY_RIGHT);
	pump_for(900);
	release(KEY_RIGHT);
	press(KEY_OK);
	accept_radio();
	expect_play(1001);
	send_ready();
	pump_for(250);
	finish_app();
}

static void scenario_rename_delete(void)
{
	send_visibility(true);
	wait_legends("Options", "", "Exit");
	press(KEY_OK);
	accept_radio();
	expect_play(980);
	send_ready();
	pump_for(300);
	open_menu();
	menu_select();
	wait_any();

	/* Rename the focused current station to 123. */
	open_menu();
	menu_down(1);
	menu_select();
	wait_any();
	press(KEY_F14);
	press(KEY_F14);
	press(KEY_F14);
	press(KEY_NUMERIC_1);
	press(KEY_NUMERIC_2);
	press(KEY_NUMERIC_3);
	press(KEY_OK);
	pump_for(250);
	press(KEY_F14);
	wait_legends("", "Select", "Back");
	press(KEY_F14);
	pump_for(200);
	/* Before deleting, the renamed row is visible and personal. */
	expect_station(1, 980, ".ad", 1);

	/* Reopen the list, then remove the current station. */
	open_menu();
	menu_select();
	wait_any();
	open_menu();
	menu_select();
	wait_any();
	press(KEY_OK);
	pump_for(250);
	press(KEY_F14);
	wait_legends("", "Select", "Back");
	press(KEY_F14);
	pump_for(200);
	assert(!radio_readable(250));
	finish_app();
}

static void scenario_remove_last(void)
{
	send_visibility(true);
	wait_legends("Options", "", "Exit");
	press(KEY_OK);
	accept_radio();
	expect_play(1080);
	send_ready();
	wait_legends("Options", "", "Exit");

	/* Open Stations, open the row menu, and remove the only station. */
	open_menu();
	menu_select();
	wait_legends("Options", "Listen", "Back");
	open_menu();
	menu_select();
	wait_any();
	press(KEY_OK);
	pump_for(250);
	/* Removing the last row closes the list; cancel the exit prompt. */
	wait_legends("Options", "", "Back");
	press(KEY_F14);
	wait_legends("", "Select", "Back");
	press(KEY_F14);
	wait_legends("Options", "", "Exit");

	/* Options now starts with Frequency; it must open the direct form. */
	open_menu();
	press(KEY_OK);
	wait_legends("Clear", "Listen", "Back");
	press(KEY_F14);
	pump_for(200);
	finish_app();
}

static void scenario_arrow_persist(void)
{
	send_visibility(true);
	wait_legends("Options", "", "Exit");
	press(KEY_RIGHT);
	assert(!radio_pending(200));
	press(KEY_OK);
	accept_radio();
	expect_play(1001);
	send_ready();
	pump_for(250);
	finish_app();
}

int main(int argc, char **argv)
{
	assert(argc >= 6);
	scenario = argv[5];
	if (argc > 6)
		locale = argv[6];
	if (argc > 7)
		theme = argv[7];
	session_path = argv[2];
	save_failure = getenv("FPLINUX_RADIO_SAVE_FAILURE");
	save_unsynced = getenv("FPLINUX_RADIO_SAVE_UNSYNCED");
	capture_dir = getenv("FPLINUX_TEST_CAPTURE_DIR");
	start_app(argv[1]);
	if (!strcmp(scenario, "clean"))
		scenario_clean();
	else if (!strcmp(scenario, "previsibility-close"))
		scenario_previsibility_close();
	else if (!strcmp(scenario, "reopen"))
		scenario_reopen();
	else if (!strcmp(scenario, "scan"))
		scenario_scan();
	else if (!strcmp(scenario, "background"))
		scenario_background();
	else if (!strcmp(scenario, "close-same-poll"))
		scenario_close_same_poll();
	else if (!strcmp(scenario, "cancel-redraw"))
		scenario_cancel_redraw();
	else if (!strcmp(scenario, "merge"))
		scenario_merge();
	else if (!strcmp(scenario, "idle"))
		scenario_idle();
	else if (!strcmp(scenario, "rescan-warning"))
		scenario_rescan_warning();
	else if (!strcmp(scenario, "autoplay-warning"))
		scenario_autoplay_warning();
	else if (!strcmp(scenario, "legacy"))
		scenario_legacy();
	else if (!strcmp(scenario, "fallback"))
		scenario_fallback();
	else if (!strcmp(scenario, "legacy-order"))
		scenario_legacy_order();
	else if (!strcmp(scenario, "controls"))
		scenario_controls();
	else if (!strcmp(scenario, "rename-delete"))
		scenario_rename_delete();
	else if (!strcmp(scenario, "remove-last"))
		scenario_remove_last();
	else if (!strcmp(scenario, "arrow-persist"))
		scenario_arrow_persist();
	else
		assert(0 && "unknown scenario");
	return 0;
}
