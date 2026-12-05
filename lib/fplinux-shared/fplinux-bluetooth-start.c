// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L
#include "fplinux-bluetooth-start.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <unistd.h>

#ifndef FPLINUX_BLUETOOTH_DEVICES_DIR
#define FPLINUX_BLUETOOTH_DEVICES_DIR "/sys/bus/platform/devices"
#endif

static bool is_missing(int error)
{
	return error == ENOENT || error == ENOTDIR;
}

static int open_candidate(int directory_fd, const char *name, bool *on_demand)
{
	char path[NAME_MAX + sizeof("/of_node/fplinux,bluetooth-start")];
	int fd;

	if (snprintf(path, sizeof(path), "%s/of_node/fplinux,bluetooth-start",
		     name) >= (int)sizeof(path))
		return -ENODEV;
	if (faccessat(directory_fd, path, F_OK, 0) < 0)
		return is_missing(errno) ? -ENODEV : -errno;
	/* Marlin2 loads Bluetooth configuration against the shared WCN firmware. */
	snprintf(path, sizeof(path), "%s/of_node/bluetooth-config-name", name);
	*on_demand = faccessat(directory_fd, path, F_OK, 0) == 0;
	if (!*on_demand && !is_missing(errno))
		return -errno;
	snprintf(path, sizeof(path), "%s/start", name);
	fd = openat(directory_fd, path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return is_missing(errno) ? -ENODEV : -errno;
	return fd;
}

int fplinux_bluetooth_open_start(bool *on_demand)
{
	DIR *directory = opendir(FPLINUX_BLUETOOTH_DEVICES_DIR);
	int directory_fd;
	int start_fd = -ENODEV;
	int error = 0;

	if (!directory)
		return is_missing(errno) ? -ENODEV : -errno;
	directory_fd = dirfd(directory);
	if (directory_fd < 0) {
		error = errno;
		goto out;
	}
	for (;;) {
		struct dirent *entry;
		bool candidate_on_demand = false;
		int candidate;

		errno = 0;
		entry = readdir(directory);
		if (!entry) {
			error = errno;
			break;
		}
		if (entry->d_name[0] == '.')
			continue;
		candidate = open_candidate(directory_fd, entry->d_name,
					   &candidate_on_demand);
		if (candidate == -ENODEV)
			continue;
		if (candidate < 0) {
			error = -candidate;
			break;
		}
		if (start_fd >= 0) {
			close(candidate);
			error = EADDRINUSE;
			break;
		}
		start_fd = candidate;
		*on_demand = candidate_on_demand;
	}
out:
	closedir(directory);
	if (error) {
		if (start_fd >= 0)
			close(start_fd);
		return -error;
	}
	return start_fd;
}
