/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "ipc/mre-control.h"
#include "ipc/mre-ipc.h"

#include <assert.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static void literal_and_invalid(void)
{
	static const uint8_t expected[] = {
		0x92, 1,   0,	1,   0,	   0,	 0,    0,    0,
		0,    0,   0,	0,   0x48, 'h',	 't',  't',  'p',
		':',  '/', '/', 'x', 0x40, 0x40, 0x40, 0x40, 0x40,
	};
	struct mre_http_request request = {
		.id = 1,
		.operation = MRE_HTTP_START,
		.method = 1,
		.url = "http://x",
	};
	struct mre_http_request decoded;
	struct mre_http_meta meta;

	assert(mre_http_encode_request(&meta, &request));
	assert(meta.length == sizeof(expected) &&
	       !memcmp(meta.bytes, expected, sizeof(expected)));
	assert(mre_http_decode_request(&meta, &decoded));
	assert(decoded.id == 1 && !strcmp(decoded.url, "http://x"));
	meta.bytes[14] = 0;
	assert(!mre_http_decode_request(&meta, &decoded));
	meta.bytes[14] = 'h';
	meta.bytes[meta.length++] = 0;
	assert(!mre_http_decode_request(&meta, &decoded));
	meta.length = sizeof(meta.bytes) + 1;
	assert(!mre_http_decode_request(&meta, &decoded));
	request.body_bytes = MRE_HTTP_CHUNK_BYTES + 1;
	assert(!mre_http_encode_request(&meta, &request));
	request = (struct mre_http_request){ .id = 1,
					     .operation = MRE_HTTP_CONTINUE };
	assert(mre_http_encode_request(&meta, &request));
	assert(mre_http_decode_request(&meta, &decoded));
	assert(decoded.id == 1 && decoded.operation == MRE_HTTP_CONTINUE);
}

static void response_example(void)
{
	static const uint8_t expected[] = {
		0x8d, 1, 3, 0x20, 0x18, 200, 2, 0x18, 50, 0x1a, 0, 1,
		0,    0, 1, 0x44, 127,	0,   0, 1,    4,  0x40, 0, 0,
	};
	struct mre_http_response source = {
		.id = 1,
		.event = MRE_HTTP_PROGRESS,
		.transport = -1,
		.status = 200,
		.progress = 2,
		.percent = 50,
		.content_length = 65536,
		.encrypted = 1,
		.address = { 127, 0, 0, 1 },
		.address_bytes = 4,
	};
	struct mre_http_response decoded;
	struct mre_http_meta meta;

	assert(mre_http_encode_response(&meta, &source));
	assert(meta.length == sizeof(expected) &&
	       !memcmp(meta.bytes, expected, sizeof(expected)));
	assert(mre_http_decode_response(&meta, &decoded));
	assert(decoded.transport == -1 && decoded.status == 200 &&
	       decoded.event == MRE_HTTP_PROGRESS &&
	       decoded.content_length == 65536 && decoded.address_bytes == 4);
	meta.length--;
	assert(!mre_http_decode_response(&meta, &decoded));
	source = (struct mre_http_response){ .id = 1,
					     .event = MRE_HTTP_NEED_UPLOAD };
	assert(mre_http_encode_response(&meta, &source));
	assert(mre_http_decode_response(&meta, &decoded));
	assert(decoded.event == MRE_HTTP_NEED_UPLOAD &&
	       decoded.body_bytes == 0);
	source.event = MRE_HTTP_DONE;
	assert(mre_http_encode_response(&meta, &source));
	assert(mre_http_decode_response(&meta, &decoded));
	assert(decoded.event == MRE_HTTP_DONE && decoded.body_bytes == 0);
}

static void send_record(int fd, enum mre_control_side side,
			struct mre_control_message message)
{
	uint8_t bytes[MRE_CONTROL_FRAME_BYTES];
	size_t length =
		mre_control_encode(&message, side, bytes, sizeof(bytes));

	assert(length);
	/* Deliberately split the header and body across writes. */
	assert(write(fd, bytes, 1) == 1);
	assert(write(fd, bytes + 1, length - 1) == (ssize_t)(length - 1));
}

static void fragmented_control(void)
{
	static const uint8_t record[] = { 3, 0, 0x82, 23, 1 };
	struct mre_control_reader reader = { 0 };
	struct mre_control_message message;
	int fds[2];

	assert(pipe2(fds, O_NONBLOCK) == 0);
	assert(write(fds[1], record, 1) == 1);
	assert(mre_control_read(&reader, fds[0], MRE_CONTROL_ENGINE,
				&message) == MRE_CONTROL_WAIT);
	assert(write(fds[1], record + 1, sizeof(record) - 1) ==
	       (ssize_t)(sizeof(record) - 1));
	assert(mre_control_read(&reader, fds[0], MRE_CONTROL_ENGINE,
				&message) == MRE_CONTROL_MESSAGE);
	assert(message.opcode == MRE_CONTROL_HTTP_REQUEST &&
	       message.http_id == 1);
	assert(close(fds[0]) == 0 && close(fds[1]) == 0);
}

static void segmented_exchange(void)
{
	struct mre_shared *shared = mmap(NULL, sizeof(*shared),
					 PROT_READ | PROT_WRITE,
					 MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	int up[2], down[2];

	assert(shared != MAP_FAILED && pipe(up) == 0 && pipe(down) == 0);
	pid_t child = fork();

	assert(child >= 0);
	if (!child) {
		struct mre_control_reader reader = { 0 };
		struct mre_control_message message;
		struct mre_http_request request;
		struct mre_http_meta meta;

		assert(close(up[1]) == 0 && close(down[0]) == 0);
		for (unsigned i = 0; i < 2; ++i) {
			assert(mre_control_read(&reader, up[0],
						MRE_CONTROL_ENGINE, &message) ==
			       MRE_CONTROL_MESSAGE);
			assert(message.opcode == MRE_CONTROL_HTTP_REQUEST &&
			       message.http_id == 1);
			__atomic_thread_fence(__ATOMIC_ACQUIRE);
			memcpy(&meta, &shared->http_request_meta, sizeof(meta));
			assert(mre_http_decode_request(&meta, &request));
			assert(request.id == 1 &&
			       request.operation ==
				       (i ? MRE_HTTP_UPLOAD : MRE_HTTP_START) &&
			       request.body_bytes == MRE_HTTP_CHUNK_BYTES);
			for (size_t j = 0; j < request.body_bytes; ++j)
				assert(shared->http_request_body[j] ==
				       (uint8_t)(i + 1));
			const uint8_t accepted[] = { 4,	 0, 0x83,
						     12, 1, i ? 0x23 : 0 };
			assert(write(down[1], accepted, sizeof(accepted)) ==
			       sizeof(accepted));
		}
		for (unsigned i = 0; i < 2; ++i) {
			struct mre_http_response response = {
				.id = 1,
				.event = i ? MRE_HTTP_DONE : MRE_HTTP_DATA,
				.status = 200,
				.body_bytes = MRE_HTTP_CHUNK_BYTES,
			};
			assert(mre_http_encode_response(
				&shared->http_response_meta, &response));
			memset(shared->http_response_body, (int)(3 + i),
			       MRE_HTTP_CHUNK_BYTES);
			__atomic_thread_fence(__ATOMIC_RELEASE);
			send_record(down[1], MRE_CONTROL_FRONTEND,
				    (struct mre_control_message){
					    .opcode = MRE_CONTROL_HTTP_RESPONSE,
					    .http_id = 1,
				    });
			assert(mre_control_read(&reader, up[0],
						MRE_CONTROL_ENGINE, &message) ==
			       MRE_CONTROL_MESSAGE);
			assert(message.opcode == MRE_CONTROL_HTTP_CONSUMED &&
			       message.http_id == 1);
		}
		_exit(0);
	}
	assert(close(up[0]) == 0 && close(down[1]) == 0);
	struct mre_control_reader reader = { 0 };
	struct mre_control_message message;
	struct mre_http_meta meta;

	for (unsigned i = 0; i < 2; ++i) {
		struct mre_http_request request = {
			.id = 1,
			.operation = i ? MRE_HTTP_UPLOAD : MRE_HTTP_START,
			.method = 2,
			.body_bytes = MRE_HTTP_CHUNK_BYTES,
			.more_upload = !i,
			.upload_size = 2 * MRE_HTTP_CHUNK_BYTES,
			.url = "https://example.org",
		};
		assert(mre_http_encode_request(&shared->http_request_meta,
					       &request));
		memset(shared->http_request_body, (int)(i + 1),
		       MRE_HTTP_CHUNK_BYTES);
		__atomic_thread_fence(__ATOMIC_RELEASE);
		send_record(up[1], MRE_CONTROL_ENGINE,
			    (struct mre_control_message){
				    .opcode = MRE_CONTROL_HTTP_REQUEST,
				    .http_id = 1,
			    });
		assert(mre_control_read(&reader, down[0], MRE_CONTROL_FRONTEND,
					&message) == MRE_CONTROL_MESSAGE);
		assert(message.opcode == MRE_CONTROL_HTTP_ACCEPTED &&
		       message.http_accepted.id == 1 &&
		       message.http_accepted.result == (i ? -4 : 0));
	}
	for (unsigned i = 0; i < 2; ++i) {
		struct mre_http_response response;

		assert(mre_control_read(&reader, down[0], MRE_CONTROL_FRONTEND,
					&message) == MRE_CONTROL_MESSAGE);
		assert(message.opcode == MRE_CONTROL_HTTP_RESPONSE &&
		       message.http_id == 1);
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		memcpy(&meta, &shared->http_response_meta, sizeof(meta));
		assert(mre_http_decode_response(&meta, &response));
		assert(response.id == 1 &&
		       response.body_bytes == MRE_HTTP_CHUNK_BYTES &&
		       response.event == (i ? MRE_HTTP_DONE : MRE_HTTP_DATA));
		for (size_t j = 0; j < response.body_bytes; ++j)
			assert(shared->http_response_body[j] ==
			       (uint8_t)(3 + i));
		send_record(up[1], MRE_CONTROL_ENGINE,
			    (struct mre_control_message){
				    .opcode = MRE_CONTROL_HTTP_CONSUMED,
				    .http_id = 1,
			    });
	}
	int status;

	assert(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
	       WEXITSTATUS(status) == 0);
	assert(close(up[1]) == 0 && close(down[0]) == 0);
	assert(munmap(shared, sizeof(*shared)) == 0);
}

int main(void)
{
	literal_and_invalid();
	response_example();
	fragmented_control();
	segmented_exchange();
	return 0;
}
