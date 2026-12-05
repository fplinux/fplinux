/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "ipc/mre-control.h"
#include "ipc/mre-ipc.h"

#include <assert.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static void request_example(void)
{
	static const uint8_t expected[] = {
		0x8e, 1,    16,	  1,	0x20, 0,    0,	  0,	2,
		4,    0x85, 1,	  0,	0x50, 0,    0,	  0,	0,
		0,    0,    0,	  0,	0,    0,    0,	  0,	0,
		0,    0,    0,	  0,	0,    0x83, 1,	  2,	4,
		0x1b, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
		0x40, 0x83, 0x26, 0x19, 0x12, 0x34, 0x19, 0xab, 0xcd,
	};
	struct mre_socket_request original = {
		.sequence = 1,
		.operation = MRE_SOCKET_SET_OPTION,
		.kind = MRE_SOCKET_BSD,
		.handle = -1,
		.option = 2,
		.length = 4,
		.option_value = { -7, 0x1234, 0xabcd },
		.address.family = MRE_SOCKET_IPV6,
		.select = { 1, 2, 4 },
		.timeout_ms = UINT64_MAX,
	};
	struct mre_socket_request decoded = { 0 };
	struct mre_socket_meta meta;

	assert(mre_socket_encode_request(&meta, &original));
	assert(meta.length == sizeof(expected));
	assert(!memcmp(meta.bytes, expected, sizeof(expected)));
	memset(decoded.data, 0xa5, sizeof(decoded.data));
	assert(mre_socket_decode_request(&meta, &decoded));
	assert(decoded.sequence == 1 &&
	       decoded.operation == MRE_SOCKET_SET_OPTION);
	assert(decoded.handle == -1 && decoded.timeout_ms == UINT64_MAX);
	assert(decoded.address.family == MRE_SOCKET_IPV6);
	assert(decoded.select.read == 1 && decoded.select.write == 2 &&
	       decoded.select.except == 4);
	assert(decoded.option_value.scalar == -7 &&
	       decoded.option_value.linger_on == 0x1234 &&
	       decoded.option_value.linger_seconds == 0xabcd);
	assert(decoded.data[0] == 0xa5 &&
	       decoded.data[sizeof(decoded.data) - 1] == 0xa5);
	meta.bytes[meta.length++] = 0;
	assert(!mre_socket_decode_request(&meta, &decoded));
}

static void address_and_payload(void)
{
	struct mre_socket_request source = {
		.sequence = 17,
		.operation = MRE_SOCKET_TLS,
		.kind = MRE_SOCKET_LEGACY_TLS,
		.handle = 2147483647,
		.length = MRE_SOCKET_DATA_BYTES,
		.timeout_ms = UINT64_MAX - 1,
		.address = { .family = MRE_SOCKET_IPV6,
			     .port = 65535,
			     .flow_info = UINT32_MAX,
			     .scope = 42 },
		.host = "example.org",
	};
	struct mre_socket_request target = { 0 };
	struct mre_socket_meta meta;

	for (size_t i = 0; i < sizeof(source.address.bytes); ++i)
		source.address.bytes[i] = i;
	assert(mre_socket_encode_request(&meta, &source));
	assert(mre_socket_decode_request(&meta, &target));
	assert(target.length == MRE_SOCKET_DATA_BYTES);
	assert(target.handle == source.handle &&
	       target.timeout_ms == UINT64_MAX - 1);
	assert(!strcmp(target.host, "example.org"));
	assert(target.address.family == MRE_SOCKET_IPV6 &&
	       target.address.port == 65535 &&
	       target.address.flow_info == UINT32_MAX &&
	       target.address.scope == 42 &&
	       !memcmp(target.address.bytes, source.address.bytes, 16));
}

static void reply_and_dns(void)
{
	struct mre_socket_response source = {
		.sequence = 22,
		.length = 5,
		.result = -1,
		.error = -15,
		.address = { .family = MRE_SOCKET_IPV4,
			     .port = 1234,
			     .bytes = { 127, 0, 0, 1 } },
		.select = { 1, 8, 16 },
		.option_value = { -2147483647, 1, 65535 },
	};
	struct mre_socket_response target = { 0 };
	struct mre_socket_meta meta;

	source.dns[4].family = MRE_SOCKET_IPV6;
	source.dns[4].bytes[15] = 1;
	source.dns[4].scope = 7;
	assert(mre_socket_encode_response(&meta, &source));
	memset(target.data, 0x5a, sizeof(target.data));
	assert(mre_socket_decode_response(&meta, &target));
	assert(target.sequence == 22 && target.length == 5 &&
	       target.result == -1 && target.error == -15);
	assert(target.address.port == 1234 && target.address.bytes[0] == 127);
	assert(target.select.read == 1 && target.select.write == 8 &&
	       target.select.except == 16);
	assert(target.dns[4].family == MRE_SOCKET_IPV6 &&
	       target.dns[4].bytes[15] == 1 && target.dns[4].scope == 7);
	assert(target.option_value.scalar == -2147483647 &&
	       target.option_value.linger_on == 1 &&
	       target.option_value.linger_seconds == 65535);
	static const uint8_t option_literal[] = {
		0x83, 0x3a, 0x7f, 0xff, 0xff, 0xfe, 1, 0x19, 0xff, 0xff,
	};
	assert(meta.length >= sizeof(option_literal) &&
	       !memcmp(meta.bytes + meta.length - sizeof(option_literal),
		       option_literal, sizeof(option_literal)));
	assert(target.data[0] == 0x5a);
	meta.length--;
	assert(!mre_socket_decode_response(&meta, &target));
}

static void shared_pipe_exchange(void)
{
	struct mre_shared *shared = mmap(NULL, sizeof(*shared),
					 PROT_READ | PROT_WRITE,
					 MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	int request_pipe[2], reply_pipe[2];

	assert(shared != MAP_FAILED && pipe(request_pipe) == 0 &&
	       pipe(reply_pipe) == 0);
	pid_t child = fork();

	assert(child >= 0);
	if (!child) {
		struct mre_control_reader reader = { 0 };
		struct mre_control_message message;
		struct mre_socket_request request = { 0 };
		struct mre_socket_meta meta;
		struct mre_socket_response reply = {
			.sequence = 71,
			.length = 3,
			.result = 3,
			.address = { .family = MRE_SOCKET_IPV6, .scope = 17 },
		};
		uint8_t record[MRE_CONTROL_FRAME_BYTES];

		assert(close(request_pipe[1]) == 0 &&
		       close(reply_pipe[0]) == 0);
		assert(mre_control_read(&reader, request_pipe[0],
					MRE_CONTROL_ENGINE,
					&message) == MRE_CONTROL_MESSAGE);
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		assert(message.opcode == MRE_CONTROL_SOCKET_REQUEST &&
		       message.sequence == 71);
		memcpy(&meta, &shared->socket_request_meta, sizeof(meta));
		assert(mre_socket_decode_request(&meta, &request));
		assert(request.sequence == 71 && request.length == 3 &&
		       request.timeout_ms == UINT64_MAX);
		assert(!memcmp(shared->socket_request_data, "\0ab", 3));
		assert(mre_socket_encode_response(&shared->socket_response_meta,
						  &reply));
		memcpy(shared->socket_response_data, "z\0q", 3);
		__atomic_thread_fence(__ATOMIC_RELEASE);
		size_t length = mre_control_encode(
			&(struct mre_control_message){
				.opcode = MRE_CONTROL_SOCKET_REPLY,
				.sequence = 71,
			},
			MRE_CONTROL_FRONTEND, record, sizeof(record));
		assert(length &&
		       write(reply_pipe[1], record, length) == (ssize_t)length);
		_exit(0);
	}
	assert(close(request_pipe[0]) == 0 && close(reply_pipe[1]) == 0);
	struct mre_socket_request request = {
		.sequence = 71,
		.operation = MRE_SOCKET_SENDTO,
		.kind = MRE_SOCKET_LEGACY_UDP,
		.length = 3,
		.timeout_ms = UINT64_MAX,
	};
	struct mre_socket_response response = { 0 };
	struct mre_socket_meta meta;
	struct mre_control_reader reader = { 0 };
	struct mre_control_message message;
	uint8_t record[MRE_CONTROL_FRAME_BYTES];

	assert(mre_socket_encode_request(&shared->socket_request_meta,
					 &request));
	memcpy(shared->socket_request_data, "\0ab", 3);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	size_t length = mre_control_encode(
		&(struct mre_control_message){
			.opcode = MRE_CONTROL_SOCKET_REQUEST,
			.sequence = 71,
		},
		MRE_CONTROL_ENGINE, record, sizeof(record));
	assert(length &&
	       write(request_pipe[1], record, length) == (ssize_t)length);
	assert(mre_control_read(&reader, reply_pipe[0], MRE_CONTROL_FRONTEND,
				&message) == MRE_CONTROL_MESSAGE);
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	assert(message.opcode == MRE_CONTROL_SOCKET_REPLY &&
	       message.sequence == request.sequence);
	memcpy(&meta, &shared->socket_response_meta, sizeof(meta));
	assert(mre_socket_decode_response(&meta, &response));
	assert(response.sequence == request.sequence && response.length == 3 &&
	       response.result == 3 && response.address.scope == 17);
	assert(!memcmp(shared->socket_response_data, "z\0q", 3));
	int status;

	assert(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
	       WEXITSTATUS(status) == 0);
	assert(close(request_pipe[1]) == 0 && close(reply_pipe[0]) == 0);
	assert(munmap(shared, sizeof(*shared)) == 0);
}

int main(void)
{
	request_example();
	address_and_payload();
	reply_and_dns();
	shared_pipe_exchange();
	return 0;
}
