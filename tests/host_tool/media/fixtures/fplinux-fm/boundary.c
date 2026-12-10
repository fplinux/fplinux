// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* A service peer with independently specified CBOR packets. */
static bool handshake;
static bool scanning;

int socket(int domain, int type, int protocol)
{
	(void)protocol;
	if (domain != AF_UNIX || (type & ~SOCK_CLOEXEC) != SOCK_SEQPACKET) {
		errno = EINVAL;
		return -1;
	}
	return 18;
}

int connect(int fd, const struct sockaddr *address, socklen_t length)
{
	const struct sockaddr_un *unix_address = (const void *)address;

	(void)length;
	if (fd != 18 ||
	    strcmp(unix_address->sun_path, "/run/fplinux-audio/radio.sock")) {
		errno = EINVAL;
		return -1;
	}
	fputs("SERVICE_CONNECT\n", stderr);
	return 0;
}

ssize_t send(int fd, const void *data, size_t bytes, int flags)
{
	const unsigned char *packet = data;

	(void)flags;
	if (fd != 18) {
		errno = EINVAL;
		return -1;
	}
	if (getenv("FM_TEST_EXPECT_983") &&
	    (bytes != 5 || memcmp(data, "\x82\x02\x19\x03\xd7", 5))) {
		errno = EINVAL;
		return -1;
	}
	if (bytes == 2 && !memcmp(packet, "\x81\x01", 2)) {
		scanning = true;
		fputs("REQUEST SCAN\n", stderr);
		if (getenv("FM_TEST_SCAN_SIGNAL"))
			raise(SIGTERM);
	} else if (bytes == 5 && !memcmp(packet, "\x82\x02\x19", 3))
		fprintf(stderr, "REQUEST PLAY %u\n",
			(unsigned int)packet[3] << 8 | packet[4]);
	else {
		errno = EINVAL;
		return -1;
	}
	return (ssize_t)bytes;
}

ssize_t recv(int fd, void *data, size_t bytes, int flags)
{
	const char *reply = getenv("FM_TEST_SERVICE_REPLY");
	unsigned char *packet = data;
	size_t length;

	(void)fd;
	if (!reply) {
		if (scanning && getenv("FM_TEST_NO_CHANNEL"))
			reply = "83058000";
		else if (scanning)
			reply = "83058419036b1903711903a619043800";
		else
			reply = "8103";
	}
	length = strlen(reply) / 2;
	if (bytes > length)
		bytes = length;
	for (size_t i = 0; i < bytes; ++i) {
		unsigned int byte;

		if (sscanf(reply + 2 * i, "%2x", &byte) != 1)
			abort();
		packet[i] = byte;
	}
	handshake = true;
	return (ssize_t)(flags & MSG_TRUNC ? length : bytes);
}

int poll(struct pollfd *fds, nfds_t count, int timeout)
{
	struct timespec delay = { .tv_sec = timeout / 1000 };

	(void)count;
	if (!handshake) {
		if (getenv("FM_TEST_SCAN_SIGNAL")) {
			pause();
			errno = EINTR;
			return -1;
		}
		fds[0].revents = POLLIN;
		return 1;
	}
	if (getenv("FM_TEST_SIGNAL")) {
		raise(SIGTERM);
		errno = EINTR;
		return -1;
	}
	if (getenv("FM_TEST_SERVICE_GONE")) {
		fds[0].revents = POLLHUP;
		return 1;
	}
	nanosleep(&delay, NULL);
	return 0;
}

int open(const char *path, int flags, ...)
{
	(void)flags;
	if (strcmp(path, "/dev/radio0")) {
		errno = ENOENT;
		return -1;
	}
	fputs("UNEXPECTED_RADIO_OPEN\n", stderr);
	errno = EACCES;
	return -1;
}

int close(int fd)
{
	if (fd == 18)
		fputs("LEASE_CLOSE\n", stderr);
	return 0;
}
