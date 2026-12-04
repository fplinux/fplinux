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
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FPLINUX_MMC_BLOCK_MAJOR 179U

enum { OPTION_CHECK, OPTION_READER, OPTION_SYSTEM_CARD };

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

static bool bootrom_platform_supported(void)
{
	static const char platform[] = "sprd,ums9117";
	FILE *file = fopen("/proc/device-tree/compatible", "re");
	char *entry = NULL;
	size_t capacity = 0;
	ssize_t length;
	bool supported = false;

	if (!file)
		return false;
	while ((length = getdelim(&entry, &capacity, '\0', file)) >= 0) {
		if ((size_t)length == sizeof(platform) &&
		    !memcmp(entry, platform, sizeof(platform))) {
			supported = true;
			break;
		}
	}
	free(entry);
	fclose(file);
	return supported;
}

static const char *check_session(bool reader, bool system_card)
{
	static const unsigned char user_purpose[] = { 0, 0, 0, 0 };
	static const unsigned char reader_purpose[] = { 0, 0, 0, 1 };
	unsigned char purpose[5];
	struct stat status;
	FILE *file;
	size_t length;

	if (geteuid() != 0)
		return "restarting into the USB loader requires root";
	if (!bootrom_platform_supported())
		return "restarting into the USB loader requires UMS9117";
	if (stat("/proc/device-tree/chosen/fplinux,slot", &status) == 0) {
		if (!system_card)
			return "this restart requires --system-card";
	} else {
		if (errno != ENOENT)
			return "cannot verify the booted profile";
		if (system_card)
			return "this restart requires the running microSD system card";
	}
	file = fopen("/proc/device-tree/fplinux-session/fplinux,boot-purpose",
		     "re");
	if (!file)
		return "cannot verify the RAM session";
	length = fread(purpose, 1, sizeof(purpose), file);
	if (ferror(file)) {
		fclose(file);
		return "cannot verify the RAM session";
	}
	fclose(file);
	if (length != sizeof(user_purpose))
		return "cannot verify the RAM session";
	if (!memcmp(purpose, reader_purpose, sizeof(reader_purpose)))
		return reader ?
			       NULL :
			       "restarting into the USB loader is unavailable in the RAM reader";
	if (!memcmp(purpose, user_purpose, sizeof(user_purpose)))
		return reader ? "this restart requires the RAM reader" : NULL;
	return "cannot verify the RAM session";
}

static int reject(const char *error)
{
	fprintf(stderr, "restart-bootrom: %s\n", error);
	return EXIT_FAILURE;
}

static bool run_card_helper(const char *operation, int lock)
{
	pid_t child = fork();
	pid_t waited;
	int status;

	if (child < 0) {
		perror("restart-bootrom: cannot start the system card helper");
		return false;
	}
	if (!child) {
		/* The child must keep the lock if the restart request is interrupted. */
		if (fcntl(lock, F_SETFD, 0) < 0 ||
		    dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
			perror("restart-bootrom: cannot set up the system card helper");
			_exit(EXIT_FAILURE);
		}
		execl("/usr/libexec/fplinux/microsd-grow", "microsd-grow",
		      operation, (char *)NULL);
		perror("restart-bootrom: cannot execute the system card helper");
		_exit(EXIT_FAILURE);
	}
	do {
		waited = waitpid(child, &status, 0);
	} while (waited < 0 && errno == EINTR);
	return waited == child && WIFEXITED(status) &&
	       WEXITSTATUS(status) == EXIT_SUCCESS;
}

static int restart_bootrom(bool system_card, int lock)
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
	if (system_card) {
		if (!run_card_helper("verify-restart", lock))
			return reject(
				"cannot verify the system card is safe to restart");
	} else {
		error = check_storage();
		if (error)
			return reject(error);
	}

	syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
		LINUX_REBOOT_CMD_RESTART2, "bootrom");
	perror("restart-bootrom: cannot restart into the USB loader");
	return EXIT_FAILURE;
}

int main(int argc, char **argv)
{
	struct fplinux_cli_option options[] = {
		[OPTION_CHECK] = { .name = "check",
				   .help = "check whether this session can restart" },
		[OPTION_READER] = { .name = "reader",
				    .help = "require the RAM reader session" },
		[OPTION_SYSTEM_CARD] = { .name = "system-card",
					 .help = "restart from the running microSD system card" },
	};
	struct fplinux_cli cli = {
		.program = "restart-bootrom",
		.description = "Restart FPLinux into the USB loader",
		.options = options,
		.option_count = sizeof(options) / sizeof(options[0]),
	};
	const char *error;
	bool check, reader, system_card;
	int result, lock;

	result = fplinux_cli_parse(&cli, argc, argv);
	if (result != FPLINUX_CLI_READY)
		return result;
	check = options[OPTION_CHECK].count != 0;
	reader = options[OPTION_READER].count != 0;
	system_card = options[OPTION_SYSTEM_CARD].count != 0;
	if (reader && system_card)
		return reject("cannot combine --reader and --system-card");
	error = check_session(reader, system_card);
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

	error = NULL;
	if (system_card) {
		const char *operation = check ? "check-restart" :
						"prepare-restart";

		if (!run_card_helper(operation, lock))
			error = "cannot prepare the system card for restart";
	} else {
		error = check_storage();
	}
	if (error)
		result = reject(error);
	else if (check)
		result = EXIT_SUCCESS;
	else
		result = restart_bootrom(system_card, lock);
	close(lock);
	return result;
}
