/* SPDX-License-Identifier: 0BSD */
#ifndef FPLINUX_TLS_FD_H
#define FPLINUX_TLS_FD_H

#include <errno.h>
#include <stddef.h>
#include <sys/socket.h>

#include <mbedtls/ssl.h>

static inline int fplinux_tls_fd_send(int fd, const unsigned char *data,
				      size_t size, int fatal_error)
{
	ssize_t count;

	do {
		count = send(fd, data, size, MSG_NOSIGNAL);
	} while (count < 0 && errno == EINTR);
	if (count >= 0)
		return (int)count;
	return errno == EAGAIN || errno == EWOULDBLOCK ?
		       MBEDTLS_ERR_SSL_WANT_WRITE :
		       fatal_error;
}

static inline int fplinux_tls_fd_receive(int fd, unsigned char *data,
					 size_t size, int fatal_error)
{
	ssize_t count;

	do {
		count = recv(fd, data, size, 0);
	} while (count < 0 && errno == EINTR);
	if (count >= 0)
		return (int)count;
	return errno == EAGAIN || errno == EWOULDBLOCK ?
		       MBEDTLS_ERR_SSL_WANT_READ :
		       fatal_error;
}

#endif
