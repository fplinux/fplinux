/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "session-bluetooth.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdlib.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "session-core.h"

#ifndef FPLINUX_BLUETOOTH_RECEIVE_EXECUTABLE
#define FPLINUX_BLUETOOTH_RECEIVE_EXECUTABLE "/usr/bin/fplinux-bluetooth"
#endif

enum source {
	LISTENER,
	LEASE,
	CONTROL,
	WORKER,
};

struct fplinux_session_bluetooth {
	const char *home;
	uid_t app_uid;
	gid_t app_gid;
	int fd;
	int listener;
	int lease;
	int control;
	int worker_fd;
	pid_t worker;
	uint32_t last_id;
	uint32_t active_offer;
	bool automatic_receive;
	bool worker_failed;
};

static bool watch(const struct fplinux_session_bluetooth *bluetooth, int fd,
		  enum source source)
{
	struct epoll_event event = { .events = EPOLLIN, .data.u32 = source };

	return epoll_ctl(bluetooth->fd, EPOLL_CTL_ADD, fd, &event) == 0;
}

static bool watch_listener(const struct fplinux_session_bluetooth *bluetooth,
			   bool enabled)
{
	struct epoll_event event = {
		.events = enabled ? EPOLLIN : 0,
		.data.u32 = LISTENER,
	};

	return epoll_ctl(bluetooth->fd, EPOLL_CTL_MOD, bluetooth->listener,
			 &event) == 0;
}

static int open_listener(void)
{
	const struct sockaddr_un address = {
		.sun_family = AF_UNIX,
		.sun_path = FPLINUX_BLUETOOTH_RECEIVE_SOCKET,
	};
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK,
			0);
	if (fd < 0)
		return -1;
	if (bind(fd, (const struct sockaddr *)&address, sizeof(address)) < 0) {
		struct stat entry;
		if (errno != EADDRINUSE ||
		    lstat(address.sun_path, &entry) < 0 ||
		    entry.st_uid != geteuid() || !S_ISSOCK(entry.st_mode) ||
		    connect(fd, (const struct sockaddr *)&address,
			    sizeof(address)) == 0 ||
		    errno != ECONNREFUSED || unlink(address.sun_path) < 0 ||
		    bind(fd, (const struct sockaddr *)&address,
			 sizeof(address)) < 0)
			goto fail;
	}
	if (chmod(address.sun_path, 0666) == 0 && listen(fd, 4) == 0)
		return fd;
	unlink(address.sun_path);
fail:
	close(fd);
	return -1;
}

static _Noreturn void
run_worker(const struct fplinux_session_bluetooth *bluetooth, int control)
{
	int control_copy = fcntl(control, F_DUPFD_CLOEXEC, 5);
	int listener_copy = fcntl(bluetooth->listener, F_DUPFD_CLOEXEC, 5);
	if (control_copy < 0 || listener_copy < 0 ||
	    dup2(control_copy, FPLINUX_BLUETOOTH_RECEIVE_CONTROL_FD) < 0 ||
	    dup2(listener_copy, FPLINUX_BLUETOOTH_RECEIVE_LISTENER_FD) < 0)
		_exit(126);
	if (geteuid() == 0 &&
	    (setgroups(0, NULL) < 0 || setgid(bluetooth->app_gid) < 0 ||
	     setuid(bluetooth->app_uid) < 0))
		_exit(126);
	if (geteuid() != bluetooth->app_uid || getegid() != bluetooth->app_gid)
		_exit(126);
	sigset_t signals;
	sigemptyset(&signals);
	if (sigprocmask(SIG_SETMASK, &signals, NULL) < 0)
		_exit(126);
	umask(0077);
	execl(FPLINUX_BLUETOOTH_RECEIVE_EXECUTABLE,
	      FPLINUX_BLUETOOTH_RECEIVE_EXECUTABLE,
	      FPLINUX_BLUETOOTH_RECEIVE_WORKER, bluetooth->home, (char *)NULL);
	_exit(127);
}

static bool send_command(int fd,
			 enum fplinux_bluetooth_receive_command_type type,
			 uint32_t id, uint32_t previous_id, bool accept)
{
	struct fplinux_bluetooth_receive_command command = {
		.type = type,
		.id = id,
		.previous_id = previous_id,
		.accept = accept,
	};
	return fplinux_bluetooth_command_send(fd, &command);
}

static pid_t reap_worker(pid_t worker, int *status, int options)
{
	pid_t result;

	do {
		result = waitpid(worker, status, options);
	} while (result < 0 && errno == EINTR);
	return result;
}

static bool start_worker(struct fplinux_session_bluetooth *bluetooth)
{
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK,
		       0, pair) < 0)
		return false;
	if (!send_command(pair[0], FPLINUX_BLUETOOTH_RECEIVE_POLICY, 0,
			  bluetooth->last_id, true) ||
	    !watch(bluetooth, pair[0], CONTROL) ||
	    !watch_listener(bluetooth, false))
		goto fail;
	pid_t worker = fork();
	if (worker == 0) {
		close(pair[0]);
		run_worker(bluetooth, pair[1]);
	}
	if (worker < 0)
		goto fail;
	int worker_fd = syscall(SYS_pidfd_open, worker, 0);
	if (worker_fd < 0 || !watch(bluetooth, worker_fd, WORKER)) {
		close(worker_fd);
		kill(worker, SIGKILL);
		reap_worker(worker, NULL, 0);
		goto fail;
	}
	close(pair[1]);
	bluetooth->control = pair[0];
	bluetooth->worker_fd = worker_fd;
	bluetooth->worker = worker;
	return true;
fail:
	close(pair[0]);
	close(pair[1]);
	watch_listener(bluetooth, true);
	return false;
}

static void start_if_wanted(struct fplinux_session_bluetooth *bluetooth)
{
	if (bluetooth->automatic_receive && bluetooth->lease < 0 &&
	    !bluetooth->worker && !bluetooth->worker_failed)
		bluetooth->worker_failed = !start_worker(bluetooth);
}

struct fplinux_session_bluetooth *
fplinux_session_bluetooth_create(const struct fplinux_session_options *options)
{
	if (access(FPLINUX_BLUETOOTH_RECEIVE_EXECUTABLE, X_OK) < 0)
		return NULL;
	struct fplinux_session_bluetooth *bluetooth =
		malloc(sizeof(*bluetooth));
	if (bluetooth == NULL)
		return NULL;
	*bluetooth = (struct fplinux_session_bluetooth){
		.home = options->home,
		.app_uid = options->app_uid,
		.app_gid = options->app_gid,
		.fd = epoll_create1(EPOLL_CLOEXEC),
		.listener = -1,
		.lease = -1,
		.control = -1,
		.worker_fd = -1,
	};
	if (bluetooth->fd >= 0) {
		bluetooth->listener = open_listener();
		if (bluetooth->listener >= 0 &&
		    watch(bluetooth, bluetooth->listener, LISTENER))
			return bluetooth;
	}
	fplinux_session_bluetooth_destroy(bluetooth);
	return NULL;
}

void fplinux_session_bluetooth_destroy(
	struct fplinux_session_bluetooth *bluetooth)
{
	if (bluetooth == NULL)
		return;
	close(bluetooth->control);
	if (bluetooth->worker)
		reap_worker(bluetooth->worker, NULL, 0);
	close(bluetooth->worker_fd);
	close(bluetooth->lease);
	close(bluetooth->fd);
	if (bluetooth->listener >= 0) {
		close(bluetooth->listener);
		unlink(FPLINUX_BLUETOOTH_RECEIVE_SOCKET);
	}
	free(bluetooth);
}

int fplinux_session_bluetooth_fd(
	const struct fplinux_session_bluetooth *bluetooth)
{
	return bluetooth != NULL ? bluetooth->fd : -1;
}

bool fplinux_session_bluetooth_busy(
	const struct fplinux_session_bluetooth *bluetooth)
{
	return bluetooth && (bluetooth->active_offer || bluetooth->lease >= 0);
}

static bool receive_worker_event(struct fplinux_session_bluetooth *bluetooth,
				 struct fplinux_session_bluetooth_event *event)
{
	if (bluetooth->control < 0)
		return false;
	int result = fplinux_bluetooth_event_receive(bluetooth->control, event);
	if (result == 1) {
		if (event->state == FPLINUX_SESSION_BLUETOOTH_OFFER)
			bluetooth->last_id = event->id;
		switch (event->state) {
		case FPLINUX_SESSION_BLUETOOTH_OFFER:
		case FPLINUX_SESSION_BLUETOOTH_TRANSFERRING:
			bluetooth->active_offer = event->id;
			break;
		case FPLINUX_SESSION_BLUETOOTH_COMPLETE:
		case FPLINUX_SESSION_BLUETOOTH_FAILED:
		case FPLINUX_SESSION_BLUETOOTH_CLEARED:
			if (bluetooth->active_offer == event->id)
				bluetooth->active_offer = 0;
			break;
		default:
			break;
		}
		return true;
	}
	if (result < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
		return false;
	close(bluetooth->control);
	bluetooth->control = -1;
	return false;
}

static bool finish_worker(struct fplinux_session_bluetooth *bluetooth,
			  struct fplinux_session_bluetooth_event *event)
{
	if (bluetooth->control >= 0 && receive_worker_event(bluetooth, event))
		return true;
	int status;
	pid_t reaped = reap_worker(bluetooth->worker, &status, WNOHANG);
	if (!reaped)
		return false;
	bluetooth->worker_failed = reaped < 0 || !WIFEXITED(status) ||
				   WEXITSTATUS(status) != 0;
	close(bluetooth->worker_fd);
	bluetooth->worker_fd = -1;
	bluetooth->worker = 0;
	bluetooth->active_offer = 0;
	watch_listener(bluetooth, true);
	start_if_wanted(bluetooth);
	*event = (struct fplinux_session_bluetooth_event){
		.state = FPLINUX_SESSION_BLUETOOTH_STOPPED,
	};
	return true;
}

static bool accept_lease(struct fplinux_session_bluetooth *bluetooth)
{
	int candidate = accept4(bluetooth->listener, NULL, NULL,
				SOCK_CLOEXEC | SOCK_NONBLOCK);
	if (candidate < 0)
		return false;
	bool granted = bluetooth->lease < 0 &&
		       watch(bluetooth, candidate, LEASE);
	const char reply = granted ? FPLINUX_BLUETOOTH_RECEIVE_LEASE_GRANTED :
				     FPLINUX_BLUETOOTH_RECEIVE_LEASE_BUSY;
	if (send(candidate, &reply, sizeof(reply), MSG_NOSIGNAL) ==
		    sizeof(reply) &&
	    granted) {
		bluetooth->lease = candidate;
		return true;
	}
	close(candidate);
	return false;
}

bool fplinux_session_bluetooth_receive(
	struct fplinux_session_bluetooth *bluetooth,
	struct fplinux_session_bluetooth_event *event)
{
	struct epoll_event ready;

	while (epoll_wait(bluetooth->fd, &ready, 1, 0) > 0) {
		switch (ready.data.u32) {
		case LISTENER:
			if (!bluetooth->worker && accept_lease(bluetooth)) {
				*event = (struct fplinux_session_bluetooth_event){
					.state = FPLINUX_SESSION_BLUETOOTH_BUSY,
				};
				return true;
			}
			return false;
		case LEASE:
			close(bluetooth->lease);
			bluetooth->lease = -1;
			start_if_wanted(bluetooth);
			break;
		case CONTROL:
			if (receive_worker_event(bluetooth, event))
				return true;
			break;
		case WORKER:
			return finish_worker(bluetooth, event);
		}
	}
	return false;
}

bool fplinux_session_bluetooth_decide(
	struct fplinux_session_bluetooth *bluetooth, uint32_t id, bool accept)
{
	return id != 0 && bluetooth != NULL && bluetooth->control >= 0 &&
	       send_command(bluetooth->control,
			    FPLINUX_BLUETOOTH_RECEIVE_DECISION, id, 0, accept);
}

bool fplinux_session_bluetooth_configure(
	struct fplinux_session_bluetooth *bluetooth, bool powered,
	bool receive_enabled)
{
	if (bluetooth == NULL)
		return false;
	bool automatic_receive = powered && receive_enabled;
	if (bluetooth->automatic_receive == automatic_receive)
		return true;
	if (bluetooth->control >= 0 &&
	    !send_command(bluetooth->control, FPLINUX_BLUETOOTH_RECEIVE_POLICY,
			  0, 0, automatic_receive) &&
	    errno != EPIPE && errno != ECONNRESET)
		return false;
	bluetooth->automatic_receive = automatic_receive;
	bluetooth->worker_failed = false;
	start_if_wanted(bluetooth);
	return true;
}
