/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "ipc/mre-ipc.h"
#include "brokers/vfs-broker.h"

#include <assert.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static struct mre_vfs_response exchange(struct mre_shared *shared,
					struct mre_vfs *broker,
					struct mre_vfs_request *request,
					uint32_t sequence)
{
	struct mre_vfs_request decoded;
	struct mre_vfs_response broker_response, response;

	assert(mre_vfs_request_write(shared, request, sequence));
	__atomic_thread_fence(__ATOMIC_RELEASE);
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	assert(mre_vfs_request_read(shared, &decoded));
	assert(decoded.sequence == sequence);
	mre_vfs_dispatch(broker, &decoded, &broker_response);
	assert(mre_vfs_response_write(shared, &broker_response));
	__atomic_thread_fence(__ATOMIC_RELEASE);
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	assert(mre_vfs_response_read(shared, &response));
	assert(response.sequence == sequence);
	return response;
}

int main(int argc, char **argv)
{
	assert(argc == 4);
	struct mre_shared *shared = mmap(NULL, sizeof(*shared),
					 PROT_READ | PROT_WRITE,
					 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	assert(shared != MAP_FAILED);
	int executable = open(argv[1], O_RDONLY | O_DIRECTORY);
	int private = open(argv[2], O_RDONLY | O_DIRECTORY);
	int state = open(argv[3], O_RDONLY | O_DIRECTORY);
	assert(executable >= 0 && private >= 0 && state >= 0);
	struct mre_vfs *broker =
		mre_vfs_create(executable, private, state, 65536);
	assert(broker);

	struct mre_vfs_request request = {
		.operation = MRE_VFS_OPEN,
		.mode = 4,
		.path = "C:\\save",
	};
	struct mre_vfs_response response =
		exchange(shared, broker, &request, 1);
	assert(!response.error && response.result > 0);
	int handle = response.result;
	request = (struct mre_vfs_request){
		.operation = MRE_VFS_WRITE,
		.handle = handle,
		.bytes = 3,
		.data = { 'x', 0, 'y' },
	};
	response = exchange(shared, broker, &request, 2);
	assert(!response.error && response.count == 3);
	request = (struct mre_vfs_request){
		.operation = MRE_VFS_SEEK,
		.handle = handle,
		.base = 1,
	};
	assert(!exchange(shared, broker, &request, 3).error);
	request = (struct mre_vfs_request){
		.operation = MRE_VFS_READ,
		.handle = handle,
		.bytes = 3,
	};
	response = exchange(shared, broker, &request, 4);
	assert(!response.error && response.count == 3 &&
	       !memcmp(response.data, "x\0y", 3));
	request.operation = MRE_VFS_CLOSE;
	assert(!exchange(shared, broker, &request, 5).error);
	request.operation = MRE_VFS_READ;
	assert(exchange(shared, broker, &request, 6).error != 0);

	static const uint8_t audio_literal[] = {
		0x8b, 1, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0x22,
	};
	struct mre_audio_request audio = {
		.sequence = 1,
		.operation = MRE_AUDIO_VOLUME,
		.volume = -3,
	};
	struct mre_audio_request decoded_audio;
	assert(mre_audio_request_write(shared, &audio));
	assert(shared->audio_request_meta[0] == sizeof(audio_literal) &&
	       shared->audio_request_meta[1] == 0 &&
	       !memcmp(shared->audio_request_meta + 2, audio_literal,
		       sizeof(audio_literal)));
	assert(mre_audio_request_read(shared, &decoded_audio));
	assert(decoded_audio.sequence == 1 && decoded_audio.volume == -3);
	audio = (struct mre_audio_request){
		.sequence = 2,
		.operation = MRE_AUDIO_WRITE,
		.handle = 9,
		.offset = 4096,
		.bytes = 4096,
	};
	memset(audio.data, 0xa5, sizeof(audio.data));
	assert(mre_audio_request_write(shared, &audio));
	assert(mre_audio_request_read(shared, &decoded_audio));
	assert(decoded_audio.sequence == 2 && decoded_audio.handle == 9 &&
	       decoded_audio.offset == 4096 && decoded_audio.bytes == 4096 &&
	       !memcmp(decoded_audio.data, audio.data, sizeof(audio.data)));
	struct mre_audio_response reply = { .sequence = 1, .result = -1 }, out;
	assert(mre_audio_response_write(shared, &reply));
	assert(mre_audio_response_read(shared, &out));
	assert(out.sequence == 1 && out.result == -1);
	shared->audio_request_meta[0] = 255;
	assert(!mre_audio_request_read(shared, &decoded_audio));
	static const uint8_t vfs_literal[] = {
		0x8a, 1, 3, 0x20, 0, 0, 0, 3, 0, 0x40, 0x40,
	};
	request = (struct mre_vfs_request){
		.operation = MRE_VFS_READ,
		.handle = -1,
		.bytes = 3,
	};
	assert(mre_vfs_request_write(shared, &request, 1));
	assert(shared->vfs_request_meta[0] == sizeof(vfs_literal) &&
	       shared->vfs_request_meta[1] == 0 &&
	       !memcmp(shared->vfs_request_meta + 2, vfs_literal,
		       sizeof(vfs_literal)));

	mre_vfs_destroy(broker);
	assert(close(executable) == 0 && close(private) == 0 &&
	       close(state) == 0);
	assert(munmap(shared, sizeof(*shared)) == 0);
	return 0;
}
