/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include "session-bluetooth-power.h"

#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fplinux-bluez-adapter.h"

#ifndef FPLINUX_BLUETOOTH_LAZY_DEVICE
#define FPLINUX_BLUETOOTH_LAZY_DEVICE "/sys/bus/platform/devices/radio"
#endif
#ifndef FPLINUX_BLUETOOTH_POWER_EXECUTABLE
#define FPLINUX_BLUETOOTH_POWER_EXECUTABLE "/usr/bin/fplinux-bluetooth"
#endif

/* The slowest controller can spend 120 s on firmware before HCI setup. */
#define START_TIMEOUT_MS 180000
#define STOP_TIMEOUT_MS 15000
#define CONNECTION_REQUEST_TIMEOUT_MS 5000
#define CONNECTION_TIMEOUT_MS 12000
#define RECONNECT_MS 2000
#define REAP_INTERVAL_MS 100

enum request_step {
	REQUEST_NONE,
	REQUEST_ADAPTER,
	REQUEST_POWER,
	REQUEST_CONNECTIONS,
	REQUEST_LATE_ADAPTER,
	REQUEST_LATE_POWER,
	REQUEST_LATE_CONNECTIONS,
};

struct fplinux_session_bluetooth_power {
	struct fplinux_bluez_adapter *adapter;
	bool fitted;
	bool requested;
	bool helper_started;
	enum request_step step;
	int error;
	pid_t helper;
	uint64_t deadline_ms;
	uint64_t reap_ms;
	uint64_t reconnect_ms;
};

static bool has_lazy_device(void)
{
	return access(FPLINUX_BLUETOOTH_LAZY_DEVICE
		      "/of_node/bluetooth-config-name",
		      F_OK) == 0 &&
	       access(FPLINUX_BLUETOOTH_LAZY_DEVICE
		      "/of_node/fplinux,bluetooth-start",
		      F_OK) == 0 &&
	       access(FPLINUX_BLUETOOTH_LAZY_DEVICE "/start", W_OK) == 0;
}

static int start_helper(pid_t *helper)
{
	char *arguments[] = { FPLINUX_BLUETOOTH_POWER_EXECUTABLE, "enable",
			      NULL };
	char *environment[] = { "PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL };
	posix_spawnattr_t attributes;
	sigset_t signals;
	int error = posix_spawnattr_init(&attributes);

	if (error)
		return error;
	sigemptyset(&signals);
	error = posix_spawnattr_setsigmask(&attributes, &signals);
	if (!error)
		error = posix_spawnattr_setflags(&attributes,
						 POSIX_SPAWN_SETSIGMASK);
	if (!error)
		error = posix_spawn(helper, FPLINUX_BLUETOOTH_POWER_EXECUTABLE,
				    NULL, &attributes, arguments, environment);
	posix_spawnattr_destroy(&attributes);
	return error;
}

static void finish(struct fplinux_session_bluetooth_power *power, int error,
		   enum request_step next)
{
	power->deadline_ms = 0;
	power->error = error;
	power->step = next;
}

static void reap_helper(struct fplinux_session_bluetooth_power *power,
			uint64_t now_ms)
{
	int status;
	pid_t result;

	if (!power->helper || now_ms < power->reap_ms)
		return;
	do {
		result = waitpid(power->helper, &status, WNOHANG);
	} while (result < 0 && errno == EINTR);
	if (!result) {
		power->reap_ms = now_ms + REAP_INTERVAL_MS;
		return;
	}
	power->helper = 0;
	power->reap_ms = 0;
	if ((power->step == REQUEST_ADAPTER ||
	     power->step == REQUEST_LATE_ADAPTER) &&
	    !fplinux_bluez_adapter_present(power->adapter) &&
	    (result < 0 || !WIFEXITED(status) || WEXITSTATUS(status)))
		finish(power, power->deadline_ms ? EIO : ETIMEDOUT,
		       REQUEST_NONE);
}

static bool power_confirmed(const struct fplinux_session_bluetooth_power *power)
{
	return fplinux_bluez_adapter_present(power->adapter) &&
	       !fplinux_bluez_adapter_power_transition(power->adapter) &&
	       fplinux_bluez_adapter_powered(power->adapter) ==
		       power->requested;
}

static void allow_connections(struct fplinux_session_bluetooth_power *power,
			      uint64_t now_ms)
{
	uint64_t deadline_ms = now_ms + CONNECTION_TIMEOUT_MS;
	bool late = !power->deadline_ms;

	if (!power->requested ||
	    fplinux_bluez_adapter_connectable(power->adapter)) {
		finish(power, 0, REQUEST_NONE);
		return;
	}
	if (!fplinux_bluez_adapter_enable_connections(
		    power->adapter, CONNECTION_REQUEST_TIMEOUT_MS)) {
		int error = fplinux_bluez_adapter_error(power->adapter);

		finish(power, late ? ETIMEDOUT : error, REQUEST_NONE);
		return;
	}
	if (!late && deadline_ms < power->deadline_ms)
		power->deadline_ms = deadline_ms;
	power->step = late ? REQUEST_LATE_CONNECTIONS : REQUEST_CONNECTIONS;
}

static void find_adapter(struct fplinux_session_bluetooth_power *power,
			 uint64_t now_ms)
{
	bool late = !power->deadline_ms;

	if (power_confirmed(power)) {
		allow_connections(power, now_ms);
	} else if (fplinux_bluez_adapter_present(power->adapter)) {
		/* Active requests in this step still have their original budget. */
		int timeout_ms = late ? START_TIMEOUT_MS :
					(int)(power->deadline_ms - now_ms);

		if (fplinux_bluez_adapter_set_powered_only(
			    power->adapter, power->requested, timeout_ms))
			power->step = late ? REQUEST_LATE_POWER : REQUEST_POWER;
		else
			finish(power,
			       late ? ETIMEDOUT :
				      fplinux_bluez_adapter_error(
					      power->adapter),
			       REQUEST_NONE);
	} else if (!power->requested) {
		finish(power, 0, REQUEST_NONE);
	} else if (!late && power->fitted && !power->helper_started) {
		int error = start_helper(&power->helper);

		if (error) {
			finish(power, error, REQUEST_NONE);
			return;
		}
		power->helper_started = true;
		power->reap_ms = now_ms + REAP_INTERVAL_MS;
	}
}

static void drive_request(struct fplinux_session_bluetooth_power *power,
			  uint64_t now_ms)
{
	bool pending = fplinux_bluez_adapter_pending(power->adapter);
	int error = fplinux_bluez_adapter_error(power->adapter);

	if (power->deadline_ms && now_ms >= power->deadline_ms) {
		enum request_step next = REQUEST_NONE;

		if (power->step == REQUEST_ADAPTER && power->helper_started)
			next = REQUEST_LATE_ADAPTER;
		else if (power->step == REQUEST_POWER)
			next = REQUEST_LATE_POWER;
		else if (power->step == REQUEST_CONNECTIONS)
			next = REQUEST_LATE_CONNECTIONS;
		finish(power, ETIMEDOUT, next);
	}
	switch (power->step) {
	case REQUEST_NONE:
		break;
	case REQUEST_ADAPTER:
	case REQUEST_LATE_ADAPTER:
		find_adapter(power, now_ms);
		break;
	case REQUEST_POWER:
		if (!pending && error == ETIMEDOUT)
			finish(power, error, REQUEST_LATE_POWER);
		else if (!pending && error)
			finish(power, error, REQUEST_NONE);
		else if (!pending && power_confirmed(power))
			allow_connections(power, now_ms);
		break;
	case REQUEST_CONNECTIONS:
		if (!pending && error == ETIMEDOUT)
			finish(power, error, REQUEST_LATE_CONNECTIONS);
		else if (!pending && error)
			finish(power, error, REQUEST_NONE);
		else if (!pending && power_confirmed(power) &&
			 fplinux_bluez_adapter_connectable(power->adapter))
			finish(power, 0, REQUEST_NONE);
		break;
	case REQUEST_LATE_POWER:
		if (!pending && power_confirmed(power))
			allow_connections(power, now_ms);
		else if (!pending && error && error != ETIMEDOUT)
			finish(power, ETIMEDOUT, REQUEST_NONE);
		break;
	case REQUEST_LATE_CONNECTIONS:
		if (power_confirmed(power) &&
		    fplinux_bluez_adapter_connectable(power->adapter))
			finish(power, 0, REQUEST_NONE);
		break;
	}
}

struct fplinux_session_bluetooth_power *
fplinux_session_bluetooth_power_create(void)
{
	struct fplinux_session_bluetooth_power *power =
		calloc(1, sizeof(*power));

	if (!power)
		return NULL;
	power->adapter = fplinux_bluez_adapter_open(NULL);
	if (!power->adapter) {
		free(power);
		return NULL;
	}
	power->fitted = has_lazy_device();
	fplinux_bluez_adapter_enable_background_agent(power->adapter);
	fplinux_bluez_adapter_connect(power->adapter);
	return power;
}

void fplinux_session_bluetooth_power_destroy(
	struct fplinux_session_bluetooth_power *power)
{
	if (!power)
		return;
	if (power->helper) {
		/* A helper still inside the kernel cannot delay compositor exit. */
		kill(power->helper, SIGKILL);
		waitpid(power->helper, NULL, WNOHANG);
	}
	fplinux_bluez_adapter_close(power->adapter);
	free(power);
}

int fplinux_session_bluetooth_power_fd(
	const struct fplinux_session_bluetooth_power *power)
{
	return power ? fplinux_bluez_adapter_fd(power->adapter) : -1;
}

struct fplinux_ui_bluetooth_power_status fplinux_session_bluetooth_power_state(
	const struct fplinux_session_bluetooth_power *power)
{
	struct fplinux_ui_bluetooth_power_status state = { 0 };

	if (power) {
		state.available = power->fitted ||
				  fplinux_bluez_adapter_present(power->adapter);
		state.powered = fplinux_bluez_adapter_powered(power->adapter);
		state.visibility_deadline_ms =
			fplinux_bluez_adapter_visibility_deadline(
				power->adapter);
		state.requested = power->deadline_ms || power->error ?
					  power->requested :
					  state.powered;
		state.error = power->error;
		if (state.available && power->deadline_ms)
			state.phase =
				power->requested ?
					FPLINUX_UI_BLUETOOTH_POWER_STARTING :
					FPLINUX_UI_BLUETOOTH_POWER_STOPPING;
	}
	return state;
}

int fplinux_session_bluetooth_power_request(
	struct fplinux_session_bluetooth_power *power, bool on, uint64_t now_ms)
{
	if (!power)
		return ENODEV;
	if (power->deadline_ms)
		return power->requested == on ? 0 : EBUSY;
	if (fplinux_bluez_adapter_pending(power->adapter))
		return EBUSY;
	power->requested = on;
	power->deadline_ms = now_ms + (on ? START_TIMEOUT_MS : STOP_TIMEOUT_MS);
	power->helper_started = power->helper != 0;
	power->step = REQUEST_ADAPTER;
	power->error = 0;
	drive_request(power, now_ms);
	return 0;
}

void fplinux_session_bluetooth_power_dispatch(
	struct fplinux_session_bluetooth_power *power)
{
	if (power)
		fplinux_bluez_adapter_dispatch(power->adapter);
}

uint64_t fplinux_session_bluetooth_power_advance(
	struct fplinux_session_bluetooth_power *power, uint64_t now_ms)
{
	uint64_t next;

	if (!power)
		return 0;
	if (!fplinux_bluez_adapter_connected(power->adapter) &&
	    now_ms >= power->reconnect_ms) {
		fplinux_bluez_adapter_connect(power->adapter);
		power->reconnect_ms =
			fplinux_bluez_adapter_connected(power->adapter) ?
				0 :
				now_ms + RECONNECT_MS;
	}
	reap_helper(power, now_ms);
	drive_request(power, now_ms);
	next = power->deadline_ms;
	if (power->reap_ms && (!next || power->reap_ms < next))
		next = power->reap_ms;
	if (power->reconnect_ms && (!next || power->reconnect_ms < next))
		next = power->reconnect_ms;
	return next;
}
