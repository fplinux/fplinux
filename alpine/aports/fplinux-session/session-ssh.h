/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_SESSION_SSH_H
#define FPLINUX_SESSION_SSH_H

#include "fplinux-ui-session.h"

#include <sys/types.h>

/* Owned by the wireless worker, alongside its confirmed DHCP address. */
struct fplinux_session_ssh {
	struct fplinux_ui_ssh_state state;
	pid_t listener;
	int ready_fd;
	unsigned int interface;
	char address[16];
	uint64_t deadline;
};

void fplinux_session_ssh_init(struct fplinux_session_ssh *ssh, bool available);
int fplinux_session_ssh_request(struct fplinux_session_ssh *ssh,
				const struct fplinux_ui_ssh_request *request);
void fplinux_session_ssh_update(struct fplinux_session_ssh *ssh,
				unsigned int interface, const char *name,
				const char *address, uint64_t now);
void fplinux_session_ssh_stop(struct fplinux_session_ssh *ssh);

#endif
