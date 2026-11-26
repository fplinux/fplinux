/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_SESSION_WAKEUP_H
#define FPLINUX_SESSION_WAKEUP_H

#include <stddef.h>
#include <sys/types.h>

/* An unsigned kernel wakeup count and its terminating newline. */
#define FPLINUX_SESSION_WAKEUP_BYTES 11

struct fplinux_session_wakeup {
	pid_t pid;
	int reply;
};

/* Start reading a count that the kernel may withhold while a source is armed. */
int fplinux_session_wakeup_start(struct fplinux_session_wakeup *wakeup,
				 const char *path);
/* Returns zero while pending, byte count on success or negative errno. */
int fplinux_session_wakeup_take(struct fplinux_session_wakeup *wakeup,
				char count[FPLINUX_SESSION_WAKEUP_BYTES]);
void fplinux_session_wakeup_cancel(struct fplinux_session_wakeup *wakeup);

/* A sysfs power attribute expects a single complete command. */
int fplinux_session_write_power(const char *path, const char *command,
				size_t length);

#endif
