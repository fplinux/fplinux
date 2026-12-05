/* SPDX-License-Identifier: GPL-2.0-only */
#include "resolver-wire.h"

#include <arpa/inet.h>
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
	/* [ [4, h'7f000001', 8080], [6, h'fe800000000000000000000000000001', 53, 3] ] */
	static const uint8_t reply[] = {
		0x82, 0x83, 0x04, 0x44, 0x7f, 0, 0, 1, 0x19, 0x1f, 0x90,
		0x84, 0x06, 0x50, 0xfe, 0x80, 0, 0, 0, 0,    0,	   0,
		0,    0,    0,	  0,	0,    0, 0, 1, 0x18, 0x35, 3,
	};
	static const uint8_t empty[] = { 0x80 };
	static const uint8_t extra[] = { 0x80, 0x00 };
	static const uint8_t wrong_type[] = { 0x81, 0x83, 4,   0x64, 'a',
					      'b',  'c',  'd', 0 };
	static const uint8_t bad_port[] = { 0x81, 0x83, 4, 0x44, 1, 2, 3,
					    4,	  0x1a, 0, 1,	 0, 0 };
	static const uint8_t bad_scope[] = { 0x81, 0x84, 6, 0x50, 0, 0,	   0, 0,
					     0,	   0,	 0, 0,	  0, 0,	   0, 0,
					     0,	   0,	 0, 1,	  0, 0x1b, 0, 0,
					     0,	   1,	 0, 0,	  0, 0 };
	static const uint8_t too_many[] = { 0x98, 33 };
	static const uint8_t indefinite[] = { 0x9f, 0xff };
	struct resolver_result decoded, input = { 0 };
	uint8_t encoded[RESOLVER_WIRE_MAX];
	size_t length;
	int pipefd[2];
	struct resolver_wire_input stream = { 0 };

	assert(resolver_wire_decode(reply, sizeof(reply), &decoded));
	assert(decoded.count == 2);
	assert(decoded.addresses[0].socket.ipv4.sin_family == AF_INET);
	assert(ntohs(decoded.addresses[0].socket.ipv4.sin_port) == 8080);
	assert(ntohl(decoded.addresses[0].socket.ipv4.sin_addr.s_addr) ==
	       0x7f000001);
	assert(decoded.addresses[1].socket.ipv6.sin6_family == AF_INET6);
	assert(ntohs(decoded.addresses[1].socket.ipv6.sin6_port) == 53);
	assert(decoded.addresses[1].socket.ipv6.sin6_scope_id == 3);
	assert(decoded.addresses[1].socket.ipv6.sin6_addr.s6_addr[0] == 0xfe);
	assert(decoded.addresses[1].socket.ipv6.sin6_addr.s6_addr[15] == 1);
	assert(resolver_wire_encode(&decoded, encoded, sizeof(encoded),
				    &length));
	assert(length == sizeof(reply) && !memcmp(encoded, reply, length));
	assert(resolver_wire_decode(empty, sizeof(empty), &decoded) &&
	       decoded.count == 0);
	assert(!resolver_wire_decode(extra, sizeof(extra), &decoded));
	assert(!resolver_wire_decode(wrong_type, sizeof(wrong_type), &decoded));
	assert(!resolver_wire_decode(bad_port, sizeof(bad_port), &decoded));
	assert(!resolver_wire_decode(bad_scope, sizeof(bad_scope), &decoded));
	assert(!resolver_wire_decode(too_many, sizeof(too_many), &decoded));
	assert(!resolver_wire_decode(indefinite, sizeof(indefinite), &decoded));
	for (size_t i = 0; i < sizeof(reply); i++)
		assert(!resolver_wire_decode(reply, i, &decoded));
	input.count = RESOLVER_ADDRESSES;
	for (int i = 0; i < input.count; i++) {
		input.addresses[i].socket.ipv6.sin6_family = AF_INET6;
		input.addresses[i].socket.ipv6.sin6_scope_id = UINT32_MAX;
		input.addresses[i].socket.ipv6.sin6_port = htons(UINT16_MAX);
	}
	assert(resolver_wire_encode(&input, encoded, sizeof(encoded), &length));
	assert(resolver_wire_decode(encoded, length, &decoded));
	assert(decoded.count == 32);
	assert(decoded.addresses[31].socket.ipv6.sin6_scope_id == UINT32_MAX);
	input.count++;
	assert(!resolver_wire_encode(&input, encoded, sizeof(encoded),
				     &length));
	assert(pipe(pipefd) == 0);
	assert(fcntl(pipefd[0], F_SETFL, O_NONBLOCK) == 0);
	assert(write(pipefd[1], reply, 4) == 4);
	assert(resolver_wire_read(pipefd[0], &stream) == 0);
	assert(stream.length == 4);
	assert(write(pipefd[1], reply + 4, sizeof(reply) - 4) ==
	       (ssize_t)sizeof(reply) - 4);
	assert(resolver_wire_read(pipefd[0], &stream) == 0);
	assert(close(pipefd[1]) == 0);
	assert(resolver_wire_read(pipefd[0], &stream) == 1);
	assert(resolver_wire_decode(stream.bytes, stream.length, &decoded));
	assert(decoded.count == 2);
	assert(close(pipefd[0]) == 0);
	puts("resolver-wire: passed");
}
