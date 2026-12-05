/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_RESOLVER_WIRE_H
#define FPLINUX_PM_RESOLVER_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <netinet/in.h>

#define RESOLVER_ADDRESSES 32
/* 32 maximum-size IPv6 entries, with room for CBOR headers. */
#define RESOLVER_WIRE_MAX 1024

struct network_address {
	union {
		struct sockaddr sa;
		struct sockaddr_in ipv4;
		struct sockaddr_in6 ipv6;
	} socket;
	socklen_t length;
};

struct resolver_result {
	int count;
	struct network_address addresses[RESOLVER_ADDRESSES];
};

struct resolver_wire_input {
	uint8_t bytes[RESOLVER_WIRE_MAX + 1];
	size_t length;
};

/* -1: read error or oversized reply, 0: wait for more, 1: EOF. */
int resolver_wire_read(int fd, struct resolver_wire_input *input);
bool resolver_wire_encode(const struct resolver_result *result, uint8_t *buffer,
			  size_t capacity, size_t *length);
bool resolver_wire_decode(const uint8_t *buffer, size_t length,
			  struct resolver_result *result);

#endif
