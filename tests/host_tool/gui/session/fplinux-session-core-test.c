/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "session-core.h"
#include "session-settings.h"
#include "session-storage.h"
#include "session-wireless.h"
#include "settings-session-boundary.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "fplinux-audio-control.h"
#include "fplinux-audio-status.h"
#include "fplinux-brightness-wire.h"
#include "fplinux-keypad.h"
#include "fplinux-clock-wire.h"

#define TEST_PEERS 8
#define TEST_MESSAGES 128
#define TEST_LAUNCHER "org.fplinux.launcher"
#define TEST_APP "org.fplinux.notes"
#define TEST_SETTINGS "org.fplinux.settings"
#define TEST_CLOCK "org.fplinux.clock"

enum command_type {
	COMMAND_HELLO,
	COMMAND_CONNECT,
	COMMAND_SEND,
	COMMAND_SENT,
	COMMAND_EVENT,
	COMMAND_DISCONNECTED,
	COMMAND_HOLD_CLOSE,
	COMMAND_HOLD_ACTIVATION,
	COMMAND_CLOSE_DECISION,
	COMMAND_CRASH,
};

struct command {
	enum command_type type;
	pid_t pid;
	char app_id[FPLINUX_UI_SESSION_ID_BYTES];
	struct fplinux_ui_session_message message;
};

struct peer {
	int fd;
	pid_t pid;
	char id[FPLINUX_UI_SESSION_ID_BYTES];
	char soundfont[FPLINUX_UI_SESSION_PATH_BYTES];
	struct fplinux_ui_session_message messages[TEST_MESSAGES];
	size_t message_count;
	unsigned int sent;
	bool disconnected;
	bool standby;
};

struct fixture {
	struct fplinux_session *session;
	struct peer peers[TEST_PEERS];
	size_t peer_count;
	int listener;
	pid_t brightness_pid;
	uint64_t now_ms;
	int width;
	int height;
	const char *locale;
	bool tearing_down;
	bool media;
	bool vibrator_on;
	bool fail_vibration;
	bool fail_keypad;
	int audio_listener;
	int audio_status_listener;
	int audio_control;
	char audio_socket[PATH_MAX];
	struct fplinux_audio_control audio_messages[128];
	size_t audio_message_count;
	unsigned int audio_volume;
	unsigned int audio_alarm_volume;
	bool hold_audio_ack;
	struct fplinux_audio_control held_audio_ack;
	struct fplinux_audio_status audio_status;
	bool fail_audio_output;
	unsigned int teardown_callbacks;
	bool frame_held;
	unsigned int visible_frame;
	unsigned int retained_frame;
	/* The controlled compositor's current composition and displayed pixels. */
	uint16_t scene_pixels[4];
	uint16_t presented_pixels[4];
	char root[PATH_MAX];
	char home[PATH_MAX];
	char applications[PATH_MAX];
	char socket_path[PATH_MAX];
	char features_path[PATH_MAX];
	char boot_purpose_path[PATH_MAX];
	char peer_socket[PATH_MAX];
	char settings[PATH_MAX];
	char clock_preferences[PATH_MAX];
	char languages[PATH_MAX];
	char soundfonts[PATH_MAX];
	char brightness_socket[PATH_MAX];
	char brightness_level[PATH_MAX];
	char brightness_effective[PATH_MAX];
	char leds[PATH_MAX];
	char keypad_brightness[PATH_MAX];
	char keypad_trigger[PATH_MAX];
	char power_supply[PATH_MAX];
	char wakeup_count[PATH_MAX];
	char power_key_wakeups[PATH_MAX];
	char audio_capture_status[PATH_MAX];
	char card_lock[PATH_MAX];
	char usb_carrier[PATH_MAX];
	char usb_suspended[PATH_MAX];
	char battery_capacity[PATH_MAX];
	char charger_online[PATH_MAX];
	struct fplinux_session_storage_config storage;
	char storage_blocks[PATH_MAX];
	char storage_mountinfo[PATH_MAX];
	char storage_swaps[PATH_MAX];
};

static struct fixture *active_fixture;
static time_t current_time = 1735689600;
static bool clock_fails;
static bool sync_fails;
static bool directory_sync_fails;
static unsigned int sync_calls;
static pid_t peer_manager;
static int alarm_timer_fd = -1;
static int monotonic_timer_fd = -1;
static struct itimerspec alarm_timer;
static struct itimerspec monotonic_timer;
static unsigned int alarm_arm_count;
static int alarm_timer_flags;
static bool cancel_alarm_timer;

static void fail(const char *expression, int line)
{
	fprintf(stderr, "session core test line %d: %s (errno=%d)\n", line,
		expression, errno);
	exit(1);
}

#define CHECK(expression)                            \
	do {                                         \
		if (!(expression))                   \
			fail(#expression, __LINE__); \
	} while (0)

/* The worker boundary is controlled here; session-core remains production code. */
struct fplinux_session_wireless {
	int notification[2];
	struct fplinux_session_wireless_state state;
	bool pending;
	bool requested;
	bool ready;
	int result;
	uint32_t wifi_request;
	uint32_t wifi_cancel;
	uint32_t wifi_ready;
	enum fplinux_ui_wifi_result wifi_result;
	enum fplinux_ui_wifi_link wifi_link;
	struct fplinux_ui_wifi_network wifi_connected;
};

static struct fplinux_session_wireless *test_wireless;
static bool hold_wireless_result;
static bool wifi_feature_allowed;

static void wireless_notify(struct fplinux_session_wireless *wireless)
{
	CHECK(write(wireless->notification[1], "x", 1) == 1);
}

struct fplinux_session_wireless *fplinux_session_wireless_create(bool radio)
{
	struct fplinux_session_wireless *wireless =
		calloc(1, sizeof(*wireless));

	wifi_feature_allowed = radio;
	CHECK(wireless &&
	      pipe2(wireless->notification, O_NONBLOCK | O_CLOEXEC) == 0);
	wireless->state.supported = radio &&
				    getenv("FPLINUX_TEST_WIFI") != NULL;
	wireless->state.known = wireless->state.supported;
	test_wireless = wireless;
	wireless_notify(wireless);
	return wireless;
}

void fplinux_session_wireless_destroy(struct fplinux_session_wireless *wireless)
{
	close(wireless->notification[0]);
	close(wireless->notification[1]);
	free(wireless);
	test_wireless = NULL;
}

int fplinux_session_wireless_fd(const struct fplinux_session_wireless *wireless)
{
	return wireless->notification[0];
}

void fplinux_session_wireless_dispatch(struct fplinux_session_wireless *wireless)
{
	char bytes[32];

	while (read(wireless->notification[0], bytes, sizeof(bytes)) > 0)
		;
}

struct fplinux_session_wireless_state
fplinux_session_wireless_state(struct fplinux_session_wireless *wireless)
{
	return wireless->state;
}

static void finish_test_wireless(int error)
{
	CHECK(test_wireless && test_wireless->pending);
	test_wireless->pending = false;
	test_wireless->ready = true;
	test_wireless->result = error;
	if (!error)
		test_wireless->state.enabled = test_wireless->requested;
	wireless_notify(test_wireless);
}

int fplinux_session_wireless_request(struct fplinux_session_wireless *wireless,
				     bool enabled)
{
	if (wireless->pending || wireless->ready)
		return EBUSY;
	wireless->pending = true;
	wireless->requested = enabled;
	if (!hold_wireless_result)
		finish_test_wireless(0);
	return 0;
}

bool fplinux_session_wireless_take_result(
	struct fplinux_session_wireless *wireless, int *error)
{
	if (!wireless->ready)
		return false;
	wireless->ready = false;
	*error = wireless->result;
	return true;
}

void fplinux_session_wireless_wifi_state(
	struct fplinux_session_wireless *wireless,
	struct fplinux_ui_wifi_state *state)
{
	*state = (struct fplinux_ui_wifi_state){
		.power = !wireless->state.known	 ? FPLINUX_UI_WIFI_UNAVAILABLE :
			 wireless->state.enabled ? FPLINUX_UI_WIFI_ON :
						   FPLINUX_UI_WIFI_OFF,
		.link = wireless->wifi_request ? FPLINUX_UI_WIFI_CONNECTING :
						 wireless->wifi_link,
	};
	if (state->link != FPLINUX_UI_WIFI_DISCONNECTED)
		state->current = (struct fplinux_ui_wifi_network){
			.id = 5,
			.security = FPLINUX_UI_WIFI_WPA2,
			.name = "Hidden fixture",
		};
	if (state->link == FPLINUX_UI_WIFI_CONNECTED)
		strcpy(state->address, "192.0.2.4");
}

int fplinux_session_wireless_wifi_request(
	struct fplinux_session_wireless *wireless,
	const struct fplinux_ui_wifi_request *request, uint32_t ticket)
{
	if (request->action == FPLINUX_UI_WIFI_CONNECT_HIDDEN) {
		CHECK(!wireless->wifi_request && wireless->state.enabled);
		CHECK(!strcmp(request->ssid, "Hidden fixture"));
		CHECK(!strcmp(request->key, "test-password"));
		wireless->wifi_request = ticket;
	} else {
		CHECK(request->action == FPLINUX_UI_WIFI_CANCEL);
		CHECK(request->target == wireless->wifi_request);
		wireless->wifi_cancel = ticket;
	}
	wireless_notify(wireless);
	return 0;
}

bool fplinux_session_wireless_take_wifi_result(
	struct fplinux_session_wireless *wireless, uint32_t *ticket,
	enum fplinux_ui_wifi_result *result,
	struct fplinux_ui_wifi_network *connected)
{
	if (!wireless->wifi_ready)
		return false;
	*ticket = wireless->wifi_ready;
	*result = wireless->wifi_result;
	*connected = wireless->wifi_connected;
	wireless->wifi_connected = (struct fplinux_ui_wifi_network){ 0 };
	wireless->wifi_ready = 0;
	return true;
}

void fplinux_session_wireless_ssh_state(
	struct fplinux_session_wireless *wireless,
	struct fplinux_ui_ssh_state *state)
{
	(void)wireless;
	*state = (struct fplinux_ui_ssh_state){ 0 };
}

int fplinux_session_wireless_ssh_request(
	struct fplinux_session_wireless *wireless,
	const struct fplinux_ui_ssh_request *request, uint32_t ticket)
{
	(void)wireless;
	(void)request;
	(void)ticket;
	return ENODEV;
}

bool fplinux_session_wireless_take_ssh_result(
	struct fplinux_session_wireless *wireless, uint32_t *ticket, int *error)
{
	(void)wireless;
	(void)ticket;
	(void)error;
	return false;
}

/* These wraps replace the privileged clock boundary, never the session code. */
int __wrap_clock_settime(clockid_t clock, const struct timespec *value)
{
	CHECK(clock == CLOCK_REALTIME);
	if (clock_fails) {
		errno = EPERM;
		return -1;
	}
	current_time = value->tv_sec;
	return 0;
}

time_t __wrap_time(time_t *destination)
{
	if (destination)
		*destination = current_time;
	return current_time;
}

int __real_timerfd_create(clockid_t clock, int flags);
int __real_timerfd_settime(int fd, int flags, const struct itimerspec *value,
			   struct itimerspec *previous);
ssize_t __real_read(int fd, void *buffer, size_t count);

/* Wall time is controlled above; these wraps replace only its kernel timer. */
int __wrap_timerfd_create(clockid_t clock, int flags)
{
	int fd = __real_timerfd_create(clock, flags);

	if (clock == CLOCK_REALTIME)
		alarm_timer_fd = fd;
	else if (clock == CLOCK_MONOTONIC)
		monotonic_timer_fd = fd;
	return fd;
}

int __wrap_timerfd_settime(int fd, int flags, const struct itimerspec *value,
			   struct itimerspec *previous)
{
	if (fd == alarm_timer_fd) {
		CHECK(!previous);
		alarm_timer = *value;
		alarm_timer_flags = flags;
		++alarm_arm_count;
		return 0;
	}
	if (fd == monotonic_timer_fd)
		monotonic_timer = *value;
	return __real_timerfd_settime(fd, flags, value, previous);
}

ssize_t __wrap_read(int fd, void *buffer, size_t count)
{
	if (fd == alarm_timer_fd && cancel_alarm_timer) {
		cancel_alarm_timer = false;
		errno = ECANCELED;
		return -1;
	}
	return __real_read(fd, buffer, count);
}

int __real_fsync(int fd);

/* Persistence can fail while the applied preference remains live. */
int __wrap_fsync(int fd)
{
	struct stat status;

	++sync_calls;
	CHECK(fstat(fd, &status) == 0);
	if (sync_fails || (directory_sync_fails && S_ISDIR(status.st_mode))) {
		errno = EIO;
		return -1;
	}
	return __real_fsync(fd);
}

ssize_t __real_write(int fd, const void *buffer, size_t size);

/* Regular fixture files replace the kernel's whole-attribute writes. */
ssize_t __wrap_write(int fd, const void *buffer, size_t size)
{
	struct fixture *fixture = active_fixture;
	char descriptor[64], path[PATH_MAX];
	ssize_t length;

	if (fixture && fixture->keypad_brightness[0]) {
		CHECK(snprintf(descriptor, sizeof(descriptor),
			       "/proc/self/fd/%d",
			       fd) < (int)sizeof(descriptor));
		length = readlink(descriptor, path, sizeof(path) - 1);
		if (length >= 0) {
			path[length] = '\0';
			if (!strcmp(path, fixture->keypad_brightness) ||
			    !strcmp(path, fixture->keypad_trigger)) {
				if (fixture->fail_keypad) {
					fixture->fail_keypad = false;
					errno = EIO;
					return -1;
				}
				CHECK(ftruncate(fd, 0) == 0);
				CHECK(lseek(fd, 0, SEEK_SET) == 0);
			}
		}
	}
	return __real_write(fd, buffer, size);
}

static void cleanup(void)
{
	struct fixture *fixture = active_fixture;

	if (!fixture)
		return;
	fplinux_session_destroy(fixture->session);
	if (fixture->brightness_pid > 0) {
		kill(fixture->brightness_pid, SIGKILL);
		while (waitpid(fixture->brightness_pid, NULL, 0) < 0 &&
		       errno == EINTR)
			;
	}
	for (size_t i = 0; i < fixture->peer_count; ++i)
		close(fixture->peers[i].fd);
	if (fixture->listener >= 0)
		close(fixture->listener);
	if (fixture->audio_control >= 0)
		close(fixture->audio_control);
	if (fixture->audio_listener >= 0)
		close(fixture->audio_listener);
	if (fixture->audio_status_listener >= 0)
		close(fixture->audio_status_listener);
	free(fixture);
	active_fixture = NULL;
}

static void path_join(char *destination, const char *directory,
		      const char *name)
{
	CHECK(snprintf(destination, PATH_MAX, "%s/%s", directory, name) <
	      PATH_MAX);
}

static void write_file(const char *path, const char *text)
{
	FILE *file = fopen(path, "w");

	CHECK(file);
	CHECK(fputs(text, file) >= 0);
	CHECK(fclose(file) == 0);
}

static void write_handoff_u32(const char *path, unsigned char value)
{
	const unsigned char bytes[] = { 0, 0, 0, value };
	FILE *file = fopen(path, "wb");

	CHECK(file);
	CHECK(fwrite(bytes, 1, sizeof(bytes), file) == sizeof(bytes));
	CHECK(fclose(file) == 0);
}

static int listen_at(const char *path)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);

	CHECK(fd >= 0);
	CHECK(strlen(path) < sizeof(address.sun_path));
	strcpy(address.sun_path, path);
	CHECK(bind(fd, (struct sockaddr *)&address, sizeof(address)) == 0);
	CHECK(listen(fd, TEST_PEERS) == 0);
	return fd;
}

static int connect_at(const char *path)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);

	CHECK(fd >= 0);
	CHECK(strlen(path) < sizeof(address.sun_path));
	strcpy(address.sun_path, path);
	CHECK(connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0);
	return fd;
}

static void send_command(int fd, const struct command *command)
{
	CHECK(send(fd, command, sizeof(*command), MSG_NOSIGNAL) ==
	      (ssize_t)sizeof(*command));
}

/* A stubborn peer still honors the manager's parent-death signal. */
static void peer_termination(int signal_number)
{
	(void)signal_number;
	if (getppid() != peer_manager)
		_exit(0);
}

/* An executed UI peer uses the production protocol and a test control socket. */
static int run_peer(void)
{
	const char *id = getenv("FPLINUX_APP_ID");
	const char *soundfont = getenv("FPLINUX_MIDI_SOUNDFONT_PATH");
	struct command command = { .type = COMMAND_HELLO, .pid = getpid() };
	int channel = connect_at(getenv("FPLINUX_TEST_PEER_SOCKET"));
	int session_fd = -1;
	bool hold_close = false;
	bool hold_activation = false;
	enum fplinux_ui_session_close_response close_decision =
		FPLINUX_UI_SESSION_CLOSE_READY;

	peer_manager = getppid();
	CHECK(id && strlen(id) < sizeof(command.app_id));
	strcpy(command.app_id, id);
	if (soundfont) {
		CHECK(strlen(soundfont) < sizeof(command.message.path));
		strcpy(command.message.path, soundfont);
	}
	send_command(channel, &command);
	for (;;) {
		struct pollfd fds[] = {
			{ .fd = channel, .events = POLLIN },
			{ .fd = session_fd, .events = POLLIN },
		};

		int result = poll(fds, 2, -1);

		if (result < 0 && errno == EINTR)
			continue;
		CHECK(result > 0);
		if (fds[0].revents & (POLLIN | POLLHUP)) {
			ssize_t bytes =
				recv(channel, &command, sizeof(command), 0);

			if (bytes <= 0)
				return 0;
			CHECK(bytes == (ssize_t)sizeof(command));
			switch (command.type) {
			case COMMAND_CONNECT:
				if (session_fd >= 0)
					close(session_fd);
				session_fd = fplinux_ui_session_connect(
					command.app_id[0] ? command.app_id :
							    id);
				CHECK(session_fd >= 0);
				break;
			case COMMAND_SEND:
				CHECK(fplinux_ui_session_send(
					session_fd, &command.message));
				command.type = COMMAND_SENT;
				send_command(channel, &command);
				break;
			case COMMAND_HOLD_CLOSE:
				hold_close = true;
				CHECK(signal(SIGTERM, peer_termination) !=
				      SIG_ERR);
				command.type = COMMAND_SENT;
				send_command(channel, &command);
				break;
			case COMMAND_HOLD_ACTIVATION:
				hold_activation = command.message.enabled;
				command.type = COMMAND_SENT;
				send_command(channel, &command);
				break;
			case COMMAND_CLOSE_DECISION:
				close_decision = command.message.close_response;
				command.type = COMMAND_SENT;
				send_command(channel, &command);
				break;
			case COMMAND_CRASH:
				return 23;
			default:
				CHECK(false);
			}
		}
		if (session_fd < 0 || !(fds[1].revents & (POLLIN | POLLHUP)))
			continue;
		for (;;) {
			int received = fplinux_ui_session_receive(
				session_fd, &command.message);

			if (!received)
				break;
			if (received < 0) {
				command.type = COMMAND_DISCONNECTED;
				send_command(channel, &command);
				close(session_fd);
				session_fd = -1;
				break;
			}
			command.type = COMMAND_EVENT;
			send_command(channel, &command);
			/* This peer replaces the client frame boundary, tested separately. */
			if (command.message.type ==
				    FPLINUX_UI_SESSION_ACTIVATION &&
			    !hold_activation) {
				struct fplinux_ui_session_message response = {
					.type = FPLINUX_UI_SESSION_ACTIVATION_ACK,
					.serial = command.message.serial,
				};

				CHECK(fplinux_ui_session_send(session_fd,
							      &response));
			}
			if (command.message.type ==
				    FPLINUX_UI_SESSION_PREPARE_CLOSE &&
			    close_decision != FPLINUX_UI_SESSION_CLOSE_NONE) {
				struct fplinux_ui_session_message response = {
					.type = FPLINUX_UI_SESSION_CLOSE_REPLY,
					.serial = command.message.serial,
					.close_response = close_decision,
				};

				CHECK(fplinux_ui_session_send(session_fd,
							      &response));
			}
			if (command.message.type == FPLINUX_UI_SESSION_CLOSE &&
			    !hold_close) {
				char path[PATH_MAX];
				struct fplinux_ui_session_message exit = {
					.type = FPLINUX_UI_SESSION_EXIT,
				};

				path_join(path, getenv("HOME"), id);
				write_file(path, "saved\n");
				CHECK(fplinux_ui_session_send(session_fd,
							      &exit));
				close(session_fd);
				close(channel);
				return 0;
			}
		}
	}
}

/* A wire-level service keeps SET separate from the display's leased SHOW. */
static void run_brightness_service(int listener, const char *level_path,
				   const char *effective_path)
{
	unsigned int level = 7;
	unsigned int effective = 7;
	bool leased = false;
	int client = accept4(listener, NULL, NULL, SOCK_CLOEXEC);

	CHECK(client >= 0);
	for (;;) {
		struct fplinux_brightness_message request;
		struct fplinux_brightness_message reply = {
			.type = FPLINUX_BRIGHTNESS_OK,
		};
		int received = fplinux_brightness_wire_receive(
			client, FPLINUX_BRIGHTNESS_REQUEST, &request);
		char stored[16];

		if (!received)
			_exit(0);
		CHECK(received == 1);
		switch (request.type) {
		case FPLINUX_BRIGHTNESS_GET:
			reply.type = FPLINUX_BRIGHTNESS_LEVEL;
			reply.level = level;
			break;
		case FPLINUX_BRIGHTNESS_SET:
			CHECK(request.level >= 1 && request.level <= 10);
			level = request.level;
			if (!leased)
				effective = level;
			snprintf(stored, sizeof(stored), "%u\n", level);
			write_file(level_path, stored);
			break;
		case FPLINUX_BRIGHTNESS_CLAIM:
			leased = true;
			break;
		case FPLINUX_BRIGHTNESS_RELEASE:
			CHECK(leased);
			leased = false;
			effective = level;
			break;
		case FPLINUX_BRIGHTNESS_SHOW:
			CHECK(leased && request.level <= 10);
			effective = request.level;
			break;
		default:
			CHECK(false);
		}
		if (reply.type == FPLINUX_BRIGHTNESS_OK) {
			snprintf(stored, sizeof(stored), "%u\n", effective);
			write_file(effective_path, stored);
		}
		CHECK(fplinux_brightness_wire_send(client, &reply) == 0);
	}
}

static uint64_t clock_ms(void *context)
{
	return ((struct fixture *)context)->now_ms;
}

static void session_changed(void *context)
{
	struct fixture *fixture = context;

	if (fixture->tearing_down)
		++fixture->teardown_callbacks;
}

static void hold_frame(void *context, bool enabled)
{
	struct fixture *fixture = context;

	fixture->frame_held = enabled;
	if (enabled) {
		fixture->retained_frame = fixture->visible_frame;
	} else {
		memcpy(fixture->presented_pixels, fixture->scene_pixels,
		       sizeof(fixture->presented_pixels));
	}
}

static void present_scene(struct fixture *fixture, const uint16_t pixels[4])
{
	memcpy(fixture->scene_pixels, pixels, sizeof(fixture->scene_pixels));
	if (!fixture->frame_held)
		memcpy(fixture->presented_pixels, pixels,
		       sizeof(fixture->presented_pixels));
}

static void expect_scene(struct fixture *fixture, const uint16_t pixels[4])
{
	CHECK(!memcmp(fixture->presented_pixels, pixels,
		      sizeof(fixture->presented_pixels)));
}

static void add_entry(struct fixture *fixture, const char *id, const char *mode)
{
	char path[PATH_MAX], name[160], executable[PATH_MAX];
	FILE *file;
	ssize_t bytes =
		readlink("/proc/self/exe", executable, sizeof(executable) - 1);

	CHECK(bytes > 0);
	executable[bytes] = '\0';
	CHECK(snprintf(name, sizeof(name), "%s.desktop", id) <
	      (int)sizeof(name));
	path_join(path, fixture->applications, name);
	file = fopen(path, "w");
	CHECK(file);
	CHECK(fprintf(file,
		      "[Desktop Entry]\nType=Application\nName=%s\nExec=%s\n"
		      "X-FPLinux-Mode=%s\n",
		      id, executable, mode) > 0);
	CHECK(fclose(file) == 0);
	CHECK(chmod(path, 0600) == 0);
}

/* The external audio service records policy packets; it performs no mixing. */
static void observe_audio(struct fixture *fixture)
{
	if (fixture->audio_status_listener >= 0) {
		int status = accept4(fixture->audio_status_listener, NULL, NULL,
				     SOCK_CLOEXEC | SOCK_NONBLOCK);

		if (status >= 0) {
			CHECK(fplinux_audio_status_send(
				      status, &fixture->audio_status) == 0);
			close(status);
		}
	}
	if (fixture->audio_listener < 0)
		return;
	if (fixture->audio_control < 0) {
		fixture->audio_control = accept4(fixture->audio_listener, NULL,
						 NULL,
						 SOCK_CLOEXEC | SOCK_NONBLOCK);
		if (fixture->audio_control < 0)
			return;
	}
	for (;;) {
		struct fplinux_audio_control message;
		int received = fplinux_audio_control_receive(
			fixture->audio_control, FPLINUX_AUDIO_TO_SERVICE,
			&message);

		if (received < 0 && (errno == EAGAIN || errno == EINTR))
			return;
		if (!received) {
			close(fixture->audio_control);
			fixture->audio_control = -1;
			return;
		}
		CHECK(received == 1 && fixture->audio_message_count < 128);
		fixture->audio_messages[fixture->audio_message_count++] =
			message;
		if (message.type == FPLINUX_AUDIO_SET_VOLUME) {
			if (message.volume.class == FPLINUX_AUDIO_MEDIA)
				fixture->audio_volume = message.volume.level;
			else
				fixture->audio_alarm_volume =
					message.volume.level;
			message.type = FPLINUX_AUDIO_VOLUME_APPLIED;
			if (fixture->hold_audio_ack)
				fixture->held_audio_ack = message;
			else
				CHECK(fplinux_audio_control_send(
					      fixture->audio_control,
					      &message) == 0);
		} else if (message.type == FPLINUX_AUDIO_SET_OUTPUT) {
			if (fixture->fail_audio_output) {
				message.type = FPLINUX_AUDIO_OUTPUT_ERROR;
				message.error = ENODEV;
			} else {
				message.type = FPLINUX_AUDIO_OUTPUT_APPLIED;
			}
			fixture->fail_audio_output = false;
			CHECK(fplinux_audio_control_send(fixture->audio_control,
							 &message) == 0);
		}
	}
}

static bool test_vibrate(void *context, bool on)
{
	struct fixture *fixture = context;

	CHECK(fixture->vibrator_on != on);
	if (fixture->fail_vibration) {
		fixture->fail_vibration = false;
		errno = EIO;
		return false;
	}
	fixture->vibrator_on = on;
	return true;
}

static struct fixture *create_fixture(const char *root, int width, int height,
				      bool brightness, unsigned int keypad_max,
				      const char *locale, int battery_percent,
				      bool media, const char *standby_path)
{
	struct fixture *fixture = calloc(1, sizeof(*fixture));
	struct passwd *account = getpwuid(getuid());
	struct fplinux_session_options options;
	char path[PATH_MAX];
	struct fplinux_session_settings settings;
	bool autosleep = getenv("FPLINUX_TEST_AUTOSLEEP") != NULL;
	const char *saved_autosleep = getenv("FPLINUX_TEST_AUTOSLEEP_SETTING");

	CHECK(fixture && account);
	active_fixture = fixture;
	fixture->listener = -1;
	fixture->audio_listener = -1;
	fixture->audio_status_listener = -1;
	fixture->audio_status = (struct fplinux_audio_status){
		.media_volume = 10,
		.alarm_volume = 10,
		.rate = 48000,
		.applied_route = FPLINUX_AUDIO_ROUTE_SPEAKER,
		.speaker = true,
	};
	fixture->audio_control = -1;
	fixture->media = media;
	fixture->now_ms = 1000;
	fixture->width = width;
	fixture->height = height;
	fixture->locale = locale;
	CHECK(strlen(root) < sizeof(fixture->root));
	strcpy(fixture->root, root);
	path_join(fixture->home, root, "home");
	path_join(fixture->applications, root, "apps");
	path_join(fixture->socket_path, root, "session.sock");
	path_join(fixture->features_path, root, "features");
	path_join(fixture->boot_purpose_path, root, "boot-purpose");
	write_handoff_u32(fixture->features_path, 15);
	write_handoff_u32(fixture->boot_purpose_path, 0);
	path_join(fixture->peer_socket, root, "peer.sock");
	path_join(fixture->settings, root, "settings");
	path_join(fixture->languages, root, "languages");
	path_join(fixture->soundfonts, root, "soundfonts");
	path_join(fixture->brightness_socket, root, "brightness.sock");
	path_join(fixture->brightness_level, root, "brightness-level");
	path_join(fixture->brightness_effective, root, "brightness-effective");
	CHECK(mkdir(fixture->home, 0700) == 0);
	CHECK(mkdir(fixture->applications, 0700) == 0);
	CHECK(mkdir(fixture->languages, 0700) == 0);
	path_join(path, fixture->languages, "ru");
	if (!strcmp(locale, "ru")) {
		char source[PATH_MAX];

		path_join(source, root, "system-language");
		CHECK(rename(source, path) == 0);
	} else {
		write_file(path, "\xa4\x64"
				 "name"
				 "\x67"
				 "Russian"
				 "\x65"
				 "input"
				 "\xf5"
				 "\x66"
				 "system"
				 "\xf4"
				 "\x6f"
				 "input.indicator"
				 "\x83"
				 "\x66"
				 "Абв"
				 "\x66"
				 "абв"
				 "\x66"
				 "АБВ");
	}
	fplinux_session_settings_defaults(&settings, fixture->languages);
	if (strcmp(settings.locale, locale))
		CHECK(fplinux_session_settings_parse(
			&settings, fixture->languages,
			FPLINUX_SESSION_SETTING_LOCALE, locale));
	CHECK(fplinux_session_settings_parse(
		&settings, fixture->languages,
		FPLINUX_SESSION_SETTING_INPUT_LOCALE, "en"));
	CHECK(fplinux_session_settings_parse(&settings, fixture->languages,
					     FPLINUX_SESSION_SETTING_AUTO_LOCK,
					     media || autosleep ? "0" : "off"));
	CHECK(fplinux_session_settings_parse(&settings, fixture->languages,
					     FPLINUX_SESSION_SETTING_BRIGHTNESS,
					     "7"));
	if (saved_autosleep)
		CHECK(fplinux_session_settings_parse(
			&settings, fixture->languages,
			FPLINUX_SESSION_SETTING_AUTOSLEEP, saved_autosleep));
	if (getenv("FPLINUX_TEST_VOLUME_PRESET"))
		CHECK(fplinux_session_settings_parse(
			&settings, fixture->languages,
			FPLINUX_SESSION_SETTING_VOLUME, "4"));
	if (getenv("FPLINUX_TEST_WIFI_PRESET"))
		settings.wifi_enabled = true;
	CHECK(fplinux_session_settings_save(&settings, fixture->settings)
		      .state == FPLINUX_STORAGE_DURABLE);
	fixture->listener = listen_at(fixture->peer_socket);
	CHECK(fcntl(fixture->listener, F_SETFL, O_NONBLOCK) == 0);
	CHECK(setenv("FPLINUX_TEST_PEER_SOCKET", fixture->peer_socket, 1) == 0);
	CHECK(setenv("TZ", "UTC", 1) == 0);
	tzset();
	add_entry(fixture, TEST_LAUNCHER, "launcher");
	add_entry(fixture, TEST_APP, "integrated");
	add_entry(fixture, TEST_SETTINGS, "integrated");
	add_entry(fixture, TEST_CLOCK, "integrated");
	if (brightness) {
		int listener = listen_at(fixture->brightness_socket);

		write_file(fixture->brightness_level, "7\n");
		write_file(fixture->brightness_effective, "7\n");
		fixture->brightness_pid = fork();
		CHECK(fixture->brightness_pid >= 0);
		if (!fixture->brightness_pid)
			run_brightness_service(listener,
					       fixture->brightness_level,
					       fixture->brightness_effective);
		close(listener);
	}
	if (keypad_max) {
		char light[PATH_MAX];

		path_join(fixture->leds, root, "leds");
		CHECK(mkdir(fixture->leds, 0700) == 0);
		path_join(light, fixture->leds, "platform:kbd_backlight");
		CHECK(mkdir(light, 0700) == 0);
		path_join(fixture->keypad_brightness, light, "brightness");
		path_join(fixture->keypad_trigger, light, "trigger");
		write_file(fixture->keypad_brightness,
			   keypad_max == 1 ? "1\n" : "37\n");
		write_file(fixture->keypad_trigger,
			   "none [timer] input-events\n");
		path_join(path, light, "max_brightness");
		write_file(path, keypad_max == 1 ? "1\n" : "255\n");
	}
	if (battery_percent >= 0) {
		char supply[PATH_MAX], capacity[16];

		path_join(fixture->power_supply, root, "power-supply");
		CHECK(mkdir(fixture->power_supply, 0700) == 0);
		path_join(supply, fixture->power_supply, "battery");
		CHECK(mkdir(supply, 0700) == 0);
		path_join(path, supply, "type");
		write_file(path, "Battery\n");
		path_join(fixture->battery_capacity, supply, "capacity");
		CHECK(snprintf(capacity, sizeof(capacity), "%d\n",
			       battery_percent) < (int)sizeof(capacity));
		write_file(fixture->battery_capacity, capacity);
		path_join(supply, fixture->power_supply, "charger");
		CHECK(mkdir(supply, 0700) == 0);
		path_join(path, supply, "type");
		write_file(path, "Unknown\n");
		path_join(fixture->charger_online, supply, "online");
		write_file(fixture->charger_online, "0\n");
	}
	path_join(fixture->clock_preferences, root, "clocks");
	if (standby_path) {
		path_join(fixture->wakeup_count, root, "wakeup-count");
		write_file(fixture->wakeup_count, "12\n");
		path_join(fixture->power_key_wakeups, root,
			  "power-key-wakeups");
		write_file(fixture->power_key_wakeups, "5\n");
		path_join(fixture->audio_capture_status, root,
			  "capture-status");
		write_file(fixture->audio_capture_status, "closed\n");
		path_join(fixture->card_lock, root, "card-lock");
	}
	if (autosleep) {
		path_join(fixture->usb_carrier, root, "usb-carrier");
		write_file(fixture->usb_carrier, "0\n");
		path_join(fixture->usb_suspended, root, "usb-suspended");
		write_file(fixture->usb_suspended, "0\n");
	}
	if (getenv("FPLINUX_TEST_STORAGE")) {
		path_join(fixture->storage_blocks, root, "storage-blocks");
		path_join(fixture->storage_mountinfo, root,
			  "storage-mountinfo");
		path_join(fixture->storage_swaps, root, "storage-swaps");
		CHECK(mkdir(fixture->storage_blocks, 0700) == 0);
		write_file(fixture->storage_mountinfo,
			   "1 0 0:1 / / rw - tmpfs tmpfs rw\n");
		write_file(fixture->storage_swaps,
			   "Filename Type Size Used Priority\n");
		fixture->storage.sys_block = fixture->storage_blocks;
		fixture->storage.mountinfo = fixture->storage_mountinfo;
		fixture->storage.swaps = fixture->storage_swaps;
	}
	if (media) {
		path_join(fixture->audio_socket, root, "audio.sock");
		fixture->audio_listener = listen_at(fixture->audio_socket);
		CHECK(fcntl(fixture->audio_listener, F_SETFL, O_NONBLOCK) == 0);
		path_join(path, root, "status.sock");
		fixture->audio_status_listener = listen_at(path);
		CHECK(fcntl(fixture->audio_status_listener, F_SETFL,
			    O_NONBLOCK) == 0);
	}
	options = (struct fplinux_session_options){
		.applications = fixture->applications,
		.socket_path = fixture->socket_path,
		.user = account->pw_name,
		.home = fixture->home,
		.storage = getenv("FPLINUX_TEST_STORAGE") ? &fixture->storage :
							    NULL,
		.app_uid = getuid(),
		.app_gid = getgid(),
		.metadata_uid = getuid(),
		.width = width,
		.height = height,
		.settings_path = fixture->settings,
		.standby_path = standby_path,
		.autosleep_supply = autosleep ? "charger" : NULL,
		.usb_carrier_path = autosleep ? fixture->usb_carrier : NULL,
		.usb_suspended_path = autosleep ? fixture->usb_suspended : NULL,
		.wakeup_count_path = standby_path ? fixture->wakeup_count :
						    NULL,
		.power_key_wakeups_path =
			standby_path ? fixture->power_key_wakeups : NULL,
		.audio_capture_status_path =
			standby_path ? fixture->audio_capture_status : NULL,
		.card_lock_path = standby_path ? fixture->card_lock : NULL,
		.rtc_wakeup_enabled = autosleep,
		.clock_preferences_directory = fixture->clock_preferences,
		.languages_dir = fixture->languages,
		.soundfonts_dir = fixture->soundfonts,
		.brightness_socket = brightness ? fixture->brightness_socket :
						  NULL,
		.leds_dir = keypad_max ? fixture->leds : NULL,
		.power_supply_dir =
			battery_percent >= 0 ? fixture->power_supply : NULL,
		.clock_signal_path = getenv("FPLINUX_TEST_CLOCK_SIGNAL_FILE") ?
					     "/proc/self/exe" :
					     NULL,
		.clock_ms = clock_ms,
		.audio_socket = media ? fixture->audio_socket : NULL,
		.audio_service = media ? "/proc/self/exe" : NULL,
		.audio_device = media ? "/dev/null" : NULL,
		.features_path = getenv("FPLINUX_TEST_MISSING_FEATURES") ?
					 NULL :
				 getenv("FPLINUX_TEST_MODE_PATH") ?
					 getenv("FPLINUX_TEST_MODE_PATH") :
					 fixture->features_path,
		.boot_purpose_path = getenv("FPLINUX_TEST_MISSING_PURPOSE") ?
					     NULL :
					     fixture->boot_purpose_path,
		.vibrate = media || (getenv("FPLINUX_TEST_CLOCK_SIGNAL_FILE") &&
				     !getenv("FPLINUX_TEST_NO_OUTPUT")) ?
				   test_vibrate :
				   NULL,
		.changed = session_changed,
		.hold_frame = hold_frame,
		.context = fixture,
	};
	fixture->session = fplinux_session_create(&options);
	CHECK(fixture->session);
	return fixture;
}

static uint64_t real_ms(void)
{
	struct timespec time;

	CHECK(clock_gettime(CLOCK_MONOTONIC, &time) == 0);
	return (uint64_t)time.tv_sec * 1000 + (uint64_t)time.tv_nsec / 1000000;
}

static void observe_peer(struct peer *peer)
{
	struct command event;
	ssize_t bytes;

	while ((bytes = recv(peer->fd, &event, sizeof(event), 0)) > 0) {
		CHECK(bytes == (ssize_t)sizeof(event));
		if (event.type == COMMAND_SENT)
			++peer->sent;
		else if (event.type == COMMAND_DISCONNECTED)
			peer->disconnected = true;
		else {
			CHECK(event.type == COMMAND_EVENT);
			CHECK(peer->message_count < TEST_MESSAGES);
			peer->messages[peer->message_count++] = event.message;
		}
	}
}

static void pump(struct fixture *fixture, unsigned int duration_ms)
{
	uint64_t deadline = real_ms() + duration_ms;

	do {
		struct pollfd fd = {
			.fd = fplinux_session_get_fd(fixture->session),
			.events = POLLIN,
		};
		int channel;

		fplinux_session_dispatch(fixture->session);
		observe_audio(fixture);
		while ((channel = accept4(fixture->listener, NULL, NULL,
					  SOCK_CLOEXEC)) >= 0) {
			struct command hello;
			struct pollfd peer_fd = { .fd = channel,
						  .events = POLLIN };
			struct peer *peer;

			CHECK(fixture->peer_count < TEST_PEERS);
			CHECK(poll(&peer_fd, 1, 1000) == 1);
			CHECK(recv(channel, &hello, sizeof(hello), 0) ==
			      (ssize_t)sizeof(hello));
			CHECK(hello.type == COMMAND_HELLO);
			peer = &fixture->peers[fixture->peer_count++];
			peer->pid = hello.pid;
			peer->fd = channel;
			strcpy(peer->id, hello.app_id);
			strcpy(peer->soundfont, hello.message.path);
			CHECK(fcntl(channel, F_SETFL, O_NONBLOCK) == 0);
		}
		for (size_t i = 0; i < fixture->peer_count; ++i)
			observe_peer(&fixture->peers[i]);
		poll(&fd, 1, 2);
	} while (real_ms() < deadline);
}

static struct peer *wait_peer(struct fixture *fixture, const char *id)
{
	uint64_t deadline = real_ms() + 2000;

	do {
		pump(fixture, 2);
		for (size_t i = 0; i < fixture->peer_count; ++i)
			if (!strcmp(fixture->peers[i].id, id) &&
			    fplinux_session_find_process(fixture->session,
							 fixture->peers[i].pid))
				return &fixture->peers[i];
	} while (real_ms() < deadline);
	CHECK(false);
	return NULL;
}

static bool take_matching_message(struct peer *peer,
				  enum fplinux_ui_session_message_type type,
				  const char *name,
				  enum fplinux_ui_setting_kind kind,
				  struct fplinux_ui_session_message *message)
{
	for (size_t i = 0; i < peer->message_count; ++i) {
		if (peer->messages[i].type != type ||
		    (name && strcmp(peer->messages[i].name, name)) ||
		    (kind && peer->messages[i].setting.kind != kind))
			continue;
		*message = peer->messages[i];
		--peer->message_count;
		memmove(&peer->messages[i], &peer->messages[i + 1],
			(peer->message_count - i) * sizeof(*message));
		return true;
	}
	return false;
}

static bool take_message(struct peer *peer,
			 enum fplinux_ui_session_message_type type,
			 const char *name,
			 struct fplinux_ui_session_message *message)
{
	return take_matching_message(peer, type, name, FPLINUX_UI_SETTING_NONE,
				     message);
}

static bool take_setting(struct peer *peer,
			 enum fplinux_ui_session_message_type type,
			 enum fplinux_ui_setting_kind kind,
			 struct fplinux_ui_session_message *message)
{
	return take_matching_message(peer, type, NULL, kind, message);
}

static struct fplinux_ui_session_message
wait_matching_message(struct fixture *fixture, struct peer *peer,
		      enum fplinux_ui_session_message_type type,
		      const char *name, enum fplinux_ui_setting_kind kind)
{
	struct fplinux_ui_session_message message;
	uint64_t deadline = real_ms() + 2000;

	do {
		if (take_matching_message(peer, type, name, kind, &message))
			return message;
		pump(fixture, 2);
	} while (real_ms() < deadline);
	fprintf(stderr,
		"waiting for message type=%d name=%s setting=%d peer=%s\n",
		type, name ? name : "", kind, peer->id);
	CHECK(false);
	return (struct fplinux_ui_session_message){ 0 };
}

static struct fplinux_ui_session_message
wait_message(struct fixture *fixture, struct peer *peer,
	     enum fplinux_ui_session_message_type type, const char *name)
{
	return wait_matching_message(fixture, peer, type, name,
				     FPLINUX_UI_SETTING_NONE);
}

static struct fplinux_ui_session_message
wait_setting(struct fixture *fixture, struct peer *peer,
	     enum fplinux_ui_session_message_type type,
	     enum fplinux_ui_setting_kind kind)
{
	return wait_matching_message(fixture, peer, type, NULL, kind);
}

static void issue(struct fixture *fixture, struct peer *peer,
		  const struct fplinux_ui_session_message *message)
{
	struct command command = { .type = COMMAND_SEND, .message = *message };
	unsigned int sent = peer->sent;
	uint64_t deadline = real_ms() + 2000;

	send_command(peer->fd, &command);
	/* Dispatch can reject the message and terminate its sender. */
	while (peer->sent == sent && real_ms() < deadline) {
		struct pollfd fd = { .fd = peer->fd, .events = POLLIN };

		poll(&fd, 1, 2);
		observe_peer(peer);
	}
	CHECK(peer->sent > sent);
	pump(fixture, 4);
}

static void send_type(struct fixture *fixture, struct peer *peer,
		      enum fplinux_ui_session_message_type type)
{
	struct fplinux_ui_session_message message = { .type = type };

	issue(fixture, peer, &message);
}

static struct fplinux_ui_session_message
authenticate(struct fixture *fixture, struct peer *peer, const char *id)
{
	struct command command = { .type = COMMAND_CONNECT };
	struct fplinux_ui_session_message config;

	if (id)
		strcpy(command.app_id, id);
	send_command(peer->fd, &command);
	config = wait_message(fixture, peer, FPLINUX_UI_SESSION_CONFIG, NULL);
	peer->standby = config.standby;
	return config;
}

static struct fplinux_ui_session_message
active_for(struct fixture *fixture, struct peer *launcher, const char *id)
{
	struct fplinux_ui_session_message message;

	do {
		message = wait_message(fixture, launcher,
				       FPLINUX_UI_SESSION_ACTIVE, NULL);
	} while (strcmp(message.active_id, id));
	return message;
}

static void acknowledge(struct fixture *fixture, struct peer *launcher,
			const struct fplinux_ui_session_message *active)
{
	struct fplinux_ui_session_message ack = {
		.type = FPLINUX_UI_SESSION_ACTIVE_ACK,
		.serial = active->serial,
	};

	CHECK(active->serial != 0);
	issue(fixture, launcher, &ack);
}

static struct peer *start_launcher(struct fixture *fixture)
{
	struct peer *launcher = wait_peer(fixture, TEST_LAUNCHER);
	struct fplinux_ui_session_message config =
		authenticate(fixture, launcher, NULL);

	CHECK(config.mode == FPLINUX_UI_SESSION_LAUNCHER);
	CHECK(!config.audio && !config.vibration);
	CHECK(config.screen_width == fixture->width &&
	      config.screen_height == fixture->height);
	CHECK(!strcmp(config.locale, fixture->locale) &&
	      !strcmp(config.input_locale, "en"));
	CHECK(!fplinux_session_is_ready(fixture->session));
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	CHECK(!fplinux_session_is_ready(fixture->session));
	fplinux_session_surface_committed(fixture->session, launcher->pid,
					  fixture->width, fixture->height);
	CHECK(!fplinux_session_is_ready(fixture->session));
	fplinux_session_frame(fixture->session, launcher->pid);
	CHECK(fplinux_session_is_ready(fixture->session));
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	acknowledge(fixture, launcher, &active);
	CHECK(!fplinux_session_startup_cover_needed(fixture->session,
						    launcher->pid));
	fplinux_session_startup_latched(fixture->session, 1, launcher->pid);
	CHECK(fplinux_session_startup_presented(fixture->session, 1));
	return launcher;
}

static struct peer *launch_app(struct fixture *fixture, struct peer *launcher,
			       const char *id)
{
	struct fplinux_ui_session_message launch = {
		.type = FPLINUX_UI_SESSION_LAUNCH
	};
	pid_t focused = fplinux_session_focused_pid(fixture->session);
	const struct fplinux_session_process *current =
		fplinux_session_find_process(fixture->session, focused);
	bool replaces_app = current && focused != launcher->pid &&
			    strcmp(current->app_id, id);

	strcpy(launch.app_id, id);
	issue(fixture, launcher, &launch);
	if (replaces_app) {
		struct fplinux_ui_session_message active =
			active_for(fixture, launcher, "");

		acknowledge(fixture, launcher, &active);
	}
	return wait_peer(fixture, id);
}

static void commit_app(struct fixture *fixture, struct peer *app,
		       const struct fplinux_ui_session_message *config)
{
	int x, y, width, height;

	fplinux_session_surface_box(fixture->session, config->mode, &x, &y,
				    &width, &height);
	send_type(fixture, app, FPLINUX_UI_SESSION_READY);
	fplinux_session_frame(fixture->session, app->pid);
	fplinux_session_surface_committed(fixture->session, app->pid, width,
					  height);
}

static struct peer *show_app(struct fixture *fixture, struct peer *launcher,
			     const char *id)
{
	struct peer *app = launch_app(fixture, launcher, id);
	struct fplinux_ui_session_message config =
		authenticate(fixture, app, NULL);
	if (fixture->media)
		CHECK(config.audio && config.vibration);
	commit_app(fixture, app, &config);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, id);

	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_find_process(fixture->session, app->pid)->shown);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	return app;
}

static void clear_messages(struct fixture *fixture, struct peer *peer)
{
	pump(fixture, 20);
	peer->message_count = 0;
}

static void wait_reaped(struct fixture *fixture, pid_t pid)
{
	uint64_t deadline = real_ms() + 2000;

	while (fplinux_session_find_process(fixture->session, pid) &&
	       real_ms() < deadline)
		pump(fixture, 2);
	CHECK(!fplinux_session_find_process(fixture->session, pid));
	errno = 0;
	CHECK(waitpid(pid, NULL, WNOHANG) == -1 && errno == ECHILD);
}

static void test_startup_current_scene(struct fixture *fixture, bool locked)
{
	struct fplinux_session *session = fixture->session;
	struct peer *launcher = wait_peer(fixture, TEST_LAUNCHER);
	struct fplinux_ui_session_message before, active;

	authenticate(fixture, launcher, NULL);
	before = active_for(fixture, launcher, "");
	CHECK(before.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_HOME);
	CHECK(!before.locked);
	CHECK(!fplinux_session_is_ready(session));
	if (locked) {
		send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
		CHECK(!fplinux_session_is_ready(session));
	}
	fplinux_session_surface_committed(session, launcher->pid,
					  fixture->width, fixture->height);
	fplinux_session_frame(session, launcher->pid);
	if (!locked) {
		CHECK(!fplinux_session_is_ready(session));
		send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	}
	CHECK(fplinux_session_is_ready(session));
	/* A full-size buffer may be blank while Launcher starts. */
	CHECK(fplinux_session_startup_cover_needed(session, launcher->pid));
	fplinux_session_startup_latched(session, 10, 0);
	CHECK(!fplinux_session_startup_presented(session, 10));

	if (locked) {
		uint64_t now = fixture->now_ms;

		fplinux_session_key(session, FPLINUX_KEY_POWER, true, now);
		fplinux_session_key(session, FPLINUX_KEY_POWER, false, now + 1);
		CHECK(fplinux_session_is_locked(session));
		fplinux_session_key(session, FPLINUX_KEY_2, true, now + 2);
		fplinux_session_key(session, FPLINUX_KEY_2, false, now + 3);
		do {
			active = active_for(fixture, launcher, "");
		} while (!active.locked ||
			 active.display != FPLINUX_UI_SESSION_DISPLAY_ON);
	} else {
		struct fplinux_ui_session_message title = {
			.type = FPLINUX_UI_SESSION_TITLE,
			.title = "Phone",
		};

		issue(fixture, launcher, &title);
		do {
			active = active_for(fixture, launcher, "");
		} while (strcmp(active.title, "Phone"));
		CHECK(active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_HOME);
		CHECK(!active.locked);
	}

	fplinux_session_surface_committed(session, launcher->pid,
					  fixture->width - 1, fixture->height);
	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_startup_cover_needed(session, launcher->pid));
	fplinux_session_surface_committed(session, launcher->pid,
					  fixture->width, fixture->height);
	acknowledge(fixture, launcher, &before);
	CHECK(fplinux_session_startup_cover_needed(session, launcher->pid));
	acknowledge(fixture, launcher, &active);
	CHECK(!fplinux_session_startup_cover_needed(session, launcher->pid));

	/* Only the latch of the uncovered scene can finish the handoff. */
	fplinux_session_startup_latched(session, 11, 0);
	CHECK(!fplinux_session_startup_presented(session, 11));
	CHECK(fplinux_session_startup_cover_needed(session, 0));
	fplinux_session_startup_latched(session, 12, launcher->pid);
	CHECK(!fplinux_session_startup_presented(session, 11));
	CHECK(fplinux_session_startup_presented(session, 12));
	CHECK(!fplinux_session_startup_presented(session, 12));

	struct command crash = { .type = COMMAND_CRASH };
	pid_t pid = launcher->pid;

	send_command(launcher->fd, &crash);
	wait_reaped(fixture, pid);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	authenticate(fixture, launcher, NULL);
	CHECK(!fplinux_session_startup_cover_needed(session, 0));
}

static void test_startup_resize_before_presentation(struct fixture *fixture)
{
	struct fplinux_session *session = fixture->session;
	struct peer *launcher = wait_peer(fixture, TEST_LAUNCHER);
	struct fplinux_ui_session_message active;
	struct fplinux_ui_session_message config;
	int width = 128;
	int height = 160;
	pid_t pid = launcher->pid;

	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	active = active_for(fixture, launcher, "");
	fplinux_session_surface_committed(session, pid, fixture->width,
					  fixture->height);
	acknowledge(fixture, launcher, &active);
	CHECK(!fplinux_session_startup_cover_needed(session, pid));
	fplinux_session_startup_latched(session, 20, pid);

	fplinux_session_output_resized(session, width, height);
	CHECK(!fplinux_session_startup_presented(session, 20));
	CHECK(fplinux_session_startup_cover_needed(session, pid));
	wait_reaped(fixture, pid);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	config = authenticate(fixture, launcher, NULL);
	CHECK(config.screen_width == width && config.screen_height == height);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	active = active_for(fixture, launcher, "");
	fplinux_session_surface_committed(session, launcher->pid, width,
					  height);
	acknowledge(fixture, launcher, &active);
	CHECK(!fplinux_session_startup_cover_needed(session, launcher->pid));
	fplinux_session_startup_latched(session, 21, launcher->pid);
	CHECK(!fplinux_session_startup_presented(session, 20));
	CHECK(fplinux_session_startup_presented(session, 21));
}

static void test_startup_restarts_launcher_without_ack(struct fixture *fixture)
{
	struct fplinux_session *session = fixture->session;
	struct peer *launcher = wait_peer(fixture, TEST_LAUNCHER);
	pid_t pid = launcher->pid;

	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	fplinux_session_surface_committed(session, pid, fixture->width,
					  fixture->height);
	fplinux_session_frame(session, pid);
	CHECK(fplinux_session_is_ready(session));
	CHECK(fplinux_session_startup_cover_needed(session, pid));

	fixture->now_ms += 11000;
	wait_reaped(fixture, pid);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	CHECK(fplinux_session_startup_cover_needed(session, launcher->pid));
}

static void expect_file(const char *path, const char *expected)
{
	char text[512];
	FILE *file = fopen(path, "r");
	size_t bytes;

	CHECK(file);
	bytes = fread(text, 1, sizeof(text) - 1, file);
	CHECK(!ferror(file));
	text[bytes] = '\0';
	CHECK(fclose(file) == 0);
	CHECK(!strcmp(text, expected));
}

struct expected_settings {
	unsigned int screen_off;
	int auto_lock;
	unsigned int brightness;
	const char *input_locale;
	const char *soundfont;
	int volume;
	int alarm_volume;
	const char *audio_output;
};

static void expect_settings(struct fixture *fixture,
			    struct expected_settings expected)
{
	struct fplinux_session_settings actual;
	struct stat status;

	CHECK(stat(fixture->settings, &status) == 0);
	CHECK(fplinux_session_settings_load(&actual, fixture->languages,
					    fixture->settings));
	CHECK(actual.screen_off_seconds == expected.screen_off);
	CHECK(actual.auto_lock_seconds == expected.auto_lock);
	CHECK(actual.has_brightness &&
	      actual.brightness == expected.brightness);
	CHECK(!actual.has_autosleep);
	CHECK(!strcmp(actual.locale, "en"));
	CHECK(!strcmp(actual.input_locale, expected.input_locale));
	CHECK(actual.theme == FPLINUX_UI_SESSION_THEME_LIGHT);
	CHECK(!strcmp(actual.midi_soundfont, expected.soundfont));
	CHECK(actual.has_volume == (expected.volume >= 0));
	if (expected.volume >= 0)
		CHECK(actual.volume == (unsigned int)expected.volume);
	CHECK(actual.has_alarm_volume == (expected.alarm_volume >= 0));
	if (expected.alarm_volume >= 0)
		CHECK(actual.alarm_volume ==
		      (unsigned int)expected.alarm_volume);
	CHECK(!strcmp(actual.audio_output, expected.audio_output));
	CHECK(!actual.wifi_enabled && !actual.bluetooth_enabled &&
	      !actual.bluetooth_receive_disabled);
}

#define EXPECT_SETTINGS(screen, lock, level, input, soundfont, volume, alarm, \
			output)                                               \
	((struct expected_settings){ screen, lock, level, input, soundfont,   \
				     volume, alarm, output })
#define SETTINGS_DEFAULT(lock, level) \
	EXPECT_SETTINGS(30, lock, level, "en", "default", -1, -1, "AUTO")

static void expect_number(const char *path, int expected)
{
	FILE *file = fopen(path, "r");
	int value;
	char trailing;

	CHECK(file);
	CHECK(fscanf(file, "%d", &value) == 1);
	CHECK(value == expected);
	CHECK(fscanf(file, " %c", &trailing) == EOF);
	CHECK(!ferror(file));
	CHECK(fclose(file) == 0);
}

static void test_home_retains_exit_saves(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	pid_t pid = app->pid;
	char saved[PATH_MAX];

	clear_messages(fixture, launcher);
	clear_messages(fixture, app);
	fplinux_session_home(fixture->session);
	struct fplinux_ui_session_message home =
		active_for(fixture, launcher, "");

	CHECK(home.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_HOME);
	acknowledge(fixture, launcher, &home);
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, pid);

	CHECK(process && process->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
	CHECK(!process->shown && !process->closing);
	struct fplinux_ui_session_message ignored;

	CHECK(!take_message(app, FPLINUX_UI_SESSION_CLOSE, NULL, &ignored));
	path_join(saved, fixture->home, TEST_APP);
	CHECK(access(saved, F_OK) == -1 && errno == ENOENT);
	CHECK(launch_app(fixture, launcher, TEST_APP)->pid == pid);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_APP);

	acknowledge(fixture, launcher, &active);
	process = fplinux_session_find_process(fixture->session, pid);
	CHECK(process && process->shown);
	clear_messages(fixture, launcher);
	send_type(fixture, app, FPLINUX_UI_SESSION_EXIT);
	active = active_for(fixture, launcher, "");
	CHECK(active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE);
	CHECK(!strcmp(active.selected_id, TEST_APP));
	acknowledge(fixture, launcher, &active);
	wait_message(fixture, app, FPLINUX_UI_SESSION_CLOSE, NULL);
	wait_reaped(fixture, pid);
	expect_file(saved, "saved\n");
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
}

static void set_close_decision(struct fixture *fixture, struct peer *peer,
			       enum fplinux_ui_session_close_response decision)
{
	struct command command = { .type = COMMAND_CLOSE_DECISION,
				   .message.close_response = decision };
	unsigned int sent = peer->sent;
	uint64_t deadline = real_ms() + 2000;

	send_command(peer->fd, &command);
	while (peer->sent == sent && real_ms() < deadline)
		pump(fixture, 2);
	CHECK(peer->sent > sent);
}

static void answer_close(struct fixture *fixture, struct peer *peer,
			 uint32_t serial,
			 enum fplinux_ui_session_close_response decision)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_CLOSE_REPLY,
		.serial = serial,
		.close_response = decision,
	};

	issue(fixture, peer, &message);
}

static void acknowledge_close(struct fixture *fixture, struct peer *peer,
			      uint32_t serial)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_CLOSE_ACK,
		.serial = serial,
	};

	issue(fixture, peer, &message);
}

static void return_home(struct fixture *fixture, struct peer *launcher);
static struct fplinux_ui_session_message query_tasks(struct fixture *fixture,
						     struct peer *launcher);
static const struct fplinux_ui_session_task *
task_record(const struct fplinux_ui_session_message *snapshot, const char *id);
static void task_action(struct fixture *fixture, struct peer *launcher,
			enum fplinux_ui_session_message_type type,
			const char *id, uint32_t token);
static struct fplinux_ui_session_message
clock_request(struct fixture *fixture, struct peer *peer, const char *name,
	      struct clock_request request, uint32_t serial);

static enum clock_status
clock_reply_status(const struct fplinux_ui_session_message *reply)
{
	return reply->clock_reply.kind == FPLINUX_UI_CLOCK_SNAPSHOT ?
		       reply->clock_reply.result.status :
		       reply->clock_reply.status;
}

static void test_close_cancel_and_stale_reply(struct fixture *fixture)
{
	const uint16_t initial[] = { 0xf800, 0xf800, 0x0000, 0xffff };
	const uint16_t restored[] = { 0x001f, 0x001f, 0xffff, 0x0000 };
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message ignored;

	present_scene(fixture, initial);
	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_NONE);
	send_type(fixture, app, FPLINUX_UI_SESSION_EXIT);
	struct fplinux_ui_session_message first = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);

	CHECK(first.serial);
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, app->pid);

	CHECK(process && !process->closing && process->shown);
	CHECK(process->lifecycle == FPLINUX_UI_SESSION_FOREGROUND);
	present_scene(fixture, restored);
	expect_scene(fixture, initial);
	answer_close(fixture, app, first.serial,
		     FPLINUX_UI_SESSION_CLOSE_CANCEL);
	expect_scene(fixture, initial);
	acknowledge_close(fixture, app, first.serial);
	expect_scene(fixture, restored);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	CHECK(!take_message(app, FPLINUX_UI_SESSION_CLOSE, NULL, &ignored));
	send_type(fixture, app, FPLINUX_UI_SESSION_EXIT);
	struct fplinux_ui_session_message second = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);

	CHECK(second.serial && second.serial != first.serial);
	answer_close(fixture, app, first.serial,
		     FPLINUX_UI_SESSION_CLOSE_READY);
	process = fplinux_session_find_process(fixture->session, app->pid);
	CHECK(process && !process->closing && process->shown);
	answer_close(fixture, app, second.serial,
		     FPLINUX_UI_SESSION_CLOSE_READY);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	CHECK(fixture->frame_held);
	acknowledge(fixture, launcher, &active);
	wait_message(fixture, app, FPLINUX_UI_SESSION_CLOSE, NULL);
	wait_reaped(fixture, app->pid);
}

static void test_close_ready_retains_scene_before_reply(struct fixture *fixture)
{
	const uint16_t covering[] = { 0xaaaa, 0xffff, 0xffff, 0xaaaa };
	const uint16_t application[] = { 0xf800, 0x07e0, 0x001f, 0xffff };
	const uint16_t destination[] = { 0x1111, 0x1111, 0x2222, 0x2222 };
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);

	present_scene(fixture, covering);
	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_NONE);
	send_type(fixture, app, FPLINUX_UI_SESSION_EXIT);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);

	/* Removing a covering view cannot publish the application's old frame. */
	present_scene(fixture, application);
	expect_scene(fixture, covering);
	fixture->now_ms += 1000;
	pump(fixture, 4);
	expect_scene(fixture, covering);
	answer_close(fixture, app, prepare.serial,
		     FPLINUX_UI_SESSION_CLOSE_READY);
	expect_scene(fixture, covering);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	present_scene(fixture, destination);
	expect_scene(fixture, covering);
	acknowledge(fixture, launcher, &active);
	expect_scene(fixture, destination);
	wait_message(fixture, app, FPLINUX_UI_SESSION_CLOSE, NULL);
	wait_reaped(fixture, app->pid);
}

static void
test_close_wait_needs_decision_and_system_frames(struct fixture *fixture)
{
	const uint16_t initial[] = { 0xaaaa, 0xffff, 0xffff, 0xaaaa };
	const uint16_t decision[] = { 0x0000, 0xffe0, 0xffe0, 0x0000 };
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message legends = {
		.type = FPLINUX_UI_SESSION_SOFTKEYS,
		.left = "Leave",
		.right = "Stay",
	};

	present_scene(fixture, initial);
	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_NONE);
	send_type(fixture, app, FPLINUX_UI_SESSION_EXIT);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);

	answer_close(fixture, app, prepare.serial,
		     FPLINUX_UI_SESSION_CLOSE_WAIT);
	issue(fixture, app, &legends);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_APP);

	present_scene(fixture, decision);
	expect_scene(fixture, initial);
	acknowledge_close(fixture, app, prepare.serial + 1);
	expect_scene(fixture, initial);
	acknowledge_close(fixture, app, prepare.serial);
	expect_scene(fixture, initial);
	acknowledge(fixture, launcher, &active);
	expect_scene(fixture, decision);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
}

static void
test_close_wait_survives_home_and_repeated_close(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message ignored;

	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_WAIT);
	send_type(fixture, app, FPLINUX_UI_SESSION_EXIT);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
	pump(fixture, 10);
	fixture->now_ms += 4000;
	pump(fixture, 10);
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, app->pid);

	CHECK(process && !process->closing && process->shown);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	CHECK(!take_message(app, FPLINUX_UI_SESSION_CLOSE, NULL, &ignored));
	acknowledge_close(fixture, app, prepare.serial);
	return_home(fixture, launcher);
	struct fplinux_ui_session_message tasks =
		query_tasks(fixture, launcher);
	uint32_t token = task_record(&tasks, TEST_APP)->token;

	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK, TEST_APP,
		    token);
	struct fplinux_ui_session_message repeated = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_APP);

	CHECK(repeated.serial == prepare.serial);
	acknowledge(fixture, launcher, &active);
	acknowledge_close(fixture, app, prepare.serial);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	CHECK(!fplinux_session_find_process(fixture->session, app->pid)
		       ->closing);
	CHECK(!take_message(app, FPLINUX_UI_SESSION_CLOSE, NULL, &ignored));
	CHECK(fixture->peer_count == 2);
}

static void test_close_unanswered_has_bounded_timeout(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);

	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_NONE);
	send_type(fixture, app, FPLINUX_UI_SESSION_EXIT);
	wait_message(fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
	fixture->now_ms += 2999;
	pump(fixture, 4);
	CHECK(!fplinux_session_find_process(fixture->session, app->pid)
		       ->closing);
	++fixture->now_ms;
	pump(fixture, 4);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	acknowledge(fixture, launcher, &active);
	wait_message(fixture, app, FPLINUX_UI_SESSION_CLOSE, NULL);
	wait_reaped(fixture, app->pid);
}

static void
test_delayed_close_wait_after_home_stays_hidden(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);

	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_NONE);
	send_type(fixture, app, FPLINUX_UI_SESSION_EXIT);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);

	return_home(fixture, launcher);
	answer_close(fixture, app, prepare.serial,
		     FPLINUX_UI_SESSION_CLOSE_WAIT);
	pump(fixture, 10);
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, app->pid);

	CHECK(process && !process->closing && !process->shown);
	CHECK(process->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
	CHECK(!fixture->frame_held);
}

static void
test_shutdown_saves_and_bounds_unresponsive_peers(struct fixture *fixture)
{
	const char *editor_id = "org.example.editor";
	struct peer *launcher = start_launcher(fixture);
	struct peer *parked = show_app(fixture, launcher, TEST_APP);
	struct peer *stubborn = show_app(fixture, launcher, TEST_SETTINGS);
	struct command hold = { .type = COMMAND_HOLD_CLOSE };
	char parked_saved[PATH_MAX], foreground_saved[PATH_MAX];
	unsigned int sent = stubborn->sent;
	uint64_t deadline = real_ms() + 2000;

	send_command(stubborn->fd, &hold);
	while (stubborn->sent == sent && real_ms() < deadline)
		pump(fixture, 2);
	CHECK(stubborn->sent > sent);
	add_entry(fixture, editor_id, "integrated");
	struct peer *foreground = show_app(fixture, launcher, editor_id);
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, parked->pid);

	CHECK(process && process->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
	CHECK(!process->shown && !process->closing);
	CHECK(fplinux_session_focused_pid(fixture->session) == foreground->pid);
	path_join(parked_saved, fixture->home, TEST_APP);
	path_join(foreground_saved, fixture->home, editor_id);
	CHECK(access(parked_saved, F_OK) == -1 && errno == ENOENT);
	CHECK(access(foreground_saved, F_OK) == -1 && errno == ENOENT);
	uint64_t injected_time = fixture->now_ms;
	uint64_t started = real_ms();

	fixture->tearing_down = true;
	fplinux_session_destroy(fixture->session);
	fixture->session = NULL;
	uint64_t elapsed_ms = real_ms() - started;

	expect_file(parked_saved, "saved\n");
	expect_file(foreground_saved, "saved\n");
	CHECK(elapsed_ms >= 900 && elapsed_ms < 2500);
	CHECK(fixture->now_ms == injected_time);
	CHECK(!fixture->teardown_callbacks);
	for (size_t i = 0; i < fixture->peer_count; ++i) {
		errno = 0;
		CHECK(waitpid(fixture->peers[i].pid, NULL, WNOHANG) == -1 &&
		      errno == ECHILD);
	}
}

static struct fplinux_ui_session_message latest_tasks(struct fixture *fixture,
						      struct peer *launcher)
{
	struct fplinux_ui_session_message snapshot =
		wait_message(fixture, launcher, FPLINUX_UI_SESSION_TASKS, NULL);
	struct fplinux_ui_session_message next;

	while (take_message(launcher, FPLINUX_UI_SESSION_TASKS, NULL, &next))
		snapshot = next;
	CHECK(snapshot.has_tasks);
	return snapshot;
}

static struct fplinux_ui_session_message query_tasks(struct fixture *fixture,
						     struct peer *launcher)
{
	clear_messages(fixture, launcher);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_TASKS);
	return latest_tasks(fixture, launcher);
}

static struct fplinux_ui_session_message
wait_task_count(struct fixture *fixture, struct peer *launcher,
		unsigned int expected_count)
{
	struct fplinux_ui_session_message snapshot;
	uint64_t deadline = real_ms() + 2000;

	do {
		while (take_message(launcher, FPLINUX_UI_SESSION_TASKS, NULL,
				    &snapshot)) {
			CHECK(snapshot.has_tasks);
			if (snapshot.task_count == expected_count)
				return snapshot;
		}
		pump(fixture, 2);
	} while (real_ms() < deadline);
	CHECK(false);
	return (struct fplinux_ui_session_message){ 0 };
}

static const struct fplinux_ui_session_task *
task_record(const struct fplinux_ui_session_message *snapshot, const char *id)
{
	for (unsigned int i = 0; i < snapshot->task_count; ++i)
		if (!strcmp(snapshot->tasks[i].app_id, id))
			return &snapshot->tasks[i];
	CHECK(false);
	return NULL;
}

static void task_action(struct fixture *fixture, struct peer *launcher,
			enum fplinux_ui_session_message_type type,
			const char *id, uint32_t token)
{
	struct fplinux_ui_session_message message = {
		.type = type,
		.token = token,
	};

	strcpy(message.app_id, id);
	issue(fixture, launcher, &message);
}

static void return_home(struct fixture *fixture, struct peer *launcher)
{
	fplinux_session_home(fixture->session);
	struct fplinux_ui_session_message home =
		active_for(fixture, launcher, "");

	acknowledge(fixture, launcher, &home);
}

static bool phone_gesture(struct fixture *fixture, unsigned int code)
{
	bool press = fplinux_session_key(fixture->session, code, true,
					 fixture->now_ms);
	bool release = fplinux_session_key(fixture->session, code, false,
					   fixture->now_ms + 1);
	pump(fixture, 10);

	return press && release;
}

static void test_background_mode_applies_on_resume(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message mode = {
		.type = FPLINUX_UI_SESSION_MODE,
		.mode = FPLINUX_UI_SESSION_FULLSCREEN,
	};
	const struct fplinux_session_process *process;
	struct fplinux_ui_session_message active;

	return_home(fixture, launcher);
	clear_messages(fixture, launcher);
	issue(fixture, app, &mode);
	process = fplinux_session_find_process(fixture->session, app->pid);
	CHECK(process && !process->shown && !process->closing);
	CHECK(process->configured_mode == FPLINUX_UI_SESSION_INTEGRATED);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
	CHECK(launch_app(fixture, launcher, TEST_APP) == app);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	CHECK(process->configured_mode == FPLINUX_UI_SESSION_FULLSCREEN);
	CHECK(process->mode == FPLINUX_UI_SESSION_INTEGRATED);
	fplinux_session_surface_committed(fixture->session, app->pid,
					  fixture->width, fixture->height);
	CHECK(process->mode == FPLINUX_UI_SESSION_FULLSCREEN);
	CHECK(process->shown && !app->disconnected);

	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);

	clear_messages(fixture, launcher);
	mode.mode = FPLINUX_UI_SESSION_INTEGRATED;
	issue(fixture, app, &mode);
	CHECK(process->configured_mode == FPLINUX_UI_SESSION_FULLSCREEN);
	CHECK(fplinux_session_focused_pid(fixture->session) == settings->pid);
	CHECK(launch_app(fixture, launcher, TEST_APP) == app);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	CHECK(process->configured_mode == FPLINUX_UI_SESSION_INTEGRATED);
	CHECK(process->mode == FPLINUX_UI_SESSION_FULLSCREEN);
	int x, y, width, height;

	fplinux_session_surface_box(fixture->session,
				    FPLINUX_UI_SESSION_INTEGRATED, &x, &y,
				    &width, &height);
	fplinux_session_surface_committed(fixture->session, app->pid, width,
					  height);
	CHECK(process->mode == FPLINUX_UI_SESSION_INTEGRATED);
	CHECK(process->shown && !app->disconnected);
}

static void hold_activation(struct fixture *fixture, struct peer *peer)
{
	struct command command = {
		.type = COMMAND_HOLD_ACTIVATION,
		.message.enabled = true,
	};
	unsigned int sent = peer->sent;
	uint64_t deadline = real_ms() + 2000;

	send_command(peer->fd, &command);
	while (peer->sent == sent && real_ms() < deadline)
		pump(fixture, 2);
	CHECK(peer->sent > sent);
}

static void acknowledge_activation(struct fixture *fixture, struct peer *app,
				   uint32_t serial)
{
	struct fplinux_ui_session_message ack = {
		.type = FPLINUX_UI_SESSION_ACTIVATION_ACK,
		.serial = serial,
	};

	issue(fixture, app, &ack);
}

static void test_activation_intent_and_frame_barrier(struct fixture *fixture)
{
	const uint16_t catalogue[] = { 0x1111, 0x2222, 0x3333, 0x4444 };
	const uint16_t activated[] = { 0x07e0, 0xffff, 0xf800, 0x001f };
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message cold =
		wait_message(fixture, app, FPLINUX_UI_SESSION_ACTIVATION, NULL);
	uint32_t token =
		fplinux_session_find_process(fixture->session, app->pid)->token;
	uint32_t previous_serial = cold.serial;

	CHECK(cold.activation == FPLINUX_UI_SESSION_ACTIVATION_OPEN);
	CHECK(cold.serial != 0);
	hold_activation(fixture, app);
	for (unsigned int i = 0; i < 4; ++i) {
		bool resume = i % 2;

		return_home(fixture, launcher);
		clear_messages(fixture, launcher);
		clear_messages(fixture, app);
		/* Process age cannot select navigation or exhaust a new operation. */
		fixture->now_ms += i >= 2 ? 3600000 : 1;
		/* A user wakes the display before choosing an app after inactivity. */
		phone_gesture(fixture, FPLINUX_KEY_2);
		present_scene(fixture, catalogue);
		if (resume)
			task_action(fixture, launcher,
				    FPLINUX_UI_SESSION_ACTIVATE, TEST_APP,
				    token);
		else
			CHECK(launch_app(fixture, launcher, TEST_APP) == app);
		struct fplinux_ui_session_message activation = wait_message(
			fixture, app, FPLINUX_UI_SESSION_ACTIVATION, NULL);
		struct fplinux_ui_session_message other_ack = {
			.type = FPLINUX_UI_SESSION_REDRAW_ACK,
			.serial = activation.serial,
		};
		int x, y, width, height;

		CHECK(activation.activation ==
		      (resume ? FPLINUX_UI_SESSION_ACTIVATION_RESUME :
				FPLINUX_UI_SESSION_ACTIVATION_OPEN));
		CHECK(activation.serial &&
		      activation.serial != previous_serial);
		previous_serial = activation.serial;
		CHECK(fplinux_session_find_process(fixture->session, app->pid)
			      ->token == token);
		fplinux_session_surface_box(fixture->session,
					    FPLINUX_UI_SESSION_INTEGRATED, &x,
					    &y, &width, &height);
		fplinux_session_surface_committed(fixture->session, app->pid,
						  width, height);
		present_scene(fixture, activated);
		issue(fixture, app, &other_ack);
		other_ack.type = FPLINUX_UI_SESSION_CLOSE_ACK;
		issue(fixture, app, &other_ack);
		acknowledge_activation(fixture, app, activation.serial + 1);
		/* The launcher's fallback may expire, but the app still owes ACK. */
		fixture->now_ms += 600;
		pump(fixture, 5);
		expect_scene(fixture, catalogue);
		CHECK(!fplinux_session_find_process(fixture->session, app->pid)
			       ->shown);
		CHECK(!fplinux_session_focused_pid(fixture->session));
		acknowledge_activation(fixture, app, activation.serial);
		struct fplinux_ui_session_message active =
			active_for(fixture, launcher, TEST_APP);

		acknowledge(fixture, launcher, &active);
		expect_scene(fixture, activated);
		CHECK(fplinux_session_focused_pid(fixture->session) ==
		      app->pid);
	}
}

static void test_resume_ended_task_during_handoff(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);
	uint32_t token = task_record(&snapshot, TEST_APP)->token;
	struct command crash = { .type = COMMAND_CRASH };

	task_action(fixture, launcher, FPLINUX_UI_SESSION_ACTIVATE, TEST_APP,
		    token);
	CHECK(fplinux_session_find_process(fixture->session, settings->pid)
		      ->shown);
	send_command(app->fd, &crash);
	wait_reaped(fixture, app->pid);
	struct fplinux_ui_session_message active;

	/* Reaping publishes a newer view, whose serial owns the leaving handoff. */
	do {
		active = active_for(fixture, launcher, "");
	} while (strcmp(active.reason, "app-crashed"));

	acknowledge(fixture, launcher, &active);
	struct fplinux_ui_session_message error =
		wait_message(fixture, launcher, FPLINUX_UI_SESSION_ERROR, NULL);

	CHECK(!strcmp(error.reason, "task-unavailable"));
	snapshot = query_tasks(fixture, launcher);
	CHECK(snapshot.task_count == 1);
	CHECK(!strcmp(snapshot.tasks[0].app_id, TEST_SETTINGS));
	CHECK(fixture->peer_count == 3);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
}

static void test_retained_activation_cancel(struct fixture *fixture,
					    const char *operation)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	uint32_t token =
		fplinux_session_find_process(fixture->session, app->pid)->token;

	return_home(fixture, launcher);
	clear_messages(fixture, app);
	hold_activation(fixture, app);
	CHECK(launch_app(fixture, launcher, TEST_APP) == app);
	struct fplinux_ui_session_message activation =
		wait_message(fixture, app, FPLINUX_UI_SESSION_ACTIVATION, NULL);

	if (!strcmp(operation, "home")) {
		send_type(fixture, launcher, FPLINUX_UI_SESSION_HOME);
	} else if (!strcmp(operation, "timeout")) {
		fixture->now_ms += 9999;
		pump(fixture, 5);
		CHECK(fplinux_session_find_process(fixture->session, app->pid)
			      ->lifecycle == FPLINUX_UI_SESSION_FOREGROUND);
		fixture->now_ms += 1;
		pump(fixture, 5);
	} else {
		send_type(fixture, launcher, FPLINUX_UI_SESSION_CANCEL);
	}
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	acknowledge(fixture, launcher, &active);
	acknowledge_activation(fixture, app, activation.serial);
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, app->pid);
	struct fplinux_ui_session_message ignored;

	CHECK(process && process->token == token && !process->closing);
	CHECK(!process->shown &&
	      process->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
	CHECK(!take_message(app, FPLINUX_UI_SESSION_CLOSE, NULL, &ignored));
	clear_messages(fixture, launcher);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_ACTIVATE, TEST_APP,
		    token);
	struct fplinux_ui_session_message next =
		wait_message(fixture, app, FPLINUX_UI_SESSION_ACTIVATION, NULL);

	CHECK(next.serial != activation.serial);
	acknowledge_activation(fixture, app, activation.serial);
	CHECK(!fplinux_session_find_process(fixture->session, app->pid)->shown);
	acknowledge_activation(fixture, app, next.serial);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
}

static void
test_close_background_wait_activates_same_instance(struct fixture *fixture)
{
	const uint16_t initial[] = { 0x1111, 0x2222, 0x3333, 0x4444 };
	const uint16_t decision[] = { 0xffff, 0x0000, 0xf800, 0x07e0 };
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct fplinux_ui_session_message tasks =
		query_tasks(fixture, launcher);
	uint32_t token = task_record(&tasks, TEST_APP)->token;

	present_scene(fixture, initial);
	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_WAIT);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK, TEST_APP,
		    token);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
	struct fplinux_ui_session_message parked =
		active_for(fixture, launcher, "");

	acknowledge(fixture, launcher, &parked);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_APP);

	acknowledge(fixture, launcher, &active);
	/* Becoming visible is allowed before the decision's frame acknowledgment. */
	struct fplinux_ui_session_message visibility;

	do {
		visibility = wait_message(fixture, app,
					  FPLINUX_UI_SESSION_VISIBILITY, NULL);
	} while (!visibility.visible);
	present_scene(fixture, decision);
	expect_scene(fixture, initial);
	acknowledge_close(fixture, settings, prepare.serial);
	expect_scene(fixture, initial);
	acknowledge_close(fixture, app, prepare.serial + 1);
	expect_scene(fixture, initial);
	acknowledge_close(fixture, app, prepare.serial);
	expect_scene(fixture, decision);
	CHECK(active.token == token);
	CHECK(fixture->peer_count == 3);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	CHECK(fplinux_session_find_process(fixture->session, settings->pid)
		      ->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
	answer_close(fixture, app, prepare.serial,
		     FPLINUX_UI_SESSION_CLOSE_CANCEL);
	CHECK(!fplinux_session_find_process(fixture->session, app->pid)
		       ->closing);
}

static void test_task_controls(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);

	CHECK(!snapshot.task_count);
	struct peer *app = show_app(fixture, launcher, TEST_APP);

	snapshot = query_tasks(fixture, launcher);
	CHECK(snapshot.task_count == 1);
	const struct fplinux_ui_session_task *task =
		task_record(&snapshot, TEST_APP);
	uint32_t token = task->token;

	CHECK(token && !strcmp(task->title, TEST_APP));
	CHECK(task->lifecycle == FPLINUX_UI_SESSION_FOREGROUND);
	clear_messages(fixture, launcher);
	return_home(fixture, launcher);
	snapshot = latest_tasks(fixture, launcher);
	task = task_record(&snapshot, TEST_APP);
	CHECK(task->token == token &&
	      task->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_ACTIVATE, TEST_APP,
		    token);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_APP);

	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	CHECK(fixture->peer_count == 2);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct fplinux_ui_session_message title = {
		.type = FPLINUX_UI_SESSION_TITLE,
		.title = "Retained note",
	};

	clear_messages(fixture, launcher);
	issue(fixture, app, &title);
	snapshot = latest_tasks(fixture, launcher);
	CHECK(snapshot.task_count == 2);
	task = task_record(&snapshot, TEST_APP);
	CHECK(!strcmp(task->title, "Retained note") && task->token == token);
	CHECK(task->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
	uint32_t settings_token = task_record(&snapshot, TEST_SETTINGS)->token;

	CHECK(settings_token && settings_token != token);
	clear_messages(fixture, launcher);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK, TEST_APP,
		    token);
	wait_message(fixture, app, FPLINUX_UI_SESSION_CLOSE, NULL);
	wait_reaped(fixture, app->pid);
	snapshot = wait_task_count(fixture, launcher, 1);
	CHECK(snapshot.task_count == 1);
	CHECK(!strcmp(snapshot.tasks[0].app_id, TEST_SETTINGS));
	CHECK(fplinux_session_focused_pid(fixture->session) == settings->pid);
	char saved[PATH_MAX];

	path_join(saved, fixture->home, TEST_APP);
	expect_file(saved, "saved\n");
	/* Closing during the Home handoff must override pending retention. */
	fplinux_session_home(fixture->session);
	active_for(fixture, launcher, "");
	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK,
		    TEST_SETTINGS, settings_token);
	wait_message(fixture, settings, FPLINUX_UI_SESSION_CLOSE, NULL);
	wait_reaped(fixture, settings->pid);
	snapshot = query_tasks(fixture, launcher);
	CHECK(!snapshot.task_count);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
}

static void test_task_localized_title(struct fixture *fixture)
{
	char path[PATH_MAX];
	FILE *file;

	path_join(path, fixture->applications, TEST_APP ".desktop");
	file = fopen(path, "a");
	CHECK(file);
	CHECK(fputs("Name=Notes\nName[ru]=Заметки\n", file) >= 0);
	CHECK(fclose(file) == 0);
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);

	CHECK(!strcmp(task_record(&snapshot, TEST_APP)->title, "Заметки"));
	struct fplinux_ui_session_message title = {
		.type = FPLINUX_UI_SESSION_TITLE,
		.title = "Черновик",
	};

	issue(fixture, app, &title);
	snapshot = query_tasks(fixture, launcher);
	CHECK(!strcmp(task_record(&snapshot, TEST_APP)->title, "Черновик"));
	return_home(fixture, launcher);
	snapshot = query_tasks(fixture, launcher);
	CHECK(!strcmp(task_record(&snapshot, TEST_APP)->title, "Черновик"));
}

static void test_task_stale_and_locked(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);
	uint32_t old_token = task_record(&snapshot, TEST_APP)->token;
	struct command crash = { .type = COMMAND_CRASH };
	pid_t old_pid = app->pid;

	return_home(fixture, launcher);
	clear_messages(fixture, launcher);
	send_command(app->fd, &crash);
	wait_reaped(fixture, old_pid);
	snapshot = wait_task_count(fixture, launcher, 0);
	CHECK(!snapshot.task_count);
	app = show_app(fixture, launcher, TEST_APP);
	CHECK(app->pid != old_pid);
	snapshot = query_tasks(fixture, launcher);
	uint32_t new_token = task_record(&snapshot, TEST_APP)->token;

	CHECK(new_token && new_token != old_token);
	return_home(fixture, launcher);
	const enum fplinux_ui_session_message_type actions[] = {
		FPLINUX_UI_SESSION_CLOSE_TASK,
		FPLINUX_UI_SESSION_ACTIVATE,
	};

	for (size_t i = 0; i < sizeof(actions) / sizeof(actions[0]); ++i) {
		clear_messages(fixture, launcher);
		task_action(fixture, launcher, actions[i], TEST_APP, old_token);
		struct fplinux_ui_session_message error = wait_message(
			fixture, launcher, FPLINUX_UI_SESSION_ERROR, NULL);

		CHECK(!strcmp(error.reason, "task-unavailable"));
		snapshot = latest_tasks(fixture, launcher);
		CHECK(task_record(&snapshot, TEST_APP)->token == new_token);
		const struct fplinux_session_process *process =
			fplinux_session_find_process(fixture->session,
						     app->pid);

		CHECK(process && !process->closing &&
		      process->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
		CHECK(fplinux_session_focused_pid(fixture->session) ==
		      launcher->pid);
	}
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct fplinux_ui_session_message setting = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.setting = { .kind = FPLINUX_UI_SETTING_AUTO_LOCK,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.seconds = 0 },
	};

	issue(fixture, settings, &setting);
	wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
		     FPLINUX_UI_SETTING_AUTO_LOCK);
	return_home(fixture, launcher);
	fixture->now_ms += 30000;
	pump(fixture, 4);
	CHECK(fplinux_session_is_locked(fixture->session));
	for (size_t i = 0; i < sizeof(actions) / sizeof(actions[0]); ++i) {
		clear_messages(fixture, launcher);
		task_action(fixture, launcher, actions[i], TEST_APP, new_token);
		struct fplinux_ui_session_message error = wait_message(
			fixture, launcher, FPLINUX_UI_SESSION_ERROR, NULL);

		CHECK(!strcmp(error.reason, "task-unavailable"));
		const struct fplinux_session_process *process =
			fplinux_session_find_process(fixture->session,
						     app->pid);

		CHECK(process && !process->closing &&
		      process->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
	}
	/* A regular authenticated application cannot query the task registry. */
	struct command query = {
		.type = COMMAND_SEND,
		.message.type = FPLINUX_UI_SESSION_TASKS,
	};

	send_command(app->fd, &query);
	wait_reaped(fixture, app->pid);
	CHECK(!take_message(app, FPLINUX_UI_SESSION_TASKS, NULL, &snapshot));
	CHECK(fplinux_session_find_process(fixture->session, launcher->pid));
	CHECK(fplinux_session_find_process(fixture->session, settings->pid));
}

static void test_first_buffer_handoff(struct fixture *fixture, bool ready_first)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = launch_app(fixture, launcher, TEST_APP);
	CHECK(fixture->frame_held);
	struct fplinux_ui_session_message config =
		authenticate(fixture, app, NULL);
	int x, y, width, height;

	fplinux_session_surface_box(fixture->session, config.mode, &x, &y,
				    &width, &height);

	if (ready_first) {
		send_type(fixture, app, FPLINUX_UI_SESSION_READY);
		fplinux_session_frame(fixture->session, app->pid);
		CHECK(!fplinux_session_find_process(fixture->session, app->pid)
			       ->shown);
	}
	fplinux_session_surface_committed(fixture->session, app->pid, width,
					  height);
	if (!ready_first) {
		struct fplinux_ui_session_message message;

		fplinux_session_frame(fixture->session, app->pid);
		pump(fixture, 10);
		CHECK(!fplinux_session_find_process(fixture->session, app->pid)
			       ->shown);
		while (take_message(launcher, FPLINUX_UI_SESSION_ACTIVE, NULL,
				    &message))
			CHECK(!message.active_id[0]);
		send_type(fixture, app, FPLINUX_UI_SESSION_READY);
	}
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_APP);

	CHECK(!fplinux_session_find_process(fixture->session, app->pid)->shown);
	struct fplinux_ui_session_message ack = {
		.type = FPLINUX_UI_SESSION_ACTIVE_ACK,
		.serial = active.serial - 1,
	};

	issue(fixture, launcher, &ack);
	CHECK(!fplinux_session_find_process(fixture->session, app->pid)->shown);
	acknowledge(fixture, launcher, &active);
	CHECK(!fixture->frame_held);
	CHECK(fplinux_session_find_process(fixture->session, app->pid)->shown);
	clear_messages(fixture, launcher);
	fplinux_session_home(fixture->session);
	active_for(fixture, launcher, "");
	CHECK(fixture->frame_held);
	CHECK(fplinux_session_find_process(fixture->session, app->pid)->shown);
	fixture->now_ms += 499;
	pump(fixture, 4);
	CHECK(fplinux_session_find_process(fixture->session, app->pid)->shown);
	fixture->now_ms += 1;
	pump(fixture, 4);
	CHECK(!fplinux_session_find_process(fixture->session, app->pid)->shown);
}

static void test_peer_authentication(struct fixture *fixture)
{
	struct peer *launcher = wait_peer(fixture, TEST_LAUNCHER);
	struct command wrong = { .type = COMMAND_CONNECT };
	uint64_t deadline = real_ms() + 2000;

	strcpy(wrong.app_id, TEST_APP);
	send_command(launcher->fd, &wrong);
	while (!launcher->disconnected && real_ms() < deadline)
		pump(fixture, 2);
	CHECK(launcher->disconnected);
	struct fplinux_ui_session_message message;

	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_CONFIG, NULL,
			    &message));
	authenticate(fixture, launcher, NULL);
	int impostor = fplinux_ui_session_connect_at(fixture->socket_path,
						     TEST_LAUNCHER);

	CHECK(impostor >= 0);
	pump(fixture, 20);
	CHECK(fplinux_ui_session_receive(impostor, &message) == -1);
	close(impostor);
	CHECK(!fplinux_session_find_process(fixture->session, getpid()));
}

static void test_cancel_cleans_process(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = launch_app(fixture, launcher, TEST_APP);
	struct fplinux_session_launch progress;
	struct command hold = { .type = COMMAND_HOLD_CLOSE };
	unsigned int sent;
	uint64_t deadline;

	authenticate(fixture, app, NULL);
	sent = app->sent;
	deadline = real_ms() + 2000;
	send_command(app->fd, &hold);
	while (app->sent == sent && real_ms() < deadline)
		pump(fixture, 2);
	CHECK(app->sent > sent);
	fplinux_session_get_launch(fixture->session, &progress);
	CHECK(progress.active && !progress.shown && progress.generation != 0);
	fixture->now_ms += 199;
	pump(fixture, 4);
	fplinux_session_get_launch(fixture->session, &progress);
	CHECK(progress.active && !progress.shown);
	fixture->now_ms += 1;
	pump(fixture, 4);
	fplinux_session_get_launch(fixture->session, &progress);
	CHECK(progress.active && progress.shown);
	clear_messages(fixture, launcher);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_CANCEL);
	wait_message(fixture, app, FPLINUX_UI_SESSION_CLOSE, NULL);
	fplinux_session_get_launch(fixture->session, &progress);
	CHECK(!progress.active && !progress.shown);
	fixture->now_ms += 500;
	pump(fixture, 4);
	CHECK(fplinux_session_find_process(fixture->session, app->pid));
	fixture->now_ms += 500;
	pump(fixture, 4);
	wait_reaped(fixture, app->pid);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	CHECK(active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE);
	CHECK(!strcmp(active.reason, ""));
}

static void test_red_home_retains_task(struct fixture *fixture, bool fullscreen)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app;
	struct fplinux_ui_session_message ignored;
	pid_t pid;

	if (fullscreen) {
		add_entry(fixture, TEST_APP, "fullscreen");
		app = launch_app(fixture, launcher, TEST_APP);
		struct fplinux_ui_session_message config =
			authenticate(fixture, app, NULL);

		commit_app(fixture, app, &config);
		wait_reaped(fixture, launcher->pid);
	} else {
		app = show_app(fixture, launcher, TEST_APP);
	}
	pid = app->pid;
	clear_messages(fixture, app);
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_POWER));
	if (fullscreen) {
		launcher = wait_peer(fixture, TEST_LAUNCHER);
		authenticate(fixture, launcher, NULL);
		send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
		fplinux_session_surface_committed(fixture->session,
						  launcher->pid, fixture->width,
						  fixture->height);
		fplinux_session_frame(fixture->session, launcher->pid);
	}
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	CHECK(active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_HOME);
	acknowledge(fixture, launcher, &active);
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, pid);

	CHECK(process && !process->closing && !process->shown);
	CHECK(process->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
	CHECK(!take_message(app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL,
			    &ignored));
	CHECK(!take_message(app, FPLINUX_UI_SESSION_CLOSE, NULL, &ignored));
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
}

static void
select_launcher_view(struct fixture *fixture, struct peer *launcher,
		     enum fplinux_ui_launcher_view view,
		     enum fplinux_ui_launcher_catalogue presentation)
{
	struct fplinux_ui_session_message select = {
		.type = FPLINUX_UI_SESSION_SELECT,
		.launcher_view = view,
		.launcher_catalogue = presentation,
		.selected_id = TEST_APP,
	};

	issue(fixture, launcher, &select);
}

static void set_tasks_view(struct fixture *fixture, struct peer *launcher,
			   bool opened)
{
	struct fplinux_ui_session_message select = {
		.type = FPLINUX_UI_SESSION_SELECT,
		.launcher_view = FPLINUX_UI_LAUNCHER_VIEW_TASKS,
		.enabled = opened,
	};

	issue(fixture, launcher, &select);
}

static void test_task_close_ready_keeps_tasks(struct fixture *fixture)
{
	struct fplinux_ui_session_message title = {
		.type = FPLINUX_UI_SESSION_TITLE,
		.title = "Tasks after closing one app",
	};
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct peer *other = show_app(fixture, launcher, TEST_SETTINGS);

	return_home(fixture, launcher);
	set_tasks_view(fixture, launcher, true);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);
	uint32_t token = task_record(&snapshot, TEST_APP)->token;

	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK, TEST_APP,
		    token);
	wait_reaped(fixture, app->pid);
	snapshot = query_tasks(fixture, launcher);
	CHECK(snapshot.task_count == 1);
	CHECK(task_record(&snapshot, TEST_SETTINGS)->token ==
	      fplinux_session_find_process(fixture->session, other->pid)->token);
	issue(fixture, launcher, &title);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	CHECK(!strcmp(active.title, title.title));
	CHECK(active.tasks_view &&
	      active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_HOME);
	acknowledge(fixture, launcher, &active);
	/* Red leaves Tasks for Home instead of locking an already bare Home. */
	phone_gesture(fixture, FPLINUX_KEY_POWER);
	wait_message(fixture, launcher, FPLINUX_UI_SESSION_HOME, NULL);
	CHECK(!fplinux_session_is_locked(fixture->session));
}

static void test_task_close_wait_returns_tasks(struct fixture *fixture,
					       bool repeated)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);

	return_home(fixture, launcher);
	set_tasks_view(fixture, launcher, true);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);
	uint32_t token = task_record(&snapshot, TEST_APP)->token;

	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_WAIT);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK, TEST_APP,
		    token);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_APP);

	CHECK(!active.tasks_view);
	acknowledge(fixture, launcher, &active);
	acknowledge_close(fixture, app, prepare.serial);
	if (repeated) {
		return_home(fixture, launcher);
		set_tasks_view(fixture, launcher, true);
		task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK,
			    TEST_APP, token);
		struct fplinux_ui_session_message next = wait_message(
			fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);

		CHECK(next.serial == prepare.serial);
		active = active_for(fixture, launcher, TEST_APP);
		acknowledge(fixture, launcher, &active);
		acknowledge_close(fixture, app, prepare.serial);
	}
	clear_messages(fixture, launcher);
	answer_close(fixture, app, prepare.serial,
		     FPLINUX_UI_SESSION_CLOSE_READY);
	active = active_for(fixture, launcher, "");
	CHECK(active.tasks_view);
	CHECK(active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_HOME);
	acknowledge(fixture, launcher, &active);
	wait_reaped(fixture, app->pid);
	snapshot = query_tasks(fixture, launcher);
	CHECK(snapshot.task_count == 0);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
}

static void test_task_close_cancel_keeps_ordinary_exit(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);

	return_home(fixture, launcher);
	set_tasks_view(fixture, launcher, true);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);

	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_WAIT);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK, TEST_APP,
		    task_record(&snapshot, TEST_APP)->token);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_APP);

	acknowledge(fixture, launcher, &active);
	acknowledge_close(fixture, app, prepare.serial);
	answer_close(fixture, app, prepare.serial,
		     FPLINUX_UI_SESSION_CLOSE_CANCEL);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_READY);
	clear_messages(fixture, launcher);
	send_type(fixture, app, FPLINUX_UI_SESSION_EXIT);
	active = active_for(fixture, launcher, "");
	CHECK(!active.tasks_view);
	CHECK(active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE);
	acknowledge(fixture, launcher, &active);
	wait_reaped(fixture, app->pid);
}

static void test_task_close_home_supersedes_return(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);

	return_home(fixture, launcher);
	set_tasks_view(fixture, launcher, true);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);

	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_WAIT);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK, TEST_APP,
		    task_record(&snapshot, TEST_APP)->token);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_APP);

	acknowledge(fixture, launcher, &active);
	acknowledge_close(fixture, app, prepare.serial);
	send_type(fixture, app, FPLINUX_UI_SESSION_HOME);
	active = active_for(fixture, launcher, "");
	CHECK(!active.tasks_view);
	/* Complete the pending close before Home's replacement frame arrives. */
	clear_messages(fixture, launcher);
	answer_close(fixture, app, prepare.serial,
		     FPLINUX_UI_SESSION_CLOSE_READY);
	acknowledge(fixture, launcher, &active);
	wait_reaped(fixture, app->pid);
	/* A bare Home locks; returning to Tasks or the catalogue would not. */
	phone_gesture(fixture, FPLINUX_KEY_POWER);
	CHECK(fplinux_session_is_locked(fixture->session));
}

static void test_task_close_fullscreen_restores_tasks(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);

	add_entry(fixture, TEST_APP, "fullscreen");
	struct peer *app = launch_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message config =
		authenticate(fixture, app, NULL);

	commit_app(fixture, app, &config);
	wait_reaped(fixture, launcher->pid);
	phone_gesture(fixture, FPLINUX_KEY_POWER);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	fplinux_session_surface_committed(fixture->session, launcher->pid,
					  fixture->width, fixture->height);
	fplinux_session_frame(fixture->session, launcher->pid);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	acknowledge(fixture, launcher, &active);
	set_tasks_view(fixture, launcher, true);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);

	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_WAIT);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK, TEST_APP,
		    task_record(&snapshot, TEST_APP)->token);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);

	wait_reaped(fixture, launcher->pid);
	acknowledge_close(fixture, app, prepare.serial);
	answer_close(fixture, app, prepare.serial,
		     FPLINUX_UI_SESSION_CLOSE_READY);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	fplinux_session_surface_committed(fixture->session, launcher->pid,
					  fixture->width, fixture->height);
	fplinux_session_frame(fixture->session, launcher->pid);
	active = active_for(fixture, launcher, "");
	CHECK(active.tasks_view &&
	      active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_HOME);
	acknowledge(fixture, launcher, &active);
	wait_reaped(fixture, app->pid);
}

static void
test_task_close_new_activation_supersedes_return(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct peer *other = show_app(fixture, launcher, TEST_SETTINGS);

	return_home(fixture, launcher);
	set_tasks_view(fixture, launcher, true);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);

	set_close_decision(fixture, app, FPLINUX_UI_SESSION_CLOSE_NONE);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK, TEST_APP,
		    task_record(&snapshot, TEST_APP)->token);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, app, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);

	task_action(fixture, launcher, FPLINUX_UI_SESSION_ACTIVATE,
		    TEST_SETTINGS,
		    task_record(&snapshot, TEST_SETTINGS)->token);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_SETTINGS);

	acknowledge(fixture, launcher, &active);
	answer_close(fixture, app, prepare.serial,
		     FPLINUX_UI_SESSION_CLOSE_READY);
	wait_reaped(fixture, app->pid);
	clear_messages(fixture, launcher);
	send_type(fixture, other, FPLINUX_UI_SESSION_EXIT);
	active = active_for(fixture, launcher, "");
	CHECK(!active.tasks_view &&
	      active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE);
	acknowledge(fixture, launcher, &active);
	wait_reaped(fixture, other->pid);
}

static void test_task_view_red_returns_home(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message title = {
		.type = FPLINUX_UI_SESSION_TITLE,
		.title = "Task snapshot",
	};

	select_launcher_view(fixture, launcher, FPLINUX_UI_LAUNCHER_VIEW_HOME,
			     FPLINUX_UI_LAUNCHER_CATALOGUE_GRID);
	set_tasks_view(fixture, launcher, true);
	/* A catalogue refresh reports its selection while Tasks stays open. */
	select_launcher_view(fixture, launcher, FPLINUX_UI_LAUNCHER_VIEW_HOME,
			     FPLINUX_UI_LAUNCHER_CATALOGUE_GRID);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);

	CHECK(snapshot.task_count == 0);
	issue(fixture, launcher, &title);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	CHECK(active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_HOME);
	CHECK(active.launcher_catalogue == FPLINUX_UI_LAUNCHER_CATALOGUE_GRID);
	CHECK(!strcmp(active.selected_id, TEST_APP));
	acknowledge(fixture, launcher, &active);
	clear_messages(fixture, launcher);
	phone_gesture(fixture, FPLINUX_KEY_POWER);
	wait_message(fixture, launcher, FPLINUX_UI_SESSION_HOME, NULL);
	CHECK(!fplinux_session_is_locked(fixture->session));
	expect_number(fixture->brightness_effective, 7);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);

	clear_messages(fixture, launcher);
	phone_gesture(fixture, FPLINUX_KEY_POWER);
	CHECK(fplinux_session_is_locked(fixture->session));
	expect_number(fixture->brightness_effective, 0);
	active = active_for(fixture, launcher, "");
	CHECK(active.locked &&
	      active.display == FPLINUX_UI_SESSION_DISPLAY_OFF);
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_HOME, NULL, &active));
}

static void test_task_view_closed_home_locks(struct fixture *fixture,
					     bool opened)
{
	struct peer *launcher = start_launcher(fixture);

	select_launcher_view(fixture, launcher, FPLINUX_UI_LAUNCHER_VIEW_HOME,
			     FPLINUX_UI_LAUNCHER_CATALOGUE_GRID);
	if (opened)
		set_tasks_view(fixture, launcher, true);
	query_tasks(fixture, launcher);
	if (opened)
		set_tasks_view(fixture, launcher, false);
	clear_messages(fixture, launcher);
	phone_gesture(fixture, FPLINUX_KEY_POWER);
	CHECK(fplinux_session_is_locked(fixture->session));
	expect_number(fixture->brightness_effective, 0);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	CHECK(active.locked &&
	      active.display == FPLINUX_UI_SESSION_DISPLAY_OFF);
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_HOME, NULL, &active));
}

static void test_task_view_restart_restores_base(struct fixture *fixture,
						 bool catalogue)
{
	enum fplinux_ui_launcher_view view =
		catalogue ? FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE :
			    FPLINUX_UI_LAUNCHER_VIEW_HOME;
	enum fplinux_ui_launcher_catalogue presentation =
		catalogue ? FPLINUX_UI_LAUNCHER_CATALOGUE_LIST :
			    FPLINUX_UI_LAUNCHER_CATALOGUE_GRID;
	struct peer *launcher = start_launcher(fixture);
	struct command crash = { .type = COMMAND_CRASH };
	struct fplinux_ui_session_message title = {
		.type = FPLINUX_UI_SESSION_TITLE,
		.title = "Task snapshot",
	};

	select_launcher_view(fixture, launcher, view, presentation);
	set_tasks_view(fixture, launcher, true);
	clear_messages(fixture, launcher);
	issue(fixture, launcher, &title);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");

	CHECK(active.launcher_view == view);
	CHECK(active.launcher_catalogue == presentation);
	CHECK(!strcmp(active.selected_id, TEST_APP));
	acknowledge(fixture, launcher, &active);
	send_command(launcher->fd, &crash);
	wait_reaped(fixture, launcher->pid);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	fplinux_session_surface_committed(fixture->session, launcher->pid,
					  fixture->width, fixture->height);
	fplinux_session_frame(fixture->session, launcher->pid);
	active = active_for(fixture, launcher, "");
	CHECK(active.launcher_view == view);
	CHECK(active.launcher_catalogue == presentation);
	CHECK(!strcmp(active.selected_id, TEST_APP));
	acknowledge(fixture, launcher, &active);
	clear_messages(fixture, launcher);
	phone_gesture(fixture, FPLINUX_KEY_POWER);
	if (catalogue) {
		wait_message(fixture, launcher, FPLINUX_UI_SESSION_HOME, NULL);
		CHECK(!fplinux_session_is_locked(fixture->session));
		expect_number(fixture->brightness_effective, 7);
		CHECK(fplinux_session_focused_pid(fixture->session) ==
		      launcher->pid);
	} else {
		CHECK(fplinux_session_is_locked(fixture->session));
		expect_number(fixture->brightness_effective, 0);
		CHECK(!take_message(launcher, FPLINUX_UI_SESSION_HOME, NULL,
				    &active));
	}
}

static void
test_task_view_close_preserves_activated_selection(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_SETTINGS);

	return_home(fixture, launcher);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);
	uint32_t token = task_record(&snapshot, TEST_SETTINGS)->token;

	select_launcher_view(fixture, launcher,
			     FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE,
			     FPLINUX_UI_LAUNCHER_CATALOGUE_LIST);
	set_tasks_view(fixture, launcher, true);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_ACTIVATE,
		    TEST_SETTINGS, token);
	set_tasks_view(fixture, launcher, false);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_SETTINGS);

	CHECK(!strcmp(active.selected_id, TEST_SETTINGS));
	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	clear_messages(fixture, launcher);
	send_type(fixture, app, FPLINUX_UI_SESSION_EXIT);
	active = active_for(fixture, launcher, "");
	CHECK(active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE);
	CHECK(active.launcher_catalogue == FPLINUX_UI_LAUNCHER_CATALOGUE_LIST);
	CHECK(!strcmp(active.selected_id, TEST_SETTINGS));
	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
}

static void send_setting(struct fixture *fixture, struct peer *peer,
			 struct fplinux_ui_setting setting)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.setting = setting,
	};

	issue(fixture, peer, &message);
}

static void query_setting(struct fixture *fixture, struct peer *peer,
			  enum fplinux_ui_setting_kind kind)
{
	send_setting(fixture, peer,
		     (struct fplinux_ui_setting){
			     .kind = kind,
			     .operation = FPLINUX_UI_SETTING_GET });
}

static void write_soundfont_header(const char *path)
{
	static const char header[] = "RIFF\004\000\000\000sfbk";
	FILE *file = fopen(path, "wb");

	CHECK(file);
	CHECK(fwrite(header, 1, sizeof(header) - 1, file) ==
	      sizeof(header) - 1);
	CHECK(fclose(file) == 0);
}

static void show_retained_app(struct fixture *fixture, struct peer *launcher,
			      struct peer *app)
{
	CHECK(launch_app(fixture, launcher, app->id) == app);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, app->id);

	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
}

static void test_midi_soundfont_changes(struct fixture *fixture)
{
	static const char *const consumers[] = {
		"org.fplinux.phoneme",
		"org.fplinux.mre",
		"org.fplinux.music",
	};
	static const char *const invalid_ids[] = { "missing", "broken",
						   "../outside" };
	struct peer *peers[3];
	char alias[PATH_MAX], selected[PATH_MAX], path[PATH_MAX];
	struct fplinux_ui_session_message reply;

	CHECK(mkdir(fixture->soundfonts, 0700) == 0);
	path_join(alias, fixture->soundfonts, "default.sf2");
	path_join(selected, fixture->soundfonts, "fm1gm.sf2");
	path_join(path, fixture->soundfonts, "timgm6mb.sf2");
	write_soundfont_header(path);
	CHECK(symlink("timgm6mb.sf2", alias) == 0);
	write_soundfont_header(selected);
	path_join(path, fixture->root, "outside.sf2");
	write_soundfont_header(path);
	path_join(path, fixture->soundfonts, "broken.sf2");
	write_file(path, "RIFF not sfbk");

	struct peer *launcher = start_launcher(fixture);

	for (size_t i = 0; i < 3; ++i) {
		add_entry(fixture, consumers[i], "integrated");
		peers[i] = show_app(fixture, launcher, consumers[i]);
		CHECK(!strcmp(peers[i]->soundfont, alias));
	}
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);

	CHECK(!settings->soundfont[0] && !launcher->soundfont[0]);
	for (size_t i = 0; i < 3; ++i) {
		struct fplinux_ui_setting setting = {
			.kind = FPLINUX_UI_SETTING_MIDI_SOUNDFONT,
			.operation = FPLINUX_UI_SETTING_SET,
		};

		strcpy(setting.value.soundfont, invalid_ids[i]);
		send_setting(fixture, settings, setting);
		reply = wait_setting(fixture, settings,
				     FPLINUX_UI_SESSION_ERROR,
				     FPLINUX_UI_SETTING_MIDI_SOUNDFONT);
		CHECK(!reply.applied && !strcmp(reply.reason, "invalid-value"));
	}
	query_setting(fixture, settings, FPLINUX_UI_SETTING_MIDI_SOUNDFONT);
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_MIDI_SOUNDFONT);
	CHECK(!strcmp(reply.setting.value.soundfont, "default"));
	expect_settings(fixture,
			SETTINGS_DEFAULT(FPLINUX_SESSION_AUTO_LOCK_OFF, 7));
	for (size_t i = 0; i < 3; ++i) {
		const struct fplinux_session_process *process =
			fplinux_session_find_process(fixture->session,
						     peers[i]->pid);

		CHECK(process && !process->closing);
	}

	const struct fplinux_ui_session_message selection = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.setting = { .kind = FPLINUX_UI_SETTING_MIDI_SOUNDFONT,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.soundfont = "fm1gm" },
	};

	issue(fixture, settings, &selection);
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_MIDI_SOUNDFONT);
	CHECK(reply.applied && !reply.serial &&
	      reply.setting.kind == FPLINUX_UI_SETTING_MIDI_SOUNDFONT &&
	      reply.setting.operation == FPLINUX_UI_SETTING_RESULT &&
	      !strcmp(reply.setting.value.soundfont, "fm1gm"));
	expect_settings(fixture,
			EXPECT_SETTINGS(30, FPLINUX_SESSION_AUTO_LOCK_OFF, 7,
					"en", "fm1gm", -1, -1, "AUTO"));
	for (size_t i = 0; i < 3; ++i) {
		wait_message(fixture, peers[i], FPLINUX_UI_SESSION_CLOSE, NULL);
		wait_reaped(fixture, peers[i]->pid);
	}
	CHECK(fplinux_session_focused_pid(fixture->session) == settings->pid);
	struct peer *music = show_app(fixture, launcher, "org.fplinux.music");

	CHECK(!strcmp(music->soundfont, selected));
	show_retained_app(fixture, launcher, settings);
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_MIDI_SOUNDFONT,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.soundfont = "fm1gm" });
	wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
		     FPLINUX_UI_SETTING_MIDI_SOUNDFONT);
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, music->pid);

	CHECK(process && !process->closing);
	CHECK(unlink(selected) == 0);
	struct peer *java = show_app(fixture, launcher, "org.fplinux.phoneme");

	CHECK(!strcmp(java->soundfont, alias));
	show_retained_app(fixture, launcher, settings);
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_MIDI_SOUNDFONT,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.soundfont = "default" });
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_MIDI_SOUNDFONT);
	CHECK(reply.applied &&
	      !strcmp(reply.setting.value.soundfont, "default"));
	for (size_t i = 0; i < 2; ++i) {
		struct peer *consumer = i ? java : music;

		wait_message(fixture, consumer, FPLINUX_UI_SESSION_CLOSE, NULL);
		wait_reaped(fixture, consumer->pid);
	}
	expect_settings(fixture,
			SETTINGS_DEFAULT(FPLINUX_SESSION_AUTO_LOCK_OFF, 7));
	struct peer *mre = show_app(fixture, launcher, "org.fplinux.mre");

	CHECK(!strcmp(mre->soundfont, alias));
}

static void test_task_titles_follow_applied_locale(struct fixture *fixture,
						   bool explicit_title,
						   bool save_failed)
{
	char path[PATH_MAX];
	char source[PATH_MAX];
	FILE *file;

	path_join(source, fixture->root, "system-language-en");
	path_join(path, fixture->languages, "en");
	CHECK(rename(source, path) == 0);
	path_join(path, fixture->applications, TEST_SETTINGS ".desktop");
	file = fopen(path, "a");
	CHECK(file);
	CHECK(fputs("Name=Settings\nName[ru]=Настройки\n", file) >= 0);
	CHECK(fclose(file) == 0);
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);
	uint32_t token = task_record(&snapshot, TEST_SETTINGS)->token;

	CHECK(!strcmp(task_record(&snapshot, TEST_SETTINGS)->title,
		      "Настройки"));
	if (explicit_title) {
		struct fplinux_ui_session_message title = {
			.type = FPLINUX_UI_SESSION_TITLE,
			.title = "Настройки",
		};

		issue(fixture, settings, &title);
	}
	/* Queries, rejected values and keypad language do not rename the task. */
	query_setting(fixture, settings, FPLINUX_UI_SETTING_LOCALE);
	struct fplinux_ui_session_message reply =
		wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_LOCALE);

	CHECK(!reply.serial && !strcmp(reply.setting.value.locale, "ru"));
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_LOCALE,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.locale = "xx" });
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_ERROR,
			     FPLINUX_UI_SETTING_LOCALE);
	CHECK(!reply.applied && !reply.serial);
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_INPUT_LOCALE,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.locale = "ru" });
	wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
		     FPLINUX_UI_SETTING_INPUT_LOCALE);
	snapshot = query_tasks(fixture, launcher);
	CHECK(!strcmp(task_record(&snapshot, TEST_SETTINGS)->title,
		      "Настройки"));
	for (unsigned int i = 0; i < 2; ++i) {
		const char *locale = i ? "ru" : "en";
		const char *title = explicit_title || i ? "Настройки" :
							  "Settings";
		pid_t old_launcher = launcher->pid;
		struct fplinux_ui_setting setting = {
			.kind = FPLINUX_UI_SETTING_LOCALE,
			.operation = FPLINUX_UI_SETTING_SET,
		};

		clear_messages(fixture, settings);
		sync_fails = save_failed;
		strcpy(setting.value.locale, locale);
		send_setting(fixture, settings, setting);
		reply = wait_setting(fixture, settings,
				     save_failed ? FPLINUX_UI_SESSION_ERROR :
						   FPLINUX_UI_SESSION_SETTING,
				     FPLINUX_UI_SETTING_LOCALE);
		sync_fails = false;
		CHECK(reply.applied && reply.serial);
		CHECK(!strcmp(reply.setting.value.locale, locale));
		if (save_failed)
			CHECK(!strcmp(reply.reason, "save-failed"));
		wait_reaped(fixture, old_launcher);
		launcher = wait_peer(fixture, TEST_LAUNCHER);
		struct fplinux_ui_session_message config =
			authenticate(fixture, launcher, NULL);

		CHECK(!strcmp(config.locale, locale));
		send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
		fplinux_session_surface_committed(fixture->session,
						  launcher->pid, fixture->width,
						  fixture->height);
		fplinux_session_frame(fixture->session, launcher->pid);
		struct fplinux_ui_session_message active =
			active_for(fixture, launcher, TEST_SETTINGS);
		struct fplinux_ui_session_message redraw = {
			.type = FPLINUX_UI_SESSION_REDRAW_ACK,
			.serial = reply.serial,
		};

		acknowledge(fixture, launcher, &active);
		issue(fixture, settings, &redraw);
		CHECK(!strcmp(active.title, title) && active.token == token);
		snapshot = query_tasks(fixture, launcher);
		CHECK(!strcmp(task_record(&snapshot, TEST_SETTINGS)->title,
			      title));
		CHECK(task_record(&snapshot, TEST_SETTINGS)->token == token);
		CHECK(fplinux_session_focused_pid(fixture->session) ==
		      settings->pid);
		struct fplinux_ui_session_message ignored;

		CHECK(!take_message(settings, FPLINUX_UI_SESSION_ACTIVATION,
				    NULL, &ignored));
	}
}

static void test_key_routing(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);

	clear_messages(fixture, app);
	CHECK(phone_gesture(fixture, FPLINUX_KEY_CALL));
	clear_messages(fixture, app);
	fixture->now_ms += 30000;
	pump(fixture, 4);
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_2));
	CHECK(phone_gesture(fixture, FPLINUX_KEY_2));
	CHECK(phone_gesture(fixture, FPLINUX_KEY_2));
	fixture->now_ms += 30000;
	pump(fixture, 4);
	CHECK(!fplinux_session_key(fixture->session, FPLINUX_KEY_2, true,
				   fixture->now_ms));
	fplinux_session_cancel_input(fixture->session);
	CHECK(phone_gesture(fixture, FPLINUX_KEY_2));
	CHECK(!fplinux_session_key(fixture->session, FPLINUX_KEY_POWER, true,
				   fixture->now_ms));
	fplinux_session_cancel_input(fixture->session);
	CHECK(!fplinux_session_key(fixture->session, FPLINUX_KEY_POWER, false,
				   fixture->now_ms + 1));
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);

	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_AUTO_LOCK,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.seconds = 0 });
	wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
		     FPLINUX_UI_SETTING_AUTO_LOCK);
	clear_messages(fixture, launcher);
	clear_messages(fixture, settings);
	fixture->now_ms += 30000;
	pump(fixture, 4);
	CHECK(fplinux_session_is_locked(fixture->session));
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_2));
	CHECK(fplinux_session_is_locked(fixture->session));
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_SOFT_LEFT));
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_STAR));
	CHECK(!fplinux_session_is_locked(fixture->session));
	CHECK(phone_gesture(fixture, FPLINUX_KEY_2));
}

static void test_input_language(struct fixture *fixture, bool save_fails)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	pid_t app_pid = app->pid;
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	pid_t launcher_pid = launcher->pid;

	clear_messages(fixture, app);
	clear_messages(fixture, launcher);
	sync_fails = save_fails;
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_INPUT_LOCALE,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.locale = "ru" });
	struct fplinux_ui_session_message reply =
		wait_setting(fixture, settings,
			     save_fails ? FPLINUX_UI_SESSION_ERROR :
					  FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_INPUT_LOCALE);

	CHECK(!strcmp(reply.setting.value.locale, "ru"));
	CHECK(!strcmp(reply.reason, save_fails ? "save-failed" : ""));
	reply = wait_setting(fixture, app, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_INPUT_LOCALE);
	CHECK(!strcmp(reply.setting.value.locale, "ru"));
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_SETTINGS);

	CHECK(!strcmp(active.locale, "en") &&
	      !strcmp(active.input_locale, "ru"));
	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_find_process(fixture->session, app_pid));
	CHECK(fplinux_session_find_process(fixture->session, launcher_pid));
	query_setting(fixture, settings, FPLINUX_UI_SETTING_LOCALE);
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_LOCALE);
	CHECK(!strcmp(reply.setting.value.locale, "en"));
	query_setting(fixture, settings, FPLINUX_UI_SETTING_INPUT_LOCALE);
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_INPUT_LOCALE);
	CHECK(!strcmp(reply.setting.value.locale, "ru"));
	expect_settings(fixture,
			EXPECT_SETTINGS(30, FPLINUX_SESSION_AUTO_LOCK_OFF, 7,
					save_fails ? "en" : "ru", "default", -1,
					-1, "AUTO"));
	add_entry(fixture, "org.fplinux.reader", "integrated");
	struct peer *reader =
		launch_app(fixture, launcher, "org.fplinux.reader");
	struct fplinux_ui_session_message config =
		authenticate(fixture, reader, NULL);

	CHECK(!strcmp(config.locale, "en") &&
	      !strcmp(config.input_locale, "ru"));
}

static void test_settings_retries_latest_value(struct fixture *fixture,
					       bool explicit)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);

	sync_fails = true;
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_AUTO_LOCK,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.seconds = 5 });
	struct fplinux_ui_session_message reply =
		wait_setting(fixture, settings, FPLINUX_UI_SESSION_ERROR,
			     FPLINUX_UI_SETTING_AUTO_LOCK);

	CHECK(reply.applied && reply.setting.value.seconds == 5);
	CHECK(reply.storage_state == FPLINUX_STORAGE_UNPUBLISHED &&
	      reply.storage_error == EIO);
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_AUTO_LOCK,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.seconds = 30 });
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_ERROR,
			     FPLINUX_UI_SETTING_AUTO_LOCK);
	CHECK(reply.applied && reply.setting.value.seconds == 30);
	fixture->now_ms += 2000;
	pump(fixture, 4);
	sync_fails = false;
	if (explicit) {
		send_setting(fixture, settings,
			     (struct fplinux_ui_setting){
				     .kind = FPLINUX_UI_SETTING_AUTO_LOCK,
				     .operation = FPLINUX_UI_SETTING_SET,
				     .value.seconds = 30 });
		reply = wait_setting(fixture, settings,
				     FPLINUX_UI_SESSION_SETTING,
				     FPLINUX_UI_SETTING_AUTO_LOCK);
	} else {
		fixture->now_ms += 4000;
		pump(fixture, 4);
		query_setting(fixture, settings, FPLINUX_UI_SETTING_AUTO_LOCK);
		reply = wait_setting(fixture, settings,
				     FPLINUX_UI_SESSION_SETTING,
				     FPLINUX_UI_SETTING_AUTO_LOCK);
	}
	CHECK(reply.applied && reply.setting.value.seconds == 30);
	CHECK(reply.storage_state == FPLINUX_STORAGE_DURABLE &&
	      !reply.storage_error);
	expect_settings(fixture, SETTINGS_DEFAULT(30, 7));
}

static void test_brightness_restore(struct fixture *fixture, bool crash)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);

	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
			     .operation = FPLINUX_UI_SETTING_PREVIEW,
			     .value.level = 3 });
	struct fplinux_ui_session_message reply =
		wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW);

	CHECK(reply.setting.value.level == 3);
	expect_file(fixture->brightness_level, "3\n");
	expect_settings(fixture,
			SETTINGS_DEFAULT(FPLINUX_SESSION_AUTO_LOCK_OFF, 7));
	if (crash) {
		struct command command = { .type = COMMAND_CRASH };

		send_command(settings->fd, &command);
		wait_reaped(fixture, settings->pid);
	} else {
		fplinux_session_home(fixture->session);
		pump(fixture, 10);
		CHECK(fplinux_session_find_process(fixture->session,
						   settings->pid));
	}
	expect_file(fixture->brightness_level, "7\n");
}

static void set_quick_settings_view(struct fixture *fixture,
				    struct peer *launcher, bool opened)
{
	struct fplinux_ui_session_message select = {
		.type = FPLINUX_UI_SESSION_SELECT,
		.launcher_view = FPLINUX_UI_LAUNCHER_VIEW_QUICK_SETTINGS,
		.enabled = opened,
	};

	issue(fixture, launcher, &select);
}

static void expect_setting_refused(struct fixture *fixture,
				   struct peer *launcher,
				   struct fplinux_ui_setting setting)
{
	send_setting(fixture, launcher, setting);
	struct fplinux_ui_session_message reply = wait_setting(
		fixture, launcher, FPLINUX_UI_SESSION_ERROR, setting.kind);

	CHECK(!strcmp(reply.reason, "not-foreground") && !reply.applied);
}

/* Quick settings over Home previews 3 over the stored level 7. */
static void preview_in_quick_settings(struct fixture *fixture,
				      struct peer *launcher)
{
	struct fplinux_ui_session_message reply;

	select_launcher_view(fixture, launcher, FPLINUX_UI_LAUNCHER_VIEW_HOME,
			     FPLINUX_UI_LAUNCHER_CATALOGUE_GRID);
	set_quick_settings_view(fixture, launcher, true);
	query_setting(fixture, launcher, FPLINUX_UI_SETTING_BRIGHTNESS);
	reply = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_BRIGHTNESS);
	CHECK(reply.setting.value.level == 7);
	send_setting(fixture, launcher,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
			     .operation = FPLINUX_UI_SETTING_PREVIEW,
			     .value.level = 3 });
	reply = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW);
	CHECK(reply.setting.value.level == 3);
	expect_file(fixture->brightness_level, "3\n");
}

/*
 * Save keeps the previewed level; every other way out of Quick settings
 * restores the level from before the preview without saving anything.
 */
static void test_quick_settings_preview_ends(struct fixture *fixture,
					     const char *exit)
{
	struct peer *launcher = start_launcher(fixture);
	int stored_lock = FPLINUX_SESSION_AUTO_LOCK_OFF;

	if (!strcmp(exit, "lock")) {
		struct peer *settings =
			show_app(fixture, launcher, TEST_SETTINGS);

		send_setting(fixture, settings,
			     (struct fplinux_ui_setting){
				     .kind = FPLINUX_UI_SETTING_AUTO_LOCK,
				     .operation = FPLINUX_UI_SETTING_SET,
				     .value.seconds = 0 });
		wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_AUTO_LOCK);
		return_home(fixture, launcher);
		stored_lock = 0;
	}
	preview_in_quick_settings(fixture, launcher);
	if (!strcmp(exit, "save")) {
		send_setting(fixture, launcher,
			     (struct fplinux_ui_setting){
				     .kind = FPLINUX_UI_SETTING_BRIGHTNESS,
				     .operation = FPLINUX_UI_SETTING_SET,
				     .value.level = 4 });
		struct fplinux_ui_session_message reply = wait_setting(
			fixture, launcher, FPLINUX_UI_SESSION_SETTING,
			FPLINUX_UI_SETTING_BRIGHTNESS);

		CHECK(reply.setting.value.level == 4 && reply.applied &&
		      reply.storage_state == FPLINUX_STORAGE_DURABLE);
		set_quick_settings_view(fixture, launcher, false);
		expect_file(fixture->brightness_level, "4\n");
		expect_settings(fixture,
				SETTINGS_DEFAULT(FPLINUX_SESSION_AUTO_LOCK_OFF,
						 4));
		return;
	}
	if (!strcmp(exit, "close")) {
		set_quick_settings_view(fixture, launcher, false);
	} else if (!strcmp(exit, "red")) {
		clear_messages(fixture, launcher);
		phone_gesture(fixture, FPLINUX_KEY_POWER);
		wait_message(fixture, launcher, FPLINUX_UI_SESSION_HOME, NULL);
		CHECK(!fplinux_session_is_locked(fixture->session));
	} else if (!strcmp(exit, "crash")) {
		struct command crash = { .type = COMMAND_CRASH };

		send_command(launcher->fd, &crash);
		wait_reaped(fixture, launcher->pid);
	} else if (!strcmp(exit, "lock")) {
		fixture->now_ms += 30000;
		pump(fixture, 4);
		CHECK(fplinux_session_is_locked(fixture->session));
	} else {
		CHECK(!strcmp(exit, "launch"));
		launch_app(fixture, launcher, TEST_APP);
	}
	expect_file(fixture->brightness_level, "7\n");
	expect_settings(fixture, SETTINGS_DEFAULT(stored_lock, 7));
	if (!strcmp(exit, "red") || !strcmp(exit, "close"))
		/* The ended view has no authority left to change the level. */
		expect_setting_refused(
			fixture, launcher,
			(struct fplinux_ui_setting){
				.kind = FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
				.operation = FPLINUX_UI_SETTING_PREVIEW,
				.value.level = 2 });
	expect_file(fixture->brightness_level, "7\n");
}

/* Only the launcher, only for brightness and only over the unlocked Home. */
static void test_quick_settings_authority(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message ignored;

	select_launcher_view(fixture, launcher, FPLINUX_UI_LAUNCHER_VIEW_HOME,
			     FPLINUX_UI_LAUNCHER_CATALOGUE_GRID);
	expect_setting_refused(
		fixture, launcher,
		(struct fplinux_ui_setting){
			.kind = FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
			.operation = FPLINUX_UI_SETTING_PREVIEW,
			.value.level = 3 });
	expect_setting_refused(fixture, launcher,
			       (struct fplinux_ui_setting){
				       .kind = FPLINUX_UI_SETTING_BRIGHTNESS,
				       .operation = FPLINUX_UI_SETTING_SET,
				       .value.level = 4 });
	select_launcher_view(fixture, launcher,
			     FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE,
			     FPLINUX_UI_LAUNCHER_CATALOGUE_GRID);
	set_quick_settings_view(fixture, launcher, true);
	expect_setting_refused(
		fixture, launcher,
		(struct fplinux_ui_setting){
			.kind = FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
			.operation = FPLINUX_UI_SETTING_PREVIEW,
			.value.level = 3 });
	set_quick_settings_view(fixture, launcher, false);

	struct peer *app = show_app(fixture, launcher, TEST_APP);

	set_quick_settings_view(fixture, launcher, true);
	expect_setting_refused(
		fixture, launcher,
		(struct fplinux_ui_setting){
			.kind = FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
			.operation = FPLINUX_UI_SETTING_PREVIEW,
			.value.level = 3 });
	expect_setting_refused(fixture, launcher,
			       (struct fplinux_ui_setting){
				       .kind = FPLINUX_UI_SETTING_BRIGHTNESS,
				       .operation = FPLINUX_UI_SETTING_SET,
				       .value.level = 4 });
	expect_file(fixture->brightness_level, "7\n");
	/* Quick settings gives an ordinary application no authority. */
	send_setting(fixture, app,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
			     .operation = FPLINUX_UI_SETTING_PREVIEW,
			     .value.level = 3 });
	wait_reaped(fixture, app->pid);
	CHECK(!take_message(app, FPLINUX_UI_SESSION_SETTING, NULL, &ignored));
	expect_file(fixture->brightness_level, "7\n");

	return_home(fixture, launcher);
	set_quick_settings_view(fixture, launcher, true);
	send_setting(fixture, launcher,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_THEME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.theme = FPLINUX_UI_SESSION_THEME_DARK });
	wait_reaped(fixture, launcher->pid);
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_SETTING, NULL,
			    &ignored));
	expect_settings(fixture,
			SETTINGS_DEFAULT(FPLINUX_SESSION_AUTO_LOCK_OFF, 7));
	expect_file(fixture->brightness_level, "7\n");
}

static struct fplinux_ui_session_message
request_manual_standby(struct fixture *fixture, struct peer *launcher,
		       uint32_t serial)
{
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_STANDBY,
		.serial = serial,
	};
	struct fplinux_ui_session_message prepare, unexpected;

	clear_messages(fixture, launcher);
	CHECK(fplinux_session_key(fixture->session, FPLINUX_KEY_OK, true,
				  fixture->now_ms));
	issue(fixture, launcher, &request);
	prepare = wait_message(fixture, launcher,
			       FPLINUX_UI_SESSION_STANDBY_PREPARE, NULL);
	CHECK(prepare.serial == serial);
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_HOME, NULL,
			    &unexpected));
	expect_number(fixture->brightness_effective, 0);
	return prepare;
}

static void
close_standby_panel(struct fixture *fixture, struct peer *launcher,
		    const struct fplinux_ui_session_message *prepare)
{
	issue(fixture, launcher, prepare);
	set_quick_settings_view(fixture, launcher, false);
}

static struct fplinux_ui_session_message
standby_visible_frame(struct fixture *fixture, struct peer *launcher,
		      bool locked, uint64_t submission)
{
	struct fplinux_session *session = fixture->session;
	struct fplinux_ui_session_message active;
	pid_t pids[] = { launcher->pid };

	do {
		active = active_for(fixture, launcher, "");
	} while (active.display != FPLINUX_UI_SESSION_DISPLAY_ON);
	CHECK(active.locked == locked);
	expect_number(fixture->brightness_effective, 0);
	fplinux_session_surface_committed(session, launcher->pid,
					  fixture->width, fixture->height);
	fplinux_session_output_latched(session, submission - 1, pids, 1);
	acknowledge(fixture, launcher, &active);
	fplinux_session_output_presented(session, submission - 1);
	expect_number(fixture->brightness_effective, 0);
	fplinux_session_output_latched(session, submission, pids, 1);
	expect_number(fixture->brightness_effective, 0);
	fplinux_session_output_presented(session, submission);
	expect_number(fixture->brightness_effective, 7);
	return active;
}

static void expect_autosleep_setting(struct fixture *fixture,
				     struct peer *settings, unsigned int modes,
				     enum fplinux_ui_autosleep_mode mode)
{
	query_setting(fixture, settings, FPLINUX_UI_SETTING_AUTOSLEEP_MODES);
	CHECK(wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			   FPLINUX_UI_SETTING_AUTOSLEEP_MODES)
		      .setting.value.autosleep_modes == modes);
	query_setting(fixture, settings, FPLINUX_UI_SETTING_AUTOSLEEP);
	CHECK(wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			   FPLINUX_UI_SETTING_AUTOSLEEP)
		      .setting.value.autosleep == mode);
}

static void test_standby_unsupported(struct fixture *fixture,
				     const char *state_path, const char *modes)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_STANDBY,
		.serial = 72,
	};
	struct fplinux_ui_session_message reply;

	CHECK(!launcher->standby);
	set_quick_settings_view(fixture, launcher, true);
	issue(fixture, launcher, &request);
	reply = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ERROR, NULL);
	CHECK(reply.serial == 72 && !strcmp(reply.reason, "standby-failed"));
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_HOME, NULL, &reply));
	expect_file(state_path, modes);
	set_quick_settings_view(fixture, launcher, false);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);

	expect_autosleep_setting(fixture, settings, 0,
				 FPLINUX_UI_AUTOSLEEP_NORMAL);
}

static void test_quick_settings_standby(struct fixture *fixture,
					const char *state_path,
					const char *modes, bool held_ok)
{
	struct fplinux_session *session = fixture->session;
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_STANDBY,
		.serial = 71,
	};
	struct fplinux_ui_session_message reply, prepare, active;
	uint64_t time = fixture->now_ms;

	CHECK(launcher->standby);
	struct peer *app = show_app(fixture, launcher, TEST_APP);

	CHECK(!app->standby);
	issue(fixture, app, &request);
	wait_reaped(fixture, app->pid);
	expect_file(state_path, modes);
	return_home(fixture, launcher);
	issue(fixture, launcher, &request);
	reply = wait_message(fixture, launcher, FPLINUX_UI_SESSION_STANDBY,
			     NULL);
	CHECK(reply.serial == 71);
	preview_in_quick_settings(fixture, launcher);
	prepare = request_manual_standby(fixture, launcher, 72);
	expect_file(fixture->brightness_level, "3\n");
	expect_file(state_path, modes);

	request.serial = 72;
	issue(fixture, launcher, &request);
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_STANDBY_PREPARE, NULL,
			    &reply));
	request.serial = 73;
	issue(fixture, launcher, &request);
	reply = wait_message(fixture, launcher, FPLINUX_UI_SESSION_STANDBY,
			     NULL);
	CHECK(reply.serial == 73);
	CHECK(!fplinux_session_key(session, FPLINUX_KEY_OK, true, time));
	if (!held_ok)
		CHECK(!fplinux_session_key(session, FPLINUX_KEY_OK, false,
					   time));

	issue(fixture, launcher, &prepare);
	expect_file(state_path, modes);
	set_quick_settings_view(fixture, launcher, false);
	reply = wait_message(fixture, launcher, FPLINUX_UI_SESSION_STANDBY,
			     NULL);
	CHECK(reply.serial == 72);
	expect_file(state_path, "standby\nfreeze\n");
	expect_number(fixture->brightness_level, 7);
	expect_number(fixture->brightness_effective, 0);
	CHECK(fplinux_session_is_locked(session));
	active = active_for(fixture, launcher, "");
	CHECK(active.display == FPLINUX_UI_SESSION_DISPLAY_OFF &&
	      !active.locked);

	/* The wake counter also covers a short tap with no input after resume. */
	if (held_ok) {
		CHECK(!fplinux_session_key(session, FPLINUX_KEY_OK, true,
					   time));
		CHECK(!fplinux_session_key(session, FPLINUX_KEY_POWER, true,
					   time));
		CHECK(!fplinux_session_key(session, FPLINUX_KEY_OK, false,
					   time));
		CHECK(!fplinux_session_wake_pending(session));
	}
	write_file(fixture->power_key_wakeups, "6\n");
	fixture->now_ms += 250;
	pump(fixture, 4);
	CHECK(fplinux_session_wake_pending(session));
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_SOFT_LEFT));
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_STAR));
	CHECK(fplinux_session_is_locked(session));
	expect_number(fixture->brightness_effective, 0);
	active = standby_visible_frame(fixture, launcher, true, 12);
	CHECK(!active.reason[0]);
	if (held_ok)
		CHECK(!fplinux_session_key(session, FPLINUX_KEY_POWER, false,
					   fixture->now_ms));
	CHECK(fplinux_session_is_locked(session));
	expect_number(fixture->brightness_effective, 7);
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_SOFT_LEFT));
	active = active_for(fixture, launcher, "");
	CHECK(active.locked && !strcmp(active.reason, "unlock-press-star"));
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_STAR));
	active = active_for(fixture, launcher, "");
	CHECK(!active.locked &&
	      active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_HOME);
	CHECK(!fplinux_session_is_locked(session));
	expect_number(fixture->brightness_effective, 7);

	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);

	expect_autosleep_setting(fixture, settings, 0,
				 FPLINUX_UI_AUTOSLEEP_OFF);
}

static void start_standby_timer(struct fixture *fixture, struct peer *launcher)
{
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);

	clock_request(fixture, clocks, "timer-set",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					      .seconds = 1 },
		      1);
	clock_request(fixture, clocks, "timer-start",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_START },
		      2);
	return_home(fixture, launcher);
}

static void test_standby_wakes_for_clock(struct fixture *fixture,
					 const char *state_path)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message prepare, reply, active;
	struct clock_ring ring;

	start_standby_timer(fixture, launcher);
	set_quick_settings_view(fixture, launcher, true);
	prepare = request_manual_standby(fixture, launcher, 72);
	CHECK(!fplinux_session_key(fixture->session, FPLINUX_KEY_OK, false,
				   fixture->now_ms));
	close_standby_panel(fixture, launcher, &prepare);
	reply = wait_message(fixture, launcher, FPLINUX_UI_SESSION_STANDBY,
			     NULL);
	CHECK(reply.serial == 72);
	expect_file(state_path, "standby\nfreeze\n");
	expect_number(fixture->brightness_effective, 0);
	fixture->now_ms += 1000;
	pump(fixture, 4);
	active = standby_visible_frame(fixture, launcher, true, 12);
	ring = active.clock_ring;
	CHECK(ring.event.kind == CLOCK_EVENT_TIMER && ring.event.id == 1);
	reply = clock_request(
		fixture, launcher, "dismiss",
		(struct clock_request){ .op = CLOCK_REQUEST_DISMISS,
					.event_id = 1 },
		74);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	CHECK(fplinux_session_is_locked(fixture->session));
}

static void test_standby_wait_cancel(struct fixture *fixture,
				     const char *state_path, const char *modes,
				     const char *cause)
{
	struct fplinux_session *session = fixture->session;
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message prepare, reply;
	const char *reason = NULL;
	int card_lock = -1;

	if (!strcmp(cause, "clock"))
		start_standby_timer(fixture, launcher);
	set_quick_settings_view(fixture, launcher, true);
	prepare = request_manual_standby(fixture, launcher, 72);
	CHECK(!fplinux_session_key(session, FPLINUX_KEY_OK, false,
				   fixture->now_ms));
	if (!strcmp(cause, "output")) {
		fplinux_session_output_reset(session);
		reason = "standby-failed";
	} else if (!strcmp(cause, "input")) {
		CHECK(phone_gesture(fixture, FPLINUX_KEY_SOFT_RIGHT));
		set_quick_settings_view(fixture, launcher, false);
	} else if (!strcmp(cause, "scene")) {
		set_quick_settings_view(fixture, launcher, false);
		set_quick_settings_view(fixture, launcher, true);
		issue(fixture, launcher, &prepare);
	} else if (!strcmp(cause, "clock")) {
		fixture->now_ms += 1000;
		pump(fixture, 4);
	} else if (!strcmp(cause, "wake")) {
		write_file(fixture->power_key_wakeups, "6\n");
		close_standby_panel(fixture, launcher, &prepare);
	} else if (!strcmp(cause, "capture")) {
		write_file(fixture->audio_capture_status, "state: RUNNING\n");
		close_standby_panel(fixture, launcher, &prepare);
		reason = "standby-capture-busy";
	} else if (!strcmp(cause, "card")) {
		card_lock = open(fixture->card_lock, O_CREAT | O_RDONLY, 0600);
		CHECK(card_lock >= 0 &&
		      flock(card_lock, LOCK_EX | LOCK_NB) == 0);
		close_standby_panel(fixture, launcher, &prepare);
		reason = "standby-storage-busy";
	} else if (!strcmp(cause, "write")) {
		CHECK(unlink(state_path) == 0);
		CHECK(mkdir(state_path, 0700) == 0);
		close_standby_panel(fixture, launcher, &prepare);
		reason = "standby-failed";
	} else {
		CHECK(!strcmp(cause, "timeout"));
		fixture->now_ms += 3000;
		pump(fixture, 4);
		reason = "standby-failed";
	}
	reply = wait_message(fixture, launcher,
			     reason ? FPLINUX_UI_SESSION_ERROR :
				      FPLINUX_UI_SESSION_STANDBY,
			     NULL);
	CHECK(reply.serial == 72);
	if (reason)
		CHECK(!strcmp(reply.reason, reason));
	if (!strcmp(cause, "write")) {
		CHECK(rmdir(state_path) == 0);
		write_file(state_path, modes);
	}
	if (!strcmp(cause, "capture"))
		write_file(fixture->audio_capture_status, "closed\n");
	if (card_lock >= 0)
		CHECK(close(card_lock) == 0);
	struct fplinux_ui_session_message active =
		standby_visible_frame(fixture, launcher, false, 12);
	if (!strcmp(cause, "clock")) {
		struct clock_ring ring;

		ring = active.clock_ring;
		CHECK(ring.event.kind == CLOCK_EVENT_TIMER &&
		      ring.event.id == 1);
		reply = clock_request(
			fixture, launcher, "dismiss",
			(struct clock_request){ .op = CLOCK_REQUEST_DISMISS,
						.event_id = 1 },
			74);
		CHECK(clock_reply_status(&reply) == CLOCK_OK);
	}
	expect_file(state_path, modes);
	CHECK(!fplinux_session_is_locked(session));

	/* A stale acknowledgement cannot commit a newly opened panel's Sleep. */
	set_quick_settings_view(fixture, launcher, true);
	struct fplinux_ui_session_message next =
		request_manual_standby(fixture, launcher, 73);
	CHECK(!fplinux_session_key(session, FPLINUX_KEY_OK, false,
				   fixture->now_ms));
	issue(fixture, launcher, &prepare);
	expect_file(state_path, modes);
	close_standby_panel(fixture, launcher, &next);
	reply = wait_message(fixture, launcher, FPLINUX_UI_SESSION_STANDBY,
			     NULL);
	CHECK(reply.serial == 73);
	expect_file(state_path, "standby\nfreeze\n");
}

static void test_standby_launcher_restart(struct fixture *fixture,
					  const char *state_path,
					  const char *modes)
{
	struct fplinux_session *session = fixture->session;
	struct peer *launcher = start_launcher(fixture);
	struct command crash = { .type = COMMAND_CRASH };
	struct fplinux_ui_session_message prepare, reply;

	set_quick_settings_view(fixture, launcher, true);
	request_manual_standby(fixture, launcher, 72);
	CHECK(!fplinux_session_key(session, FPLINUX_KEY_OK, false,
				   fixture->now_ms));
	send_command(launcher->fd, &crash);
	wait_reaped(fixture, launcher->pid);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	fplinux_session_frame(session, launcher->pid);
	standby_visible_frame(fixture, launcher, false, 12);
	expect_file(state_path, modes);
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_ERROR, NULL, &reply));
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_STANDBY, NULL,
			    &reply));

	/* A restarted Launcher may begin its serial sequence again. */
	set_quick_settings_view(fixture, launcher, true);
	prepare = request_manual_standby(fixture, launcher, 72);
	CHECK(!fplinux_session_key(session, FPLINUX_KEY_OK, false,
				   fixture->now_ms));
	close_standby_panel(fixture, launcher, &prepare);
	reply = wait_message(fixture, launcher, FPLINUX_UI_SESSION_STANDBY,
			     NULL);
	CHECK(reply.serial == 72);
	expect_file(state_path, "standby\nfreeze\n");
}

static void expect_automatic_standby_blocked(struct fixture *fixture,
					     const char *state,
					     const char *available)
{
	fixture->now_ms += 60000;
	pump(fixture, 20);
	expect_file(state, available);
}

static void test_automatic_standby(struct fixture *fixture, const char *state,
				   const char *available,
				   enum fplinux_ui_autosleep_mode initial_mode,
				   enum fplinux_ui_autosleep_mode mode)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_FILE_JOB,
		.enabled = true,
	};
	uint64_t deadline;
	char observed[9] = { 0 };
	const char *command = mode == FPLINUX_UI_AUTOSLEEP_NORMAL ? "freeze\n" :
								    "standby\n";
	unsigned int modes = 1U << FPLINUX_UI_AUTOSLEEP_DEEP;

	if (mode != FPLINUX_UI_AUTOSLEEP_DEEP)
		modes |= 1U << FPLINUX_UI_AUTOSLEEP_NORMAL;
	expect_autosleep_setting(fixture, settings, modes, initial_mode);
	if (mode != initial_mode) {
		send_setting(fixture, settings,
			     (struct fplinux_ui_setting){
				     .kind = FPLINUX_UI_SETTING_AUTOSLEEP,
				     .operation = FPLINUX_UI_SETTING_SET,
				     .value.autosleep = mode,
			     });
		CHECK(wait_setting(fixture, settings,
				   FPLINUX_UI_SESSION_SETTING,
				   FPLINUX_UI_SETTING_AUTOSLEEP)
			      .setting.value.autosleep == mode);
	}
	return_home(fixture, launcher);
	if (mode == FPLINUX_UI_AUTOSLEEP_OFF) {
		expect_automatic_standby_blocked(fixture, state, available);
		return;
	}
	write_file(fixture->usb_carrier, "1\n");
	write_file(fixture->usb_suspended, "1\n");
	write_file(fixture->charger_online, "unknown\n");
	expect_automatic_standby_blocked(fixture, state, available);
	CHECK(fplinux_session_is_locked(fixture->session));

	write_file(fixture->charger_online, "1\n");
	expect_automatic_standby_blocked(fixture, state, available);
	expect_automatic_standby_blocked(fixture, state, available);

	write_file(fixture->charger_online, "0\n");
	write_file(fixture->usb_suspended, "0\n");
	/* The charger transition wakes the display before it idles again. */
	expect_automatic_standby_blocked(fixture, state, available);
	expect_automatic_standby_blocked(fixture, state, available);
	CHECK(unlink(fixture->usb_suspended) == 0);
	expect_automatic_standby_blocked(fixture, state, available);
	write_file(fixture->usb_suspended, "1invalid\n");
	expect_automatic_standby_blocked(fixture, state, available);

	issue(fixture, settings, &message);
	write_file(fixture->usb_suspended, "1\n");
	expect_automatic_standby_blocked(fixture, state, available);
	write_file(fixture->audio_capture_status, "state: RUNNING\n");
	message.enabled = false;
	issue(fixture, settings, &message);
	expect_automatic_standby_blocked(fixture, state, available);
	write_file(fixture->audio_capture_status, "closed\n");
	deadline = real_ms() + 2000;
	do {
		int fd;

		pump(fixture, 2);
		fd = open(state, O_RDONLY | O_CLOEXEC);
		CHECK(fd >= 0);
		CHECK(read(fd, observed, strlen(command)) >= 0);
		CHECK(close(fd) == 0);
	} while (strcmp(observed, command) && real_ms() < deadline);
	CHECK(!strcmp(observed, command));
	expect_file(fixture->wakeup_count, "12\n");
}

static void acknowledge_audio_with_next(struct fixture *fixture, bool hold_next)
{
	CHECK(fixture->held_audio_ack.type == FPLINUX_AUDIO_VOLUME_APPLIED &&
	      fixture->audio_control >= 0);
	CHECK(fplinux_audio_control_send(fixture->audio_control,
					 &fixture->held_audio_ack) == 0);
	fixture->held_audio_ack.type = 0;
	fixture->hold_audio_ack = hold_next;
}

static bool audio_ack_is(const struct fixture *fixture,
			 enum fplinux_audio_class class, unsigned int level)
{
	return fixture->held_audio_ack.type == FPLINUX_AUDIO_VOLUME_APPLIED &&
	       fixture->held_audio_ack.volume.class == class &&
	       fixture->held_audio_ack.volume.level == level;
}

static void acknowledge_audio(struct fixture *fixture)
{
	acknowledge_audio_with_next(fixture, false);
}

static void volume_key(struct fixture *fixture, unsigned int code, bool pressed)
{
	bool deliver = fplinux_session_key(fixture->session, code, pressed,
					   fixture->now_ms);

	CHECK(!deliver);
}

static void volume_gesture(struct fixture *fixture, unsigned int code)
{
	volume_key(fixture, code, true);
	volume_key(fixture, code, false);
	pump(fixture, 10);
}

static void expect_saved_volume(struct fixture *fixture, const char *value)
{
	char *end;
	long volume = strtol(value, &end, 10);

	CHECK(*value && !*end && volume >= 0 && volume <= 10);
	expect_settings(fixture, EXPECT_SETTINGS(30, 0, 7, "en", "default",
						 (int)volume, -1, "AUTO"));
}

static struct fplinux_system_levels latest_levels(struct fixture *fixture,
						  struct peer *peer)
{
	struct fplinux_ui_session_message message = wait_message(
		fixture, peer, FPLINUX_UI_SESSION_SYSTEM_LEVELS, NULL);
	struct fplinux_ui_session_message next;

	while (take_message(peer, FPLINUX_UI_SESSION_SYSTEM_LEVELS, NULL,
			    &next))
		message = next;
	return message.system_levels;
}

static struct fplinux_session_indicator indicator(struct fixture *fixture)
{
	struct fplinux_session_indicator state;

	fplinux_session_get_indicator(fixture->session, &state);
	return state;
}

static void expect_media_level(struct fplinux_system_levels levels,
			       unsigned int value, bool pending)
{
	const struct fplinux_system_level_state *media =
		&levels.level[FPLINUX_SYSTEM_LEVEL_MEDIA];

	CHECK(media->availability == FPLINUX_SYSTEM_LEVEL_READY &&
	      media->minimum == 0 && media->maximum == 10 &&
	      media->value == value && media->pending == pending);
}

static void expect_levels_before_foreground(struct fixture *fixture,
					    const struct peer *peer)
{
	bool levels = false;
	bool foreground = false;
	uint64_t deadline = real_ms() + 2000;

	do {
		for (size_t i = 0; i < peer->message_count; ++i) {
			const struct fplinux_ui_session_message *message =
				&peer->messages[i];

			if (message->type == FPLINUX_UI_SESSION_SYSTEM_LEVELS)
				levels = true;
			if ((message->type == FPLINUX_UI_SESSION_LIFECYCLE &&
			     message->lifecycle ==
				     FPLINUX_UI_SESSION_FOREGROUND) ||
			    (message->type == FPLINUX_UI_SESSION_VISIBILITY &&
			     message->visible)) {
				CHECK(levels);
				foreground = true;
			}
		}
		if (!foreground)
			pump(fixture, 2);
	} while (!foreground && real_ms() < deadline);
	CHECK(foreground);
}

static void test_levels_coalesced_steps_follow_ack(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message step = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.serial = 501,
		.setting = { .kind = FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP,
			     .operation = FPLINUX_UI_SETTING_STEP,
			     .value.step = -1 },
	};
	struct fplinux_ui_session_message response;

	clear_messages(fixture, app);
	clear_messages(fixture, launcher);
	fixture->hold_audio_ack = true;
	issue(fixture, app, &step);
	expect_media_level(latest_levels(fixture, app), 10, true);
	CHECK(indicator(fixture).visible &&
	      indicator(fixture).level.value == 10);
	step.serial = 502;
	issue(fixture, app, &step);
	response = wait_setting(fixture, app, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP);
	CHECK(response.serial == 501 && !response.applied &&
	      !strcmp(response.reason, "superseded"));
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 9));
	acknowledge_audio_with_next(fixture, true);
	pump(fixture, 10);
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 7));
	expect_media_level(latest_levels(fixture, app), 9, true);
	CHECK(indicator(fixture).level.value == 9 &&
	      indicator(fixture).level.pending);
	CHECK(!take_setting(app, FPLINUX_UI_SESSION_SETTING,
			    FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP, &response));
	acknowledge_audio(fixture);
	response = wait_setting(fixture, app, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP);
	CHECK(response.serial == 502 && response.applied &&
	      response.setting.value.level == 7 && !response.storage_error);
	expect_media_level(latest_levels(fixture, app), 7, false);
	CHECK(indicator(fixture).level.value == 7 &&
	      fplinux_session_focused_pid(fixture->session) == app->pid);
	expect_saved_volume(fixture, "7");
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_SYSTEM_LEVELS, NULL,
			    &response));
}

static void
test_levels_initial_and_foreground_snapshots(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = launch_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message config =
		authenticate(fixture, app, NULL);
	struct fplinux_system_levels levels;
	struct fplinux_ui_session_message active;
	struct fplinux_ui_session_message ignored;
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, app->pid);

	expect_levels_before_foreground(fixture, app);
	levels = latest_levels(fixture, app);
	CHECK(process && !process->framed && !process->shown);
	expect_media_level(levels, 10, false);
	CHECK(levels.level[FPLINUX_SYSTEM_LEVEL_ALARM].availability ==
		      FPLINUX_SYSTEM_LEVEL_READY &&
	      levels.level[FPLINUX_SYSTEM_LEVEL_ALARM].value == 10);
	CHECK(levels.level[FPLINUX_SYSTEM_LEVEL_BRIGHTNESS].availability ==
		      FPLINUX_SYSTEM_LEVEL_READY &&
	      levels.level[FPLINUX_SYSTEM_LEVEL_BRIGHTNESS].minimum == 1 &&
	      levels.level[FPLINUX_SYSTEM_LEVEL_BRIGHTNESS].maximum == 10 &&
	      levels.level[FPLINUX_SYSTEM_LEVEL_BRIGHTNESS].value == 7);
	CHECK(!indicator(fixture).visible);
	commit_app(fixture, app, &config);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	return_home(fixture, launcher);
	clear_messages(fixture, app);
	clear_messages(fixture, launcher);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(!take_message(app, FPLINUX_UI_SESSION_SYSTEM_LEVELS, NULL,
			    &ignored));
	expect_media_level(latest_levels(fixture, launcher), 9, false);
	clear_messages(fixture, app);
	CHECK(launch_app(fixture, launcher, TEST_APP) == app);
	expect_levels_before_foreground(fixture, app);
	levels = latest_levels(fixture, app);
	expect_media_level(levels, 9, false);
	CHECK(!indicator(fixture).visible);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
}

static void test_levels_steps_preserve_editor_save(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.serial = 521,
		.setting = { .kind = FPLINUX_UI_SETTING_VOLUME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.level = 7 },
	};
	struct fplinux_ui_session_message response;

	fixture->hold_audio_ack = true;
	issue(fixture, settings, &request);
	request.serial = 522;
	request.setting = (struct fplinux_ui_setting){
		.kind = FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP,
		.operation = FPLINUX_UI_SETTING_STEP,
		.value.step = -1
	};
	issue(fixture, settings, &request);
	request.serial = 523;
	issue(fixture, settings, &request);
	response = wait_setting(fixture, settings, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP);
	CHECK(response.serial == 522 && !strcmp(response.reason, "superseded"));
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 7));
	acknowledge_audio_with_next(fixture, true);
	response = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME);
	CHECK(response.serial == 521 && response.applied &&
	      response.setting.value.level == 7);
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 4));
	acknowledge_audio(fixture);
	response = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP);
	CHECK(response.serial == 523 && response.applied &&
	      response.setting.value.level == 4);
	expect_saved_volume(fixture, "4");
}

static void test_levels_applied_save_failure(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message step = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.serial = 511,
		.setting = { .kind = FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP,
			     .operation = FPLINUX_UI_SETTING_STEP,
			     .value.step = -1 },
	};
	struct fplinux_ui_session_message response;

	directory_sync_fails = true;
	issue(fixture, app, &step);
	response = wait_setting(fixture, app, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP);
	CHECK(response.serial == 511 && response.applied &&
	      response.storage_state == FPLINUX_STORAGE_PUBLISHED_UNSYNCED &&
	      response.storage_error == EIO &&
	      response.setting.value.level == 9);
	CHECK(indicator(fixture).visible && indicator(fixture).warning &&
	      indicator(fixture).level.value == 9 &&
	      fixture->audio_volume == 9);
	directory_sync_fails = false;
	fixture->now_ms += 2000;
	pump(fixture, 10);
	CHECK(!indicator(fixture).visible && fixture->audio_volume == 9);
}

static void test_levels_client_cannot_publish(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SYSTEM_LEVELS,
		.system_levels = latest_levels(fixture, app),
	};

	issue(fixture, app, &message);
	wait_reaped(fixture, app->pid);
	CHECK(fixture->audio_volume == 10 && !indicator(fixture).visible);
}

static void test_levels_unavailable_is_not_zero(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_system_levels levels = latest_levels(fixture, launcher);

	for (unsigned int i = 0; i < FPLINUX_SYSTEM_LEVEL_COUNT; ++i)
		CHECK(levels.level[i].availability ==
			      FPLINUX_SYSTEM_LEVEL_UNAVAILABLE &&
		      !levels.level[i].pending);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(indicator(fixture).visible && indicator(fixture).warning &&
	      indicator(fixture).level.availability ==
		      FPLINUX_SYSTEM_LEVEL_UNAVAILABLE);
}

static size_t audio_volume_writes(const struct fixture *fixture)
{
	size_t count = 0;

	for (size_t i = 0; i < fixture->audio_message_count; ++i)
		if (fixture->audio_messages[i].type == FPLINUX_AUDIO_SET_VOLUME)
			++count;
	return count;
}

static void test_levels_limit_hold_release(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app;

	add_entry(fixture, TEST_APP, "fullscreen");
	app = launch_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message config =
		authenticate(fixture, app, NULL);

	commit_app(fixture, app, &config);
	wait_reaped(fixture, launcher->pid);
	CHECK(fplinux_session_find_process(fixture->session, app->pid)->shown);
	observe_audio(fixture);
	size_t before = audio_volume_writes(fixture);
	unsigned int saved = sync_calls;

	volume_key(fixture, KEY_VOLUMEUP, true);
	pump(fixture, 10);
	CHECK(indicator(fixture).visible && !indicator(fixture).softkeys &&
	      indicator(fixture).level.value == 10);
	fixture->now_ms += 2000;
	pump(fixture, 10);
	CHECK(indicator(fixture).visible);
	CHECK(audio_volume_writes(fixture) == before);
	CHECK(sync_calls == saved);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	volume_key(fixture, KEY_VOLUMEUP, false);
	fixture->now_ms += 1499;
	pump(fixture, 4);
	CHECK(indicator(fixture).visible);
	++fixture->now_ms;
	pump(fixture, 4);
	CHECK(!indicator(fixture).visible);
	CHECK(sync_calls == saved);
	CHECK(audio_volume_writes(fixture) == before);
}

static void test_levels_reserve_visible_local_softkeys(struct fixture *fixture,
						       bool fullscreen)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app;
	struct fplinux_ui_session_message legends = {
		.type = FPLINUX_UI_SESSION_SOFTKEYS,
		.left = "Options",
		.right = "Back",
	};

	if (fullscreen) {
		add_entry(fixture, TEST_APP, "fullscreen");
		app = launch_app(fixture, launcher, TEST_APP);
		struct fplinux_ui_session_message config =
			authenticate(fixture, app, NULL);

		commit_app(fixture, app, &config);
		wait_reaped(fixture, launcher->pid);
	} else {
		app = show_app(fixture, launcher, TEST_APP);
	}
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(indicator(fixture).visible);
	CHECK(indicator(fixture).softkeys == !fullscreen);
	/* Nonempty commands do not establish a local bar's presence. */
	issue(fixture, app, &legends);
	CHECK(indicator(fixture).softkeys == !fullscreen);
	legends.visible = true;
	issue(fixture, app, &legends);
	CHECK(indicator(fixture).visible && indicator(fixture).softkeys);
	/* An empty local bar still occupies the bottom of the display. */
	legends.left[0] = legends.right[0] = '\0';
	issue(fixture, app, &legends);
	CHECK(indicator(fixture).softkeys);
	legends.visible = false;
	issue(fixture, app, &legends);
	CHECK(indicator(fixture).visible);
	CHECK(indicator(fixture).softkeys == !fullscreen);
}

static void test_levels_inline_and_sleep_are_silent(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);

	clear_messages(fixture, settings);
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_VOLUME_PREVIEW,
			     .operation = FPLINUX_UI_SETTING_PREVIEW,
			     .value.level = 7 });
	wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
		     FPLINUX_UI_SETTING_VOLUME_PREVIEW);
	expect_media_level(latest_levels(fixture, settings), 7, false);
	CHECK(!indicator(fixture).visible);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(indicator(fixture).visible &&
	      indicator(fixture).level.value == 6);
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_VOLUME_PREVIEW,
			     .operation = FPLINUX_UI_SETTING_CANCEL });
	wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
		     FPLINUX_UI_SETTING_VOLUME);
	CHECK(indicator(fixture).visible &&
	      indicator(fixture).level.value == 10);
	fixture->now_ms += 1500;
	pump(fixture, 4);
	CHECK(!indicator(fixture).visible);
	clear_messages(fixture, settings);
	fixture->now_ms += 23500;
	pump(fixture, 4);
	expect_number(fixture->brightness_effective, 2);
	expect_number(fixture->brightness_level, 7);
	CHECK(!indicator(fixture).visible);
	struct fplinux_ui_session_message ignored;

	CHECK(!take_message(settings, FPLINUX_UI_SESSION_SYSTEM_LEVELS, NULL,
			    &ignored));
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(indicator(fixture).visible);
	fixture->now_ms += 30000;
	pump(fixture, 4);
	CHECK(!indicator(fixture).visible);
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_2));
	CHECK(!indicator(fixture).visible);
}

static void test_volume_keys(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);

	volume_key(fixture, KEY_VOLUMEDOWN, true);
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 9);
	expect_saved_volume(fixture, "9");
	/* A duplicate press is still the same physical gesture. */
	volume_key(fixture, KEY_VOLUMEDOWN, true);
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 9);
	volume_key(fixture, KEY_VOLUMEDOWN, false);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(fixture->audio_volume == 8);
	expect_saved_volume(fixture, "8");
	volume_gesture(fixture, KEY_VOLUMEUP);
	volume_gesture(fixture, KEY_VOLUMEUP);
	volume_gesture(fixture, KEY_VOLUMEUP);
	CHECK(fixture->audio_volume == 10);
	expect_saved_volume(fixture, "10");
	CHECK(phone_gesture(fixture, KEY_LEFT));
	CHECK(phone_gesture(fixture, KEY_RIGHT));
	CHECK(fixture->audio_volume == 10);
	for (unsigned int i = 0; i < 11; ++i)
		volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(fixture->audio_volume == 0);
	expect_saved_volume(fixture, "0");
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
}

static void test_volume_keys_pending(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message response;

	set_quick_settings_view(fixture, launcher, true);
	fixture->hold_audio_ack = true;
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 9));
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 9));
	expect_settings(fixture, SETTINGS_DEFAULT(0, 7));
	CHECK(!take_setting(launcher, FPLINUX_UI_SESSION_SETTING,
			    FPLINUX_UI_SETTING_VOLUME, &response));
	acknowledge_audio(fixture);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME);
	CHECK(response.setting.value.level == 8 && response.applied &&
	      response.storage_state == FPLINUX_STORAGE_DURABLE);
	CHECK(fixture->audio_volume == 8);
	const struct fplinux_audio_control *last =
		&fixture->audio_messages[fixture->audio_message_count - 1];
	CHECK(last->type == FPLINUX_AUDIO_SET_VOLUME &&
	      last->volume.class == FPLINUX_AUDIO_MEDIA &&
	      last->volume.level == 8);
	expect_saved_volume(fixture, "8");
}

static void test_volume_keys_preview(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message response;
	struct fplinux_ui_session_message preview = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.serial = 81,
		.setting = { .kind = FPLINUX_UI_SETTING_VOLUME_PREVIEW,
			     .operation = FPLINUX_UI_SETTING_PREVIEW,
			     .value.level = 7 },
	};

	set_quick_settings_view(fixture, launcher, true);
	fixture->hold_audio_ack = true;
	issue(fixture, launcher, &preview);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 7));
	acknowledge_audio(fixture);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME_PREVIEW);
	CHECK(response.serial == 81 && response.setting.value.level == 6);
	volume_gesture(fixture, KEY_VOLUMEUP);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME_PREVIEW);
	CHECK(response.serial == 81 && response.setting.value.level == 7 &&
	      fixture->audio_volume == 7);
	volume_key(fixture, KEY_VOLUMEDOWN, true);
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 6);
	set_quick_settings_view(fixture, launcher, false);
	fixture->now_ms += 500;
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 10);
	volume_key(fixture, KEY_VOLUMEDOWN, false);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(fixture->audio_volume == 9);
	expect_saved_volume(fixture, "9");
}

static void test_volume_keys_during_save(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message response;
	struct fplinux_ui_session_message save = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.serial = 91,
		.setting = { .kind = FPLINUX_UI_SETTING_VOLUME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.level = 7 },
	};

	set_quick_settings_view(fixture, launcher, true);
	fixture->hold_audio_ack = true;
	issue(fixture, launcher, &save);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 7));
	acknowledge_audio(fixture);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME);
	CHECK(response.serial == 91 && response.setting.value.level == 7);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME);
	CHECK(!response.serial && response.setting.value.level == 5);
	CHECK(fixture->audio_volume == 5);
	expect_saved_volume(fixture, "5");
}

static void test_volume_save_after_home(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.serial = 92,
		.setting = { .kind = FPLINUX_UI_SETTING_VOLUME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.level = 7 },
	};
	struct fplinux_ui_session_message response;
	const struct fplinux_session_process *process;

	fixture->hold_audio_ack = true;
	issue(fixture, settings, &request);
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 7));
	return_home(fixture, launcher);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
	process = fplinux_session_find_process(fixture->session, settings->pid);
	CHECK(process && !process->shown && !process->closing);
	acknowledge_audio(fixture);
	pump(fixture, 10);

	expect_saved_volume(fixture, "7");
	CHECK(!take_setting(settings, FPLINUX_UI_SESSION_SETTING,
			    FPLINUX_UI_SETTING_VOLUME, &response));
}

static void test_volume_keys_repeat(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);

	show_app(fixture, launcher, TEST_APP);
	volume_key(fixture, KEY_VOLUMEDOWN, true);
	fixture->now_ms += 499;
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 9);
	++fixture->now_ms;
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 8);
	fixture->now_ms += 1000;
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 7);
	volume_key(fixture, KEY_VOLUMEDOWN, false);
	fixture->now_ms += 1000;
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 7);
	volume_key(fixture, KEY_VOLUMEUP, true);
	fplinux_session_cancel_input(fixture->session);
	fixture->now_ms += 500;
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 8);
	volume_key(fixture, KEY_VOLUMEUP, true);
	return_home(fixture, launcher);
	fixture->now_ms += 500;
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 9);
	volume_key(fixture, KEY_VOLUMEUP, false);
	volume_key(fixture, KEY_VOLUMEDOWN, true);
	pump(fixture, 10);
	fixture->now_ms += 30000;
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 8);
	CHECK(fplinux_session_is_locked(fixture->session));
	volume_key(fixture, KEY_VOLUMEDOWN, false);
	expect_saved_volume(fixture, "8");
}

static void test_volume_keys_power(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_SETTINGS);

	/* An ordinary screen-off gesture only wakes, including duplicate presses. */
	send_setting(fixture, app,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_AUTO_LOCK,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.seconds = -1 });
	wait_setting(fixture, app, FPLINUX_UI_SESSION_SETTING,
		     FPLINUX_UI_SETTING_AUTO_LOCK);
	fixture->now_ms += 30000;
	pump(fixture, 4);
	volume_key(fixture, KEY_VOLUMEDOWN, true);
	volume_key(fixture, KEY_VOLUMEDOWN, true);
	volume_key(fixture, KEY_VOLUMEDOWN, false);
	pump(fixture, 10);
	CHECK(fixture->audio_volume == 10);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(fixture->audio_volume == 9);
	send_setting(fixture, app,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_AUTO_LOCK,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.seconds = 0 });
	wait_setting(fixture, app, FPLINUX_UI_SESSION_SETTING,
		     FPLINUX_UI_SETTING_AUTO_LOCK);
	fixture->now_ms += 30000;
	pump(fixture, 4);
	CHECK(fplinux_session_is_locked(fixture->session));
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	volume_gesture(fixture, KEY_VOLUMEUP);
	CHECK(fplinux_session_is_locked(fixture->session));
	CHECK(fixture->audio_volume == 9);
	expect_saved_volume(fixture, "9");
}

static void test_volume_keys_unavailable(struct fixture *fixture)
{
	start_launcher(fixture);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	volume_gesture(fixture, KEY_VOLUMEUP);
	expect_settings(fixture,
			SETTINGS_DEFAULT(FPLINUX_SESSION_AUTO_LOCK_OFF, 7));
}

static void test_volume_keys_timeout(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message response;

	set_quick_settings_view(fixture, launcher, true);
	fixture->hold_audio_ack = true;
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 9));
	CHECK(indicator(fixture).visible &&
	      indicator(fixture).level.value == 10);
	fixture->now_ms += 1001;
	pump(fixture, 10);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_VOLUME);
	CHECK(!response.applied && !strcmp(response.reason, "unavailable"));
	CHECK(indicator(fixture).visible && indicator(fixture).warning &&
	      indicator(fixture).level.value == 10);
	expect_settings(fixture, SETTINGS_DEFAULT(0, 7));
	fixture->hold_audio_ack = false;
	fixture->now_ms += 200;
	pump(fixture, 30);
	CHECK(fixture->audio_volume == 10);
	fixture->now_ms += 300;
	pump(fixture, 4);
	CHECK(!indicator(fixture).visible);
	fixture->now_ms += 100;
	pump(fixture, 4);
	CHECK(!indicator(fixture).visible);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(fixture->audio_volume == 9);
	expect_saved_volume(fixture, "9");
}

static void test_volume_error_serials(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.serial = 81,
		.setting = { .kind = FPLINUX_UI_SETTING_VOLUME_PREVIEW,
			     .operation = FPLINUX_UI_SETTING_PREVIEW,
			     .value.level = 11 },
	};
	struct fplinux_ui_session_message response;

	request.serial = 80;
	issue(fixture, launcher, &request);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_VOLUME_PREVIEW);
	CHECK(response.serial == 80 &&
	      !strcmp(response.reason, "not-foreground"));
	set_quick_settings_view(fixture, launcher, true);
	request.serial = 81;
	issue(fixture, launcher, &request);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_VOLUME_PREVIEW);
	CHECK(response.serial == 81 &&
	      !strcmp(response.reason, "invalid-value"));
	request.serial = 82;
	request.setting =
		(struct fplinux_ui_setting){ .kind = FPLINUX_UI_SETTING_VOLUME,
					     .operation =
						     FPLINUX_UI_SETTING_SET,
					     .value.level = 7 };
	fixture->hold_audio_ack = true;
	issue(fixture, launcher, &request);
	request.serial = 83;
	request.setting = (struct fplinux_ui_setting){
		.kind = FPLINUX_UI_SETTING_VOLUME_PREVIEW,
		.operation = FPLINUX_UI_SETTING_PREVIEW,
		.value.level = 6
	};
	issue(fixture, launcher, &request);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_VOLUME_PREVIEW);
	CHECK(response.serial == 83 && !strcmp(response.reason, "busy"));
	acknowledge_audio(fixture);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME);
	CHECK(response.serial == 82 && response.setting.value.level == 7);
	fixture->hold_audio_ack = true;
	request.serial = 84;
	issue(fixture, launcher, &request);
	fixture->now_ms += 1001;
	pump(fixture, 10);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_VOLUME_PREVIEW);
	CHECK(response.serial == 84 && !strcmp(response.reason, "unavailable"));
	request.serial = 85;
	request.setting = (struct fplinux_ui_setting){
		.kind = FPLINUX_UI_SETTING_VOLUME,
		.operation = FPLINUX_UI_SETTING_GET,
	};
	issue(fixture, launcher, &request);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_VOLUME);
	CHECK(response.serial == 85 && !strcmp(response.reason, "unavailable"));
	request.serial = 86;
	request.setting = (struct fplinux_ui_setting){
		.kind = FPLINUX_UI_SETTING_VOLUME_PREVIEW,
		.operation = FPLINUX_UI_SETTING_PREVIEW,
		.value.level = 6
	};
	issue(fixture, launcher, &request);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_VOLUME_PREVIEW);
	CHECK(response.serial == 86 && !strcmp(response.reason, "unavailable"));
	request.serial = 87;
	request.setting = (struct fplinux_ui_setting){
		.kind = FPLINUX_UI_SETTING_VOLUME_STEP,
		.operation = FPLINUX_UI_SETTING_INVALID
	};
	issue(fixture, launcher, &request);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_VOLUME_STEP);
	CHECK(response.serial == 87 &&
	      !strcmp(response.reason, "invalid-value"));
	request.serial = 88;
	request.setting = (struct fplinux_ui_setting){
		.kind = FPLINUX_UI_SETTING_VOLUME_COMMIT,
		.operation = FPLINUX_UI_SETTING_INVALID
	};
	issue(fixture, launcher, &request);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_VOLUME_COMMIT);
	CHECK(response.serial == 88 &&
	      !strcmp(response.reason, "invalid-value"));
}

static void test_volume_relative_steps(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.serial = 91,
		.setting = { .kind = FPLINUX_UI_SETTING_VOLUME_STEP,
			     .operation = FPLINUX_UI_SETTING_STEP,
			     .value.step = -1 },
	};
	struct fplinux_ui_session_message response;

	set_quick_settings_view(fixture, launcher, true);
	fixture->hold_audio_ack = true;
	issue(fixture, launcher, &request);
	request.serial = 92;
	issue(fixture, launcher, &request);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 9));
	acknowledge_audio(fixture);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME_PREVIEW);
	CHECK(response.serial == 92 && response.setting.value.level == 7);
	CHECK(fixture->audio_volume == 7);
	request.serial = 93;
	request.setting = (struct fplinux_ui_setting){
		.kind = FPLINUX_UI_SETTING_VOLUME_COMMIT,
		.operation = FPLINUX_UI_SETTING_COMMIT,
	};
	issue(fixture, launcher, &request);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME);
	CHECK(response.serial == 93 && response.setting.value.level == 7);
	expect_saved_volume(fixture, "7");
}

static void test_volume_controls(struct fixture *fixture, const char *scenario)
{
	struct fplinux_ui_session_message response;
	struct peer *launcher = start_launcher(fixture);

	select_launcher_view(fixture, launcher, FPLINUX_UI_LAUNCHER_VIEW_HOME,
			     FPLINUX_UI_LAUNCHER_CATALOGUE_GRID);
	expect_setting_refused(fixture, launcher,
			       (struct fplinux_ui_setting){
				       .kind = FPLINUX_UI_SETTING_VOLUME,
				       .operation = FPLINUX_UI_SETTING_SET,
				       .value.level = 0 });
	set_quick_settings_view(fixture, launcher, true);
	query_setting(fixture, launcher, FPLINUX_UI_SETTING_VOLUME);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME);
	if (!strcmp(scenario, "volume-loaded")) {
		CHECK(response.setting.value.level == 4);
		return;
	}
	CHECK(response.setting.value.level == 10);
	fixture->hold_audio_ack = true;
	send_setting(fixture, launcher,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_VOLUME_PREVIEW,
			     .operation = FPLINUX_UI_SETTING_PREVIEW,
			     .value.level = 0 });
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 0));
	CHECK(!take_setting(launcher, FPLINUX_UI_SESSION_SETTING,
			    FPLINUX_UI_SETTING_VOLUME_PREVIEW, &response));
	if (!strcmp(scenario, "volume-cancel-pending")) {
		set_quick_settings_view(fixture, launcher, false);
		acknowledge_audio(fixture);
		pump(fixture, 30);
		set_quick_settings_view(fixture, launcher, true);
		query_setting(fixture, launcher, FPLINUX_UI_SETTING_VOLUME);
		response = wait_setting(fixture, launcher,
					FPLINUX_UI_SESSION_SETTING,
					FPLINUX_UI_SETTING_VOLUME);
		CHECK(response.setting.value.level == 10);
		CHECK(!take_setting(launcher, FPLINUX_UI_SESSION_SETTING,
				    FPLINUX_UI_SETTING_VOLUME_PREVIEW,
				    &response));
		return;
	}
	if (!strcmp(scenario, "volume-timeout")) {
		fixture->now_ms += 1001;
		pump(fixture, 10);
		response = wait_setting(fixture, launcher,
					FPLINUX_UI_SESSION_ERROR,
					FPLINUX_UI_SETTING_VOLUME_PREVIEW);
		CHECK(!response.applied &&
		      !strcmp(response.reason, "unavailable"));
		fixture->hold_audio_ack = false;
		fixture->now_ms += 200;
		pump(fixture, 30);
		query_setting(fixture, launcher, FPLINUX_UI_SETTING_VOLUME);
		response = wait_setting(fixture, launcher,
					FPLINUX_UI_SESSION_SETTING,
					FPLINUX_UI_SETTING_VOLUME);
		CHECK(response.setting.value.level == 10);
		return;
	}
	acknowledge_audio(fixture);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME_PREVIEW);
	CHECK(response.setting.value.level == 0);
	if (!strcmp(scenario, "volume-cancel-repreview")) {
		fixture->hold_audio_ack = true;
		send_setting(fixture, launcher,
			     (struct fplinux_ui_setting){
				     .kind = FPLINUX_UI_SETTING_VOLUME_PREVIEW,
				     .operation = FPLINUX_UI_SETTING_CANCEL });
		CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 10));
		send_setting(fixture, launcher,
			     (struct fplinux_ui_setting){
				     .kind = FPLINUX_UI_SETTING_VOLUME_PREVIEW,
				     .operation = FPLINUX_UI_SETTING_PREVIEW,
				     .value.level = 5 });
		CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 10));
		acknowledge_audio(fixture);
		response = wait_setting(fixture, launcher,
					FPLINUX_UI_SESSION_SETTING,
					FPLINUX_UI_SETTING_VOLUME_PREVIEW);
		CHECK(response.setting.value.level == 5 &&
		      fixture->audio_volume == 5);
		send_setting(fixture, launcher,
			     (struct fplinux_ui_setting){
				     .kind = FPLINUX_UI_SETTING_VOLUME_PREVIEW,
				     .operation = FPLINUX_UI_SETTING_CANCEL });
		response = wait_setting(fixture, launcher,
					FPLINUX_UI_SESSION_SETTING,
					FPLINUX_UI_SETTING_VOLUME);
		CHECK(response.setting.value.level == 10 &&
		      fixture->audio_volume == 10);
		return;
	}
	if (!strcmp(scenario, "volume-save-fails"))
		sync_fails = true;
	send_setting(fixture, launcher,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_VOLUME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.level = 0 });
	response = wait_setting(fixture, launcher,
				sync_fails ? FPLINUX_UI_SESSION_ERROR :
					     FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME);
	if (sync_fails) {
		CHECK(response.applied && response.setting.value.level == 0 &&
		      !strcmp(response.reason, "save-failed"));
		sync_fails = false;
		return;
	}
	CHECK(response.applied && response.setting.value.level == 0 &&
	      response.storage_state == FPLINUX_STORAGE_DURABLE);
	expect_settings(fixture, EXPECT_SETTINGS(30, 0, 7, "en", "default", 0,
						 -1, "AUTO"));
	struct fplinux_session_settings loaded;

	CHECK(fplinux_session_settings_load(&loaded, fixture->languages,
					    fixture->settings));
	CHECK(loaded.has_volume && loaded.volume == 0);
}

static void test_wireless_controls(struct fixture *fixture, bool supported)
{
	struct fplinux_ui_session_message response;
	struct fplinux_session_settings saved;
	struct peer *launcher = start_launcher(fixture);

	select_launcher_view(fixture, launcher, FPLINUX_UI_LAUNCHER_VIEW_HOME,
			     FPLINUX_UI_LAUNCHER_CATALOGUE_GRID);
	expect_setting_refused(fixture, launcher,
			       (struct fplinux_ui_setting){
				       .kind = FPLINUX_UI_SETTING_WIFI,
				       .operation = FPLINUX_UI_SETTING_SET,
				       .value.enabled = true });
	set_quick_settings_view(fixture, launcher, true);
	query_setting(fixture, launcher, FPLINUX_UI_SETTING_WIFI);
	response = wait_setting(fixture, launcher,
				supported ? FPLINUX_UI_SESSION_SETTING :
					    FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_WIFI);
	if (!supported) {
		CHECK(!strcmp(response.reason, "unsupported"));
		return;
	}
	CHECK(!response.setting.value.enabled);
	hold_wireless_result = true;
	send_setting(fixture, launcher,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_WIFI,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.enabled = true });
	CHECK(!take_setting(launcher, FPLINUX_UI_SESSION_SETTING,
			    FPLINUX_UI_SETTING_WIFI, &response));
	finish_test_wireless(0);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_WIFI);
	CHECK(response.setting.value.enabled);
	CHECK(fplinux_session_settings_load(&saved, fixture->languages,
					    fixture->settings) &&
	      saved.wifi_enabled);
	send_setting(fixture, launcher,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_WIFI,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.enabled = false });
	finish_test_wireless(EIO);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_WIFI);
	CHECK(!response.applied && !response.setting.value.enabled &&
	      !strcmp(response.reason, "unavailable"));
	issue(fixture, launcher,
	      &(struct fplinux_ui_session_message){
		      .type = FPLINUX_UI_SESSION_SETTING,
		      .serial = 23,
		      .setting = { .kind = FPLINUX_UI_SETTING_WIFI,
				   .operation = FPLINUX_UI_SETTING_SET,
				   .value.enabled = false },
	      });
	set_quick_settings_view(fixture, launcher, false);
	finish_test_wireless(ETIMEDOUT);
	response = wait_setting(fixture, launcher, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_WIFI);
	CHECK(!response.applied && response.serial == 23 &&
	      !strcmp(response.reason, "timeout"));
}

static void test_wifi_station_requests(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings;
	struct fplinux_ui_session_message response;
	struct fplinux_session_indicator wifi_indicator;
	uint32_t ticket;
	const struct fplinux_ui_session_message connect = {
		.type = FPLINUX_UI_SESSION_WIFI_REQUEST,
		.serial = 17,
		.wifi_request = {
			.action = FPLINUX_UI_WIFI_CONNECT_HIDDEN,
			.security = FPLINUX_UI_WIFI_WPA2,
			.ssid = "Hidden fixture",
			.key = "test-password",
			.save = true,
		},
	};
	struct fplinux_ui_session_message cancel = {
		.type = FPLINUX_UI_SESSION_WIFI_REQUEST,
		.serial = 18,
		.wifi_request = {
			.action = FPLINUX_UI_WIFI_CANCEL,
			.target = 16,
		},
	};

	test_wireless->state.enabled = true;
	settings = show_app(fixture, launcher, TEST_SETTINGS);
	response = wait_message(fixture, settings,
				FPLINUX_UI_SESSION_WIFI_STATE, NULL);
	CHECK(response.wifi_state.power == FPLINUX_UI_WIFI_ON);
	issue(fixture, settings, &connect);
	response = wait_message(fixture, settings,
				FPLINUX_UI_SESSION_WIFI_STATE, NULL);
	CHECK(response.wifi_state.link == FPLINUX_UI_WIFI_CONNECTING);
	CHECK(test_wireless->wifi_request &&
	      test_wireless->wifi_request != connect.serial);
	issue(fixture, settings, &cancel);
	response = wait_message(fixture, settings,
				FPLINUX_UI_SESSION_WIFI_RESULT, NULL);
	CHECK(response.serial == cancel.serial &&
	      response.wifi_result == FPLINUX_UI_WIFI_FAILED &&
	      !test_wireless->wifi_cancel);

	cancel.serial = 19;
	cancel.wifi_request.target = connect.serial;
	issue(fixture, settings, &cancel);
	CHECK(test_wireless->wifi_cancel &&
	      test_wireless->wifi_cancel != cancel.serial);
	test_wireless->wifi_ready = test_wireless->wifi_request;
	test_wireless->wifi_result = FPLINUX_UI_WIFI_APPLIED;
	wireless_notify(test_wireless);
	pump(fixture, 16);
	CHECK(!take_message(settings, FPLINUX_UI_SESSION_WIFI_RESULT, NULL,
			    &response));

	test_wireless->wifi_request = 0;
	test_wireless->wifi_ready = test_wireless->wifi_cancel;
	wireless_notify(test_wireless);
	response = wait_message(fixture, settings,
				FPLINUX_UI_SESSION_WIFI_RESULT, NULL);
	CHECK(response.serial == cancel.serial &&
	      response.wifi_result == FPLINUX_UI_WIFI_APPLIED);
	wifi_indicator = indicator(fixture);
	CHECK(!wifi_indicator.wifi_name[0]);
	clear_messages(fixture, launcher);
	issue(fixture, settings, &connect);
	ticket = test_wireless->wifi_request;
	test_wireless->wifi_request = 0;
	test_wireless->wifi_connected = (struct fplinux_ui_wifi_network){
		.id = 8,
		.name = "Hidden fixture",
		.security = FPLINUX_UI_WIFI_WPA2,
	};
	test_wireless->wifi_link = FPLINUX_UI_WIFI_ADDRESSING;
	wireless_notify(test_wireless);
	do {
		response = wait_message(fixture, launcher,
					FPLINUX_UI_SESSION_WIFI_STATUS, NULL);
	} while (response.wifi_status.link != FPLINUX_UI_WIFI_ADDRESSING);
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_ACTIVE, NULL,
			    &response));

	test_wireless->wifi_ready = ticket;
	test_wireless->wifi_link = FPLINUX_UI_WIFI_CONNECTED;
	wireless_notify(test_wireless);
	response = wait_message(fixture, settings,
				FPLINUX_UI_SESSION_WIFI_RESULT, NULL);
	CHECK(response.serial == connect.serial);
	do {
		response = wait_message(fixture, launcher,
					FPLINUX_UI_SESSION_WIFI_STATUS, NULL);
	} while (response.wifi_status.link != FPLINUX_UI_WIFI_CONNECTED);
	CHECK(!strcmp(response.wifi_status.name, "Hidden fixture"));
	response = active_for(fixture, launcher, TEST_SETTINGS);
	CHECK(response.status_bar.wifi);
	acknowledge(fixture, launcher, &response);
	wifi_indicator = indicator(fixture);
	CHECK(wifi_indicator.visible &&
	      !strcmp(wifi_indicator.wifi_name, "Hidden fixture"));
	CHECK(fplinux_session_focused_pid(fixture->session) == settings->pid);
	fixture->now_ms += 2000;
	wireless_notify(test_wireless);
	pump(fixture, 16);
	CHECK(indicator(fixture).visible);
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_ACTIVE, NULL,
			    &response));
	fixture->now_ms += 1001;
	pump(fixture, 16);
	wifi_indicator = indicator(fixture);
	CHECK(!wifi_indicator.visible && !wifi_indicator.wifi_name[0]);
	test_wireless->wifi_link = FPLINUX_UI_WIFI_NO_ADDRESS;
	wireless_notify(test_wireless);
	response = active_for(fixture, launcher, TEST_SETTINGS);
	CHECK(!response.status_bar.wifi);
	acknowledge(fixture, launcher, &response);

	test_wireless->wifi_link = FPLINUX_UI_WIFI_CONNECTED;
	wireless_notify(test_wireless);
	response = active_for(fixture, launcher, TEST_SETTINGS);
	CHECK(response.status_bar.wifi);
	acknowledge(fixture, launcher, &response);
	fplinux_session_home(fixture->session);
	response = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &response);
	issue(fixture, settings, &connect);
	response = wait_message(fixture, settings,
				FPLINUX_UI_SESSION_WIFI_RESULT, NULL);
	CHECK(response.serial == connect.serial &&
	      response.wifi_result == FPLINUX_UI_WIFI_FAILED &&
	      !test_wireless->wifi_request);
}

static void test_wifi_restore(struct fixture *fixture, const char *scenario)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_session_settings saved;
	struct fplinux_ui_session_message response;
	bool cancel = !strcmp(scenario, "wifi-restore-disabled");
	bool exhaust = !strcmp(scenario, "wifi-restore-exhausted");

	CHECK(test_wireless->pending && test_wireless->requested);
	finish_test_wireless(ETIMEDOUT);
	pump(fixture, 10);
	CHECK(!test_wireless->pending && !test_wireless->state.enabled);
	if (cancel) {
		set_quick_settings_view(fixture, launcher, true);
		send_setting(fixture, launcher,
			     (struct fplinux_ui_setting){
				     .kind = FPLINUX_UI_SETTING_WIFI,
				     .operation = FPLINUX_UI_SETTING_SET,
				     .value.enabled = false,
			     });
		CHECK(test_wireless->pending && !test_wireless->requested);
		finish_test_wireless(0);
		response = wait_setting(fixture, launcher,
					FPLINUX_UI_SESSION_SETTING,
					FPLINUX_UI_SETTING_WIFI);
		CHECK(!response.setting.value.enabled);
	} else {
		fixture->now_ms += 2000;
		pump(fixture, 10);
		CHECK(test_wireless->pending && test_wireless->requested);
		finish_test_wireless(EIO);
		pump(fixture, 10);
		CHECK(!test_wireless->pending && !test_wireless->state.enabled);
		fixture->now_ms += 2000;
		pump(fixture, 10);
		CHECK(test_wireless->pending && test_wireless->requested);
		finish_test_wireless(exhaust ? EIO : 0);
		pump(fixture, 10);
	}
	fixture->now_ms += 10000;
	pump(fixture, 10);
	CHECK(!test_wireless->pending);
	CHECK(test_wireless->state.enabled == (!cancel && !exhaust));
	CHECK(fplinux_session_settings_load(&saved, fixture->languages,
					    fixture->settings) &&
	      saved.wifi_enabled == !cancel);
}

static void test_wake_stays_dark_before_presentation(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);

	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_AUTO_LOCK,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.seconds = 0 });
	wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
		     FPLINUX_UI_SETTING_AUTO_LOCK);
	fplinux_session_home(fixture->session);
	struct fplinux_ui_session_message home =
		active_for(fixture, launcher, "");

	acknowledge(fixture, launcher, &home);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
	fixture->now_ms += 30000;
	pump(fixture, 4);
	CHECK(fplinux_session_is_locked(fixture->session));
	expect_number(fixture->brightness_effective, 0);
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_2));
	expect_number(fixture->brightness_effective, 0);
	fixture->now_ms += 101;
	pump(fixture, 4);
	/* A timer cannot establish that the lock screen reached the display. */
	expect_number(fixture->brightness_effective, 0);
	struct fplinux_ui_session_message active;

	do {
		active = wait_message(fixture, launcher,
				      FPLINUX_UI_SESSION_ACTIVE, NULL);
	} while (!active.locked ||
		 active.display != FPLINUX_UI_SESSION_DISPLAY_ON);
	fplinux_session_surface_committed(fixture->session, launcher->pid,
					  fixture->width, fixture->height);
	expect_number(fixture->brightness_effective, 0);
	pid_t pids[] = { launcher->pid };

	/* A commit without the current ACTIVE_ACK cannot confirm the scene. */
	fplinux_session_output_latched(fixture->session, 10, pids, 1);
	acknowledge(fixture, launcher, &active);
	fplinux_session_output_presented(fixture->session, 10);
	expect_number(fixture->brightness_effective, 0);
	fplinux_session_output_latched(fixture->session, 11, pids, 1);
	expect_number(fixture->brightness_effective, 0);
	fplinux_session_output_presented(fixture->session, 0);
	fplinux_session_output_presented(fixture->session, 10);
	expect_number(fixture->brightness_effective, 0);
	fplinux_session_output_presented(fixture->session, 11);
	expect_number(fixture->brightness_effective, 7);
	CHECK(fplinux_session_is_locked(fixture->session));
}

static struct fplinux_ui_session_message
wake_active(struct fixture *fixture, struct peer *launcher, const char *id)
{
	struct fplinux_ui_session_message active;

	do {
		active = active_for(fixture, launcher, id);
	} while (active.display != FPLINUX_UI_SESSION_DISPLAY_ON);
	return active;
}

static void sleep_and_wake(struct fixture *fixture)
{
	fixture->now_ms += 30000;
	pump(fixture, 4);
	expect_number(fixture->brightness_effective, 0);
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_2));
	expect_number(fixture->brightness_effective, 0);
}

static void commit_launcher(struct fixture *fixture, struct peer *launcher)
{
	fplinux_session_surface_committed(fixture->session, launcher->pid,
					  fixture->width, fixture->height);
}

static void test_wake_late_commit(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	pid_t pids[] = { launcher->pid };

	sleep_and_wake(fixture);
	struct fplinux_ui_session_message active =
		wake_active(fixture, launcher, "");

	/* The submitted frame still contains the buffer from before OFF. */
	fplinux_session_output_latched(fixture->session, 20, pids, 1);
	commit_launcher(fixture, launcher);
	acknowledge(fixture, launcher, &active);
	fplinux_session_output_presented(fixture->session, 20);
	expect_number(fixture->brightness_effective, 0);
	fplinux_session_output_latched(fixture->session, 21, pids, 1);
	expect_number(fixture->brightness_effective, 0);
	fplinux_session_output_presented(fixture->session, 21);
	expect_number(fixture->brightness_effective, 7);
}

static void test_wake_application_buffers(struct fixture *fixture,
					  bool fullscreen)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app;
	int x, y, width, height;

	if (fullscreen) {
		add_entry(fixture, TEST_APP, "fullscreen");
		app = launch_app(fixture, launcher, TEST_APP);
		struct fplinux_ui_session_message config =
			authenticate(fixture, app, NULL);

		CHECK(config.mode == FPLINUX_UI_SESSION_FULLSCREEN);
		commit_app(fixture, app, &config);
		wait_reaped(fixture, launcher->pid);
	} else {
		app = show_app(fixture, launcher, TEST_APP);
	}
	sleep_and_wake(fixture);
	CHECK(!fplinux_session_is_locked(fixture->session));
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	fplinux_session_surface_box(fixture->session,
				    fullscreen ? FPLINUX_UI_SESSION_FULLSCREEN :
						 FPLINUX_UI_SESSION_INTEGRATED,
				    &x, &y, &width, &height);
	fplinux_session_surface_committed(fixture->session, app->pid, width,
					  height);
	pid_t pids[] = { app->pid, launcher->pid };

	if (!fullscreen) {
		/* An integrated application's bars need their own fresh buffer. */
		fplinux_session_output_latched(fixture->session, 30, pids, 2);
		fplinux_session_output_presented(fixture->session, 30);
		expect_number(fixture->brightness_effective, 0);
		struct fplinux_ui_session_message active =
			wake_active(fixture, launcher, TEST_APP);

		commit_launcher(fixture, launcher);
		acknowledge(fixture, launcher, &active);
		/* Fresh bars outside this output submission still do not count. */
		fplinux_session_output_latched(fixture->session, 31, pids, 1);
		fplinux_session_output_presented(fixture->session, 31);
		expect_number(fixture->brightness_effective, 0);
	}
	fplinux_session_output_latched(fixture->session, 32, pids,
				       fullscreen ? 1 : 2);
	fixture->now_ms += 101;
	pump(fixture, 4);
	expect_number(fixture->brightness_effective, 0);
	fplinux_session_output_presented(fixture->session, 31);
	expect_number(fixture->brightness_effective, 0);
	fplinux_session_output_presented(fixture->session, 32);
	expect_number(fixture->brightness_effective, 7);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
}

static void test_wake_output_reset(struct fixture *fixture, bool new_wake)
{
	struct peer *launcher = start_launcher(fixture);
	pid_t pids[] = { launcher->pid };

	sleep_and_wake(fixture);
	struct fplinux_ui_session_message active =
		wake_active(fixture, launcher, "");

	commit_launcher(fixture, launcher);
	acknowledge(fixture, launcher, &active);
	fplinux_session_output_latched(fixture->session, 40, pids, 1);
	if (new_wake)
		sleep_and_wake(fixture);
	else
		fplinux_session_output_reset(fixture->session);
	fplinux_session_output_presented(fixture->session, 40);
	expect_number(fixture->brightness_effective, 0);
	if (new_wake) {
		active = wake_active(fixture, launcher, "");
		commit_launcher(fixture, launcher);
		acknowledge(fixture, launcher, &active);
	}
	fplinux_session_output_latched(fixture->session, 41, pids, 1);
	fplinux_session_output_presented(fixture->session, 41);
	expect_number(fixture->brightness_effective, 7);
}

static void test_wake_launcher_restart(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct command crash = { .type = COMMAND_CRASH };
	pid_t pids[] = { launcher->pid };

	sleep_and_wake(fixture);
	struct fplinux_ui_session_message active =
		wake_active(fixture, launcher, "");

	commit_launcher(fixture, launcher);
	acknowledge(fixture, launcher, &active);
	fplinux_session_output_latched(fixture->session, 50, pids, 1);
	send_command(launcher->fd, &crash);
	wait_reaped(fixture, launcher->pid);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	commit_launcher(fixture, launcher);
	fplinux_session_frame(fixture->session, launcher->pid);
	active = wake_active(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	fplinux_session_output_presented(fixture->session, 50);
	expect_number(fixture->brightness_effective, 0);
	pids[0] = launcher->pid;
	fplinux_session_output_latched(fixture->session, 51, pids, 1);
	fplinux_session_output_presented(fixture->session, 51);
	expect_number(fixture->brightness_effective, 7);
}

static void grant_light_effects(struct fixture *fixture, const char *id)
{
	char path[PATH_MAX], name[160];
	FILE *file;

	CHECK(snprintf(name, sizeof(name), "%s.desktop", id) <
	      (int)sizeof(name));
	path_join(path, fixture->applications, name);
	file = fopen(path, "a");
	CHECK(file);
	CHECK(fputs("X-FPLinux-LightEffects=true\n", file) >= 0);
	CHECK(fclose(file) == 0);
}

static struct fplinux_ui_session_message
light_request(struct fixture *fixture, struct peer *app, unsigned int resources,
	      unsigned int level, bool keypad, uint32_t serial, int error)
{
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_LIGHT_EFFECT,
		.serial = serial,
		.light_effect = { .resources = resources,
				  .display_level = level,
				  .keypad_on = keypad },
	};
	struct fplinux_ui_session_message response;

	issue(fixture, app, &request);
	response = wait_message(fixture, app,
				error ? FPLINUX_UI_SESSION_ERROR :
					FPLINUX_UI_SESSION_LIGHT_EFFECT,
				error ? "light_effect" : NULL);
	CHECK(response.serial == serial);
	if (error) {
		const char *reason = error == EAGAIN  ? "not-visible" :
				     error == ENOTSUP ? "unsupported" :
							"unavailable";

		CHECK(!strcmp(response.reason, reason) && !response.applied);
	} else
		CHECK(response.light_effect.resources == resources &&
		      response.light_effect.display_level == level &&
		      response.light_effect.keypad_on == keypad);
	return response;
}

static void test_light_effect_policy(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app;
	struct fplinux_ui_session_message config, response;

	grant_light_effects(fixture, TEST_SETTINGS);
	app = launch_app(fixture, launcher, TEST_SETTINGS);
	config = authenticate(fixture, app, NULL);
	CHECK(config.light_effects == 3);
	light_request(fixture, app, 3, 2, false, 1, EAGAIN);
	commit_app(fixture, app, &config);
	response = active_for(fixture, launcher, TEST_SETTINGS);
	acknowledge(fixture, launcher, &response);
	light_request(fixture, app, 3, 2, false, 3, 0);
	expect_number(fixture->brightness_effective, 2);
	expect_number(fixture->keypad_brightness, 0);
	expect_number(fixture->brightness_level, 7);
	CHECK(latest_levels(fixture, app)
		      .level[FPLINUX_SYSTEM_LEVEL_BRIGHTNESS]
		      .value == 7);
	send_setting(fixture, app,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_BRIGHTNESS,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.level = 4 });
	response = wait_setting(fixture, app, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_BRIGHTNESS);
	CHECK(response.setting.value.level == 4);
	expect_number(fixture->brightness_effective, 2);
	expect_number(fixture->brightness_level, 4);
	CHECK(latest_levels(fixture, app)
		      .level[FPLINUX_SYSTEM_LEVEL_BRIGHTNESS]
		      .value == 4);
	sync_fails = true;
	send_setting(fixture, app,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_BRIGHTNESS,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.level = 5 });
	response = wait_setting(fixture, app, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_BRIGHTNESS);
	CHECK(response.applied && response.storage_error == EIO &&
	      response.setting.value.level == 5);
	sync_fails = false;
	expect_number(fixture->brightness_effective, 2);
	light_request(fixture, app, 0, 0, false, 4, 0);
	expect_number(fixture->brightness_effective, 5);
	expect_number(fixture->keypad_brightness, 255);
}

static void test_light_effect_lifecycle(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app, *settings;
	struct fplinux_ui_session_message active;
	pid_t pid;

	grant_light_effects(fixture, TEST_APP);
	grant_light_effects(fixture, TEST_SETTINGS);
	app = show_app(fixture, launcher, TEST_APP);
	pid = app->pid;
	light_request(fixture, app, 3, 9, false, 1, 0);
	return_home(fixture, launcher);
	expect_number(fixture->brightness_effective, 7);
	expect_number(fixture->keypad_brightness, 255);
	light_request(fixture, app, 1, 2, false, 2, EAGAIN);
	CHECK(launch_app(fixture, launcher, TEST_APP)->pid == pid);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	expect_number(fixture->brightness_effective, 7);
	light_request(fixture, app, 3, 9, false, 4, 0);
	fixture->now_ms += 24000;
	pump(fixture, 4);
	expect_number(fixture->brightness_effective, 2);
	expect_number(fixture->keypad_brightness, 0);
	phone_gesture(fixture, FPLINUX_KEY_2);
	expect_number(fixture->brightness_effective, 7);
	expect_number(fixture->keypad_brightness, 255);
	return_home(fixture, launcher);
	settings = show_app(fixture, launcher, TEST_SETTINGS);
	light_request(fixture, settings, 1, 3, false, 1, 0);
	light_request(fixture, app, 0, 0, false, 5, 0);
	expect_number(fixture->brightness_effective, 3);
	send_type(fixture, settings, FPLINUX_UI_SESSION_EXIT);
	expect_number(fixture->brightness_effective, 7);
}

static void test_light_effect_capability_and_failure(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct peer *settings;
	struct fplinux_ui_session_message config;

	light_request(fixture, app, 1, 2, false, 1, ENOTSUP);
	return_home(fixture, launcher);
	grant_light_effects(fixture, TEST_SETTINGS);
	settings = launch_app(fixture, launcher, TEST_SETTINGS);
	config = authenticate(fixture, settings, NULL);
	CHECK(config.light_effects == 3);
	commit_app(fixture, settings, &config);
	config = active_for(fixture, launcher, TEST_SETTINGS);
	acknowledge(fixture, launcher, &config);
	fixture->fail_keypad = true;
	light_request(fixture, settings, 3, 2, false, 2, EIO);
	expect_number(fixture->brightness_effective, 7);
	expect_number(fixture->keypad_brightness, 255);
	light_request(fixture, settings, 1, 3, false, 3, 0);
	expect_number(fixture->brightness_effective, 3);
	light_request(fixture, settings, 0, 0, false, 4, 0);
	expect_number(fixture->brightness_effective, 7);
}

static void test_light_effect_missing_resources(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app;
	struct fplinux_ui_session_message config;

	grant_light_effects(fixture, TEST_APP);
	app = launch_app(fixture, launcher, TEST_APP);
	config = authenticate(fixture, app, NULL);
	CHECK(!config.light_effects);
	commit_app(fixture, app, &config);
	config = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &config);
	light_request(fixture, app, 3, 2, false, 1, ENOTSUP);
	light_request(fixture, app, 0, 0, false, 2, 0);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
}

static void test_keypad_light(struct fixture *fixture, bool binary)
{
	start_launcher(fixture);
	expect_number(fixture->keypad_brightness, binary ? 1 : 255);
	expect_file(fixture->keypad_trigger, "none");
	fixture->now_ms += 24000;
	pump(fixture, 4);
	expect_number(fixture->keypad_brightness, 0);
	phone_gesture(fixture, FPLINUX_KEY_2);
	expect_number(fixture->keypad_brightness, binary ? 1 : 255);
	fixture->now_ms += 30000;
	pump(fixture, 4);
	expect_number(fixture->keypad_brightness, 0);
	fplinux_session_destroy(fixture->session);
	fixture->session = NULL;
	expect_number(fixture->keypad_brightness, binary ? 1 : 37);
	expect_file(fixture->keypad_trigger, "timer");
}

static void test_settings_errors_time(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct fplinux_ui_session_message reply;
	const struct fplinux_ui_session_message unknown = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.name = "example-setting",
		.setting = { .kind = FPLINUX_UI_SETTING_UNKNOWN,
			     .operation = FPLINUX_UI_SETTING_INVALID },
	};
	struct fplinux_ui_setting_time time;

	issue(fixture, settings, &unknown);
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_ERROR,
			     FPLINUX_UI_SETTING_UNKNOWN);
	CHECK(!strcmp(reply.reason, "unknown-setting") &&
	      !strcmp(reply.name, "example-setting"));
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_SCREEN_OFF,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.seconds = 17 });
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_ERROR,
			     FPLINUX_UI_SETTING_SCREEN_OFF);
	CHECK(!strcmp(reply.reason, "invalid-value"));
	query_setting(fixture, settings, FPLINUX_UI_SETTING_SCREEN_OFF);
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_SCREEN_OFF);
	CHECK(reply.setting.value.seconds == 30);
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_BRIGHTNESS,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.level = 4 });
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_ERROR,
			     FPLINUX_UI_SETTING_BRIGHTNESS);
	CHECK(!strcmp(reply.reason, "unavailable"));
	query_setting(fixture, settings, FPLINUX_UI_SETTING_TIME);
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_TIME);
	time = reply.setting.value.time;
	CHECK(time.year == 2025 && time.month == 1 && time.day == 1 &&
	      time.hour == 0 && time.minute == 0 && time.second == 0);
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_TIME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.time = { .year = 2025,
					     .month = 2,
					     .day = 30,
					     .hour = 12,
					     .minute = 34 } });
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_ERROR,
			     FPLINUX_UI_SETTING_TIME);
	CHECK(!strcmp(reply.reason, "invalid-value"));
	CHECK(current_time == 1735689600);
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_TIME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.time = { .year = 2025,
					     .month = 2,
					     .day = 28,
					     .hour = 12,
					     .minute = 34 } });
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_TIME);
	time = reply.setting.value.time;
	CHECK(time.year == 2025 && time.month == 2 && time.day == 28 &&
	      time.hour == 12 && time.minute == 34 && time.second == 0);
	CHECK(current_time == 1740746040);
	clock_fails = true;
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_TIME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.time = { .year = 2025,
					     .month = 3,
					     .day = 1,
					     .hour = 1,
					     .minute = 2 } });
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_ERROR,
			     FPLINUX_UI_SETTING_TIME);
	CHECK(!strcmp(reply.reason, "failed"));
	CHECK(current_time == 1740746040);
}

struct settings_session_context {
	struct fixture *fixture;
	struct peer *launcher;
	struct peer *settings;
	size_t request_index;
	struct fplinux_ui_setting expected;
	unsigned int rejected_changes;
	bool save_failed;
	enum fplinux_storage_state storage_state;
	enum fplinux_storage_state cancel_storage_state;
	int cancel_storage_error;
	unsigned int sync_calls_after_failure;
	uint32_t redraw_serial;
};

static bool expected_setting_value(const struct fplinux_ui_setting *actual,
				   const struct fplinux_ui_setting *expected)
{
	if (actual->kind != expected->kind)
		return false;
	switch (actual->kind) {
	case FPLINUX_UI_SETTING_SCREEN_OFF:
		return actual->value.seconds == expected->value.seconds;
	case FPLINUX_UI_SETTING_THEME:
		return actual->value.theme == expected->value.theme;
	case FPLINUX_UI_SETTING_LOCALE:
		return !strcmp(actual->value.locale, expected->value.locale);
	default:
		return false;
	}
}

static void flush_settings_session(void *context, struct fplinux_ui *ui)
{
	struct settings_session_context *session = context;
	struct fplinux_ui_session_message message;
	bool progressed;

	do {
		progressed = false;
		while (settings_session_next_request(
			ui, &session->request_index, &message)) {
			issue(session->fixture, session->settings, &message);
			progressed = true;
		}
		pump(session->fixture, 10);
		while (session->settings->message_count) {
			message = session->settings->messages[0];
			--session->settings->message_count;
			memmove(session->settings->messages,
				&session->settings->messages[1],
				session->settings->message_count *
					sizeof(message));
			if (message.type == FPLINUX_UI_SESSION_ERROR &&
			    expected_setting_value(&message.setting,
						   &session->expected)) {
				CHECK(!strcmp(message.reason,
					      session->save_failed ?
						      "save-failed" :
						      "not-foreground"));
				if (session->save_failed) {
					CHECK(message.applied);
					if (message.setting.kind ==
						    FPLINUX_UI_SETTING_THEME ||
					    message.setting.kind ==
						    FPLINUX_UI_SETTING_LOCALE)
						CHECK(message.serial);
					CHECK(message.storage_state ==
						      session->storage_state &&
					      message.storage_error == EIO);
					session->redraw_serial = message.serial;
					session->sync_calls_after_failure =
						sync_calls;
				}
				++session->rejected_changes;
			}
			if (session->sync_calls_after_failure &&
			    session->expected.kind ==
				    FPLINUX_UI_SETTING_SCREEN_OFF &&
			    message.setting.kind ==
				    FPLINUX_UI_SETTING_BRIGHTNESS) {
				CHECK(message.type ==
					      FPLINUX_UI_SESSION_SETTING &&
				      message.applied &&
				      message.setting.value.level == 7);
				session->cancel_storage_state =
					message.storage_state;
				session->cancel_storage_error =
					message.storage_error;
			}
			settings_session_receive(ui, &message);
			progressed = true;
		}
	} while (progressed);
}

static void recover_settings_storage(void *context)
{
	struct settings_session_context *session = context;

	CHECK(session->rejected_changes == 1);
	CHECK(sync_calls == session->sync_calls_after_failure);
	expect_file(session->fixture->brightness_level, "7\n");
	expect_settings(
		session->fixture,
		EXPECT_SETTINGS(session->storage_state ==
						FPLINUX_STORAGE_UNPUBLISHED ?
					30 :
					60,
				FPLINUX_SESSION_AUTO_LOCK_OFF, 7, "en",
				"default", -1, -1, "AUTO"));
	sync_fails = false;
	directory_sync_fails = false;
}

static void
test_settings_preview_cancel_keeps_storage_retry(struct fixture *fixture,
						 bool published)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct settings_session_context context = {
		.fixture = fixture,
		.launcher = launcher,
		.settings = settings,
		.expected = { .kind = FPLINUX_UI_SETTING_SCREEN_OFF,
			      .value.seconds = 60 },
		.save_failed = true,
		.storage_state = published ?
					 FPLINUX_STORAGE_PUBLISHED_UNSYNCED :
					 FPLINUX_STORAGE_UNPUBLISHED,
	};
	const struct settings_session_boundary boundary = {
		.flush = flush_settings_session,
		.recover_storage = recover_settings_storage,
		.context = &context,
	};

	sync_fails = !published;
	directory_sync_fails = published;
	CHECK(settings_session_preview_retry_test(&boundary) == 0);
	CHECK(context.rejected_changes == 1);
	CHECK(context.cancel_storage_state == context.storage_state);
	CHECK(context.cancel_storage_error == EIO);
	CHECK(sync_calls > context.sync_calls_after_failure);
	expect_settings(fixture,
			EXPECT_SETTINGS(60, FPLINUX_SESSION_AUTO_LOCK_OFF, 7,
					"en", "default", -1, -1, "AUTO"));
}

static void home_settings_session(void *context)
{
	struct settings_session_context *session = context;

	return_home(session->fixture, session->launcher);
	CHECK(fplinux_session_theme(session->fixture->session) ==
	      FPLINUX_UI_SESSION_THEME_LIGHT);
}

static void resume_settings_session(void *context)
{
	struct settings_session_context *session = context;
	struct fplinux_ui_session_message snapshot =
		query_tasks(session->fixture, session->launcher);
	const struct fplinux_ui_session_task *task =
		task_record(&snapshot, TEST_SETTINGS);

	CHECK(task->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
	CHECK(session->rejected_changes == 1);
	CHECK(fplinux_session_theme(session->fixture->session) ==
	      FPLINUX_UI_SESSION_THEME_LIGHT);
	task_action(session->fixture, session->launcher,
		    FPLINUX_UI_SESSION_ACTIVATE, TEST_SETTINGS, task->token);
	struct fplinux_ui_session_message active =
		active_for(session->fixture, session->launcher, TEST_SETTINGS);

	CHECK(active.theme == FPLINUX_UI_SESSION_THEME_LIGHT);
	CHECK(!strcmp(active.locale, "en"));
	acknowledge(session->fixture, session->launcher, &active);
}

static void test_settings_choice_home_before_request(struct fixture *fixture,
						     bool theme)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct settings_session_context context = {
		.fixture = fixture,
		.launcher = launcher,
		.settings = settings,
		.expected =
			theme ?
				(struct fplinux_ui_setting){
					.kind = FPLINUX_UI_SETTING_THEME,
					.value.theme =
						FPLINUX_UI_SESSION_THEME_DARK } :
				(struct fplinux_ui_setting){
					.kind = FPLINUX_UI_SETTING_LOCALE,
					.value.locale = "fr" },
	};
	const struct settings_session_boundary boundary = {
		.flush = flush_settings_session,
		.home = home_settings_session,
		.resume = resume_settings_session,
		.context = &context,
	};

	CHECK(settings_session_test(theme, &boundary) == 0);
}

static void
test_settings_applied_error_rebuilds_before_ack(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	pid_t previous_launcher = launcher->pid;
	struct settings_session_context context = {
		.fixture = fixture,
		.launcher = launcher,
		.settings = settings,
		.expected = { .kind = FPLINUX_UI_SETTING_THEME,
			      .value.theme = FPLINUX_UI_SESSION_THEME_DARK },
		.save_failed = true,
		.storage_state = FPLINUX_STORAGE_UNPUBLISHED,
	};
	const struct settings_session_boundary boundary = {
		.flush = flush_settings_session,
		.context = &context,
	};

	sync_fails = true;
	CHECK(settings_session_save_failure_test(&boundary) == 0);
	sync_fails = false;
	CHECK(context.rejected_changes == 1 && context.redraw_serial);
	CHECK(fixture->frame_held);
	struct fplinux_ui_session_message redraw = {
		.type = FPLINUX_UI_SESSION_REDRAW_ACK,
		.serial = context.redraw_serial,
	};

	issue(fixture, settings, &redraw);
	CHECK(fixture->frame_held);
	wait_reaped(fixture, previous_launcher);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	fplinux_session_surface_committed(fixture->session, launcher->pid,
					  fixture->width, fixture->height);
	fplinux_session_frame(fixture->session, launcher->pid);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_SETTINGS);

	acknowledge(fixture, launcher, &active);
	CHECK(!fixture->frame_held);
}

static void
test_fullscreen_launch_retains_until_first_buffer(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_session_launch progress;

	add_entry(fixture, TEST_APP, "fullscreen");
	struct peer *app = launch_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message config =
		authenticate(fixture, app, NULL);

	CHECK(fixture->frame_held);
	fplinux_session_get_launch(fixture->session, &progress);
	CHECK(progress.active && !progress.shown);
	fixture->now_ms += 199;
	pump(fixture, 4);
	fplinux_session_get_launch(fixture->session, &progress);
	CHECK(fixture->frame_held && !progress.shown);
	++fixture->now_ms;
	pump(fixture, 4);
	fplinux_session_get_launch(fixture->session, &progress);
	CHECK(fixture->frame_held && progress.shown);
	commit_app(fixture, app, &config);
	CHECK(!fixture->frame_held);
	CHECK(fplinux_session_find_process(fixture->session, app->pid)->shown);
}

static void test_appearance_waits_for_both_frames(struct fixture *fixture,
						  bool redraw_first,
						  bool save_fails)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	pid_t previous_launcher = launcher->pid;
	struct fplinux_ui_session_message redraw = {
		.type = FPLINUX_UI_SESSION_REDRAW_ACK,
	};

	CHECK(!fixture->frame_held);
	sync_fails = save_fails;
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_THEME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.theme = FPLINUX_UI_SESSION_THEME_DARK });
	struct fplinux_ui_session_message reply =
		wait_setting(fixture, settings,
			     save_fails ? FPLINUX_UI_SESSION_ERROR :
					  FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_THEME);

	sync_fails = false;
	CHECK(reply.serial &&
	      reply.setting.value.theme == FPLINUX_UI_SESSION_THEME_DARK);
	CHECK(reply.applied);
	CHECK(reply.storage_state == (save_fails ? FPLINUX_STORAGE_UNPUBLISHED :
						   FPLINUX_STORAGE_DURABLE));
	CHECK(reply.storage_error == (save_fails ? EIO : 0));
	CHECK(fixture->frame_held);
	redraw.serial = reply.serial + 1;
	issue(fixture, settings, &redraw);
	CHECK(fixture->frame_held);
	redraw.serial = reply.serial;
	if (redraw_first) {
		issue(fixture, settings, &redraw);
		CHECK(fixture->frame_held);
	}
	wait_reaped(fixture, previous_launcher);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	fplinux_session_surface_committed(fixture->session, launcher->pid,
					  fixture->width, fixture->height);
	fplinux_session_frame(fixture->session, launcher->pid);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_SETTINGS);

	CHECK(active.theme == FPLINUX_UI_SESSION_THEME_DARK);
	CHECK(fixture->frame_held);
	acknowledge(fixture, launcher, &active);
	if (!redraw_first) {
		CHECK(fixture->frame_held);
		issue(fixture, settings, &redraw);
	}
	CHECK(!fixture->frame_held);
	CHECK(fplinux_session_focused_pid(fixture->session) == settings->pid);
	query_setting(fixture, settings, FPLINUX_UI_SETTING_THEME);
	reply = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_THEME);
	CHECK(!reply.serial &&
	      reply.setting.value.theme == FPLINUX_UI_SESSION_THEME_DARK);
}

static void test_appearance_leave_retains_scene(struct fixture *fixture,
						bool retain)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	pid_t previous_launcher = launcher->pid;

	fixture->visible_frame = 1;
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_THEME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.theme = FPLINUX_UI_SESSION_THEME_DARK });
	wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
		     FPLINUX_UI_SETTING_THEME);
	CHECK(fixture->frame_held && fixture->retained_frame == 1);
	wait_reaped(fixture, previous_launcher);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	fplinux_session_surface_committed(fixture->session, launcher->pid,
					  fixture->width, fixture->height);
	fplinux_session_frame(fixture->session, launcher->pid);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_SETTINGS);

	acknowledge(fixture, launcher, &active);
	CHECK(fixture->frame_held);
	if (!retain)
		set_close_decision(fixture, settings,
				   FPLINUX_UI_SESSION_CLOSE_NONE);
	if (retain)
		CHECK(!phone_gesture(fixture, FPLINUX_KEY_POWER));
	else
		send_type(fixture, settings, FPLINUX_UI_SESSION_EXIT);
	if (!retain) {
		struct fplinux_ui_session_message prepare =
			wait_message(fixture, settings,
				     FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
		const struct fplinux_session_process *process =
			fplinux_session_find_process(fixture->session,
						     settings->pid);

		CHECK(process && !process->closing &&
		      process->lifecycle == FPLINUX_UI_SESSION_FOREGROUND);
		answer_close(fixture, settings, prepare.serial,
			     FPLINUX_UI_SESSION_CLOSE_READY);
	}
	active = active_for(fixture, launcher, "");
	CHECK(fixture->frame_held && fixture->retained_frame == 1);
	acknowledge(fixture, launcher, &active);
	CHECK(!fixture->frame_held);
}

static void
test_close_and_appearance_require_separate_frames(struct fixture *fixture)
{
	const uint16_t initial[] = { 0x1111, 0x2222, 0x3333, 0x4444 };
	const uint16_t decision[] = { 0xffff, 0x0000, 0xffe0, 0x0000 };
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	pid_t previous_launcher = launcher->pid;

	present_scene(fixture, initial);
	set_close_decision(fixture, settings, FPLINUX_UI_SESSION_CLOSE_WAIT);
	send_type(fixture, settings, FPLINUX_UI_SESSION_EXIT);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, settings, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);

	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_THEME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.theme = FPLINUX_UI_SESSION_THEME_DARK });
	struct fplinux_ui_session_message reply =
		wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
			     FPLINUX_UI_SETTING_THEME);

	wait_reaped(fixture, previous_launcher);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	fplinux_session_surface_committed(fixture->session, launcher->pid,
					  fixture->width, fixture->height);
	fplinux_session_frame(fixture->session, launcher->pid);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_SETTINGS);

	acknowledge(fixture, launcher, &active);
	present_scene(fixture, decision);
	acknowledge_close(fixture, settings, prepare.serial);
	expect_scene(fixture, initial);
	struct fplinux_ui_session_message redraw = {
		.type = FPLINUX_UI_SESSION_REDRAW_ACK,
		.serial = reply.serial,
	};

	issue(fixture, settings, &redraw);
	expect_scene(fixture, decision);
}

static void test_surface_box(struct fixture *fixture, int top, int app_height)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = launch_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message config =
		authenticate(fixture, app, NULL);
	int x, y, width, height;

	CHECK(config.mode == FPLINUX_UI_SESSION_INTEGRATED);
	CHECK(config.screen_width == fixture->width &&
	      config.screen_height == fixture->height);
	fplinux_session_surface_box(fixture->session,
				    FPLINUX_UI_SESSION_INTEGRATED, &x, &y,
				    &width, &height);
	CHECK(x == 0 && y == top && width == fixture->width &&
	      height == app_height);
	fplinux_session_surface_box(fixture->session,
				    FPLINUX_UI_SESSION_FULLSCREEN, &x, &y,
				    &width, &height);
	CHECK(x == 0 && y == 0 && width == fixture->width &&
	      height == fixture->height);
}

static void test_battery_charger_wake(struct fixture *fixture,
				      const char *capacity, int percent,
				      const char *notice)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message active, next;

	clear_messages(fixture, launcher);
	write_file(fixture->charger_online, "1\n");
	fixture->now_ms += 2000;
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(active.status_bar.charging && active.status_bar.battery == 3 &&
	      !active.notice[0]);
	clear_messages(fixture, launcher);
	fixture->now_ms += 30000;
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(active.display == FPLINUX_UI_SESSION_DISPLAY_OFF);
	CHECK(active.status_bar.charging && active.status_bar.battery == 3 &&
	      !active.notice[0]);
	clear_messages(fixture, launcher);
	write_file(fixture->battery_capacity, capacity);
	fixture->now_ms += 2000;
	pump(fixture, 4);
	/* An idle charger poll must not refresh the battery while OFF. */
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_ACTIVE, NULL,
			    &active));
	write_file(fixture->charger_online, "0\n");
	fixture->now_ms += 2000;
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	/* Include the next dispatch's fresh reading, not only the wake message. */
	pump(fixture, 4);
	while (take_message(launcher, FPLINUX_UI_SESSION_ACTIVE, NULL, &next))
		active = next;
	CHECK(active.display == FPLINUX_UI_SESSION_DISPLAY_ON);
	CHECK(!active.status_bar.charging &&
	      active.status_bar.battery == percent);
	CHECK(!strcmp(active.notice, notice));
}

static struct fplinux_ui_session_message battery_notice(struct fixture *fixture,
							struct peer *launcher,
							const char *capacity,
							const char *notice)
{
	write_file(fixture->battery_capacity, capacity);
	fixture->now_ms += 60000;
	struct fplinux_ui_session_message active = wait_message(
		fixture, launcher, FPLINUX_UI_SESSION_ACTIVE, NULL);
	struct fplinux_ui_session_message next;

	while (take_message(launcher, FPLINUX_UI_SESSION_ACTIVE, NULL, &next))
		active = next;
	CHECK(!strcmp(active.notice, notice));
	return active;
}

static void test_levels_battery_notice_priority(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message keep_on = {
		.type = FPLINUX_UI_SESSION_KEEP_SCREEN_ON,
		.enabled = true,
	};
	struct fplinux_ui_session_message low;
	struct fplinux_ui_session_message current;
	struct fplinux_ui_session_message next;

	issue(fixture, app, &keep_on);
	issue(fixture, launcher, &keep_on);
	clear_messages(fixture, launcher);
	write_file(fixture->battery_capacity, "10\n");
	fixture->now_ms += 59999;
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(indicator(fixture).visible);
	++fixture->now_ms;
	pump(fixture, 10);
	low = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE, NULL);
	while (take_message(launcher, FPLINUX_UI_SESSION_ACTIVE, NULL, &next))
		low = next;
	CHECK(!strcmp(low.notice, "battery-low") &&
	      !indicator(fixture).visible);
	commit_launcher(fixture, launcher);
	acknowledge(fixture, launcher, &low);
	fplinux_session_set_launcher_shown(fixture->session, true);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(!indicator(fixture).visible);
	fixture->now_ms += 1501;
	pump(fixture, 4);
	CHECK(fplinux_session_launcher_on_top(fixture->session));
	clear_messages(fixture, launcher);
	current = battery_notice(fixture, launcher, "3\n", "battery-critical");
	acknowledge(fixture, launcher, &low);
	CHECK(!fplinux_session_launcher_on_top(fixture->session));
	CHECK(!indicator(fixture).visible);
	acknowledge(fixture, launcher, &current);
	CHECK(fplinux_session_launcher_on_top(fixture->session));
	CHECK(!indicator(fixture).visible);
	clear_messages(fixture, launcher);
	write_file(fixture->charger_online, "1\n");
	fixture->now_ms += 2000;
	pump(fixture, 10);
	current = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			       NULL);
	while (take_message(launcher, FPLINUX_UI_SESSION_ACTIVE, NULL, &next))
		current = next;
	CHECK(current.status_bar.charging && !current.notice[0] &&
	      !indicator(fixture).visible);
	CHECK(!fplinux_session_launcher_on_top(fixture->session));
	fplinux_session_set_launcher_shown(fixture->session, false);
	fixture->now_ms += 2000;
	pump(fixture, 4);
	CHECK(!indicator(fixture).visible);
}

static void test_battery_notice_waits_for_current_frame(struct fixture *fixture,
							bool upgrade)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message keep_on = {
		.type = FPLINUX_UI_SESSION_KEEP_SCREEN_ON,
		.enabled = true,
	};
	struct fplinux_ui_session_message ignored;

	issue(fixture, app, &keep_on);
	clear_messages(fixture, launcher);
	clear_messages(fixture, app);
	struct fplinux_ui_session_message low =
		battery_notice(fixture, launcher, "10\n", "battery-low");
	struct fplinux_ui_session_message current = low;

	CHECK(!fplinux_session_launcher_on_top(fixture->session));
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	CHECK(fplinux_session_find_process(fixture->session, app->pid)->shown);
	CHECK(phone_gesture(fixture, FPLINUX_KEY_2));
	CHECK(!take_message(app, FPLINUX_UI_SESSION_VISIBILITY, NULL,
			    &ignored));
	commit_launcher(fixture, launcher);
	CHECK(!fplinux_session_launcher_on_top(fixture->session));
	if (upgrade) {
		current = battery_notice(fixture, launcher, "3\n",
					 "battery-critical");
		acknowledge(fixture, launcher, &low);
		CHECK(!fplinux_session_launcher_on_top(fixture->session));
		CHECK(fplinux_session_focused_pid(fixture->session) ==
		      app->pid);
	} else {
		struct fplinux_ui_session_message stale = low;

		--stale.serial;
		acknowledge(fixture, launcher, &stale);
		CHECK(!fplinux_session_launcher_on_top(fixture->session));
	}
	acknowledge(fixture, launcher, &current);
	CHECK(fplinux_session_launcher_on_top(fixture->session));
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	fplinux_session_set_launcher_shown(fixture->session, true);
	pump(fixture, 4);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
	ignored =
		wait_message(fixture, app, FPLINUX_UI_SESSION_VISIBILITY, NULL);
	CHECK(!ignored.visible);
	if (upgrade) {
		struct fplinux_ui_session_message dismiss = {
			.type = FPLINUX_UI_SESSION_DISMISS,
			.notice = "battery-low",
		};

		issue(fixture, launcher, &dismiss);
		CHECK(fplinux_session_launcher_on_top(fixture->session));
		CHECK(fplinux_session_focused_pid(fixture->session) ==
		      launcher->pid);
	}
	struct fplinux_ui_session_message dismiss = {
		.type = FPLINUX_UI_SESSION_DISMISS,
	};

	strcpy(dismiss.notice, current.notice);
	issue(fixture, launcher, &dismiss);
	CHECK(!fplinux_session_launcher_on_top(fixture->session));
	fplinux_session_set_launcher_shown(fixture->session, false);
	pump(fixture, 4);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
	ignored =
		wait_message(fixture, app, FPLINUX_UI_SESSION_VISIBILITY, NULL);
	CHECK(ignored.visible);
}

static volatile sig_atomic_t clock_signal_stopped;

static void clock_signal_stop(int number)
{
	clock_signal_stopped = number;
}

/* A real child replaces only the ALSA/evdev signal process in host tests. */
static int run_clock_signal_peer(void)
{
	const char *path = getenv("FPLINUX_TEST_CLOCK_SIGNAL_FILE");
	const char *mode = getenv("FPLINUX_TEST_CLOCK_SIGNAL_MODE");
	struct sigaction action = { .sa_handler = clock_signal_stop };
	FILE *file;

	CHECK(path && mode);
	sigemptyset(&action.sa_mask);
	CHECK(sigaction(SIGTERM, &action, NULL) == 0);
	file = fopen(path, "a");
	CHECK(file);
	CHECK(fprintf(file, "start %ld\n", (long)getpid()) > 0);
	CHECK(fclose(file) == 0);
	if (!strcmp(mode, "fail"))
		return 1;
	while (!clock_signal_stopped) {
		struct timespec interval = { .tv_nsec = 20000000 };

		nanosleep(&interval, NULL);
	}
	file = fopen(path, "a");
	CHECK(file);
	CHECK(fprintf(file, "stop %ld\n", (long)getpid()) > 0);
	CHECK(fclose(file) == 0);
	return 0;
}

static pid_t wait_clock_signal(struct fixture *fixture, unsigned int starts,
			       unsigned int stops)
{
	uint64_t deadline = real_ms() + 2000;
	const char *path = getenv("FPLINUX_TEST_CLOCK_SIGNAL_FILE");
	pid_t last_pid = 0;

	do {
		FILE *file = fopen(path, "r");
		unsigned int started = 0, stopped = 0;
		char kind[16];
		long pid;

		if (file) {
			while (fscanf(file, "%15s %ld", kind, &pid) == 2) {
				if (!strcmp(kind, "start")) {
					++started;
					last_pid = (pid_t)pid;
				} else {
					CHECK(!strcmp(kind, "stop"));
					++stopped;
				}
			}
			CHECK(!ferror(file));
			CHECK(fclose(file) == 0);
		}
		if (started == starts && stopped == stops)
			return last_pid;
		pump(fixture, 2);
	} while (real_ms() < deadline);
	CHECK(false);
	return 0;
}

static struct fplinux_ui_session_message
clock_request(struct fixture *fixture, struct peer *peer, const char *name,
	      struct clock_request request, uint32_t serial)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_CLOCK,
		.serial = serial,
	};

	message.clock_request = request;
	issue(fixture, peer, &message);
	message = wait_message(fixture, peer, FPLINUX_UI_SESSION_CLOCK_REPLY,
			       NULL);
	CHECK(message.serial == serial);
	if (message.clock_reply.operation != request.op)
		fprintf(stderr, "unexpected operation in %s reply\n", name);
	CHECK(message.clock_reply.operation == request.op);
	return message;
}

static struct clock_model clock_snapshot(struct fixture *fixture,
					 struct peer *peer, uint32_t serial)
{
	struct fplinux_ui_session_message reply = clock_request(
		fixture, peer, "snapshot",
		(struct clock_request){ .op = CLOCK_REQUEST_SNAPSHOT }, serial);
	CHECK(reply.clock_reply.kind == FPLINUX_UI_CLOCK_SNAPSHOT);
	CHECK(reply.clock_reply.result.status == CLOCK_OK &&
	      reply.serial == serial);
	return reply.clock_reply.snapshot;
}

static struct fplinux_ui_session_message
clock_active(struct fixture *fixture, struct peer *launcher,
	     enum clock_event_kind kind, struct clock_ring *ring)
{
	struct fplinux_ui_session_message message;
	do {
		message = wait_message(fixture, launcher,
				       FPLINUX_UI_SESSION_ACTIVE, NULL);
		*ring = message.clock_ring;
	} while (ring->event.kind != kind);
	return message;
}

static void test_clock_home_presentation(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct fplinux_ui_session_message active;
	struct clock_ring ring;

	clear_messages(fixture, launcher);
	clock_request(fixture, clocks, "set-view",
		      (struct clock_request){ .op = CLOCK_REQUEST_SET_VIEW,
					      .view = 1 },
		      1);
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(active.clock_presentation.analog && !active.status_bar.alarm);
	acknowledge(fixture, launcher, &active);
	clock_request(fixture, clocks, "alarm-add",
		      (struct clock_request){ .op = CLOCK_REQUEST_ALARM_ADD,
					      .alarm = { .label = "Later",
							 .schedule = 0,
							 .once_utc = 1735690200,
							 .hour = 0,
							 .minute = 0,
							 .repeat_days = 0,
							 .enabled = true } },
		      2);
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(active.clock_presentation.alarm_utc == 1735690200 &&
	      active.status_bar.alarm);
	CHECK(!strcmp(active.clock_presentation.alarm_label, "Later"));
	acknowledge(fixture, launcher, &active);
	clock_request(fixture, clocks, "alarm-add",
		      (struct clock_request){ .op = CLOCK_REQUEST_ALARM_ADD,
					      .alarm = { .label = "Near",
							 .schedule = 0,
							 .once_utc = 1735689660,
							 .hour = 0,
							 .minute = 0,
							 .repeat_days = 0,
							 .enabled = true } },
		      3);
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(active.clock_presentation.alarm_utc == 1735689660);
	CHECK(!strcmp(active.clock_presentation.alarm_label, "Near"));
	acknowledge(fixture, launcher, &active);
	clock_request(fixture, clocks, "timer-set",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					      .seconds = 120 },
		      4);
	clear_messages(fixture, launcher);
	clock_request(fixture, clocks, "timer-start",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_START },
		      5);
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(active.clock_presentation.alarm_utc == 1735689660);
	CHECK(active.clock_presentation.timer_deadline_ms == 121000);
	CHECK(!active.clock_presentation.timer_remaining_ms);
	acknowledge(fixture, launcher, &active);
	clock_request(fixture, clocks, "timer-pause",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_PAUSE },
		      6);
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(!active.clock_presentation.timer_deadline_ms);
	CHECK(active.clock_presentation.timer_remaining_ms == 120000);
	acknowledge(fixture, launcher, &active);
	clock_request(
		fixture, clocks, "timer-resume",
		(struct clock_request){ .op = CLOCK_REQUEST_TIMER_RESUME }, 7);
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(active.clock_presentation.timer_deadline_ms == 121000);
	CHECK(!active.clock_presentation.timer_remaining_ms);
	acknowledge(fixture, launcher, &active);
	return_home(fixture, launcher);
	clear_messages(fixture, launcher);
	current_time += 5;
	fixture->now_ms += 5000;
	pump(fixture, 6);
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_ACTIVE, NULL,
			    &active));
	current_time += 55;
	fixture->now_ms += 55000;
	pump(fixture, 4);
	active = clock_active(fixture, launcher, CLOCK_EVENT_ALARM, &ring);
	CHECK(ring.event.id == 1 && !strcmp(ring.event.label, "Near"));
	CHECK(active.clock_presentation.alarm_utc == 1735690200);
	CHECK(active.clock_presentation.timer_deadline_ms == 121000);
	acknowledge(fixture, launcher, &active);
	clock_request(fixture, launcher, "snooze",
		      (struct clock_request){ .op = CLOCK_REQUEST_SNOOZE,
					      .event_id = 1,
					      .minutes = 2 },
		      8);
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(!active.clock_presentation.alarm_utc);
	CHECK(active.clock_presentation.snooze_deadline_ms == 181000 &&
	      active.status_bar.alarm);
	CHECK(!strcmp(active.clock_presentation.alarm_label, "Near"));
	CHECK(active.clock_presentation.timer_deadline_ms == 121000);
	acknowledge(fixture, launcher, &active);
	current_time += 60;
	fixture->now_ms += 60000;
	pump(fixture, 4);
	active = clock_active(fixture, launcher, CLOCK_EVENT_TIMER, &ring);
	CHECK(ring.event.id == 2);
	CHECK(!active.clock_presentation.timer_deadline_ms);
	CHECK(!active.clock_presentation.timer_remaining_ms);
	CHECK(active.clock_presentation.snooze_deadline_ms == 181000);
	acknowledge(fixture, launcher, &active);
	current_time += 60;
	fixture->now_ms += 60000;
	pump(fixture, 4);
	active = clock_active(fixture, launcher, CLOCK_EVENT_ALARM, &ring);
	CHECK(ring.event.id == 3 && ring.event.snoozed);
	CHECK(active.clock_presentation.alarm_utc == 1735690200);
	CHECK(!active.clock_presentation.snooze_deadline_ms);
	CHECK(active.clock_presentation.missed_total == 1);
	acknowledge(fixture, launcher, &active);
}

static void test_clock_realtime_alarm(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct fplinux_ui_session_message active;
	struct fplinux_ui_session_message reply;
	struct clock_model model;
	struct clock_ring ring;
	unsigned int armed;

	clock_request(fixture, clocks, "timer-set",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					      .seconds = 10 },
		      1);
	clear_messages(fixture, launcher);
	clock_request(fixture, clocks, "timer-start",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_START },
		      2);
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(active.clock_presentation.timer_deadline_ms == 11000 &&
	      !active.status_bar.alarm);
	acknowledge(fixture, launcher, &active);
	clock_request(fixture, clocks, "alarm-add",
		      (struct clock_request){ .op = CLOCK_REQUEST_ALARM_ADD,
					      .alarm = { .label = "Wake",
							 .schedule = 0,
							 .once_utc = 1735689660,
							 .hour = 0,
							 .minute = 0,
							 .repeat_days = 0,
							 .enabled = true } },
		      3);
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(active.status_bar.alarm);
	acknowledge(fixture, launcher, &active);
	CHECK(alarm_timer_fd >= 0);
	CHECK(fcntl(alarm_timer_fd, F_GETFD) & FD_CLOEXEC);
	CHECK(fcntl(alarm_timer_fd, F_GETFL) & O_NONBLOCK);
	CHECK(alarm_timer_flags ==
	      (TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET));
	CHECK(alarm_timer.it_value.tv_sec == 1735689660);
	CHECK(!alarm_timer.it_value.tv_nsec);
	CHECK(!alarm_timer.it_interval.tv_sec &&
	      !alarm_timer.it_interval.tv_nsec);
	armed = alarm_arm_count;
	pump(fixture, 4);
	CHECK(alarm_arm_count == armed);
	current_time -= 120;
	cancel_alarm_timer = true;
	pump(fixture, 4);
	CHECK(!cancel_alarm_timer && alarm_arm_count == armed + 1);
	CHECK(alarm_timer.it_value.tv_sec == 1735689660);
	model = clock_snapshot(fixture, clocks, 4);
	CHECK(model.active.kind == CLOCK_EVENT_NONE);
	CHECK(model.timer.state == CLOCK_TIMER_RUNNING);
	CHECK(model.timer.deadline_ms == 11000);
	current_time = 1735689659;
	cancel_alarm_timer = true;
	pump(fixture, 4);
	CHECK(!cancel_alarm_timer && alarm_arm_count == armed + 2);
	CHECK(alarm_timer.it_value.tv_sec == 1735689660);
	clear_messages(fixture, launcher);
	struct pollfd ready = {
		.fd = fplinux_session_get_fd(fixture->session),
		.events = POLLIN,
	};
	struct itimerspec delivery = { .it_value.tv_nsec = 1 };

	CHECK(poll(&ready, 1, 0) == 0);
	/* Deliver a real timerfd event without changing the host's wall clock. */
	CHECK(__real_timerfd_settime(alarm_timer_fd, 0, &delivery, NULL) == 0);
	CHECK(poll(&ready, 1, 100) == 1 && (ready.revents & POLLIN));
	current_time = 1735689660;
	pump(fixture, 4);
	active = clock_active(fixture, launcher, CLOCK_EVENT_ALARM, &ring);
	CHECK(ring.event.id == 1 && ring.event.due_wall_utc == 1735689660);
	CHECK(!alarm_timer.it_value.tv_sec && !alarm_timer.it_value.tv_nsec);
	CHECK(active.clock_presentation.timer_deadline_ms == 11000);
	CHECK(!active.clock_presentation.alarm_utc && !active.status_bar.alarm);
	acknowledge(fixture, launcher, &active);
	reply = clock_request(
		fixture, launcher, "snooze",
		(struct clock_request){ .op = CLOCK_REQUEST_SNOOZE,
					.event_id = 1,
					.minutes = 1 },
		5);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(active.status_bar.alarm &&
	      active.clock_presentation.snooze_deadline_ms == 61000);
	acknowledge(fixture, launcher, &active);
	reply = clock_request(
		fixture, clocks, "alarm-cancel-snooze",
		(struct clock_request){ .op = CLOCK_REQUEST_ALARM_CANCEL_SNOOZE,
					.id = 1 },
		6);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	active = wait_message(fixture, launcher, FPLINUX_UI_SESSION_ACTIVE,
			      NULL);
	CHECK(!active.status_bar.alarm &&
	      !active.clock_presentation.snooze_deadline_ms);

	/* The shared dispatch timer can wake earlier for other session work. */
	fixture->now_ms = 10950;
	model = clock_snapshot(fixture, clocks, 7);
	CHECK(model.active.kind == CLOCK_EVENT_NONE);
	CHECK(!monotonic_timer.it_value.tv_sec);
	CHECK(monotonic_timer.it_value.tv_nsec == 50000000);
	struct pollfd countdown = {
		.fd = monotonic_timer_fd,
		.events = POLLIN,
	};

	CHECK(poll(&countdown, 1, 1000) == 1 && (countdown.revents & POLLIN));
	fixture->now_ms = 11000;
	active = clock_active(fixture, launcher, CLOCK_EVENT_TIMER, &ring);
	CHECK(ring.event.due_monotonic_ms == 11000);
	CHECK(!active.clock_presentation.timer_deadline_ms);
	int descriptor = alarm_timer_fd;

	fplinux_session_destroy(fixture->session);
	fixture->session = NULL;
	CHECK(fcntl(descriptor, F_GETFD) == -1 && errno == EBADF);
}

static void test_clock_survives_home_close(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct fplinux_ui_session_message reply = clock_request(
		fixture, clocks, "timer-set",
		(struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					.seconds = 5 },
		1);

	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	reply = clock_request(
		fixture, clocks, "timer-start",
		(struct clock_request){ .op = CLOCK_REQUEST_TIMER_START }, 2);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	reply = clock_request(
		fixture, clocks, "stopwatch-start",
		(struct clock_request){ .op = CLOCK_REQUEST_STOPWATCH_START },
		3);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	struct clock_model snapshot = clock_snapshot(fixture, clocks, 4);

	CHECK(snapshot.timer.state == CLOCK_TIMER_RUNNING);
	CHECK(snapshot.timer.deadline_ms == 6000);
	CHECK(snapshot.stopwatch.running);
	return_home(fixture, launcher);
	struct fplinux_ui_session_message background = {
		.type = FPLINUX_UI_SESSION_CLOCK,
		.serial = 5,
		.clock_request.op = CLOCK_REQUEST_TIMER_STOP,
	};

	issue(fixture, clocks, &background);
	CHECK(!take_message(clocks, FPLINUX_UI_SESSION_CLOCK_REPLY, NULL,
			    &reply));
	struct fplinux_ui_session_message tasks =
		query_tasks(fixture, launcher);
	uint32_t clock_token = task_record(&tasks, TEST_CLOCK)->token;

	task_action(fixture, launcher, FPLINUX_UI_SESSION_ACTIVATE, TEST_CLOCK,
		    clock_token);
	struct fplinux_ui_session_message resumed =
		active_for(fixture, launcher, TEST_CLOCK);

	acknowledge(fixture, launcher, &resumed);
	CHECK(fplinux_session_focused_pid(fixture->session) == clocks->pid);
	snapshot = clock_snapshot(fixture, clocks, 6);
	CHECK(snapshot.timer.state == CLOCK_TIMER_RUNNING);
	send_type(fixture, clocks, FPLINUX_UI_SESSION_EXIT);
	struct fplinux_ui_session_message home =
		active_for(fixture, launcher, "");

	acknowledge(fixture, launcher, &home);
	wait_reaped(fixture, clocks->pid);
	struct peer *notes = show_app(fixture, launcher, TEST_APP);
	struct clock_ring ring;

	clear_messages(fixture, launcher);
	fixture->now_ms = 7000;
	current_time -= 3600;
	pump(fixture, 4);
	struct fplinux_ui_session_message active =
		clock_active(fixture, launcher, CLOCK_EVENT_TIMER, &ring);

	CHECK(ring.event.id == 1 && ring.event.source_id == 0);
	CHECK(ring.event.due_monotonic_ms == 6000);
	CHECK(!fplinux_session_launcher_on_top(fixture->session));
	CHECK(fplinux_session_focused_pid(fixture->session) == notes->pid);
	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_launcher_on_top(fixture->session));
	CHECK(fplinux_session_focused_pid(fixture->session) == notes->pid);
	fplinux_session_set_launcher_shown(fixture->session, true);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
	reply = clock_request(
		fixture, launcher, "dismiss",
		(struct clock_request){ .op = CLOCK_REQUEST_DISMISS,
					.event_id = 1 },
		7);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	CHECK(!fplinux_session_launcher_on_top(fixture->session));
	fplinux_session_set_launcher_shown(fixture->session, false);
	CHECK(fplinux_session_focused_pid(fixture->session) == notes->pid);
	return_home(fixture, launcher);
	clocks = show_app(fixture, launcher, TEST_CLOCK);
	snapshot = clock_snapshot(fixture, clocks, 8);
	CHECK(snapshot.timer.state == CLOCK_TIMER_FINISHED);
	CHECK(snapshot.stopwatch.running);
	CHECK(clock_model_stopwatch_elapsed(&snapshot) == 6000);
}

static void test_clock_authority(struct fixture *fixture, bool launcher_only)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *peer = launcher_only ?
				    launcher :
				    show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_CLOCK,
		.serial = 17,
		.app_id = TEST_CLOCK,
		.clock_request = { .op = CLOCK_REQUEST_TIMER_SET,
				   .seconds = 1 },
	};
	issue(fixture, peer, &request);
	/* Rejection closes the managed process; it may exit before forwarding
	 * a disconnect notification through the test-only observation channel.
	 */
	wait_reaped(fixture, peer->pid);
	CHECK(!take_message(peer, FPLINUX_UI_SESSION_CLOCK_REPLY, NULL,
			    &request));
	if (launcher_only) {
		launcher = wait_peer(fixture, TEST_LAUNCHER);
		authenticate(fixture, launcher, NULL);
		send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
		fplinux_session_surface_committed(fixture->session,
						  launcher->pid, fixture->width,
						  fixture->height);
		fplinux_session_frame(fixture->session, launcher->pid);
		struct fplinux_ui_session_message active =
			active_for(fixture, launcher, "");

		acknowledge(fixture, launcher, &active);
	}
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct clock_model model = clock_snapshot(fixture, clocks, 18);

	CHECK(model.timer.state == CLOCK_TIMER_STOPPED);
	CHECK(model.timer.duration_seconds == 0);
	fixture->now_ms += 2000;
	pump(fixture, 4);
	model = clock_snapshot(fixture, clocks, 19);
	CHECK(model.active.kind == CLOCK_EVENT_NONE);
	CHECK(model.timer.state == CLOCK_TIMER_STOPPED);
}

static void test_clock_save_retry_preserves_identity(struct fixture *fixture,
						     bool published)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	const struct clock_request add = {
		.op = CLOCK_REQUEST_ALARM_ADD,
		.alarm = { .label = "Wake",
			   .schedule = CLOCK_ALARM_ONCE,
			   .once_utc = 1735689660,
			   .enabled = true },
	};
	const struct clock_request same_add = {
		.alarm = { .enabled = true,
			   .once_utc = 1735689660,
			   .schedule = CLOCK_ALARM_ONCE,
			   .label = "Wake" },
		.op = CLOCK_REQUEST_ALARM_ADD,
	};
	struct fplinux_ui_session_message reply;
	struct clock_model model;
	struct clock_result result;
	sync_fails = !published;
	directory_sync_fails = published;
	reply = clock_request(fixture, clocks, "alarm-add", add, 11);
	CHECK(clock_reply_status(&reply) == CLOCK_STORAGE_ERROR);
	CHECK(reply.clock_reply.kind == FPLINUX_UI_CLOCK_SNAPSHOT);
	model = reply.clock_reply.snapshot;
	result = reply.clock_reply.result;
	CHECK(result.applied == published && result.storage.error == EIO);
	CHECK(result.storage.state ==
	      (published ? FPLINUX_STORAGE_PUBLISHED_UNSYNCED :
			   FPLINUX_STORAGE_UNPUBLISHED));
	CHECK(model.alarm_count == (published ? 1 : 0));
	CHECK(model.next_alarm_id == (published ? 2 : 1));
	sync_fails = false;
	directory_sync_fails = false;
	model = clock_snapshot(fixture, clocks, 12);
	CHECK(model.alarm_count == (published ? 1 : 0));
	CHECK(model.next_alarm_id == (published ? 2 : 1));
	reply = clock_request(fixture, clocks, "alarm-add", add, 11);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	/* A successful reply may be lost; the same semantic request is retried. */
	reply = clock_request(fixture, clocks, "alarm-add", same_add, 11);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	model = clock_snapshot(fixture, clocks, 13);
	CHECK(model.alarm_count == 1 && model.alarms[0].id == 1);
	CHECK(model.next_alarm_id == 2);
	reply = clock_request(
		fixture, clocks, "alarm-add",
		(struct clock_request){ .op = CLOCK_REQUEST_ALARM_ADD,
					.alarm = { .label = "Other",
						   .schedule = 0,
						   .once_utc = 1735689660,
						   .hour = 0,
						   .minute = 0,
						   .repeat_days = 0,
						   .enabled = true } },
		11);
	CHECK(clock_reply_status(&reply) == CLOCK_INVALID);
	reply = clock_request(
		fixture, clocks, "timer-set",
		(struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					.seconds = 90 },
		11);
	CHECK(clock_reply_status(&reply) == CLOCK_INVALID);
	model = clock_snapshot(fixture, clocks, 14);
	CHECK(model.alarm_count == 1 && model.timer.duration_seconds == 0);
}

static void
test_clock_save_checkpoints_current_model_without_edit(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct clock_model model;
	struct clock_result result;
	directory_sync_fails = true;
	struct fplinux_ui_session_message reply = clock_request(
		fixture, clocks, "alarm-add",
		(struct clock_request){ .op = CLOCK_REQUEST_ALARM_ADD,
					.alarm = { .label = "Wake",
						   .schedule = 0,
						   .once_utc = 1735689660,
						   .hour = 0,
						   .minute = 0,
						   .repeat_days = 0,
						   .enabled = true } },
		11);

	CHECK(clock_reply_status(&reply) == CLOCK_STORAGE_ERROR);
	reply = clock_request(
		fixture, clocks, "stopwatch-start",
		(struct clock_request){ .op = CLOCK_REQUEST_STOPWATCH_START },
		12);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	current_time += 60;
	fixture->now_ms += 60000;
	pump(fixture, 4);
	directory_sync_fails = false;
	reply = clock_request(
		fixture, clocks, "save",
		(struct clock_request){ .op = CLOCK_REQUEST_SAVE }, 13);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	CHECK(reply.clock_reply.kind == FPLINUX_UI_CLOCK_SNAPSHOT);
	model = reply.clock_reply.snapshot;
	result = reply.clock_reply.result;
	CHECK(result.applied && result.status == CLOCK_OK &&
	      reply.serial == 13);
	CHECK(result.storage.state == FPLINUX_STORAGE_DURABLE &&
	      !result.storage.error);
	CHECK(model.alarm_count == 1 && model.alarms[0].id == 1);
	CHECK(model.alarms[0].generation == 1 && model.next_alarm_id == 2);
	CHECK(model.active.id == 1 && model.active.generation == 1);
	CHECK(model.stopwatch.running && model.stopwatch.elapsed_ms == 60000);
}

static void test_clock_locked_ring_keys(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct fplinux_ui_session_message reply = clock_request(
		fixture, clocks, "alarm-add",
		(struct clock_request){ .op = CLOCK_REQUEST_ALARM_ADD,
					.alarm = { .label = "Wake",
						   .schedule = 0,
						   .once_utc = 1735689660,
						   .hour = 0,
						   .minute = 0,
						   .repeat_days = 0,
						   .enabled = true } },
		1);

	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	return_home(fixture, launcher);
	struct fplinux_ui_session_message select = {
		.type = FPLINUX_UI_SESSION_SELECT,
		.launcher_view = FPLINUX_UI_LAUNCHER_VIEW_HOME,
	};

	issue(fixture, launcher, &select);
	phone_gesture(fixture, FPLINUX_KEY_POWER);
	CHECK(fplinux_session_is_locked(fixture->session));
	current_time += 60;
	fixture->now_ms += 60000;
	pump(fixture, 4);
	struct clock_ring ring;
	struct fplinux_ui_session_message active =
		clock_active(fixture, launcher, CLOCK_EVENT_ALARM, &ring);

	CHECK(ring.event.id == 1 && !strcmp(ring.event.label, "Wake"));
	CHECK(active.locked && active.display == FPLINUX_UI_SESSION_DISPLAY_ON);
	CHECK(fplinux_session_wake_pending(fixture->session));
	struct fplinux_ui_session_message first_active = active;

	acknowledge(fixture, launcher, &active);
	fplinux_session_set_launcher_shown(fixture->session, true);
	CHECK(fplinux_session_is_locked(fixture->session));
	CHECK(fplinux_session_key(fixture->session, FPLINUX_KEY_SOFT_LEFT, true,
				  fixture->now_ms));
	reply = clock_request(
		fixture, launcher, "snooze",
		(struct clock_request){ .op = CLOCK_REQUEST_SNOOZE,
					.event_id = 1,
					.minutes = 1 },
		2);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	CHECK(!fplinux_session_key(fixture->session, FPLINUX_KEY_SOFT_LEFT,
				   false, fixture->now_ms + 1));
	CHECK(fplinux_session_is_locked(fixture->session));
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_STAR));
	clear_messages(fixture, launcher);
	fixture->now_ms += 60000;
	pump(fixture, 4);
	active = clock_active(fixture, launcher, CLOCK_EVENT_ALARM, &ring);
	CHECK(ring.event.id == 2 && ring.event.snoozed);
	CHECK(active.serial != first_active.serial);
	acknowledge(fixture, launcher, &first_active);
	CHECK(!fplinux_session_key(fixture->session, FPLINUX_KEY_SOFT_RIGHT,
				   true, fixture->now_ms));
	CHECK(!fplinux_session_key(fixture->session, FPLINUX_KEY_SOFT_RIGHT,
				   false, fixture->now_ms));
	acknowledge(fixture, launcher, &active);
	CHECK(!fplinux_session_key(fixture->session, FPLINUX_KEY_SOFT_RIGHT,
				   false, fixture->now_ms));
	CHECK(fplinux_session_key(fixture->session, FPLINUX_KEY_SOFT_RIGHT,
				  true, fixture->now_ms));
	CHECK(fplinux_session_key(fixture->session, FPLINUX_KEY_SOFT_RIGHT,
				  false, fixture->now_ms + 1));
	reply = clock_request(
		fixture, launcher, "dismiss",
		(struct clock_request){ .op = CLOCK_REQUEST_DISMISS,
					.event_id = 1 },
		3);
	CHECK(clock_reply_status(&reply) == CLOCK_STALE_EVENT);
	reply = clock_request(
		fixture, launcher, "dismiss",
		(struct clock_request){ .op = CLOCK_REQUEST_DISMISS,
					.event_id = 2 },
		4);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	CHECK(fplinux_session_is_locked(fixture->session));
}

static void test_clock_recovers_after_reset_rtc(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct fplinux_ui_session_message reply = clock_request(
		fixture, clocks, "snapshot",
		(struct clock_request){ .op = CLOCK_REQUEST_SNAPSHOT }, 1);

	CHECK(reply.clock_reply.kind == FPLINUX_UI_CLOCK_UNAVAILABLE);
	CHECK(reply.clock_reply.kind == FPLINUX_UI_CLOCK_UNAVAILABLE);
	CHECK(fplinux_session_focused_pid(fixture->session) == clocks->pid);
	current_time = 1735689600;
	pump(fixture, 4);
	struct clock_model model = clock_snapshot(fixture, clocks, 2);

	CHECK(model.wall_utc == 1735689600 && model.alarm_count == 0);
	reply = clock_request(
		fixture, clocks, "timer-set",
		(struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					.seconds = 2 },
		3);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	reply = clock_request(
		fixture, clocks, "timer-start",
		(struct clock_request){ .op = CLOCK_REQUEST_TIMER_START }, 4);
	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	fixture->now_ms += 2000;
	pump(fixture, 4);
	struct clock_ring ring;

	clock_active(fixture, launcher, CLOCK_EVENT_TIMER, &ring);
	CHECK(ring.event.id == 1 && ring.event.due_monotonic_ms == 3000);
}

static void test_clock_restart_needs_new_ring_frame(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct command crash = { .type = COMMAND_CRASH };
	struct clock_ring ring;

	clock_request(fixture, clocks, "timer-set",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					      .seconds = 1 },
		      1);
	clock_request(fixture, clocks, "timer-start",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_START },
		      2);
	fixture->now_ms += 1000;
	pump(fixture, 4);
	struct fplinux_ui_session_message active =
		clock_active(fixture, launcher, CLOCK_EVENT_TIMER, &ring);

	acknowledge(fixture, launcher, &active);
	fplinux_session_set_launcher_shown(fixture->session, true);
	CHECK(fplinux_session_launcher_on_top(fixture->session));
	send_command(launcher->fd, &crash);
	wait_reaped(fixture, launcher->pid);
	launcher = wait_peer(fixture, TEST_LAUNCHER);
	authenticate(fixture, launcher, NULL);
	send_type(fixture, launcher, FPLINUX_UI_SESSION_READY);
	fplinux_session_surface_committed(fixture->session, launcher->pid,
					  fixture->width, fixture->height);
	fplinux_session_frame(fixture->session, launcher->pid);
	CHECK(!fplinux_session_launcher_on_top(fixture->session));
	CHECK(fplinux_session_focused_pid(fixture->session) == clocks->pid);
	active = clock_active(fixture, launcher, CLOCK_EVENT_TIMER, &ring);
	CHECK(ring.event.id == 1);
	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_launcher_on_top(fixture->session));
	fplinux_session_set_launcher_shown(fixture->session, true);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
}

static unsigned int audio_count(struct fixture *fixture,
				enum fplinux_audio_control_type kind, pid_t pid)
{
	unsigned int count = 0;

	for (size_t i = 0; i < fixture->audio_message_count; ++i) {
		const struct fplinux_audio_control *message =
			&fixture->audio_messages[i];

		if (message->type != kind)
			continue;
		switch (kind) {
		case FPLINUX_AUDIO_CONTROL_APP:
			count += message->app.pid == pid;
			break;
		case FPLINUX_AUDIO_CONTROL_CLOCK:
			count += message->clock.pid == pid;
			break;
		case FPLINUX_AUDIO_CONTROL_GONE:
			count += message->gone == pid;
			break;
		default:
			CHECK(false);
		}
	}
	return count;
}

static int audio_audible(struct fixture *fixture, pid_t pid)
{
	int value = -1;

	for (size_t i = 0; i < fixture->audio_message_count; ++i) {
		const struct fplinux_audio_control *message =
			&fixture->audio_messages[i];

		if (message->type == FPLINUX_AUDIO_CONTROL_ELIGIBLE &&
		    message->eligible.pid == pid)
			value = message->eligible.enabled;
	}
	return value;
}

static void start_vibration(struct fixture *fixture, struct peer *app)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_VIBRATE,
		.pattern_count = 3,
		.pattern = { 0, 1000, 1000 },
		.repeat = true,
	};

	/* A second request observes the motor's minimum gap after the last stop. */
	fixture->now_ms += 100;
	issue(fixture, app, &message);
	CHECK(fixture->vibrator_on);
}

static void test_volume_classes(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct fplinux_ui_session_message response;

	fixture->hold_audio_ack = true;
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_VOLUME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.level = 0 });
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_MEDIA, 0));
	query_setting(fixture, settings, FPLINUX_UI_SETTING_ALARM_VOLUME);
	response = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_ALARM_VOLUME);
	CHECK(response.setting.value.level == 10);
	CHECK(!take_setting(settings, FPLINUX_UI_SESSION_SETTING,
			    FPLINUX_UI_SETTING_VOLUME, &response));
	acknowledge_audio(fixture);
	response = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME);
	CHECK(response.applied && response.setting.value.level == 0);
	expect_saved_volume(fixture, "0");
	fixture->hold_audio_ack = true;
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW,
			     .operation = FPLINUX_UI_SETTING_PREVIEW,
			     .value.level = 3 });
	CHECK(audio_ack_is(fixture, FPLINUX_AUDIO_ALARM, 3));
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_ALARM_VOLUME_PREVIEW,
			     .operation = FPLINUX_UI_SETTING_CANCEL });
	acknowledge_audio(fixture);
	response = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_ALARM_VOLUME);
	CHECK(response.setting.value.level == 10);
	CHECK(fixture->audio_volume == 0 && fixture->audio_alarm_volume == 10);
	expect_saved_volume(fixture, "0");
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_ALARM_VOLUME,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.level = 0 });
	response = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_ALARM_VOLUME);
	CHECK(response.applied &&
	      response.storage_state == FPLINUX_STORAGE_DURABLE);
	expect_settings(fixture, EXPECT_SETTINGS(30, 0, 7, "en", "default", 0,
						 0, "AUTO"));
}

static void test_volume_ringing_keys(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct clock_ring ring;
	struct fplinux_ui_session_message active;

	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(fixture->audio_volume == 9 && fixture->audio_alarm_volume == 10);
	clock_request(fixture, clocks, "timer-set",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					      .seconds = 1 },
		      1);
	clock_request(fixture, clocks, "timer-start",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_START },
		      2);
	fixture->now_ms += 1000;
	pump(fixture, 20);
	active = clock_active(fixture, launcher, CLOCK_EVENT_TIMER, &ring);
	acknowledge(fixture, launcher, &active);
	fplinux_session_set_launcher_shown(fixture->session, true);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(fixture->audio_volume == 9 && fixture->audio_alarm_volume == 9);
	clock_request(fixture, launcher, "dismiss",
		      (struct clock_request){ .op = CLOCK_REQUEST_DISMISS,
					      .event_id = 1 },
		      3);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(fixture->audio_volume == 8 && fixture->audio_alarm_volume == 9);
}

static void test_media_relative_volume(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message response;
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.serial = 41,
		.setting = { .kind = FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP,
			     .operation = FPLINUX_UI_SETTING_STEP,
			     .value.step = -1 },
	};

	issue(fixture, app, &request);
	response = wait_setting(fixture, app, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP);
	CHECK(response.serial == 41 && response.applied &&
	      response.setting.value.level == 9);
	expect_saved_volume(fixture, "9");
	query_setting(fixture, app, FPLINUX_UI_SETTING_VOLUME);
	response = wait_setting(fixture, app, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_VOLUME);
	CHECK(response.setting.value.level == 9);
	request.serial = 42;
	request.setting.operation = FPLINUX_UI_SETTING_INVALID;
	issue(fixture, app, &request);
	response = wait_setting(fixture, app, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP);
	CHECK(response.serial == 42 &&
	      !strcmp(response.reason, "invalid-value"));
	return_home(fixture, launcher);
	request.serial = 43;
	request.setting.operation = FPLINUX_UI_SETTING_STEP;
	issue(fixture, app, &request);
	response = wait_setting(fixture, app, FPLINUX_UI_SESSION_ERROR,
				FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP);
	CHECK(response.serial == 43 &&
	      !strcmp(response.reason, "not-foreground") &&
	      fixture->audio_volume == 9);
}

static void test_volume_keyguard_alarm(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct clock_ring ring;
	struct fplinux_ui_session_message active;
	struct fplinux_ui_session_message select = {
		.type = FPLINUX_UI_SESSION_SELECT,
		.launcher_view = FPLINUX_UI_LAUNCHER_VIEW_HOME,
	};

	clock_request(fixture, clocks, "timer-set",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					      .seconds = 1 },
		      1);
	clock_request(fixture, clocks, "timer-start",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_START },
		      2);
	return_home(fixture, launcher);
	issue(fixture, launcher, &select);
	phone_gesture(fixture, FPLINUX_KEY_POWER);
	CHECK(fplinux_session_is_locked(fixture->session));
	fixture->now_ms += 1000;
	pump(fixture, 20);
	active = clock_active(fixture, launcher, CLOCK_EVENT_TIMER, &ring);
	CHECK(active.locked && active.display == FPLINUX_UI_SESSION_DISPLAY_ON);
	commit_launcher(fixture, launcher);
	acknowledge(fixture, launcher, &active);
	fplinux_session_set_launcher_shown(fixture->session, true);
	pid_t pids[] = { launcher->pid };

	fplinux_session_output_latched(fixture->session, 1, pids, 1);
	fplinux_session_output_presented(fixture->session, 1);
	CHECK(!fplinux_session_wake_pending(fixture->session));
	volume_key(fixture, KEY_VOLUMEDOWN, true);
	pump(fixture, 10);
	CHECK(fixture->audio_alarm_volume == 9 && fixture->audio_volume == 10);
	CHECK(indicator(fixture).visible &&
	      indicator(fixture).kind == FPLINUX_SYSTEM_LEVEL_ALARM &&
	      indicator(fixture).level.value == 9);
	fixture->now_ms += 500;
	pump(fixture, 10);
	CHECK(fixture->audio_alarm_volume == 8 && fixture->audio_volume == 10);
	volume_key(fixture, KEY_VOLUMEDOWN, false);
	fixture->now_ms += 200;
	pump(fixture, 10);
	CHECK(fixture->audio_alarm_volume == 8);
	volume_key(fixture, KEY_VOLUMEUP, true);
	pump(fixture, 10);
	CHECK(fixture->audio_alarm_volume == 9);
	clock_request(fixture, launcher, "dismiss",
		      (struct clock_request){ .op = CLOCK_REQUEST_DISMISS,
					      .event_id = 1 },
		      3);
	fixture->now_ms += 600;
	pump(fixture, 10);
	volume_key(fixture, KEY_VOLUMEUP, false);
	volume_gesture(fixture, KEY_VOLUMEDOWN);
	CHECK(fplinux_session_is_locked(fixture->session));
	CHECK(fixture->audio_alarm_volume == 9 && fixture->audio_volume == 10);
	CHECK(!indicator(fixture).visible);
}

static void test_output_controls(struct fixture *fixture, bool headphones,
				 bool failure)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);
	struct fplinux_ui_session_message response;
	enum fplinux_audio_route route =
		headphones ? FPLINUX_AUDIO_ROUTE_HEADPHONES :
			     FPLINUX_AUDIO_ROUTE_SPEAKER;

	if (headphones) {
		fixture->audio_status.applied_route =
			FPLINUX_AUDIO_ROUTE_HEADPHONES;
		fixture->audio_status.speaker = false;
		fixture->audio_status.headphones = true;
	}
	query_setting(fixture, settings, FPLINUX_UI_SETTING_AUDIO_OUTPUTS);
	response = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_AUDIO_OUTPUTS);
	CHECK(response.setting.value.routes ==
	      (FPLINUX_UI_AUDIO_OUTPUT(FPLINUX_AUDIO_ROUTE_AUTO) |
	       FPLINUX_UI_AUDIO_OUTPUT(route)));
	query_setting(fixture, settings,
		      FPLINUX_UI_SETTING_AUDIO_OUTPUT_ACTIVE);
	response = wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_AUDIO_OUTPUT_ACTIVE);
	CHECK(response.setting.value.route == route);
	fixture->fail_audio_output = failure;
	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_AUDIO_OUTPUT,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.route = route });
	response = wait_setting(fixture, settings,
				failure ? FPLINUX_UI_SESSION_ERROR :
					  FPLINUX_UI_SESSION_SETTING,
				FPLINUX_UI_SETTING_AUDIO_OUTPUT);
	if (failure) {
		CHECK(!response.applied &&
		      !strcmp(response.reason, "unavailable"));
		query_setting(fixture, settings,
			      FPLINUX_UI_SETTING_AUDIO_OUTPUT);
		response = wait_setting(fixture, settings,
					FPLINUX_UI_SESSION_SETTING,
					FPLINUX_UI_SETTING_AUDIO_OUTPUT);
		CHECK(response.setting.value.route == FPLINUX_AUDIO_ROUTE_AUTO);
	} else {
		CHECK(response.applied &&
		      response.storage_state == FPLINUX_STORAGE_DURABLE);
		expect_settings(
			fixture,
			EXPECT_SETTINGS(30, 0, 7, "en", "default", -1, -1,
					headphones ? "HEADPHONES" : "SPEAKER"));
	}
}

static void add_background_entry(struct fixture *fixture, const char *id)
{
	char path[PATH_MAX], name[160];
	FILE *file;

	add_entry(fixture, id, "integrated");
	CHECK(snprintf(name, sizeof(name), "%s.desktop", id) <
	      (int)sizeof(name));
	path_join(path, fixture->applications, name);
	file = fopen(path, "a");
	CHECK(file && fputs("X-FPLinux-BackgroundAudio=true\n", file) >= 0);
	CHECK(fclose(file) == 0);
}

static void test_media_background_grant(struct fixture *fixture)
{
	const char *second_id = "org.fplinux.background";
	struct peer *launcher = start_launcher(fixture);
	struct peer *first;
	struct peer *second;
	struct fplinux_ui_session_message config;
	struct fplinux_ui_session_message active;
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_VIBRATE,
		.pattern_count = 2,
		.pattern = { 0, 1000 },
	};

	add_background_entry(fixture, TEST_APP);
	add_background_entry(fixture, second_id);
	first = launch_app(fixture, launcher, TEST_APP);
	config = authenticate(fixture, first, NULL);
	CHECK(config.audio && config.background_audio && config.vibration);
	commit_app(fixture, first, &config);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	return_home(fixture, launcher);
	CHECK(audio_audible(fixture, first->pid) == 0);
	issue(fixture, first, &request);
	CHECK(!fixture->vibrator_on);
	second = show_app(fixture, launcher, second_id);
	config = wait_message(fixture, first, FPLINUX_UI_SESSION_CONFIG, NULL);
	CHECK(config.audio && !config.background_audio && config.vibration);
	CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_APP, first->pid) == 1);
	CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_APP, second->pid) ==
	      1);
}

static void audio_activity(struct fixture *fixture, pid_t pid, uid_t uid,
			   enum fplinux_audio_activity state)
{
	const struct fplinux_audio_control message = {
		.type = FPLINUX_AUDIO_CONTROL_ACTIVITY,
		.activity = { .pid = pid, .uid = uid, .state = state },
	};

	CHECK(fixture->audio_control >= 0);
	CHECK(fplinux_audio_control_send(fixture->audio_control, &message) ==
	      0);
	pump(fixture, 4);
}

static void test_media_activity(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message snapshot, active;
	struct peer *app;
	uint32_t token;
	static const struct {
		enum fplinux_audio_activity state;
		enum fplinux_ui_session_playback playback;
	} held[] = {
		{ FPLINUX_AUDIO_ACTIVITY_PAUSED,
		  FPLINUX_UI_SESSION_PLAYBACK_PAUSED },
		{ FPLINUX_AUDIO_ACTIVITY_HELD,
		  FPLINUX_UI_SESSION_PLAYBACK_HELD },
		{ FPLINUX_AUDIO_ACTIVITY_UNAVAILABLE,
		  FPLINUX_UI_SESSION_PLAYBACK_UNAVAILABLE },
		{ FPLINUX_AUDIO_ACTIVITY_NONE,
		  FPLINUX_UI_SESSION_PLAYBACK_NONE },
	};

	add_background_entry(fixture, TEST_APP);
	app = show_app(fixture, launcher, TEST_APP);
	snapshot = query_tasks(fixture, launcher);
	CHECK(task_record(&snapshot, TEST_APP)->playback ==
	      FPLINUX_UI_SESSION_PLAYBACK_NONE);
	token = task_record(&snapshot, TEST_APP)->token;
	audio_activity(fixture, app->pid, getuid() + 1,
		       FPLINUX_AUDIO_ACTIVITY_PLAYING);
	snapshot = query_tasks(fixture, launcher);
	CHECK(task_record(&snapshot, TEST_APP)->playback ==
	      FPLINUX_UI_SESSION_PLAYBACK_NONE);
	audio_activity(fixture, app->pid, getuid(),
		       FPLINUX_AUDIO_ACTIVITY_PLAYING);
	snapshot = latest_tasks(fixture, launcher);
	CHECK(task_record(&snapshot, TEST_APP)->playback ==
	      FPLINUX_UI_SESSION_PLAYBACK_PLAYING);
	clear_messages(fixture, launcher);
	fplinux_session_home(fixture->session);
	active = active_for(fixture, launcher, "");
	CHECK(active.status_bar.background_playing);
	acknowledge(fixture, launcher, &active);
	for (size_t i = 0; i < sizeof(held) / sizeof(held[0]); ++i) {
		audio_activity(fixture, app->pid, getuid(), held[i].state);
		snapshot = latest_tasks(fixture, launcher);
		CHECK(task_record(&snapshot, TEST_APP)->playback ==
		      held[i].playback);
		CHECK(!strcmp(task_record(&snapshot, TEST_APP)->title,
			      TEST_APP));
		if (!i) {
			active = active_for(fixture, launcher, "");
			CHECK(!active.status_bar.background_playing);
			acknowledge(fixture, launcher, &active);
		}
	}
	audio_activity(fixture, app->pid, getuid(),
		       FPLINUX_AUDIO_ACTIVITY_PLAYING);
	active = active_for(fixture, launcher, "");
	CHECK(active.status_bar.background_playing);
	acknowledge(fixture, launcher, &active);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK, TEST_APP,
		    token);
	wait_message(fixture, app, FPLINUX_UI_SESSION_CLOSE, NULL);
	wait_reaped(fixture, app->pid);
	audio_activity(fixture, app->pid, getuid(),
		       FPLINUX_AUDIO_ACTIVITY_PLAYING);
	snapshot = query_tasks(fixture, launcher);
	CHECK(!snapshot.task_count);
}

static void test_media_home_resume_close(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	pid_t pid = app->pid;
	struct fplinux_ui_session_message active;

	pump(fixture, 4);
	CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_APP, pid) == 1 &&
	      audio_audible(fixture, pid) == 1);
	start_vibration(fixture, app);
	clear_messages(fixture, launcher);
	fplinux_session_home(fixture->session);
	active = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	pump(fixture, 4);
	CHECK(!fixture->vibrator_on && audio_audible(fixture, pid) == 0);
	CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_GONE, pid) == 0);
	CHECK(launch_app(fixture, launcher, TEST_APP)->pid == pid);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	pump(fixture, 4);
	CHECK(audio_audible(fixture, pid) == 1 && !fixture->vibrator_on);
	CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_APP, pid) == 1);
	start_vibration(fixture, app);
	clear_messages(fixture, launcher);
	send_type(fixture, app, FPLINUX_UI_SESSION_EXIT);
	active = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	wait_message(fixture, app, FPLINUX_UI_SESSION_CLOSE, NULL);
	wait_reaped(fixture, pid);
	CHECK(!fixture->vibrator_on &&
	      audio_count(fixture, FPLINUX_AUDIO_CONTROL_GONE, pid) == 1);
}

static void test_media_lock_crash(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct command crash = { .type = COMMAND_CRASH };
	pid_t pid = app->pid;
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_VIBRATE,
		.pattern_count = 2,
		.pattern = { 0, 1000 },
	};

	start_vibration(fixture, app);
	fixture->now_ms += 30000;
	pump(fixture, 4);
	CHECK(fplinux_session_is_locked(fixture->session));
	CHECK(!fixture->vibrator_on && audio_audible(fixture, pid) == 0);
	CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_GONE, pid) == 0);
	issue(fixture, app, &request);
	struct fplinux_ui_session_message error = wait_message(
		fixture, app, FPLINUX_UI_SESSION_ERROR, "vibration");

	CHECK(!strcmp(error.reason, strerror(EAGAIN)) && !fixture->vibrator_on);
	send_command(app->fd, &crash);
	wait_reaped(fixture, pid);
	CHECK(!fixture->vibrator_on &&
	      audio_count(fixture, FPLINUX_AUDIO_CONTROL_GONE, pid) == 1);
}

static void test_media_effect_error(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_VIBRATE,
		.pattern_count = 2,
		.pattern = { 0, 200 },
	};

	fixture->fail_vibration = true;
	issue(fixture, app, &request);
	struct fplinux_ui_session_message error = wait_message(
		fixture, app, FPLINUX_UI_SESSION_ERROR, "vibration");

	CHECK(!strcmp(error.reason, strerror(EIO)) && !fixture->vibrator_on);
	CHECK(audio_audible(fixture, app->pid) == 1);
	issue(fixture, app, &request);
	error = wait_message(fixture, app, FPLINUX_UI_SESSION_ERROR,
			     "vibration");
	CHECK(!strcmp(error.reason, strerror(ENODEV)) && !fixture->vibrator_on);
}

static void test_light_effect_clock(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks;

	grant_light_effects(fixture, TEST_CLOCK);
	clocks = show_app(fixture, launcher, TEST_CLOCK);
	clock_request(fixture, clocks, "timer-set",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					      .seconds = 1 },
		      1);
	clock_request(fixture, clocks, "timer-start",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_START },
		      2);
	light_request(fixture, clocks, 3, 9, false, 1, 0);
	fixture->now_ms += 1000;
	pump(fixture, 4);
	expect_number(fixture->brightness_effective, 7);
	expect_number(fixture->keypad_brightness, 255);
	light_request(fixture, clocks, 3, 9, false, 2, EAGAIN);
	clock_request(fixture, launcher, "dismiss",
		      (struct clock_request){ .op = CLOCK_REQUEST_DISMISS,
					      .event_id = 1 },
		      3);
	expect_number(fixture->brightness_effective, 7);
}

static void test_light_effect_battery(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app;
	struct fplinux_ui_session_message keep_on = {
		.type = FPLINUX_UI_SESSION_KEEP_SCREEN_ON,
		.enabled = true,
	};
	struct fplinux_ui_session_message dismiss = {
		.type = FPLINUX_UI_SESSION_DISMISS,
		.notice = "battery-low",
	};

	grant_light_effects(fixture, TEST_APP);
	app = show_app(fixture, launcher, TEST_APP);
	issue(fixture, app, &keep_on);
	issue(fixture, launcher, &keep_on);
	light_request(fixture, app, 3, 9, false, 1, 0);
	battery_notice(fixture, launcher, "10\n", "battery-low");
	expect_number(fixture->brightness_effective, 7);
	expect_number(fixture->keypad_brightness, 255);
	light_request(fixture, app, 3, 9, false, 2, EAGAIN);
	issue(fixture, launcher, &dismiss);
	expect_number(fixture->brightness_effective, 7);
}

static void wait_clock_helper_reaped(struct fixture *fixture, pid_t pid)
{
	uint64_t deadline = real_ms() + 2000;

	while (kill(pid, 0) == 0 && real_ms() < deadline)
		pump(fixture, 2);
	CHECK(kill(pid, 0) == -1 && errno == ESRCH);
}

static void test_clock_signal_lifetime(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct fplinux_ui_session_message reply = clock_request(
		fixture, clocks, "timer-set",
		(struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					.seconds = 1 },
		1);

	CHECK(clock_reply_status(&reply) == CLOCK_OK);
	clock_request(fixture, clocks, "timer-start",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_START },
		      2);
	fixture->now_ms += 1000;
	pid_t failed_pid = wait_clock_signal(fixture, 1, 0);

	wait_clock_helper_reaped(fixture, failed_pid);
	if (fixture->media) {
		CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_CLOCK,
				  failed_pid) == 1);
		CHECK(audio_audible(fixture, failed_pid) == 1);
		CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_GONE,
				  failed_pid) == 1);
	}
	clock_request(fixture, launcher, "dismiss",
		      (struct clock_request){ .op = CLOCK_REQUEST_DISMISS,
					      .event_id = 1 },
		      3);
	CHECK(setenv("FPLINUX_TEST_CLOCK_SIGNAL_MODE", "wait", 1) == 0);
	clock_request(
		fixture, clocks, "timer-restart",
		(struct clock_request){ .op = CLOCK_REQUEST_TIMER_RESTART }, 4);
	fixture->now_ms += 1000;
	pid_t second_pid = wait_clock_signal(fixture, 2, 0);

	CHECK(second_pid != failed_pid);
	if (fixture->media) {
		CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_CLOCK,
				  second_pid) == 1);
		CHECK(audio_audible(fixture, second_pid) == 1);
		CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_GONE,
				  second_pid) == 0);
	}
	clock_request(fixture, launcher, "dismiss",
		      (struct clock_request){ .op = CLOCK_REQUEST_DISMISS,
					      .event_id = 2 },
		      5);
	wait_clock_signal(fixture, 2, 1);
	wait_clock_helper_reaped(fixture, second_pid);
	if (fixture->media)
		CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_GONE,
				  second_pid) == 1);
	clock_request(
		fixture, clocks, "timer-restart",
		(struct clock_request){ .op = CLOCK_REQUEST_TIMER_RESTART }, 6);
	fixture->now_ms += 1000;
	pid_t final_pid = wait_clock_signal(fixture, 3, 1);

	fplinux_session_destroy(fixture->session);
	fixture->session = NULL;
	if (fixture->media) {
		observe_audio(fixture);
		CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_CLOCK,
				  final_pid) == 1);
		CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_GONE,
				  final_pid) == 1);
		CHECK(audio_count(fixture, FPLINUX_AUDIO_CONTROL_GONE,
				  clocks->pid) == 1);
	}
	wait_clock_signal(fixture, 3, 2);
	CHECK(kill(final_pid, 0) == -1 && errno == ESRCH);
}

static void test_feature_permissions(struct fixture *fixture, bool audio,
				     bool wifi)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message levels = wait_message(
		fixture, launcher, FPLINUX_UI_SESSION_SYSTEM_LEVELS, NULL);
	struct peer *app = launch_app(fixture, launcher, TEST_CLOCK);
	struct fplinux_ui_session_message config =
		authenticate(fixture, app, NULL);

	CHECK(config.audio == audio);
	CHECK(config.vibration);
	CHECK(config.audio_available == audio);
	CHECK(wifi_feature_allowed == wifi);
	if (!audio)
		CHECK(levels.system_levels.level[FPLINUX_SYSTEM_LEVEL_MEDIA]
			      .availability ==
		      FPLINUX_SYSTEM_LEVEL_UNAVAILABLE);
}

static void test_silent_clock_ring(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *clocks = show_app(fixture, launcher, TEST_CLOCK);
	struct clock_ring ring;
	struct fplinux_ui_session_message active;
	const char *path = getenv("FPLINUX_TEST_CLOCK_SIGNAL_FILE");

	clock_request(fixture, clocks, "timer-set",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_SET,
					      .seconds = 1 },
		      1);
	clock_request(fixture, clocks, "timer-start",
		      (struct clock_request){ .op = CLOCK_REQUEST_TIMER_START },
		      2);
	fixture->now_ms += 1000;
	pump(fixture, 20);
	active = clock_active(fixture, launcher, CLOCK_EVENT_TIMER, &ring);
	acknowledge(fixture, launcher, &active);
	CHECK(access(path, F_OK) < 0 && errno == ENOENT);
	clock_request(fixture, launcher, "dismiss",
		      (struct clock_request){ .op = CLOCK_REQUEST_DISMISS,
					      .event_id = 1 },
		      3);
	CHECK(access(path, F_OK) < 0 && errno == ENOENT);
}

static void register_document_handler(struct fixture *fixture, const char *id,
				      const char *fields)
{
	char path[PATH_MAX], name[160];
	FILE *file;

	add_entry(fixture, id, "integrated");
	CHECK(snprintf(name, sizeof(name), "%s.desktop", id) <
	      (int)sizeof(name));
	path_join(path, fixture->applications, name);
	file = fopen(path, "a");
	CHECK(file);
	CHECK(fprintf(file, "X-FPLinux-FileExtensions=jar;\n%s", fields) > 0);
	CHECK(fclose(file) == 0);
}

static void request_document_with_origin(struct fixture *fixture,
					 struct peer *origin, uint32_t serial,
					 uint32_t document_origin)
{
	struct fplinux_ui_session_message request = {
		.type = FPLINUX_UI_SESSION_OPEN_FILE,
		.serial = serial,
		.document_origin = document_origin,
	};

	path_join(request.path, fixture->home, "Игра one 'quoted'.JaR");
	write_file(request.path, "document bytes\n");
	issue(fixture, origin, &request);
}

static void request_document(struct fixture *fixture, struct peer *origin,
			     uint32_t serial)
{
	request_document_with_origin(fixture, origin, serial, 0);
}

static void expect_document_busy(struct fixture *fixture, struct peer *origin,
				 uint32_t serial)
{
	request_document(fixture, origin, serial);
	struct fplinux_ui_session_message result = wait_message(
		fixture, origin, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);

	CHECK(result.serial == serial);
	CHECK(result.document_status == FPLINUX_UI_DOCUMENT_ERROR);
	CHECK(result.document_error == EBUSY);
	CHECK(!origin->disconnected);
	CHECK(!take_message(origin, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL,
			    &result));
}

static void test_document_locked_returns_busy(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *settings = show_app(fixture, launcher, TEST_SETTINGS);

	send_setting(fixture, settings,
		     (struct fplinux_ui_setting){
			     .kind = FPLINUX_UI_SETTING_AUTO_LOCK,
			     .operation = FPLINUX_UI_SETTING_SET,
			     .value.seconds = 0 });
	wait_setting(fixture, settings, FPLINUX_UI_SESSION_SETTING,
		     FPLINUX_UI_SETTING_AUTO_LOCK);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);

	fixture->now_ms += 30000;
	pump(fixture, 4);
	CHECK(fplinux_session_is_locked(fixture->session));
	expect_document_busy(fixture, origin, 81);
	expect_document_busy(fixture, origin, 82);
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, origin->pid);

	CHECK(process && !process->closing);
}

static void test_document_background_returns_busy(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);

	return_home(fixture, launcher);
	expect_document_busy(fixture, origin, 81);
	struct peer *foreground = show_app(fixture, launcher, TEST_SETTINGS);

	expect_document_busy(fixture, origin, 82);
	CHECK(fplinux_session_focused_pid(fixture->session) == foreground->pid);
	CHECK(launch_app(fixture, launcher, TEST_APP) == origin);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, TEST_APP);

	acknowledge(fixture, launcher, &active);
	request_document(fixture, origin, 83);
	struct fplinux_ui_session_message result = wait_message(
		fixture, origin, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);

	CHECK(result.serial == 83);
	CHECK(result.document_status == FPLINUX_UI_DOCUMENT_ERROR);
	CHECK(result.document_error == ENOEXEC);
	CHECK(!origin->disconnected);
}

static void test_document_closing_returns_busy(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct command hold = { .type = COMMAND_HOLD_CLOSE };
	unsigned int sent = origin->sent;
	uint64_t deadline = real_ms() + 2000;

	send_command(origin->fd, &hold);
	while (origin->sent == sent && real_ms() < deadline)
		pump(fixture, 2);
	CHECK(origin->sent > sent);
	send_type(fixture, origin, FPLINUX_UI_SESSION_EXIT);
	struct fplinux_ui_session_message active =
		active_for(fixture, launcher, "");
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, origin->pid);

	CHECK(process && process->lifecycle == FPLINUX_UI_SESSION_CLOSING);
	CHECK(!process->closing);
	expect_document_busy(fixture, origin, 81);
	acknowledge(fixture, launcher, &active);
	wait_message(fixture, origin, FPLINUX_UI_SESSION_CLOSE, NULL);
	CHECK(process->closing);
	expect_document_busy(fixture, origin, 82);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
}

static void test_document_launcher_is_unauthorized(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct fplinux_ui_session_message result;

	request_document(fixture, launcher, 81);
	wait_reaped(fixture, launcher->pid);
	CHECK(!take_message(launcher, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL,
			    &result));
}

static void answer_document(struct fixture *fixture, struct peer *handler,
			    uint32_t serial,
			    enum fplinux_ui_document_status status, int error)
{
	struct fplinux_ui_session_message response = {
		.type = FPLINUX_UI_SESSION_DOCUMENT_RESULT,
		.serial = serial,
		.document_status = status,
		.document_error = error,
	};

	issue(fixture, handler, &response);
}

static void test_document_candidates(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message result;

	request_document(fixture, origin, 41);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 41 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_ERROR &&
	      result.document_error == ENOEXEC);
	register_document_handler(
		fixture, "org.example.first",
		"NoDisplay=true\nName[ru]=Первая\nIcon=first\n");
	register_document_handler(fixture, "org.example.second",
				  "Name=Second\n");
	register_document_handler(fixture, "org.example.hidden",
				  "Hidden=true\n");
	request_document(fixture, origin, 42);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_CHOICES, NULL);
	CHECK(result.serial == 42 && result.document_choice_count == 2);
	bool first = false, second = false;
	for (unsigned int i = 0; i < result.document_choice_count; ++i) {
		const struct fplinux_ui_session_document_choice *choice =
			&result.document_choices[i];

		if (!strcmp(choice->app_id, "org.example.first")) {
			CHECK(!strcmp(choice->icon, "first"));
			first = true;
		} else if (!strcmp(choice->app_id, "org.example.second")) {
			CHECK(!strcmp(choice->title, "Second"));
			second = true;
		}
	}
	CHECK(first && second);
	CHECK(fplinux_session_focused_pid(fixture->session) == origin->pid);
	result = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_DOCUMENT_CHOICE,
		.serial = 42,
	};
	issue(fixture, origin, &result);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 42 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_CANCELLED);
}

static struct peer *
open_cold_document(struct fixture *fixture, struct peer *launcher,
		   struct peer *origin,
		   struct fplinux_ui_session_message *document)
{
	struct fplinux_ui_session_message active;
	struct fplinux_ui_session_message config;
	struct fplinux_ui_session_message ignored;
	struct peer *handler;

	register_document_handler(fixture, "org.example.handler",
				  "NoDisplay=true\n");
	clear_messages(fixture, launcher);
	request_document_with_origin(fixture, origin, 71, 42);
	active = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	handler = wait_peer(fixture, "org.example.handler");
	config = authenticate(fixture, handler, NULL);
	*document = wait_message(fixture, handler, FPLINUX_UI_SESSION_DOCUMENT,
				 NULL);
	CHECK(strstr(document->path, "Игра one 'quoted'.JaR"));
	CHECK(document->document_origin == 0);
	CHECK(!take_message(handler, FPLINUX_UI_SESSION_ACTIVATION, NULL,
			    &ignored));
	commit_app(fixture, handler, &config);
	CHECK(!take_message(origin, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL,
			    &ignored));
	/* A commit alone cannot replace the handler's document decision. */
	CHECK(!fplinux_session_find_process(fixture->session, handler->pid)
		       ->shown);
	return handler;
}

static void check_retained_handler_back(struct fixture *fixture,
					struct peer *launcher,
					struct peer *handler)
{
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);
	const struct fplinux_ui_session_task *task =
		task_record(&snapshot, "org.example.handler");
	uint32_t token = task->token;
	struct fplinux_ui_session_message active;

	CHECK(task->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
	return_home(fixture, launcher);
	set_tasks_view(fixture, launcher, true);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_ACTIVATE,
		    "org.example.handler", token);
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_focused_pid(fixture->session) == handler->pid);
	clear_messages(fixture, launcher);
	send_type(fixture, handler, FPLINUX_UI_SESSION_BACK_KEEP_RUNNING);
	active = active_for(fixture, launcher, "");
	CHECK(!active.enabled &&
	      active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE);
	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
	snapshot = query_tasks(fixture, launcher);
	task = task_record(&snapshot, "org.example.handler");
	CHECK(task->token == token &&
	      task->lifecycle == FPLINUX_UI_SESSION_BACKGROUND);
}

static void test_document_cold_return(struct fixture *fixture,
				      bool fullscreen_handler,
				      enum fplinux_ui_session_message_type back)
{
	const uint16_t handler_scene[] = { 0x1111, 0x2222, 0x3333, 0x4444 };
	const uint16_t catalogue[] = { 0xffff, 0xffff, 0x0000, 0x0000 };
	const uint16_t origin_scene[] = { 0xaaaa, 0xbbbb, 0xcccc, 0xdddd };
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message document, result, active;
	struct peer *handler =
		open_cold_document(fixture, launcher, origin, &document);

	answer_document(fixture, handler, document.serial + 1,
			FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
	CHECK(!take_message(origin, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL,
			    &result));
	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 71 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_ACCEPTED);
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	if (fullscreen_handler) {
		struct fplinux_ui_session_message mode = {
			.type = FPLINUX_UI_SESSION_MODE,
			.mode = FPLINUX_UI_SESSION_FULLSCREEN,
		};

		issue(fixture, handler, &mode);
		fplinux_session_surface_committed(fixture->session,
						  handler->pid, fixture->width,
						  fixture->height);
		const struct fplinux_session_process *process =
			fplinux_session_find_process(fixture->session,
						     handler->pid);

		CHECK(process->configured_mode ==
		      FPLINUX_UI_SESSION_FULLSCREEN);
		CHECK(process->mode == FPLINUX_UI_SESSION_FULLSCREEN);
		CHECK(fplinux_session_find_process(fixture->session,
						   launcher->pid));
	}
	present_scene(fixture, handler_scene);
	hold_activation(fixture, origin);
	clear_messages(fixture, launcher);
	clear_messages(fixture, origin);
	send_type(fixture, handler, back);
	active = active_for(fixture, launcher, "");
	present_scene(fixture, catalogue);
	acknowledge(fixture, launcher, &active);
	if (back == FPLINUX_UI_SESSION_EXIT)
		wait_reaped(fixture, handler->pid);
	/* The caller's pending activation cannot expose the launcher catalogue. */
	expect_scene(fixture, handler_scene);
	document = wait_message(fixture, origin, FPLINUX_UI_SESSION_ACTIVATION,
				NULL);
	CHECK(document.activation == FPLINUX_UI_SESSION_ACTIVATION_RESUME);
	CHECK(fplinux_session_focused_pid(fixture->session) == 0);
	CHECK(!fplinux_session_find_process(fixture->session, origin->pid)
		       ->shown);
	present_scene(fixture, origin_scene);
	acknowledge_activation(fixture, origin, document.serial);
	expect_scene(fixture, handler_scene);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	expect_scene(fixture, origin_scene);
	CHECK(!fixture->frame_held);
	CHECK(fplinux_session_focused_pid(fixture->session) == origin->pid);
	result = wait_message(fixture, origin, FPLINUX_UI_SESSION_VISIBILITY,
			      NULL);
	CHECK(result.visible);
	pump(fixture, 20);
	CHECK(!take_message(origin, FPLINUX_UI_SESSION_ACTIVATION, NULL,
			    &result));
	if (back == FPLINUX_UI_SESSION_BACK_KEEP_RUNNING)
		check_retained_handler_back(fixture, launcher, handler);
}

static void
test_document_exit_before_frame_returns_to_origin(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message document, result, active;
	struct peer *handler =
		open_cold_document(fixture, launcher, origin, &document);
	struct fplinux_ui_session_message exit = {
		.type = FPLINUX_UI_SESSION_EXIT,
		.serial = document.serial,
	};

	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_WAIT, 0);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 71 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_WAIT);
	issue(fixture, handler, &exit);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 71 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_ACCEPTED);
	wait_reaped(fixture, handler->pid);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_focused_pid(fixture->session) == origin->pid);
}

static void
test_document_closed_origin_returns_catalogue(struct fixture *fixture)
{
	const uint16_t handler_scene[] = { 0x1111, 0x2222, 0x3333, 0x4444 };
	const uint16_t catalogue[] = { 0xffff, 0xffff, 0x0000, 0x0000 };
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message document, active, snapshot;
	struct peer *handler =
		open_cold_document(fixture, launcher, origin, &document);

	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
	wait_message(fixture, origin, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	return_home(fixture, launcher);
	set_tasks_view(fixture, launcher, true);
	snapshot = query_tasks(fixture, launcher);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK, TEST_APP,
		    task_record(&snapshot, TEST_APP)->token);
	wait_reaped(fixture, origin->pid);
	snapshot = query_tasks(fixture, launcher);
	CHECK(snapshot.task_count == 1);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_ACTIVATE,
		    "org.example.handler",
		    task_record(&snapshot, "org.example.handler")->token);
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	clear_messages(fixture, launcher);
	present_scene(fixture, handler_scene);
	send_type(fixture, handler, FPLINUX_UI_SESSION_EXIT);
	active = active_for(fixture, launcher, "");
	CHECK(!active.enabled &&
	      active.launcher_view == FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE);
	present_scene(fixture, catalogue);
	expect_scene(fixture, handler_scene);
	acknowledge(fixture, launcher, &active);
	wait_reaped(fixture, handler->pid);
	expect_scene(fixture, catalogue);
	CHECK(!fixture->frame_held);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
	snapshot = query_tasks(fixture, launcher);
	CHECK(snapshot.task_count == 0);
}

static void
test_document_nested_return_keeps_each_caller_scene(struct fixture *fixture)
{
	const uint16_t inner_scene[] = { 0x1111, 0x2222, 0x3333, 0x4444 };
	const uint16_t middle_scene[] = { 0x5555, 0x6666, 0x7777, 0x8888 };
	const uint16_t origin_scene[] = { 0xaaaa, 0xbbbb, 0xcccc, 0xdddd };
	const uint16_t catalogue[] = { 0xffff, 0xffff, 0x0000, 0x0000 };
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message document, active, result, config;
	struct peer *middle =
		open_cold_document(fixture, launcher, origin, &document);

	answer_document(fixture, middle, document.serial,
			FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
	wait_message(fixture, origin, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	register_document_handler(fixture, "org.example.inner",
				  "NoDisplay=true\n");
	clear_messages(fixture, launcher);
	request_document(fixture, middle, 72);
	result = wait_message(fixture, middle,
			      FPLINUX_UI_SESSION_DOCUMENT_CHOICES, NULL);
	CHECK(result.serial == 72 && result.document_choice_count == 2);
	result = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_DOCUMENT_CHOICE,
		.serial = 72,
	};
	strcpy(result.app_id, "org.example.inner");
	issue(fixture, middle, &result);
	active = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	struct peer *inner = wait_peer(fixture, "org.example.inner");

	config = authenticate(fixture, inner, NULL);
	document =
		wait_message(fixture, inner, FPLINUX_UI_SESSION_DOCUMENT, NULL);
	commit_app(fixture, inner, &config);
	answer_document(fixture, inner, document.serial,
			FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
	wait_message(fixture, middle, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	active = active_for(fixture, launcher, "org.example.inner");
	acknowledge(fixture, launcher, &active);
	clear_messages(fixture, middle);
	clear_messages(fixture, origin);
	clear_messages(fixture, launcher);
	present_scene(fixture, inner_scene);
	send_type(fixture, inner, FPLINUX_UI_SESSION_EXIT);
	active = active_for(fixture, launcher, "");
	present_scene(fixture, catalogue);
	acknowledge(fixture, launcher, &active);
	wait_reaped(fixture, inner->pid);
	expect_scene(fixture, inner_scene);
	result = wait_message(fixture, middle, FPLINUX_UI_SESSION_ACTIVATION,
			      NULL);
	CHECK(result.activation == FPLINUX_UI_SESSION_ACTIVATION_RESUME);
	active = active_for(fixture, launcher, "org.example.handler");
	present_scene(fixture, middle_scene);
	expect_scene(fixture, inner_scene);
	acknowledge(fixture, launcher, &active);
	expect_scene(fixture, middle_scene);
	CHECK(fplinux_session_focused_pid(fixture->session) == middle->pid);
	clear_messages(fixture, launcher);
	send_type(fixture, middle, FPLINUX_UI_SESSION_EXIT);
	active = active_for(fixture, launcher, "");
	present_scene(fixture, catalogue);
	acknowledge(fixture, launcher, &active);
	wait_reaped(fixture, middle->pid);
	expect_scene(fixture, middle_scene);
	result = wait_message(fixture, origin, FPLINUX_UI_SESSION_ACTIVATION,
			      NULL);
	CHECK(result.activation == FPLINUX_UI_SESSION_ACTIVATION_RESUME);
	active = active_for(fixture, launcher, TEST_APP);
	present_scene(fixture, origin_scene);
	expect_scene(fixture, middle_scene);
	acknowledge(fixture, launcher, &active);
	expect_scene(fixture, origin_scene);
	CHECK(!fixture->frame_held);
	CHECK(fplinux_session_focused_pid(fixture->session) == origin->pid);
}

static void test_task_close_document_stays_tasks(struct fixture *fixture,
						 bool waiting)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message document, active, result;
	struct peer *handler =
		open_cold_document(fixture, launcher, origin, &document);
	enum fplinux_ui_document_status status =
		waiting ? FPLINUX_UI_DOCUMENT_WAIT :
			  FPLINUX_UI_DOCUMENT_ACCEPTED;

	answer_document(fixture, handler, document.serial, status, 0);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 71 && result.document_status == status);
	if (waiting) {
		struct fplinux_ui_session_message ack = {
			.type = FPLINUX_UI_SESSION_ACTIVATION_ACK,
			.serial = document.serial,
		};

		issue(fixture, handler, &ack);
	}
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	return_home(fixture, launcher);
	set_tasks_view(fixture, launcher, true);
	struct fplinux_ui_session_message snapshot =
		query_tasks(fixture, launcher);

	set_close_decision(fixture, handler, FPLINUX_UI_SESSION_CLOSE_WAIT);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_CLOSE_TASK,
		    "org.example.handler",
		    task_record(&snapshot, "org.example.handler")->token);
	struct fplinux_ui_session_message prepare = wait_message(
		fixture, handler, FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);

	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	acknowledge_close(fixture, handler, prepare.serial);
	CHECK(fplinux_session_focused_pid(fixture->session) == handler->pid);
	CHECK(!take_message(origin, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL,
			    &result));
	clear_messages(fixture, origin);
	answer_close(fixture, handler, prepare.serial,
		     FPLINUX_UI_SESSION_CLOSE_READY);
	active = active_for(fixture, launcher, "");
	CHECK(active.tasks_view);
	acknowledge(fixture, launcher, &active);
	wait_reaped(fixture, handler->pid);
	if (waiting) {
		result = wait_message(fixture, origin,
				      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
		CHECK(result.serial == 71 &&
		      result.document_status == FPLINUX_UI_DOCUMENT_CANCELLED &&
		      result.document_error == 0);
	}
	snapshot = query_tasks(fixture, launcher);
	CHECK(snapshot.task_count == 1);
	CHECK(task_record(&snapshot, TEST_APP)->lifecycle ==
	      FPLINUX_UI_SESSION_BACKGROUND);
	CHECK(!take_message(origin, FPLINUX_UI_SESSION_ACTIVATION, NULL,
			    &result));
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
}

enum self_open_result {
	SELF_ACCEPT,
	SELF_CANCEL,
	SELF_ERROR,
	SELF_RESTART,
	SELF_RESTART_ERROR,
	SELF_RESTART_CANCEL,
};

static void test_document_self_loading_cancel(struct fixture *fixture,
					      bool restart, bool timeout)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *handler;
	struct fplinux_ui_session_message document, result, active;
	struct fplinux_ui_session_message busy = {
		.type = FPLINUX_UI_SESSION_BUSY,
		.enabled = true,
	};
	pid_t old_pid;

	register_document_handler(fixture, "org.example.handler", "");
	handler = show_app(fixture, launcher, "org.example.handler");
	old_pid = handler->pid;
	clear_messages(fixture, handler);
	request_document_with_origin(fixture, handler, 72, 42);
	active = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	document = wait_message(fixture, handler, FPLINUX_UI_SESSION_DOCUMENT,
				NULL);
	if (restart) {
		set_close_decision(fixture, handler,
				   FPLINUX_UI_SESSION_CLOSE_WAIT);
		answer_document(fixture, handler, document.serial,
				FPLINUX_UI_DOCUMENT_RESTART_REQUIRED, 0);
		result = wait_message(fixture, handler,
				      FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
		answer_close(fixture, handler, result.serial,
			     FPLINUX_UI_SESSION_CLOSE_READY);
		wait_reaped(fixture, old_pid);
		handler = wait_peer(fixture, "org.example.handler");
		struct fplinux_ui_session_message config =
			authenticate(fixture, handler, NULL);

		document = wait_message(fixture, handler,
					FPLINUX_UI_SESSION_DOCUMENT, NULL);
		CHECK(document.document_origin == 42);
		commit_app(fixture, handler, &config);
	}
	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_WAIT, 0);
	if (!restart)
		wait_message(fixture, handler,
			     FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	issue(fixture, handler, &busy);
	CHECK(!phone_gesture(fixture, FPLINUX_KEY_SOFT_RIGHT));
	result = wait_message(fixture, handler,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == document.serial &&
	      result.document_status == FPLINUX_UI_DOCUMENT_CANCELLED);
	if (timeout) {
		fixture->now_ms += 1001;
		pump(fixture, 20);
		const struct fplinux_session_process *process =
			fplinux_session_find_process(fixture->session,
						     handler->pid);

		CHECK(!process || process->closing);
		return;
	}
	busy.enabled = false;
	issue(fixture, handler, &busy);
	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_CANCELLED, 0);
	pump(fixture, 20);
	const struct fplinux_session_process *process =
		fplinux_session_find_process(fixture->session, handler->pid);

	CHECK(process && !process->closing);
}

static void test_document_self_return(struct fixture *fixture,
				      enum self_open_result outcome,
				      bool from_launcher)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = NULL, *handler;
	struct fplinux_ui_session_message document, result, active;
	pid_t handler_pid;
	uint32_t cancelled_close_serial = 0;

	if (from_launcher) {
		register_document_handler(fixture, "org.example.handler", "");
		handler = show_app(fixture, launcher, "org.example.handler");
	} else {
		origin = show_app(fixture, launcher, TEST_APP);
		handler = open_cold_document(fixture, launcher, origin,
					     &document);
		answer_document(fixture, handler, document.serial,
				FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
		wait_message(fixture, origin,
			     FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
		active = active_for(fixture, launcher, "org.example.handler");
		acknowledge(fixture, launcher, &active);
		clear_messages(fixture, origin);
	}
	handler_pid = handler->pid;
	clear_messages(fixture, handler);
	clear_messages(fixture, launcher);
	request_document_with_origin(fixture, handler, 72, 42);
	active = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	document = wait_message(fixture, handler, FPLINUX_UI_SESSION_DOCUMENT,
				NULL);
	CHECK(document.document_origin == 0);
	if (outcome == SELF_RESTART || outcome == SELF_RESTART_ERROR ||
	    outcome == SELF_RESTART_CANCEL) {
		set_close_decision(fixture, handler,
				   FPLINUX_UI_SESSION_CLOSE_WAIT);
		answer_document(fixture, handler, document.serial,
				FPLINUX_UI_DOCUMENT_RESTART_REQUIRED, 0);
		result = wait_message(fixture, handler,
				      FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
		if (outcome == SELF_RESTART_CANCEL)
			cancelled_close_serial = result.serial;
		answer_close(fixture, handler, result.serial,
			     outcome == SELF_RESTART_CANCEL ?
				     FPLINUX_UI_SESSION_CLOSE_CANCEL :
				     FPLINUX_UI_SESSION_CLOSE_READY);
		if (outcome == SELF_RESTART_CANCEL) {
			result = wait_message(
				fixture, handler,
				FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
			CHECK(result.serial == 72 &&
			      result.document_status ==
				      FPLINUX_UI_DOCUMENT_CANCELLED);
			goto opened;
		}
		wait_reaped(fixture, handler_pid);
		handler = wait_peer(fixture, "org.example.handler");
		CHECK(handler->pid != handler_pid);
		struct fplinux_ui_session_message config =
			authenticate(fixture, handler, NULL);
		document = wait_message(fixture, handler,
					FPLINUX_UI_SESSION_DOCUMENT, NULL);
		CHECK(document.document_origin == 42);
		commit_app(fixture, handler, &config);
		answer_document(fixture, handler, document.serial,
				outcome == SELF_RESTART_ERROR ?
					FPLINUX_UI_DOCUMENT_ERROR :
					FPLINUX_UI_DOCUMENT_ACCEPTED,
				outcome == SELF_RESTART_ERROR ? EIO : 0);
	} else {
		enum fplinux_ui_document_status status =
			outcome == SELF_ACCEPT ? FPLINUX_UI_DOCUMENT_ACCEPTED :
			outcome == SELF_CANCEL ? FPLINUX_UI_DOCUMENT_CANCELLED :
						 FPLINUX_UI_DOCUMENT_ERROR;
		answer_document(fixture, handler, document.serial, status,
				status == FPLINUX_UI_DOCUMENT_ERROR ? ENOEXEC :
								      0);
		result = wait_message(fixture, handler,
				      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
		CHECK(result.serial == 72 && result.document_status == status);
	}
opened:
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	if (cancelled_close_serial) {
		const struct fplinux_session_process *process =
			fplinux_session_find_process(fixture->session,
						     handler_pid);

		acknowledge_close(fixture, handler, cancelled_close_serial);
		CHECK(process && !process->closing && process->shown);
		CHECK(fplinux_session_focused_pid(fixture->session) ==
		      handler_pid);
		set_close_decision(fixture, handler,
				   FPLINUX_UI_SESSION_CLOSE_READY);
	}
	clear_messages(fixture, launcher);
	if (origin)
		clear_messages(fixture, origin);
	send_type(fixture, handler, FPLINUX_UI_SESSION_EXIT);
	active = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	wait_reaped(fixture, handler->pid);
	if (origin) {
		result = wait_message(fixture, origin,
				      FPLINUX_UI_SESSION_ACTIVATION, NULL);
		CHECK(result.activation ==
		      FPLINUX_UI_SESSION_ACTIVATION_RESUME);
		active = active_for(fixture, launcher, TEST_APP);
		acknowledge(fixture, launcher, &active);
		CHECK(fplinux_session_focused_pid(fixture->session) ==
		      origin->pid);
	} else {
		pump(fixture, 20);
		CHECK(fplinux_session_focused_pid(fixture->session) ==
		      launcher->pid);
	}
}

static void test_document_wait_restart(struct fixture *fixture, bool restart)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message document, result, active;
	struct peer *handler =
		open_cold_document(fixture, launcher, origin, &document);
	pid_t original_pid = handler->pid;

	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_WAIT, 0);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 71 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_WAIT);
	struct fplinux_ui_session_message ack = {
		.type = FPLINUX_UI_SESSION_ACTIVATION_ACK,
		.serial = document.serial,
	};
	issue(fixture, handler, &ack);
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	fixture->now_ms += 20000;
	pump(fixture, 20);
	CHECK(!fplinux_session_find_process(fixture->session, handler->pid)
		       ->closing);
	if (!restart) {
		answer_document(fixture, handler, document.serial,
				FPLINUX_UI_DOCUMENT_ERROR, EINVAL);
		result = wait_message(fixture, origin,
				      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
		CHECK(result.serial == 71 &&
		      result.document_status == FPLINUX_UI_DOCUMENT_ERROR &&
		      result.document_error == EINVAL);
		return;
	}
	set_close_decision(fixture, handler, FPLINUX_UI_SESSION_CLOSE_WAIT);
	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_RESTART_REQUIRED, 0);
	result = wait_message(fixture, handler,
			      FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
	pump(fixture, 20);
	CHECK(!fplinux_session_find_process(fixture->session, original_pid)
		       ->closing);
	answer_close(fixture, handler, result.serial,
		     FPLINUX_UI_SESSION_CLOSE_READY);
	wait_reaped(fixture, original_pid);
	handler = wait_peer(fixture, "org.example.handler");
	CHECK(handler->pid != original_pid);
	struct fplinux_ui_session_message config =
		authenticate(fixture, handler, NULL);
	document = wait_message(fixture, handler, FPLINUX_UI_SESSION_DOCUMENT,
				NULL);
	CHECK(document.document_origin == 0);
	commit_app(fixture, handler, &config);
	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_RESTART_REQUIRED, 0);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 71 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_ERROR &&
	      result.document_error == ENOTSUP);
}

static void
test_external_document_restart_returns_to_origin(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message document, active, result;
	struct peer *handler =
		open_cold_document(fixture, launcher, origin, &document);
	pid_t old_pid = handler->pid;

	set_close_decision(fixture, handler, FPLINUX_UI_SESSION_CLOSE_WAIT);
	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_RESTART_REQUIRED, 0);
	result = wait_message(fixture, handler,
			      FPLINUX_UI_SESSION_PREPARE_CLOSE, NULL);
	answer_close(fixture, handler, result.serial,
		     FPLINUX_UI_SESSION_CLOSE_READY);
	wait_reaped(fixture, old_pid);
	handler = wait_peer(fixture, "org.example.handler");
	CHECK(handler->pid != old_pid);
	struct fplinux_ui_session_message config =
		authenticate(fixture, handler, NULL);
	document = wait_message(fixture, handler, FPLINUX_UI_SESSION_DOCUMENT,
				NULL);
	CHECK(document.document_origin == 0);
	CHECK(strstr(document.path, "Игра one 'quoted'.JaR"));
	commit_app(fixture, handler, &config);
	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 71 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_ACCEPTED);
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	clear_messages(fixture, origin);
	send_type(fixture, handler, FPLINUX_UI_SESSION_EXIT);
	active = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	wait_reaped(fixture, handler->pid);
	result = wait_message(fixture, origin, FPLINUX_UI_SESSION_ACTIVATION,
			      NULL);
	CHECK(result.activation == FPLINUX_UI_SESSION_ACTIVATION_RESUME);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	CHECK(fplinux_session_focused_pid(fixture->session) == origin->pid);
}

static void test_document_warm_cancel(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message document, result, active;
	struct peer *handler =
		open_cold_document(fixture, launcher, origin, &document);
	pid_t handler_pid = handler->pid;

	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
	wait_message(fixture, origin, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	return_home(fixture, launcher);
	CHECK(launch_app(fixture, launcher, TEST_APP)->pid == origin->pid);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	clear_messages(fixture, origin);
	clear_messages(fixture, handler);
	clear_messages(fixture, launcher);
	request_document(fixture, origin, 72);
	active = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	document = wait_message(fixture, handler, FPLINUX_UI_SESSION_DOCUMENT,
				NULL);
	CHECK(handler->pid == handler_pid);
	CHECK(!take_message(handler, FPLINUX_UI_SESSION_ACTIVATION, NULL,
			    &result));
	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_CANCELLED, 0);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 72 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_CANCELLED);
	CHECK(!fplinux_session_find_process(fixture->session, handler_pid)
		       ->closing);
}

static void test_document_wait_home(struct fixture *fixture, bool resume)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message document, result, active;
	struct peer *handler =
		open_cold_document(fixture, launcher, origin, &document);
	struct fplinux_ui_session_message ack = {
		.type = FPLINUX_UI_SESSION_ACTIVATION_ACK,
		.serial = document.serial,
	};

	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_WAIT, 0);
	wait_message(fixture, origin, FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	issue(fixture, handler, &ack);
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	return_home(fixture, launcher);
	if (!resume) {
		answer_document(fixture, handler, document.serial,
				FPLINUX_UI_DOCUMENT_ERROR, ENOEXEC);
		result = wait_message(fixture, origin,
				      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
		CHECK(result.serial == 71 &&
		      result.document_status == FPLINUX_UI_DOCUMENT_ERROR &&
		      result.document_error == ENOEXEC);
		pump(fixture, 20);
		CHECK(fplinux_session_focused_pid(fixture->session) ==
		      launcher->pid);
		return;
	}
	struct fplinux_ui_session_message tasks =
		query_tasks(fixture, launcher);
	const struct fplinux_ui_session_task *task =
		task_record(&tasks, "org.example.handler");

	CHECK(task);
	clear_messages(fixture, handler);
	task_action(fixture, launcher, FPLINUX_UI_SESSION_ACTIVATE,
		    "org.example.handler", task->token);
	result = wait_message(fixture, handler, FPLINUX_UI_SESSION_ACTIVATION,
			      NULL);
	CHECK(result.activation == FPLINUX_UI_SESSION_ACTIVATION_RESUME);
	CHECK(!take_message(handler, FPLINUX_UI_SESSION_DOCUMENT, NULL,
			    &result));
	active = active_for(fixture, launcher, "org.example.handler");
	acknowledge(fixture, launcher, &active);
	answer_document(fixture, handler, document.serial,
			FPLINUX_UI_DOCUMENT_ACCEPTED, 0);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 71 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_ACCEPTED);
}

static void test_document_tasks_full(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin;
	struct fplinux_ui_session_message result;

	show_app(fixture, launcher, TEST_APP);
	show_app(fixture, launcher, TEST_SETTINGS);
	show_app(fixture, launcher, TEST_CLOCK);
	add_entry(fixture, "org.example.fourth", "integrated");
	origin = show_app(fixture, launcher, "org.example.fourth");
	register_document_handler(fixture, "org.example.handler",
				  "NoDisplay=true\n");
	request_document(fixture, origin, 73);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 73 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_ERROR &&
	      result.document_error == EUSERS);
	CHECK(fplinux_session_focused_pid(fixture->session) == origin->pid);
	result = query_tasks(fixture, launcher);
	CHECK(result.task_count == 4);
}

static void test_document_child_exits_before_hello(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *origin = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message result, active;

	register_document_handler(fixture, "org.example.handler",
				  "Exec=/bin/false\n");
	clear_messages(fixture, launcher);
	clear_messages(fixture, origin);
	request_document(fixture, origin, 74);
	active = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 74 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_ERROR &&
	      result.document_error == EIO);
	result = wait_message(fixture, origin, FPLINUX_UI_SESSION_ACTIVATION,
			      NULL);
	CHECK(result.activation == FPLINUX_UI_SESSION_ACTIVATION_RESUME);
	active = active_for(fixture, launcher, TEST_APP);
	acknowledge(fixture, launcher, &active);
	register_document_handler(fixture, "org.example.handler", "");
	clear_messages(fixture, launcher);
	request_document(fixture, origin, 75);
	active = active_for(fixture, launcher, "");
	acknowledge(fixture, launcher, &active);
	struct peer *handler = wait_peer(fixture, "org.example.handler");

	authenticate(fixture, handler, NULL);
	result = wait_message(fixture, handler, FPLINUX_UI_SESSION_DOCUMENT,
			      NULL);
	answer_document(fixture, handler, result.serial,
			FPLINUX_UI_DOCUMENT_CANCELLED, 0);
	result = wait_message(fixture, origin,
			      FPLINUX_UI_SESSION_DOCUMENT_RESULT, NULL);
	CHECK(result.serial == 75 &&
	      result.document_status == FPLINUX_UI_DOCUMENT_CANCELLED);
}

static void request_storage(struct fixture *fixture, struct peer *app,
			    uint32_t serial,
			    enum fplinux_volume_operation operation,
			    uint32_t volume_id)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_STORAGE_REQUEST,
		.serial = serial,
		.volume_operation = operation,
		.volume_id = volume_id,
	};

	issue(fixture, app, &message);
}

static void test_storage_no_card(struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message result;

	request_storage(fixture, app, 41, FPLINUX_VOLUME_REFRESH, 0);
	result = wait_message(fixture, app, FPLINUX_UI_SESSION_STORAGE_RESULT,
			      NULL);
	CHECK(result.serial == 41 && result.volume_result.request_id == 41);
	CHECK(!result.volume_result.error &&
	      !result.volume_result.snapshot.count &&
	      !result.volume_result.snapshot.home_persistent);
	request_storage(fixture, app, 42, FPLINUX_VOLUME_CONNECT, 999);
	result = wait_message(fixture, app, FPLINUX_UI_SESSION_STORAGE_RESULT,
			      NULL);
	CHECK(result.serial == 42 && result.volume_result.error == ESTALE);
	CHECK(fplinux_session_focused_pid(fixture->session) == app->pid);
}

static void test_storage_busy_survives_home_and_discards_dead_origin(
	struct fixture *fixture)
{
	struct peer *launcher = start_launcher(fixture);
	struct peer *app = show_app(fixture, launcher, TEST_APP);
	struct fplinux_ui_session_message result;
	struct command crash = { .type = COMMAND_CRASH };
	uint64_t deadline;
	int writer = -1;

	/* A FIFO holds only the worker's mount-table read, not manager dispatch. */
	CHECK(unlink(fixture->storage_mountinfo) == 0);
	CHECK(mkfifo(fixture->storage_mountinfo, 0600) == 0);
	request_storage(fixture, app, 71, FPLINUX_VOLUME_REFRESH, 0);
	request_storage(fixture, app, 72, FPLINUX_VOLUME_REFRESH, 0);
	result = wait_message(fixture, app, FPLINUX_UI_SESSION_STORAGE_RESULT,
			      NULL);
	CHECK(result.serial == 72 && result.volume_result.error == EBUSY);
	return_home(fixture, launcher);
	CHECK(fplinux_session_focused_pid(fixture->session) == launcher->pid);
	send_command(app->fd, &crash);
	wait_reaped(fixture, app->pid);
	app = show_app(fixture, launcher, TEST_APP);
	request_storage(fixture, app, 71, FPLINUX_VOLUME_REFRESH, 0);
	result = wait_message(fixture, app, FPLINUX_UI_SESSION_STORAGE_RESULT,
			      NULL);
	CHECK(result.serial == 71 && result.volume_result.error == EBUSY);
	deadline = real_ms() + 2000;
	while (writer < 0 && real_ms() < deadline) {
		writer = open(fixture->storage_mountinfo,
			      O_WRONLY | O_NONBLOCK | O_CLOEXEC);
		if (writer < 0) {
			CHECK(errno == ENXIO);
			pump(fixture, 2);
		}
	}
	CHECK(writer >= 0);
	static const char mount[] = "1 0 0:1 / / rw - tmpfs tmpfs rw\n";
	CHECK(write(writer, mount, sizeof(mount) - 1) ==
	      (ssize_t)sizeof(mount) - 1);
	CHECK(close(writer) == 0);
	CHECK(unlink(fixture->storage_mountinfo) == 0);
	write_file(fixture->storage_mountinfo, mount);
	deadline = real_ms() + 2000;
	for (uint32_t serial = 73;; ++serial) {
		request_storage(fixture, app, serial, FPLINUX_VOLUME_REFRESH,
				0);
		result = wait_message(fixture, app,
				      FPLINUX_UI_SESSION_STORAGE_RESULT, NULL);
		CHECK(result.serial == serial);
		if (!result.volume_result.error)
			break;
		CHECK(result.volume_result.error == EBUSY &&
		      real_ms() < deadline);
	}
	CHECK(!take_message(app, FPLINUX_UI_SESSION_STORAGE_RESULT, NULL,
			    &result));
}

int main(int argc, char **argv)
{
	if (getenv("FPLINUX_APP_ID"))
		return run_peer();
	if ((argc == 1 || (argc == 2 && !strcmp(argv[1], "--no-audio"))) &&
	    getenv("FPLINUX_TEST_CLOCK_SIGNAL_FILE"))
		return run_clock_signal_peer();
	CHECK(argc == 3 || argc == 7);
	if (!strncmp(argv[1], "storage-", 8))
		CHECK(setenv("FPLINUX_TEST_STORAGE", "1", 1) == 0);
	if (!strncmp(argv[1], "media-mode-", 11) ||
	    !strcmp(argv[1], "wifi-controls") ||
	    !strcmp(argv[1], "wifi-station-requests") ||
	    !strncmp(argv[1], "wifi-restore-", 13))
		CHECK(setenv("FPLINUX_TEST_WIFI", "1", 1) == 0);
	if (!strncmp(argv[1], "wifi-restore-", 13)) {
		CHECK(setenv("FPLINUX_TEST_WIFI_PRESET", "1", 1) == 0);
		hold_wireless_result = true;
	}
	if (!strcmp(argv[1], "volume-loaded"))
		CHECK(setenv("FPLINUX_TEST_VOLUME_PRESET", "1", 1) == 0);
	CHECK(atexit(cleanup) == 0);
	bool brightness = !strcmp(argv[1], "brightness-home") ||
			  (!strncmp(argv[1], "light-effect-", 13) &&
			   strcmp(argv[1], "light-effect-unavailable")) ||
			  !strcmp(argv[1], "brightness-crash") ||
			  !strncmp(argv[1], "quick-settings-", 15) ||
			  !strncmp(argv[1], "settings-preview-cancel-", 24) ||
			  !strncmp(argv[1], "task-view-", 10) ||
			  !strncmp(argv[1], "wake-", 5) ||
			  !strncmp(argv[1], "standby-", 8) ||
			  (!strncmp(argv[1], "levels-", 7) &&
			   strcmp(argv[1], "levels-unavailable"));
	unsigned int keypad_max = 0;
	int width = argc == 7 ? atoi(argv[3]) : 240;
	int height = argc == 7 ? atoi(argv[4]) : 320;
	struct fixture *fixture;
	char signal_path[PATH_MAX];
	char power_state[PATH_MAX];
	char mode_path[PATH_MAX];
	const char *standby_states = NULL;
	bool autosleep = !strncmp(argv[1], "automatic-standby", 17);
	enum fplinux_ui_autosleep_mode initial_autosleep_mode =
		FPLINUX_UI_AUTOSLEEP_OFF;
	enum fplinux_ui_autosleep_mode autosleep_mode =
		FPLINUX_UI_AUTOSLEEP_DEEP;
	bool standby_supported =
		!strncmp(argv[1], "standby-quick-settings", 22) ||
		!strncmp(argv[1], "standby-cancel-", 15) ||
		!strcmp(argv[1], "standby-launcher-restart") ||
		!strcmp(argv[1], "standby-wake-clock");

	if (autosleep) {
		if (!strcmp(argv[1], "automatic-standby-normal-default")) {
			autosleep_mode = FPLINUX_UI_AUTOSLEEP_NORMAL;
			initial_autosleep_mode = FPLINUX_UI_AUTOSLEEP_NORMAL;
		} else if (!strcmp(argv[1], "automatic-standby-normal")) {
			autosleep_mode = FPLINUX_UI_AUTOSLEEP_NORMAL;
			initial_autosleep_mode = FPLINUX_UI_AUTOSLEEP_DEEP;
			CHECK(setenv("FPLINUX_TEST_AUTOSLEEP_SETTING", "deep",
				     1) == 0);
		} else if (!strcmp(argv[1], "automatic-standby-off")) {
			autosleep_mode = FPLINUX_UI_AUTOSLEEP_OFF;
			CHECK(setenv("FPLINUX_TEST_AUTOSLEEP_SETTING", "off",
				     1) == 0);
		}
		standby_states = autosleep_mode == FPLINUX_UI_AUTOSLEEP_DEEP ?
					 "standby" :
					 "standby\tfreeze";
		CHECK(setenv("FPLINUX_TEST_AUTOSLEEP", "1", 1) == 0);
	} else if (standby_supported) {
		standby_states = "standby\tfreeze\n";
	} else if (!strcmp(argv[1], "standby-unsupported")) {
		standby_states = "freeze not-standby\n";
		CHECK(setenv("FPLINUX_TEST_AUTOSLEEP_SETTING", "normal", 1) ==
		      0);
	}
	if (standby_states) {
		path_join(power_state, argv[2], "power-state");
		write_file(power_state, standby_states);
	}

	if (!strcmp(argv[1], "clock-reset-rtc"))
		current_time = 0;
	if (!strcmp(argv[1], "media-mode-missing-features"))
		CHECK(setenv("FPLINUX_TEST_MISSING_FEATURES", "1", 1) == 0);
	if (!strcmp(argv[1], "media-mode-missing-purpose"))
		CHECK(setenv("FPLINUX_TEST_MISSING_PURPOSE", "1", 1) == 0);
	if (!strncmp(argv[1], "media-mode-", 11) ||
	    !strcmp(argv[1], "clock-signal-silent")) {
		unsigned char value[4] = { 0, 0, 0, 0 };
		int fd;

		if (!strcmp(argv[1], "media-mode-normal"))
			value[3] = 15;
		else if (!strcmp(argv[1], "media-mode-missing-features") ||
			 !strcmp(argv[1], "media-mode-missing-purpose"))
			value[3] = 15;
		else if (!strcmp(argv[1], "media-mode-limited"))
			value[3] = 10;
		else if (!strcmp(argv[1], "media-mode-audio-only"))
			value[3] = 1;
		path_join(mode_path, argv[2], "chosen-mode");
		fd = open(mode_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		CHECK(fd >= 0);
		CHECK(write(fd, value, sizeof(value)) ==
		      (ssize_t)sizeof(value));
		CHECK(close(fd) == 0);
		CHECK(setenv("FPLINUX_TEST_MODE_PATH", mode_path, 1) == 0);
	}
	if (!strcmp(argv[1], "clock-signal-lifetime") ||
	    !strcmp(argv[1], "clock-signal-silent") ||
	    !strcmp(argv[1], "media-clock-owner")) {
		path_join(signal_path, argv[2], "signal-log");
		CHECK(setenv("FPLINUX_TEST_CLOCK_SIGNAL_FILE", signal_path,
			     1) == 0);
		CHECK(setenv("FPLINUX_TEST_CLOCK_SIGNAL_MODE", "fail", 1) == 0);
		if (!strcmp(argv[1], "clock-signal-silent"))
			CHECK(setenv("FPLINUX_TEST_NO_OUTPUT", "1", 1) == 0);
	}

	if (!strcmp(argv[1], "keypad-light") ||
	    (!strncmp(argv[1], "light-effect-", 13) &&
	     strcmp(argv[1], "light-effect-unavailable")))
		keypad_max = 255;
	else if (!strcmp(argv[1], "keypad-light-binary"))
		keypad_max = 1;
	fixture = create_fixture(
		argv[2], width, height, brightness, keypad_max,
		!strncmp(argv[1], "task-localized-", 15) ? "ru" : "en",
		autosleep || !strncmp(argv[1], "battery-notice-", 15) ||
				!strcmp(argv[1], "light-effect-battery") ||
				!strcmp(argv[1], "levels-battery-priority") ?
			80 :
		!strncmp(argv[1], "battery-", 8) ? 3 :
						   -1,
		!strncmp(argv[1], "media-", 6) ||
			(!strncmp(argv[1], "levels-", 7) &&
			 strcmp(argv[1], "levels-unavailable")) ||
			(!strncmp(argv[1], "volume-", 7) &&
			 strcmp(argv[1], "volume-keys-unavailable")),
		standby_states ? power_state : NULL);

	if (!strcmp(argv[1], "clock-signal-silent"))
		test_silent_clock_ring(fixture);
	else if (!strncmp(argv[1], "media-mode-", 11))
		test_feature_permissions(
			fixture,
			!strcmp(argv[1], "media-mode-normal") ||
				!strcmp(argv[1], "media-mode-audio-only"),
			!strcmp(argv[1], "media-mode-normal") ||
				!strcmp(argv[1], "media-mode-limited"));
	else if (!strcmp(argv[1], "light-effect-policy"))
		test_light_effect_policy(fixture);
	else if (!strcmp(argv[1], "light-effect-lifecycle"))
		test_light_effect_lifecycle(fixture);
	else if (!strcmp(argv[1], "light-effect-failure"))
		test_light_effect_capability_and_failure(fixture);
	else if (!strcmp(argv[1], "light-effect-clock"))
		test_light_effect_clock(fixture);
	else if (!strcmp(argv[1], "light-effect-battery"))
		test_light_effect_battery(fixture);
	else if (!strcmp(argv[1], "light-effect-unavailable"))
		test_light_effect_missing_resources(fixture);
	else if (!strcmp(argv[1], "levels-coalesced-steps"))
		test_levels_coalesced_steps_follow_ack(fixture);
	else if (!strcmp(argv[1], "levels-snapshots"))
		test_levels_initial_and_foreground_snapshots(fixture);
	else if (!strcmp(argv[1], "levels-editor-save"))
		test_levels_steps_preserve_editor_save(fixture);
	else if (!strcmp(argv[1], "levels-limit-hold"))
		test_levels_limit_hold_release(fixture);
	else if (!strcmp(argv[1], "levels-softkeys-fullscreen") ||
		 !strcmp(argv[1], "levels-softkeys-integrated"))
		test_levels_reserve_visible_local_softkeys(
			fixture,
			!strcmp(argv[1], "levels-softkeys-fullscreen"));
	else if (!strcmp(argv[1], "levels-inline-sleep"))
		test_levels_inline_and_sleep_are_silent(fixture);
	else if (!strcmp(argv[1], "levels-save-fails"))
		test_levels_applied_save_failure(fixture);
	else if (!strcmp(argv[1], "levels-client-direction"))
		test_levels_client_cannot_publish(fixture);
	else if (!strcmp(argv[1], "levels-unavailable"))
		test_levels_unavailable_is_not_zero(fixture);
	else if (!strcmp(argv[1], "levels-battery-priority"))
		test_levels_battery_notice_priority(fixture);
	else if (!strcmp(argv[1], "volume-keys-phone"))
		test_volume_keys(fixture);
	else if (!strcmp(argv[1], "volume-keys-pending"))
		test_volume_keys_pending(fixture);
	else if (!strcmp(argv[1], "volume-keys-preview"))
		test_volume_keys_preview(fixture);
	else if (!strcmp(argv[1], "volume-keys-during-save"))
		test_volume_keys_during_save(fixture);
	else if (!strcmp(argv[1], "volume-save-after-home"))
		test_volume_save_after_home(fixture);
	else if (!strcmp(argv[1], "volume-keys-repeat"))
		test_volume_keys_repeat(fixture);
	else if (!strcmp(argv[1], "volume-keys-power"))
		test_volume_keys_power(fixture);
	else if (!strcmp(argv[1], "volume-keys-unavailable"))
		test_volume_keys_unavailable(fixture);
	else if (!strcmp(argv[1], "volume-keys-timeout"))
		test_volume_keys_timeout(fixture);
	else if (!strcmp(argv[1], "volume-error-serials"))
		test_volume_error_serials(fixture);
	else if (!strcmp(argv[1], "volume-relative-steps"))
		test_volume_relative_steps(fixture);
	else if (!strcmp(argv[1], "volume-classes"))
		test_volume_classes(fixture);
	else if (!strcmp(argv[1], "volume-ringing-keys"))
		test_volume_ringing_keys(fixture);
	else if (!strcmp(argv[1], "volume-keyguard-alarm"))
		test_volume_keyguard_alarm(fixture);
	else if (!strcmp(argv[1], "volume-output-speaker") ||
		 !strcmp(argv[1], "volume-output-headphones") ||
		 !strcmp(argv[1], "volume-output-error"))
		test_output_controls(
			fixture, !strcmp(argv[1], "volume-output-headphones"),
			!strcmp(argv[1], "volume-output-error"));
	else if (!strncmp(argv[1], "volume-", 7))
		test_volume_controls(fixture, argv[1]);
	else if (!strcmp(argv[1], "wifi-controls") ||
		 !strcmp(argv[1], "wifi-unsupported"))
		test_wireless_controls(fixture,
				       !strcmp(argv[1], "wifi-controls"));
	else if (!strcmp(argv[1], "wifi-station-requests"))
		test_wifi_station_requests(fixture);
	else if (!strncmp(argv[1], "wifi-restore-", 13))
		test_wifi_restore(fixture, argv[1]);
	else if (!strcmp(argv[1], "storage-no-card"))
		test_storage_no_card(fixture);
	else if (!strcmp(argv[1], "storage-busy-lifecycle"))
		test_storage_busy_survives_home_and_discards_dead_origin(
			fixture);
	else if (!strcmp(argv[1], "media-home-resume-close"))
		test_media_home_resume_close(fixture);
	else if (!strcmp(argv[1], "media-relative-volume"))
		test_media_relative_volume(fixture);
	else if (!strcmp(argv[1], "media-background-grant"))
		test_media_background_grant(fixture);
	else if (!strcmp(argv[1], "media-activity"))
		test_media_activity(fixture);
	else if (!strcmp(argv[1], "media-lock-crash"))
		test_media_lock_crash(fixture);
	else if (!strcmp(argv[1], "media-effect-error"))
		test_media_effect_error(fixture);
	else if (!strcmp(argv[1], "media-clock-owner"))
		test_clock_signal_lifetime(fixture);
	else if (!strcmp(argv[1], "clock-reset-rtc"))
		test_clock_recovers_after_reset_rtc(fixture);
	else if (!strcmp(argv[1], "clock-signal-lifetime"))
		test_clock_signal_lifetime(fixture);
	else if (!strcmp(argv[1], "clock-launcher-restart"))
		test_clock_restart_needs_new_ring_frame(fixture);
	else if (!strcmp(argv[1], "clock-home-presentation"))
		test_clock_home_presentation(fixture);
	else if (!strcmp(argv[1], "clock-realtime-alarm"))
		test_clock_realtime_alarm(fixture);
	else if (!strcmp(argv[1], "clock-survives-home-close"))
		test_clock_survives_home_close(fixture);
	else if (!strcmp(argv[1], "clock-foreign-peer"))
		test_clock_authority(fixture, false);
	else if (!strcmp(argv[1], "clock-launcher-authority"))
		test_clock_authority(fixture, true);
	else if (!strcmp(argv[1], "clock-locked-ring-keys"))
		test_clock_locked_ring_keys(fixture);
	else if (!strcmp(argv[1], "clock-save-retry"))
		test_clock_save_retry_preserves_identity(fixture, false);
	else if (!strcmp(argv[1], "clock-published-retry"))
		test_clock_save_retry_preserves_identity(fixture, true);
	else if (!strcmp(argv[1], "clock-save-current-model"))
		test_clock_save_checkpoints_current_model_without_edit(fixture);
	else if (!strcmp(argv[1], "startup-frame-before-ready"))
		test_startup_current_scene(fixture, false);
	else if (!strcmp(argv[1], "startup-ready-before-lock-frame"))
		test_startup_current_scene(fixture, true);
	else if (!strcmp(argv[1], "startup-resize-before-presentation"))
		test_startup_resize_before_presentation(fixture);
	else if (!strcmp(argv[1], "startup-timeout-without-ack"))
		test_startup_restarts_launcher_without_ack(fixture);
	else if (!strcmp(argv[1], "home-retains-exit-saves"))
		test_home_retains_exit_saves(fixture);
	else if (!strcmp(argv[1], "background-mode-resume"))
		test_background_mode_applies_on_resume(fixture);
	else if (!strcmp(argv[1], "close-cancel-stale"))
		test_close_cancel_and_stale_reply(fixture);
	else if (!strcmp(argv[1], "close-ready-scenes"))
		test_close_ready_retains_scene_before_reply(fixture);
	else if (!strcmp(argv[1], "close-wait-scenes"))
		test_close_wait_needs_decision_and_system_frames(fixture);
	else if (!strcmp(argv[1], "close-wait-home-repeat"))
		test_close_wait_survives_home_and_repeated_close(fixture);
	else if (!strcmp(argv[1], "close-unanswered-timeout"))
		test_close_unanswered_has_bounded_timeout(fixture);
	else if (!strcmp(argv[1], "close-wait-after-home"))
		test_delayed_close_wait_after_home_stays_hidden(fixture);
	else if (!strcmp(argv[1], "close-background-wait"))
		test_close_background_wait_activates_same_instance(fixture);
	else if (!strcmp(argv[1], "task-close-ready"))
		test_task_close_ready_keeps_tasks(fixture);
	else if (!strcmp(argv[1], "task-close-wait"))
		test_task_close_wait_returns_tasks(fixture, false);
	else if (!strcmp(argv[1], "task-close-repeat"))
		test_task_close_wait_returns_tasks(fixture, true);
	else if (!strcmp(argv[1], "task-close-cancel-exit"))
		test_task_close_cancel_keeps_ordinary_exit(fixture);
	else if (!strcmp(argv[1], "task-close-home"))
		test_task_close_home_supersedes_return(fixture);
	else if (!strcmp(argv[1], "task-close-fullscreen"))
		test_task_close_fullscreen_restores_tasks(fixture);
	else if (!strcmp(argv[1], "task-close-document"))
		test_task_close_document_stays_tasks(fixture, false);
	else if (!strcmp(argv[1], "task-close-waiting-document"))
		test_task_close_document_stays_tasks(fixture, true);
	else if (!strcmp(argv[1], "task-close-new-activation"))
		test_task_close_new_activation_supersedes_return(fixture);
	else if (!strcmp(argv[1], "settings-retry-latest"))
		test_settings_retries_latest_value(fixture, false);
	else if (!strcmp(argv[1], "settings-retry-unchanged"))
		test_settings_retries_latest_value(fixture, true);
	else if (!strcmp(argv[1], "midi-soundfont-changes"))
		test_midi_soundfont_changes(fixture);
	else if (!strcmp(argv[1], "settings-applied-error-view"))
		test_settings_applied_error_rebuilds_before_ack(fixture);
	else if (!strcmp(argv[1], "settings-preview-cancel-retry"))
		test_settings_preview_cancel_keeps_storage_retry(fixture,
								 false);
	else if (!strcmp(argv[1], "settings-preview-cancel-published-retry"))
		test_settings_preview_cancel_keeps_storage_retry(fixture, true);
	else if (!strcmp(argv[1], "shutdown-saves-bounded"))
		test_shutdown_saves_and_bounds_unresponsive_peers(fixture);
	else if (!strcmp(argv[1], "task-controls"))
		test_task_controls(fixture);
	else if (!strcmp(argv[1], "task-localized-title"))
		test_task_localized_title(fixture);
	else if (!strcmp(argv[1], "document-candidates"))
		test_document_candidates(fixture);
	else if (!strcmp(argv[1], "document-locked-busy"))
		test_document_locked_returns_busy(fixture);
	else if (!strcmp(argv[1], "document-background-busy"))
		test_document_background_returns_busy(fixture);
	else if (!strcmp(argv[1], "document-closing-busy"))
		test_document_closing_returns_busy(fixture);
	else if (!strcmp(argv[1], "document-launcher-unauthorized"))
		test_document_launcher_is_unauthorized(fixture);
	else if (!strcmp(argv[1], "document-cold-return"))
		test_document_cold_return(fixture, false,
					  FPLINUX_UI_SESSION_EXIT);
	else if (!strcmp(argv[1], "document-back-keeps-handler"))
		test_document_cold_return(fixture, false,
					  FPLINUX_UI_SESSION_BACK_KEEP_RUNNING);
	else if (!strcmp(argv[1], "document-exit-before-frame"))
		test_document_exit_before_frame_returns_to_origin(fixture);
	else if (!strcmp(argv[1], "document-runtime-fullscreen-return"))
		test_document_cold_return(fixture, true,
					  FPLINUX_UI_SESSION_EXIT);
	else if (!strcmp(argv[1], "document-closed-origin-catalogue"))
		test_document_closed_origin_returns_catalogue(fixture);
	else if (!strcmp(argv[1], "document-nested-return-scenes"))
		test_document_nested_return_keeps_each_caller_scene(fixture);
	else if (!strcmp(argv[1], "document-self-return"))
		test_document_self_return(fixture, SELF_ACCEPT, false);
	else if (!strcmp(argv[1], "document-self-cancel"))
		test_document_self_return(fixture, SELF_CANCEL, false);
	else if (!strcmp(argv[1], "document-self-error"))
		test_document_self_return(fixture, SELF_ERROR, false);
	else if (!strcmp(argv[1], "document-self-restart"))
		test_document_self_return(fixture, SELF_RESTART, false);
	else if (!strcmp(argv[1], "document-self-restart-error"))
		test_document_self_return(fixture, SELF_RESTART_ERROR, false);
	else if (!strcmp(argv[1], "document-self-restart-cancel"))
		test_document_self_return(fixture, SELF_RESTART_CANCEL, false);
	else if (!strcmp(argv[1], "document-self-loading-cancel"))
		test_document_self_loading_cancel(fixture, false, false);
	else if (!strcmp(argv[1], "document-self-restart-loading-cancel"))
		test_document_self_loading_cancel(fixture, true, false);
	else if (!strcmp(argv[1], "document-self-loading-timeout"))
		test_document_self_loading_cancel(fixture, true, true);
	else if (!strcmp(argv[1], "document-self-retained-loading-timeout"))
		test_document_self_loading_cancel(fixture, false, true);
	else if (!strcmp(argv[1], "document-self-launcher"))
		test_document_self_return(fixture, SELF_ACCEPT, true);
	else if (!strcmp(argv[1], "document-wait-error"))
		test_document_wait_restart(fixture, false);
	else if (!strcmp(argv[1], "document-restart-bounded"))
		test_document_wait_restart(fixture, true);
	else if (!strcmp(argv[1], "document-restart-external-return"))
		test_external_document_restart_returns_to_origin(fixture);
	else if (!strcmp(argv[1], "document-warm-cancel"))
		test_document_warm_cancel(fixture);
	else if (!strcmp(argv[1], "document-wait-home-resume"))
		test_document_wait_home(fixture, true);
	else if (!strcmp(argv[1], "document-wait-home-error"))
		test_document_wait_home(fixture, false);
	else if (!strcmp(argv[1], "document-tasks-full"))
		test_document_tasks_full(fixture);
	else if (!strcmp(argv[1], "document-child-exits-before-hello"))
		test_document_child_exits_before_hello(fixture);
	else if (!strcmp(argv[1], "activation-intent-frame-barrier"))
		test_activation_intent_and_frame_barrier(fixture);
	else if (!strcmp(argv[1], "activation-ended-task"))
		test_resume_ended_task_during_handoff(fixture);
	else if (!strcmp(argv[1], "activation-cancel-retains"))
		test_retained_activation_cancel(fixture, "cancel");
	else if (!strcmp(argv[1], "activation-home-retains"))
		test_retained_activation_cancel(fixture, "home");
	else if (!strcmp(argv[1], "activation-timeout-retains"))
		test_retained_activation_cancel(fixture, "timeout");
	else if (!strcmp(argv[1], "task-localized-live"))
		test_task_titles_follow_applied_locale(fixture, false, false);
	else if (!strcmp(argv[1], "task-localized-live-save-fails"))
		test_task_titles_follow_applied_locale(fixture, false, true);
	else if (!strcmp(argv[1], "task-localized-explicit-default"))
		test_task_titles_follow_applied_locale(fixture, true, false);
	else if (!strcmp(argv[1], "task-stale-lock"))
		test_task_stale_and_locked(fixture);
	else if (!strcmp(argv[1], "red-home-retains"))
		test_red_home_retains_task(fixture, false);
	else if (!strcmp(argv[1], "red-home-fullscreen"))
		test_red_home_retains_task(fixture, true);
	else if (!strcmp(argv[1], "task-view-red-home"))
		test_task_view_red_returns_home(fixture);
	else if (!strcmp(argv[1], "task-view-back-home"))
		test_task_view_closed_home_locks(fixture, true);
	else if (!strcmp(argv[1], "task-view-query-home"))
		test_task_view_closed_home_locks(fixture, false);
	else if (!strcmp(argv[1], "task-view-restart-home"))
		test_task_view_restart_restores_base(fixture, false);
	else if (!strcmp(argv[1], "task-view-restart-catalogue"))
		test_task_view_restart_restores_base(fixture, true);
	else if (!strcmp(argv[1], "task-view-activation-selection"))
		test_task_view_close_preserves_activated_selection(fixture);
	else if (!strcmp(argv[1], "first-buffer-handoff"))
		test_first_buffer_handoff(fixture, true);
	else if (!strcmp(argv[1], "ready-after-buffer"))
		test_first_buffer_handoff(fixture, false);
	else if (!strcmp(argv[1], "fullscreen-launch-held"))
		test_fullscreen_launch_retains_until_first_buffer(fixture);
	else if (!strcmp(argv[1], "appearance-launcher-first"))
		test_appearance_waits_for_both_frames(fixture, false, false);
	else if (!strcmp(argv[1], "appearance-requester-first"))
		test_appearance_waits_for_both_frames(fixture, true, false);
	else if (!strcmp(argv[1], "appearance-save-fails"))
		test_appearance_waits_for_both_frames(fixture, false, true);
	else if (!strcmp(argv[1], "appearance-home"))
		test_appearance_leave_retains_scene(fixture, true);
	else if (!strcmp(argv[1], "appearance-close"))
		test_appearance_leave_retains_scene(fixture, false);
	else if (!strcmp(argv[1], "close-appearance-independent"))
		test_close_and_appearance_require_separate_frames(fixture);
	else if (!strcmp(argv[1], "peer-authentication"))
		test_peer_authentication(fixture);
	else if (!strcmp(argv[1], "cancel-cleans-process"))
		test_cancel_cleans_process(fixture);
	else if (!strcmp(argv[1], "key-routing"))
		test_key_routing(fixture);
	else if (!strcmp(argv[1], "input-language"))
		test_input_language(fixture, false);
	else if (!strcmp(argv[1], "input-language-save-fails"))
		test_input_language(fixture, true);
	else if (!strcmp(argv[1], "wake-stays-dark-before-presentation"))
		test_wake_stays_dark_before_presentation(fixture);
	else if (!strcmp(argv[1], "wake-late-commit"))
		test_wake_late_commit(fixture);
	else if (!strcmp(argv[1], "wake-integrated-buffers"))
		test_wake_application_buffers(fixture, false);
	else if (!strcmp(argv[1], "wake-fullscreen-buffer"))
		test_wake_application_buffers(fixture, true);
	else if (!strcmp(argv[1], "wake-output-reset"))
		test_wake_output_reset(fixture, false);
	else if (!strcmp(argv[1], "wake-new-wake"))
		test_wake_output_reset(fixture, true);
	else if (!strcmp(argv[1], "wake-launcher-restart"))
		test_wake_launcher_restart(fixture);
	else if (!strcmp(argv[1], "quick-settings-authority"))
		test_quick_settings_authority(fixture);
	else if (!strncmp(argv[1], "quick-settings-", 15))
		test_quick_settings_preview_ends(fixture, argv[1] + 15);
	else if (autosleep)
		test_automatic_standby(fixture, power_state, standby_states,
				       initial_autosleep_mode, autosleep_mode);
	else if (!strcmp(argv[1], "standby-unsupported"))
		test_standby_unsupported(fixture, power_state, standby_states);
	else if (!strcmp(argv[1], "standby-wake-clock"))
		test_standby_wakes_for_clock(fixture, power_state);
	else if (!strcmp(argv[1], "standby-launcher-restart"))
		test_standby_launcher_restart(fixture, power_state,
					      standby_states);
	else if (!strncmp(argv[1], "standby-cancel-", 15))
		test_standby_wait_cancel(fixture, power_state, standby_states,
					 argv[1] + 15);
	else if (standby_supported)
		test_quick_settings_standby(
			fixture, power_state, standby_states,
			!strcmp(argv[1], "standby-quick-settings-held-ok"));
	else if (brightness)
		test_brightness_restore(fixture,
					!strcmp(argv[1], "brightness-crash"));
	else if (keypad_max)
		test_keypad_light(fixture, keypad_max == 1);
	else if (!strcmp(argv[1], "settings-errors-time"))
		test_settings_errors_time(fixture);
	else if (!strcmp(argv[1], "settings-theme-home-before-request"))
		test_settings_choice_home_before_request(fixture, true);
	else if (!strcmp(argv[1], "settings-locale-home-before-request"))
		test_settings_choice_home_before_request(fixture, false);
	else if (!strcmp(argv[1], "battery-notice-frame"))
		test_battery_notice_waits_for_current_frame(fixture, false);
	else if (!strcmp(argv[1], "battery-notice-upgrade"))
		test_battery_notice_waits_for_current_frame(fixture, true);
	else if (!strcmp(argv[1], "battery-charger-wake-charged"))
		test_battery_charger_wake(fixture, "80\n", 80, "");
	else if (!strcmp(argv[1], "battery-charger-wake-low"))
		test_battery_charger_wake(fixture, "10\n", 10, "battery-low");
	else if (!strcmp(argv[1], "battery-charger-wake-critical"))
		test_battery_charger_wake(fixture, "3\n", 3,
					  "battery-critical");
	else if (!strcmp(argv[1], "surface-box") && argc == 7)
		test_surface_box(fixture, atoi(argv[5]), atoi(argv[6]));
	else
		CHECK(false);
	return 0;
}
