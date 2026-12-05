/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "session-ssh.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int __real_access(const char *path, int mode);

int __wrap_access(const char *path, int mode)
{
	if (!strcmp(path, "/run/fplinux-card-trial"))
		path = "trial";
	else if (!strcmp(path, "/run/fplinux-card-trial/released"))
		path = "trial/released";
	return __real_access(path, mode);
}

static void require(bool condition, const char *message)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", message);
		exit(1);
	}
}

int main(int argc, char **argv)
{
	struct fplinux_session_ssh ssh;
	int file;

	if (argc > 1 && !strcmp(argv[1], "state")) {
		static const unsigned char state[] = {
			0x86, 0x83, 0xf5, 0x02, 0xf4, 0xf4, 0xf5,
			0xf4, 0xf4, 0x6b, 'S',	'H',  'A',  '2',
			'5',  '6',  ':',  't',	'e',  's',  't',
		};

		return write(STDOUT_FILENO, state, sizeof(state)) ==
				       sizeof(state) ?
			       0 :
			       1;
	}
	if (argc > 1 && !strcmp(argv[1], "serve")) {
		require(write(STDOUT_FILENO, "1", 1) == 1, "listener ready");
		for (;;)
			pause();
	}
	fplinux_session_ssh_init(&ssh, true);
	require(ssh.state.available && ssh.state.enabled && ssh.state.has_key,
		"saved Wi-Fi SSH is enabled with a key");
	fplinux_session_ssh_update(&ssh, 1, "wlan0", "192.0.2.1", 0);
	require(ssh.listener && ssh.ready_fd >= 0,
		"non-trial sessions can start a listener");
	fplinux_session_ssh_stop(&ssh);
	require(mkdir("trial", 0700) == 0, "create trial");
	fplinux_session_ssh_update(&ssh, 1, "wlan0", "192.0.2.1", 0);
	require(!ssh.listener && !ssh.state.listening && !ssh.interface,
		"no listener before release");
	file = open("trial/released", O_CREAT | O_WRONLY, 0600);
	require(file >= 0 && close(file) == 0, "release trial");
	fplinux_session_ssh_update(&ssh, 1, "wlan0", "192.0.2.1", 1);
	require(ssh.listener && ssh.ready_fd >= 0,
		"listener starts after release");
	for (unsigned int i = 0; i < 100 && !ssh.state.listening; i++) {
		usleep(10000);
		fplinux_session_ssh_update(&ssh, 1, "wlan0", "192.0.2.1", 2);
	}
	require(ssh.state.listening && !strcmp(ssh.state.address, "192.0.2.1"),
		"listener becomes ready on the unchanged interface");
	fplinux_session_ssh_stop(&ssh);
	puts("session SSH trial: OK");
	return 0;
}
