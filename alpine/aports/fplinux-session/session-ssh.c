/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "session-ssh.h"

#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef FPLINUX_WIFI_SSH_EXECUTABLE
#define FPLINUX_WIFI_SSH_EXECUTABLE "/usr/libexec/fplinux/wifi-ssh"
#endif

#define SSH_START_TIMEOUT_MS 10000

static const char *const auth_names[] = {
	[FPLINUX_UI_SSH_PASSWORD] = "password",
	[FPLINUX_UI_SSH_KEY] = "key",
	[FPLINUX_UI_SSH_EITHER] = "either",
};

static int spawn_helper(char *const args[], pid_t *child, int *fd)
{
	posix_spawn_file_actions_t actions;
	posix_spawnattr_t attributes;
	char *environment[] = { "PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL };
	sigset_t signals;
	pid_t spawned;
	int channel[2];
	int error;

	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, channel) < 0)
		return errno;
	error = posix_spawn_file_actions_init(&actions);
	if (error)
		goto out;
	error = posix_spawnattr_init(&attributes);
	if (error)
		goto out_actions;
	sigemptyset(&signals);
	error = posix_spawnattr_setsigmask(&attributes, &signals);
	if (!error)
		error = posix_spawnattr_setflags(&attributes,
						 POSIX_SPAWN_SETSIGMASK);
	if (!error)
		error = posix_spawn_file_actions_adddup2(&actions, channel[1],
							 STDIN_FILENO);
	if (!error)
		error = posix_spawn_file_actions_adddup2(&actions, channel[1],
							 STDOUT_FILENO);
	if (!error)
		error = posix_spawn(&spawned, FPLINUX_WIFI_SSH_EXECUTABLE,
				    &actions, &attributes, args, environment);
	posix_spawnattr_destroy(&attributes);
out_actions:
	posix_spawn_file_actions_destroy(&actions);
out:
	close(channel[1]);
	if (error)
		close(channel[0]);
	else {
		*child = spawned;
		*fd = channel[0];
	}
	return error;
}

static bool parse_state(const char *text, struct fplinux_ui_ssh_state *state)
{
	unsigned int enabled, allow_root, password, key, root_password,
		root_key;
	char auth[9];
	int offset = -1;
	size_t length;
	const char *fingerprint;
	enum fplinux_ui_ssh_auth method;

	if (sscanf(text,
		   "enabled=%1u\nauth=%8[a-z]\nallow_root=%1u\n"
		   "has_password=%1u\nhas_key=%1u\n"
		   "root_has_password=%1u\nroot_has_key=%1u\nfingerprint=%n",
		   &enabled, auth, &allow_root, &password, &key, &root_password,
		   &root_key, &offset) != 7 ||
	    offset < 0 || enabled > 1 || allow_root > 1 || password > 1 ||
	    key > 1 || root_password > 1 || root_key > 1)
		return false;
	if (!strcmp(auth, auth_names[FPLINUX_UI_SSH_PASSWORD]))
		method = FPLINUX_UI_SSH_PASSWORD;
	else if (!strcmp(auth, auth_names[FPLINUX_UI_SSH_KEY]))
		method = FPLINUX_UI_SSH_KEY;
	else if (!strcmp(auth, auth_names[FPLINUX_UI_SSH_EITHER]))
		method = FPLINUX_UI_SSH_EITHER;
	else
		return false;
	fingerprint = text + offset;
	length = strcspn(fingerprint, "\n");
	if (length >= sizeof(state->fingerprint) ||
	    strcmp(fingerprint + length, "\n") ||
	    (length && strncmp(fingerprint, "SHA256:", 7)))
		return false;
	state->auth = method;
	state->enabled = enabled;
	state->allow_root = allow_root;
	state->has_password = password;
	state->has_key = key;
	state->root_has_password = root_password;
	state->root_has_key = root_key;
	memcpy(state->fingerprint, fingerprint, length);
	state->fingerprint[length] = '\0';
	return true;
}

static pid_t reap(pid_t child, int *status, int flags)
{
	pid_t waited;

	do {
		waited = waitpid(child, status, flags);
	} while (waited < 0 && errno == EINTR);
	return waited;
}

static int run_control(struct fplinux_session_ssh *ssh, const char *command,
		       const char *argument, const char *input)
{
	char *args[] = { FPLINUX_WIFI_SSH_EXECUTABLE, (char *)command,
			 (char *)argument, NULL };
	struct timeval timeout = { .tv_sec = 10 };
	char output[256];
	size_t length = 0;
	pid_t child;
	ssize_t count;
	int status, error, fd;

	error = spawn_helper(args, &child, &fd);
	if (error)
		return error;
	if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) <
	    0) {
		error = errno;
		goto done;
	}
	if (input) {
		size_t remaining = strlen(input);

		while (remaining) {
			count = send(fd, input, remaining, MSG_NOSIGNAL);
			if (count < 0 && errno == EINTR)
				continue;
			if (count <= 0) {
				error = count < 0 ? errno : EIO;
				goto done;
			}
			input += count;
			remaining -= (size_t)count;
		}
	}
	shutdown(fd, SHUT_WR);
	do {
		count = read(fd, output + length, sizeof(output) - 1 - length);
		if (count > 0)
			length += (size_t)count;
	} while ((count > 0 && length < sizeof(output) - 1) ||
		 (count < 0 && errno == EINTR));
	if (count < 0)
		error = errno == EAGAIN ? ETIMEDOUT : errno;
	else if (length == sizeof(output) - 1)
		error = EOVERFLOW;
done:
	close(fd);
	if (error)
		kill(child, SIGKILL);
	if (reap(child, &status, 0) != child || !WIFEXITED(status) ||
	    WEXITSTATUS(status))
		return error ? error : EIO;
	if (error)
		return error;
	output[length] = '\0';
	return parse_state(output, &ssh->state) ? 0 : EIO;
}

void fplinux_session_ssh_init(struct fplinux_session_ssh *ssh, bool available)
{
	*ssh = (struct fplinux_session_ssh){
		.state = { .auth = FPLINUX_UI_SSH_PASSWORD },
		.ready_fd = -1,
	};
	ssh->state.available = access(FPLINUX_WIFI_SSH_EXECUTABLE, X_OK) == 0;
	ssh->state.wifi_available = available && ssh->state.available;
	if (ssh->state.available)
		ssh->state.error = run_control(ssh, "state", NULL, NULL);
}

static void close_ready(struct fplinux_session_ssh *ssh)
{
	if (ssh->ready_fd >= 0)
		close(ssh->ready_fd);
	ssh->ready_fd = -1;
}

void fplinux_session_ssh_stop(struct fplinux_session_ssh *ssh)
{
	if (ssh->listener) {
		/* Closing the listener's lifetime pipe also closes its transports. */
		kill(ssh->listener, SIGKILL);
		reap(ssh->listener, NULL, 0);
		ssh->listener = 0;
	}
	close_ready(ssh);
	ssh->state.listening = false;
	ssh->state.address[0] = '\0';
	ssh->address[0] = '\0';
	ssh->interface = 0;
	ssh->deadline = 0;
}

int fplinux_session_ssh_request(struct fplinux_session_ssh *ssh,
				const struct fplinux_ui_ssh_request *request)
{
	const char *account = request->root ? "root" : "fplinux";
	int error;

	if (!ssh->state.available)
		return ENODEV;
	if (!ssh->state.wifi_available &&
	    request->action != FPLINUX_UI_SSH_STATUS &&
	    (request->action != FPLINUX_UI_SSH_SET_PASSWORD || request->root))
		return ENODEV;
	switch (request->action) {
	case FPLINUX_UI_SSH_STATUS:
		return run_control(ssh, "state", NULL, NULL);
	case FPLINUX_UI_SSH_SET_ENABLED:
		error = run_control(ssh, "enabled",
				    request->enabled ? "1" : "0", NULL);
		break;
	case FPLINUX_UI_SSH_SET_AUTH:
		if ((unsigned int)request->auth >=
		    sizeof(auth_names) / sizeof(auth_names[0]))
			return EINVAL;
		error = run_control(ssh, "auth", auth_names[request->auth],
				    NULL);
		break;
	case FPLINUX_UI_SSH_SET_PASSWORD:
		error = run_control(ssh, "password", account, request->value);
		break;
	case FPLINUX_UI_SSH_SET_KEY:
		error = run_control(ssh, "key", account, request->value);
		break;
	case FPLINUX_UI_SSH_SET_ROOT:
		error = run_control(ssh, "root", request->enabled ? "1" : "0",
				    NULL);
		break;
	default:
		return EINVAL;
	}
	if (!error) {
		fplinux_session_ssh_stop(ssh);
		ssh->state.error = 0;
	}
	return error;
}

static bool has_credentials(const struct fplinux_ui_ssh_state *state)
{
	bool password = state->has_password ||
			(state->allow_root && state->root_has_password);
	bool key = state->has_key || (state->allow_root && state->root_has_key);

	switch (state->auth) {
	case FPLINUX_UI_SSH_PASSWORD:
		return password;
	case FPLINUX_UI_SSH_KEY:
		return key;
	case FPLINUX_UI_SSH_EITHER:
		return password || key;
	}
	return false;
}

static void check_listener(struct fplinux_session_ssh *ssh, uint64_t now)
{
	if (ssh->listener && reap(ssh->listener, NULL, WNOHANG) != 0) {
		ssh->listener = 0;
		close_ready(ssh);
		ssh->state.listening = false;
		ssh->state.address[0] = '\0';
		ssh->state.error = EIO;
	}
	if (ssh->ready_fd >= 0) {
		char ready;
		ssize_t size = recv(ssh->ready_fd, &ready, 1, MSG_DONTWAIT);

		if (size == 1 && ready == '1') {
			close_ready(ssh);
			ssh->state.listening = true;
			strcpy(ssh->state.address, ssh->address);
		} else if (now >= ssh->deadline) {
			kill(ssh->listener, SIGKILL);
			reap(ssh->listener, NULL, 0);
			ssh->listener = 0;
			close_ready(ssh);
			ssh->state.error = ETIMEDOUT;
		}
	}
}

void fplinux_session_ssh_update(struct fplinux_session_ssh *ssh,
				unsigned int interface, const char *name,
				const char *address, uint64_t now)
{
	char *args[] = { FPLINUX_WIFI_SSH_EXECUTABLE, "serve", (char *)name,
			 (char *)address, NULL };

	if ((access("/run/fplinux-card-trial", F_OK) == 0 &&
	     access("/run/fplinux-card-trial/released", F_OK) != 0) ||
	    !ssh->state.wifi_available || !ssh->state.enabled ||
	    !has_credentials(&ssh->state) || !interface || !address[0]) {
		if (ssh->interface) {
			fplinux_session_ssh_stop(ssh);
			ssh->state.error = 0;
		}
		return;
	}
	if (ssh->interface == interface && !strcmp(ssh->address, address)) {
		check_listener(ssh, now);
		return;
	}
	fplinux_session_ssh_stop(ssh);
	ssh->interface = interface;
	strcpy(ssh->address, address);
	ssh->state.error = spawn_helper(args, &ssh->listener, &ssh->ready_fd);
	if (!ssh->state.error) {
		shutdown(ssh->ready_fd, SHUT_WR);
		ssh->deadline = now + SSH_START_TIMEOUT_MS;
	}
}
