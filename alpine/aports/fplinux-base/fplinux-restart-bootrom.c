/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "fplinux-cli.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/reboot.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define FPLINUX_MMC_BLOCK_MAJOR 179U

enum { OPTION_CHECK, OPTION_READER };

static const char *check_mounts(void)
{
	FILE *mounts = fopen("/proc/self/mountinfo", "re");
	const char *error = "cannot verify mounted filesystems";
	size_t capacity = 0;
	char *line = NULL;
	bool saw_mount = false;

	if (!mounts)
		return error;
	while (getline(&line, &capacity, mounts) >= 0) {
		unsigned int major, minor;

		/* Device numbers also identify mounts through a /dev alias. */
		if (sscanf(line, "%*u %*u %u:%u", &major, &minor) != 2)
			goto out;
		if (major == FPLINUX_MMC_BLOCK_MAJOR) {
			error = "unmount the microSD filesystems before restarting";
			goto out;
		}
		saw_mount = true;
	}
	if (saw_mount && feof(mounts))
		error = NULL;
out:
	free(line);
	fclose(mounts);
	return error;
}

static const char *check_swap(void)
{
	FILE *swaps = fopen("/proc/swaps", "re");
	const char *error = "cannot verify active swap";
	char filename[64], type[16];
	size_t capacity = 0;
	char *line = NULL;

	if (!swaps)
		return error;
	if (getline(&line, &capacity, swaps) < 0 ||
	    sscanf(line, "%63s %15s", filename, type) != 2 ||
	    strcmp(filename, "Filename") || strcmp(type, "Type"))
		goto out;
	while (getline(&line, &capacity, swaps) >= 0) {
		if (sscanf(line, "%63s %15s", filename, type) != 2)
			goto out;
		if (strcmp(filename, "/dev/zram0") ||
		    strcmp(type, "partition")) {
			error = "disable disk-backed swap before restarting";
			goto out;
		}
	}
	if (feof(swaps))
		error = NULL;
out:
	free(line);
	fclose(swaps);
	return error;
}

static const char *check_storage(void)
{
	const char *error = check_mounts();

	return error ? error : check_swap();
}

static const char *check_session(bool reader)
{
	struct stat status;

	if (geteuid() != 0)
		return "restarting into the USB loader requires root";
	if (stat("/proc/device-tree/chosen/fplinux,bootrom-restart", &status) <
	    0)
		return "restarting into the USB loader requires a supported RAM boot";
	if (lstat("/etc/fplinux/preparation", &status) < 0) {
		if (errno != ENOENT)
			return "cannot verify the RAM session";
		return reader ? "this restart requires the RAM reader" : NULL;
	}
	if (!S_ISREG(status.st_mode))
		return "cannot verify the RAM session";
	if (reader)
		return NULL;
	return "restarting into the USB loader is unavailable in the RAM reader";
}

static int reject(const char *error)
{
	fprintf(stderr, "restart-bootrom: %s\n", error);
	return EXIT_FAILURE;
}

static int restart_bootrom(void)
{
	struct timespec grace = { .tv_sec = 3 };
	const char *error;

	sync();
	if (fputs("restart-requested\n", stdout) == EOF ||
	    fflush(stdout) == EOF)
		return reject("cannot acknowledge the restart request");

	/* Let SSH deliver the acknowledgement before Linux stops the USB gadget. */
	while (nanosleep(&grace, &grace) < 0) {
		if (errno != EINTR)
			return reject("cannot wait before restarting");
	}
	error = check_storage();
	if (error)
		return reject(error);

	syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
		LINUX_REBOOT_CMD_RESTART2, "bootrom");
	perror("restart-bootrom: cannot restart into the USB loader");
	return EXIT_FAILURE;
}

int main(int argc, char **argv)
{
	struct fplinux_cli_option options[] = {
		[OPTION_CHECK] = { .name = "check",
				   .help = "check whether this RAM session can restart" },
		[OPTION_READER] = { .name = "reader",
				    .help = "require the RAM reader session" },
	};
	struct fplinux_cli cli = {
		.program = "restart-bootrom",
		.description = "Restart FPLinux RAM into the USB loader",
		.options = options,
		.option_count = sizeof(options) / sizeof(options[0]),
	};
	const char *error;
	int result, lock;

	result = fplinux_cli_parse(&cli, argc, argv);
	if (result != FPLINUX_CLI_READY)
		return result;
	error = check_session(options[OPTION_READER].count != 0);
	if (error)
		return reject(error);

	/* Hold the same lock as the system-card installer and updater. */
	lock = open("/run/fplinux-card-install.lock",
		    O_RDONLY | O_CREAT | O_CLOEXEC, 0600);
	if (lock < 0)
		return reject("cannot open the system card operation lock");
	if (flock(lock, LOCK_EX | LOCK_NB) < 0) {
		close(lock);
		return reject("cannot lock out other system card operations");
	}

	error = check_storage();
	if (error)
		result = reject(error);
	else if (options[OPTION_CHECK].count)
		result = EXIT_SUCCESS;
	else
		result = restart_bootrom();
	close(lock);
	return result;
}
