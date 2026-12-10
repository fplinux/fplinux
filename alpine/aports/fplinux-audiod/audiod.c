// SPDX-License-Identifier: GPL-2.0-only
/*
 * fplinux-audiod mixes the application and clock streams that the session
 * manager allows to play, opens the card on the first audible frame and releases it
 * after a while of silence, so that FM radio and root tools find it free.
 * The mixer and policy share one poll loop. Only opening the Bluetooth PCM
 * and FM scanning run on workers because they can block.
 */
#define _GNU_SOURCE

#include "audio-device.h"
#include "audio-mixer.h"
#include "audio-streams.h"
#include "fplinux-audio-control.h"
#include "fplinux-audio-protocol.h"
#include "fplinux-audio-radio.h"
#include "fplinux-audio-status.h"
#include "fplinux-cli.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <tinycbor/cbor.h>
#include <time.h>
#include <unistd.h>

#define DEVICE "default"
#define BOARD_PROFILE "/usr/share/fplinux/audiod.cbor"
/* 10 ms periods and a 30 ms buffer; sizes move in 10 ms steps. */
#define PERIOD_FRAMES 480U
#define BUFFER_FRAMES 1440U
#define FRAME_STEP 480U
#define PERIOD_FRAMES_MAX 7680U
/*
 * The card is released after this long with nothing audible, paused
 * streams included: FM radio plays only while nothing else plays.
 */
#define IDLE_MS 3000U
/* While something wants to play, a busy card is tried again this often. */
#define RETRY_MS 1000U
#define PRIORITY 5
#define FM_V4L2_UNITS_PER_100KHZ 1600U
#define FM_SEEK_SPACING_HZ 100000U
/* An underrun burst ends after a second of output without one. */
#define NEVER UINT64_MAX

enum {
	OPTION_DIR,
	OPTION_DEVICE,
	OPTION_PERIOD,
	OPTION_BUFFER,
	OPTION_RATE,
	OPTION_FIXED_SPEAKER,
	OPTION_SWITCHABLE_SPEAKER,
	OPTION_STATUS,
};

enum {
	POLL_SIGNAL,
	POLL_TIMER,
	POLL_CONTROL,
	POLL_MANAGER,
	POLL_STREAM,
	POLL_STATUS,
	POLL_RADIO_LISTEN,
	POLL_RADIO,
	POLL_RADIO_SCAN,
	POLL_CONTROLS,
	POLL_BLUETOOTH_OPEN,
	POLL_RADIO_BUSY,
	POLL_CONNECTIONS = POLL_RADIO_BUSY + FPLINUX_AUDIO_CONNECTIONS,
	POLL_DEVICE = POLL_CONNECTIONS + FPLINUX_AUDIO_CONNECTIONS,
	POLL_COUNT = POLL_DEVICE + FPLINUX_AUDIO_DEVICE_FDS,
};

struct options {
	const char *directory;
	unsigned int period;
	unsigned int buffer;
	unsigned int rate;
};

struct bluetooth_open {
	struct fplinux_audio_device device;
	char address[FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES];
	pthread_t thread;
	int event;
	int result;
	bool running;
};

struct radio_scan {
	pthread_t thread;
	int event;
	int result;
	bool running;
	atomic_bool cancel;
	struct fplinux_audio_radio request;
	struct fplinux_audio_radio reply;
};

struct audio_service {
	char control_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	char stream_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	char status_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	char radio_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	int signals;
	int timer;
	int control;
	int manager;
	int stream;
	int status;
	int radio_listen;
	int radio;
	int radio_busy[FPLINUX_AUDIO_CONNECTIONS];
	bool radio_requested;
	bool radio_announced;
	uid_t radio_uid;
	bool radio_uid_valid;
	struct radio_scan radio_scan;
	uint64_t timer_ms;
	struct fplinux_audio_device device;
	struct bluetooth_open bluetooth_open;
	char bluetooth_address[FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES];
	char bluetooth_requested[FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES];
	bool bluetooth_pcm;
	bool bluetooth_lost;
	struct fplinux_audio_streams streams;
	uint64_t clipped_samples;
	int device_error;
	int32_t *mix;
	int16_t *output;
	/* Frames at the end of output not yet written to the card. */
	uint32_t pending;
	uint64_t audible_ms;
	uint64_t retry_ms;
	uint64_t clean;
	bool underrun;
};

static void close_device(struct audio_service *service);

static uint64_t now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static int show_status(const char *directory)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	struct pollfd ready;
	struct fplinux_audio_status state;
	uint64_t deadline = now_ms() + 500;
	int fd, result, error;

	snprintf(address.sun_path, sizeof(address.sun_path), "%s%s", directory,
		 strrchr(FPLINUX_AUDIO_STATUS_SOCKET, '/'));
	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0)
		goto fail;
	if (connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0)
		goto close_failed;
	ready = (struct pollfd){ .fd = fd, .events = POLLIN };
	for (;;) {
		uint64_t now = now_ms();

		if (now >= deadline) {
			errno = ETIMEDOUT;
			goto close_failed;
		}
		result = poll(&ready, 1, (int)(deadline - now));
		if (result < 0 && errno == EINTR)
			continue;
		if (result <= 0) {
			if (!result)
				errno = ETIMEDOUT;
			goto close_failed;
		}
		break;
	}
	if (fplinux_audio_status_receive(fd, &state) < 0)
		goto close_failed;
	close(fd);
	if (printf("STATE media=%u alarm=%u rate=%" PRIu32
		   " output=%u applied=%u speaker=%d headphones=%d jack=%d"
		   " plugged=%d fm=%d fm_active=%d clock=%d foreground=%d"
		   " pcm=%d clipped=%" PRIu64 " error=%d\n",
		   state.media_volume, state.alarm_volume, state.rate,
		   (unsigned int)state.route, (unsigned int)state.applied_route,
		   state.speaker, state.headphones, state.jack, state.plugged,
		   state.fm, state.fm_active, state.clock, state.foreground,
		   state.pcm, state.clipped, state.error) < 0)
		goto fail;
	return 0;

close_failed:
	error = errno;
	close(fd);
	errno = error;
fail:
	fprintf(stderr, "fplinux-audiod: status: %s\n", strerror(errno));
	return 1;
}

static const char *parse_option(size_t option, const char *value, void *data)
{
	struct options *options = data;

	if (option == OPTION_DIR && strlen(value) > 64)
		return "--dir must be at most 64 bytes";
	if (option == OPTION_PERIOD &&
	    (!fplinux_cli_unsigned(value, FRAME_STEP, PERIOD_FRAMES_MAX,
				   &options->period) ||
	     options->period % FRAME_STEP))
		return "--period-frames must be a multiple of 480 up to 7680";
	if (option == OPTION_BUFFER &&
	    (!fplinux_cli_unsigned(value, 2 * FRAME_STEP, UINT_MAX,
				   &options->buffer) ||
	     options->buffer % FRAME_STEP))
		return "--buffer-frames must be a multiple of 480";
	if (option == OPTION_RATE &&
	    (!fplinux_cli_unsigned(value, 44100, FPLINUX_AUDIO_MIXER_RATE,
				   &options->rate) ||
	     (options->rate != 44100 &&
	      options->rate != FPLINUX_AUDIO_MIXER_RATE)))
		return "--rate must be 44100 or 48000";
	return NULL;
}

static bool read_board_profile(unsigned int *rate, bool *fixed_speaker)
{
	/* Two fields: a one-byte array header, uint16 rate and boolean. */
	uint8_t packet[6];
	CborParser parser;
	CborValue root, field;
	size_t length, count;
	uint64_t board_rate;
	bool board_fixed_speaker;
	FILE *file = fopen(BOARD_PROFILE, "re");
	bool complete;

	if (!file)
		return errno == ENOENT;
	length = fread(packet, 1, sizeof(packet), file);
	complete = feof(file) && !ferror(file);
	if (fclose(file))
		return false;
	if (!complete ||
	    cbor_parser_init(packet, length, 0, &parser, &root) !=
		    CborNoError ||
	    !cbor_value_is_array(&root) ||
	    cbor_value_get_array_length(&root, &count) != CborNoError ||
	    count != 2 ||
	    cbor_value_enter_container(&root, &field) != CborNoError ||
	    !cbor_value_is_unsigned_integer(&field) ||
	    cbor_value_get_uint64(&field, &board_rate) != CborNoError ||
	    (board_rate != 44100 && board_rate != FPLINUX_AUDIO_MIXER_RATE) ||
	    cbor_value_advance_fixed(&field) != CborNoError ||
	    !cbor_value_is_boolean(&field) ||
	    cbor_value_get_boolean(&field, &board_fixed_speaker) !=
		    CborNoError ||
	    cbor_value_advance_fixed(&field) != CborNoError ||
	    !cbor_value_at_end(&field) ||
	    cbor_value_leave_container(&root, &field) != CborNoError ||
	    cbor_value_get_next_byte(&root) != packet + length) {
		errno = EINVAL;
		return false;
	}
	*rate = (unsigned int)board_rate;
	*fixed_speaker = board_fixed_speaker;
	return true;
}

static int listen_at(const char *path, mode_t mode)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	struct stat current;
	int fd, error;

	if (lstat(path, &current) == 0) {
		if (!S_ISSOCK(current.st_mode)) {
			errno = EEXIST;
			return -1;
		}
		if (unlink(path) < 0)
			return -1;
	} else if (errno != ENOENT) {
		return -1;
	}
	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0)
		return -1;
	strcpy(address.sun_path, path);
	if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0 ||
	    chmod(path, mode) < 0 ||
	    listen(fd, FPLINUX_AUDIO_CONNECTIONS) < 0) {
		error = errno;
		close(fd);
		errno = error;
		return -1;
	}
	return fd;
}

static bool peer(int fd, struct ucred *credentials)
{
	socklen_t length = sizeof(*credentials);

	return !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, credentials, &length) &&
	       length == sizeof(*credentials);
}

static void forget_bluetooth(struct audio_service *service)
{
	if (!service->bluetooth_address[0])
		return;
	fplinux_audio_streams_private_output_lost(&service->streams);
	if (service->bluetooth_pcm)
		close_device(service);
	fplinux_audio_streams_bluetooth(&service->streams, false);
	service->bluetooth_address[0] = '\0';
}

static void drop_manager(struct audio_service *service)
{
	close(service->manager);
	service->manager = -1;
	service->bluetooth_requested[0] = '\0';
	forget_bluetooth(service);
	fplinux_audio_streams_manager(&service->streams, false, 0);
	if (service->device.pcm)
		close_device(service);
	printf("fplinux-audiod: manager disconnected; streams paused\n");
}

static bool headphone_jack(struct audio_service *service)
{
	const struct fplinux_audio_control state = {
		.type = FPLINUX_AUDIO_HEADPHONE_JACK,
		.headphones_plugged = service->device.jack_present,
	};

	return fplinux_audio_control_send(service->manager, &state) == 0;
}

/* A second peer cannot replace the trusted manager. */
static void accept_manager(struct audio_service *service, uint64_t now)
{
	struct ucred credentials;
	int fd;

	while ((fd = accept4(service->control, NULL, NULL,
			     SOCK_CLOEXEC | SOCK_NONBLOCK)) >= 0) {
		if (!peer(fd, &credentials) || credentials.uid != geteuid()) {
			close(fd);
			continue;
		}
		if (service->manager >= 0) {
			close(fd);
			continue;
		}
		service->manager = fd;
		if (!headphone_jack(service)) {
			drop_manager(service);
			continue;
		}
		fplinux_audio_streams_manager(&service->streams, true, now);
		printf("fplinux-audiod: manager connected\n");
	}
}

static bool output_result(struct audio_service *service,
			  enum fplinux_audio_route route, int error)
{
	struct fplinux_audio_control result = {
		.type = FPLINUX_AUDIO_OUTPUT_APPLIED, .route = route
	};

	service->device_error = error;
	if (error < 0) {
		result.type = FPLINUX_AUDIO_OUTPUT_ERROR;
		result.error = -error;
	}
	return fplinux_audio_control_send(service->manager, &result) == 0;
}

static bool apply_control(struct audio_service *service,
			  struct fplinux_audio_control *command)
{
	int error;

	switch (command->type) {
	case FPLINUX_AUDIO_SET_VOLUME:
		if (command->volume.class == FPLINUX_AUDIO_MEDIA &&
		    service->device.fm_enabled) {
			error = fplinux_audio_device_fm(&service->device, true,
							command->volume.level);
			if (error < 0) {
				service->device_error = error;
				return false;
			}
		}
		fplinux_audio_streams_volume(&service->streams,
					     command->volume.class,
					     command->volume.level);
		command->type = FPLINUX_AUDIO_VOLUME_APPLIED;
		break;
	case FPLINUX_AUDIO_SET_OUTPUT:
		if (service->bluetooth_requested[0]) {
			service->bluetooth_requested[0] = '\0';
			if (!output_result(service,
					   FPLINUX_AUDIO_ROUTE_BLUETOOTH,
					   -ECANCELED))
				return false;
		}
		error = fplinux_audio_device_route(&service->device,
						   command->route);
		if (!error) {
			forget_bluetooth(service);
			service->bluetooth_lost = false;
		}
		return output_result(service, command->route, error);
	case FPLINUX_AUDIO_SET_BLUETOOTH:
		if (service->bluetooth_requested[0])
			return output_result(
				service, FPLINUX_AUDIO_ROUTE_BLUETOOTH, -EBUSY);
		if (!strcasecmp(service->bluetooth_address,
				command->bluetooth_address))
			return output_result(service,
					     FPLINUX_AUDIO_ROUTE_BLUETOOTH, 0);
		if (service->radio_requested)
			return output_result(
				service, FPLINUX_AUDIO_ROUTE_BLUETOOTH, -EBUSY);
		memcpy(service->bluetooth_requested, command->bluetooth_address,
		       sizeof(service->bluetooth_requested));
		return true;
	default:
		fplinux_audio_streams_command(&service->streams, command);
		return true;
	}
	return fplinux_audio_control_send(service->manager, command) == 0;
}

static void read_manager(struct audio_service *service)
{
	for (;;) {
		struct fplinux_audio_control command;
		int result = fplinux_audio_control_receive(
			service->manager, FPLINUX_AUDIO_TO_SERVICE, &command);

		if (result < 0 && (errno == EAGAIN || errno == EINTR))
			return;
		if (result < 0 && errno == EPROTO) {
			fprintf(stderr,
				"fplinux-audiod: ignoring a malformed control command\n");
			continue;
		}
		if (result <= 0 || !apply_control(service, &command)) {
			drop_manager(service);
			return;
		}
	}
}

static enum fplinux_audio_activity
process_activity(const struct audio_service *service,
		 const struct fplinux_audio_process *process)
{
	enum fplinux_audio_activity activity = FPLINUX_AUDIO_ACTIVITY_NONE;

	for (unsigned int i = 0; i < FPLINUX_AUDIO_APP_STREAMS; ++i) {
		const struct fplinux_audio_stream *stream =
			&service->streams.streams[i];
		const struct fplinux_audio_connection *connection;
		enum fplinux_audio_activity current;

		if (!stream->ring)
			continue;
		connection = &service->streams.connections[stream->connection];
		if (connection->pid != process->pid ||
		    connection->uid != process->uid || connection->clock)
			continue;
		if (stream->user_paused)
			current = FPLINUX_AUDIO_ACTIVITY_PAUSED;
		else if (atomic_load(&stream->ring->write) ==
			 stream->mixer.heard)
			continue;
		else if (stream->route_paused ||
			 service->streams.private_unavailable ||
			 stream->state == FPLINUX_AUDIO_RING_UNAVAILABLE)
			current = FPLINUX_AUDIO_ACTIVITY_UNAVAILABLE;
		else if (stream->mixer.paused)
			current = FPLINUX_AUDIO_ACTIVITY_HELD;
		else if (service->streams.output == FPLINUX_AUDIO_OUTPUT_OPEN)
			current = FPLINUX_AUDIO_ACTIVITY_PLAYING;
		else
			continue;
		if (current > activity)
			activity = current;
	}
	return activity;
}

static void announce_activity(struct audio_service *service)
{
	if (service->manager < 0 || !service->streams.manager_ready)
		return;
	for (unsigned int i = 0; i < FPLINUX_AUDIO_PROCESSES; ++i) {
		struct fplinux_audio_process *process =
			&service->streams.processes[i];
		struct fplinux_audio_control message = {
			.type = FPLINUX_AUDIO_CONTROL_ACTIVITY,
			.activity = {
				.pid = process->pid,
				.uid = process->uid,
			},
		};

		if (!process->pid || process->clock)
			continue;
		message.activity.state = process_activity(service, process);
		if (process->activity_known &&
		    process->activity == message.activity.state)
			continue;
		if (fplinux_audio_control_send(service->manager, &message) <
		    0) {
			drop_manager(service);
			return;
		}
		process->activity = message.activity.state;
		process->activity_known = true;
	}
}

static void accept_streams(struct audio_service *service, uint64_t now)
{
	struct ucred credentials;
	int fd;

	while ((fd = accept4(service->stream, NULL, NULL,
			     SOCK_CLOEXEC | SOCK_NONBLOCK)) >= 0)
		if (!peer(fd, &credentials) ||
		    !fplinux_audio_streams_accept(&service->streams, fd,
						  credentials.pid,
						  credentials.uid, now))
			close(fd);
}

static void diagnostic(struct audio_service *service)
{
	const struct fplinux_audio_device *device = &service->device;
	const struct fplinux_audio_status state = {
		.media_volume = service->streams.media_volume,
		.alarm_volume = service->streams.alarm_volume,
		.rate = device->rate,
		.route = service->bluetooth_address[0] ?
				 FPLINUX_AUDIO_ROUTE_BLUETOOTH :
				 device->route,
		.applied_route = service->bluetooth_address[0] &&
						 !device->alarm_active ?
					 FPLINUX_AUDIO_ROUTE_BLUETOOTH :
					 device->applied_route,
		.speaker = device->speaker_id != 0 || device->fixed_speaker,
		.headphones = device->headphone_id != 0,
		.jack = device->jack_id != 0,
		.plugged = device->jack_present,
		.fm = fplinux_audio_device_fm_available(device),
		.fm_active = device->fm_enabled,
		.clock = service->streams.clock_active,
		.foreground = service->streams.foreground_active,
		.pcm = device->pcm != NULL,
		.clipped = service->clipped_samples,
		.error = service->device_error < 0 ? -service->device_error : 0,
	};
	int fd;

	while ((fd = accept4(service->status, NULL, NULL,
			     SOCK_CLOEXEC | SOCK_NONBLOCK)) >= 0) {
		/* This endpoint never reads commands and never changes policy. */
		fplinux_audio_status_send(fd, &state);
		close(fd);
	}
}

static void drop_radio(struct audio_service *service)
{
	int error;

	if (service->radio >= 0)
		close(service->radio);
	service->radio = -1;
	service->radio_requested = false;
	service->radio_announced = false;
	if (service->radio_scan.running)
		atomic_store(&service->radio_scan.cancel, true);
	service->streams.fm_active = false;
	error = fplinux_audio_device_radio_close(&service->device);
	if (error < 0)
		service->device_error = error;
}

static int scan_frequency(int fd, unsigned int frequency)
{
	struct v4l2_frequency tune = {
		.type = V4L2_TUNER_RADIO,
		.frequency = frequency * FM_V4L2_UNITS_PER_100KHZ,
	};

	return ioctl(fd, VIDIOC_S_FREQUENCY, &tune) < 0 ? -errno : 0;
}

static int seek_radio(struct radio_scan *job, int fd,
		      struct v4l2_hw_freq_seek *seek)
{
	unsigned int seed = job->request.seek.frequency;
	bool upward = job->request.seek.upward;

	seek->seek_upward = upward;
	for (unsigned int pass = 0; pass < 2; ++pass) {
		struct v4l2_frequency frequency = { .type = V4L2_TUNER_RADIO };
		unsigned int start, channel;
		int result;

		if (!pass &&
		    ((upward && seed == FPLINUX_AUDIO_FM_HIGH_100KHZ) ||
		     (!upward && seed == FPLINUX_AUDIO_FM_LOW_100KHZ)))
			continue;
		start = pass ? (upward ? FPLINUX_AUDIO_FM_LOW_100KHZ :
					 FPLINUX_AUDIO_FM_HIGH_100KHZ) :
			       (upward ? seed + 1U : seed - 1U);
		if (atomic_load(&job->cancel))
			return -ECANCELED;
		result = scan_frequency(fd, start);
		if (result < 0)
			return result;
		if (atomic_load(&job->cancel))
			return -ECANCELED;
		if (ioctl(fd, VIDIOC_S_HW_FREQ_SEEK, seek) < 0) {
			if (errno == ENODATA || errno == ENOENT)
				continue;
			return -errno;
		}
		if (atomic_load(&job->cancel))
			return -ECANCELED;
		if (ioctl(fd, VIDIOC_G_FREQUENCY, &frequency) < 0)
			return -errno;
		if (atomic_load(&job->cancel))
			return -ECANCELED;
		if (frequency.frequency < seek->rangelow ||
		    frequency.frequency > seek->rangehigh ||
		    frequency.frequency % FM_V4L2_UNITS_PER_100KHZ)
			return -EPROTO;
		channel = frequency.frequency / FM_V4L2_UNITS_PER_100KHZ;
		if ((upward && channel < start) || (!upward && channel > start))
			return -EPROTO;
		if (pass && ((upward && channel >= seed) ||
			     (!upward && channel <= seed)))
			return -ENODATA;
		job->reply.frequency = channel;
		return 0;
	}
	return atomic_load(&job->cancel) ? -ECANCELED : -ENODATA;
}

static int scan_radio(struct radio_scan *job)
{
	struct v4l2_capability capability = { 0 };
	struct v4l2_tuner tuner = { .index = 0 };
	struct v4l2_hw_freq_seek seek = {
		.type = V4L2_TUNER_RADIO,
		.seek_upward = 1,
		.spacing = FM_SEEK_SPACING_HZ,
		.rangelow =
			FPLINUX_AUDIO_FM_LOW_100KHZ * FM_V4L2_UNITS_PER_100KHZ,
		.rangehigh =
			FPLINUX_AUDIO_FM_HIGH_100KHZ * FM_V4L2_UNITS_PER_100KHZ,
	};
	unsigned int capabilities;
	int fd, result = 0;

	if (atomic_load(&job->cancel))
		return -ECANCELED;
	fd = open("/dev/radio0", O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	if (atomic_load(&job->cancel)) {
		result = -ECANCELED;
		goto done;
	}
	if (ioctl(fd, VIDIOC_QUERYCAP, &capability) < 0) {
		result = -errno;
		goto done;
	}
	if (atomic_load(&job->cancel)) {
		result = -ECANCELED;
		goto done;
	}
	if (ioctl(fd, VIDIOC_G_TUNER, &tuner) < 0) {
		result = -errno;
		goto done;
	}
	capabilities = capability.capabilities & V4L2_CAP_DEVICE_CAPS ?
			       capability.device_caps :
			       capability.capabilities;
	if (!(capabilities & V4L2_CAP_RADIO) ||
	    !(capabilities & V4L2_CAP_HW_FREQ_SEEK) ||
	    tuner.type != V4L2_TUNER_RADIO ||
	    !(tuner.capability & V4L2_TUNER_CAP_LOW) ||
	    !(tuner.capability & V4L2_TUNER_CAP_HWSEEK_BOUNDED)) {
		result = -ENOTSUP;
		goto done;
	}
	if (atomic_load(&job->cancel)) {
		result = -ECANCELED;
		goto done;
	}
	if (job->request.type == FPLINUX_AUDIO_RADIO_SEEK) {
		result = seek_radio(job, fd, &seek);
		goto done;
	}
	result = scan_frequency(fd, FPLINUX_AUDIO_FM_LOW_100KHZ);
	while (!result &&
	       job->reply.scanned.count < FPLINUX_AUDIO_FM_CHANNEL_COUNT) {
		struct v4l2_frequency frequency = { .type = V4L2_TUNER_RADIO };
		unsigned int channel, i;

		if (atomic_load(&job->cancel)) {
			result = -ECANCELED;
			break;
		}
		if (ioctl(fd, VIDIOC_S_HW_FREQ_SEEK, &seek) < 0) {
			result = errno == ENODATA || errno == ENOENT ? 0 :
								       -errno;
			break;
		}
		if (atomic_load(&job->cancel)) {
			result = -ECANCELED;
			break;
		}
		if (ioctl(fd, VIDIOC_G_FREQUENCY, &frequency) < 0) {
			result = -errno;
			break;
		}
		if (atomic_load(&job->cancel)) {
			result = -ECANCELED;
			break;
		}
		if (frequency.frequency < seek.rangelow ||
		    frequency.frequency > seek.rangehigh ||
		    frequency.frequency % FM_V4L2_UNITS_PER_100KHZ) {
			result = -EPROTO;
			break;
		}
		channel = frequency.frequency / FM_V4L2_UNITS_PER_100KHZ;
		for (i = 0; i < job->reply.scanned.count; ++i)
			if (job->reply.scanned.frequencies[i] == channel)
				break;
		if (i < job->reply.scanned.count)
			break;
		job->reply.scanned.frequencies[job->reply.scanned.count++] =
			channel;
		if (frequency.frequency == seek.rangehigh)
			break;
		if (atomic_load(&job->cancel)) {
			result = -ECANCELED;
			break;
		}
		/* The receiver includes the supplied frequency in each seek. */
		result = scan_frequency(fd, channel + 1U);
	}
done:
	close(fd);
	return result;
}

static void *run_radio_scan(void *data)
{
	struct radio_scan *job = data;
	struct sched_param parameter = { 0 };
	int notified;

	pthread_setschedparam(pthread_self(), SCHED_OTHER, &parameter);
	job->result = scan_radio(job);
	do {
		notified = eventfd_write(job->event, 1);
	} while (notified < 0 && errno == EINTR);
	return NULL;
}

static int start_radio_scan(struct audio_service *service,
			    const struct fplinux_audio_radio *request)
{
	struct radio_scan *job = &service->radio_scan;
	int error;

	job->request = *request;
	job->reply = (struct fplinux_audio_radio){
		.type = request->type == FPLINUX_AUDIO_RADIO_SCAN ?
				FPLINUX_AUDIO_RADIO_SCANNED :
				FPLINUX_AUDIO_RADIO_FOUND,
	};
	atomic_store(&job->cancel, false);
	error = pthread_create(&job->thread, NULL, run_radio_scan, job);
	job->running = error == 0;
	return -error;
}

static void finish_radio_scan(struct audio_service *service)
{
	struct radio_scan *job = &service->radio_scan;
	eventfd_t ready;

	if (eventfd_read(job->event, &ready) < 0)
		return;
	pthread_join(job->thread, NULL);
	job->running = false;
	if (service->radio < 0)
		return;
	if (atomic_load(&job->cancel))
		job->result = -ECANCELED;
	if (job->request.type == FPLINUX_AUDIO_RADIO_SCAN)
		job->reply.scanned.error = -job->result;
	else if (job->result < 0)
		job->reply = (struct fplinux_audio_radio){
			.type = FPLINUX_AUDIO_RADIO_ERROR,
			.error = -job->result,
		};
	fplinux_audio_radio_send(service->radio, &job->reply);
	drop_radio(service);
}

static void radio_ready(struct audio_service *service)
{
	const struct fplinux_audio_radio message = {
		.type = FPLINUX_AUDIO_RADIO_READY,
	};

	service->radio_announced = true;
	if (fplinux_audio_radio_send(service->radio, &message) < 0)
		drop_radio(service);
}

static void radio_error(struct audio_service *service, int error)
{
	const struct fplinux_audio_radio message = {
		.type = FPLINUX_AUDIO_RADIO_ERROR,
		.error = -error,
	};

	fplinux_audio_radio_send(service->radio, &message);
	drop_radio(service);
}

static void accept_radio(struct audio_service *service)
{
	struct ucred credentials;
	int fd;

	while ((fd = accept4(service->radio_listen, NULL, NULL,
			     SOCK_CLOEXEC | SOCK_NONBLOCK)) >= 0) {
		if (!peer(fd, &credentials) ||
		    (credentials.uid != 0 &&
		     (!service->radio_uid_valid ||
		      credentials.uid != service->radio_uid))) {
			close(fd);
			continue;
		}
		if (service->radio >= 0 || service->radio_scan.running) {
			unsigned int i;

			for (i = 0; i < FPLINUX_AUDIO_CONNECTIONS; ++i) {
				if (service->radio_busy[i] < 0) {
					service->radio_busy[i] = fd;
					break;
				}
			}
			if (i == FPLINUX_AUDIO_CONNECTIONS)
				close(fd);
			continue;
		}
		service->radio = fd;
	}
}

static bool private_output_missing(const struct audio_service *service)
{
	bool headphones =
		service->device.route == FPLINUX_AUDIO_ROUTE_HEADPHONES ||
		(service->device.route == FPLINUX_AUDIO_ROUTE_AUTO &&
		 !service->device.speaker_id && !service->device.fixed_speaker);

	return headphones && service->device.jack_id &&
	       !service->device.jack_present;
}

static void read_radio(struct audio_service *service)
{
	struct fplinux_audio_radio command;
	int result = fplinux_audio_radio_receive(
		service->radio, FPLINUX_AUDIO_RADIO_REQUEST, &command);
	int error;

	if (result < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (result <= 0) {
		drop_radio(service);
		return;
	}
	if (service->radio_scan.running) {
		if (command.type == FPLINUX_AUDIO_RADIO_CANCEL)
			atomic_store(&service->radio_scan.cancel, true);
		else
			drop_radio(service);
		return;
	}
	if (service->radio_requested && !service->radio_announced) {
		drop_radio(service);
		return;
	}
	if (command.type == FPLINUX_AUDIO_RADIO_SCAN ||
	    command.type == FPLINUX_AUDIO_RADIO_SEEK) {
		service->radio_requested = false;
		service->radio_announced = false;
		service->streams.fm_active = false;
		error = fplinux_audio_device_radio_close(&service->device);
		if (error >= 0)
			error = start_radio_scan(service, &command);
		if (error < 0)
			radio_error(service, error);
		return;
	}
	if (command.type != FPLINUX_AUDIO_RADIO_PLAY) {
		drop_radio(service);
		return;
	}
	if (service->bluetooth_address[0] || service->bluetooth_requested[0] ||
	    service->bluetooth_lost)
		error = -EBUSY;
	else if (private_output_missing(service))
		error = -ENODEV;
	else
		error = fplinux_audio_device_tune(&service->device,
						  command.frequency);
	if (error < 0) {
		radio_error(service, error);
		return;
	}
	service->radio_requested = true;
	service->radio_announced = false;
}

static void close_device(struct audio_service *service)
{
	fplinux_audio_device_close(&service->device);
	service->bluetooth_pcm = false;
	/* What the card held and what was not written yet is dropped. */
	service->device.written = service->streams.mixed;
	service->pending = 0;
	fplinux_audio_streams_clear_output(&service->streams);
	fplinux_audio_streams_publish(&service->streams,
				      service->device.written);
	service->streams.output = FPLINUX_AUDIO_OUTPUT_CLOSED;
}

static void bluetooth_lost(struct audio_service *service, int error)
{
	const struct fplinux_audio_control message = {
		.type = FPLINUX_AUDIO_BLUETOOTH_LOST,
	};

	fprintf(stderr, "fplinux-audiod: Bluetooth output lost: %s\n",
		fplinux_audio_device_error(error));
	service->device_error = error;
	service->bluetooth_lost = true;
	forget_bluetooth(service);
	if (service->manager >= 0 &&
	    fplinux_audio_control_send(service->manager, &message) < 0)
		drop_manager(service);
}

static void *open_bluetooth_pcm(void *data)
{
	struct bluetooth_open *job = data;
	struct sched_param parameter = { 0 };
	char name[sizeof(
		"bluealsa:DEV=00:00:00:00:00:00,PROFILE=a2dp,CODEC=SBC")];
	int notified;

	pthread_setschedparam(pthread_self(), SCHED_OTHER, &parameter);
	snprintf(name, sizeof(name), "bluealsa:DEV=%s,PROFILE=a2dp,CODEC=SBC",
		 job->address);
	job->result = fplinux_audio_device_open_pcm(&job->device, name);
	do {
		notified = eventfd_write(job->event, 1);
	} while (notified < 0 && errno == EINTR);
	return NULL;
}

static int start_bluetooth_open(struct audio_service *service,
				const char *address)
{
	struct bluetooth_open *job = &service->bluetooth_open;
	int error;

	memcpy(job->address, address, sizeof(job->address));
	job->device = (struct fplinux_audio_device){
		.period = service->device.period,
		.buffer = service->device.buffer,
		.rate = service->device.rate,
	};
	error = pthread_create(&job->thread, NULL, open_bluetooth_pcm, job);
	job->running = error == 0;
	return -error;
}

static void activate_bluetooth(struct audio_service *service, uint64_t now)
{
	struct fplinux_audio_device *pcm = &service->bluetooth_open.device;

	service->bluetooth_pcm = true;
	service->device.pcm = pcm->pcm;
	service->device.fd_count = pcm->fd_count;
	memcpy(service->device.fds, pcm->fds, sizeof(pcm->fds));
	pcm->pcm = NULL;
	service->streams.output = FPLINUX_AUDIO_OUTPUT_OPEN;
	service->audible_ms = now;
	service->underrun = false;
}

/* The prepared candidate never becomes audible before current policy applies. */
static bool finish_bluetooth_open(struct audio_service *service, uint64_t now)
{
	struct bluetooth_open *job = &service->bluetooth_open;
	eventfd_t ready;
	bool requested, selected, activated = false;
	int error;

	if (eventfd_read(job->event, &ready) < 0)
		return false;
	pthread_join(job->thread, NULL);
	job->running = false;
	requested = !strcasecmp(job->address, service->bluetooth_requested);
	selected = !strcasecmp(job->address, service->bluetooth_address);
	error = job->result;
	if (requested) {
		if (!error &&
		    !fplinux_audio_streams_bluetooth(&service->streams, true))
			error = -ENOMEM;
		service->bluetooth_requested[0] = '\0';
		if (!error) {
			if (service->bluetooth_address[0] && !selected)
				fplinux_audio_streams_private_output_lost(
					&service->streams);
			memcpy(service->bluetooth_address, job->address,
			       sizeof(service->bluetooth_address));
			service->bluetooth_lost = false;
			service->streams.private_unavailable = false;
			selected = true;
		}
	} else if (selected && error < 0) {
		bluetooth_lost(service, error);
	}
	if (selected && !error) {
		fplinux_audio_streams_refresh(&service->streams);
		if (!service->streams.clock_active) {
			if (service->device.pcm)
				close_device(service);
			service->streams.output = FPLINUX_AUDIO_OUTPUT_CLOSED;
			if (fplinux_audio_streams_refresh(&service->streams)) {
				activate_bluetooth(service, now);
				activated = true;
			}
		}
	}
	if (job->device.pcm)
		fplinux_audio_device_close(&job->device);
	if (requested &&
	    !output_result(service, FPLINUX_AUDIO_ROUTE_BLUETOOTH, error)) {
		drop_manager(service);
		return false;
	}
	return activated;
}
static void make_unavailable(struct audio_service *service, uint64_t now)
{
	service->streams.output = FPLINUX_AUDIO_OUTPUT_UNAVAILABLE;
	service->retry_ms = now + RETRY_MS;
}

/* Prepares the card after an underrun; false when it failed and closed. */
static bool recover(struct audio_service *service, long error, uint64_t now)
{
	if (error == -EPIPE || error == -ESTRPIPE) {
		if (!service->underrun)
			fprintf(stderr,
				"fplinux-audiod: card %s underrun; prepared again\n",
				service->device.name);
		service->underrun = true;
		service->clean = 0;
		error = fplinux_audio_device_recover(&service->device);
		if (!error)
			return true;
	}
	if (service->bluetooth_pcm) {
		bluetooth_lost(service, (int)error);
		return false;
	}
	fprintf(stderr, "fplinux-audiod: card %s failed: %s; streams wait\n",
		service->device.name, fplinux_audio_device_error((int)error));
	close_device(service);
	make_unavailable(service, now);
	return false;
}

/* Mixes and writes whole periods while the card has room for them. */
static void fill(struct audio_service *service, uint64_t now)
{
	struct fplinux_audio_device *device = &service->device;
	uint64_t played;
	long result, delay;

	for (;;) {
		if (service->pending) {
			result = fplinux_audio_device_write(
				device,
				service->output +
					2 * (device->period - service->pending),
				service->pending);
			if (result == -EAGAIN)
				break;
			if (result < 0) {
				if (!recover(service, result, now))
					return;
				break;
			}
			service->pending -= (uint32_t)result;
			service->clean += (uint64_t)result;
			if (service->clean >= device->rate)
				service->underrun = false;
			if (service->pending)
				break;
		}
		result = fplinux_audio_device_avail(device);
		if (result < 0) {
			if (!recover(service, result, now))
				return;
			break;
		}
		if (result < (long)device->period)
			break;
		if (fplinux_audio_streams_mix(&service->streams, service->mix,
					      device->period))
			service->audible_ms = now;
		for (uint32_t i = 0; i < device->period * 2; ++i)
			if (service->mix[i] > 32767 || service->mix[i] < -32768)
				++service->clipped_samples;
		fplinux_audio_mixer_output(service->mix, service->output,
					   device->period);
		service->pending = device->period;
	}
	delay = fplinux_audio_device_delay(device);
	if (delay < 0 && service->bluetooth_pcm) {
		recover(service, delay, now);
		return;
	}
	if (delay < 0)
		delay = 0;
	if (service->bluetooth_pcm) {
		/* Leave a mark before the reported position, even with a pending period. */
		long maximum =
			(FPLINUX_AUDIO_BLUETOOTH_HISTORY - 2) * device->period;

		if (delay > maximum)
			delay = maximum;
	}
	played = (uint64_t)delay > device->written ?
			 0 :
			 device->written - (uint64_t)delay;
	fplinux_audio_streams_publish(&service->streams, played);
}

static void open_device(struct audio_service *service, uint64_t now)
{
	int result = fplinux_audio_device_open(&service->device);

	if (result < 0) {
		if (service->streams.output != FPLINUX_AUDIO_OUTPUT_UNAVAILABLE)
			printf("fplinux-audiod: card %s unavailable: %s; streams wait\n",
			       service->device.name,
			       fplinux_audio_device_error(result));
		make_unavailable(service, now);
		return;
	}
	printf("fplinux-audiod: card %s open\n", service->device.name);
	service->streams.output = FPLINUX_AUDIO_OUTPUT_OPEN;
	service->audible_ms = now;
	service->underrun = false;
}

static uint64_t idle_deadline(const struct audio_service *service)
{
	if (service->streams.output != FPLINUX_AUDIO_OUTPUT_OPEN ||
	    (service->bluetooth_pcm &&
	     fplinux_audio_streams_output_pending(&service->streams)))
		return NEVER;
	return service->audible_ms + IDLE_MS;
}

/*
 * The policy first, so that eligibility changes precede the next period;
 * then the card: write, release after silence, open for audible frames.
 * Returns whether a stream waits for the card.
 */
static bool advance(struct audio_service *service, uint64_t now,
		    bool card_ready)
{
	enum fplinux_audio_output *output = &service->streams.output;
	bool bluetooth = service->bluetooth_address[0] != '\0';
	bool physical_missing = private_output_missing(service);
	bool wanted, play_bluetooth;
	int error;

	if (service->bluetooth_requested[0] &&
	    !service->bluetooth_open.running) {
		error = start_bluetooth_open(service,
					     service->bluetooth_requested);
		if (error < 0) {
			service->bluetooth_requested[0] = '\0';
			if (!output_result(service,
					   FPLINUX_AUDIO_ROUTE_BLUETOOTH,
					   error))
				drop_manager(service);
		}
	}
	service->streams.private_unavailable = service->bluetooth_lost ||
					       (!bluetooth && physical_missing);
	if (service->streams.private_unavailable && service->radio_requested)
		drop_radio(service);
	fplinux_audio_streams_refresh(&service->streams);
	play_bluetooth = bluetooth && !service->streams.clock_active;
	if (service->device.pcm && (service->bluetooth_pcm != play_bluetooth ||
				    (!play_bluetooth && physical_missing &&
				     !service->device.alarm_active)))
		close_device(service);
	error = fplinux_audio_device_alarm(&service->device,
					   service->streams.clock_active);
	if (error < 0) {
		service->device_error = error;
		if (service->device.pcm)
			close_device(service);
		make_unavailable(service, now);
		return fplinux_audio_streams_refresh(&service->streams);
	}
	if (service->radio_requested) {
		bool enable = !service->streams.clock_active;

		if (enable && service->device.pcm)
			close_device(service);
		error = fplinux_audio_device_fm(&service->device, enable,
						service->streams.media_volume);
		if (error < 0) {
			service->device_error = error;
			radio_error(service, error);
		} else {
			service->streams.fm_active = enable;
			if (!service->radio_announced)
				radio_ready(service);
		}
		fplinux_audio_streams_refresh(&service->streams);
	}
	if (*output == FPLINUX_AUDIO_OUTPUT_OPEN && card_ready)
		fill(service, now);
	if (now >= idle_deadline(service)) {
		bool was_bluetooth = service->bluetooth_pcm;

		close_device(service);
		if (!was_bluetooth)
			printf("fplinux-audiod: card %s closed after %u ms of silence\n",
			       service->device.name, IDLE_MS);
	}
	/* Rings sleep while the card is not open; look at them again. */
	wanted = fplinux_audio_streams_refresh(&service->streams);
	if (!wanted || *output == FPLINUX_AUDIO_OUTPUT_OPEN ||
	    (*output == FPLINUX_AUDIO_OUTPUT_UNAVAILABLE &&
	     now < service->retry_ms))
		return wanted;
	if (play_bluetooth) {
		if (service->bluetooth_address[0] &&
		    !service->bluetooth_open.running) {
			error = start_bluetooth_open(
				service, service->bluetooth_address);
			if (error < 0)
				bluetooth_lost(service, error);
		}
		return wanted;
	}
	open_device(service, now);
	wanted = fplinux_audio_streams_refresh(&service->streams);
	if (*output == FPLINUX_AUDIO_OUTPUT_OPEN)
		fill(service, now);
	return wanted;
}

static void arm(struct audio_service *service, uint64_t deadline)
{
	struct itimerspec value = { 0 };

	if (deadline == service->timer_ms)
		return;
	service->timer_ms = deadline;
	if (deadline != NEVER) {
		value.it_value.tv_sec = (time_t)(deadline / 1000);
		value.it_value.tv_nsec = (long)(deadline % 1000) * 1000000;
	}
	timerfd_settime(service->timer, TFD_TIMER_ABSTIME, &value, NULL);
}

static void watch(struct audio_service *service, struct pollfd *fds)
{
	unsigned int i;

	fds[POLL_SIGNAL] = (struct pollfd){ service->signals, POLLIN, 0 };
	fds[POLL_TIMER] = (struct pollfd){ service->timer, POLLIN, 0 };
	fds[POLL_CONTROL] = (struct pollfd){ service->control, POLLIN, 0 };
	fds[POLL_MANAGER] = (struct pollfd){ service->manager, POLLIN, 0 };
	fds[POLL_STREAM] = (struct pollfd){ service->stream, POLLIN, 0 };
	fds[POLL_STATUS] = (struct pollfd){ service->status, POLLIN, 0 };
	fds[POLL_RADIO_LISTEN] =
		(struct pollfd){ service->radio_listen, POLLIN, 0 };
	fds[POLL_RADIO] = (struct pollfd){ service->radio, POLLIN, 0 };
	fds[POLL_RADIO_SCAN] =
		(struct pollfd){ service->radio_scan.event, POLLIN, 0 };
	fds[POLL_CONTROLS] =
		(struct pollfd){ service->device.control_fd, POLLIN, 0 };
	fds[POLL_BLUETOOTH_OPEN] =
		(struct pollfd){ service->bluetooth_open.event, POLLIN, 0 };
	for (i = 0; i < FPLINUX_AUDIO_CONNECTIONS; ++i)
		fds[POLL_RADIO_BUSY + i] =
			(struct pollfd){ service->radio_busy[i], POLLIN, 0 };
	for (i = 0; i < FPLINUX_AUDIO_CONNECTIONS; ++i) {
		const struct fplinux_audio_connection *connection =
			&service->streams.connections[i];
		struct pollfd *watched = &fds[POLL_CONNECTIONS + i];

		*watched = (struct pollfd){ .fd = -1 };
		if (connection->state == FPLINUX_AUDIO_CONNECTION_FREE)
			continue;
		watched->fd = connection->fd;
		/* The packets behind a HELLO that waits stay queued. */
		if (connection->state != FPLINUX_AUDIO_CONNECTION_WAITING)
			watched->events = POLLIN;
	}
	for (i = 0; i < FPLINUX_AUDIO_DEVICE_FDS; ++i)
		fds[POLL_DEVICE + i] = (struct pollfd){ .fd = -1 };
	for (i = 0; i < service->device.fd_count; ++i)
		fds[POLL_DEVICE + i] = service->device.fds[i];
}

static int serve(struct audio_service *service)
{
	struct pollfd fds[POLL_COUNT];

	for (;;) {
		const struct _snd_pcm *polled_pcm = service->device.pcm;
		bool card_ready = false, wanted;
		uint64_t now, next, expirations;
		unsigned int i;

		watch(service, fds);
		if (poll(fds, POLL_COUNT, -1) < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (fds[POLL_SIGNAL].revents)
			return 0;
		now = now_ms();
		if (fds[POLL_TIMER].revents &&
		    read(service->timer, &expirations, sizeof(expirations)) >=
			    0)
			service->timer_ms = NEVER;
		/* The manager before the applications, as the protocol says. */
		if (service->manager >= 0 &&
		    (fds[POLL_MANAGER].revents & POLLIN))
			read_manager(service);
		else if (service->manager >= 0 && fds[POLL_MANAGER].revents)
			drop_manager(service);
		if (fds[POLL_CONTROL].revents & POLLIN)
			accept_manager(service, now);
		if (fds[POLL_STATUS].revents & POLLIN)
			diagnostic(service);
		if (fds[POLL_RADIO].revents) {
			if (fds[POLL_RADIO].revents &
			    (POLLHUP | POLLERR | POLLNVAL))
				drop_radio(service);
			else if (fds[POLL_RADIO].revents & POLLIN)
				read_radio(service);
			else
				drop_radio(service);
		}
		if (fds[POLL_RADIO_SCAN].revents & POLLIN)
			finish_radio_scan(service);
		if (fds[POLL_RADIO_LISTEN].revents & POLLIN)
			accept_radio(service);
		for (i = 0; i < FPLINUX_AUDIO_CONNECTIONS; ++i) {
			int fd = service->radio_busy[i];
			struct fplinux_audio_radio request;
			const struct fplinux_audio_radio busy = {
				.type = FPLINUX_AUDIO_RADIO_ERROR,
				.error = EBUSY,
			};

			if (fd < 0 || !fds[POLL_RADIO_BUSY + i].revents)
				continue;
			if (fplinux_audio_radio_receive(
				    fd, FPLINUX_AUDIO_RADIO_REQUEST, &request) >
			    0)
				fplinux_audio_radio_send(fd, &busy);
			close(fd);
			service->radio_busy[i] = -1;
		}
		if (fds[POLL_CONTROLS].revents) {
			bool plugged = service->device.jack_present;
			bool private_output =
				!service->bluetooth_address[0] &&
				service->device.applied_route ==
					FPLINUX_AUDIO_ROUTE_HEADPHONES;
			int changed =
				fplinux_audio_device_events(&service->device);

			service->device_error = changed < 0 ? changed : 0;
			if (changed > 0) {
				if ((changed &
				     FPLINUX_AUDIO_DEVICE_PRIVATE_LOST) &&
				    private_output) {
					fplinux_audio_streams_private_output_lost(
						&service->streams);
					if (service->device.pcm)
						close_device(service);
					if (service->radio_requested)
						drop_radio(service);
				}
				if (service->device.route ==
					    FPLINUX_AUDIO_ROUTE_AUTO &&
				    !service->device.fm_enabled)
					service->device_error =
						fplinux_audio_device_route(
							&service->device,
							service->device.route);
			}
			if (service->device_error < 0)
				fprintf(stderr,
					"fplinux-audiod: route update: %s\n",
					fplinux_audio_device_error(
						service->device_error));
			if (service->manager >= 0 &&
			    plugged != service->device.jack_present &&
			    !headphone_jack(service))
				drop_manager(service);
		}
		for (i = 0; i < FPLINUX_AUDIO_CONNECTIONS; ++i) {
			short revents = fds[POLL_CONNECTIONS + i].revents;

			if (!revents || service->streams.connections[i].state ==
						FPLINUX_AUDIO_CONNECTION_FREE)
				continue;
			if (revents & POLLIN)
				fplinux_audio_streams_receive(&service->streams,
							      i);
			else
				fplinux_audio_streams_disconnect(
					&service->streams, i);
		}
		if (fds[POLL_STREAM].revents & POLLIN)
			accept_streams(service, now);
		if (polled_pcm && polled_pcm == service->device.pcm)
			for (i = 0; i < service->device.fd_count; ++i)
				if (fds[POLL_DEVICE + i].revents)
					card_ready = true;
		if (card_ready)
			card_ready = fplinux_audio_device_ready(
				&service->device, &fds[POLL_DEVICE]);
		next = fplinux_audio_streams_expire(&service->streams, now);
		if (fds[POLL_BLUETOOTH_OPEN].revents & POLLIN)
			card_ready |= finish_bluetooth_open(service, now);
		wanted = advance(service, now, card_ready);
		announce_activity(service);
		if (idle_deadline(service) < next)
			next = idle_deadline(service);
		if (service->streams.output ==
			    FPLINUX_AUDIO_OUTPUT_UNAVAILABLE &&
		    wanted && service->retry_ms < next)
			next = service->retry_ms;
		arm(service, next);
	}
}

/* musl's sched_setscheduler() always fails; the thread call works. */
static void raise_priority(void)
{
	struct sched_param parameter = { .sched_priority = PRIORITY };
	int error =
		pthread_setschedparam(pthread_self(), SCHED_FIFO, &parameter);

	if (error)
		fprintf(stderr,
			"fplinux-audiod: real-time priority unavailable: %s; running at normal priority\n",
			strerror(error));
}

static int start(struct audio_service *service, const char *directory)
{
	const char *control = strrchr(FPLINUX_AUDIO_CONTROL_SOCKET, '/');
	const char *stream = strrchr(FPLINUX_AUDIO_STREAM_SOCKET, '/');
	const char *status = strrchr(FPLINUX_AUDIO_STATUS_SOCKET, '/');
	const char *radio = strrchr(FPLINUX_AUDIO_RADIO_SOCKET, '/');
	struct passwd *account = getpwnam("fplinux");
	sigset_t stops;

	if (account) {
		service->radio_uid = account->pw_uid;
		service->radio_uid_valid = true;
	}
	snprintf(service->control_path, sizeof(service->control_path), "%s%s",
		 directory, control);
	snprintf(service->stream_path, sizeof(service->stream_path), "%s%s",
		 directory, stream);
	snprintf(service->status_path, sizeof(service->status_path), "%s%s",
		 directory, status);
	snprintf(service->radio_path, sizeof(service->radio_path), "%s%s",
		 directory, radio);
	sigemptyset(&stops);
	sigaddset(&stops, SIGTERM);
	sigaddset(&stops, SIGINT);
	if (sigprocmask(SIG_BLOCK, &stops, NULL) < 0)
		return -1;
	service->signals = signalfd(-1, &stops, SFD_CLOEXEC | SFD_NONBLOCK);
	service->timer =
		timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	service->bluetooth_open.event = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	service->radio_scan.event = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	service->mix = calloc((size_t)service->device.period * 2,
			      sizeof(*service->mix));
	service->output = calloc((size_t)service->device.period * 2,
				 sizeof(*service->output));
	if (service->signals < 0 || service->timer < 0 ||
	    service->bluetooth_open.event < 0 ||
	    service->radio_scan.event < 0 || !service->mix || !service->output)
		return -1;
	service->control = listen_at(service->control_path, 0600);
	if (service->control < 0)
		return -1;
	service->stream = listen_at(service->stream_path, 0660);
	service->status = listen_at(service->status_path, 0660);
	service->radio_listen = listen_at(service->radio_path, 0660);
	return service->stream < 0 || service->status < 0 ||
			       service->radio_listen < 0 ?
		       -1 :
		       0;
}

int main(int argc, char **argv)
{
	struct fplinux_cli_option arguments[] = {
		[OPTION_DIR] = { .name = "dir",
				 .metavar = "DIR",
				 .help = "Create the sockets in DIR." },
		[OPTION_DEVICE] = { .name = "device",
				    .metavar = "PCM",
				    .help = "Play on this ALSA device." },
		[OPTION_PERIOD] = { .name = "period-frames",
				    .metavar = "N",
				    .help = "Write N frames per period." },
		[OPTION_BUFFER] = { .name = "buffer-frames",
				    .metavar = "N",
				    .help = "Keep N frames in the card." },
		[OPTION_RATE] = { .name = "rate",
				  .metavar = "HZ",
				  .help = "Use a 44100 or 48000 Hz mix rate." },
		[OPTION_FIXED_SPEAKER] = {
			.name = "fixed-speaker",
			.help = "Use a speaker without an ALSA playback switch.",
		},
		[OPTION_SWITCHABLE_SPEAKER] = {
			.name = "switchable-speaker",
			.help = "Use an ALSA playback switch for the speaker.",
		},
		[OPTION_STATUS] = { .name = "status",
				    .help = "Print the running service's read-only state." },
	};
	struct options options = {
		.directory = FPLINUX_AUDIO_DIR,
		.period = PERIOD_FRAMES,
		.buffer = BUFFER_FRAMES,
		.rate = FPLINUX_AUDIO_MIXER_RATE,
	};
	struct fplinux_cli cli = {
		.program = "fplinux-audiod",
		.description = "Mix the applications' sound and play it.",
		.options = arguments,
		.option_count = sizeof(arguments) / sizeof(arguments[0]),
		.parse_option = parse_option,
		.data = &options,
	};
	struct audio_service service = {
		.signals = -1,
		.timer = -1,
		.control = -1,
		.manager = -1,
		.stream = -1,
		.status = -1,
		.radio_listen = -1,
		.radio = -1,
		.bluetooth_open.event = -1,
		.radio_scan.event = -1,
		.timer_ms = NEVER,
	};
	enum fplinux_cli_result parsed = fplinux_cli_parse(&cli, argc, argv);
	unsigned int board_rate = FPLINUX_AUDIO_MIXER_RATE;
	bool board_fixed_speaker = false;
	int result = 1, device_error;

	if (parsed != FPLINUX_CLI_READY)
		return parsed;
	if (arguments[OPTION_DIR].count)
		options.directory = arguments[OPTION_DIR].value;
	if (arguments[OPTION_STATUS].count) {
		if (arguments[OPTION_DEVICE].count ||
		    arguments[OPTION_PERIOD].count ||
		    arguments[OPTION_BUFFER].count ||
		    arguments[OPTION_RATE].count ||
		    arguments[OPTION_FIXED_SPEAKER].count ||
		    arguments[OPTION_SWITCHABLE_SPEAKER].count)
			return fplinux_cli_error(&cli,
						 "--status accepts only --dir");
		return show_status(options.directory);
	}
	if (options.buffer < 2 * options.period ||
	    options.buffer > (FPLINUX_AUDIO_MIXER_HISTORY - 2) * options.period)
		return fplinux_cli_error(
			&cli, "--buffer-frames must hold 2 to 14 periods");
	if (arguments[OPTION_FIXED_SPEAKER].count &&
	    arguments[OPTION_SWITCHABLE_SPEAKER].count)
		return fplinux_cli_error(&cli, "select one speaker policy");
	if (!read_board_profile(&board_rate, &board_fixed_speaker)) {
		fprintf(stderr, "fplinux-audiod: %s: %s\n", BOARD_PROFILE,
			strerror(errno));
		return 1;
	}
	service.device = (struct fplinux_audio_device){
		.name = arguments[OPTION_DEVICE].count ?
				arguments[OPTION_DEVICE].value :
				DEVICE,
		.period = options.period,
		.buffer = options.buffer,
		.rate = arguments[OPTION_RATE].count ? options.rate :
						       board_rate,
		.fixed_speaker = arguments[OPTION_FIXED_SPEAKER].count ||
				 (!arguments[OPTION_SWITCHABLE_SPEAKER].count &&
				  board_fixed_speaker),
	};
	/* The service logger reads standard output through a pipe. */
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);
	umask(077);
	for (unsigned int i = 0; i < FPLINUX_AUDIO_CONNECTIONS; ++i)
		service.radio_busy[i] = -1;
	fplinux_audio_streams_init(&service.streams);
	device_error = fplinux_audio_device_init(&service.device);
	if (device_error < 0) {
		fprintf(stderr,
			"fplinux-audiod: initialize the sound card: %s\n",
			fplinux_audio_device_error(device_error));
		goto done;
	}
	service.streams.rate = service.device.rate;
	if (service.device.rate == 44100) {
		service.device.period = options.period / 480 * 441;
		service.device.buffer = options.buffer / 480 * 441;
	}
	raise_priority();
	if (start(&service, options.directory) < 0) {
		fprintf(stderr, "fplinux-audiod: startup in %s: %s\n",
			options.directory, strerror(errno));
		goto done;
	}
	printf("fplinux-audiod: serving %s for %s, %u frames per period, %u buffered\n",
	       options.directory, service.device.name, service.device.period,
	       service.device.buffer);
	result = serve(&service) < 0;
	if (result)
		fprintf(stderr, "fplinux-audiod: poll: %s\n", strerror(errno));

done:
	/* Ending the streams hangs up on every application. */
	fplinux_audio_streams_stop(&service.streams);
	drop_radio(&service);
	for (unsigned int i = 0; i < FPLINUX_AUDIO_CONNECTIONS; ++i)
		if (service.radio_busy[i] >= 0)
			close(service.radio_busy[i]);
	fplinux_audio_device_cleanup(&service.device);
	if (service.manager >= 0)
		close(service.manager);
	if (service.timer >= 0)
		close(service.timer);
	if (service.signals >= 0)
		close(service.signals);
	if (service.control >= 0) {
		close(service.control);
		unlink(service.control_path);
	}
	if (service.stream >= 0) {
		close(service.stream);
		unlink(service.stream_path);
	}
	if (service.status >= 0) {
		close(service.status);
		unlink(service.status_path);
	}
	if (service.radio_listen >= 0) {
		close(service.radio_listen);
		unlink(service.radio_path);
	}
	free(service.mix);
	free(service.output);
	/* The process can exit while a disconnected service delays its D-Bus reply. */
	if (service.bluetooth_open.running || service.radio_scan.running)
		_Exit(result);
	if (service.bluetooth_open.event >= 0)
		close(service.bluetooth_open.event);
	if (service.radio_scan.event >= 0)
		close(service.radio_scan.event);
	return result;
}
