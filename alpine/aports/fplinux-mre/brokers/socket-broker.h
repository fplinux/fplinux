/* SPDX-License-Identifier: 0BSD */
#ifndef FPLINUX_MRE_SOCKET_BROKER_H
#define FPLINUX_MRE_SOCKET_BROKER_H

#include "../ipc/mre-socket.h"

#include <stdbool.h>

struct mre_socket_broker;

typedef bool (*mre_socket_reply_fn)(const struct mre_socket_response *response,
				    void *context);
typedef bool (*mre_socket_event_fn)(uint32_t handle, int32_t event,
				    void *context);

struct mre_socket_broker *mre_socket_broker_create(mre_socket_reply_fn reply,
						   mre_socket_event_fn event,
						   void *context);
void mre_socket_broker_destroy(struct mre_socket_broker *broker);
bool mre_socket_broker_request(struct mre_socket_broker *broker,
			       const struct mre_socket_request *request,
			       uint64_t now_ms);
bool mre_socket_broker_poll(struct mre_socket_broker *broker, uint64_t now_ms);

#endif
