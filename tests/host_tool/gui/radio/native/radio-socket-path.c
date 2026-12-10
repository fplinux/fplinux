/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-audio-protocol.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

int __real_connect(int fd, const struct sockaddr *address, socklen_t length);
static int radio_socket_fd = -1;

int radio_test_socket_fd(void)
{
	return radio_socket_fd;
}

int __wrap_connect(int fd, const struct sockaddr *address, socklen_t length)
{
	const struct sockaddr_un *unix_address = (const void *)address;
	struct sockaddr_un fixture = { .sun_family = AF_UNIX };
	const char *path;

	if (length != sizeof(*unix_address) ||
	    unix_address->sun_family != AF_UNIX ||
	    strcmp(unix_address->sun_path, FPLINUX_AUDIO_RADIO_SOCKET))
		return __real_connect(fd, address, length);

	path = getenv("FPLINUX_TEST_RADIO_SOCKET");
	assert(path && strlen(path) < sizeof(fixture.sun_path));
	strcpy(fixture.sun_path, path);
	radio_socket_fd = fd;
	return __real_connect(fd, (struct sockaddr *)&fixture, sizeof(fixture));
}
