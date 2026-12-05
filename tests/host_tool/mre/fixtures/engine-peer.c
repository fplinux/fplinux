/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "ipc/mre-ipc.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <tinycbor/cbor.h>
#include <unistd.h>

enum parent_opcode {
	PARENT_KEY = 1,
	PARENT_PEN = 2,
	PARENT_VISIBILITY = 3,
	PARENT_ACK = 4,
	PARENT_INPUT_DONE = 5,
	PARENT_INPUT_CANCEL = 6,
	PARENT_SELECT_CANCEL = 8,
	PARENT_SNAPSHOT_DONE = 10,
};

struct parent_message {
	CborParser parser;
	CborValue args;
	uint64_t opcode;
	size_t fields;
	uint8_t body[517];
};

static const uint8_t display[] = { 7, 0, 0x83, 16, 0x18, 240, 0x19, 1, 64 };
static const uint8_t first_frame[] = { 3, 0, 0x82, 17, 1 };
static const uint8_t interactive_frame[] = {
	7, 0,	 0x83, 16,   0x18, 240, 0x19, 1,  64, 3,
	0, 0x82, 18,   0xf5, 3,	   0,	0x82, 17, 1,
};
static const uint8_t display_and_frame[] = {
	7, 0, 0x83, 16, 0x18, 240, 0x19, 1, 64, 3, 0, 0x82, 17, 1,
};
static const uint8_t end[] = { 3, 0, 0x81, 0x18, 27 };

static void send_bytes(const uint8_t *data, size_t bytes)
{
	assert(write(STDOUT_FILENO, data, bytes) == (ssize_t)bytes);
}

static bool read_bytes(uint8_t *data, size_t bytes)
{
	size_t done = 0;

	while (done < bytes) {
		ssize_t count = read(STDIN_FILENO, data + done, bytes - done);

		if (count < 0 && errno == EINTR)
			continue;
		assert(count >= 0);
		if (!count) {
			assert(!done);
			return false;
		}
		done += (size_t)count;
	}
	return true;
}

static bool receive_parent(struct parent_message *message)
{
	CborValue array;
	uint8_t header[2];

	if (!read_bytes(header, sizeof(header)))
		return false;
	size_t length = header[0] + 256U * header[1];

	assert(length <= sizeof(message->body));
	assert(read_bytes(message->body, length));
	assert(!cbor_parser_init(message->body, length, 0, &message->parser,
				 &array));
	assert(!cbor_value_validate(&array, CborValidateCompleteData));
	assert(cbor_value_is_array(&array));
	assert(!cbor_value_get_array_length(&array, &message->fields));
	assert(message->fields > 0);
	--message->fields;
	assert(!cbor_value_enter_container(&array, &message->args));
	assert(cbor_value_is_unsigned_integer(&message->args));
	assert(!cbor_value_get_uint64(&message->args, &message->opcode));
	assert(!cbor_value_advance_fixed(&message->args));
	return true;
}

static int64_t take_int(CborValue *args)
{
	int64_t value;

	assert(cbor_value_is_integer(args));
	assert(!cbor_value_get_int64_checked(args, &value));
	assert(!cbor_value_advance_fixed(args));
	return value;
}

static void check_frame_ack(const struct parent_message *message)
{
	CborValue args = message->args;

	assert(message->opcode == PARENT_ACK && message->fields == 1);
	assert(take_int(&args) == 1);
}

static void record_key(const char *path, const struct parent_message *message)
{
	FILE *output = fopen(path, "a");
	CborValue args = message->args;
	int64_t event = take_int(&args);

	assert(output);
	switch (message->opcode) {
	case PARENT_KEY: {
		assert(message->fields == 3);
		int64_t code = take_int(&args);
		uint64_t time_ms;

		assert(cbor_value_is_unsigned_integer(&args));
		assert(!cbor_value_get_uint64(&args, &time_ms));
		fprintf(output, "KEY\t%" PRId64 "\t%" PRId64 "\n", event, code);
		break;
	}
	case PARENT_PEN: {
		assert(message->fields == 3);
		int64_t x = take_int(&args);
		int64_t y = take_int(&args);

		fprintf(output, "PEN\t%" PRId64 "\t%" PRId64 "\t%" PRId64 "\n",
			event, x, y);
		break;
	}
	default:
		assert(false);
	}
	assert(fclose(output) == 0);
}

/* A slow step goes on once the test creates the file that path names. */
static void wait_file(const char *path)
{
	assert(path);
	while (access(path, F_OK) < 0) {
		assert(errno == ENOENT);
		usleep(1000);
	}
}

static void record(char kind, char program)
{
	const char *path = getenv("FPLINUX_MRE_ENGINE_RECORD");
	FILE *output = fopen(path, "a");

	assert(output);
	fprintf(output, "%c %c %ld\n", kind, program, (long)getpid());
	assert(fclose(output) == 0);
}

static void check_snapshot(struct mre_shared *shared, char program)
{
	static const char expected_path[] = "E:\\файл.txt";
	static const uint8_t snapshot[] = {
		18,   0,    0x82, 22,	0x4f, 'E',  ':', '\\', 0xd1, 0x84,
		0xd0, 0xb0, 0xd0, 0xb9, 0xd0, 0xbb, '.', 't',  'x',  't',
	};
	struct parent_message reply;

	send_bytes(snapshot, 1);
	send_bytes(snapshot + 1, 6);
	send_bytes(snapshot + 7, sizeof(snapshot) - 7);
	assert(receive_parent(&reply));
	assert(reply.opcode == PARENT_SNAPSHOT_DONE && reply.fields == 0);
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	struct mre_document_metadata document;

	assert(mre_document_read(shared, &document));
	assert(!strcmp(document.path, expected_path));
	assert(document.bytes == 4);
	assert(!memcmp(shared->file_data, "\x00\x0a\x89\xff", 4));
	record('Q', program);
}

int main(int argc, char **argv)
{
	char program;
	struct parent_message parent;
	int required = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;

	assert(argc == 3 && !strcmp(argv[1], "/proc/self/fd/4"));
	assert((fcntl(4, F_GET_SEALS) & required) == required);
	assert(pread(4, &program, 1, 0) == 1);
	if (!strcmp(argv[2], "--validate")) {
		if (program == 'W' || program == 'F')
			wait_file(getenv("FPLINUX_MRE_ENGINE_RELEASE"));
		usleep(75000);
		return program == '-' ? 65 : 0;
	}
	assert(!strcmp(argv[2], "--shared"));
	struct mre_shared *shared = mmap(NULL, sizeof(*shared),
					 PROT_READ | PROT_WRITE, MAP_SHARED, 3,
					 0);
	assert(shared != MAP_FAILED);
	record('S', program);
	if (program == 'A' && getenv("FPLINUX_MRE_CHECK_SNAPSHOT"))
		check_snapshot(shared, program);
	bool first_modal = strchr("ISXEDMRNL", program) != NULL;
	if (first_modal) {
		send_bytes(display, sizeof(display));
		wait_file(getenv("FPLINUX_MRE_ENGINE_RELEASE"));
		if (program == 'S') {
			struct mre_selector_request selector = {
				.folder = "E:\\"
			};

			assert(mre_selector_write(shared, &selector));
		} else {
			struct mre_editor_request editor = {
				.title = "Input expression",
				.bytes = 3,
				.max_shorts = program == 'X' ? -1 : 32,
			};
			memcpy(shared->editor_data, "2+3", 4);
			editor.method = program == 'R' ? 0 :
					program == 'M' ? 1 :
					program == 'N' ? 4 | 8 :
					program == 'L' ? 8 :
							 4;
			assert(mre_editor_request_write(shared, &editor));
		}
		__atomic_thread_fence(__ATOMIC_RELEASE);
		uint8_t modal[] = { 2, 0, 0x81, program == 'S' ? 20 : 19 };

		send_bytes(modal, sizeof(modal));
		if (program == 'E') {
			wait_file(getenv("FPLINUX_MRE_ENGINE_END"));
			record('N', program);
			send_bytes(end, sizeof(end));
			assert(munmap(shared, sizeof(*shared)) == 0);
			return 0;
		}
		while (receive_parent(&parent)) {
			if (parent.opcode == PARENT_INPUT_DONE) {
				const char *expected =
					program == 'D' ? "" :
					program == 'M' ? "2+3\n" :
					program == 'N' ? "2+32а" :
					program == 'L' ? "2+3а" :
							 "2+3";

				__atomic_thread_fence(__ATOMIC_ACQUIRE);
				assert(parent.fields == 0);
				uint32_t bytes;

				assert(mre_editor_reply_read(shared, &bytes));
				assert(bytes == strlen(expected) &&
				       !strcmp((const char *)shared->editor_data,
					       expected));
				record('E', program);
				break;
			}
			if (parent.opcode == PARENT_SELECT_CANCEL ||
			    parent.opcode == PARENT_INPUT_CANCEL) {
				assert(parent.fields == 0);
				record('C', program);
				break;
			}
		}
	}
	if (program == 'W')
		wait_file(getenv("FPLINUX_MRE_ENGINE_END"));
	for (size_t i = 0;
	     i < sizeof(shared->pixels) / sizeof(shared->pixels[0]); ++i)
		shared->pixels[i] = program == 'A' ? 0xf800 : 0x001f;
	shared->frame_sequence = 1;
	__atomic_thread_fence(__ATOMIC_RELEASE);
	if (first_modal)
		send_bytes(first_frame, sizeof(first_frame));
	else if (program == 'T')
		send_bytes(interactive_frame, sizeof(interactive_frame));
	else
		send_bytes(display_and_frame, sizeof(display_and_frame));
	/* Fails once its first frame is acknowledged. */
	if (program == 'F') {
		assert(receive_parent(&parent));
		check_frame_ack(&parent);
		return 3;
	}
	while (receive_parent(&parent)) {
		const char *keys = getenv("FPLINUX_MRE_KEY_RECORD");

		if (keys && (parent.opcode == PARENT_KEY ||
			     parent.opcode == PARENT_PEN))
			record_key(keys, &parent);
		if (parent.opcode == PARENT_ACK)
			check_frame_ack(&parent);
		else if (parent.opcode == PARENT_KEY) {
			CborValue args = parent.args;

			assert(parent.fields == 3);
			if (take_int(&args) == 2)
				record('K', program);
		} else if (parent.opcode == PARENT_VISIBILITY) {
			bool visible;

			assert(parent.fields == 1 &&
			       cbor_value_is_boolean(&parent.args));
			assert(!cbor_value_get_boolean(&parent.args, &visible));
			record(visible ? 'V' : 'H', program);
			if (program == 'P' && !visible) {
				static const uint8_t picture_and_end[] = {
					3, 0, 0x81, 0x18, 26,
					3, 0, 0x81, 0x18, 27,
				};

				record('N', program);
				send_bytes(picture_and_end,
					   sizeof(picture_and_end));
				assert(munmap(shared, sizeof(*shared)) == 0);
				return 0;
			}
		}
	}
	return 0;
}
