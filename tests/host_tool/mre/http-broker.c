/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include "brokers/http-broker.h"

#include <assert.h>
#include <inttypes.h>
#include <locale.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

int main(int argc, char **argv)
{
	struct mre_http_request request = {
		.id = 1,
		.method = 1,
		.headers = "Range: bytes=3-6\r\n",
		.header_bytes = sizeof("Range: bytes=3-6\r\n") - 1,
	};
	struct mre_http_response response;
	int result;

	assert(argc >= 2 && argc <= 3 && strlen(argv[1]) < sizeof(request.url));
	assert(setlocale(LC_CTYPE, "C.UTF-8"));
	strcpy(request.url, argv[1]);
	if (argc == 3 &&
	    (!strcmp(argv[2], "post") || !strcmp(argv[2], "post-redirect"))) {
		request.method = 2;
		request.follow_redirect = !strcmp(argv[2], "post-redirect");
		request.header_bytes = 0;
		request.upload_size = 34000;
		request.body_bytes = 10000;
		request.more_upload = 1;
		memset(request.body, 'A', request.body_bytes);
	}
	struct mre_http_broker *broker = mre_http_broker_create();
	assert(broker);
	assert(mre_http_broker_request(broker, &request) == 0);
	unsigned upload_stage = 0;
	bool first = true;
	for (;;) {
		while ((result = mre_http_broker_poll(broker, &response)) == 0)
			nanosleep(&(struct timespec){ .tv_nsec = 1000000 },
				  NULL);
		assert(result == 1);
		if (response.event == MRE_HTTP_NEED_UPLOAD) {
			assert(argc == 3 && upload_stage++ < 2);
			request.operation = MRE_HTTP_UPLOAD;
			request.body_bytes = 12000;
			request.more_upload = upload_stage == 1;
			memset(request.body, upload_stage == 1 ? 'B' : 'C',
			       request.body_bytes);
			assert(mre_http_broker_request(broker, &request) == 0);
			continue;
		}
		if (first) {
			printf("%" PRIu32 " %" PRId32 " %" PRId32 "\n",
			       response.id, response.transport,
			       response.status);
			fwrite(response.headers, 1, response.header_bytes,
			       stdout);
			first = false;
		}
		fwrite(response.body, 1, response.body_bytes, stdout);
		if (response.event == MRE_HTTP_DONE)
			break;
		request.operation = MRE_HTTP_CONTINUE;
		request.body_bytes = 0;
		assert(mre_http_broker_request(broker, &request) == 0);
	}
	mre_http_broker_destroy(broker);
	return 0;
}
