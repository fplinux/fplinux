/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "terminal-pty-wire.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static int interrupted_fd = -1;

ssize_t __real_read(int fd, void *buffer, size_t length);
ssize_t __wrap_read(int fd, void *buffer, size_t length);

ssize_t __wrap_read(int fd, void *buffer, size_t length)
{
	if (fd == interrupted_fd) {
		interrupted_fd = -1;
		errno = EINTR;
		return -1;
	}
	return __real_read(fd, buffer, length);
}

static void receives_split_and_coalesced_reports(void)
{
	struct fplinux_terminal_pty_report_reader reader = { 0 };
	struct fplinux_terminal_pty_report report;
	const uint8_t first[] = { 0x82, 0x00, 0x19, 0x01 };
	const uint8_t rest[] = { 0x23, 0x82, 0x01, 0x19, 0x7f, 0x00 };
	int fds[2];

	assert(!pipe2(fds, O_NONBLOCK));
	assert(write(fds[1], first, sizeof(first)) == sizeof(first));
	interrupted_fd = fds[0];
	assert(fplinux_terminal_pty_read_report(fds[0], &reader, &report) ==
	       -1);
	assert(errno == EAGAIN);

	assert(write(fds[1], rest, sizeof(rest)) == sizeof(rest));
	assert(fplinux_terminal_pty_read_report(fds[0], &reader, &report) == 1);
	assert(report.type == FPLINUX_TERMINAL_PTY_READY &&
	       report.value == 291);
	assert(fplinux_terminal_pty_read_report(fds[0], &reader, &report) == 1);
	assert(report.type == FPLINUX_TERMINAL_PTY_FINISHED &&
	       report.value == (127 << 8));
	assert(!close(fds[1]));
	assert(fplinux_terminal_pty_read_report(fds[0], &reader, &report) == 0);
	assert(!close(fds[0]));
}

static void rejects_incomplete_or_invalid_records(void)
{
	const struct {
		uint8_t bytes[4];
		size_t length;
	} records[] = {
		{ { 0x82, 0x01, 0x19 }, 3 }, /* Incomplete integer. */
		{ { 0x82, 0x02, 0x00 },
		  3 }, /* Successful errno on an error report. */
		{ { 0x83, 0x03, 0x00, 0x00 },
		  4 }, /* Unexpected array length. */
	};
	size_t index;

	for (index = 0; index < sizeof(records) / sizeof(records[0]); ++index) {
		struct fplinux_terminal_pty_report_reader reader = { 0 };
		struct fplinux_terminal_pty_report report;
		int fds[2];

		assert(!pipe(fds));
		assert(write(fds[1], records[index].bytes,
			     records[index].length) ==
		       (ssize_t)records[index].length);
		assert(!close(fds[1]));
		assert(fplinux_terminal_pty_read_report(fds[0], &reader,
							&report) == -1);
		assert(errno == EPROTO);
		assert(!close(fds[0]));
	}
}

static void writes_setup_as_cbor(void)
{
	const uint8_t expected[] = { 0x82, 0x03, 0x0d };
	uint8_t actual[8];
	int fds[2];

	assert(!pipe(fds));
	fplinux_terminal_pty_write_report(fds[1], FPLINUX_TERMINAL_PTY_SETUP,
					  13);
	assert(!close(fds[1]));
	assert(read(fds[0], actual, sizeof(actual)) == sizeof(expected));
	assert(!memcmp(actual, expected, sizeof(expected)));
	assert(!close(fds[0]));
}

int main(void)
{
	receives_split_and_coalesced_reports();
	rejects_incomplete_or_invalid_records();
	writes_setup_as_cbor();
	return 0;
}
