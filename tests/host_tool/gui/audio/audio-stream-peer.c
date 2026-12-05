// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE

#include "fplinux-audio-protocol.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static void send_packet(int fd, const struct fplinux_audio_message *message)
{
	uint8_t packet[FPLINUX_AUDIO_STREAM_PACKET_BYTES];
	size_t size =
		fplinux_audio_stream_encode(message, packet, sizeof(packet));

	assert(size && send(fd, packet, size, 0) == (ssize_t)size);
}

int main(int argc, char **argv)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	struct fplinux_audio_message message;
	struct fplinux_audio_ring *ring = NULL;
	char command[64];
	uint32_t id = 0;
	int fd;

	assert(argc == 2);
	setvbuf(stdout, NULL, _IOLBF, 0);
	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	assert(fd >= 0);
	strcpy(address.sun_path, argv[1]);
	assert(connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0);
	printf("%d\n", (int)getpid());
	while (fgets(command, sizeof(command), stdin)) {
		unsigned int count, value;

		if (!strcmp(command, "OPEN\n")) {
			union {
				struct cmsghdr header;
				char bytes[CMSG_SPACE(sizeof(int))];
			} control;
			uint8_t packet[FPLINUX_AUDIO_STREAM_PACKET_BYTES];
			struct iovec iov = { packet, sizeof(packet) };
			struct msghdr received = {
				.msg_iov = &iov,
				.msg_iovlen = 1,
				.msg_control = control.bytes,
				.msg_controllen = sizeof(control),
			};
			int mapping;
			ssize_t bytes;

			message = (struct fplinux_audio_message){
				.type = FPLINUX_AUDIO_HELLO,
			};
			send_packet(fd, &message);
			message = (struct fplinux_audio_message){
				.type = FPLINUX_AUDIO_OPEN,
				.open = { .rate = 48000, .channels = 1 },
			};
			send_packet(fd, &message);
			bytes = recvmsg(fd, &received, 0);
			assert(bytes > 0 &&
			       fplinux_audio_stream_decode(
				       packet, bytes,
				       FPLINUX_AUDIO_STREAM_REPLY, &message));
			assert(message.type == FPLINUX_AUDIO_OPENED);
			id = message.opened.stream;
			memcpy(&mapping, CMSG_DATA(CMSG_FIRSTHDR(&received)),
			       sizeof(mapping));
			ring = mmap(NULL, 32832, PROT_READ | PROT_WRITE,
				    MAP_SHARED, mapping, 0);
			assert(ring != MAP_FAILED);
			close(mapping);
		} else if (sscanf(command, "WRITE %u %u", &count, &value) ==
			   2) {
			uint32_t write = atomic_load(&ring->write);
			uint32_t read = atomic_load(&ring->read);
			int16_t *frames = fplinux_audio_ring_frames(ring);

			assert(count <= ring->capacity - (write - read));
			for (unsigned int i = 0; i < count; ++i)
				frames[(write + i) & (ring->capacity - 1)] =
					(int16_t)value;
			atomic_store(&ring->write, write + count);
			message = (struct fplinux_audio_message){
				.type = FPLINUX_AUDIO_KICK, .stream = id
			};
			send_packet(fd, &message);
		} else if (sscanf(command, "PAUSE %u", &value) == 1) {
			message = (struct fplinux_audio_message){
				.type = FPLINUX_AUDIO_PAUSE,
				.pause = { .stream = id, .paused = value != 0 },
			};
			send_packet(fd, &message);
		} else if (!strcmp(command, "STATE\n")) {
			printf("%u %u %u %u\n", atomic_load(&ring->read),
			       atomic_load(&ring->heard),
			       atomic_load(&ring->state),
			       atomic_load(&ring->reason));
			continue;
		} else {
			abort();
		}
		puts("OK");
	}
	if (ring)
		munmap(ring, 32832);
	close(fd);
	return 0;
}
