/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
/*
 * Host test of the session packet format over a real SOCK_SEQPACKET pair.
 * Literal packets exercise the wire independently from the serializer.
 */
#include "fplinux-ui-session-internal.h"
#include "fplinux-ui-session-scene.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

struct cbor_packet {
	const uint8_t *data;
	size_t length;
};

#define CBOR_PACKET(bytes) { (const uint8_t *)(bytes), sizeof(bytes) - 1 }

static bool fplinux_ui_session_send_frame_ack(
	int fd, enum fplinux_ui_session_message_type type, uint32_t serial)
{
	struct fplinux_ui_session_message message = { .type = type,
						      .serial = serial };

	return fplinux_ui_session_send(fd, &message);
}

static bool
fplinux_ui_session_send_scene(int fd, const struct fplinux_launcher_scene *s)
{
	struct fplinux_ui_session_message m = {
		.type = FPLINUX_UI_SESSION_ACTIVE
	};

	m.serial = s->serial;
	m.token = s->token;
	m.display = s->display;
	m.theme = s->theme;
	m.launcher_view = s->launcher_view;
	m.launcher_catalogue = s->launcher_catalogue;
	m.locked = s->locked;
	m.enabled = s->enabled;
	m.tasks_view = s->tasks_view;
#define COPY_TO_MESSAGE(field) memcpy(m.field, s->field, sizeof(m.field))
	COPY_TO_MESSAGE(app_id);
	COPY_TO_MESSAGE(active_id);
	COPY_TO_MESSAGE(selected_id);
	COPY_TO_MESSAGE(title);
	COPY_TO_MESSAGE(left);
	COPY_TO_MESSAGE(centre);
	COPY_TO_MESSAGE(right);
	COPY_TO_MESSAGE(reason);
	COPY_TO_MESSAGE(notice);
	COPY_TO_MESSAGE(locale);
	COPY_TO_MESSAGE(input_locale);
#undef COPY_TO_MESSAGE
	m.status_bar = s->status_bar;
	m.clock_presentation = s->clock_presentation;
	m.bluetooth_prompt = s->bluetooth_prompt;
	m.clock_ring = s->ring;
	return fplinux_ui_session_send(fd, &m);
}

static int
fplinux_ui_session_receive_for_ui(int fd, struct fplinux_ui_session_message *m,
				  struct fplinux_launcher_scene *s)
{
	int result = fplinux_ui_session_receive(fd, m);

	if (result != 1 || m->type != FPLINUX_UI_SESSION_ACTIVE)
		return result;
	s->serial = m->serial;
	s->token = m->token;
	s->display = m->display;
	s->theme = m->theme;
	s->launcher_view = m->launcher_view;
	s->launcher_catalogue = m->launcher_catalogue;
	s->locked = m->locked;
	s->enabled = m->enabled;
	s->tasks_view = m->tasks_view;
#define COPY_TO_SCENE(field) memcpy(s->field, m->field, sizeof(s->field))
	COPY_TO_SCENE(app_id);
	COPY_TO_SCENE(active_id);
	COPY_TO_SCENE(selected_id);
	COPY_TO_SCENE(title);
	COPY_TO_SCENE(left);
	COPY_TO_SCENE(centre);
	COPY_TO_SCENE(right);
	COPY_TO_SCENE(reason);
	COPY_TO_SCENE(notice);
	COPY_TO_SCENE(locale);
	COPY_TO_SCENE(input_locale);
#undef COPY_TO_SCENE
	s->status_bar = m->status_bar;
	s->clock_presentation = m->clock_presentation;
	s->bluetooth_prompt = m->bluetooth_prompt;
	s->ring = m->clock_ring;
	return 1;
}

static bool
fplinux_ui_session_send_clock_request(int fd, uint32_t serial,
				      const struct clock_request *request)
{
	struct fplinux_ui_session_message m = { .type = FPLINUX_UI_SESSION_CLOCK,
						.serial = serial,
						.clock_request = *request };

	return fplinux_ui_session_send(fd, &m);
}

static unsigned int failures;

static void check(bool condition, const char *message)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", message);
		++failures;
	}
}

static int receive_bytes(int sender, int receiver, const uint8_t *packet,
			 size_t length,
			 struct fplinux_ui_session_message *message)
{
	if (send(sender, packet, length, 0) != (ssize_t)length)
		return -2;
	return fplinux_ui_session_receive(receiver, message);
}

static void check_frame_ack_packets(int sender, int receiver)
{
	/* [ACTIVE_ACK, 4294967295] */
	static const uint8_t valid[] = {
		0x82, 0x11, 0x1a, 0xff, 0xff, 0xff, 0xff,
	};
	static const uint8_t invalid[][11] = {
		{ 0x82, 0x11, 0x00 }, /* zero */
		{ 0x82, 0x11, 0x20 }, /* negative */
		{ 0x82, 0x11, 0x61, '1' }, /* string */
		{ 0x82, 0x11, 0x01, 0x00 }, /* trailing byte */
		{ 0x83, 0x11, 0x01, 0x00 }, /* extra field */
		{ 0x82, 0x11, 0x1a, 0xff }, /* truncated */
		{ 0x82, 0x11, 0x1b, 0, 0, 0, 1, 0, 0, 0, 0 }, /* 2^32 */
	};
	static const size_t invalid_sizes[] = { 3, 3, 4, 4, 4, 4, 11 };
	struct fplinux_ui_session_message message;
	uint8_t encoded[sizeof(valid) + 1];

	check(receive_bytes(sender, receiver, valid, sizeof(valid), &message) ==
			      1 &&
		      message.type == FPLINUX_UI_SESSION_ACTIVE_ACK &&
		      message.serial == UINT32_MAX,
	      "a two-field CBOR acknowledgment preserves the full serial");
	check(fplinux_ui_session_send_frame_ack(
		      sender, FPLINUX_UI_SESSION_ACTIVE_ACK, UINT32_MAX) &&
		      recv(receiver, encoded, sizeof(encoded), 0) ==
			      (ssize_t)sizeof(valid) &&
		      !memcmp(encoded, valid, sizeof(valid)),
	      "the acknowledgment puts only its type and serial on the socket");
	for (size_t i = 0; i < sizeof(invalid_sizes) / sizeof(invalid_sizes[0]);
	     ++i)
		check(receive_bytes(sender, receiver, invalid[i],
				    invalid_sizes[i], &message) == -1 &&
			      errno == EPROTO,
		      "an invalid CBOR acknowledgment is rejected");
}

static bool send_raw_frame(int sender, const void *packet, size_t bytes,
			   int frame_fd, unsigned int count)
{
	union {
		struct cmsghdr alignment;
		char bytes[CMSG_SPACE(253 * sizeof(int))];
	} control = { 0 };
	struct iovec iov = { .iov_base = (void *)packet, .iov_len = bytes };
	struct msghdr header = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
		.msg_control = control.bytes,
		.msg_controllen = CMSG_SPACE(count * sizeof(int)),
	};
	struct cmsghdr *rights = CMSG_FIRSTHDR(&header);

	rights->cmsg_level = SOL_SOCKET;
	rights->cmsg_type = SCM_RIGHTS;
	rights->cmsg_len = CMSG_LEN(count * sizeof(int));
	for (unsigned int i = 0; i < count; ++i)
		memcpy((char *)CMSG_DATA(rights) + i * sizeof(int), &frame_fd,
		       sizeof(frame_fd));
	return sendmsg(sender, &header, 0) == (ssize_t)bytes;
}

static unsigned int open_descriptors(void)
{
	unsigned int count = 0;

	/* Every descriptor created by this harness is below this bound. */
	for (int fd = 0; fd < 1024; ++fd)
		if (fcntl(fd, F_GETFD) >= 0)
			++count;
	return count;
}

static void check_scene_wire(int sender, int receiver)
{
	enum { RING_OFFSET = 47 };

	/* [ACTIVE, [serial, token, display, theme, view, catalogue,
	 *           locked, launching, tasks, eleven strings,
	 *           status, clocks, Bluetooth prompt, ring]]
	 */
	static const uint8_t bytes[] = {
		0x82, 0x09, 0x98, 0x18, 0,    0,    0,	  0,	1,
		1,    0xf4, 0xf4, 0xf4, 0x60, 0x60, 0x60, 0x60, 0x60,
		0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0x85, 0x20, 0xf4,
		0xf4, 0xf4, 0xf4, 0x87, 0xf4, 0,    0,	  0x60, 0,
		0,    0,    0x88, 0,	0,    0,    0,	  0xf4, 0xf4,
		0x40, 0x40, 0x83, 0x8a, 0,    0,    0,	  0,	0x60,
		0,    0,    0,	  0xf4, 0,    5,    0,
	};
	static const struct {
		size_t offset;
		uint8_t value;
	} invalid[] = {
		{ 3, 0x17 }, /* scene arity */
		{ 6, 0x03 }, /* display enum */
		{ 7, 0x02 }, /* theme enum */
		{ 8, 0x03 }, /* Tasks is a separate flag */
		{ 9, 0x03 }, /* catalogue enum */
		{ 12, 0xf6 }, /* Tasks visibility must be boolean */
		{ 23, 0x40 }, /* input language must be text */
		{ 24, 0x84 }, /* status arity */
		{ 25, 0x21 }, /* battery percentage below -1 */
		{ 31, 0x01 }, /* analog display must be boolean */
		{ 33, 0x20 }, /* monotonic deadlines cannot be negative */
		{ 39, 0x01 }, /* active Bluetooth offer without an id */
		{ 45, 0x60 }, /* Bluetooth peer must be bytes */
		{ 59, 0x00 }, /* snooze duration cannot be zero */
	};
	struct fplinux_ui_session_message message;
	struct fplinux_launcher_scene scene;
	const struct fplinux_launcher_scene sent = {
		.launcher_view = FPLINUX_UI_LAUNCHER_VIEW_HOME,
		.launcher_catalogue = FPLINUX_UI_LAUNCHER_CATALOGUE_GRID,
		.status_bar.battery = -1,
		.ring.snooze_minutes = 5,
	};
	uint8_t packet[sizeof(bytes) + 1];

	check(send(sender, bytes, sizeof(bytes), 0) == (ssize_t)sizeof(bytes) &&
		      fplinux_ui_session_receive_for_ui(receiver, &message,
							&scene) == 1 &&
		      message.type == FPLINUX_UI_SESSION_ACTIVE &&
		      !scene.serial && scene.status_bar.battery == -1 &&
		      !scene.tasks_view && !scene.clock_presentation.analog &&
		      scene.ring.event.kind == CLOCK_EVENT_NONE &&
		      scene.ring.snooze_minutes == 5,
	      "a literal telemetry scene clears indicators, overlays and events");
	check(fplinux_ui_session_send_scene(sender, &sent) &&
		      recv(receiver, packet, sizeof(packet), 0) ==
			      (ssize_t)sizeof(bytes) &&
		      !memcmp(packet, bytes, sizeof(bytes)),
	      "a scene places native status, clock, Bluetooth and ring items on the socket");
	struct fplinux_launcher_scene invalid_scene = sent;

	invalid_scene.display = (enum fplinux_ui_session_display)3;
	check(!fplinux_ui_session_send_scene(sender, &invalid_scene),
	      "scene sender rejects an invalid display");
	invalid_scene = sent;
	invalid_scene.theme = (enum fplinux_ui_session_theme)2;
	check(!fplinux_ui_session_send_scene(sender, &invalid_scene),
	      "scene sender rejects an invalid theme");
	invalid_scene = sent;
	invalid_scene.launcher_view = FPLINUX_UI_LAUNCHER_VIEW_TASKS;
	check(!fplinux_ui_session_send_scene(sender, &invalid_scene),
	      "scene sender uses the separate Tasks flag");
	invalid_scene = sent;
	invalid_scene.launcher_catalogue =
		(enum fplinux_ui_launcher_catalogue)3;
	check(!fplinux_ui_session_send_scene(sender, &invalid_scene),
	      "scene sender rejects an invalid catalogue");
	invalid_scene = sent;
	invalid_scene.tasks_view = true;
	check(fplinux_ui_session_send_scene(sender, &invalid_scene) &&
		      fplinux_ui_session_receive_for_ui(receiver, &message,
							&scene) == 1 &&
		      scene.tasks_view,
	      "scene sender and receiver preserve Tasks visibility");
	memcpy(packet, bytes, RING_OFFSET);
	packet[RING_OFFSET] = 0xf6;
	check(send(sender, packet, RING_OFFSET + 1, 0) == RING_OFFSET + 1 &&
		      fplinux_ui_session_receive_for_ui(receiver, &message,
							&scene) == 1 &&
		      !scene.ring.snooze_minutes &&
		      scene.ring.event.kind == CLOCK_EVENT_NONE,
	      "an unavailable Clock supplies an empty ring");
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
		memcpy(packet, bytes, sizeof(bytes));
		packet[invalid[i].offset] = invalid[i].value;
		check(send(sender, packet, sizeof(bytes), 0) ==
				      (ssize_t)sizeof(bytes) &&
			      fplinux_ui_session_receive_for_ui(
				      receiver, &message, &scene) == -1 &&
			      errno == EPROTO,
		      "an invalid nested or scalar Scene field is rejected");
	}
	check(receive_bytes(sender, receiver, bytes, sizeof(bytes), &message) ==
			      1 &&
		      message.type == FPLINUX_UI_SESSION_ACTIVE,
	      "a scene is delivered through the regular receive boundary");
	int descriptor = open("/dev/null", O_RDONLY | O_CLOEXEC);

	check(descriptor >= 0,
	      "a descriptor is available for the scene rejection");
	if (descriptor >= 0) {
		unsigned int count = open_descriptors();

		check(send_raw_frame(sender, bytes, sizeof(bytes), descriptor,
				     1) &&
			      fplinux_ui_session_receive_for_ui(
				      receiver, &message, &scene) == -1 &&
			      errno == EPROTO && open_descriptors() == count,
		      "a scene cannot carry or leak an attached descriptor");
		close(descriptor);
	}
}

static void check_launch_frame(int sender, int receiver)
{
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET("\x81\x01"), /* READY cannot carry a descriptor. */
		CBOR_PACKET(
			"\x82\x02\x82\x60\xf6"), /* LAUNCH without a frame */
		CBOR_PACKET("\x82\x02\x82\x60\x82\x00\x02"), /* Zero width */
		CBOR_PACKET(
			"\x82\x02\x82\x60\x82\x19\x01\x40\x18\xf1"), /* Oversized area */
		CBOR_PACKET(
			"\x82\x02\x82\x60\x83\x02\x02\x04"), /* Extra frame field */
		CBOR_PACKET("\x82\x02\x82\x60\x82\x02"), /* Missing height */
		CBOR_PACKET(
			"\x82\x02\x82\x60\x82\x02\x02\x00"), /* Trailing byte */
	};
	static const uint8_t launch[] = { 0x82, 2, 0x82, 0x60, 0x82, 2, 2 };
	const uint16_t pixels[] = { 0x1234, 0xffff, 0, 0xabcd };
	uint16_t copied[4] = { 0 };
	struct fplinux_ui_session_message sent = {
		.type = FPLINUX_UI_SESSION_LAUNCH,
		.width = 2,
		.height = 2,
		.has_frame = true,
	};
	struct fplinux_ui_session_message received = { 0 };
	unsigned int baseline = open_descriptors();
	unsigned int with_producer;
	int producer = memfd_create("session-launch-test", MFD_CLOEXEC);

	check(producer >= 0, "the snapshot producer opens a memfd");
	if (producer < 0)
		return;
	check(write(producer, pixels, sizeof(pixels)) ==
		      (ssize_t)sizeof(pixels),
	      "the producer writes tightly packed RGB565");
	sent.frame_fd = producer;
	strcpy(sent.app_id, "org.example.notes");
	check(fplinux_ui_session_send(sender, &sent),
	      "LAUNCH sends its snapshot");
	close(producer);
	check(fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.has_frame && received.frame_fd >= 0 &&
		      received.type == FPLINUX_UI_SESSION_LAUNCH &&
		      received.width == 2 && received.height == 2 &&
		      !strcmp(received.app_id, sent.app_id),
	      "LAUNCH receives one owned descriptor after the producer closes");
	if (received.has_frame) {
		check((fcntl(received.frame_fd, F_GETFD) & FD_CLOEXEC) != 0 &&
			      pread(received.frame_fd, copied, sizeof(copied),
				    0) == (ssize_t)sizeof(copied) &&
			      !memcmp(copied, pixels, sizeof(pixels)),
		      "the received descriptor is CLOEXEC and keeps the pixels alive");
		close(received.frame_fd);
	}
	check(open_descriptors() == baseline,
	      "the caller closes its owned snapshot");
	producer = memfd_create("session-launch-invalid", MFD_CLOEXEC);
	check(producer >= 0, "the invalid-packet producer opens a memfd");
	if (producer < 0)
		return;
	check(receive_bytes(sender, receiver, launch, sizeof(launch),
			    &received) == -1 &&
		      errno == EPROTO && !received.has_frame,
	      "a framed LAUNCH without a descriptor transfers no ownership");
	with_producer = open_descriptors();
	sent.frame_fd = producer;
	const int orientations[][2] = { { 240, 320 }, { 320, 240 } };

	for (unsigned int i = 0;
	     i < sizeof(orientations) / sizeof(orientations[0]); ++i) {
		sent.width = orientations[i][0];
		sent.height = orientations[i][1];
		check(fplinux_ui_session_send(sender, &sent) &&
			      fplinux_ui_session_receive(receiver, &received) ==
				      1 &&
			      received.has_frame &&
			      received.width == sent.width &&
			      received.height == sent.height,
		      "LAUNCH transports portrait and landscape frame geometry");
		if (received.has_frame)
			close(received.frame_fd);
		check(open_descriptors() == with_producer,
		      "both orientations transfer exactly one owned descriptor");
	}
	sent.width = 2;
	sent.height = 2;
	for (unsigned int i = 0; i < sizeof(invalid) / sizeof(invalid[0]);
	     ++i) {
		received = (struct fplinux_ui_session_message){ 0 };
		check(send_raw_frame(sender, invalid[i].data, invalid[i].length,
				     producer, 1),
		      "a raw invalid packet carries one descriptor");
		check(fplinux_ui_session_receive(receiver, &received) == -1 &&
			      errno == EPROTO && !received.has_frame,
		      "invalid attached packets do not transfer descriptor ownership");
		check(open_descriptors() == with_producer,
		      "an invalid attached packet closes the received descriptor");
	}
	for (unsigned int count = 2; count <= 253; count += 251) {
		check(send_raw_frame(sender, launch, sizeof(launch), producer,
				     count),
		      "a raw LAUNCH can carry extra descriptors");
		check(fplinux_ui_session_receive(receiver, &received) == -1 &&
			      open_descriptors() == with_producer,
		      "extra descriptors are rejected and all are closed");
	}
	char oversized[FPLINUX_UI_SESSION_PACKET_BYTES + 1];

	memset(oversized, ' ', sizeof(oversized));
	memcpy(oversized, launch, sizeof(launch));
	check(send_raw_frame(sender, oversized, sizeof(oversized), producer,
			     1) &&
		      fplinux_ui_session_receive(receiver, &received) == -1 &&
		      open_descriptors() == with_producer,
	      "a truncated body closes its attached descriptor");
	int pass_credentials = 1;

	check(setsockopt(receiver, SOL_SOCKET, SO_PASSCRED, &pass_credentials,
			 sizeof(pass_credentials)) == 0,
	      "the receiver enables kernel-generated credentials");
	check(send_raw_frame(sender, launch, sizeof(launch), producer, 1) &&
		      fplinux_ui_session_receive(receiver, &received) == -1 &&
		      errno == EPROTO && open_descriptors() == with_producer,
	      "unexpected credentials reject the packet and close its descriptor");
	pass_credentials = 0;
	check(setsockopt(receiver, SOL_SOCKET, SO_PASSCRED, &pass_credentials,
			 sizeof(pass_credentials)) == 0,
	      "the receiver restores its ordinary ancillary mode");
	sent.frame_fd = producer;
	sent.type = FPLINUX_UI_SESSION_READY;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "READY cannot send a descriptor");
	sent.type = FPLINUX_UI_SESSION_ACTIVE;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "ACTIVE without an end prompt cannot send a descriptor");
	sent.type = FPLINUX_UI_SESSION_LAUNCH;
	sent.width = 321;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "the producer refuses an oversized snapshot");
	sent.width = 320;
	sent.height = 241;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "the producer refuses a snapshot exceeding the pixel budget");
	sent.width = 2;
	sent.height = 2;
	sent.frame_fd = -1;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "the producer refuses a negative descriptor");
	sent.has_frame = false;
	sent.width = 0;
	sent.height = 0;
	check(fplinux_ui_session_send(sender, &sent) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      !received.has_frame && received.frame_fd == 0,
	      "LAUNCH without a frame preserves the existing zero defaults");
	close(producer);
	check(open_descriptors() == baseline,
	      "LAUNCH rejection leaves no descriptors");
}

static void check_input_locales(int sender, int receiver)
{
	/* [CONFIG, [mode, app, selection, title, width, height, theme,
	 *           "en", "ru", audio, background audio, vibration,
	 *           standby, audio availability, lights]]
	 */
	static const uint8_t languages[] = {
		0x82, 8,   0x8f, 0,   0x60, 0x60, 0x60, 0,    0,    0,	  0x62,
		'e',  'n', 0x62, 'r', 'u',  0xf4, 0xf4, 0xf4, 0xf4, 0xf4, 0,
	};
	static const uint8_t empty[] = {
		0x82, 8,    0x8f, 0,	0x60, 0x60, 0x60, 0,	0,
		0,    0x60, 0x60, 0xf4, 0xf4, 0xf4, 0xf4, 0xf4, 0,
	};
	static const uint8_t mistyped[] = {
		0x82, 8,    0x8f, 0,	0x60, 0x60, 0x60, 0,	0,
		0,    0x60, 0xf6, 0xf4, 0xf4, 0xf4, 0xf4, 0xf4, 0,
	};
	static const char *const bad_codes[] = {
		"r", "russ", "RU", "r1", "ru_RU", "abcdefgh",
	};
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_CONFIG,
	};
	struct fplinux_ui_session_message received;
	struct fplinux_launcher_scene scene;
	const struct fplinux_launcher_scene active = {
		.locale = "ru",
		.input_locale = "eng",
		.ring.snooze_minutes = 5,
	};
	uint8_t packet[sizeof(languages) + 1];

	strcpy(message.locale, "en");
	strcpy(message.input_locale, "ru");
	check(fplinux_ui_session_send(sender, &message) &&
		      recv(receiver, packet, sizeof(packet), 0) ==
			      (ssize_t)sizeof(languages) &&
		      !memcmp(packet, languages, sizeof(languages)),
	      "CONFIG wire assigns each language to its own field");
	check(receive_bytes(sender, receiver, languages, sizeof(languages),
			    &received) == 1 &&
		      !strcmp(received.locale, "en") &&
		      !strcmp(received.input_locale, "ru"),
	      "CONFIG reads independent display and input languages");
	check(fplinux_ui_session_send_scene(sender, &active) &&
		      fplinux_ui_session_receive_for_ui(receiver, &received,
							&scene) == 1 &&
		      !strcmp(scene.locale, "ru") &&
		      !strcmp(scene.input_locale, "eng"),
	      "ACTIVE preserves a distinct three-letter input language");
	check(receive_bytes(sender, receiver, empty, sizeof(empty),
			    &received) == 1 &&
		      !received.locale[0] && !received.input_locale[0],
	      "CONFIG permits both languages to be empty");
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_SETTING,
		.setting = { .kind = FPLINUX_UI_SETTING_INPUT_LOCALE,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.locale = "ru" },
	};
	check(fplinux_ui_session_send(sender, &message) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_SETTING &&
		      received.setting.kind ==
			      FPLINUX_UI_SETTING_INPUT_LOCALE &&
		      received.setting.operation == FPLINUX_UI_SETTING_SET &&
		      !strcmp(received.setting.value.locale, "ru") &&
		      !received.name[0] && !received.value[0],
	      "input language round-trips through the typed setting");
	check(receive_bytes(sender, receiver, mistyped, sizeof(mistyped),
			    &received) == -1 &&
		      errno == EPROTO,
	      "CONFIG requires an input language string");
	memcpy(packet, languages, sizeof(languages));
	packet[14] = 'R';
	check(receive_bytes(sender, receiver, packet, sizeof(languages),
			    &received) == -1 &&
		      errno == EPROTO,
	      "CONFIG rejects uppercase input language codes");
	packet[14] = 'r';
	packet[15] = 0;
	check(receive_bytes(sender, receiver, packet, sizeof(languages),
			    &received) == -1 &&
		      errno == EPROTO,
	      "CONFIG rejects an embedded NUL in the input language");
	message.type = FPLINUX_UI_SESSION_CONFIG;
	message.setting = (struct fplinux_ui_setting){ 0 };
	for (size_t i = 0; i < sizeof(bad_codes) / sizeof(bad_codes[0]); ++i) {
		memset(message.input_locale, 0, sizeof(message.input_locale));
		memcpy(message.input_locale, bad_codes[i],
		       strlen(bad_codes[i]));
		check(!fplinux_ui_session_send(sender, &message) &&
			      errno == EINVAL,
		      "serializer rejects malformed or unterminated input locales");
	}
	strcpy(message.input_locale, "ru");
	message.type = FPLINUX_UI_SESSION_TITLE;
	check(!fplinux_ui_session_send(sender, &message) && errno == EINVAL,
	      "serializer refuses input locale outside CONFIG and ACTIVE");
}

static void check_lifecycle(int sender, int receiver)
{
	static const struct {
		uint8_t packet[3];
		enum fplinux_ui_session_lifecycle expected;
	} cases[] = {
		{ { 0x82, 0x14, 0 }, FPLINUX_UI_SESSION_FOREGROUND },
		{ { 0x82, 0x14, 1 }, FPLINUX_UI_SESSION_BACKGROUND },
		{ { 0x82, 0x14, 2 }, FPLINUX_UI_SESSION_CLOSING },
	};
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET("\x81\x14"), /* missing state */
		CBOR_PACKET("\x82\x14\x03"), /* unknown state */
		CBOR_PACKET("\x82\x14\xf5"), /* wrong type */
		CBOR_PACKET("\x82\x05\x01"), /* HOME carries no lifecycle */
	};
	struct fplinux_ui_session_message received;
	struct fplinux_ui_session_message sent = {
		.type = FPLINUX_UI_SESSION_LIFECYCLE,
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		check(receive_bytes(sender, receiver, cases[i].packet,
				    sizeof(cases[i].packet), &received) == 1 &&
			      received.lifecycle == cases[i].expected,
		      "literal lifecycle state has the defined meaning");
		sent.lifecycle = cases[i].expected;
		check(fplinux_ui_session_send(sender, &sent) &&
			      fplinux_ui_session_receive(receiver, &received) ==
				      1 &&
			      received.type == FPLINUX_UI_SESSION_LIFECYCLE &&
			      received.lifecycle == cases[i].expected,
		      "lifecycle round-trips independently of visibility");
	}
	sent.lifecycle = 3;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "invalid lifecycle state is not sent");
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &received) == -1 &&
			      errno == EPROTO,
		      "invalid or misplaced lifecycle state is rejected");
}

static void check_state_packets(int sender, int receiver)
{
	static const struct cbor_packet dismiss = CBOR_PACKET("\x82\x0f\x6b"
							      "battery-low");
	static const struct cbor_packet select =
		CBOR_PACKET("\x85\x07\x02\x00\x65"
			    "org.a"
			    "\xf4");
	static const uint8_t mode[] = { 0x82, 0x10, 0x02 };
	static const struct cbor_packet busy = CBOR_PACKET("\x83\x13\xf5\x64"
							   "Wait");
	struct fplinux_launcher_scene active = {
		.serial = UINT32_MAX,
		.display = FPLINUX_UI_SESSION_DISPLAY_DIM,
		.locked = true,
		.enabled = true,
		.status_bar = { .battery = 14, .charging = true },
		.theme = FPLINUX_UI_SESSION_THEME_DARK,
		.launcher_view = FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE,
		.launcher_catalogue = FPLINUX_UI_LAUNCHER_CATALOGUE_LIST,
		.ring.snooze_minutes = 5,
	};
	struct fplinux_launcher_scene scene;
	struct fplinux_ui_session_message sent;
	struct fplinux_ui_session_message received;
	struct fplinux_ui_session_message ack = {
		.type = FPLINUX_UI_SESSION_ACTIVE_ACK,
		.serial = UINT32_MAX,
	};

	strcpy(active.active_id, "org.example.notes");
	strcpy(active.left, "Menu");
	strcpy(active.centre, "Открыть");
	strcpy(active.right, "Back");
	strcpy(active.reason, "unlock-press-star");
	strcpy(active.locale, "ru");
	strcpy(active.input_locale, "en");
	strcpy(active.notice, "battery-low");
	check(fplinux_ui_session_send_scene(sender, &active) &&
		      fplinux_ui_session_receive_for_ui(receiver, &received,
							&scene) == 1 &&
		      received.type == FPLINUX_UI_SESSION_ACTIVE &&
		      scene.serial == UINT32_MAX &&
		      scene.display == FPLINUX_UI_SESSION_DISPLAY_DIM &&
		      scene.locked && scene.enabled &&
		      !strcmp(scene.active_id, "org.example.notes") &&
		      !strcmp(scene.left, "Menu") &&
		      !strcmp(scene.centre, "Открыть") &&
		      !strcmp(scene.right, "Back") &&
		      !strcmp(scene.reason, "unlock-press-star") &&
		      !strcmp(scene.locale, "ru") &&
		      !strcmp(scene.input_locale, "en") &&
		      scene.launcher_view ==
			      FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE &&
		      scene.launcher_catalogue ==
			      FPLINUX_UI_LAUNCHER_CATALOGUE_LIST &&
		      scene.status_bar.battery == 14 &&
		      scene.status_bar.charging &&
		      !strcmp(scene.notice, "battery-low") &&
		      scene.theme == FPLINUX_UI_SESSION_THEME_DARK,
	      "ACTIVE round-trips titles, languages, lock, battery and serial");
	check(fplinux_ui_session_send(sender, &ack) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_ACTIVE_ACK &&
		      received.serial == UINT32_MAX,
	      "ACTIVE_ACK preserves the unsigned correlation serial");
	ack.serial = 0;
	check(!fplinux_ui_session_send(sender, &ack) && errno == EINVAL,
	      "ACTIVE_ACK cannot be sent without a serial");
	ack.type = FPLINUX_UI_SESSION_REDRAW_ACK;
	check(!fplinux_ui_session_send(sender, &ack) && errno == EINVAL,
	      "REDRAW_ACK cannot be sent without a serial");
	ack.serial = UINT32_MAX;
	check(fplinux_ui_session_send(sender, &ack) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_REDRAW_ACK &&
		      received.serial == UINT32_MAX,
	      "REDRAW_ACK preserves the applied view serial");
	for (unsigned int i = 0; i < 2; ++i) {
		sent = (struct fplinux_ui_session_message){
			.type = i ? FPLINUX_UI_SESSION_ERROR :
				    FPLINUX_UI_SESSION_SETTING,
			.serial = 23,
			.applied = true,
			.setting = { .kind = FPLINUX_UI_SETTING_THEME,
				     .operation = FPLINUX_UI_SETTING_RESULT,
				     .value.theme =
					     FPLINUX_UI_SESSION_THEME_DARK },
		};
		if (i)
			strcpy(sent.reason, "save-failed");
		check(fplinux_ui_session_send(sender, &sent) &&
			      fplinux_ui_session_receive(receiver, &received) ==
				      1 &&
			      received.type == sent.type &&
			      received.serial == 23 &&
			      received.setting.kind ==
				      FPLINUX_UI_SETTING_THEME &&
			      received.setting.operation ==
				      FPLINUX_UI_SETTING_RESULT &&
			      received.setting.value.theme ==
				      FPLINUX_UI_SESSION_THEME_DARK &&
			      !strcmp(received.reason, i ? "save-failed" : ""),
		      "applied settings and save failures retain their redraw serial");
	}
	sent = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_CONFIG,
		.mode = FPLINUX_UI_SESSION_INTEGRATED,
		.screen_width = 128,
		.screen_height = 128,
	};
	check(fplinux_ui_session_send(sender, &sent) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_CONFIG &&
		      received.mode == FPLINUX_UI_SESSION_INTEGRATED &&
		      received.screen_width == 128 &&
		      received.screen_height == 128 &&
		      received.theme == FPLINUX_UI_SESSION_THEME_LIGHT,
	      "CONFIG preserves the display size for the UI profile");
	check(receive_bytes(sender, receiver, dismiss.data, dismiss.length,
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_DISMISS &&
		      !strcmp(received.notice, "battery-low"),
	      "DISMISS identifies the acknowledged battery notice");
	check(receive_bytes(sender, receiver, select.data, select.length,
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_SELECT &&
		      !strcmp(received.selected_id, "org.a") &&
		      received.launcher_view ==
			      FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE,
	      "SELECT reports the catalogue selection");
	check(receive_bytes(sender, receiver, mode, sizeof(mode), &received) ==
			      1 &&
		      received.mode == FPLINUX_UI_SESSION_FULLSCREEN,
	      "MODE names the fullscreen request");
	check(receive_bytes(sender, receiver, busy.data, busy.length,
			    &received) == 1 &&
		      received.enabled && !strcmp(received.title, "Wait"),
	      "BUSY names the operation and explicit busy phase");
}

static void check_tasks_view(int sender, int receiver)
{
	static const struct cbor_packet with_selection =
		CBOR_PACKET("\x85\x07\x03\x00\x65"
			    "org.a"
			    "\xf5");
	static const uint8_t with_layout[] = { 0x85, 7, 4, 2, 0x60, 0xf5 };
	static const uint8_t open_tasks[] = { 0x85, 7, 3, 0, 0x60, 0xf5 };
	struct fplinux_launcher_scene sent = {
		.tasks_view = true,
		.ring.snooze_minutes = 5,
	};
	struct fplinux_launcher_scene scene;
	struct fplinux_ui_session_message received;

	check(fplinux_ui_session_send_scene(sender, &sent) &&
		      fplinux_ui_session_receive_for_ui(receiver, &received,
							&scene) == 1 &&
		      scene.tasks_view,
	      "ACTIVE preserves the manager-owned Tasks subview");
	sent.tasks_view = false;
	check(fplinux_ui_session_send_scene(sender, &sent) &&
		      fplinux_ui_session_receive_for_ui(receiver, &received,
							&scene) == 1 &&
		      !scene.tasks_view,
	      "ACTIVE returns to the base launcher view");
	check(receive_bytes(sender, receiver, with_selection.data,
			    with_selection.length, &received) == -1 &&
		      errno == EPROTO,
	      "opening Tasks cannot change the base selection");
	check(receive_bytes(sender, receiver, with_layout, sizeof(with_layout),
			    &received) == -1 &&
		      errno == EPROTO,
	      "opening Quick settings cannot change the catalogue layout");
	check(receive_bytes(sender, receiver, open_tasks, sizeof(open_tasks),
			    &received) == 1 &&
		      received.launcher_view ==
			      FPLINUX_UI_LAUNCHER_VIEW_TASKS &&
		      received.enabled,
	      "an overlay request retains the open flag");
	check(!fplinux_ui_session_send(
		      sender,
		      &(const struct fplinux_ui_session_message){
			      .type = FPLINUX_UI_SESSION_SELECT,
			      .name = "list",
		      }) &&
		      errno == EINVAL,
	      "SELECT requires typed C catalogue fields");
}

static void check_playback(int sender, int receiver)
{
	static const enum fplinux_ui_session_playback states[] = {
		FPLINUX_UI_SESSION_PLAYBACK_NONE,
		FPLINUX_UI_SESSION_PLAYBACK_PAUSED,
		FPLINUX_UI_SESSION_PLAYBACK_HELD,
		FPLINUX_UI_SESSION_PLAYBACK_UNAVAILABLE,
		FPLINUX_UI_SESSION_PLAYBACK_PLAYING,
	};
	struct fplinux_ui_session_message message;
	/* [TASKS, [[["music", "Music", background, playback, 1]]]] */
	uint8_t packet[] = { 0x82, 21,	0x81, 0x81, 0x85, 0x65, 'm',
			     'u',  's', 'i',  'c',  0x65, 'M',	'u',
			     's',  'i', 'c',  1,    0,	  1 };
	enum { PLAYBACK = sizeof(packet) - 2 };

	for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); ++i) {
		packet[PLAYBACK] = i;
		check(receive_bytes(sender, receiver, packet, sizeof(packet),
				    &message) == 1 &&
			      message.tasks[0].playback == states[i] &&
			      message.tasks[0].lifecycle ==
				      FPLINUX_UI_SESSION_BACKGROUND,
		      "literal service-owned playback state has typed meaning");
		check(fplinux_ui_session_send(sender, &message) &&
			      fplinux_ui_session_receive(receiver, &message) ==
				      1 &&
			      message.tasks[0].playback == states[i],
		      "task playback round-trips independently of lifecycle");
	}
	packet[PLAYBACK] = 5;
	check(receive_bytes(sender, receiver, packet, sizeof(packet),
			    &message) == -1 &&
		      errno == EPROTO,
	      "unknown task playback is rejected");
}

static void check_status_bar(int sender, int receiver)
{
	struct fplinux_ui_session_message message;
	struct fplinux_launcher_scene scene;
	struct fplinux_launcher_scene sent = {
		.status_bar = {
			.battery = 100,
			.charging = true,
			.wifi = true,
			.alarm = true,
			.background_playing = true,
		},
		.ring.snooze_minutes = 5,
	};

	check(fplinux_ui_session_send_scene(sender, &sent) &&
		      fplinux_ui_session_receive_for_ui(receiver, &message,
							&scene) == 1 &&
		      message.type == FPLINUX_UI_SESSION_ACTIVE &&
		      scene.status_bar.battery == 100 &&
		      scene.status_bar.charging && scene.status_bar.wifi &&
		      scene.status_bar.alarm &&
		      scene.status_bar.background_playing,
	      "ACTIVE carries all status indicators in one snapshot");
	sent.status_bar.battery = 101;
	check(!fplinux_ui_session_send_scene(sender, &sent) && errno == EINVAL,
	      "a sender cannot publish an out-of-range battery level");
}

static void check_clock_presentation(int sender, int receiver)
{
	struct fplinux_ui_session_message received;
	struct fplinux_launcher_scene scene;
	struct fplinux_launcher_scene sent = {
		.clock_presentation = {
			.analog = true,
			.snooze_deadline_ms = UINT64_C(9223372036854775817),
			.alarm_label = "Чай \"утром\"",
			.timer_remaining_ms = 1500,
			.missed_total = UINT64_MAX,
		},
		.ring.snooze_minutes = 5,
	};

	check(fplinux_ui_session_send_scene(sender, &sent) &&
		      fplinux_ui_session_receive_for_ui(receiver, &received,
							&scene) == 1 &&
		      scene.clock_presentation.analog &&
		      !scene.clock_presentation.alarm_utc &&
		      scene.clock_presentation.snooze_deadline_ms ==
			      UINT64_C(9223372036854775817) &&
		      !strcmp(scene.clock_presentation.alarm_label,
			      "Чай \"утром\"") &&
		      scene.clock_presentation.timer_remaining_ms == 1500 &&
		      scene.clock_presentation.missed_total == UINT64_MAX,
	      "snoozed alarms and paused timers retain their independent states");
	sent.clock_presentation.timer_deadline_ms = 1000;
	check(!fplinux_ui_session_send_scene(sender, &sent) && errno == EINVAL,
	      "a timer cannot have a running deadline and paused duration");
}

static void check_clock_packets(int sender, int receiver)
{
	/* [25, UINT32_MAX, [5, UINT64_MAX]] */
	static const uint8_t dismissal[] = {
		0x83, 0x18, 0x19, 0x1a, 0xff, 0xff, 0xff, 0xff, 0x82, 0x05,
		0x1b, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	};
	/* [56, 1, 0, 2] */
	static const uint8_t unavailable[] = {
		0x84, 0x18, 0x38, 0x01, 0x00, 0x02,
	};
	/* [56, 2, 5, 1, 5, [[0, 0, 0, 0, "", 0, 0, 0, false, 0], 5, 2]] */
	static const uint8_t stale_ring[] = {
		0x86, 0x18, 0x38, 0x02, 0x05, 0x01, 0x05,
		0x83, 0x8a, 0x00, 0x00, 0x00, 0x00, 0x60,
		0x00, 0x00, 0x00, 0xf4, 0x00, 0x05, 0x02,
	};
	/* [56, 7, 23, 0, [[10, true, 1, 5], model]], with UINT64_MAX time. */
	static const uint8_t snapshot[] = {
		0x85, 0x18, 0x38, 0x07, 0x17, 0x00, 0x82, 0x84, 0x0a, 0xf5,
		0x01, 0x05, 0x91, 0x1a, 0x65, 0x92, 0x00, 0x80, 0x1b, 0xff,
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x05, 0x07,
		0x00, 0x80, 0x8a, 0x00, 0x00, 0x00, 0x00, 0x60, 0x00, 0x00,
		0x00, 0xf4, 0x00, 0x80, 0x80, 0x00, 0x85, 0x00, 0x01, 0x00,
		0x00, 0x00, 0x83, 0xf4, 0x00, 0x80, 0x80, 0x01, 0x01, 0x01,
	};
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET("\x83\x18\x19\x00\x81\x00"), /* zero serial */
		CBOR_PACKET("\x83\x18\x19\x01\x82\x05"), /* truncated */
		CBOR_PACKET(
			"\x83\x18\x19\x01\x82\x07\x61\x32"), /* text duration */
		CBOR_PACKET("\x83\x18\x19\x01\x81\x00\x00"), /* trailing item */
		CBOR_PACKET(
			"\x85\x18\x19\x01\x60\x60\x81\x00"), /* former format */
		CBOR_PACKET(
			"\x84\x18\x38\x01\x18\x19\x02"), /* unknown operation */
		CBOR_PACKET("\x84\x18\x38\x01\x00\x03"), /* unknown result */
		CBOR_PACKET("\x85\x18\x38\x01\x00\x02\xf6"), /* extra field */
		CBOR_PACKET(
			"\x85\x18\x38\x01\x00\x00\x80"), /* invalid snapshot */
	};
	const struct clock_request request = {
		.op = CLOCK_REQUEST_DISMISS,
		.event_id = UINT64_MAX,
	};
	struct fplinux_ui_session_message received;
	uint8_t encoded[sizeof(snapshot) + 1];

	check(receive_bytes(sender, receiver, unavailable, sizeof(unavailable),
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_CLOCK_REPLY &&
		      received.serial == 1 &&
		      received.clock_reply.operation ==
			      CLOCK_REQUEST_SNAPSHOT &&
		      received.clock_reply.kind == FPLINUX_UI_CLOCK_UNAVAILABLE,
	      "Clock unavailability preserves operation and serial");
	check(receive_bytes(sender, receiver, dismissal, sizeof(dismissal),
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_CLOCK &&
		      received.serial == UINT32_MAX &&
		      received.clock_request.op == CLOCK_REQUEST_DISMISS &&
		      received.clock_request.event_id == UINT64_MAX,
	      "Clock requests preserve the maximum serial and event id");
	check(fplinux_ui_session_send_clock_request(sender, UINT32_MAX,
						    &request) &&
		      recv(receiver, encoded, sizeof(encoded), 0) ==
			      (ssize_t)sizeof(dismissal) &&
		      !memcmp(encoded, dismissal, sizeof(dismissal)),
	      "Clock requests carry the operation and its parameters directly");
	check(receive_bytes(sender, receiver, stale_ring, sizeof(stale_ring),
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_CLOCK_REPLY &&
		      received.serial == 2 &&
		      received.clock_reply.operation == CLOCK_REQUEST_DISMISS &&
		      received.clock_reply.kind == FPLINUX_UI_CLOCK_RING &&
		      received.clock_reply.status == CLOCK_STALE_EVENT &&
		      received.clock_reply.ring.event.kind ==
			      CLOCK_EVENT_NONE &&
		      received.clock_reply.ring.missed_total == 2,
	      "a stale ring result still carries the owner's current state");
	check(receive_bytes(sender, receiver, snapshot, sizeof(snapshot),
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_CLOCK_REPLY &&
		      received.serial == 7 &&
		      received.clock_reply.operation == CLOCK_REQUEST_SAVE &&
		      received.clock_reply.kind == FPLINUX_UI_CLOCK_SNAPSHOT &&
		      received.clock_reply.snapshot.monotonic_ms ==
			      UINT64_MAX &&
		      received.clock_reply.result.status ==
			      CLOCK_STORAGE_ERROR &&
		      received.clock_reply.result.applied &&
		      received.clock_reply.result.storage.state ==
			      FPLINUX_STORAGE_PUBLISHED_UNSYNCED &&
		      received.clock_reply.result.storage.error == EIO,
	      "a Clock snapshot preserves exact time and an accepted write awaiting sync");
	check(fplinux_ui_session_send(sender, &received) &&
		      recv(receiver, encoded, sizeof(encoded), 0) ==
			      (ssize_t)sizeof(snapshot) &&
		      !memcmp(encoded, snapshot, sizeof(snapshot)),
	      "the Clock reply encodes the domain model and result in one packet");
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &received) == -1 &&
			      errno == EPROTO,
		      "Clock packets reject wrong types, arity and trailing bytes");
	check(!fplinux_ui_session_send_clock_request(sender, 0, &request) &&
		      errno == EINVAL,
	      "Clock send requires an identifiable request");
}

static void check_simple_packets(int sender, int receiver)
{
	static const struct {
		enum fplinux_ui_session_message_type type;
		struct cbor_packet packet;
	} cases[] = {
		{ FPLINUX_UI_SESSION_HELLO, CBOR_PACKET("\x82\x00\x71"
							"org.example.notes") },
		{ FPLINUX_UI_SESSION_READY, CBOR_PACKET("\x81\x01") },
		{ FPLINUX_UI_SESSION_TITLE, CBOR_PACKET("\x82\x03\x65"
							"Notes") },
		{ FPLINUX_UI_SESSION_SOFTKEYS, CBOR_PACKET("\x85\x04\xf5\x64"
							   "Menu"
							   "\x64"
							   "Open"
							   "\x64"
							   "Back") },
		{ FPLINUX_UI_SESSION_HOME, CBOR_PACKET("\x81\x05") },
		{ FPLINUX_UI_SESSION_EXIT, CBOR_PACKET("\x82\x06\x00") },
		{ FPLINUX_UI_SESSION_BACK_KEEP_RUNNING,
		  CBOR_PACKET("\x81\x18\x30") },
		{ FPLINUX_UI_SESSION_CLOSE, CBOR_PACKET("\x82\x0a\x60") },
		{ FPLINUX_UI_SESSION_VISIBILITY, CBOR_PACKET("\x82\x0c\xf5") },
		{ FPLINUX_UI_SESSION_KEEP_SCREEN_ON,
		  CBOR_PACKET("\x82\x0d\xf5") },
		{ FPLINUX_UI_SESSION_CANCEL, CBOR_PACKET("\x81\x12") },
	};
	struct fplinux_ui_session_message message;
	uint8_t encoded[128];

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		const struct cbor_packet *packet = &cases[i].packet;

		if (receive_bytes(sender, receiver, packet->data,
				  packet->length, &message) != 1 ||
		    message.type != cases[i].type) {
			check(false,
			      "literal simple packet has the declared type");
			continue;
		}
		check(fplinux_ui_session_send(sender, &message) &&
			      recv(receiver, encoded, sizeof(encoded), 0) ==
				      (ssize_t)packet->length &&
			      !memcmp(encoded, packet->data, packet->length),
		      "simple fields retain their exact wire representation");
	}
	static const uint8_t visible_bar[] = { 0x85, 4, 0xf5, 0x60, 0x60, 0x60 };

	check(receive_bytes(sender, receiver, visible_bar, sizeof(visible_bar),
			    &message) == 1 &&
		      message.type == FPLINUX_UI_SESSION_SOFTKEYS &&
		      message.visible && !message.left[0] &&
		      !message.centre[0] && !message.right[0],
	      "SOFTKEYS reports an occupied local bar independently of its text");
}

static void check_tasks(int sender, int receiver)
{
	static const uint8_t query[] = { 0x82, 21, 0x81, 0xf6 };
	static const uint8_t empty[] = { 0x82, 21, 0x81, 0x80 };
	static const struct cbor_packet snapshot =
		CBOR_PACKET("\x82\x15\x81\x82\x85\x71"
			    "org.example.notes"
			    "\x6e"
			    "Заметки"
			    "\x01\x04\x07"
			    "\x85\x72"
			    "org.example.editor"
			    "\x66"
			    "Editor"
			    "\x02\x00\x1a\xff\xff\xff\xff");
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET("\x82\x15\xf6"), /* Missing payload array */
		CBOR_PACKET("\x82\x15\x81\xa0"), /* Snapshot is not a map */
		CBOR_PACKET("\x82\x16\x61"
			    "a"), /* ACTIVATE without token */
		CBOR_PACKET("\x83\x16\x61"
			    "a"
			    "\x20"), /* Negative token */
		CBOR_PACKET(
			"\x83\x16\x61"
			"a"
			"\x1b\x00\x00\x00\x01\x00\x00\x00\x00"), /* Token wider than uint32 */
		CBOR_PACKET("\x83\x16\x61"
			    "a"
			    "\x61"
			    "1"), /* Text token */
		CBOR_PACKET("\x83\x17\x68"
			    "../notes"
			    "\x01"), /* Invalid app ID */
		CBOR_PACKET("\x83\x17\x60\x01"), /* Empty app ID */
	};
	struct fplinux_ui_session_message sent = {
		.type = FPLINUX_UI_SESSION_TASKS,
	};
	struct fplinux_ui_session_message received;

	check(receive_bytes(sender, receiver, query, sizeof(query),
			    &received) == 1 &&
		      !received.has_tasks,
	      "TASKS query has no snapshot");
	check(receive_bytes(sender, receiver, empty, sizeof(empty),
			    &received) == 1 &&
		      received.has_tasks && !received.task_count,
	      "empty snapshot remains distinct from a query");
	check(receive_bytes(sender, receiver, snapshot.data, snapshot.length,
			    &received) == 1 &&
		      received.task_count == 2 &&
		      !strcmp(received.tasks[0].app_id, "org.example.notes") &&
		      !strcmp(received.tasks[0].title, "Заметки") &&
		      received.tasks[0].token == 7 &&
		      received.tasks[0].playback ==
			      FPLINUX_UI_SESSION_PLAYBACK_PLAYING &&
		      received.tasks[0].lifecycle ==
			      FPLINUX_UI_SESSION_BACKGROUND &&
		      received.tasks[1].token == UINT32_MAX &&
		      received.tasks[1].playback ==
			      FPLINUX_UI_SESSION_PLAYBACK_NONE &&
		      received.tasks[1].lifecycle == FPLINUX_UI_SESSION_CLOSING,
	      "literal task snapshot preserves titles, identities and lifecycle");
	sent = received;
	sent.task_count = 4;
	sent.tasks[2] = (struct fplinux_ui_session_task){
		.app_id = "org.example.third",
		.title = "Third",
		.token = 8,
		.lifecycle = FPLINUX_UI_SESSION_FOREGROUND,
	};
	sent.tasks[3] = (struct fplinux_ui_session_task){
		.app_id = "org.example.fourth",
		.title = "Fourth",
		.token = 9,
		.lifecycle = FPLINUX_UI_SESSION_BACKGROUND,
	};
	check(fplinux_ui_session_send(sender, &sent) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.task_count == 4 &&
		      !strcmp(received.tasks[3].app_id, "org.example.fourth") &&
		      received.tasks[3].token == 9,
	      "full four-task snapshot fits the packet");
	sent.task_count = 5;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "oversized snapshot is rejected before indexing tasks");
	sent.task_count = 4;
	sent.tasks[3].token = 8;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "duplicate instance identities are rejected");
	sent.tasks[3].token = 9;
	strcpy(sent.tasks[3].app_id, "org.example.third");
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "duplicate application identities are rejected");
	const enum fplinux_ui_session_message_type commands[] = {
		FPLINUX_UI_SESSION_ACTIVATE,
		FPLINUX_UI_SESSION_CLOSE_TASK,
	};

	for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
		sent = (struct fplinux_ui_session_message){
			.type = commands[i],
			.app_id = "org.example.notes",
			.token = UINT32_MAX,
		};
		check(fplinux_ui_session_send(sender, &sent) &&
			      fplinux_ui_session_receive(receiver, &received) ==
				      1 &&
			      received.type == commands[i] &&
			      received.token == UINT32_MAX &&
			      !strcmp(received.app_id, "org.example.notes"),
		      "task action preserves app and instance together");
	}
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &received) == -1 &&
			      errno == EPROTO,
		      "invalid task packets are rejected");
}

static void check_close_preparation(int sender, int receiver)
{
	struct fplinux_ui_session_message received;
	const struct fplinux_ui_session_message missing_response = {
		.type = FPLINUX_UI_SESSION_CLOSE_REPLY,
		.serial = 17,
	};
	static const enum fplinux_ui_session_close_response decisions[] = {
		FPLINUX_UI_SESSION_CLOSE_READY,
		FPLINUX_UI_SESSION_CLOSE_CANCEL,
		FPLINUX_UI_SESSION_CLOSE_WAIT,
	};
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET(
			"\x82\x18\x1b\x11"), /* PREPARE_CLOSE without reason */
		CBOR_PACKET("\x83\x18\x1b\x00\x60"), /* unset attempt */
		CBOR_PACKET(
			"\x82\x18\x1c\x07"), /* CLOSE_REPLY without decision */
		CBOR_PACKET("\x83\x18\x1c\x07\x61"
			    "x"), /* decision is not text */
		CBOR_PACKET("\x83\x18\x1c\x07\x04"), /* unknown decision */
		CBOR_PACKET("\x83\x18\x1c\x00\x01"), /* unset attempt */
	};
	static const struct cbor_packet prepare =
		CBOR_PACKET("\x83\x18\x1b\x11\x6a"
			    "user-close");
	static const uint8_t close_ack[] = { 0x82, 0x18, 0x1d, 0x11 };

	check(receive_bytes(sender, receiver, prepare.data, prepare.length,
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_PREPARE_CLOSE &&
		      received.serial == 17 &&
		      !strcmp(received.reason, "user-close"),
	      "ordinary close preparation carries a nonzero attempt serial");
	check(receive_bytes(sender, receiver, close_ack, sizeof(close_ack),
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_CLOSE_ACK &&
		      received.serial == 17 &&
		      fplinux_ui_session_send(sender, &received) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_CLOSE_ACK &&
		      received.serial == 17,
	      "decision frame acknowledgment preserves its close attempt");
	for (size_t i = 0; i < sizeof(decisions) / sizeof(decisions[0]); ++i) {
		uint8_t packet[] = { 0x83, 0x18, 0x1c, 0x11, i + 1 };
		uint8_t encoded[sizeof(packet) + 1];
		const struct fplinux_ui_session_message response = {
			.type = FPLINUX_UI_SESSION_CLOSE_REPLY,
			.serial = 17,
			.close_response = decisions[i],
		};

		check(receive_bytes(sender, receiver, packet, sizeof(packet),
				    &received) == 1 &&
			      received.type == FPLINUX_UI_SESSION_CLOSE_REPLY &&
			      received.serial == 17 &&
			      received.close_response == decisions[i],
		      "close reply preserves its attempt and decision");
		check(fplinux_ui_session_send(sender, &response) &&
			      recv(receiver, encoded, sizeof(encoded), 0) ==
				      (ssize_t)sizeof(packet) &&
			      !memcmp(encoded, packet, sizeof(packet)),
		      "typed close response uses the numeric wire decision");
	}
	check(!fplinux_ui_session_send(sender, &missing_response) &&
		      errno == EINVAL,
	      "CLOSE_REPLY requires a typed C response");
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &received) == -1 &&
			      errno == EPROTO,
		      "missing attempts and unknown close decisions are rejected");
}

static void check_storage_results(int sender, int receiver)
{
	/* [TYPE, [serial, reason, [applied, state, error], [theme, result, dark]]] */
	static const struct {
		struct cbor_packet packet;
		enum fplinux_storage_state state;
		int error;
	} cases[] = {
		{ CBOR_PACKET(
			  "\x82\x0e\x84\x00\x60\x83\xf5\x02\x00\x83\x13\x06\x01"),
		  FPLINUX_STORAGE_DURABLE, 0 },
		{ CBOR_PACKET(
			  "\x82\x0b\x84\x00\x60\x83\xf5\x00\x18\x1c\x83\x13\x06\x01"),
		  FPLINUX_STORAGE_UNPUBLISHED, 28 },
		{ CBOR_PACKET(
			  "\x82\x0b\x84\x00\x60\x83\xf5\x01\x05\x83\x13\x06\x01"),
		  FPLINUX_STORAGE_PUBLISHED_UNSYNCED, 5 },
	};
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\x01\x02\x00\x83\x13\x06\x01"), /* Nonboolean applied */
		CBOR_PACKET(
			"\x82\x0b\x84\x00\x60\x83\xf5\x03\x00\x83\x13\x06\x01"), /* Unknown state */
		CBOR_PACKET(
			"\x82\x0b\x84\x00\x60\x83\xf5\x00\x20\x83\x13\x06\x01"), /* Negative errno */
		CBOR_PACKET(
			"\x82\x0b\x84\x00\x60\x83\xf5\x02\x05\x83\x13\x06\x01"), /* Durable with errno */
		CBOR_PACKET(
			"\x82\x0b\x84\x00\x60\x83\xf5\x01\x00\x83\x13\x06\x01"), /* Unsynced without errno */
		CBOR_PACKET(
			"\x82\x0b\x84\x00\x60\x83\xf4\x02\x00\x83\x13\x06\x01"), /* Unapplied but durable */
		CBOR_PACKET(
			"\x82\x0b\x84\x00\x60\x83\xf4\x01\x05\x83\x13\x06\x01"), /* Unapplied but published */
	};
	struct fplinux_ui_session_message received;
	uint8_t encoded[32];

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		const struct cbor_packet *packet = &cases[i].packet;

		if (receive_bytes(sender, receiver, packet->data,
				  packet->length, &received) != 1) {
			check(false, "the setting reply is received");
			continue;
		}
		check(received.applied &&
			      received.storage_state == cases[i].state &&
			      received.storage_error == cases[i].error,
		      "setting replies distinguish applied state from file durability");
		check(fplinux_ui_session_send(sender, &received) &&
			      recv(receiver, encoded, sizeof(encoded), 0) ==
				      (ssize_t)packet->length &&
			      !memcmp(encoded, packet->data, packet->length),
		      "serialization preserves applied state and the original errno");
	}
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &received) == -1 &&
			      errno == EPROTO,
		      "invalid storage facts are rejected");
}

static void check_setting_packets(int sender, int receiver)
{
	static const uint8_t wifi_off[] = {
		0x82, 14, 0x84, 0, 0x60, 0x83, 0xf4, 0, 0, 0x83, 20, 1, 0xf4,
	};
	static const uint8_t soundfont[] = {
		0x82, 14, 0x84, 0,    0x60, 0x83, 0xf5, 0,   0,
		0x83, 21, 6,	0x65, 'f',  'm',  '1',	'g', 'm',
	};
	static const uint8_t outputs[] = {
		0x82, 14, 0x84, 0, 0x60, 0x83, 0xf5, 0, 0, 0x83, 12, 6, 0x05,
	};
	static const uint8_t step_result[] = {
		0x82, 14, 0x84, 0x18, 57, 0x60, 0x83, 0xf5, 0, 0, 0x83, 7, 6, 9,
	};
	static const uint8_t step_request[] = {
		0x82, 14, 0x84, 0x18, 57, 0x60, 0x83,
		0xf4, 0,  0,	0x83, 7,  4,	0x20,
	};
	/* [SETTING, [serial, reason, [applied, state, error], [kind, op, value]]] */
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\xf4\x00\x00\x83\x14\x01\x01"), /* Wi-Fi state is boolean */
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\xf4\x00\x00\x83\x14\x00\xf5"), /* GET requires null */
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\xf4\x00\x00\x83\x14\x02\xf5"), /* Wi-Fi has no preview */
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\xf4\x00\x00\x83\x15\x01\x60"), /* Empty soundfont */
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\xf4\x00\x00\x83\x15\x01\x07"), /* Numeric soundfont */
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\xf4\x00\x00\x83\x03\x01\x61"
			"3"), /* Volume requires an integer */
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\xf4\x00\x00\x83\x02\x03\x00"), /* CANCEL requires null */
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\xf4\x00\x00\x83\x07\x04\x00"), /* Zero step */
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\xf4\x00\x00\x83\x0b\x01\x04"), /* Unknown audio route */
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\xf5\x00\x00\x83\x0c\x06\x04"), /* Outputs mask must include AUTO */
		CBOR_PACKET(
			"\x82\x0e\x84\x00\x60\x83\xf4\x00\x00\x83\x07\x06\x09"), /* SETTING result must be applied */
		CBOR_PACKET("\x82\x0b\x84\x00\x60\x83\xf4\x00\x00\x82\x66"
			    "volume"
			    "\x60"), /* Known settings require typed errors */
	};
	struct fplinux_ui_session_message received;
	const struct fplinux_ui_session_message step = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.serial = 57,
		.setting = { .kind = FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP,
			     .operation = FPLINUX_UI_SETTING_STEP,
			     .value.step = -1 },
	};
	const struct fplinux_ui_session_message generic_error = {
		.type = FPLINUX_UI_SESSION_ERROR,
		.name = "vibration",
		.value = "start",
		.reason = "unavailable",
	};
	const struct fplinux_ui_session_message unknown = {
		.type = FPLINUX_UI_SESSION_ERROR,
		.name = "example-setting",
		.reason = "unknown-setting",
		.setting = { .kind = FPLINUX_UI_SETTING_UNKNOWN,
			     .operation = FPLINUX_UI_SETTING_INVALID },
	};
	uint8_t encoded[sizeof(step_request) + 1];

	check(receive_bytes(sender, receiver, wifi_off, sizeof(wifi_off),
			    &received) == 1 &&
		      received.setting.kind == FPLINUX_UI_SETTING_WIFI &&
		      received.setting.operation == FPLINUX_UI_SETTING_SET &&
		      !received.setting.value.enabled,
	      "Wi-Fi off is a boolean mutation");
	check(receive_bytes(sender, receiver, soundfont, sizeof(soundfont),
			    &received) == 1 &&
		      received.setting.kind ==
			      FPLINUX_UI_SETTING_MIDI_SOUNDFONT &&
		      received.setting.operation == FPLINUX_UI_SETTING_RESULT &&
		      !strcmp(received.setting.value.soundfont, "fm1gm") &&
		      !received.name[0] && !received.value[0],
	      "a soundfont result carries the installed ID");
	check(receive_bytes(sender, receiver, outputs, sizeof(outputs),
			    &received) == 1 &&
		      received.setting.kind ==
			      FPLINUX_UI_SETTING_AUDIO_OUTPUTS &&
		      received.setting.value.routes ==
			      (FPLINUX_UI_AUDIO_OUTPUT(
				       FPLINUX_AUDIO_ROUTE_AUTO) |
			       FPLINUX_UI_AUDIO_OUTPUT(
				       FPLINUX_AUDIO_ROUTE_HEADPHONES)),
	      "the audio output mask denotes automatic routing and headphones");
	check(receive_bytes(sender, receiver, step_result, sizeof(step_result),
			    &received) == 1 &&
		      received.setting.kind ==
			      FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP &&
		      received.setting.operation == FPLINUX_UI_SETTING_RESULT &&
		      received.setting.value.level == 9 &&
		      received.serial == 57 && !received.name[0] &&
		      !received.value[0],
	      "media step replies preserve the typed result and serial");
	check(fplinux_ui_session_send(sender, &step) &&
		      recv(receiver, encoded, sizeof(encoded), 0) ==
			      (ssize_t)sizeof(step_request) &&
		      !memcmp(encoded, step_request, sizeof(step_request)),
	      "a media step request puts a negative integer and serial on the socket");
	check(fplinux_ui_session_send(sender, &generic_error) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.setting.kind == FPLINUX_UI_SETTING_NONE &&
		      !strcmp(received.name, "vibration") &&
		      !strcmp(received.value, "start") &&
		      !strcmp(received.reason, "unavailable"),
	      "generic errors retain their name, value and reason");
	check(fplinux_ui_session_send(sender, &unknown) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.setting.kind == FPLINUX_UI_SETTING_UNKNOWN &&
		      received.setting.operation ==
			      FPLINUX_UI_SETTING_INVALID &&
		      !strcmp(received.name, "example-setting") &&
		      !received.value[0],
	      "unknown setting errors retain the requested key");
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &received) == -1 &&
			      errno == EPROTO,
		      "invalid setting operations and payloads are rejected");
}

static void check_activation(int sender, int receiver)
{
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET("\x82\x18\x1e\x01"),
		CBOR_PACKET("\x83\x18\x1e\x00\x00"),
		CBOR_PACKET("\x83\x18\x1e\x01\x02"),
		CBOR_PACKET("\x83\x18\x1e\x01\xf5"),
		CBOR_PACKET("\x83\x14\x00\x01"),
	};
	static const uint8_t open[] = {
		0x83, 0x18, 0x1e, 0x1a, 0xff, 0xff, 0xff, 0xff, 0x00,
	};
	struct fplinux_ui_session_message message;

	check(receive_bytes(sender, receiver, open, sizeof(open), &message) ==
			      1 &&
		      message.type == FPLINUX_UI_SESSION_ACTIVATION &&
		      message.activation ==
			      FPLINUX_UI_SESSION_ACTIVATION_OPEN &&
		      message.serial == UINT32_MAX,
	      "OPEN carries a nonzero unsigned operation serial");
	message.activation = FPLINUX_UI_SESSION_ACTIVATION_RESUME;
	check(fplinux_ui_session_send(sender, &message) &&
		      fplinux_ui_session_receive(receiver, &message) == 1 &&
		      message.activation ==
			      FPLINUX_UI_SESSION_ACTIVATION_RESUME &&
		      message.serial == UINT32_MAX,
	      "RESUME round-trips independently of lifecycle");
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_ACTIVATION_ACK,
		.serial = UINT32_MAX,
	};
	check(fplinux_ui_session_send(sender, &message) &&
		      fplinux_ui_session_receive(receiver, &message) == 1 &&
		      message.type == FPLINUX_UI_SESSION_ACTIVATION_ACK &&
		      message.serial == UINT32_MAX,
	      "ACTIVATION_ACK retains its own message identity and serial");
	message.serial = 0;
	check(!fplinux_ui_session_send(sender, &message) && errno == EINVAL,
	      "ACTIVATION_ACK requires an operation serial");
	message.type = FPLINUX_UI_SESSION_ACTIVATION;
	message.serial = 1;
	message.activation = (enum fplinux_ui_session_activation)2;
	check(!fplinux_ui_session_send(sender, &message) && errno == EINVAL,
	      "only OPEN and RESUME can be sent");
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &message) == -1 &&
			      errno == EPROTO,
		      "activation requires its own intent and nonzero serial");
}

static void check_documents(int sender, int receiver)
{
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET("\x82\x18\x20\x82\x00\x45"
			    "/test"),
		CBOR_PACKET("\x82\x18\x20\x82\x01\x44"
			    "test"),
		CBOR_PACKET("\x82\x18\x20\x82\x01\x65"
			    "/test"),
		CBOR_PACKET("\x82\x18\x21\x82\x01\x80"),
	};
	static const struct cbor_packet choices =
		CBOR_PACKET("\x82\x18\x21\x82\x11\x81\x83\x70"
			    "org.example.game"
			    "\x68"
			    "Игра"
			    "\x64"
			    "game");
	/* [DOCUMENT_RESULT, 19, ERROR, EIO] and a contradictory success. */
	static const uint8_t error_result[] = {
		0x84, 0x18, 0x24, 0x13, 0x03, 0x05,
	};
	static const uint8_t invalid_result[] = {
		0x84, 0x18, 0x24, 0x13, 0x00, 0x05,
	};
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_OPEN_FILE,
		.serial = 17,
	};
	struct fplinux_ui_session_message received;
	char directory[] = "/tmp/fplinux-document-XXXXXX";
	char path[256], link[256], child[256];
	int fd;

	check(receive_bytes(sender, receiver, error_result,
			    sizeof(error_result), &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_DOCUMENT_RESULT &&
		      received.serial == 19 &&
		      received.document_status == FPLINUX_UI_DOCUMENT_ERROR &&
		      received.document_error == EIO,
	      "a document error retains its request and errno");
	check(receive_bytes(sender, receiver, invalid_result,
			    sizeof(invalid_result), &received) == -1 &&
		      errno == EPROTO,
	      "a successful document result cannot carry an errno");
	strcpy(message.path, "/tmp/Игра one 'quoted'.JaR");
	check(fplinux_ui_session_send(sender, &message) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_OPEN_FILE &&
		      received.serial == 17 &&
		      !strcmp(received.path, message.path),
	      "document path retains spaces, Unicode and quotes as data");
	strcpy(message.path, "/tmp/name\nwith\ttabs.jar");
	check(fplinux_ui_session_send(sender, &message) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      !strcmp(received.path, "/tmp/name\nwith\ttabs.jar"),
	      "raw file-name controls are preserved without becoming UI labels");
	check(receive_bytes(sender, receiver, choices.data, choices.length,
			    &received) == 1 &&
		      received.document_choice_count == 1 &&
		      !strcmp(received.document_choices[0].title, "Игра") &&
		      !strcmp(received.document_choices[0].icon, "game"),
	      "chooser uses the installed application's localized title and icon");
	for (unsigned int status = FPLINUX_UI_DOCUMENT_ACCEPTED;
	     status <= FPLINUX_UI_DOCUMENT_RESTART_REQUIRED; ++status) {
		message = (struct fplinux_ui_session_message){
			.type = FPLINUX_UI_SESSION_DOCUMENT_RESULT,
			.serial = 19,
			.document_status = status,
			.document_error =
				status == FPLINUX_UI_DOCUMENT_ERROR ? EIO : 0,
		};
		check(fplinux_ui_session_send(sender, &message) &&
			      fplinux_ui_session_receive(receiver, &received) ==
				      1 &&
			      received.serial == 19 &&
			      received.document_status == status &&
			      received.document_error == message.document_error,
		      "typed document decisions survive transport with their request serial");
	}
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &received) == -1 &&
			      errno == EPROTO,
		      "document packets require a typed decision and nonzero request");
	check(mkdtemp(directory) != NULL, "create owned document directory");
	snprintf(path, sizeof(path), "%s/game.jar", directory);
	snprintf(link, sizeof(link), "%s/linked", directory);
	snprintf(child, sizeof(child), "%s/linked/game.jar", directory);
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	check(fd >= 0, "create regular document");
	if (fd >= 0)
		close(fd);
	check(fplinux_ui_session_document_path_error(path) == 0,
	      "regular absolute document is admitted");
	snprintf(child, sizeof(child), "%s/raw-\xff.jar", directory);
	fd = open(child, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	check(fd >= 0, "create a regular document with a non-UTF-8 name");
	if (fd >= 0)
		close(fd);
	check(fplinux_ui_session_document_path_error(child) == EILSEQ,
	      "a non-UTF-8 document name is rejected");
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_OPEN_FILE,
		.serial = 19,
	};
	strcpy(message.path, child);
	check(!fplinux_ui_session_send(sender, &message) && errno == EINVAL,
	      "document packets reject non-UTF-8 names");
	check(unlink(child) == 0, "remove the raw-name document");
	snprintf(child, sizeof(child), "%s/linked/game.jar", directory);
	check(fplinux_ui_session_document_path_error(directory) == EISDIR,
	      "directory is not a document");
	check(symlink(directory, link) == 0, "create owned directory symlink");
	check(fplinux_ui_session_document_path_error(child) == ELOOP,
	      "document resolution does not traverse a directory symlink");
	check(unlink(link) == 0 && symlink(path, link) == 0,
	      "replace owned directory link with file link");
	check(fplinux_ui_session_document_path_error(link) == ELOOP,
	      "document resolution does not follow the final symlink");
	check(unlink(link) == 0 && unlink(path) == 0 && rmdir(directory) == 0,
	      "release owned document fixtures");
}

static void check_volumes(int sender, int receiver)
{
	static const uint8_t connect[] = {
		0x82, 0x18, 0x25, 0x83, 9, 1, 0x1a, 0xff, 0xff, 0xff, 0xff,
	};
	static const struct cbor_packet shared = CBOR_PACKET(
		"\x82\x18\x26\x84\x02\x00\xf5\x81\x88\x05\x00\x00\x00\xf4\xf5\x67"
		"FPLBOOT"
		"\x40");
	static const uint8_t empty[] = {
		0x82, 0x18, 0x26, 0x84, 10, 0, 0xf4, 0x80,
	};
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET(
			"\x82\x18\x25\x83\x01\x01\x00"), /* connect without ID */
		CBOR_PACKET(
			"\x82\x18\x25\x83\x01\x00\x07"), /* refresh with ID */
		CBOR_PACKET(
			"\x82\x18\x25\x83\x00\x00\x00"), /* missing serial */
		CBOR_PACKET(
			"\x82\x18\x25\x83\x01\x03\x07"), /* unknown operation */
		CBOR_PACKET(
			"\x82\x18\x25\x83\x01\x02\x1b\x00\x00\x00\x01\x00\x00\x00\x00"),
		CBOR_PACKET("\x82\x18\x25\x84\x01\x01\x07\x44"
			    "/dev"),
		CBOR_PACKET(
			"\x82\x18\x26\x84\x01\x20\xf4\x80"), /* negative errno */
		CBOR_PACKET(
			"\x82\x18\x26\x83\x01\x00\x80"), /* missing home state */
		CBOR_PACKET(
			"\x82\x18\x26\x84\x02\x00\xf5\x81\x88\x05\x00\x00\x00\xf4\x01\x67"
			"FPLBOOT"
			"\x40"), /* shared must be boolean */
	};
	struct fplinux_ui_session_message message;
	struct fplinux_ui_session_message sent = {
		.type = FPLINUX_UI_SESSION_STORAGE_RESULT,
		.serial = 42,
		.volume_result = {
			.request_id = 42,
			.error = EBUSY,
			.snapshot = {
				.count = 1,
				.home_persistent = true,
				.volumes = {{
					.id = UINT32_MAX,
					.mount_id = 31,
					.state = FPLINUX_VOLUME_MOUNTED,
					.shared_system_files = true,
					.label = "Карта one 'quoted'",
					.path = "/mnt/card",
				}},
			},
		},
	};

	check(receive_bytes(sender, receiver, connect, sizeof(connect),
			    &message) == 1 &&
		      message.serial == 9 &&
		      message.volume_operation == FPLINUX_VOLUME_CONNECT &&
		      message.volume_id == UINT32_MAX,
	      "storage accepts the entire opaque ID range without raw device paths");
	check(fplinux_ui_session_send(sender, &sent) &&
		      fplinux_ui_session_receive(receiver, &message) == 1 &&
		      message.volume_result.request_id == 42 &&
		      message.volume_result.error == EBUSY &&
		      message.volume_result.snapshot.home_persistent &&
		      message.volume_result.snapshot.count == 1 &&
		      message.volume_result.snapshot.volumes[0].id ==
			      UINT32_MAX &&
		      message.volume_result.snapshot.volumes[0].mount_id ==
			      31 &&
		      message.volume_result.snapshot.volumes[0]
			      .shared_system_files &&
		      !strcmp(message.volume_result.snapshot.volumes[0].label,
			      "Карта one 'quoted'") &&
		      !strcmp(message.volume_result.snapshot.volumes[0].path,
			      "/mnt/card"),
	      "a busy result retains the complete mounted volume snapshot");
	check(receive_bytes(sender, receiver, shared.data, shared.length,
			    &message) == 1 &&
		      message.volume_result.snapshot.volumes[0]
			      .shared_system_files,
	      "the shared role is present before the volume is connected");
	check(receive_bytes(sender, receiver, empty, sizeof(empty), &message) ==
			      1 &&
		      !message.volume_result.snapshot.count,
	      "no card is a successful empty snapshot");
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &message) == -1 &&
			      errno == EPROTO,
		      "storage rejects invalid operations, IDs and data in the wrong direction");
	sent.volume_result.snapshot.volumes[0].state = FPLINUX_VOLUME_AVAILABLE;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "an unmounted volume cannot expose the empty mount directory");
}

static void check_system_levels(int sender, int receiver)
{
	/* [SYSTEM_LEVELS, [[ready, 0, 10, 0, true], [ready, 0, 10, 10, false],
	 *                  [ready, 1, 10, 1, false]]]
	 */
	static const uint8_t endpoints[] = {
		0x82, 0x18, 39, 0x83, 0x85, 1,	  0, 10, 0,  0xf5, 0x85,
		1,    0,    10, 10,   0xf4, 0x85, 1, 1,	 10, 1,	   0xf4,
	};
	static const uint8_t wide_range[] = {
		0x82, 0x18, 39, 0x83, 0x85, 1,	0,    0x1a, 0, 1, 0,  0, 0,
		0xf5, 0x85, 1,	0,    10,   10, 0xf4, 0x85, 1, 1, 10, 1, 0xf4,
	};
	enum {
		MEDIA_AVAILABILITY = 5,
		MEDIA_MINIMUM = 6,
		MEDIA_MAXIMUM = 7,
		MEDIA_VALUE = 8,
		MEDIA_PENDING = 9
	};
	static const struct {
		size_t offset;
		uint8_t value;
	} invalid[] = {
		{ 3, 0x82 }, /* Incomplete snapshot */
		{ 4, 0x84 }, /* Wrong level arity */
		{ MEDIA_AVAILABILITY, 3 },
		{ MEDIA_AVAILABILITY, 2 }, /* Unavailable cannot be pending */
		{ MEDIA_MINIMUM, 0x20 },
		{ MEDIA_MAXIMUM, 0 }, /* Empty range */
		{ MEDIA_VALUE, 11 },
		{ MEDIA_PENDING, 1 }, /* Pending is boolean */
		{ MEDIA_VALUE, 0x60 }, /* Value is numeric */
		{ 11, 0 }, /* Unknown alarm cannot carry its previous value */
	};
	struct fplinux_ui_session_message sent = {
		.type = FPLINUX_UI_SESSION_SYSTEM_LEVELS,
		.system_levels.level = {
			[FPLINUX_SYSTEM_LEVEL_MEDIA] = {
				.availability = FPLINUX_SYSTEM_LEVEL_READY,
				.maximum = 10,
				.value = 7,
			},
			[FPLINUX_SYSTEM_LEVEL_ALARM] = {
				.availability = FPLINUX_SYSTEM_LEVEL_UNKNOWN,
				.maximum = 10,
				.pending = true,
			},
			[FPLINUX_SYSTEM_LEVEL_BRIGHTNESS] = {
				.availability = FPLINUX_SYSTEM_LEVEL_UNAVAILABLE,
				.minimum = 1,
				.maximum = 10,
			},
		},
	};
	struct fplinux_ui_session_message received;
	const struct fplinux_system_level_state *media =
		&received.system_levels.level[FPLINUX_SYSTEM_LEVEL_MEDIA];
	const struct fplinux_system_level_state *alarm =
		&received.system_levels.level[FPLINUX_SYSTEM_LEVEL_ALARM];
	const struct fplinux_system_level_state *brightness =
		&received.system_levels.level[FPLINUX_SYSTEM_LEVEL_BRIGHTNESS];
	uint8_t packet[sizeof(endpoints)];

	check(fplinux_ui_session_send(sender, &sent) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_SYSTEM_LEVELS &&
		      media->value == 7 &&
		      alarm->availability == FPLINUX_SYSTEM_LEVEL_UNKNOWN &&
		      alarm->pending &&
		      brightness->availability ==
			      FPLINUX_SYSTEM_LEVEL_UNAVAILABLE &&
		      brightness->minimum == 1,
	      "confirmed, pending and unavailable levels survive the session boundary");
	check(receive_bytes(sender, receiver, endpoints, sizeof(endpoints),
			    &received) == 1 &&
		      media->value == 0 && media->pending && alarm->value == 10,
	      "wire endpoints retain the confirmed value while a request is pending");
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
		memcpy(packet, endpoints, sizeof(packet));
		packet[invalid[i].offset] = invalid[i].value;
		check(receive_bytes(sender, receiver, packet, sizeof(packet),
				    &received) == -1 &&
			      errno == EPROTO,
		      "malformed level states cannot become a confirmed snapshot");
	}
	check(receive_bytes(sender, receiver, wide_range, sizeof(wide_range),
			    &received) == -1 &&
		      errno == EPROTO,
	      "the system level maximum must fit in sixteen bits");
	sent.system_levels.level[FPLINUX_SYSTEM_LEVEL_MEDIA].value = 11;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "a sender cannot publish an out-of-range confirmed level");
}

static void check_light_effects(int sender, int receiver)
{
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET("\x82\x18\x28\x01"), /* Missing intent */
		CBOR_PACKET("\x85\x18\x28\x00\x00\x00\xf4"), /* Zero serial */
		CBOR_PACKET(
			"\x85\x18\x28\x01\x04\x00\xf4"), /* Unknown resource */
		CBOR_PACKET(
			"\x85\x18\x28\x01\x01\x00\xf4"), /* Zero display level with display selected */
		CBOR_PACKET(
			"\x85\x18\x28\x01\x01\x0b\xf4"), /* Display level above ten */
		CBOR_PACKET(
			"\x85\x18\x28\x01\x02\x01\xf5"), /* Display level without display selected */
		CBOR_PACKET(
			"\x85\x18\x28\x01\x00\x00\xf5"), /* Keypad on without keypad selected */
		CBOR_PACKET(
			"\x85\x18\x28\x01\x03\x01\x01"), /* Keypad on is boolean */
		CBOR_PACKET(
			"\x86\x18\x28\x01\x03\x01\xf5\x60"), /* Extra field */
	};
	static const uint8_t effect[] = { 0x85, 0x18, 40, 0x18, 42, 3, 2, 0xf5 };
	struct fplinux_ui_session_message received;
	struct fplinux_ui_session_message sent = {
		.type = FPLINUX_UI_SESSION_LIGHT_EFFECT,
		.serial = 42,
		.light_effect = { .resources = 3,
				  .display_level = 2,
				  .keypad_on = true },
	};
	uint8_t encoded[sizeof(effect) + 1];

	check(fplinux_ui_session_send(sender, &sent) &&
		      recv(receiver, encoded, sizeof(encoded), 0) ==
			      (ssize_t)sizeof(effect) &&
		      !memcmp(encoded, effect, sizeof(effect)),
	      "effect intent puts its flags, state and serial on the socket");
	check(receive_bytes(sender, receiver, effect, sizeof(effect),
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_LIGHT_EFFECT &&
		      received.serial == 42 &&
		      received.light_effect.resources == 3 &&
		      received.light_effect.display_level == 2 &&
		      received.light_effect.keypad_on,
	      "effect intent and acknowledgement retain state and serial");
	memset(&sent.light_effect, 0, sizeof(sent.light_effect));
	sent.serial = 43;
	check(fplinux_ui_session_send(sender, &sent) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.serial == 43 && !received.light_effect.resources,
	      "zero mask clears an effect");
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &received) == -1 &&
			      errno == EPROTO,
		      "invalid light fields are rejected");
	sent.serial = 0;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "serializer requires a nonzero effect serial");
	sent.type = FPLINUX_UI_SESSION_HOME;
	sent.light_effects = 1;
	check(!fplinux_ui_session_send(sender, &sent) && errno == EINVAL,
	      "serializer rejects capability outside CONFIG");
}

static void check_wifi_status(int sender, int receiver)
{
	/* [WIFI_STATUS, [off, connected, false, "network"]] */
	static const struct cbor_packet invalid =
		CBOR_PACKET("\x82\x18\x2c\x84\x01\x03\xf4\x67"
			    "network");
	struct fplinux_ui_session_message response;
	struct fplinux_ui_session_message status = {
		.type = FPLINUX_UI_SESSION_WIFI_STATUS,
		.wifi_status = {
			.power = FPLINUX_UI_WIFI_ON,
			.link = FPLINUX_UI_WIFI_CONNECTED,
			.name = "Локальная сеть",
		},
	};

	check(fplinux_ui_session_send(sender, &status) &&
		      fplinux_ui_session_receive(receiver, &response) == 1 &&
		      response.type == FPLINUX_UI_SESSION_WIFI_STATUS &&
		      response.wifi_status.power == FPLINUX_UI_WIFI_ON &&
		      response.wifi_status.link == FPLINUX_UI_WIFI_CONNECTED &&
		      !strcmp(response.wifi_status.name, "Локальная сеть"),
	      "the launcher snapshot retains the confirmed connection name");
	status.wifi_status = (struct fplinux_ui_wifi_status){
		.power = FPLINUX_UI_WIFI_STARTING,
	};
	check(fplinux_ui_session_send(sender, &status) &&
		      fplinux_ui_session_receive(receiver, &response) == 1 &&
		      response.wifi_status.power == FPLINUX_UI_WIFI_STARTING &&
		      response.wifi_status.link == FPLINUX_UI_WIFI_DISCONNECTED,
	      "the launcher sees transition separately from a connection");
	status.wifi_status.power = FPLINUX_UI_WIFI_OFF;
	status.wifi_status.power_timed_out = true;
	check(fplinux_ui_session_send(sender, &status) &&
		      fplinux_ui_session_receive(receiver, &response) == 1 &&
		      response.wifi_status.power == FPLINUX_UI_WIFI_OFF &&
		      response.wifi_status.power_timed_out,
	      "a Wi-Fi power timeout does not hide the observed off state");
	check(receive_bytes(sender, receiver, invalid.data, invalid.length,
			    &response) == -1 &&
		      errno == EPROTO,
	      "powered-off Wi-Fi cannot have a current connection");
}

static void check_wifi_saved_error(int sender, int receiver)
{
	/* [WIFI_STATE, [off, idle, disconnected, false, false, true,
	 *               null, "", [], []]]
	 */
	static const uint8_t error[] = {
		0x82, 0x18, 0x2a, 0x8a, 0x01, 0x00, 0x00,
		0xf4, 0xf4, 0xf5, 0xf6, 0x60, 0x80, 0x80,
	};
	static const uint8_t wrong_type[] = {
		0x82, 0x18, 0x2a, 0x8a, 0x01, 0x00, 0x00,
		0xf4, 0xf4, 0x01, 0xf6, 0x60, 0x80, 0x80,
	};
	uint8_t encoded[sizeof(error) + 1];
	struct fplinux_ui_session_message received;
	struct fplinux_ui_session_message sent = {
		.type = FPLINUX_UI_SESSION_WIFI_STATE,
		.wifi_state = {
			.power = FPLINUX_UI_WIFI_OFF,
			.saved_profiles_error = true,
		},
	};

	check(receive_bytes(sender, receiver, error, sizeof(error),
			    &received) == 1 &&
		      received.wifi_state.power == FPLINUX_UI_WIFI_OFF &&
		      received.wifi_state.saved_profiles_error &&
		      !received.wifi_state.saved_count,
	      "the Wi-Fi state decodes a saved profiles failure");
	check(fplinux_ui_session_send(sender, &sent) &&
		      recv(receiver, encoded, sizeof(encoded), 0) ==
			      sizeof(error) &&
		      !memcmp(encoded, error, sizeof(error)),
	      "the Wi-Fi state writes the documented CBOR fields");
	check(fplinux_ui_session_send(sender, &sent) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.wifi_state.saved_profiles_error,
	      "the Wi-Fi state transports a saved profiles failure");
	check(receive_bytes(sender, receiver, wrong_type, sizeof(wrong_type),
			    &received) == -1 &&
		      errno == EPROTO,
	      "the saved profiles error is a CBOR boolean");
}

static void check_bluetooth_power(int sender, int receiver)
{
	static const uint8_t missing_power[] = { 0x82, 0x18, 49, 14 };
	struct fplinux_ui_session_message received;
	const struct fplinux_ui_session_message off = {
		.type = FPLINUX_UI_SESSION_BLUETOOTH_POWER,
		.serial = 14,
		.enabled = false,
	};
	const struct fplinux_ui_session_message starting = {
		.type = FPLINUX_UI_SESSION_BLUETOOTH_POWER_STATUS,
		.serial = 15,
		.bluetooth_power = {
			.available = true,
			.requested = true,
			.phase = FPLINUX_UI_BLUETOOTH_POWER_STARTING,
		},
	};

	check(fplinux_ui_session_send(sender, &off) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.type == off.type && received.serial == 14 &&
		      !received.enabled,
	      "turn off carries an explicit power value and request serial");
	check(fplinux_ui_session_send(sender, &starting) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.type == starting.type && received.serial == 15 &&
		      received.bluetooth_power.available &&
		      received.bluetooth_power.requested &&
		      !received.bluetooth_power.powered &&
		      received.bluetooth_power.phase ==
			      FPLINUX_UI_BLUETOOTH_POWER_STARTING,
	      "Bluetooth startup has a serial and actual power remains off");
	check(receive_bytes(sender, receiver, missing_power,
			    sizeof(missing_power), &received) == -1 &&
		      errno == EPROTO,
	      "a missing radio power value cannot turn it off");
}

static void check_bluetooth_handoff(int sender, int receiver)
{
	static const uint8_t missing_id[] = { 0x83, 0x18, 46, 0, 0 };
	struct fplinux_ui_session_message received;
	struct fplinux_launcher_scene scene;
	const struct fplinux_launcher_scene offer = {
		.serial = 41,
		.bluetooth_prompt = {
			.phase = FPLINUX_UI_BLUETOOTH_OFFER,
			.id = 9,
			.total_bytes = UINT64_C(4294967300),
			.total_known = true,
			.peer = "Android",
			.filename = "Фото.jpg",
		},
		.ring.snooze_minutes = 5,
	};
	const struct fplinux_ui_session_message accept = {
		.type = FPLINUX_UI_SESSION_BLUETOOTH_ACTION,
		.serial = 9,
		.value = "accept",
	};
	const struct fplinux_ui_session_message send = {
		.type = FPLINUX_UI_SESSION_BLUETOOTH_SEND,
		.serial = 10,
		.path = "/home/fplinux/Files/Photo.jpg",
	};

	check(fplinux_ui_session_send_scene(sender, &offer) &&
		      fplinux_ui_session_receive_for_ui(receiver, &received,
							&scene) == 1 &&
		      scene.serial == 41 && scene.bluetooth_prompt.id == 9 &&
		      scene.bluetooth_prompt.phase ==
			      FPLINUX_UI_BLUETOOTH_OFFER &&
		      scene.bluetooth_prompt.total_known &&
		      scene.bluetooth_prompt.total_bytes ==
			      UINT64_C(4294967300) &&
		      !strcmp(scene.bluetooth_prompt.filename, "Фото.jpg"),
	      "active message carries the same offer and the full file size");
	check(fplinux_ui_session_send(sender, &accept) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_BLUETOOTH_ACTION &&
		      received.serial == 9 && !strcmp(received.value, "accept"),
	      "offer decision preserves its identity across the UI socket");
	check(fplinux_ui_session_send(sender, &send) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_BLUETOOTH_SEND &&
		      received.serial == 10 &&
		      !strcmp(received.path, send.path),
	      "outgoing handoff preserves the selected file and request serial");
	check(receive_bytes(sender, receiver, missing_id, sizeof(missing_id),
			    &received) == -1 &&
		      errno == EPROTO,
	      "a decision without an offer ID is invalid");
}

static void check_config_capabilities(int sender, int receiver)
{
	static const struct cbor_packet invalid_display[] = {
		CBOR_PACKET(
			"\x82\x08\x8f\x00\x60\x60\x60\x60\x00\x00\x60\x60\xf4\xf4\xf4\xf4\xf4\x00"), /* Text width */
		CBOR_PACKET(
			"\x82\x08\x8f\x00\x60\x60\x60\x00\x00\x02\x60\x60\xf4\xf4\xf4\xf4\xf4\x00"), /* Unknown theme */
		CBOR_PACKET(
			"\x82\x08\x8f\x00\x60\x60\x60\x00\x00\x00\x68"
			"ru_RU.XX"
			"\x60\xf4\xf4\xf4\xf4\xf4\x00"), /* Locale longer than seven bytes */
	};
	/* [CONFIG, [0, "", "", "", 0, 0, 0, "", "", true, true, false, false, false, 3]] */
	uint8_t packet[] = {
		0x82, 8,    0x8f, 0,	0x60, 0x60, 0x60, 0,	0,
		0,    0x60, 0x60, 0xf5, 0xf5, 0xf4, 0xf4, 0xf4, 3,
	};
	enum { AUDIO = 12, BACKGROUND_AUDIO = 13, VIBRATION = 14, LIGHTS = 17 };
	struct fplinux_ui_session_message received;

	check(receive_bytes(sender, receiver, packet, sizeof(packet),
			    &received) == 1 &&
		      received.audio && received.background_audio &&
		      !received.vibration && received.light_effects == 3,
	      "background audio and both light resources do not imply vibration authority");
	packet[BACKGROUND_AUDIO] = 0xf4;
	packet[LIGHTS] = 0;
	check(receive_bytes(sender, receiver, packet, sizeof(packet),
			    &received) == 1 &&
		      received.audio && !received.background_audio &&
		      !received.light_effects,
	      "CONFIG revokes background audio and light resources independently");
	packet[BACKGROUND_AUDIO] = 0xf5;
	packet[AUDIO] = 0xf4;
	check(receive_bytes(sender, receiver, packet, sizeof(packet),
			    &received) == -1 &&
		      errno == EPROTO,
	      "background audio requires an audio grant");
	packet[AUDIO] = 0x60;
	check(receive_bytes(sender, receiver, packet, sizeof(packet),
			    &received) == -1 &&
		      errno == EPROTO,
	      "audio capability is boolean");
	packet[AUDIO] = 0xf5;
	packet[VIBRATION] = 0xf6;
	check(receive_bytes(sender, receiver, packet, sizeof(packet),
			    &received) == -1 &&
		      errno == EPROTO,
	      "vibration capability is boolean");
	packet[VIBRATION] = 0xf4;
	packet[LIGHTS] = 4;
	check(receive_bytes(sender, receiver, packet, sizeof(packet),
			    &received) == -1 &&
		      errno == EPROTO,
	      "unknown light capabilities are rejected");
	for (size_t i = 0;
	     i < sizeof(invalid_display) / sizeof(invalid_display[0]); ++i)
		check(receive_bytes(sender, receiver, invalid_display[i].data,
				    invalid_display[i].length,
				    &received) == -1 &&
			      errno == EPROTO,
		      "CONFIG rejects invalid display fields");
}

static void check_invalid_packets(int sender, int receiver)
{
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET("\xa1\x00\xf5"), /* Foreign CBOR map */
		CBOR_PACKET("\x81\x60"), /* Text opcode */
		CBOR_PACKET("\x81\x18\xff"), /* Unknown opcode */
		CBOR_PACKET("\x9f\x01\xff"), /* Indefinite packet */
		CBOR_PACKET(
			"\x81\x01\x81\x05"), /* Two messages in one packet */
		CBOR_PACKET("\x82\x05\x80"), /* HOME with foreign payload */
		CBOR_PACKET("\x82\x0c\x01"), /* VISIBILITY requires bool */
		CBOR_PACKET("\x82\x0d\xf6"), /* KEEP_SCREEN_ON requires bool */
		CBOR_PACKET("\x82\x10\x03"), /* Unknown mode */
		CBOR_PACKET("\x82\x03\x61\xd0"), /* Truncated UTF-8 */
		CBOR_PACKET("\x82\x03\x63"
			    "a"
			    "\x0b"
			    "b"), /* Control in title */
		CBOR_PACKET(
			"\x85\x04\xf5\x61\x7f\x60\x60"), /* DEL in softkey */
		CBOR_PACKET("\x85\x04\xf5\x60\x07\x60"), /* Numeric softkey */
	};
	struct fplinux_ui_session_message received;

	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &received) == -1 &&
			      errno == EPROTO,
		      "foreign, mistyped and malformed packets are rejected");
}

static void check_current_session_messages(int sender, int receiver)
{
	static const uint8_t ssh_request[] = { 0x87, 0x18, 51,	 7,   3,   0,
					       0xf4, 0xf5, 0x73, 'l', 'o', 'c',
					       'a',  'l',  ' ',	 't', 'e', 's',
					       't',  ' ',  'p',	 'a', 's', 's',
					       'w',  'o',  'r',	 'd' };
	static const uint8_t bad_ssh[] = { 0x87, 0x18, 51,   8,	   1,
					   0,	 0xf4, 0xf4, 0x61, 'x' };
	static const uint8_t standby[] = { 0x82, 0x18, 53, 17 };
	static const uint8_t prepare[] = { 0x82, 0x18, 55, 17 };
	static const uint8_t document[] = { 0x82, 0x18, 32,  0x83, 17,
					    0x42, '/',	'a', 0x18, 42 };
	static const struct cbor_packet invalid[] = {
		CBOR_PACKET("\x81\x18\x35"), /* missing serial */
		CBOR_PACKET("\x82\x18\x35\x00"), /* zero serial */
		CBOR_PACKET("\x83\x18\x35\x11\xf5"), /* extra field */
		CBOR_PACKET("\x81\x18\x37"), /* missing prepare serial */
		CBOR_PACKET("\x83\x18\x37\x11\xf5"), /* extra field */
		CBOR_PACKET("\x81\x18\x36"), /* missing file-job state */
		CBOR_PACKET("\x82\x18\x36\x01"), /* numeric state */
		CBOR_PACKET("\x83\x18\x36\xf5\x01"), /* extra field */
		CBOR_PACKET(
			"\x82\x18\x20\x83\x01\x41\x2f\x20"), /* negative origin */
		CBOR_PACKET(
			"\x82\x18\x20\x83\x01\x41\x2f\x1b\x00\x00\x00\x01\x00\x00\x00\x00"), /* origin > uint32 */
	};
	struct fplinux_ui_session_message received,
		message = { .type = FPLINUX_UI_SESSION_STANDBY, .serial = 17 };
	uint8_t wire[sizeof(ssh_request)];

	check(receive_bytes(sender, receiver, ssh_request, sizeof(ssh_request),
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_SSH_REQUEST &&
		      received.serial == 7 && received.ssh_request.root &&
		      received.ssh_request.action ==
			      FPLINUX_UI_SSH_SET_PASSWORD &&
		      !strcmp(received.ssh_request.value,
			      "local test password") &&
		      !received.value[0],
	      "SSH credentials stay in the typed request");
	check(receive_bytes(sender, receiver, bad_ssh, sizeof(bad_ssh),
			    &received) == -1 &&
		      errno == EPROTO,
	      "SSH toggles cannot carry credentials");
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_SSH_STATE,
		.serial = 7,
		.ssh_state = { .available = true,
			       .wifi_available = true,
			       .enabled = true,
			       .listening = true,
			       .has_password = true,
			       .address = "192.0.2.12" }
	};
	check(fplinux_ui_session_send(sender, &message) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.serial == 7 && received.ssh_state.listening &&
		      received.ssh_state.has_password &&
		      !strcmp(received.ssh_state.address, "192.0.2.12"),
	      "SSH state retains the listening address and serial");
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_CONFIG,
		.standby = true,
		.audio_available = false
	};
	check(fplinux_ui_session_send(sender, &message) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      received.standby && !received.audio_available,
	      "CONFIG grants standby independently of audio availability");
	message.standby = false;
	message.audio_available = true;
	check(fplinux_ui_session_send(sender, &message) &&
		      fplinux_ui_session_receive(receiver, &received) == 1 &&
		      !received.standby && received.audio_available,
	      "CONFIG reports audio availability independently of standby");
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_STANDBY, .serial = 17
	};
	check(fplinux_ui_session_send(sender, &message) &&
		      recv(receiver, wire, sizeof(wire), 0) ==
			      sizeof(standby) &&
		      !memcmp(wire, standby, sizeof(standby)),
	      "standby emits exactly its tag and serial");
	check(receive_bytes(sender, receiver, prepare, sizeof(prepare),
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_STANDBY_PREPARE &&
		      received.serial == 17,
	      "standby prepare preserves the serial");
	check(receive_bytes(sender, receiver, document, sizeof(document),
			    &received) == 1 &&
		      received.type == FPLINUX_UI_SESSION_OPEN_FILE &&
		      received.serial == 17 && received.document_origin == 42 &&
		      !strcmp(received.path, "/a"),
	      "OPEN_FILE preserves its document origin");
	for (unsigned int enabled = 0; enabled < 2; ++enabled) {
		const uint8_t expected[] = { 0x82, 0x18, 54,
					     enabled ? 0xf5 : 0xf4 };

		message = (struct fplinux_ui_session_message){
			.type = FPLINUX_UI_SESSION_FILE_JOB, .enabled = enabled
		};
		check(fplinux_ui_session_send(sender, &message) &&
			      recv(receiver, wire, sizeof(wire), 0) ==
				      sizeof(expected) &&
			      !memcmp(wire, expected, sizeof(expected)),
		      "file-job emits exactly its boolean state");
		check(receive_bytes(sender, receiver, expected,
				    sizeof(expected), &received) == 1 &&
			      received.enabled == !!enabled,
		      "file-job state round-trips");
	}
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
		check(receive_bytes(sender, receiver, invalid[i].data,
				    invalid[i].length, &received) == -1 &&
			      errno == EPROTO,
		      "standby and file-job reject wrong shape and type");
}

int main(void)
{
	int pair[2];

#define RUN_TEST(test)                                                    \
	do {                                                              \
		if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, \
			       pair) < 0) {                               \
			perror("socketpair");                             \
			return 1;                                         \
		}                                                         \
		test(pair[0], pair[1]);                                   \
		close(pair[0]);                                           \
		close(pair[1]);                                           \
	} while (0)
	RUN_TEST(check_state_packets);
	RUN_TEST(check_scene_wire);
	RUN_TEST(check_frame_ack_packets);
	RUN_TEST(check_config_capabilities);
	RUN_TEST(check_tasks_view);
	RUN_TEST(check_status_bar);
	RUN_TEST(check_playback);
	RUN_TEST(check_simple_packets);
	RUN_TEST(check_clock_packets);
	RUN_TEST(check_clock_presentation);
	RUN_TEST(check_input_locales);
	RUN_TEST(check_lifecycle);
	RUN_TEST(check_activation);
	RUN_TEST(check_documents);
	RUN_TEST(check_volumes);
	RUN_TEST(check_system_levels);
	RUN_TEST(check_wifi_status);
	RUN_TEST(check_wifi_saved_error);
	RUN_TEST(check_bluetooth_power);
	RUN_TEST(check_bluetooth_handoff);
	RUN_TEST(check_light_effects);
	RUN_TEST(check_tasks);
	RUN_TEST(check_close_preparation);
	RUN_TEST(check_storage_results);
	RUN_TEST(check_setting_packets);
	RUN_TEST(check_launch_frame);
	RUN_TEST(check_invalid_packets);
	RUN_TEST(check_current_session_messages);
#undef RUN_TEST
	if (failures) {
		fprintf(stderr, "%u checks failed\n", failures);
		return 1;
	}
	puts("PASS: session packets, input languages and launch descriptor ownership");
	return 0;
}
