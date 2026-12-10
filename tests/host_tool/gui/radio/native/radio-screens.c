/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include "fplinux-ui-profile.h"
#include "screen-frame.h"
#include "ui-frame-peer.h"

#include <assert.h>
#include <errno.h>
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
static const char *directory;
static const char *session_path;
static const char *scenario;
static const char *locale = "en";
static const char *theme = "light";
static uint32_t serial;
static char last_left[FPLINUX_UI_SESSION_TEXT_BYTES];
static char last_centre[FPLINUX_UI_SESSION_TEXT_BYTES];
static char last_right[FPLINUX_UI_SESSION_TEXT_BYTES];

static void pump_for(unsigned int milliseconds)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + milliseconds;

	while (fplinux_ui_frame_now_ms() < deadline)
		fplinux_ui_frame_pump(&peer);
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

		if (message.type != FPLINUX_UI_SESSION_SOFTKEYS ||
		    strcmp(message.left, translated(left)) ||
		    strcmp(message.centre, translated(centre)) ||
		    strcmp(message.right, translated(right)))
			continue;
		strcpy(last_left, message.left);
		strcpy(last_centre, message.centre);
		strcpy(last_right, message.right);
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

static void accept_radio(void)
{
	radio = fplinux_ui_frame_accept_session(&peer, radio_listener);
}

static void expect_no_radio(unsigned int milliseconds)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + milliseconds;

	do {
		struct pollfd waiting = { .fd = radio_listener,
					  .events = POLLIN };

		if (poll(&waiting, 1, 5) > 0 && (waiting.revents & POLLIN))
			assert(0 && "unexpected radio request");
		fplinux_ui_frame_pump(&peer);
	} while (fplinux_ui_frame_now_ms() < deadline);
}

static void expect_packet(const uint8_t *expected, size_t size)
{
	uint8_t packet[32];
	ssize_t length;

	fplinux_ui_frame_wait_readable(&peer, radio);
	length = recv(radio, packet, sizeof(packet), MSG_TRUNC);
	assert(length == (ssize_t)size && !memcmp(packet, expected, size));
}

static void expect_scan(void)
{
	static const uint8_t scan[] = { 0x81, 1 };

	expect_packet(scan, sizeof(scan));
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

	expect_packet(packet, encode_play(packet, frequency));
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

static void send_scanned(const unsigned int *frequencies, size_t count,
			 int error)
{
	uint8_t packet[128];
	CborEncoder encoder, fields, list;
	size_t size;

	cbor_encoder_init(&encoder, packet, sizeof(packet), 0);
	assert(!cbor_encoder_create_array(&encoder, &fields, 3));
	assert(!cbor_encode_uint(&fields, 5));
	assert(!cbor_encoder_create_array(&fields, &list, count));
	for (size_t i = 0; i < count; ++i)
		assert(!cbor_encode_uint(&list, frequencies[i]));
	assert(!cbor_encoder_close_container(&fields, &list));
	assert(!cbor_encode_uint(&fields, (uint64_t)error));
	assert(!cbor_encoder_close_container(&encoder, &fields));
	size = cbor_encoder_get_buffer_size(&encoder, packet);
	assert(send(radio, packet, size, MSG_NOSIGNAL) == (ssize_t)size);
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

static void open_menu(void)
{
	press(KEY_F13);
	for (;;) {
		struct fplinux_ui_session_message message = wait_any();

		if (message.type != FPLINUX_UI_SESSION_SOFTKEYS)
			continue;
		strcpy(last_left, message.left);
		strcpy(last_centre, message.centre);
		strcpy(last_right, message.right);
		return;
	}
}

static void menu_down(unsigned int count)
{
	for (unsigned int i = 0; i < count; ++i)
		press(KEY_DOWN);
}

static void redraw(void)
{
	const struct fplinux_ui_session_message setting = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.applied = true,
		.serial = ++serial,
		.setting = { .kind = FPLINUX_UI_SETTING_THEME,
			     .operation = FPLINUX_UI_SETTING_RESULT,
			     .value.theme =
				     !strcmp(theme, "dark") ?
					     FPLINUX_UI_SESSION_THEME_DARK :
					     FPLINUX_UI_SESSION_THEME_LIGHT },
	};

	send_message(&setting);
	for (;;) {
		struct fplinux_ui_session_message message = wait_any();

		if (message.type == FPLINUX_UI_SESSION_REDRAW_ACK) {
			assert(message.serial == setting.serial);
			return;
		}
	}
}

static void save_frame(const char *name)
{
	char path[512];

	redraw();
	pump_for(200);
	assert(snprintf(path, sizeof(path), "%s/%s.rgb565", directory, name) <
	       (int)sizeof(path));
	assert(screen_frame_write(path, peer.pixels, peer.width, peer.height,
				  peer.width * sizeof(*peer.pixels)));
	{
		const char *metrics = getenv("FPLINUX_RADIO_METRICS_FILE");
		FILE *source = NULL, *destination = NULL;
		char metrics_path[512];
		int byte;

		if (metrics &&
		    snprintf(metrics_path, sizeof(metrics_path),
			     "%s/%s.metrics.json", directory,
			     name) < (int)sizeof(metrics_path) &&
		    (source = fopen(metrics, "r")) &&
		    (destination = fopen(metrics_path, "w"))) {
			while ((byte = fgetc(source)) != EOF)
				fputc(byte, destination);
			fclose(destination);
			fclose(source);
		} else if (source) {
			fclose(source);
		}
	}
	printf("capture %s %dx%d legends=\"%s|%s|%s\"\n", name, peer.width,
	       peer.height, last_left, last_centre, last_right);
}

static void wait_keyboard(void)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;

	while (!peer.keyboards[1].keyboard &&
	       fplinux_ui_frame_now_ms() < deadline)
		fplinux_ui_frame_pump(&peer);
	assert(peer.keyboards[1].keyboard);
}

static void start_app(const char *app, const char *width_text,
		      const char *height_text)
{
	const struct fplinux_ui_session_message config = {
		.type = FPLINUX_UI_SESSION_CONFIG,
		.mode = FPLINUX_UI_SESSION_INTEGRATED,
	};
	struct fplinux_ui_session_message configured = config;
	struct fplinux_ui_session_message hello;
	const struct fplinux_ui_profile_spec *profile;
	int wayland[2];
	char *arguments[] = { (char *)app, NULL };

	configured.screen_width = atoi(width_text);
	configured.screen_height = atoi(height_text);
	strcpy(configured.locale, locale);
	strcpy(configured.input_locale, "en");
	configured.theme = !strcmp(theme, "dark") ?
				   FPLINUX_UI_SESSION_THEME_DARK :
				   FPLINUX_UI_SESSION_THEME_LIGHT;
	profile = fplinux_ui_profile_spec(fplinux_ui_profile_for_screen(
		configured.screen_width, configured.screen_height));
	assert(profile);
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
	fplinux_ui_frame_init(&peer, wayland[0], configured.screen_width,
			      configured.screen_height -
				      profile->status_height -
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

static void finish_app(void)
{
	const struct fplinux_ui_session_message finish = {
		.type = FPLINUX_UI_SESSION_CLOSE,
	};
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;
	pid_t finished;
	int status;

	send_message(&finish);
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

int main(int argc, char **argv)
{
	assert(argc >= 10);
	scenario = argv[8];
	locale = argv[9];
	if (argc > 10)
		theme = argv[10];
	session_path = argv[5];
	directory = argv[7];
	start_app(argv[1], argv[2], argv[3]);
	if (!strcmp(scenario, "playing") || !strcmp(scenario, "stopped")) {
		send_visibility(true);
		wait_legends("Options", "", "Exit");
		if (!strcmp(scenario, "playing")) {
			press(KEY_OK);
			accept_radio();
			expect_play(
				atoi(getenv("FPLINUX_TEST_PLAY_FREQUENCY")));
			send_ready();
			wait_legends("Options", "", "Exit");
		}
		save_frame(scenario);
	} else if (!strcmp(scenario, "interior")) {
		send_visibility(true);
		wait_legends("Options", "", "Exit");
		press(KEY_OK);
		accept_radio();
		expect_play(atoi(getenv("FPLINUX_TEST_PLAY_FREQUENCY")));
		send_ready();
		wait_legends("Options", "", "Exit");
		save_frame("interior");
	} else if (!strcmp(scenario, "longname") ||
		   !strcmp(scenario, "scroll")) {
		send_visibility(true);
		wait_legends("Options", "", "Exit");
		open_menu();
		press(KEY_OK);
		wait_legends("Options", "Listen", "Back");
		save_frame(scenario);
	} else if (!strcmp(scenario, "error")) {
		send_visibility(true);
		wait_legends("Options", "", "Exit");
		press(KEY_OK);
		accept_radio();
		expect_play(atoi(getenv("FPLINUX_TEST_PLAY_FREQUENCY")));
		send_error(EBUSY);
		expect_radio_closed();
		pump_for(200);
		save_frame("error");
	} else if (!strcmp(scenario, "search")) {
		send_visibility(true);
		accept_radio();
		expect_scan();
		wait_legends("", "", "Cancel");
		save_frame("search");
	} else if (!strcmp(scenario, "empty")) {
		send_visibility(true);
		accept_radio();
		expect_scan();
		send_scanned(NULL, 0, 0);
		expect_radio_closed();
		wait_legends("Frequency", "", "Exit");
		save_frame("empty");
	} else if (!strcmp(scenario, "emptyinitial")) {
		send_visibility(true);
		expect_no_radio(300);
		wait_legends("Frequency", "", "Exit");
		save_frame("emptyinitial");
	} else if (!strcmp(scenario, "stoppedinitial")) {
		send_visibility(true);
		expect_no_radio(300);
		wait_legends("Options", "", "Exit");
		save_frame("stoppedinitial");
	} else if (!strcmp(scenario, "menu")) {
		send_visibility(true);
		wait_legends("Options", "", "Exit");
		open_menu();
		save_frame("menu");
	} else if (!strcmp(scenario, "list")) {
		send_visibility(true);
		wait_legends("Options", "", "Exit");
		open_menu();
		press(KEY_OK);
		wait_legends("Options", "Listen", "Back");
		save_frame("list");
	} else if (!strcmp(scenario, "form")) {
		send_visibility(true);
		wait_legends("Options", "", "Exit");
		open_menu();
		menu_down(1);
		press(KEY_OK);
		wait_legends("Clear", "Listen", "Back");
		save_frame("form");
	} else {
		assert(0 && "unknown scenario");
	}
	finish_app();
	return 0;
}
