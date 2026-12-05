/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-ui-session-internal.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void send_wire(int fd, const void *bytes, size_t length)
{
	assert(send(fd, bytes, length, 0) == (ssize_t)length);
}

static size_t open_fd_count(void)
{
	DIR *directory = opendir("/proc/self/fd");
	size_t count = 0;

	assert(directory);
	while (readdir(directory))
		++count;
	closedir(directory);
	return count;
}

static void send_fds(int fd, const void *bytes, size_t length, int *fds)
{
	union {
		struct cmsghdr alignment;
		char bytes[CMSG_SPACE(2 * sizeof(int))];
	} control = { 0 };
	struct iovec iov = { .iov_base = (void *)bytes, .iov_len = length };
	struct msghdr header = { .msg_iov = &iov,
				 .msg_iovlen = 1,
				 .msg_control = control.bytes,
				 .msg_controllen = sizeof(control.bytes) };
	struct cmsghdr *cmsg = CMSG_FIRSTHDR(&header);

	cmsg->cmsg_level = SOL_SOCKET;
	cmsg->cmsg_type = SCM_RIGHTS;
	cmsg->cmsg_len = CMSG_LEN(2 * sizeof(int));
	memcpy(CMSG_DATA(cmsg), fds, 2 * sizeof(int));
	assert(sendmsg(fd, &header, 0) == (ssize_t)length);
}

int main(void)
{
	static const unsigned char standby[] = { 0x82, 0x18, 53, 0x18, 42 };
	static const unsigned char ssh[] = { 0x87, 0x18, 51,   1,   3,	0,
					     0xf4, 0xf4, 0x62, 'p', 'w' };
	static const unsigned char invalid_standby[] = { 0x82, 0x18, 53, 0 };
	static const unsigned char trailing[] = { 0x81, 1, 0 };
	static const unsigned char document[] = { 0x82, 0x18, 32,  0x83, 9,
						  0x42, '/',  'a', 0x1a, 0xff,
						  0xff, 0xff, 0xff };
	static const unsigned char clock_request[] = { 0x83, 0x18, 25,	 1,
						       0x82, 5,	   0x1b, 0xff,
						       0xff, 0xff, 0xff, 0xff,
						       0xff, 0xff, 0xff };
	static const unsigned char clock_unavailable[] = { 0x84, 0x18, 56,
							   1,	 5,    2 };
	static const unsigned char active[] = {
		0x82, 9,    0x98, 24,	1,    2,    1,	  1,	1,    1,
		0xf5, 0xf4, 0xf5, 0x60, 0x63, 'a',  'p',  'p',	0x60, 0x60,
		0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0x85, 0x20, 0xf4,
		0xf5, 0xf4, 0xf5, 0x87, 0xf4, 0,    0,	  0x60, 0,    0,
		0x1b, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x88,
		0,    0,    0,	  0,	0xf4, 0xf4, 0x40, 0x40, 0xf6
	};
	struct fplinux_ui_session_message out = { 0 }, in;
	unsigned char buffer[256];
	int pair[2], pipefd[2];
	ssize_t length;

	assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0);
	out.type = FPLINUX_UI_SESSION_STANDBY;
	out.serial = 42;
	assert(fplinux_ui_session_send(pair[0], &out));
	length = recv(pair[1], buffer, sizeof(buffer), 0);
	assert(length == sizeof(standby) &&
	       !memcmp(buffer, standby, sizeof(standby)));
	send_wire(pair[1], standby, sizeof(standby));
	assert(fplinux_ui_session_receive(pair[0], &in) == 1);
	assert(in.type == FPLINUX_UI_SESSION_STANDBY && in.serial == 42);

	out = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_SSH_REQUEST, .serial = 1
	};
	out.ssh_request.action = FPLINUX_UI_SSH_SET_PASSWORD;
	strcpy(out.ssh_request.value, "pw");
	assert(fplinux_ui_session_send(pair[0], &out));
	length = recv(pair[1], buffer, sizeof(buffer), 0);
	assert(length == sizeof(ssh) && !memcmp(buffer, ssh, sizeof(ssh)));
	send_wire(pair[1], ssh, sizeof(ssh));
	assert(fplinux_ui_session_receive(pair[0], &in) == 1);
	assert(in.type == FPLINUX_UI_SESSION_SSH_REQUEST && in.serial == 1 &&
	       in.ssh_request.action == FPLINUX_UI_SSH_SET_PASSWORD &&
	       !strcmp(in.ssh_request.value, "pw"));

	send_wire(pair[1], document, sizeof(document));
	assert(fplinux_ui_session_receive(pair[0], &in) == 1);
	assert(in.type == FPLINUX_UI_SESSION_OPEN_FILE && in.serial == 9 &&
	       in.document_origin == UINT32_MAX && !strcmp(in.path, "/a"));
	assert(fplinux_ui_session_send(pair[0], &in));
	length = recv(pair[1], buffer, sizeof(buffer), 0);
	assert(length == sizeof(document) &&
	       !memcmp(buffer, document, sizeof(document)));

	send_wire(pair[1], clock_request, sizeof(clock_request));
	assert(fplinux_ui_session_receive(pair[0], &in) == 1);
	assert(in.type == FPLINUX_UI_SESSION_CLOCK && in.serial == 1 &&
	       in.clock_request.op == CLOCK_REQUEST_DISMISS &&
	       in.clock_request.event_id == UINT64_MAX);
	assert(fplinux_ui_session_send(pair[0], &in));
	length = recv(pair[1], buffer, sizeof(buffer), 0);
	assert(length == sizeof(clock_request) &&
	       !memcmp(buffer, clock_request, sizeof(clock_request)));
	send_wire(pair[1], clock_unavailable, sizeof(clock_unavailable));
	assert(fplinux_ui_session_receive(pair[0], &in) == 1);
	assert(in.type == FPLINUX_UI_SESSION_CLOCK_REPLY && in.serial == 1 &&
	       in.clock_reply.operation == CLOCK_REQUEST_DISMISS &&
	       in.clock_reply.kind == FPLINUX_UI_CLOCK_UNAVAILABLE);
	assert(fplinux_ui_session_send(pair[0], &in));
	length = recv(pair[1], buffer, sizeof(buffer), 0);
	assert(length == sizeof(clock_unavailable) &&
	       !memcmp(buffer, clock_unavailable, sizeof(clock_unavailable)));

	out = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_CLOCK_REPLY, .serial = 3
	};
	out.clock_reply.kind = FPLINUX_UI_CLOCK_SNAPSHOT;
	out.clock_reply.operation = CLOCK_REQUEST_SNAPSHOT;
	out.clock_reply.result.applied = true;
	out.clock_reply.result.storage.state = FPLINUX_STORAGE_DURABLE;
	assert(clock_model_init(&out.clock_reply.snapshot, 1700000000,
				UINT64_MAX) == CLOCK_OK);
	assert(fplinux_ui_session_send(pair[0], &out));
	assert(fplinux_ui_session_receive(pair[1], &in) == 1);
	assert(in.serial == 3 &&
	       in.clock_reply.kind == FPLINUX_UI_CLOCK_SNAPSHOT &&
	       in.clock_reply.snapshot.monotonic_ms == UINT64_MAX);

	send_wire(pair[1], active, sizeof(active));
	assert(fplinux_ui_session_receive(pair[0], &in) == 1);
	assert(in.type == FPLINUX_UI_SESSION_ACTIVE && in.serial == 1 &&
	       in.token == 2 && in.display == FPLINUX_UI_SESSION_DISPLAY_DIM &&
	       in.locked && in.tasks_view && !in.enabled &&
	       in.status_bar.wifi && in.status_bar.background_playing &&
	       !strcmp(in.active_id, "app") &&
	       in.clock_presentation.missed_total == UINT64_MAX);
	assert(fplinux_ui_session_send(pair[0], &in));
	length = recv(pair[1], buffer, sizeof(buffer), 0);
	assert(length == sizeof(active) &&
	       !memcmp(buffer, active, sizeof(active)));

	out = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_CONFIG,
		.standby = true,
		.audio_available = false
	};
	assert(fplinux_ui_session_send(pair[0], &out));
	assert(fplinux_ui_session_receive(pair[1], &in) == 1);
	assert(in.standby && !in.audio_available);
	out.standby = false;
	out.audio_available = true;
	assert(fplinux_ui_session_send(pair[0], &out));
	assert(fplinux_ui_session_receive(pair[1], &in) == 1);
	assert(!in.standby && in.audio_available);

	out = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_SETTING
	};
	out.setting.kind = FPLINUX_UI_SETTING_AUTOSLEEP;
	out.setting.operation = FPLINUX_UI_SETTING_SET;
	out.setting.value.autosleep = FPLINUX_UI_AUTOSLEEP_DEEP;
	assert(fplinux_ui_session_send(pair[0], &out));
	assert(fplinux_ui_session_receive(pair[1], &in) == 1);
	assert(in.setting.kind == FPLINUX_UI_SETTING_AUTOSLEEP &&
	       in.setting.value.autosleep == FPLINUX_UI_AUTOSLEEP_DEEP);
	out.setting.kind = FPLINUX_UI_SETTING_AUTOSLEEP_MODES;
	out.setting.operation = FPLINUX_UI_SETTING_RESULT;
	out.setting.value.autosleep_modes = 6;
	out.applied = true;
	assert(fplinux_ui_session_send(pair[0], &out));
	assert(fplinux_ui_session_receive(pair[1], &in) == 1);
	assert(in.setting.kind == FPLINUX_UI_SETTING_AUTOSLEEP_MODES &&
	       in.setting.value.autosleep_modes == 6);
	out.setting.value.autosleep_modes = 1;
	assert(!fplinux_ui_session_send(pair[0], &out) && errno == EINVAL);

	out = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_SSH_STATE
	};
	out.ssh_state.request_error = EACCES;
	assert(!fplinux_ui_session_send(pair[0], &out) && errno == EINVAL);
	out.serial = 4;
	assert(fplinux_ui_session_send(pair[0], &out));
	assert(fplinux_ui_session_receive(pair[1], &in) == 1);
	assert(in.serial == 4 && in.ssh_state.request_error == EACCES);

	assert(pipe(pipefd) == 0);
	out = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_LAUNCH,
		.has_frame = true,
		.frame_fd = pipefd[0],
		.width = 3,
		.height = 4
	};
	assert(fplinux_ui_session_send(pair[0], &out));
	assert(fplinux_ui_session_receive(pair[1], &in) == 1);
	assert(in.has_frame && in.width == 3 && in.height == 4 &&
	       (fcntl(in.frame_fd, F_GETFD) & FD_CLOEXEC));
	close(in.frame_fd);
	size_t before = open_fd_count();
	send_fds(pair[0], standby, sizeof(standby), pipefd);
	assert(fplinux_ui_session_receive(pair[1], &in) == -1 &&
	       errno == EPROTO);
	assert(open_fd_count() == before);
	close(pipefd[0]);
	close(pipefd[1]);

	send_wire(pair[1], invalid_standby, sizeof(invalid_standby));
	assert(fplinux_ui_session_receive(pair[0], &in) == -1 &&
	       errno == EPROTO);
	send_wire(pair[1], trailing, sizeof(trailing));
	assert(fplinux_ui_session_receive(pair[0], &in) == -1 &&
	       errno == EPROTO);
	close(pair[0]);
	close(pair[1]);
	return 0;
}
