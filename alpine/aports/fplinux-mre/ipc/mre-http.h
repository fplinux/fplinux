/* SPDX-License-Identifier: 0BSD */
#ifndef FPLINUX_MRE_HTTP_H
#define FPLINUX_MRE_HTTP_H

#include <stdbool.h>
#include <stdint.h>

#define MRE_HTTP_TRANSFERS 4U
#define MRE_HTTP_URL_BYTES 401U
#define MRE_HTTP_HEADER_NAME_BYTES 20U
#define MRE_HTTP_HEADER_VALUE_BYTES 100U
#define MRE_HTTP_HEADER_BYTES 8192U
#define MRE_HTTP_CHUNK_BYTES 16384U
#define MRE_HTTP_REQUEST_HEADERS 4096U
#define MRE_HTTP_AVAILABLE 1U
#define MRE_HTTPS_AVAILABLE 2U
#define MRE_HTTP_META_BYTES 1024U

struct mre_http_meta {
	uint32_t length;
	uint8_t bytes[MRE_HTTP_META_BYTES];
};

enum mre_http_operation {
	MRE_HTTP_START,
	MRE_HTTP_CONTINUE,
	MRE_HTTP_UPLOAD,
};

enum mre_http_event {
	MRE_HTTP_DONE,
	MRE_HTTP_DATA,
	MRE_HTTP_NEED_UPLOAD,
	MRE_HTTP_PROGRESS,
};

/* Positive IDs identify transfers for the lifetime of one engine. START
 * carries an initial body segment. UPLOAD carries the next segment after
 * NEED_UPLOAD. DATA and PROGRESS hold the receive window until CONTINUE. */
struct mre_http_request {
	uint32_t id, operation, method, body_bytes, header_bytes;
	uint8_t more_upload, unknown_upload_size, follow_redirect, wifi;
	uint8_t report_progress, async_compat;
	uint32_t upload_size;
	char url[MRE_HTTP_URL_BYTES];
	char headers[MRE_HTTP_REQUEST_HEADERS];
	char proxy[32];
	char proxy_user[41], proxy_password[41];
	char server_user[129], server_password[129];
	unsigned char body[MRE_HTTP_CHUNK_BYTES];
};

struct mre_http_response {
	uint32_t id, event;
	int32_t transport, status;
	uint32_t progress, percent;
	uint32_t content_length;
	uint8_t encrypted, address[4], address_bytes;
	char redirected_url[MRE_HTTP_URL_BYTES];
	uint32_t header_bytes, body_bytes;
	unsigned char headers[MRE_HTTP_HEADER_BYTES];
	unsigned char body[MRE_HTTP_CHUNK_BYTES];
};

bool mre_http_encode_request(struct mre_http_meta *meta,
			     const struct mre_http_request *request);
bool mre_http_decode_request(const struct mre_http_meta *meta,
			     struct mre_http_request *request);
bool mre_http_encode_response(struct mre_http_meta *meta,
			      const struct mre_http_response *response);
bool mre_http_decode_response(const struct mre_http_meta *meta,
			      struct mre_http_response *response);

#endif
