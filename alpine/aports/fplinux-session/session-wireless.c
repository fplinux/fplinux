/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "session-wireless.h"
#include "session-ssh.h"
#include "session-wifi-dhcp.h"
#include "session-wifi-station.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef FPLINUX_RADIO_SERVICE_EXECUTABLE
#define FPLINUX_RADIO_SERVICE_EXECUTABLE "/usr/libexec/fplinux/radio-service"
#endif

#define WIFI_ACTIVE_POLL_MS 250
#define WIFI_IDLE_POLL_MS 1000
#define WIFI_SERVICE_RETRY_MS 2000

struct wireless_interface {
	unsigned int index;
	char name[IFNAMSIZ];
};

struct wifi_request {
	uint32_t ticket;
	struct fplinux_ui_wifi_request action;
};

struct wifi_result {
	uint32_t ticket;
	enum fplinux_ui_wifi_result result;
	struct fplinux_ui_wifi_network connected;
};

enum wifi_service_request {
	WIFI_SERVICE_UNSET,
	WIFI_SERVICE_STOPPED,
	WIFI_SERVICE_STARTED,
};

struct wifi_worker {
	struct fplinux_session_wifi_station *station;
	unsigned int interface_index;
	enum wifi_service_request service_applied;
	enum wifi_service_request service_retry;
	uint64_t service_retry_at;
	bool enabled;
	struct fplinux_session_wifi_dhcp *dhcp;
	enum fplinux_session_wifi_dhcp_state dhcp_state;
	int cleanup_error;
	bool association;
	char address[16];
	uint32_t operation;
	bool connecting;
	bool waiting_for_address;
};

struct fplinux_session_wireless {
	pthread_t thread;
	pthread_mutex_t mutex;
	int command[2];
	int notification[2];
	bool stop;
	bool radio;
	bool pending;
	bool requested;
	bool ready;
	int worker_error;
	int result_error;
	struct fplinux_session_wireless_state state;
	struct fplinux_ui_wifi_state wifi_state;
	struct wifi_request wifi_request;
	struct wifi_result wifi_result;
	struct fplinux_ui_ssh_state ssh_state;
	struct fplinux_ui_ssh_request ssh_request;
	uint32_t ssh_ticket;
	uint32_t ssh_result_ticket;
	int ssh_result_error;
};

/* A zero index means absent; ambiguity and failures are explicit errors. */
static int find_interface(struct wireless_interface *selected)
{
	struct if_nameindex *interfaces, *entry;
	int error = 0;

	memset(selected, 0, sizeof(*selected));
	interfaces = if_nameindex();
	if (!interfaces)
		return errno;
	for (entry = interfaces; entry->if_index && entry->if_name; ++entry) {
		char path[sizeof("/sys/class/net//phy80211") + IFNAMSIZ];
		struct stat status;

		if (snprintf(path, sizeof(path), "/sys/class/net/%s/phy80211",
			     entry->if_name) >= (int)sizeof(path)) {
			error = ENAMETOOLONG;
			break;
		}
		if (stat(path, &status) < 0) {
			if (errno == ENOENT || errno == ENODEV)
				continue;
			error = errno;
			break;
		}
		if (selected->index) {
			error = EOPNOTSUPP;
			break;
		}
		selected->index = entry->if_index;
		snprintf(selected->name, sizeof(selected->name), "%s",
			 entry->if_name);
	}
	if_freenameindex(interfaces);
	return error;
}

static int interface_flags(const struct wireless_interface *interface, bool set,
			   bool enabled, bool *actual)
{
	struct ifreq request = { 0 };
	int fd, error = 0;

	fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return errno;
	snprintf(request.ifr_name, sizeof(request.ifr_name), "%s",
		 interface->name);
	if (ioctl(fd, SIOCGIFFLAGS, &request) < 0) {
		error = errno;
	} else if (set) {
		if (enabled)
			request.ifr_flags |= IFF_UP;
		else
			request.ifr_flags &= ~IFF_UP;
		if (ioctl(fd, SIOCSIFFLAGS, &request) < 0)
			error = errno;
	} else {
		*actual = (request.ifr_flags & IFF_UP) != 0;
	}
	close(fd);
	return error;
}

static int enable_interface(const struct wireless_interface *interface)
{
	char path[sizeof("/sys/class/net//device/wlan_start") + IFNAMSIZ];
	ssize_t written;
	int fd;
	int error;

	snprintf(path, sizeof(path), "/sys/class/net/%s/device/wlan_start",
		 interface->name);
	fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		if (errno == ENOENT)
			return interface_flags(interface, true, true, NULL);
		return errno;
	}
	do {
		written = write(fd, "1\n", 2);
	} while (written < 0 && errno == EINTR);
	error = written == 2 ? 0 : written < 0 ? errno : EIO;
	close(fd);
	return error;
}

static void snapshot(struct fplinux_session_wireless_state *state,
		     struct wireless_interface *interface)
{
	memset(state, 0, sizeof(*state));
	state->error = find_interface(interface);
	if (!state->error && interface->index) {
		state->supported = true;
		state->error = interface_flags(interface, false, false,
					       &state->enabled);
		state->known = !state->error;
	}
}

static int operate(bool enabled, struct fplinux_session_wireless_state *state,
		   struct wireless_interface *observed)
{
	struct wireless_interface interface = *observed;
	int error;

	if (!state->known)
		return state->error ? state->error : ENODEV;
	error = enabled ? enable_interface(&interface) :
			  interface_flags(&interface, true, false, NULL);
	snapshot(state, observed);
	if (error)
		return error;
	if (state->error)
		return state->error;
	if (!observed->index || observed->index != interface.index)
		return ENODEV;
	if (!state->known || state->enabled != enabled)
		return EIO;
	return 0;
}

static int run_wifi_service(bool start)
{
	char *arguments[] = { FPLINUX_RADIO_SERVICE_EXECUTABLE, "wifi",
			      start ? "start" : "stop", NULL };
	char *environment[] = { "PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL };
	posix_spawnattr_t attributes;
	sigset_t signals;
	pid_t child, reaped;
	int status, error;

	if (start && fplinux_session_wifi_station_has_manual_manager())
		return EBUSY;
	error = posix_spawnattr_init(&attributes);
	if (error)
		return error;
	sigemptyset(&signals);
	error = posix_spawnattr_setsigmask(&attributes, &signals);
	if (!error)
		error = posix_spawnattr_setflags(&attributes,
						 POSIX_SPAWN_SETSIGMASK);
	if (!error)
		error = posix_spawn(&child, FPLINUX_RADIO_SERVICE_EXECUTABLE,
				    NULL, &attributes, arguments, environment);
	posix_spawnattr_destroy(&attributes);
	if (error)
		return error;
	do {
		reaped = waitpid(child, &status, 0);
	} while (reaped < 0 && errno == EINTR);
	if (reaped < 0)
		return errno;
	if (!WIFEXITED(status))
		return EIO;
	if (WEXITSTATUS(status) == 124)
		return ETIMEDOUT;
	return WEXITSTATUS(status) ? EIO : 0;
}

static uint64_t monotonic_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int request_wifi_service(struct wifi_worker *wifi, bool start)
{
	enum wifi_service_request request = start ? WIFI_SERVICE_STARTED :
						    WIFI_SERVICE_STOPPED;
	int error = run_wifi_service(start);

	if (error) {
		wifi->service_retry = request;
		wifi->service_retry_at = monotonic_ms() + WIFI_SERVICE_RETRY_MS;
	} else {
		wifi->service_applied = request;
		wifi->service_retry = WIFI_SERVICE_UNSET;
	}
	return error;
}

static int wifi_service_wait(const struct wifi_worker *wifi,
			     const struct fplinux_session_wireless_state *state,
			     bool has_supplicant)
{
	enum wifi_service_request request;
	uint64_t now;

	if (!has_supplicant || state->error)
		return -1;
	request = state->known && state->enabled ? WIFI_SERVICE_STARTED :
						   WIFI_SERVICE_STOPPED;
	if (request != wifi->service_retry)
		return request == wifi->service_applied ? -1 : 0;
	now = monotonic_ms();
	return now < wifi->service_retry_at ?
		       (int)(wifi->service_retry_at - now) :
		       0;
}

static void wake(int fd)
{
	char byte = 1;
	ssize_t result;

	do {
		result = write(fd, &byte, sizeof(byte));
	} while (result < 0 && errno == EINTR);
}

static void drain(int fd)
{
	char buffer[128];
	ssize_t result;

	do {
		result = read(fd, buffer, sizeof(buffer));
	} while (result > 0 || (result < 0 && errno == EINTR));
}

static void publish(struct fplinux_session_wireless *wireless,
		    const struct fplinux_session_wireless_state *state,
		    const struct fplinux_ui_wifi_state *wifi_state,
		    struct wifi_result wifi_result, bool result_ready,
		    int error, bool force_notification)
{
	bool changed;

	pthread_mutex_lock(&wireless->mutex);
	changed =
		force_notification || result_ready || wifi_result.ticket ||
		wireless->state.supported != state->supported ||
		wireless->state.known != state->known ||
		wireless->state.enabled != state->enabled ||
		wireless->state.error != state->error ||
		memcmp(&wireless->wifi_state, wifi_state, sizeof(*wifi_state));
	wireless->state = *state;
	wireless->wifi_state = *wifi_state;
	if (wifi_result.ticket)
		wireless->wifi_result = wifi_result;
	if (result_ready) {
		wireless->pending = false;
		wireless->ready = true;
		wireless->result_error = error;
	}
	pthread_mutex_unlock(&wireless->mutex);
	if (changed)
		wake(wireless->notification[1]);
}

static void publish_ssh(struct fplinux_session_wireless *wireless,
			const struct fplinux_ui_ssh_state *state,
			uint32_t ticket, int error)
{
	bool changed;

	pthread_mutex_lock(&wireless->mutex);
	changed = memcmp(&wireless->ssh_state, state, sizeof(*state)) != 0;
	wireless->ssh_state = *state;
	if (ticket) {
		wireless->ssh_ticket = 0;
		wireless->ssh_result_ticket = ticket;
		wireless->ssh_result_error = error;
	}
	pthread_mutex_unlock(&wireless->mutex);
	if (changed || ticket)
		wake(wireless->notification[1]);
}

static int open_listener(void)
{
	struct sockaddr_nl address = { .nl_family = AF_NETLINK,
				       .nl_groups = RTMGRP_LINK };
	int fd, error;

	fd = socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC,
		    NETLINK_ROUTE);
	if (fd < 0)
		return -1;
	if (bind(fd, (struct sockaddr *)&address, sizeof(address)) == 0)
		return fd;
	error = errno;
	close(fd);
	errno = error;
	return -1;
}

static int drain_listener(int fd)
{
	char buffer[8192];
	ssize_t result;

	do {
		result = recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT);
	} while (result > 0 || (result < 0 && errno == EINTR));
	if (result < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
	    errno != ENOBUFS)
		return errno;
	return result == 0 ? EIO : 0;
}

static int stop_address(struct wifi_worker *wifi, bool retry)
{
	int error;

	if (wifi->cleanup_error && !retry)
		return wifi->cleanup_error;
	error = fplinux_session_wifi_dhcp_stop(wifi->dhcp);
	if (error) {
		wifi->cleanup_error = error;
		wifi->dhcp_state = FPLINUX_SESSION_WIFI_DHCP_FAILED;
		wifi->address[0] = '\0';
		return error;
	}
	fplinux_session_wifi_dhcp_destroy(wifi->dhcp);
	wifi->dhcp = NULL;
	wifi->cleanup_error = 0;
	wifi->association = false;
	wifi->address[0] = '\0';
	wifi->dhcp_state = FPLINUX_SESSION_WIFI_DHCP_WAITING;
	return 0;
}

static struct wifi_result complete_wifi(struct wifi_worker *wifi,
					enum fplinux_ui_wifi_result result)
{
	struct wifi_result reply = { .ticket = wifi->operation,
				     .result = result };

	wifi->operation = 0;
	wifi->connecting = false;
	wifi->waiting_for_address = false;
	return reply;
}

static struct wifi_result stop_wifi(struct wifi_worker *wifi,
				    int *cleanup_error)
{
	int error = stop_address(wifi, true);

	if (error && !*cleanup_error)
		*cleanup_error = error;
	fplinux_session_wifi_station_destroy(wifi->station);
	wifi->station = NULL;
	wifi->interface_index = 0;
	return complete_wifi(wifi, error ? FPLINUX_UI_WIFI_ADDRESS_FAILED :
					   FPLINUX_UI_WIFI_NETWORK_UNAVAILABLE);
}

static void create_wifi_station(struct wifi_worker *wifi,
				const struct wireless_interface *interface,
				bool enabled)
{
	wifi->station =
		fplinux_session_wifi_station_create(interface->name, NULL);
	if (wifi->station) {
		wifi->interface_index = interface->index;
		wifi->enabled = enabled;
	}
}

static struct wifi_result
refresh_wifi(struct wifi_worker *wifi,
	     const struct wireless_interface *interface,
	     const struct fplinux_session_wireless_state *state,
	     bool has_supplicant, int *cleanup_error)
{
	struct wifi_result result = { 0 };

	if (wifi->station && (!has_supplicant || !state->known ||
			      wifi->enabled != state->enabled ||
			      wifi->interface_index != interface->index))
		result = stop_wifi(wifi, cleanup_error);
	if (wifi_service_wait(wifi, state, has_supplicant) == 0)
		request_wifi_service(wifi, state->enabled);
	if (!wifi->station && has_supplicant && state->known) {
		create_wifi_station(wifi, interface, state->enabled);
		if (wifi->station && wifi->enabled)
			fplinux_session_wifi_station_acquire(wifi->station);
	}
	return result;
}

static int change_wifi_power(struct wifi_worker *wifi, bool enabled,
			     bool has_supplicant,
			     struct fplinux_session_wireless_state *state,
			     struct wireless_interface *interface,
			     struct wifi_result *reply)
{
	unsigned int index;
	bool was_enabled;
	int error, cleanup_error = 0;

	snapshot(state, interface);
	if (!has_supplicant || !state->known)
		return operate(enabled, state, interface);
	index = interface->index;
	was_enabled = state->enabled;
	if (enabled) {
		error = request_wifi_service(wifi, true);
		snapshot(state, interface);
		if (!error)
			error = interface->index == index ?
					operate(true, state, interface) :
					ENODEV;
		if (error && error != EBUSY && !was_enabled && !state->enabled)
			request_wifi_service(wifi, false);
		return error;
	}
	if (was_enabled) {
		if (wifi->station && wifi->interface_index != index)
			*reply = stop_wifi(wifi, &cleanup_error);
		if (!wifi->station)
			create_wifi_station(wifi, interface, true);
		if (wifi->station &&
		    fplinux_session_wifi_station_acquire(wifi->station) ==
			    FPLINUX_UI_WIFI_BUSY)
			return EBUSY;
	}
	if (wifi->station) {
		struct wifi_result stopped = stop_wifi(wifi, &cleanup_error);

		if (stopped.ticket)
			*reply = stopped;
	}
	error = operate(false, state, interface);
	if (error)
		return error;
	error = request_wifi_service(wifi, false);
	if (error && was_enabled) {
		snapshot(state, interface);
		if (interface->index == index && state->known &&
		    !state->enabled &&
		    request_wifi_service(wifi, true) != EBUSY)
			operate(true, state, interface);
	}
	return error ? error : cleanup_error;
}

static struct wifi_result request_wifi(struct wifi_worker *wifi,
				       const struct wifi_request *request)
{
	struct wifi_result reply = {
		.ticket = request->ticket,
		.result = FPLINUX_UI_WIFI_FAILED,
	};
	struct fplinux_ui_wifi_request action = request->action;

	if (!wifi->station)
		goto clear;
	if (!wifi->enabled) {
		if (action.action == FPLINUX_UI_WIFI_FORGET)
			reply.result =
				fplinux_session_wifi_station_forget_saved(
					wifi->station, action.target);
		goto clear;
	}
	if (action.action == FPLINUX_UI_WIFI_CANCEL) {
		if (!wifi->operation || action.target != wifi->operation)
			goto clear;
		if (wifi->waiting_for_address)
			action.action = FPLINUX_UI_WIFI_DISCONNECT;
	} else if (wifi->operation) {
		reply.result = FPLINUX_UI_WIFI_BUSY;
		goto clear;
	}
	if (action.action == FPLINUX_UI_WIFI_RETRY_ADDRESS) {
		if (!wifi->association ||
		    wifi->dhcp_state != FPLINUX_SESSION_WIFI_DHCP_FAILED)
			goto clear;
		if (stop_address(wifi, true)) {
			reply.result = FPLINUX_UI_WIFI_ADDRESS_FAILED;
			goto clear;
		}
		wifi->operation = request->ticket;
		wifi->waiting_for_address = true;
		reply.ticket = 0;
		goto clear;
	}
	if (!fplinux_session_wifi_station_request(
		    wifi->station, &action, request->ticket, &reply.result)) {
		wifi->operation = request->ticket;
		wifi->connecting =
			action.action == FPLINUX_UI_WIFI_CONNECT ||
			action.action == FPLINUX_UI_WIFI_CONNECT_SAVED ||
			action.action == FPLINUX_UI_WIFI_CONNECT_HIDDEN;
		reply.ticket = 0;
	} else if (reply.result == FPLINUX_UI_WIFI_APPLIED &&
		   (request->action.action == FPLINUX_UI_WIFI_CANCEL ||
		    action.action == FPLINUX_UI_WIFI_DISCONNECT)) {
		if (stop_address(wifi, true))
			reply.result = FPLINUX_UI_WIFI_ADDRESS_FAILED;
		complete_wifi(wifi, reply.result);
	}
clear:
	explicit_bzero(action.key, sizeof(action.key));
	return reply;
}

static void wifi_address(struct wifi_worker *wifi, const char *interface)
{
	if (!wifi->association) {
		wifi->association = true;
		if (!wifi->dhcp)
			wifi->dhcp = fplinux_session_wifi_dhcp_start(interface);
		wifi->dhcp_state = wifi->dhcp && !wifi->cleanup_error ?
					   FPLINUX_SESSION_WIFI_DHCP_WAITING :
					   FPLINUX_SESSION_WIFI_DHCP_FAILED;
	}
	if (wifi->dhcp && !wifi->cleanup_error)
		wifi->dhcp_state = fplinux_session_wifi_dhcp_read(
			wifi->dhcp, wifi->address);
}

static struct wifi_result
update_wifi(struct wifi_worker *wifi,
	    const struct wireless_interface *interface,
	    struct fplinux_ui_wifi_state *state)
{
	struct wifi_result reply = { 0 };
	const struct fplinux_ui_wifi_state *station_state;
	uint32_t ticket;

	if (!wifi->station)
		return reply;
	if (wifi->enabled)
		fplinux_session_wifi_station_update(wifi->station);
	station_state = fplinux_session_wifi_station_state(wifi->station);
	*state = *station_state;
	if (!wifi->enabled) {
		state->power = FPLINUX_UI_WIFI_OFF;
		return reply;
	}
	state->power = FPLINUX_UI_WIFI_ON;
	if (fplinux_session_wifi_station_take_result(wifi->station, &ticket,
						     &reply.result) &&
	    wifi->operation && ticket == wifi->operation) {
		if (wifi->connecting &&
		    state->link == FPLINUX_UI_WIFI_ADDRESSING &&
		    reply.result == FPLINUX_UI_WIFI_APPLIED) {
			wifi->waiting_for_address = true;
		} else {
			reply = complete_wifi(wifi, reply.result);
		}
	}
	if (state->link != FPLINUX_UI_WIFI_ADDRESSING) {
		int error = stop_address(wifi, reply.ticket != 0);

		if (wifi->waiting_for_address)
			return complete_wifi(
				wifi,
				error ? FPLINUX_UI_WIFI_ADDRESS_FAILED :
					FPLINUX_UI_WIFI_NETWORK_UNAVAILABLE);
		if (error && reply.ticket &&
		    reply.result == FPLINUX_UI_WIFI_APPLIED)
			reply.result = FPLINUX_UI_WIFI_ADDRESS_FAILED;
		return reply;
	}
	wifi_address(wifi, interface->name);
	if (wifi->waiting_for_address &&
	    wifi->dhcp_state != FPLINUX_SESSION_WIFI_DHCP_WAITING) {
		enum fplinux_ui_wifi_result result =
			fplinux_session_wifi_station_commit(wifi->station);

		*state = *station_state;
		state->power = FPLINUX_UI_WIFI_ON;
		if (result == FPLINUX_UI_WIFI_NETWORK_UNAVAILABLE) {
			int error = stop_address(wifi, true);

			state->link = FPLINUX_UI_WIFI_DISCONNECTED;
			state->current = (struct fplinux_ui_wifi_network){ 0 };
			return complete_wifi(
				wifi, error ? FPLINUX_UI_WIFI_ADDRESS_FAILED :
					      result);
		}
		if (result == FPLINUX_UI_WIFI_APPLIED &&
		    wifi->dhcp_state == FPLINUX_SESSION_WIFI_DHCP_FAILED)
			result = FPLINUX_UI_WIFI_ADDRESS_FAILED;
		reply = complete_wifi(wifi, result);
		if (wifi->dhcp_state == FPLINUX_SESSION_WIFI_DHCP_BOUND &&
		    (result == FPLINUX_UI_WIFI_APPLIED ||
		     result == FPLINUX_UI_WIFI_PROFILE_FAILED))
			reply.connected = state->current;
	}
	if (wifi->dhcp_state == FPLINUX_SESSION_WIFI_DHCP_BOUND) {
		state->link = FPLINUX_UI_WIFI_CONNECTED;
		memcpy(state->address, wifi->address, sizeof(state->address));
	} else if (wifi->dhcp_state == FPLINUX_SESSION_WIFI_DHCP_FAILED) {
		state->link = FPLINUX_UI_WIFI_NO_ADDRESS;
	}
	return reply;
}

static enum fplinux_ui_wifi_result power_result(int error)
{
	switch (error) {
	case 0:
		return FPLINUX_UI_WIFI_APPLIED;
	case EBUSY:
		return FPLINUX_UI_WIFI_BUSY;
	case ETIMEDOUT:
		return FPLINUX_UI_WIFI_POWER_TIMEOUT;
	default:
		return FPLINUX_UI_WIFI_FAILED;
	}
}

static void *worker(void *context)
{
	struct fplinux_session_wireless *wireless = context;
	struct fplinux_session_wireless_state state = { 0 };
	struct fplinux_ui_wifi_state wifi_state = { 0 };
	struct wireless_interface interface = { 0 };
	struct wifi_worker wifi = { 0 };
	struct fplinux_session_ssh ssh;
	bool has_supplicant = wireless->radio &&
			      access("/sbin/wpa_supplicant", X_OK) == 0;
	struct pollfd fds[2] = { { .fd = wireless->command[0],
				   .events = POLLIN },
				 { .events = POLLIN } };
	int listener_error = 0;
	int initial_cleanup_error = 0;

	fds[1].fd = open_listener();
	if (fds[1].fd < 0) {
		listener_error = errno;
		state.error = listener_error;
	} else if (wireless->radio) {
		snapshot(&state, &interface);
	}
	refresh_wifi(&wifi, &interface, &state, has_supplicant,
		     &initial_cleanup_error);
	wifi_state.power = has_supplicant && state.known ?
				   (state.enabled ? FPLINUX_UI_WIFI_ON :
						    FPLINUX_UI_WIFI_OFF) :
				   FPLINUX_UI_WIFI_UNAVAILABLE;
	if (wifi.station)
		update_wifi(&wifi, &interface, &wifi_state);
	fplinux_session_ssh_init(&ssh, has_supplicant);
	publish_ssh(wireless, &ssh.state, 0, 0);
	publish(wireless, &state, &wifi_state, (struct wifi_result){ 0 }, false,
		0, true);
	for (;;) {
		struct wifi_request request;
		struct fplinux_ui_ssh_request ssh_request;
		uint32_t ssh_ticket;
		int ssh_error = 0;
		struct wifi_result reply = { 0 };
		struct wifi_result updated;
		bool stop, pending, requested;
		int ready, error = 0;
		int cleanup_error = 0;
		int timeout = wifi.station && wifi.enabled ?
				      (wifi.operation ? WIFI_ACTIVE_POLL_MS :
							WIFI_IDLE_POLL_MS) :
				      -1;
		int service_wait =
			wifi_service_wait(&wifi, &state, has_supplicant);

		if (service_wait >= 0 &&
		    (timeout < 0 || service_wait < timeout))
			timeout = service_wait;
		do {
			ready = poll(fds, 2, timeout);
		} while (ready < 0 && errno == EINTR);
		if (ready < 0) {
			listener_error = errno;
			state = (struct fplinux_session_wireless_state){
				.error = listener_error
			};
			pthread_mutex_lock(&wireless->mutex);
			wireless->state = state;
			wireless->wifi_state =
				(struct fplinux_ui_wifi_state){ 0 };
			wireless->worker_error = listener_error;
			if (wireless->wifi_request.ticket || wifi.operation)
				wireless->wifi_result = (struct wifi_result){
					.ticket =
						wireless->wifi_request.ticket ?
							wireless->wifi_request
								.ticket :
							wifi.operation,
					.result = FPLINUX_UI_WIFI_FAILED,
				};
			explicit_bzero(&wireless->wifi_request,
				       sizeof(wireless->wifi_request));
			if (wireless->pending) {
				wireless->pending = false;
				wireless->ready = true;
				wireless->result_error = listener_error;
			}
			pthread_mutex_unlock(&wireless->mutex);
			wake(wireless->notification[1]);
			break;
		}
		if (fds[0].revents)
			drain(fds[0].fd);
		pthread_mutex_lock(&wireless->mutex);
		stop = wireless->stop;
		pending = wireless->pending;
		requested = wireless->requested;
		request = wireless->wifi_request;
		ssh_ticket = wireless->ssh_ticket;
		ssh_request = wireless->ssh_request;
		explicit_bzero(&wireless->ssh_request,
			       sizeof(wireless->ssh_request));
		explicit_bzero(&wireless->wifi_request,
			       sizeof(wireless->wifi_request));
		pthread_mutex_unlock(&wireless->mutex);
		if (stop) {
			if (pending && wireless->radio && !listener_error)
				change_wifi_power(&wifi, requested,
						  has_supplicant, &state,
						  &interface, &reply);
			explicit_bzero(request.action.key,
				       sizeof(request.action.key));
			explicit_bzero(&ssh_request, sizeof(ssh_request));
			break;
		}
		if (fds[1].revents) {
			listener_error = drain_listener(fds[1].fd);
			if (listener_error) {
				close(fds[1].fd);
				fds[1].fd = -1;
				state = (struct fplinux_session_wireless_state){
					.error = listener_error
				};
			} else if (wireless->radio) {
				snapshot(&state, &interface);
			}
		}
		if (pending ||
		    (request.ticket &&
		     request.action.action == FPLINUX_UI_WIFI_SET_POWER)) {
			bool enable = pending ? requested :
						request.action.enabled;

			if (!wireless->radio ||
			    (!pending && (!has_supplicant || !state.known))) {
				error = ENODEV;
			} else if (listener_error) {
				error = listener_error;
			} else {
				error = change_wifi_power(&wifi, enable,
							  has_supplicant,
							  &state, &interface,
							  &reply);
			}
		}
		updated = refresh_wifi(&wifi, &interface, &state,
				       has_supplicant, &cleanup_error);
		if (updated.ticket)
			reply = updated;
		if (!error && cleanup_error)
			error = cleanup_error;
		if (!error && wifi.cleanup_error &&
		    (pending ||
		     (request.ticket &&
		      request.action.action == FPLINUX_UI_WIFI_SET_POWER)))
			error = wifi.cleanup_error;
		if (request.ticket) {
			reply = request.action.action ==
						FPLINUX_UI_WIFI_SET_POWER ?
					(struct wifi_result){
						.ticket = request.ticket,
						.result = power_result(error),
					} :
				cleanup_error ?
					(struct wifi_result){
						.ticket = request.ticket,
						.result =
							FPLINUX_UI_WIFI_ADDRESS_FAILED,
					} :
					request_wifi(&wifi, &request);
			explicit_bzero(request.action.key,
				       sizeof(request.action.key));
		}
		wifi_state = (struct fplinux_ui_wifi_state){ 0 };
		wifi_state.power = has_supplicant && state.known ?
					   (state.enabled ?
						    FPLINUX_UI_WIFI_ON :
						    FPLINUX_UI_WIFI_OFF) :
					   FPLINUX_UI_WIFI_UNAVAILABLE;
		updated = update_wifi(&wifi, &interface, &wifi_state);
		if (updated.ticket)
			reply = updated;
		if (ssh_ticket)
			ssh_error =
				fplinux_session_ssh_request(&ssh, &ssh_request);
		explicit_bzero(&ssh_request, sizeof(ssh_request));
		fplinux_session_ssh_update(
			&ssh, interface.index, interface.name,
			wifi_state.link == FPLINUX_UI_WIFI_CONNECTED ?
				wifi_state.address :
				"",
			monotonic_ms());
		publish_ssh(wireless, &ssh.state, ssh_ticket, ssh_error);
		publish(wireless, &state, &wifi_state, reply, pending, error,
			fds[1].revents != 0);
	}
	fplinux_session_ssh_stop(&ssh);
	ssh.state.available = false;
	ssh.state.wifi_available = false;
	pthread_mutex_lock(&wireless->mutex);
	uint32_t final_ssh_ticket = wireless->ssh_ticket;
	explicit_bzero(&wireless->ssh_request, sizeof(wireless->ssh_request));
	pthread_mutex_unlock(&wireless->mutex);
	publish_ssh(wireless, &ssh.state, final_ssh_ticket,
		    listener_error ? listener_error : ECANCELED);
	int cleanup_error = 0;

	stop_wifi(&wifi, &cleanup_error);
	fplinux_session_wifi_dhcp_destroy(wifi.dhcp);
	if (fds[1].fd >= 0)
		close(fds[1].fd);
	return NULL;
}

struct fplinux_session_wireless *fplinux_session_wireless_create(bool radio)
{
	struct fplinux_session_wireless *wireless =
		calloc(1, sizeof(*wireless));
	int error;

	if (!wireless)
		return NULL;
	wireless->radio = radio;
	wireless->command[0] = wireless->command[1] = -1;
	wireless->notification[0] = wireless->notification[1] = -1;
	error = pthread_mutex_init(&wireless->mutex, NULL);
	if (error)
		goto fail;
	if (pipe2(wireless->command, O_CLOEXEC | O_NONBLOCK) < 0 ||
	    pipe2(wireless->notification, O_CLOEXEC | O_NONBLOCK) < 0) {
		error = errno;
		goto fail_mutex;
	}
	error = pthread_create(&wireless->thread, NULL, worker, wireless);
	if (error)
		goto fail_mutex;
	return wireless;
fail_mutex:
	if (wireless->notification[0] >= 0) {
		close(wireless->notification[0]);
		close(wireless->notification[1]);
	}
	if (wireless->command[0] >= 0) {
		close(wireless->command[0]);
		close(wireless->command[1]);
	}
	pthread_mutex_destroy(&wireless->mutex);
fail:
	free(wireless);
	errno = error;
	return NULL;
}

void fplinux_session_wireless_destroy(struct fplinux_session_wireless *wireless)
{
	if (!wireless)
		return;
	pthread_mutex_lock(&wireless->mutex);
	wireless->stop = true;
	pthread_mutex_unlock(&wireless->mutex);
	wake(wireless->command[1]);
	pthread_join(wireless->thread, NULL);
	close(wireless->notification[0]);
	close(wireless->notification[1]);
	close(wireless->command[0]);
	close(wireless->command[1]);
	pthread_mutex_destroy(&wireless->mutex);
	free(wireless);
}

int fplinux_session_wireless_fd(const struct fplinux_session_wireless *wireless)
{
	return wireless ? wireless->notification[0] : -1;
}

void fplinux_session_wireless_dispatch(struct fplinux_session_wireless *wireless)
{
	if (wireless)
		drain(wireless->notification[0]);
}

struct fplinux_session_wireless_state
fplinux_session_wireless_state(struct fplinux_session_wireless *wireless)
{
	struct fplinux_session_wireless_state state = { .error = EINVAL };

	if (!wireless)
		return state;
	pthread_mutex_lock(&wireless->mutex);
	state = wireless->state;
	pthread_mutex_unlock(&wireless->mutex);
	return state;
}

int fplinux_session_wireless_request(struct fplinux_session_wireless *wireless,
				     bool enabled)
{
	int error;

	if (!wireless)
		return EINVAL;
	pthread_mutex_lock(&wireless->mutex);
	error = wireless->worker_error;
	if (error) {
		pthread_mutex_unlock(&wireless->mutex);
		return error;
	}
	if (wireless->pending || wireless->ready ||
	    wireless->wifi_request.ticket) {
		pthread_mutex_unlock(&wireless->mutex);
		return EBUSY;
	}
	wireless->pending = true;
	wireless->requested = enabled;
	pthread_mutex_unlock(&wireless->mutex);
	wake(wireless->command[1]);
	return 0;
}

bool fplinux_session_wireless_take_result(
	struct fplinux_session_wireless *wireless, int *error)
{
	bool ready;

	if (!wireless || !error)
		return false;
	pthread_mutex_lock(&wireless->mutex);
	ready = wireless->ready;
	if (ready) {
		*error = wireless->result_error;
		wireless->ready = false;
	}
	pthread_mutex_unlock(&wireless->mutex);
	return ready;
}

void fplinux_session_wireless_wifi_state(
	struct fplinux_session_wireless *wireless,
	struct fplinux_ui_wifi_state *state)
{
	if (!wireless) {
		*state = (struct fplinux_ui_wifi_state){ 0 };
		return;
	}
	pthread_mutex_lock(&wireless->mutex);
	*state = wireless->wifi_state;
	pthread_mutex_unlock(&wireless->mutex);
}

void fplinux_session_wireless_ssh_state(
	struct fplinux_session_wireless *wireless,
	struct fplinux_ui_ssh_state *state)
{
	if (!wireless) {
		*state = (struct fplinux_ui_ssh_state){ 0 };
		return;
	}
	pthread_mutex_lock(&wireless->mutex);
	*state = wireless->ssh_state;
	pthread_mutex_unlock(&wireless->mutex);
}

int fplinux_session_wireless_ssh_request(
	struct fplinux_session_wireless *wireless,
	const struct fplinux_ui_ssh_request *request, uint32_t ticket)
{
	int error = 0;

	if (!wireless || !ticket)
		return EINVAL;
	pthread_mutex_lock(&wireless->mutex);
	if (wireless->stop)
		error = ECANCELED;
	else if (wireless->worker_error)
		error = wireless->worker_error;
	else if (!wireless->ssh_state.available)
		error = ENODEV;
	else if (wireless->ssh_ticket || wireless->ssh_result_ticket)
		error = EBUSY;
	else {
		wireless->ssh_request = *request;
		wireless->ssh_ticket = ticket;
	}
	pthread_mutex_unlock(&wireless->mutex);
	if (!error)
		wake(wireless->command[1]);
	return error;
}

bool fplinux_session_wireless_take_ssh_result(
	struct fplinux_session_wireless *wireless, uint32_t *ticket, int *error)
{
	if (!wireless)
		return false;
	pthread_mutex_lock(&wireless->mutex);
	*ticket = wireless->ssh_result_ticket;
	*error = wireless->ssh_result_error;
	wireless->ssh_result_ticket = 0;
	pthread_mutex_unlock(&wireless->mutex);
	return *ticket != 0;
}

int fplinux_session_wireless_wifi_request(
	struct fplinux_session_wireless *wireless,
	const struct fplinux_ui_wifi_request *request, uint32_t ticket)
{
	bool cancel_queued;
	int error;

	if (!wireless || !request || !ticket)
		return EINVAL;
	pthread_mutex_lock(&wireless->mutex);
	cancel_queued =
		request->action == FPLINUX_UI_WIFI_CANCEL && request->target &&
		request->target == wireless->wifi_request.ticket &&
		wireless->wifi_request.action.action != FPLINUX_UI_WIFI_CANCEL;
	error = wireless->worker_error;
	if (!error && (wireless->pending || wireless->ready ||
		       (wireless->wifi_request.ticket && !cancel_queued) ||
		       wireless->wifi_result.ticket))
		error = EBUSY;
	if (!error) {
		if (cancel_queued) {
			/* The worker has no state to undo before dequeueing. */
			explicit_bzero(&wireless->wifi_request,
				       sizeof(wireless->wifi_request));
			wireless->wifi_result = (struct wifi_result){
				.ticket = ticket,
				.result = FPLINUX_UI_WIFI_APPLIED,
			};
		} else {
			wireless->wifi_request = (struct wifi_request){
				.ticket = ticket,
				.action = *request,
			};
		}
	}
	pthread_mutex_unlock(&wireless->mutex);
	if (!error)
		wake(cancel_queued ? wireless->notification[1] :
				     wireless->command[1]);
	return error;
}

bool fplinux_session_wireless_take_wifi_result(
	struct fplinux_session_wireless *wireless, uint32_t *ticket,
	enum fplinux_ui_wifi_result *result,
	struct fplinux_ui_wifi_network *connected)
{
	struct wifi_result reply;

	if (!wireless)
		return false;
	pthread_mutex_lock(&wireless->mutex);
	reply = wireless->wifi_result;
	wireless->wifi_result.ticket = 0;
	pthread_mutex_unlock(&wireless->mutex);
	if (!reply.ticket)
		return false;
	*ticket = reply.ticket;
	*result = reply.result;
	*connected = reply.connected;
	return true;
}
