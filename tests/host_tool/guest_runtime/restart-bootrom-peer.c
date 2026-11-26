/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/reboot.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdio_ext.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static bool synchronized;
static bool waited;
static int lock_fd = -1;

FILE *__real_fopen(const char *path, const char *mode);
int __real_open(const char *path, int flags, ...);
int __real_stat(const char *path, struct stat *status);
int __real_lstat(const char *path, struct stat *status);

FILE *__wrap_fopen(const char *path, const char *mode)
{
	if (!strcmp(path, "/proc/device-tree/compatible"))
		return __real_fopen("compatible", mode);
	if (!strcmp(path, "/proc/self/mountinfo"))
		return __real_fopen("mountinfo", mode);
	assert(!strcmp(path, "/proc/swaps"));
	return __real_fopen("swaps", mode);
}

int __wrap_open(const char *path, int flags, ...)
{
	assert(!strcmp(path, "/run/fplinux-card-install.lock"));
	lock_fd = __real_open("card.lock", flags, 0600);
	return lock_fd;
}

int __wrap_stat(const char *path, struct stat *status)
{
	assert(!strcmp(path, "/proc/device-tree/chosen/fplinux,slot"));
	return __real_stat("card-slot", status);
}

int __wrap_lstat(const char *path, struct stat *status)
{
	assert(!strcmp(path, "/etc/fplinux/preparation"));
	return __real_lstat("preparation", status);
}

uid_t __wrap_geteuid(void)
{
	return access("unprivileged", F_OK) == 0 ? 1000 : 0;
}

static void assert_operation_locked(void)
{
	int other_fd = __real_open("card.lock", O_RDONLY | O_CLOEXEC);

	assert(other_fd >= 0);
	assert(flock(other_fd, LOCK_EX | LOCK_NB) < 0 && errno == EWOULDBLOCK);
	close(other_fd);
}

int __wrap_execl(const char *path, const char *argument, ...)
{
	const char *operation;
	va_list arguments;
	FILE *calls;

	assert(!strcmp(path, "/usr/libexec/fplinux/microsd-grow"));
	assert(fcntl(lock_fd, F_GETFD) == 0);
	assert_operation_locked();
	va_start(arguments, argument);
	operation = va_arg(arguments, const char *);
	va_end(arguments);
	assert(waited == !strcmp(operation, "verify-restart"));
	calls = __real_fopen("card-calls", "ae");
	assert(calls);
	assert(fprintf(calls, "%s\n", operation) > 0 && !fclose(calls));
	if (access(operation, F_OK) == 0) {
		fprintf(stderr, "%s failed\n", operation);
		_Exit(EXIT_FAILURE);
	}
	if (!strcmp(operation, "prepare-restart")) {
		assert(puts("OpenRC progress") >= 0 && !fflush(stdout));
	}
	_Exit(EXIT_SUCCESS);
}

void __wrap_sync(void)
{
	synchronized = true;
}

int __wrap_nanosleep(const struct timespec *request, struct timespec *remaining)
{
	(void)remaining;
	assert(synchronized && request->tv_sec >= 1);
	assert(!__fpending(stdout));
	waited = true;
	if (access("mountinfo-after", F_OK) == 0)
		assert(rename("mountinfo-after", "mountinfo") == 0);
	if (access("swaps-after", F_OK) == 0)
		assert(rename("swaps-after", "swaps") == 0);
	return 0;
}

long __wrap_syscall(long number, ...)
{
	va_list arguments;
	unsigned int magic1, magic2, command;
	const char *mode;

	assert(number == SYS_reboot && synchronized && waited);
	assert_operation_locked();
	va_start(arguments, number);
	magic1 = va_arg(arguments, unsigned int);
	magic2 = va_arg(arguments, unsigned int);
	command = va_arg(arguments, unsigned int);
	mode = va_arg(arguments, const char *);
	va_end(arguments);
	assert(magic1 == LINUX_REBOOT_MAGIC1 && magic2 == LINUX_REBOOT_MAGIC2);
	assert(command == LINUX_REBOOT_CMD_RESTART2 &&
	       !strcmp(mode, "bootrom"));
	_Exit(EXIT_SUCCESS);
}
