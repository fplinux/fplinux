// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include "fplinux-brightness-client.h"
#include "fplinux-brightness-wire.h"
#include "fplinux-cli.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <tinycbor/cbor.h>
#include <unistd.h>

#define CLIENT_COUNT 32
#define PATH_CAPACITY 256
/* A definite map of two short keys, a name, and 11 unsigned levels. */
#define CONFIG_CAPACITY 416
#define STATE_CAPACITY 9
#define DEFAULT_LEVEL 7U

enum { OPTION_CONFIG, OPTION_BACKLIGHT, OPTION_SOCKET, OPTION_STATE };

struct brightness_service {
	char backlight[PATH_CAPACITY];
	const char *socket_path;
	const char *state_path;
	unsigned int levels[11];
	unsigned int baseline;
	int listener;
	int lock;
	int lease;
	int clients[CLIENT_COUNT];
};

static volatile sig_atomic_t stopped;

static void stop_signal(int signum)
{
	(void)signum;
	stopped = 1;
}

static bool decimal(const char *text, unsigned int maximum, unsigned int *value)
{
	unsigned int result = 0;
	const char *cursor = text;

	if (!*cursor || (*cursor == '0' && cursor[1]))
		return false;
	for (; *cursor; ++cursor) {
		unsigned int digit;

		if (*cursor < '0' || *cursor > '9')
			return false;
		digit = (unsigned int)(*cursor - '0');
		if (result > (maximum - digit) / 10)
			return false;
		result = result * 10 + digit;
	}
	*value = result;
	return true;
}

static bool backlight_name_valid(const char *name)
{
	const char *cursor;

	if (!*name || !strcmp(name, ".") || !strcmp(name, ".."))
		return false;
	for (cursor = name; *cursor; ++cursor) {
		if ((*cursor >= 'a' && *cursor <= 'z') ||
		    (*cursor >= 'A' && *cursor <= 'Z') ||
		    (*cursor >= '0' && *cursor <= '9') || *cursor == '_' ||
		    *cursor == '-' || *cursor == '.')
			continue;
		return false;
	}
	return true;
}

static size_t read_record(const char *path, uint8_t *data, size_t capacity,
			  bool *missing)
{
	FILE *file = fopen(path, "rb");
	size_t length;
	bool complete;

	if (!file) {
		if (missing && errno == ENOENT)
			*missing = true;
		return 0;
	}
	length = fread(data, 1, capacity, file);
	if (ferror(file)) {
		fclose(file);
		errno = EIO;
		return 0;
	}
	complete = length > 0 && length < capacity;
	if (fclose(file) < 0)
		return 0;
	if (!complete) {
		errno = EINVAL;
		return 0;
	}
	return length;
}

static bool config_text(CborValue *item, char *text, size_t capacity)
{
	CborValue next;
	size_t length;

	if (!cbor_value_is_text_string(item) ||
	    cbor_value_get_string_length(item, &length) || length >= capacity ||
	    cbor_value_copy_text_string(item, text, &capacity, &next) ||
	    memchr(text, '\0', length))
		return false;

	*item = next;
	return true;
}

static bool config_levels(CborValue *item, unsigned int *levels)
{
	CborValue values;
	size_t count;
	unsigned int i;

	if (!cbor_value_is_array(item) ||
	    cbor_value_get_array_length(item, &count) ||
	    count != FPLINUX_BRIGHTNESS_LEVEL_MAX + 1 ||
	    cbor_value_enter_container(item, &values))
		return false;

	for (i = 0; i < count; ++i) {
		uint64_t raw;

		if (!cbor_value_is_unsigned_integer(&values) ||
		    cbor_value_get_uint64(&values, &raw) || raw > UINT16_MAX ||
		    (i == 0 ? raw != 0 : raw <= levels[i - 1]) ||
		    cbor_value_advance_fixed(&values))
			return false;
		levels[i] = raw;
	}
	return cbor_value_leave_container(item, &values) == CborNoError;
}

static int load_config(struct brightness_service *service, const char *path,
		       const char *backlight_override)
{
	uint8_t data[CONFIG_CAPACITY + 1];
	char name[PATH_CAPACITY] = { 0 };
	size_t length = read_record(path, data, sizeof(data), NULL);
	CborParser parser;
	CborValue root, fields;
	bool have_levels = false;
	size_t count;

	if (!length)
		return -1;
	if (cbor_parser_init(data, length, 0, &parser, &root) ||
	    !cbor_value_is_map(&root) ||
	    cbor_value_get_map_length(&root, &count) || count != 2 ||
	    cbor_value_enter_container(&root, &fields))
		goto invalid;

	while (!cbor_value_at_end(&fields)) {
		char key[sizeof("backlight")];

		if (!config_text(&fields, key, sizeof(key)))
			goto invalid;
		if (!strcmp(key, "backlight")) {
			if (*name ||
			    !config_text(&fields, name, sizeof(name)) ||
			    !backlight_name_valid(name))
				goto invalid;
		} else if (!strcmp(key, "levels")) {
			if (have_levels ||
			    !config_levels(&fields, service->levels))
				goto invalid;
			have_levels = true;
		} else {
			goto invalid;
		}
	}
	if (cbor_value_leave_container(&root, &fields) ||
	    cbor_value_get_next_byte(&root) != data + length)
		goto invalid;
	if (snprintf(service->backlight, sizeof(service->backlight), "%s%s",
		     backlight_override ? "" : "/sys/class/backlight/",
		     backlight_override ? backlight_override : name) >=
	    (int)sizeof(service->backlight))
		goto invalid;
	return 0;

invalid:
	errno = EINVAL;
	return -1;
}

static int attribute_path(char *path, size_t capacity,
			  const struct brightness_service *service,
			  const char *attribute)
{
	if (snprintf(path, capacity, "%s/%s", service->backlight, attribute) >=
	    (int)capacity) {
		errno = ENAMETOOLONG;
		return -1;
	}
	return 0;
}

static int check_maximum(const struct brightness_service *service)
{
	char path[PATH_CAPACITY + 32], data[32];
	unsigned int maximum;
	FILE *file;
	size_t length;

	if (attribute_path(path, sizeof(path), service, "max_brightness") < 0)
		return -1;
	file = fopen(path, "r");
	if (!file)
		return -1;
	length = fread(data, 1, sizeof(data) - 1, file);
	if (ferror(file) || length == sizeof(data) - 1) {
		fclose(file);
		errno = EINVAL;
		return -1;
	}
	fclose(file);
	data[length] = '\0';
	if (length && data[length - 1] == '\n')
		data[--length] = '\0';
	if (!decimal(data, 65535, &maximum) || maximum < service->levels[10]) {
		errno = EINVAL;
		return -1;
	}
	return 0;
}

static int apply_level(const struct brightness_service *service,
		       unsigned int level)
{
	char path[PATH_CAPACITY + 32], data[8];
	int fd, length, error;

	if (attribute_path(path, sizeof(path), service, "brightness") < 0)
		return -1;
	fd = open(path, O_WRONLY | O_CLOEXEC | O_TRUNC);
	if (fd < 0)
		return -1;
	length = snprintf(data, sizeof(data), "%u\n", service->levels[level]);
	if (write(fd, data, length) != length) {
		error = errno ? errno : EIO;
		close(fd);
		errno = error;
		return -1;
	}
	if (close(fd) < 0)
		return -1;
	return 0;
}

static int load_state(const char *path, unsigned int *baseline)
{
	uint8_t data[STATE_CAPACITY + 1];
	bool missing = false;
	size_t length = read_record(path, data, sizeof(data), &missing);
	CborParser parser;
	CborValue root;
	uint64_t level;

	if (!length) {
		if (!missing)
			return -1;
		*baseline = DEFAULT_LEVEL;
		return 0;
	}
	if (cbor_parser_init(data, length, 0, &parser, &root) ||
	    !cbor_value_is_unsigned_integer(&root) ||
	    cbor_value_get_uint64(&root, &level) ||
	    level > FPLINUX_BRIGHTNESS_LEVEL_MAX ||
	    cbor_value_advance_fixed(&root) ||
	    cbor_value_get_next_byte(&root) != data + length) {
		errno = EINVAL;
		return -1;
	}
	*baseline = level;
	return 0;
}

static int publish_state(const char *path, unsigned int level)
{
	char temporary[PATH_CAPACITY + 32];
	uint8_t data[STATE_CAPACITY];
	CborEncoder encoder;
	size_t length;
	ssize_t written;
	int fd, error;

	cbor_encoder_init(&encoder, data, sizeof(data), 0);
	if (cbor_encode_uint(&encoder, level)) {
		errno = EINVAL;
		return -1;
	}
	length = cbor_encoder_get_buffer_size(&encoder, data);

	if (snprintf(temporary, sizeof(temporary), "%s.tmp.XXXXXX", path) >=
	    (int)sizeof(temporary)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	fd = mkstemp(temporary);
	if (fd < 0)
		return -1;
	if (fchmod(fd, 0600) < 0)
		goto failed;
	written = write(fd, data, length);
	if (written != (ssize_t)length) {
		if (written >= 0)
			errno = EIO;
		goto failed;
	}
	if (close(fd) < 0) {
		unlink(temporary);
		return -1;
	}
	if (rename(temporary, path) < 0) {
		unlink(temporary);
		return -1;
	}
	return 0;

failed:
	error = errno;
	close(fd);
	unlink(temporary);
	errno = error;
	return -1;
}

static int make_listener(struct brightness_service *service)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	struct stat current;
	char lock_path[PATH_CAPACITY + 16];
	int fd;

	if (strlen(service->socket_path) >= sizeof(address.sun_path) ||
	    snprintf(lock_path, sizeof(lock_path), "%s.lock",
		     service->socket_path) >= (int)sizeof(lock_path)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	service->lock = open(lock_path,
			     O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (service->lock < 0 || flock(service->lock, LOCK_EX | LOCK_NB) < 0)
		return -1;
	if (fchmod(service->lock, 0600) < 0)
		return -1;
	if (lstat(service->socket_path, &current) == 0) {
		if (!S_ISSOCK(current.st_mode)) {
			errno = EEXIST;
			return -1;
		}
		if (unlink(service->socket_path) < 0)
			return -1;
	} else if (errno != ENOENT) {
		return -1;
	}
	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	strcpy(address.sun_path, service->socket_path);
	if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0 ||
	    chmod(service->socket_path, 0600) < 0 ||
	    listen(fd, CLIENT_COUNT) < 0) {
		int error = errno;

		close(fd);
		unlink(service->socket_path);
		errno = error;
		return -1;
	}
	service->listener = fd;
	return 0;
}

static int reply(int fd, int error)
{
	const struct fplinux_brightness_message response = {
		.type = error ? FPLINUX_BRIGHTNESS_ERROR :
				FPLINUX_BRIGHTNESS_OK,
		.error = error,
	};

	return fplinux_brightness_wire_send(fd, &response);
}

static void close_client(struct brightness_service *service, int index)
{
	int fd = service->clients[index];

	if (service->lease == fd) {
		service->lease = -1;
		if (apply_level(service, service->baseline) < 0)
			fprintf(stderr, "fplinux-brightnessd: restore: %s\n",
				strerror(errno));
	}
	close(fd);
	service->clients[index] = -1;
}

static void handle_client(struct brightness_service *service, int index)
{
	struct fplinux_brightness_message request;
	int fd = service->clients[index];
	int result = fplinux_brightness_wire_receive(
		fd, FPLINUX_BRIGHTNESS_REQUEST, &request);
	int error = 0;

	if (result <= 0) {
		if (result < 0 && errno == EPROTO)
			reply(fd, EINVAL);
		else if (!result || (errno != EINTR && errno != EAGAIN))
			close_client(service, index);
		return;
	}
	switch (request.type) {
	case FPLINUX_BRIGHTNESS_GET: {
		const struct fplinux_brightness_message response = {
			.type = FPLINUX_BRIGHTNESS_LEVEL,
			.level = service->baseline,
		};

		fplinux_brightness_wire_send(fd, &response);
		return;
	}
	case FPLINUX_BRIGHTNESS_SET:
		if (publish_state(service->state_path, request.level) < 0)
			error = errno;
		else {
			service->baseline = request.level;
			if (service->lease < 0 &&
			    apply_level(service, request.level) < 0)
				error = errno;
		}
		break;
	case FPLINUX_BRIGHTNESS_CLAIM:
		if (service->lease >= 0)
			error = EBUSY;
		else
			service->lease = fd;
		break;
	case FPLINUX_BRIGHTNESS_SHOW:
		if (service->lease != fd)
			error = EPERM;
		else if (apply_level(service, request.level) < 0)
			error = errno;
		break;
	case FPLINUX_BRIGHTNESS_RELEASE:
		if (service->lease != fd)
			error = EPERM;
		else if (apply_level(service, service->baseline) < 0)
			error = errno;
		else
			service->lease = -1;
		break;
	default:
		error = EINVAL;
		break;
	}
	if (reply(fd, error) < 0)
		close_client(service, index);
}

static int serve(struct brightness_service *service,
		 const sigset_t *wait_signals)
{
	struct pollfd pollfds[CLIENT_COUNT + 1];
	int indexes[CLIENT_COUNT + 1];
	int i, count, result;

	while (!stopped) {
		count = 1;
		pollfds[0] = (struct pollfd){ .fd = service->listener,
					      .events = POLLIN };
		for (i = 0; i < CLIENT_COUNT; ++i) {
			if (service->clients[i] < 0)
				continue;
			indexes[count] = i;
			pollfds[count++] =
				(struct pollfd){ .fd = service->clients[i],
						 .events = POLLIN };
		}
		result = ppoll(pollfds, count, NULL, wait_signals);
		if (result < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		for (i = 1; i < count; ++i) {
			if (pollfds[i].revents & POLLIN)
				handle_client(service, indexes[i]);
			if (service->clients[indexes[i]] >= 0 &&
			    (pollfds[i].revents &
			     (POLLERR | POLLHUP | POLLNVAL)))
				close_client(service, indexes[i]);
		}
		if (pollfds[0].revents & POLLIN) {
			int fd = accept4(service->listener, NULL, NULL,
					 SOCK_CLOEXEC | SOCK_NONBLOCK);

			if (fd < 0)
				continue;
			for (i = 0; i < CLIENT_COUNT; ++i)
				if (service->clients[i] < 0)
					break;
			if (i < CLIENT_COUNT)
				service->clients[i] = fd;
			else
				close(fd);
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	struct fplinux_cli_option options[] = {
		[OPTION_CONFIG] = { .name = "config",
				    .metavar = "FILE",
				    .help = "Read a target brightness table." },
		[OPTION_BACKLIGHT] = { .name = "backlight",
				       .metavar = "DIR",
				       .help = "Use a selected backlight directory." },
		[OPTION_SOCKET] = { .name = "socket",
				    .metavar = "PATH",
				    .help = "Listen on a selected socket." },
		[OPTION_STATE] = { .name = "state",
				   .metavar = "FILE",
				   .help = "Store the desired logical level." },
	};
	struct fplinux_cli cli = {
		.program = "fplinux-brightnessd",
		.description = "Own the display brightness and preview lease.",
		.options = options,
		.option_count = sizeof(options) / sizeof(options[0]),
	};
	struct brightness_service service = {
		.socket_path = FPLINUX_BRIGHTNESS_SOCKET,
		.state_path = "/run/fplinux-brightness.cbor",
		.listener = -1,
		.lock = -1,
		.lease = -1,
	};
	struct sigaction action = { .sa_handler = stop_signal };
	sigset_t stop_signals, previous_signals;
	bool signals_blocked = false;
	const char *config = "/etc/fplinux/brightness.cbor";
	enum fplinux_cli_result parsed;
	int i, result = 1;

	parsed = fplinux_cli_parse(&cli, argc, argv);
	if (parsed != FPLINUX_CLI_READY)
		return parsed;
	if (options[OPTION_CONFIG].count)
		config = options[OPTION_CONFIG].value;
	if (options[OPTION_SOCKET].count)
		service.socket_path = options[OPTION_SOCKET].value;
	if (options[OPTION_STATE].count)
		service.state_path = options[OPTION_STATE].value;
	for (i = 0; i < CLIENT_COUNT; ++i)
		service.clients[i] = -1;
	umask(077);
	if (load_config(&service, config, options[OPTION_BACKLIGHT].value) <
		    0 ||
	    check_maximum(&service) < 0) {
		fprintf(stderr,
			"fplinux-brightnessd: invalid or unavailable backlight: %s\n",
			strerror(errno));
		return 1;
	}
	if (load_state(service.state_path, &service.baseline) < 0) {
		fprintf(stderr, "fplinux-brightnessd: state %s: %s\n",
			service.state_path, strerror(errno));
		return 1;
	}
	if (make_listener(&service) < 0 ||
	    apply_level(&service, service.baseline) < 0 ||
	    publish_state(service.state_path, service.baseline) < 0) {
		fprintf(stderr, "fplinux-brightnessd: startup: %s\n",
			strerror(errno));
		goto done;
	}
	sigemptyset(&action.sa_mask);
	sigemptyset(&stop_signals);
	sigaddset(&stop_signals, SIGTERM);
	sigaddset(&stop_signals, SIGINT);
	if (sigaction(SIGTERM, &action, NULL) < 0 ||
	    sigaction(SIGINT, &action, NULL) < 0 ||
	    sigprocmask(SIG_BLOCK, &stop_signals, &previous_signals) < 0) {
		fprintf(stderr, "fplinux-brightnessd: signals: %s\n",
			strerror(errno));
		goto done;
	}
	signals_blocked = true;
	/* ppoll unblocks stop signals atomically with entering the wait. */
	result = serve(&service, &previous_signals);
	if (result < 0)
		fprintf(stderr, "fplinux-brightnessd: poll: %s\n",
			strerror(errno));

done:
	for (i = 0; i < CLIENT_COUNT; ++i)
		if (service.clients[i] >= 0)
			close_client(&service, i);
	if (service.listener >= 0) {
		close(service.listener);
		unlink(service.socket_path);
	}
	if (service.lock >= 0)
		close(service.lock);
	if (signals_blocked &&
	    sigprocmask(SIG_SETMASK, &previous_signals, NULL) < 0) {
		fprintf(stderr, "fplinux-brightnessd: restore signals: %s\n",
			strerror(errno));
		result = -1;
	}
	return result < 0 ? 1 : result;
}
