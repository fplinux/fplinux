/* SPDX-License-Identifier: GPL-2.0-only */
#include "clock-client.h"

#include <assert.h>

struct fplinux_ui {
	struct fplinux_ui_session_message sent;
};

bool fplinux_ui_send(struct fplinux_ui *ui,
		     const struct fplinux_ui_session_message *message)
{
	ui->sent = *message;
	return true;
}

int main(void)
{
	struct fplinux_ui ui = { 0 };
	struct clock_client client = { 0 };
	struct clock_request request = { .op = CLOCK_REQUEST_DISMISS,
					 .event_id = UINT64_MAX };
	struct fplinux_ui_session_message reply = {
		.type = FPLINUX_UI_SESSION_CLOCK_REPLY,
	};
	enum clock_status status = CLOCK_INVALID;

	assert(clock_client_send(&client, &ui, &request, 100));
	assert(ui.sent.type == FPLINUX_UI_SESSION_CLOCK &&
	       ui.sent.clock_request.event_id == UINT64_MAX);
	reply.serial = ui.sent.serial;
	reply.clock_reply.operation = CLOCK_REQUEST_SNOOZE;
	reply.clock_reply.kind = FPLINUX_UI_CLOCK_SNAPSHOT;
	assert(clock_client_receive(&client, &reply, &status) ==
	       CLOCK_CLIENT_IGNORED);
	reply.clock_reply.operation = CLOCK_REQUEST_DISMISS;
	reply.clock_reply.result.status = CLOCK_OK;
	reply.clock_reply.result.applied = true;
	reply.clock_reply.snapshot.next_event_id = UINT64_MAX;
	assert(clock_client_receive(&client, &reply, &status) ==
	       CLOCK_CLIENT_SNAPSHOT);
	assert(status == CLOCK_OK &&
	       client.snapshot.next_event_id == UINT64_MAX);
	return 0;
}
