/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "session-wifi-dhcp.h"
#include "session-wifi-dhcp-records.h"

#include <errno.h>
#include <net/if.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DHCP_HOOK "/usr/libexec/fplinux/wifi-udhcpc-hook"
#define DHCP_STATE_DIR "/run/fplinux-wifi-dhcp.XXXXXX"
#define DHCP_STATE_ENV "FPLINUX_WIFI_DHCP_STATE="
#define DHCP_STOP_GRACE_MS 1000
#define DHCP_STOP_INTERVAL_MS 20

struct fplinux_session_wifi_dhcp {
	pid_t child;
	char interface[IF_NAMESIZE];
	char directory[sizeof(DHCP_STATE_DIR)];
};

static int spawn(const struct fplinux_session_wifi_dhcp *dhcp, pid_t *child,
		 const char *path, char *const arguments[],
		 const posix_spawnattr_t *attributes)
{
	char directory[sizeof(DHCP_STATE_ENV) + sizeof(dhcp->directory)];
	char interface[sizeof("interface=") + sizeof(dhcp->interface)];
	char *environment[] = { "PATH=/usr/sbin:/usr/bin:/sbin:/bin", directory,
				interface, NULL };

	snprintf(directory, sizeof(directory), DHCP_STATE_ENV "%s",
		 dhcp->directory);
	snprintf(interface, sizeof(interface), "interface=%s", dhcp->interface);
	return posix_spawn(child, path, NULL, attributes, arguments,
			   environment);
}

static int start_client(struct fplinux_session_wifi_dhcp *dhcp)
{
	char *arguments[] = {
		"busybox",	"udhcpc",  "-f",     "-n", "-R",
		"-t",		"3",	   "-T",     "3",  "-O",
		"staticroutes", "-O",	   "search", "-i", dhcp->interface,
		"-s",		DHCP_HOOK, NULL,
	};
	posix_spawnattr_t attributes;
	sigset_t signals;
	int error;

	error = posix_spawnattr_init(&attributes);
	if (error)
		return error;
	sigemptyset(&signals);
	error = posix_spawnattr_setsigmask(&attributes, &signals);
	if (!error)
		error = posix_spawnattr_setpgroup(&attributes, 0);
	if (!error)
		error = posix_spawnattr_setflags(
			&attributes,
			POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK);
	if (!error)
		error = spawn(dhcp, &dhcp->child, "/bin/busybox", arguments,
			      &attributes);
	posix_spawnattr_destroy(&attributes);
	return error;
}

static pid_t wait_child(pid_t child, int options)
{
	pid_t result;

	do {
		result = waitpid(child, NULL, options);
	} while (result < 0 && errno == EINTR);
	return result;
}

static void stop_client(pid_t child)
{
	const struct timespec interval = {
		.tv_nsec = DHCP_STOP_INTERVAL_MS * 1000000L,
	};

	if (child <= 0)
		return;
	if (wait_child(child, WNOHANG) != 0)
		return;
	/* BusyBox -R releases the lease and runs the deconfig hook on TERM. */
	kill(child, SIGTERM);
	for (int elapsed = 0; elapsed < DHCP_STOP_GRACE_MS;
	     elapsed += DHCP_STOP_INTERVAL_MS) {
		if (wait_child(child, WNOHANG) != 0)
			return;
		nanosleep(&interval, NULL);
	}
	/* Include a still-running hook if the client could not finish. */
	kill(-child, SIGKILL);
	wait_child(child, 0);
}

struct fplinux_session_wifi_dhcp *
fplinux_session_wifi_dhcp_start(const char *interface)
{
	struct fplinux_session_wifi_dhcp *dhcp;
	int error;

	if (!interface || !*interface || strlen(interface) >= IF_NAMESIZE) {
		errno = EINVAL;
		return NULL;
	}
	dhcp = calloc(1, sizeof(*dhcp));
	if (!dhcp)
		return NULL;
	snprintf(dhcp->interface, sizeof(dhcp->interface), "%s", interface);
	memcpy(dhcp->directory, DHCP_STATE_DIR, sizeof(dhcp->directory));
	if (!mkdtemp(dhcp->directory)) {
		error = errno;
		goto fail;
	}
	error = start_client(dhcp);
	if (error) {
		rmdir(dhcp->directory);
		goto fail;
	}
	return dhcp;

fail:
	free(dhcp);
	errno = error;
	return NULL;
}

enum fplinux_session_wifi_dhcp_state
fplinux_session_wifi_dhcp_read(struct fplinux_session_wifi_dhcp *dhcp,
			       char address[INET_ADDRSTRLEN])
{
	char path[sizeof(dhcp->directory) +
		  sizeof("/" FPLINUX_SESSION_WIFI_DHCP_STATUS)];

	address[0] = '\0';
	if (dhcp->child <= 0 || wait_child(dhcp->child, WNOHANG) != 0) {
		dhcp->child = 0;
		return FPLINUX_SESSION_WIFI_DHCP_FAILED;
	}
	snprintf(path, sizeof(path), "%s/" FPLINUX_SESSION_WIFI_DHCP_STATUS,
		 dhcp->directory);
	if (!fplinux_session_wifi_dhcp_status_read(path, address))
		return errno == ENOENT ? FPLINUX_SESSION_WIFI_DHCP_WAITING :
					 FPLINUX_SESSION_WIFI_DHCP_FAILED;
	return address[0] ? FPLINUX_SESSION_WIFI_DHCP_BOUND :
			    FPLINUX_SESSION_WIFI_DHCP_FAILED;
}

int fplinux_session_wifi_dhcp_stop(struct fplinux_session_wifi_dhcp *dhcp)
{
	char *arguments[] = { DHCP_HOOK, "stop", NULL };
	pid_t cleanup;
	pid_t waited;
	int error, status;

	if (!dhcp)
		return 0;
	stop_client(dhcp->child);
	dhcp->child = 0;
	/* Some BusyBox error paths skip the release hook. */
	error = spawn(dhcp, &cleanup, DHCP_HOOK, arguments, NULL);
	if (error) {
		fprintf(stderr,
			"fplinux-session: DHCP cleanup could not start: %s\n",
			strerror(error));
	} else {
		do {
			waited = waitpid(cleanup, &status, 0);
		} while (waited < 0 && errno == EINTR);
		if (waited < 0 || !WIFEXITED(status) || WEXITSTATUS(status)) {
			error = waited < 0 ? errno : EIO;
			fprintf(stderr,
				"fplinux-session: DHCP cleanup failed for %s\n",
				dhcp->interface);
		}
	}
	if (!error && rmdir(dhcp->directory) < 0)
		error = errno;
	if (error)
		fprintf(stderr,
			"fplinux-session: DHCP state retained at %s: %s\n",
			dhcp->directory, strerror(error));
	return error;
}

void fplinux_session_wifi_dhcp_destroy(struct fplinux_session_wifi_dhcp *dhcp)
{
	free(dhcp);
}
