/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "ipc/mre-ipc.h"

#include <assert.h>
#include <string.h>
#include <sys/mman.h>

int main(void)
{
	struct mre_shared *shared = mmap(NULL, sizeof(*shared),
					 PROT_READ | PROT_WRITE,
					 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	assert(shared != MAP_FAILED);
	static const uint8_t startup_example[] = {
		0x87, 0x44, 'E', ':', '\\', 'a',  0x42, 'r',  'u',  0x18,
		240,  0x19, 1,	 64,  3,    0xf5, 0x19, 0x7d, 0x00,
	};
	struct mre_startup startup = {
		.exec_path = "E:\\a", .input_locale = "ru",
		.width = 240, .height = 320,
		.http_available = MRE_HTTP_AVAILABLE | MRE_HTTPS_AVAILABLE,
		.camera_available = true, .media_bytes = 32000,
	}, startup_out;
	assert(mre_startup_write(shared, &startup));
	assert(shared->startup_meta[0] == sizeof(startup_example) &&
	       !memcmp(shared->startup_meta + 2, startup_example,
		       sizeof(startup_example)));
	memcpy(shared->startup_meta + 2, startup_example,
	       sizeof(startup_example));
	assert(mre_startup_read(shared, &startup_out));
	assert(!strcmp(startup_out.exec_path, "E:\\a") &&
	       !strcmp(startup_out.input_locale, "ru") &&
	       startup_out.width == 240 && startup_out.height == 320 &&
	       startup_out.http_available == 3 &&
	       startup_out.camera_available &&
	       startup_out.media_bytes == 32000);
	for (uint32_t flags = 0; flags <= 3; ++flags) {
		startup.http_available = flags;
		assert(mre_startup_write(shared, &startup));
		assert(mre_startup_read(shared, &startup_out));
		assert(startup_out.http_available == flags);
	}
	startup.http_available = 4;
	assert(!mre_startup_write(shared, &startup));
	memcpy(shared->startup_meta + 2, startup_example,
	       sizeof(startup_example));
	shared->startup_meta[0] = sizeof(startup_example);
	shared->startup_meta[1] = 0;
	shared->startup_meta[2 + 14] = 4;
	assert(!mre_startup_read(shared, &startup_out));
	memcpy(shared->startup_meta + 2, startup_example,
	       sizeof(startup_example));
	shared->startup_meta[2 + 15] = 1;
	assert(!mre_startup_read(shared, &startup_out));
	memcpy(shared->startup_meta + 2, startup_example,
	       sizeof(startup_example));
	shared->startup_meta[1 + sizeof(startup_example)] = 1;
	assert(!mre_startup_read(shared, &startup_out));
	startup.http_available = 3;
	startup.media_bytes = 3;
	assert(!mre_startup_write(shared, &startup));
	startup.media_bytes = 32002;
	assert(!mre_startup_write(shared, &startup));
	shared->startup_meta[0] = 255;
	shared->startup_meta[1] = 255;
	assert(!mre_startup_read(shared, &startup_out));

	struct mre_editor_request editor = {
		.bytes = 3, .max_shorts = 32, .method = 8,
		.title = "Имя",
	}, editor_out;
	assert(mre_editor_request_write(shared, &editor));
	assert(mre_editor_request_read(shared, &editor_out));
	assert(editor_out.bytes == 3 && editor_out.max_shorts == 32 &&
	       editor_out.method == 8 && !strcmp(editor_out.title, "Имя"));
	assert(mre_editor_reply_write(shared, 98304));
	uint32_t bytes;
	assert(mre_editor_reply_read(shared, &bytes) && bytes == 98304);
	assert(!mre_editor_reply_write(shared, 98305));
	unsigned char copied[8];

	memcpy(shared->editor_data, "a\xd1\x8f", 4);
	assert(mre_editor_text_copy(shared, 3, 2, copied, sizeof(copied)));
	memset(shared->editor_data, 'x', 4);
	assert(!strcmp((const char *)copied, "a\xd1\x8f"));
	assert(!mre_editor_text_copy(shared, 3, 2, copied, sizeof(copied)));
	memcpy(shared->editor_data, "a\xd1\x8f", 4);
	assert(!mre_editor_text_copy(shared, 3, 1, copied, sizeof(copied)));
	assert(!mre_editor_text_copy(shared, 3, 2, copied, 3));
	memcpy(shared->editor_data, "\xff", 2);
	assert(!mre_editor_text_copy(shared, 1, 2, copied, sizeof(copied)));
	editor.title[0] = (char)0xff;
	assert(!mre_editor_request_write(shared, &editor));

	struct mre_selector_request selector = { .type = 2,
						 .folder = "E:\\Docs" };
	struct mre_selector_request selector_out;
	assert(mre_selector_write(shared, &selector));
	assert(mre_selector_read(shared, &selector_out));
	assert(selector_out.type == 2 &&
	       !strcmp(selector_out.folder, "E:\\Docs"));

	struct mre_document_metadata document = {
		.bytes = MRE_FILE_BYTES, .path = "E:\\image.jpg",
	}, document_out;
	assert(mre_document_write(shared, &document));
	assert(mre_document_read(shared, &document_out));
	assert(document_out.bytes == MRE_FILE_BYTES &&
	       !strcmp(document_out.path, "E:\\image.jpg"));
	document.bytes++;
	assert(!mre_document_write(shared, &document));
	assert(munmap(shared, sizeof(*shared)) == 0);
	return 0;
}
