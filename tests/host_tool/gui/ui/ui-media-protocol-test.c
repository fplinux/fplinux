/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-ui-session-internal.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define ARRAY_SIZE(array) (sizeof(array) / sizeof((array)[0]))
#define RAW_PACKET(bytes) { (const uint8_t *)(bytes), sizeof(bytes) - 1 }
/* CONFIG header and its nine fields preceding the media capabilities. */
#define CONFIG_DEFAULTS "\x82\x08\x8f\x00\x60\x60\x60\x00\x00\x00\x60\x60"
#define VIBRATE "\x83\x18\x1a"

struct raw_packet {
	const uint8_t *data;
	size_t length;
};

static unsigned int failures;

static void check(bool condition, const char *description)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", description);
		++failures;
	}
}

static int receive_raw(int sender, int receiver, struct raw_packet packet,
		       struct fplinux_ui_session_message *message)
{
	if (send(sender, packet.data, packet.length, 0) !=
	    (ssize_t)packet.length)
		return -2;
	return fplinux_ui_session_receive(receiver, message);
}

static bool receive_matches(int receiver, struct raw_packet expected)
{
	uint8_t packet[256];
	ssize_t bytes = recv(receiver, packet, sizeof(packet),
			     MSG_TRUNC | MSG_DONTWAIT);

	return bytes == (ssize_t)expected.length &&
	       expected.length <= sizeof(packet) &&
	       !memcmp(packet, expected.data, expected.length);
}

static void check_capabilities(int sender, int receiver)
{
	static const struct {
		bool audio;
		bool background_audio;
		bool vibration;
		unsigned int light_effects;
		struct raw_packet wire;
	} cases[] = {
		{ false, false, false, 0,
		  RAW_PACKET(CONFIG_DEFAULTS "\xf4\xf4\xf4\xf4\xf4\x00") },
		{ true, false, false, 0,
		  RAW_PACKET(CONFIG_DEFAULTS "\xf5\xf4\xf4\xf4\xf4\x00") },
		{ false, false, true, 0,
		  RAW_PACKET(CONFIG_DEFAULTS "\xf4\xf4\xf5\xf4\xf4\x00") },
		{ true, true, true, 3,
		  RAW_PACKET(CONFIG_DEFAULTS "\xf5\xf5\xf5\xf4\xf4\x03") },
	};
	struct fplinux_ui_session_message received;

	for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
		struct fplinux_ui_session_message sent = {
			.type = FPLINUX_UI_SESSION_CONFIG,
			.audio = cases[i].audio,
			.background_audio = cases[i].background_audio,
			.vibration = cases[i].vibration,
			.light_effects = cases[i].light_effects,
		};
		int result;

		check(fplinux_ui_session_send(sender, &sent) &&
			      receive_matches(receiver, cases[i].wire),
		      "CONFIG encodes the independent capability fields");
		result =
			receive_raw(sender, receiver, cases[i].wire, &received);
		check(result == 1 &&
			      received.type == FPLINUX_UI_SESSION_CONFIG &&
			      received.audio == cases[i].audio &&
			      received.background_audio ==
				      cases[i].background_audio &&
			      received.vibration == cases[i].vibration &&
			      received.light_effects == cases[i].light_effects,
		      "CONFIG decodes the independent capability fields");
	}
}

static void check_patterns(int sender, int receiver)
{
	static const struct {
		unsigned int count;
		unsigned int pattern[5];
		bool repeat;
		struct raw_packet wire;
	} cases[] = {
		{ 0, { 0 }, false, RAW_PACKET(VIBRATE "\x80\xf4") },
		{ 2,
		  { 0, 50 },
		  false,
		  RAW_PACKET(VIBRATE "\x82\x00\x18\x32\xf4") },
		{ 2,
		  { 60000, 3000 },
		  false,
		  RAW_PACKET(VIBRATE "\x82\x19\xea\x60\x19\x0b\xb8\xf4") },
		{ 3,
		  { 0, 200, 0 },
		  false,
		  RAW_PACKET(VIBRATE "\x83\x00\x18\xc8\x00\xf4") },
		{ 3,
		  { 60000, 50, 60000 },
		  true,
		  RAW_PACKET(VIBRATE
			     "\x83\x19\xea\x60\x18\x32\x19\xea\x60\xf5") },
		{ 3,
		  { 40, 200, 60 },
		  true,
		  RAW_PACKET(VIBRATE "\x83\x18\x28\x18\xc8\x18\x3c\xf5") },
		{ 4,
		  { 0, 1500, 100, 1500 },
		  true,
		  RAW_PACKET(VIBRATE
			     "\x84\x00\x19\x05\xdc\x18\x64\x19\x05\xdc\xf5") },
		{ 5,
		  { 0, 100, 60000, 100, 60000 },
		  true,
		  RAW_PACKET(
			  VIBRATE
			  "\x85\x00\x18\x64\x19\xea\x60\x18\x64\x19\xea\x60\xf5") },
	};
	struct fplinux_ui_session_message received;

	for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
		struct fplinux_ui_session_message sent = {
			.type = FPLINUX_UI_SESSION_VIBRATE,
			.pattern_count = cases[i].count,
			.repeat = cases[i].repeat,
		};
		int result;

		memcpy(sent.pattern, cases[i].pattern,
		       cases[i].count * sizeof(sent.pattern[0]));
		check(fplinux_ui_session_vibrate_valid(&sent) &&
			      fplinux_ui_session_send(sender, &sent) &&
			      receive_matches(receiver, cases[i].wire),
		      "VIBRATE encodes the expected duration array and repeat flag");
		result =
			receive_raw(sender, receiver, cases[i].wire, &received);
		check(result == 1 &&
			      received.type == FPLINUX_UI_SESSION_VIBRATE &&
			      received.pattern_count == cases[i].count &&
			      received.repeat == cases[i].repeat &&
			      !memcmp(received.pattern, cases[i].pattern,
				      cases[i].count * sizeof(sent.pattern[0])),
		      "VIBRATE decodes stops, one-shots and repeats at duration bounds");
	}
}

static void check_pattern_capacity(int sender, int receiver)
{
	uint8_t wire[5 + 65 * 2 + 1] = { 0x83, 0x18, 0x1a, 0x98 };
	struct fplinux_ui_session_message received;
	struct fplinux_ui_session_message sent = {
		.type = FPLINUX_UI_SESSION_VIBRATE,
		.pattern_count = 64,
	};
	struct raw_packet packet = { .data = wire };

	for (unsigned int i = 0; i < 64; ++i)
		sent.pattern[i] = i % 2 ? 50 : 100;
	for (unsigned int count = 64; count <= 65; ++count) {
		int result;

		wire[4] = count;
		for (unsigned int i = 0; i < count; ++i) {
			wire[5 + i * 2] = 0x18;
			wire[6 + i * 2] = i % 2 ? 0x32 : 0x64;
		}
		packet.length = 5 + count * 2 + 1;
		wire[packet.length - 1] = 0xf4;
		if (count == 64) {
			check(fplinux_ui_session_send(sender, &sent) &&
				      receive_matches(receiver, packet),
			      "VIBRATE encodes all 64 durations");
			result = receive_raw(sender, receiver, packet,
					     &received);
			check(result == 1 &&
				      received.type ==
					      FPLINUX_UI_SESSION_VIBRATE &&
				      received.pattern_count == 64 &&
				      !received.repeat &&
				      !memcmp(received.pattern, sent.pattern,
					      64 * sizeof(sent.pattern[0])),
			      "the CBOR peer can send all 64 durations");
		} else {
			errno = 0;
			result = receive_raw(sender, receiver, packet,
					     &received);
			check(result == -1 && errno == EPROTO,
			      "the CBOR peer cannot send 65 durations");
		}
	}
}

static void check_light_effects(int sender, int receiver)
{
	static const struct {
		uint32_t serial;
		struct fplinux_ui_light_effect effect;
		struct raw_packet wire;
	} cases[] = {
		{ 300,
		  { .resources = FPLINUX_UI_LIGHT_SCREEN |
				 FPLINUX_UI_LIGHT_KEYPAD,
		    .display_level = 7,
		    .keypad_on = true },
		  RAW_PACKET("\x85\x18\x28\x19\x01\x2c\x03\x07\xf5") },
		{ 7, { 0 }, RAW_PACKET("\x85\x18\x28\x07\x00\x00\xf4") },
	};
	struct fplinux_ui_session_message received;

	for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
		struct fplinux_ui_session_message sent = {
			.type = FPLINUX_UI_SESSION_LIGHT_EFFECT,
			.serial = cases[i].serial,
			.light_effect = cases[i].effect,
		};
		int result;

		check(fplinux_ui_session_send(sender, &sent) &&
			      receive_matches(receiver, cases[i].wire),
		      "LIGHT_EFFECT encodes the request and clear vectors");
		result =
			receive_raw(sender, receiver, cases[i].wire, &received);
		check(result == 1 &&
			      received.type ==
				      FPLINUX_UI_SESSION_LIGHT_EFFECT &&
			      received.serial == cases[i].serial &&
			      received.light_effect.resources ==
				      cases[i].effect.resources &&
			      received.light_effect.display_level ==
				      cases[i].effect.display_level &&
			      received.light_effect.keypad_on ==
				      cases[i].effect.keypad_on,
		      "LIGHT_EFFECT decodes the request and clear vectors");
	}
}

static void check_invalid_packets(int sender, int receiver)
{
	static const struct {
		const char *description;
		struct raw_packet wire;
	} cases[] = {
		{ "VIBRATE omits its payload", RAW_PACKET("\x81\x18\x1a") },
		{ "VIBRATE omits repeat", RAW_PACKET("\x82\x18\x1a\x80") },
		{ "VIBRATE has a trailing field",
		  RAW_PACKET("\x84\x18\x1a\x80\xf4\xf5") },
		{ "VIBRATE pattern is null", RAW_PACKET(VIBRATE "\xf6\xf4") },
		{ "VIBRATE pattern is boolean",
		  RAW_PACKET(VIBRATE "\xf4\xf4") },
		{ "VIBRATE pattern is text", RAW_PACKET(VIBRATE "\x65"
								"0,200"
								"\xf4") },
		{ "VIBRATE has only an initial wait",
		  RAW_PACKET(VIBRATE "\x81\x00\xf4") },
		{ "VIBRATE pulse below 50 ms",
		  RAW_PACKET(VIBRATE "\x82\x00\x18\x31\xf4") },
		{ "VIBRATE pulse above 3000 ms",
		  RAW_PACKET(VIBRATE "\x82\x00\x19\x0b\xb9\xf4") },
		{ "VIBRATE initial wait above 60000 ms",
		  RAW_PACKET(VIBRATE "\x82\x19\xea\x61\x18\x32\xf4") },
		{ "VIBRATE final pause above 60000 ms",
		  RAW_PACKET(VIBRATE "\x83\x00\x18\x32\x19\xea\x61\xf4") },
		{ "VIBRATE interior pause below 100 ms",
		  RAW_PACKET(VIBRATE "\x84\x00\x18\x32\x18\x63\x18\x32\xf4") },
		{ "VIBRATE initial wait is negative",
		  RAW_PACKET(VIBRATE "\x82\x20\x18\x32\xf4") },
		{ "VIBRATE pulse is negative",
		  RAW_PACKET(VIBRATE "\x82\x00\x38\x31\xf4") },
		{ "VIBRATE pulse exceeds uint32",
		  RAW_PACKET(
			  VIBRATE
			  "\x82\x00\x1b\x00\x00\x00\x01\x00\x00\x00\x00\xf4") },
		{ "VIBRATE pulse is a float",
		  RAW_PACKET(VIBRATE "\x82\x00\xf9\x52\x40\xf4") },
		{ "VIBRATE pulse is boolean",
		  RAW_PACKET(VIBRATE "\x82\x00\xf5\xf4") },
		{ "VIBRATE pulse is text", RAW_PACKET(VIBRATE "\x82\x00\x62"
							      "50"
							      "\xf4") },
		{ "VIBRATE pulse is null",
		  RAW_PACKET(VIBRATE "\x82\x00\xf6\xf4") },
		{ "VIBRATE pulse is a map",
		  RAW_PACKET(VIBRATE "\x82\x00\xa0\xf4") },
		{ "VIBRATE repeats an empty pattern",
		  RAW_PACKET(VIBRATE "\x80\xf5") },
		{ "VIBRATE repeats a single pulse without a pause",
		  RAW_PACKET(VIBRATE "\x82\x00\x18\x32\xf5") },
		{ "VIBRATE wrap-around pause below 100 ms",
		  RAW_PACKET(VIBRATE "\x83\x18\x28\x18\x32\x18\x3b\xf5") },
		{ "VIBRATE joined pulses exceed 3000 ms",
		  RAW_PACKET(VIBRATE
			     "\x84\x00\x19\x05\xdc\x18\x64\x19\x05\xdd\xf5") },
		{ "VIBRATE repeat is numeric", RAW_PACKET(VIBRATE "\x80\x00") },
		{ "VIBRATE repeat is text", RAW_PACKET(VIBRATE "\x80\x65"
							       "false") },
		{ "CONFIG omits mandatory fields", RAW_PACKET("\x82\x08\x80") },
		{ "CONFIG audio is numeric",
		  RAW_PACKET(CONFIG_DEFAULTS "\x01\xf4\xf4\xf4\xf4\x00") },
		{ "CONFIG audio is null",
		  RAW_PACKET(CONFIG_DEFAULTS "\xf6\xf4\xf4\xf4\xf4\x00") },
		{ "CONFIG vibration is text",
		  RAW_PACKET(CONFIG_DEFAULTS "\xf4\xf4\x64"
					     "true"
					     "\xf4\xf4\x00") },
		{ "CONFIG offers background audio without audio",
		  RAW_PACKET(CONFIG_DEFAULTS "\xf4\xf5\xf4\xf4\xf4\x00") },
		{ "HOME has a payload", RAW_PACKET("\x82\x05\xf4") },
		{ "LIGHT_EFFECT lacks a request serial",
		  RAW_PACKET("\x85\x18\x28\x00\x03\x07\xf5") },
		{ "LIGHT_EFFECT has an unknown resource",
		  RAW_PACKET("\x85\x18\x28\x07\x04\x00\xf4") },
		{ "LIGHT_EFFECT requests a display level without the screen resource",
		  RAW_PACKET("\x85\x18\x28\x07\x02\x07\xf5") },
		{ "LIGHT_EFFECT display level exceeds 10",
		  RAW_PACKET("\x85\x18\x28\x07\x01\x0b\xf4") },
		{ "LIGHT_EFFECT requests keypad illumination without the keypad resource",
		  RAW_PACKET("\x85\x18\x28\x07\x01\x07\xf5") },
	};
	struct fplinux_ui_session_message received;

	for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
		int result;

		errno = 0;
		result =
			receive_raw(sender, receiver, cases[i].wire, &received);
		check(result == -1 && errno == EPROTO, cases[i].description);
	}
}

static void check_invalid_sends(int sender, int receiver)
{
	static const struct fplinux_ui_session_message cases[] = {
		{ .type = FPLINUX_UI_SESSION_VIBRATE, .pattern_count = 65 },
		{ .type = FPLINUX_UI_SESSION_VIBRATE, .pattern_count = 1 },
		{ .type = FPLINUX_UI_SESSION_VIBRATE,
		  .pattern_count = 2,
		  .pattern = { 0, 49 } },
		{ .type = FPLINUX_UI_SESSION_VIBRATE, .repeat = true },
		{ .type = FPLINUX_UI_SESSION_VIBRATE,
		  .pattern_count = 2,
		  .pattern = { 0, 50 },
		  .repeat = true },
		{ .type = FPLINUX_UI_SESSION_VIBRATE,
		  .pattern_count = 3,
		  .pattern = { 0, 50, 99 },
		  .repeat = true },
		{ .type = FPLINUX_UI_SESSION_VIBRATE,
		  .pattern_count = 4,
		  .pattern = { 0, 1500, 100, 1501 },
		  .repeat = true },
		{ .type = FPLINUX_UI_SESSION_HOME, .audio = true },
		{ .type = FPLINUX_UI_SESSION_HOME, .vibration = true },
		{ .type = FPLINUX_UI_SESSION_LIGHT_EFFECT,
		  .serial = 1,
		  .light_effect = { .resources = FPLINUX_UI_LIGHT_KEYPAD,
				    .display_level = 7 } },
		{ .type = FPLINUX_UI_SESSION_CONFIG,
		  .pattern_count = 2,
		  .pattern = { 0, 50 } },
		{ .type = FPLINUX_UI_SESSION_CONFIG, .repeat = true },
	};
	char byte;

	for (size_t i = 0; i < ARRAY_SIZE(cases); ++i) {
		errno = 0;
		check(!fplinux_ui_session_send(sender, &cases[i]) &&
			      errno == EINVAL,
		      "invalid media values fail before send with EINVAL");
		check(recv(receiver, &byte, 1, MSG_DONTWAIT) == -1 &&
			      (errno == EAGAIN || errno == EWOULDBLOCK),
		      "invalid media values never queue a packet");
	}
}

int main(void)
{
	int pair[2];

	if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) < 0)
		return 2;
	check_capabilities(pair[0], pair[1]);
	check_patterns(pair[0], pair[1]);
	check_pattern_capacity(pair[0], pair[1]);
	check_light_effects(pair[0], pair[1]);
	check_invalid_packets(pair[0], pair[1]);
	check_invalid_sends(pair[0], pair[1]);
	close(pair[0]);
	close(pair[1]);
	return failures ? 1 : 0;
}
