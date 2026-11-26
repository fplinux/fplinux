/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE

#include "session-wakeup.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

static void read_count(const char *path, int reply)
{
	char count[FPLINUX_SESSION_WAKEUP_BYTES];
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t length;

	if (fd < 0)
		_exit(1);
	length = read(fd, count, sizeof(count));
	_exit(length > 0 && write(reply, count, (size_t)length) == length ? 0 :
									    1);
}

int fplinux_session_wakeup_start(struct fplinux_session_wakeup *wakeup,
				 const char *path)
{
	int pipe_fds[2];
	pid_t manager = getpid();
	pid_t pid;
	int error;

	if (wakeup->pid > 0)
		return EBUSY;
	if (pipe2(pipe_fds, O_CLOEXEC | O_NONBLOCK) < 0)
		return errno;
	/* wakeup_count ignores O_NONBLOCK and waits interruptibly in the kernel. */
	pid = fork();
	if (pid == 0) {
		close(pipe_fds[0]);
		if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) < 0 ||
		    getppid() != manager)
			_exit(1);
		read_count(path, pipe_fds[1]);
	}
	error = pid < 0 ? errno : 0;
	close(pipe_fds[1]);
	if (error) {
		close(pipe_fds[0]);
		return error;
	}
	wakeup->pid = pid;
	wakeup->reply = pipe_fds[0];
	return 0;
}

void fplinux_session_wakeup_cancel(struct fplinux_session_wakeup *wakeup)
{
	pid_t reaped;

	if (wakeup->pid <= 0)
		return;
	close(wakeup->reply);
	do {
		reaped = waitpid(wakeup->pid, NULL, WNOHANG);
	} while (reaped < 0 && errno == EINTR);
	if (reaped == 0) {
		kill(wakeup->pid, SIGKILL);
		while (waitpid(wakeup->pid, NULL, 0) < 0 && errno == EINTR)
			;
	}
	*wakeup = (struct fplinux_session_wakeup){ 0 };
}

int fplinux_session_wakeup_take(struct fplinux_session_wakeup *wakeup,
				char count[FPLINUX_SESSION_WAKEUP_BYTES])
{
	ssize_t length;

	if (wakeup->pid <= 0)
		return -EINVAL;
	do {
		length = read(wakeup->reply, count,
			      FPLINUX_SESSION_WAKEUP_BYTES);
	} while (length < 0 && errno == EINTR);
	if (length < 0 && errno == EAGAIN)
		return 0;
	fplinux_session_wakeup_cancel(wakeup);
	if (length < 2 || count[length - 1] != '\n')
		return -EIO;
	for (ssize_t i = 0; i < length - 1; ++i)
		if (count[i] < '0' || count[i] > '9')
			return -EIO;
	return (int)length;
}

int fplinux_session_write_power(const char *path, const char *command,
				size_t length)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	ssize_t written;
	int error;

	if (fd < 0)
		return errno;
	written = write(fd, command, length);
	error = written < 0 ? errno : (size_t)written == length ? 0 : EIO;
	close(fd);
	return error;
}
