/* SPDX-License-Identifier: 0BSD */
#ifndef FPLINUX_MRE_HTTP_BROKER_H
#define FPLINUX_MRE_HTTP_BROKER_H

#include "../ipc/mre-http.h"

struct mre_http_broker;

/* Create once per engine. The parent owns every socket, TLS context and
 * transfer. The guest exchanges only copied arguments and bounded segments. */
struct mre_http_broker *mre_http_broker_create(void);
void mre_http_broker_destroy(struct mre_http_broker *broker);
int mre_http_broker_has_tls(const struct mre_http_broker *broker);

/* Apply START, CONTINUE or UPLOAD. Return 0 accepted, -1 invalid,
 * -2 all slots occupied, or -4 transport initialization failed. */
int mre_http_broker_request(struct mre_http_broker *broker,
			    const struct mre_http_request *request);

/* Cancellation suppresses further events for this ID. */
int mre_http_broker_cancel(struct mre_http_broker *broker, uint32_t id);

/* Poll from the UI timer. Return 1 with an event, 0 while idle/pending, or -1
 * on a multi-stack failure. DONE retires the slot. On failure transport is
 * the CURLcode. Headers contain the final initial block, including CRLF. */
int mre_http_broker_poll(struct mre_http_broker *broker,
			 struct mre_http_response *response);

#endif
