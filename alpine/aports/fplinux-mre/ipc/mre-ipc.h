/* SPDX-License-Identifier: 0BSD */
#ifndef FPLINUX_MRE_IPC_H
#define FPLINUX_MRE_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mre-audio.h"
#include "mre-http.h"
#include "mre-socket.h"
#include "mre-vfs.h"

#define MRE_SHARED_FD 3
#define MRE_ORIGINAL_FD 4
#define MRE_ORIGINAL_PATH "/proc/self/fd/4"
#define MRE_FRAME_WIDTH 240
#define MRE_FRAME_HEIGHT 320
#define MRE_EXECUTABLE_BYTES (8U * 1024U * 1024U)
#define MRE_FILE_BYTES (1024U * 1024U)
#define MRE_FILE_BUDGET (8U * 1024U * 1024U)
#define MRE_EDITOR_UNITS 32768U
#define MRE_EDITOR_BYTES (MRE_EDITOR_UNITS * 3U)
#define MRE_INPUT_LOCALE_BYTES 4U
#define MRE_CAMERA_WIDTH 240U
#define MRE_CAMERA_HEIGHT 240U
#define MRE_CAMERA_BYTES (MRE_CAMERA_WIDTH * MRE_CAMERA_HEIGHT * 2U)
#define MRE_MEDIA_BYTES 32000U

struct mre_startup {
	char exec_path[MRE_VFS_PATH_BYTES];
	char input_locale[MRE_INPUT_LOCALE_BYTES];
	uint32_t width, height;
	uint32_t http_available;
	bool camera_available;
	uint32_t media_bytes;
};

struct mre_editor_request {
	uint32_t bytes;
	int32_t max_shorts, method;
	char title[256];
};

struct mre_selector_request {
	int32_t type;
	char folder[MRE_VFS_PATH_BYTES];
};

struct mre_document_metadata {
	uint32_t bytes;
	char path[MRE_VFS_PATH_BYTES];
};

/* Internal ARM32 parent/engine records. The parent owns files and networking;
 * the engine receives copied data and opaque handles. Every selected VXP is a
 * sealed snapshot. No field grants authority based on executable identity.
 */
struct mre_shared {
	uint8_t startup_meta[300];
	uint32_t frame_sequence;
	uint16_t pixels[MRE_FRAME_WIDTH * MRE_FRAME_HEIGHT];
	uint8_t document_meta[280];
	unsigned char file_data[MRE_FILE_BYTES];
	uint8_t editor_request_meta[280];
	uint8_t editor_reply_meta[16];
	unsigned char editor_data[MRE_EDITOR_BYTES + 1U];
	uint8_t selector_meta[280];
	uint8_t vfs_request_meta[640];
	uint8_t vfs_response_meta[512];
	uint8_t vfs_request_data[MRE_VFS_TRANSFER_BYTES];
	uint8_t vfs_response_data[MRE_VFS_TRANSFER_BYTES];
	struct mre_http_meta http_request_meta;
	struct mre_http_meta http_response_meta;
	char http_request_headers[MRE_HTTP_REQUEST_HEADERS];
	unsigned char http_request_body[MRE_HTTP_CHUNK_BYTES];
	unsigned char http_response_headers[MRE_HTTP_HEADER_BYTES];
	unsigned char http_response_body[MRE_HTTP_CHUNK_BYTES];
	uint8_t audio_request_meta[96];
	uint8_t audio_response_meta[24];
	uint8_t audio_request_data[MRE_AUDIO_CHUNK_BYTES];
	struct mre_socket_meta socket_request_meta;
	struct mre_socket_meta socket_response_meta;
	uint8_t socket_request_data[MRE_SOCKET_DATA_BYTES];
	uint8_t socket_response_data[MRE_SOCKET_DATA_BYTES];
	unsigned char camera_data[MRE_CAMERA_BYTES];
	unsigned char media_data[MRE_MEDIA_BYTES];
};

bool mre_vfs_request_write(struct mre_shared *, const struct mre_vfs_request *,
			   uint32_t sequence);
bool mre_vfs_request_read(const struct mre_shared *, struct mre_vfs_request *);
bool mre_vfs_response_write(struct mre_shared *,
			    const struct mre_vfs_response *);
bool mre_vfs_response_read(const struct mre_shared *,
			   struct mre_vfs_response *);
bool mre_audio_request_write(struct mre_shared *,
			     const struct mre_audio_request *);
bool mre_audio_request_read(const struct mre_shared *,
			    struct mre_audio_request *);
bool mre_audio_response_write(struct mre_shared *,
			      const struct mre_audio_response *);
bool mre_audio_response_read(const struct mre_shared *,
			     struct mre_audio_response *);
bool mre_startup_write(struct mre_shared *, const struct mre_startup *);
bool mre_startup_read(const struct mre_shared *, struct mre_startup *);
bool mre_editor_request_write(struct mre_shared *,
			      const struct mre_editor_request *);
bool mre_editor_request_read(const struct mre_shared *,
			     struct mre_editor_request *);
bool mre_editor_reply_write(struct mre_shared *, uint32_t bytes);
bool mre_editor_reply_read(const struct mre_shared *, uint32_t *bytes);
bool mre_editor_text_copy(const struct mre_shared *, uint32_t bytes,
			  uint32_t max_shorts, unsigned char *out,
			  size_t capacity);
bool mre_selector_write(struct mre_shared *,
			const struct mre_selector_request *);
bool mre_selector_read(const struct mre_shared *,
		       struct mre_selector_request *);
bool mre_document_write(struct mre_shared *,
			const struct mre_document_metadata *);
bool mre_document_read(const struct mre_shared *,
		       struct mre_document_metadata *);

#endif
