/* SPDX-License-Identifier: GPL-2.0-only */
#include "clock-client.h"

#include <string.h>

static bool send_request(struct fplinux_ui *ui,
			 const struct clock_request *request, uint32_t serial)
{
	struct fplinux_ui_session_message message = { 0 };

	message.type = FPLINUX_UI_SESSION_CLOCK;
	message.serial = serial;
	message.clock_request = *request;
	if (!fplinux_ui_send(ui, &message))
		return false;
	return true;
}

bool clock_client_send(struct clock_client *client, struct fplinux_ui *ui,
		       const struct clock_request *request, uint64_t now_ms)
{
	if (!client || !ui || !request ||
	    (client->pending && client->request.op != CLOCK_REQUEST_SAVE &&
	     (client->request.op != CLOCK_REQUEST_SNAPSHOT ||
	      request->op == CLOCK_REQUEST_SNAPSHOT)))
		return false;
	if (++client->serial == 0)
		++client->serial;
	if (!send_request(ui, request, client->serial))
		return false;
	client->request = *request;
	client->pending = true;
	client->deadline_ms = now_ms + 3000;
	return true;
}

bool clock_client_retry(struct clock_client *client, struct fplinux_ui *ui,
			uint64_t now_ms)
{
	if (!client || !ui || !client->pending ||
	    client->request.op == CLOCK_REQUEST_SNAPSHOT)
		return false;
	client->deadline_ms = now_ms + 3000;
	return send_request(ui, &client->request, client->serial);
}

enum clock_client_result
clock_client_receive(struct clock_client *client,
		     const struct fplinux_ui_session_message *message,
		     enum clock_status *status)
{
	if (!client || !message || !status || !client->pending ||
	    message->serial != client->serial)
		return CLOCK_CLIENT_IGNORED;
	if (message->type == FPLINUX_UI_SESSION_ERROR) {
		client->pending = client->request.op != CLOCK_REQUEST_SNAPSHOT;
		client->deadline_ms = 0;
		return CLOCK_CLIENT_ERROR;
	}
	if (message->type != FPLINUX_UI_SESSION_CLOCK_REPLY ||
	    message->clock_reply.operation != client->request.op)
		return CLOCK_CLIENT_IGNORED;
	if (message->clock_reply.kind != FPLINUX_UI_CLOCK_SNAPSHOT) {
		client->pending = client->request.op != CLOCK_REQUEST_SNAPSHOT;
		client->deadline_ms = 0;
		return CLOCK_CLIENT_ERROR;
	}
	client->snapshot = message->clock_reply.snapshot;
	client->result = message->clock_reply.result;
	client->received = true;
	client->pending = false;
	client->deadline_ms = 0;
	*status = client->result.status;
	return CLOCK_CLIENT_SNAPSHOT;
}

bool clock_client_expire(struct clock_client *client, uint64_t now_ms)
{
	if (!client || !client->pending || now_ms < client->deadline_ms)
		return false;
	client->pending = false;
	return true;
}
