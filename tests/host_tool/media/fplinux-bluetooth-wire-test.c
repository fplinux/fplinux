/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "fplinux-bluetooth-receive.h"

static void packet(int fd, const void *bytes, size_t length)
{
	assert(send(fd, bytes, length, 0) == (ssize_t)length);
}

static void commands(int *pair)
{
	static const uint8_t policy[] = { 0x83, 0x00, 0x1a, 0xff,
					  0xff, 0xff, 0xff, 0xf5 };
	static const uint8_t decision[] = { 0x83, 0x01, 0x18, 0x2a, 0xf4 };
	static const uint8_t invalid[] = { 0x83, 0x01, 0x00, 0xf5 };
	static const uint8_t extra[] = { 0x83, 0x00, 0x00, 0xf5, 0x00 };
	static const uint8_t unknown[] = { 0x83, 0x02, 0x00, 0xf5 };
	static const uint8_t too_large[] = {
		0x83, 0x01, 0x1b, 0x00, 0x00, 0x00,
		0x01, 0x00, 0x00, 0x00, 0x00, 0xf5
	};
	uint8_t received[32];
	struct fplinux_bluetooth_receive_command command = {
		.type = FPLINUX_BLUETOOTH_RECEIVE_POLICY,
		.previous_id = UINT32_MAX,
		.accept = true,
	};
	assert(fplinux_bluetooth_command_send(pair[0], &command));
	assert(recv(pair[1], received, sizeof(received), 0) == sizeof(policy));
	assert(memcmp(received, policy, sizeof(policy)) == 0);
	packet(pair[0], decision, sizeof(decision));
	assert(fplinux_bluetooth_command_receive(pair[1], &command) == 1);
	assert(command.type == FPLINUX_BLUETOOTH_RECEIVE_DECISION);
	assert(command.id == 42 && !command.accept);
	packet(pair[0], invalid, sizeof(invalid));
	assert(fplinux_bluetooth_command_receive(pair[1], &command) == -1);
	assert(errno == EPROTO);
	packet(pair[0], unknown, sizeof(unknown));
	assert(fplinux_bluetooth_command_receive(pair[1], &command) == -1);
	assert(errno == EPROTO);
	packet(pair[0], too_large, sizeof(too_large));
	assert(fplinux_bluetooth_command_receive(pair[1], &command) == -1);
	assert(errno == EPROTO);
	packet(pair[0], extra, sizeof(extra));
	assert(fplinux_bluetooth_command_receive(pair[1], &command) == -1);
	assert(errno == EPROTO);
	packet(pair[0], policy, sizeof(policy) - 1);
	assert(fplinux_bluetooth_command_receive(pair[1], &command) == -1);
	assert(errno == EPROTO);
}

static void events(int *pair)
{
	static const uint8_t offer[] = { 0x88, 0x04, 0x01, 0x1b, 0xff,
					 0xff, 0xff, 0xff, 0xff, 0xff,
					 0xff, 0xff, 0x00, 0xf5, 0x61,
					 'p',  0x61, 'n',  0x40 };
	static const uint8_t bad_utf8[] = { 0x88, 0x04, 0x01, 0x00, 0x00, 0xf5,
					    0x61, 0xff, 0x61, 'n',  0x40 };
	static const uint8_t nul_name[] = { 0x88, 0x04, 0x01, 0x00, 0x00, 0xf5,
					    0x61, 'p',	0x61, 0x00, 0x40 };
	static const uint8_t complete[] = { 0x88, 0x06, 0x01, 0x00, 0x00,
					    0xf4, 0x61, 'p',  0x61, 'n',
					    0x42, '/',	0xff };
	struct fplinux_session_bluetooth_event event = {
		.state = FPLINUX_SESSION_BLUETOOTH_OFFER,
		.id = 1,
		.transferred_bytes = UINT64_MAX,
		.total_known = true,
		.peer = "p",
		.filename = "n",
	};
	uint8_t received[64];
	assert(fplinux_bluetooth_event_send(pair[0], &event));
	assert(recv(pair[1], received, sizeof(received), 0) == sizeof(offer));
	assert(memcmp(received, offer, sizeof(offer)) == 0);
	packet(pair[0], offer, sizeof(offer));
	assert(fplinux_bluetooth_event_receive(pair[1], &event) == 1);
	assert(event.id == 1 && event.transferred_bytes == UINT64_MAX);
	assert(!strcmp(event.peer, "p") && !strcmp(event.filename, "n"));
	packet(pair[0], bad_utf8, sizeof(bad_utf8));
	assert(fplinux_bluetooth_event_receive(pair[1], &event) == -1);
	assert(errno == EPROTO);
	packet(pair[0], nul_name, sizeof(nul_name));
	assert(fplinux_bluetooth_event_receive(pair[1], &event) == -1);
	assert(errno == EPROTO);
	packet(pair[0], complete, sizeof(complete));
	assert(fplinux_bluetooth_event_receive(pair[1], &event) == 1);
	assert(event.state == FPLINUX_SESSION_BLUETOOTH_COMPLETE);
	assert((unsigned char)event.path[1] == 0xff);
	event.state = FPLINUX_SESSION_BLUETOOTH_STOPPED;
	assert(!fplinux_bluetooth_event_send(pair[0], &event));
	assert(errno == EINVAL);
	event.state = FPLINUX_SESSION_BLUETOOTH_OFFER;
	event.path[0] = '\0';
	event.peer[0] = (char)0xff;
	event.peer[1] = '\0';
	assert(!fplinux_bluetooth_event_send(pair[0], &event));
	assert(errno == EINVAL);
}

static void reject_descriptors(int *pair)
{
	static const uint8_t ready[] = { 0x81, 0x00 };
	char control[CMSG_SPACE(sizeof(int))] = { 0 };
	struct iovec iov = { .iov_base = (void *)ready,
			     .iov_len = sizeof(ready) };
	struct msghdr message = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
		.msg_control = control,
		.msg_controllen = sizeof(control),
	};
	struct cmsghdr *header = CMSG_FIRSTHDR(&message);
	header->cmsg_level = SOL_SOCKET;
	header->cmsg_type = SCM_RIGHTS;
	header->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(header), &pair[0], sizeof(int));
	assert(sendmsg(pair[0], &message, 0) == sizeof(ready));
	struct fplinux_session_bluetooth_event event;
	assert(fplinux_bluetooth_event_receive(pair[1], &event) == -1);
	assert(errno == EPROTO);
}

int main(void)
{
	int pair[2];
	assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0);
	commands(pair);
	events(pair);
	reject_descriptors(pair);
	close(pair[0]);
	close(pair[1]);
	return 0;
}
