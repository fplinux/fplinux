// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE

#include "fplinux-audio-client-internal.h"
#include "fplinux-audio-protocol.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* Only the service boundary is replaced; transport and mappings are real. */
struct peer {
	int listener;
	int fd;
	const char *scenario;
	unsigned int opened;
	unsigned int closed;
	unsigned int kicked;
	unsigned int pauses;
	struct fplinux_audio_ring *rings[4];
	size_t bytes[4];
	pthread_mutex_t mutex;
	pthread_cond_t changed;
	bool first_open_timed_out;
};

static void wait_open_timeout(struct peer *peer)
{
	struct timespec deadline;

	assert(clock_gettime(CLOCK_REALTIME, &deadline) == 0);
	deadline.tv_sec += 2;
	pthread_mutex_lock(&peer->mutex);
	while (!peer->first_open_timed_out)
		assert(pthread_cond_timedwait(&peer->changed, &peer->mutex,
					      &deadline) == 0);
	pthread_mutex_unlock(&peer->mutex);
}

static void answer_open(struct peer *peer, uint32_t rate, uint32_t channels)
{
	const uint8_t answer[] = {
		0x84,	      3,	peer->opened + 1U, 0x19, rate >> 8,
		rate & 0xffU, channels,
	};
	uint32_t capacity = fplinux_audio_ring_capacity(rate);
	size_t bytes = FPLINUX_AUDIO_RING_BYTES(capacity, channels);
	int fd = memfd_create("audio-client-peer",
			      MFD_CLOEXEC | MFD_ALLOW_SEALING);
	struct fplinux_audio_ring *ring;
	union {
		struct cmsghdr alignment;
		char bytes[CMSG_SPACE(2 * sizeof(fd))];
	} control = { 0 };
	struct iovec vector = { .iov_base = (void *)answer,
				.iov_len = sizeof(answer) };
	struct msghdr header = { .msg_iov = &vector,
				 .msg_iovlen = 1,
				 .msg_control = control.bytes,
				 .msg_controllen = CMSG_SPACE(sizeof(fd)) };
	struct cmsghdr *rights = CMSG_FIRSTHDR(&header);

	assert(fd >= 0 && ftruncate(fd, (off_t)bytes) == 0);
	ring = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	assert(ring != MAP_FAILED);
	ring->magic = 0x31415046U;
	ring->rate = rate;
	ring->channels = channels;
	ring->capacity = capacity;
	atomic_store(&ring->sleeping, 1);
	if (!strcmp(peer->scenario, "ring")) {
		atomic_store(&ring->write, UINT32_MAX - 31U);
		atomic_store(&ring->read, UINT32_MAX - 31U);
		atomic_store(&ring->heard, UINT32_MAX - 31U);
	}
	if (!strcmp(peer->scenario, "malformed"))
		ring->magic = 0;
	assert(fcntl(fd, F_ADD_SEALS,
		     F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) == 0);
	pthread_mutex_lock(&peer->mutex);
	assert(peer->opened < 4);
	peer->rings[peer->opened] = ring;
	peer->bytes[peer->opened++] = bytes;
	pthread_mutex_unlock(&peer->mutex);
	rights->cmsg_level = SOL_SOCKET;
	rights->cmsg_type = SCM_RIGHTS;
	rights->cmsg_len = CMSG_LEN(sizeof(fd));
	memcpy(CMSG_DATA(rights), &fd, sizeof(fd));
	if (!strcmp(peer->scenario, "extra-fd")) {
		header.msg_controllen = sizeof(control.bytes);
		rights->cmsg_len = CMSG_LEN(2 * sizeof(fd));
		memcpy(CMSG_DATA(rights) + sizeof(fd), &fd, sizeof(fd));
	}
	assert(sendmsg(peer->fd, &header, MSG_NOSIGNAL) ==
	       (ssize_t)sizeof(answer));
	close(fd);
}

static void *serve(void *data)
{
	struct peer *peer = data;
	uint8_t packet[16];
	ssize_t size;
	int fd = accept4(peer->listener, NULL, NULL, SOCK_CLOEXEC);

	assert(fd >= 0);
	pthread_mutex_lock(&peer->mutex);
	peer->fd = fd;
	pthread_mutex_unlock(&peer->mutex);
	assert(recv(fd, packet, sizeof(packet), MSG_TRUNC) == 2);
	assert(!memcmp(packet, "\x81\x01", 2));
	while ((size = recv(fd, packet, sizeof(packet), MSG_TRUNC)) > 0) {
		assert(size >= 3 && size <= (ssize_t)sizeof(packet));
		switch (packet[1]) {
		case 2: /* OPEN [2, rate, channels] */
			assert(size == 6 && packet[0] == 0x83 &&
			       packet[2] == 0x19);
			assert(packet[5] == 1 || packet[5] == 2);
			if (!strcmp(peer->scenario, "error")) {
				assert(send(fd, "\x82\x04\x10", 3,
					    MSG_NOSIGNAL) == 3);
				break;
			}
			if (!strcmp(peer->scenario, "malformed-reply")) {
				assert(send(fd, "\x82\x04\x10\x00", 4,
					    MSG_NOSIGNAL) == 4);
				break;
			}
			if (!strcmp(peer->scenario, "missing-fd")) {
				const uint8_t answer[] = { 0x84, 3,    1, 0x19,
							   0x1f, 0x40, 1 };

				assert(send(fd, answer, sizeof(answer),
					    MSG_NOSIGNAL) ==
				       (ssize_t)sizeof(answer));
				break;
			}
			if (!strcmp(peer->scenario, "late-answer") &&
			    !peer->opened)
				wait_open_timeout(peer);
			answer_open(peer,
				    ((uint32_t)packet[3] << 8) | packet[4],
				    packet[5]);
			break;
		case 5: /* CLOSE [5, stream] */
			assert(size == 3 && packet[0] == 0x82 && packet[2] > 0);
			pthread_mutex_lock(&peer->mutex);
			if (!strcmp(peer->scenario, "late-answer"))
				assert(packet[2] == peer->closed + 1);
			++peer->closed;
			pthread_mutex_unlock(&peer->mutex);
			break;
		case 6: /* KICK [6, stream] */
			assert(size == 3 && packet[0] == 0x82 &&
			       packet[2] == peer->opened);
			pthread_mutex_lock(&peer->mutex);
			++peer->kicked;
			pthread_mutex_unlock(&peer->mutex);
			break;
		case 7: /* PAUSE [7, stream, paused] */
			assert(size == 4 && packet[0] == 0x83 &&
			       packet[2] == 1);
			pthread_mutex_lock(&peer->mutex);
			assert(packet[3] == (peer->pauses == 0 ? 0xf5 : 0xf4));
			atomic_store(&peer->rings[0]->reason,
				     packet[3] == 0xf5 ? 1U : 4U);
			atomic_store(&peer->rings[0]->state, 1U);
			++peer->pauses;
			pthread_cond_signal(&peer->changed);
			pthread_mutex_unlock(&peer->mutex);
			break;
		default:
			assert(false);
		}
	}
	close(fd);
	return NULL;
}

static struct fplinux_audio_ring *ring_at(struct peer *peer, unsigned int index)
{
	struct fplinux_audio_ring *ring;

	pthread_mutex_lock(&peer->mutex);
	assert(index < peer->opened);
	ring = peer->rings[index];
	pthread_mutex_unlock(&peer->mutex);
	return ring;
}

static void test_ring(struct fplinux_audio_client *client, struct peer *peer)
{
	struct fplinux_audio_stream *stream =
		fplinux_audio_stream_open(client, 8000, 2);
	struct fplinux_audio_ring *ring;
	int16_t frames[2300 * 2];
	int16_t *mapped;
	uint32_t start = UINT32_MAX - 31U;

	assert(stream);
	ring = ring_at(peer, 0);
	mapped = fplinux_audio_ring_frames(ring);
	for (size_t i = 0; i < 2300 * 2; ++i)
		frames[i] = (int16_t)i;
	assert(fplinux_audio_stream_write(stream, frames, 2300) == 2048);
	assert(fplinux_audio_stream_queued(stream) == 2048);
	assert(fplinux_audio_stream_write(stream, frames, 1) == 0);
	for (size_t i = 0; i < 2048; ++i) {
		size_t position = ((start + (uint32_t)i) & 2047U) * 2U;

		assert(mapped[position] == (int16_t)(i * 2U));
		assert(mapped[position + 1U] == (int16_t)(i * 2U + 1U));
	}
	atomic_store(&ring->read, start + 2000U);
	atomic_store(&ring->heard, start + 1900U);
	assert(fplinux_audio_stream_queued(stream) == 148);
	assert(fplinux_audio_stream_write(stream, frames, 2300) == 2000);
	assert(fplinux_audio_stream_queued(stream) == 2148);
	assert(fplinux_audio_stream_write(stream, NULL, 1) == -1 &&
	       errno == EINVAL);
	assert(fplinux_audio_stream_write(stream, NULL, 0) == 0);
	atomic_store(&ring->state, FPLINUX_AUDIO_RING_ENDED);
	assert(fplinux_audio_stream_write(stream, frames, 1) == -1 &&
	       errno == EPIPE);
	assert(fplinux_audio_stream_queued(stream) == -1 && errno == EPIPE);
	fplinux_audio_stream_close(stream);
}

static void test_limits(struct fplinux_audio_client *client)
{
	struct fplinux_audio_stream *streams[4];

	assert(!fplinux_audio_stream_open(client, 7999, 1) && errno == EINVAL);
	assert(!fplinux_audio_stream_open(client, 48001, 1) && errno == EINVAL);
	assert(!fplinux_audio_stream_open(client, 8000, 3) && errno == EINVAL);
	for (size_t i = 0; i < 4; ++i) {
		streams[i] = fplinux_audio_stream_open(client, 8000, 1);
		assert(streams[i]);
	}
	assert(!fplinux_audio_stream_open(client, 8000, 1) && errno == EMFILE);
	/* Client teardown owns all four still-open mappings and sends CLOSE. */
}

static void wait_pause(struct peer *peer, unsigned int count)
{
	struct timespec deadline;

	assert(clock_gettime(CLOCK_REALTIME, &deadline) == 0);
	deadline.tv_sec += 2;
	pthread_mutex_lock(&peer->mutex);
	while (peer->pauses < count)
		assert(pthread_cond_timedwait(&peer->changed, &peer->mutex,
					      &deadline) == 0);
	pthread_mutex_unlock(&peer->mutex);
}

static void test_pause_state(struct fplinux_audio_client *client,
			     struct peer *peer)
{
	struct fplinux_audio_stream *stream =
		fplinux_audio_stream_open(client, 8000, 1);
	int16_t frames[32] = { 1000 };
	uint32_t state, reason;

	assert(stream);
	assert(fplinux_audio_stream_write(stream, frames, 32) == 32);
	assert(fplinux_audio_stream_pause(stream, true));
	wait_pause(peer, 1);
	assert(fplinux_audio_stream_status(stream, &state, &reason));
	assert(state == 1 && reason == 1);
	assert(fplinux_audio_stream_queued(stream) == 32);
	assert(fplinux_audio_stream_pause(stream, false));
	wait_pause(peer, 2);
	/* A resume request does not invent PLAYING while policy holds the ring. */
	assert(fplinux_audio_stream_status(stream, &state, &reason));
	assert(state == 1 && reason == 4);
	atomic_store(&ring_at(peer, 0)->reason, 0U);
	atomic_store(&ring_at(peer, 0)->state, 0U);
	assert(fplinux_audio_stream_status(stream, &state, &reason));
	assert(state == 0 && reason == 0);
	assert(!fplinux_audio_stream_status(NULL, &state, &reason) &&
	       errno == EINVAL);
	assert(!fplinux_audio_stream_pause(NULL, false) && errno == EINVAL);
	atomic_store(&ring_at(peer, 0)->state, 3U);
	assert(fplinux_audio_stream_status(stream, &state, &reason) &&
	       state == 3);
	assert(!fplinux_audio_stream_pause(stream, false) && errno == EPIPE);
	fplinux_audio_stream_close(stream);
}

static void test_disconnect(struct fplinux_audio_client *client,
			    struct peer *peer)
{
	struct fplinux_audio_stream *stream =
		fplinux_audio_stream_open(client, 8000, 1);
	struct pollfd descriptor = { .fd = fplinux_audio_client_fd(client),
				     .events = POLLIN };
	int16_t frame = 1;

	assert(stream);
	pthread_mutex_lock(&peer->mutex);
	assert(shutdown(peer->fd, SHUT_RDWR) == 0);
	pthread_mutex_unlock(&peer->mutex);
	assert(poll(&descriptor, 1, 2000) == 1);
	fplinux_audio_client_dispatch(client, descriptor.revents);
	assert(fplinux_audio_client_fd(client) == -1);
	assert(fplinux_audio_stream_write(stream, &frame, 1) == -1 &&
	       errno == EPIPE);
	assert(fplinux_audio_stream_queued(stream) == -1 && errno == EPIPE);
	fplinux_audio_stream_close(stream);
}

static void test_late_answer(struct fplinux_audio_client *client,
			     struct peer *peer)
{
	struct fplinux_audio_stream *stream;
	struct fplinux_audio_ring *ring;
	const int16_t frames[2] = { 1234, -4321 };

	assert(!fplinux_audio_stream_open(client, 8000, 1) &&
	       errno == ETIMEDOUT);
	pthread_mutex_lock(&peer->mutex);
	peer->first_open_timed_out = true;
	pthread_cond_signal(&peer->changed);
	pthread_mutex_unlock(&peer->mutex);
	stream = fplinux_audio_stream_open(client, 16000, 2);
	assert(stream);
	ring = ring_at(peer, 1);
	assert(fplinux_audio_stream_write(stream, frames, 1) == 1);
	assert(!memcmp(fplinux_audio_ring_frames(ring), frames,
		       sizeof(frames)));
	fplinux_audio_stream_close(stream);
}

int main(int argc, char **argv)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	struct peer peer = { .fd = -1,
			     .mutex = PTHREAD_MUTEX_INITIALIZER,
			     .changed = PTHREAD_COND_INITIALIZER };
	struct fplinux_audio_client *client;
	pthread_t thread;

	assert(argc == 3);
	alarm(10);
	peer.scenario = argv[2];
	assert(strlen(argv[1]) < sizeof(address.sun_path));
	strcpy(address.sun_path, argv[1]);
	assert(setenv(FPLINUX_AUDIO_STREAM_SOCKET_ENV, argv[1], 1) == 0);
	peer.listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	assert(peer.listener >= 0);
	assert(bind(peer.listener, (struct sockaddr *)&address,
		    sizeof(address)) == 0);
	assert(listen(peer.listener, 1) == 0);
	assert(pthread_create(&thread, NULL, serve, &peer) == 0);
	client = fplinux_audio_client_create();
	assert(client && fplinux_audio_client_fd(client) == -1);
	if (!strcmp(peer.scenario, "ring"))
		test_ring(client, &peer);
	else if (!strcmp(peer.scenario, "pause-state"))
		test_pause_state(client, &peer);
	else if (!strcmp(peer.scenario, "limits"))
		test_limits(client);
	else if (!strcmp(peer.scenario, "disconnect"))
		test_disconnect(client, &peer);
	else if (!strcmp(peer.scenario, "error"))
		assert(!fplinux_audio_stream_open(client, 8000, 1) &&
		       errno == EBUSY);
	else if (!strcmp(peer.scenario, "malformed") ||
		 !strcmp(peer.scenario, "malformed-reply") ||
		 !strcmp(peer.scenario, "missing-fd") ||
		 !strcmp(peer.scenario, "extra-fd"))
		assert(!fplinux_audio_stream_open(client, 8000, 1) &&
		       errno == EPROTO);
	else if (!strcmp(peer.scenario, "late-answer"))
		test_late_answer(client, &peer);
	else
		assert(false);
	fplinux_audio_client_close(client);
	assert(pthread_join(thread, NULL) == 0);
	if (!strcmp(peer.scenario, "limits"))
		assert(peer.opened == 4 && peer.closed == 4);
	if (!strcmp(peer.scenario, "late-answer"))
		assert(peer.opened == 2 && peer.closed == 2);
	if (!strcmp(peer.scenario, "malformed"))
		assert(peer.opened == 1 && peer.closed == 1);
	if (!strcmp(peer.scenario, "missing-fd"))
		assert(peer.closed == 1);
	if (!strcmp(peer.scenario, "ring"))
		assert(peer.kicked >= 1);
	for (size_t i = 0; i < peer.opened; ++i)
		assert(munmap(peer.rings[i], peer.bytes[i]) == 0);
	close(peer.listener);
	unlink(argv[1]);
	pthread_mutex_destroy(&peer.mutex);
	pthread_cond_destroy(&peer.changed);
	puts("audio client: OK");
	return 0;
}
