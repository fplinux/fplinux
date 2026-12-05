/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_TERMINAL_PTY_WIRE_H
#define FPLINUX_TERMINAL_PTY_WIRE_H

#include <stddef.h>
#include <stdint.h>

enum fplinux_terminal_pty_report_type {
	FPLINUX_TERMINAL_PTY_READY = 0,
	FPLINUX_TERMINAL_PTY_FINISHED = 1,
	FPLINUX_TERMINAL_PTY_ERROR = 2,
	FPLINUX_TERMINAL_PTY_SETUP = 3,
};

struct fplinux_terminal_pty_report {
	enum fplinux_terminal_pty_report_type type;
	int value;
};

/* A definite two-element array, a tag and a 32-bit unsigned integer. */
#define FPLINUX_TERMINAL_PTY_REPORT_BYTES 7

struct fplinux_terminal_pty_report_reader {
	uint8_t pending[FPLINUX_TERMINAL_PTY_REPORT_BYTES];
	size_t length;
};

void fplinux_terminal_pty_write_report(
	int fd, enum fplinux_terminal_pty_report_type type, int value);
/* Returns 1 for a report, 0 at clean EOF or -1 with errno set. */
int fplinux_terminal_pty_read_report(
	int fd, struct fplinux_terminal_pty_report_reader *reader,
	struct fplinux_terminal_pty_report *report);

#endif
