/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
#include "fplinux-pm-bluetooth.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <jvmspi.h>
#include <kni.h>
#include <midpServices.h>
#include <midp_thread.h>
#include <pcsl_string.h>
#include <sni.h>

#include "fplinux-bluez-adapter.h"
#include "fplinux-name-operation.h"
#include "fplinux-name-utf8.h"
#include "fplinux-pm-acl.h"
#include "fplinux-remote-name.h"
#include "fplinux-pm-sdp.h"
#include "port/network/network-internal.h"

/* nextEvent0() waits for inquiry events; synchronous KNI calls use WAIT. */
#define INQUIRY_DESCRIPTOR (INT_MIN + 0x4254)
#define WAIT_DESCRIPTOR (INT_MIN + 0x4255)
#define INQUIRY_DURATION_MS 10240u
#define ADAPTER_TIMEOUT_MS 2000u
#define START_TIMEOUT_MS 4000u
#define EVENT_QUEUE 64
#define SERVICE_EVENT_QUEUE 2
#define ADDRESS_BYTES 13

#define JAVA_INQUIRY_COMPLETED 0
#define JAVA_INQUIRY_TERMINATED 5
#define JAVA_INQUIRY_ERROR 7
#define JAVA_GIAC 0x9E8B33
#define JAVA_LIAC 0x9E8B00
#define DISCOVERABLE_TIMEOUT_MS 8000u

enum inquiry_event_type {
	INQUIRY_EVENT_DEVICE = 1,
	INQUIRY_EVENT_COMPLETED = 2,
	SERVICE_EVENT_RECORDS = 3,
	SERVICE_EVENT_COMPLETED = 4,
};

struct inquiry_event {
	int type;
	char address[ADDRESS_BYTES];
	int device_class;
	int result;
	int trans_id;
	int record_count;
	int result_handle;
};

enum start_phase {
	START_IDLE,
	START_ADAPTER,
	START_FILTER,
	START_DISCOVERY,
	START_ACTIVE,
};

static struct {
	struct fplinux_bluez_adapter *adapter;
	struct fplinux_bluez_adapter *discovery_adapter;
	struct fplinux_bluez_adapter *name_adapter;
	bool inquiry_active;
	bool accepting_found;
	bool canceling;
	bool stopping;
	bool overflow;
	bool terminal_pending;
	bool terminal_cleanup_done;
	int terminal_result;
	enum start_phase start_phase;
	uint64_t start_deadline_ms;
	uint64_t ensure_deadline_ms;
	uint64_t name_ensure_deadline_ms;
	uint64_t deadline_ms;
	char (*reported)[ADDRESS_BYTES];
	size_t reported_count;
	size_t reported_capacity;
	char cached[FPLINUX_BLUEZ_DEVICE_COUNT][ADDRESS_BYTES];
	size_t cached_count;
	struct inquiry_event events[EVENT_QUEUE];
	size_t first;
	size_t count;
	struct inquiry_event service_events[SERVICE_EVENT_QUEUE];
	size_t service_first;
	size_t service_count;
	fplinux_pm_bluetooth_notice_fn notice;
	void *notice_context;
} bluetooth;

enum discoverable_set_phase {
	DISCOVERABLE_SET_IDLE,
	DISCOVERABLE_SET_WAIT,
};

static struct {
	enum discoverable_set_phase phase;
	bool applied;
	bool completed;
	int error;
	uint64_t deadline_ms;
} discoverable_set;

static struct fplinux_name_operation *name_operation;
static struct fplinux_bluez_name_result name_result;
static uint64_t name_pump;

static void adapter_device_found(const char *address, uint32_t class_value,
				 int16_t rssi, void *context);
static void adapter_mutation_finished(bool applied, void *context);
static void adapter_name_changed(const char *address, const char *name,
				 bool snapshot, void *context);
static const struct fplinux_bluez_adapter_listener name_listener = {
	.name_changed = adapter_name_changed,
	.context = &bluetooth.name_adapter,
};
static void name_operation_start(void);
static void remote_name_done(void *context);
static bool queue_event(const struct inquiry_event *event);

static uint64_t now_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return 0;
	return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static bool expired(uint64_t deadline)
{
	return now_ms() >= deadline;
}

/* BlueZ writes "AA:BB:..."; JSR-82 uses 12 uppercase digits. */
static bool address_text(const char *bluez, char text[ADDRESS_BYTES])
{
	size_t used = 0;

	if (!bluez)
		return false;
	for (const char *at = bluez; *at; ++at) {
		if (*at == ':')
			continue;
		if (!((*at >= '0' && *at <= '9') ||
		      (*at >= 'A' && *at <= 'F') ||
		      (*at >= 'a' && *at <= 'f')) ||
		    used == 12)
			return false;
		text[used++] = *at >= 'a' && *at <= 'f' ?
				       (char)(*at - 'a' + 'A') :
				       *at;
	}
	if (used != 12)
		return false;
	text[12] = '\0';
	return true;
}

static void adapter_start(void)
{
	name_operation_start();
	if (!bluetooth.adapter) {
		bluetooth.adapter = fplinux_bluez_adapter_open(
			&(const struct fplinux_bluez_adapter_listener){
				.finished = adapter_mutation_finished,
				.name_changed = adapter_name_changed,
				.context = &bluetooth.adapter,
			});
		if (!bluetooth.adapter)
			return;
	}
	if (!fplinux_bluez_adapter_connected(bluetooth.adapter))
		fplinux_bluez_adapter_connect(bluetooth.adapter);
	fplinux_bluez_adapter_dispatch(bluetooth.adapter);
}

/*
 * Discovery gets its own private bus connection.  A refused filter, a pending
 * StartDiscovery or a local release therefore closes only this owner, not the
 * shared inventory connection that keeps an accepted searchServices ready.
 */
static void discovery_adapter_start(void)
{
	if (!bluetooth.discovery_adapter) {
		bluetooth.discovery_adapter = fplinux_bluez_adapter_open(
			&(const struct fplinux_bluez_adapter_listener){
				.device_found = adapter_device_found,
				.context = &bluetooth.discovery_adapter,
			});
		if (!bluetooth.discovery_adapter)
			return;
	}
	if (!fplinux_bluez_adapter_connected(bluetooth.discovery_adapter))
		fplinux_bluez_adapter_connect(bluetooth.discovery_adapter);
	fplinux_bluez_adapter_dispatch(bluetooth.discovery_adapter);
}

static void reset_adapter(void)
{
	fplinux_bluez_adapter_close(bluetooth.adapter);
	bluetooth.adapter = NULL;
}

static void reset_discovery_adapter(void)
{
	fplinux_bluez_adapter_close(bluetooth.discovery_adapter);
	bluetooth.discovery_adapter = NULL;
}

static void finish_discoverable_set(void)
{
	discoverable_set.phase = DISCOVERABLE_SET_IDLE;
	discoverable_set.completed = false;
	discoverable_set.deadline_ms = 0;
}

static void reset_discoverable_set(void)
{
	finish_discoverable_set();
	discoverable_set.applied = false;
	discoverable_set.error = 0;
}

/* Yields the Java thread; the VM re-enters this native after a slice. Blocked
 * WAIT_DESCRIPTOR waiters are discovered from the fresh SNI blocked-thread
 * snapshot, not from a shared native flag. */
static bool wait_native(void)
{
	int result;

	result = midp_thread_wait(AMS_SIGNAL, WAIT_DESCRIPTOR, NULL);
	return result >= 0;
}

enum adapter_wait {
	ADAPTER_WAIT_READY,
	ADAPTER_WAIT_AGAIN,
	ADAPTER_WAIT_UNAVAILABLE,
	ADAPTER_WAIT_FAILED,
};

/* The first GetManagedObjects reply is asynchronous; wait for it instead of
 * reporting a not-yet-known adapter as absent or powered off. */
static enum adapter_wait adapter_wait_state(void)
{
	adapter_start();
	if (bluetooth.adapter &&
	    fplinux_bluez_adapter_present(bluetooth.adapter)) {
		bluetooth.ensure_deadline_ms = 0;
		return ADAPTER_WAIT_READY;
	}
	if (!bluetooth.adapter) {
		return ADAPTER_WAIT_UNAVAILABLE;
	}
	if (!bluetooth.ensure_deadline_ms)
		bluetooth.ensure_deadline_ms = now_ms() + ADAPTER_TIMEOUT_MS;
	if (expired(bluetooth.ensure_deadline_ms)) {
		bluetooth.ensure_deadline_ms = 0;
		return ADAPTER_WAIT_UNAVAILABLE;
	}
	if (!wait_native()) {
		bluetooth.ensure_deadline_ms = 0;
		return ADAPTER_WAIT_FAILED;
	}
	return ADAPTER_WAIT_AGAIN;
}

static bool has_queued_events(void)
{
	return bluetooth.count || bluetooth.service_count;
}

/*
 * The Java dispatcher may consume the terminal only after this client no
 * longer owns a discovery session.  Until then the terminal stays pending
 * and check_events keeps retrying StopDiscovery, so an EBUSY mutation can
 * neither deliver INQUIRY_ERROR early nor lose the stop request.
 */
static bool terminal_cleanup_complete(void)
{
	return bluetooth.terminal_cleanup_done || !bluetooth.inquiry_active ||
	       !bluetooth.discovery_adapter ||
	       !fplinux_bluez_adapter_discovery_owned(
		       bluetooth.discovery_adapter);
}

static void clear_events(void)
{
	bluetooth.first = 0;
	bluetooth.count = 0;
	bluetooth.service_first = 0;
	bluetooth.service_count = 0;
}

/* Inquiry cancellation/start owns the device and completion items only;
 * queued service results belong to the SDP dispatcher. */
static void clear_inquiry_events(void)
{
	bluetooth.first = 0;
	bluetooth.count = 0;
}

static bool queue_service_event(const struct inquiry_event *event)
{
	size_t next;

	if (bluetooth.service_count == SERVICE_EVENT_QUEUE)
		return false;
	next = (bluetooth.service_first + bluetooth.service_count) %
	       SERVICE_EVENT_QUEUE;
	bluetooth.service_events[next] = *event;
	bluetooth.service_count++;
	return true;
}

bool fplinux_pm_bluetooth_queue_service(int type, int trans_id,
					int record_count, int result_handle,
					int result)
{
	struct inquiry_event event = {
		.type = type,
		.trans_id = trans_id,
		.record_count = record_count,
		.result_handle = result_handle,
		.result = result,
	};

	if (type != SERVICE_EVENT_RECORDS && type != SERVICE_EVENT_COMPLETED)
		return false;
	return queue_service_event(&event);
}

/* Drop queued service items matching one transaction, or every service item
 * when trans_id is negative. */
static void drop_service_events(int trans_id)
{
	size_t kept = 0;

	for (size_t i = 0; i < bluetooth.service_count; ++i) {
		struct inquiry_event event =
			bluetooth.service_events[(bluetooth.service_first + i) %
						 SERVICE_EVENT_QUEUE];

		if (trans_id < 0 || event.trans_id == trans_id)
			continue;
		bluetooth.service_events[(bluetooth.service_first + kept) %
					 SERVICE_EVENT_QUEUE] = event;
		kept++;
	}
	bluetooth.service_count = kept;
}

void fplinux_pm_bluetooth_drop_service_records(int trans_id)
{
	size_t kept = 0;

	for (size_t i = 0; i < bluetooth.service_count; ++i) {
		struct inquiry_event event =
			bluetooth.service_events[(bluetooth.service_first + i) %
						 SERVICE_EVENT_QUEUE];

		if (event.type == SERVICE_EVENT_RECORDS &&
		    event.trans_id == trans_id)
			continue;
		bluetooth.service_events[(bluetooth.service_first + kept) %
					 SERVICE_EVENT_QUEUE] = event;
		kept++;
	}
	bluetooth.service_count = kept;
}

void fplinux_pm_bluetooth_drop_service_events(void)
{
	drop_service_events(-1);
}

static bool queue_event(const struct inquiry_event *event)
{
	size_t next;

	if (bluetooth.count == EVENT_QUEUE)
		return false;
	next = (bluetooth.first + bluetooth.count) % EVENT_QUEUE;
	bluetooth.events[next] = *event;
	bluetooth.count++;
	return true;
}

static void queue_terminal(int result)
{
	/* One terminal per inquiry. It is stored outside the device queue and
	 * delivered only after every already queued device event. */
	if (bluetooth.terminal_pending)
		return;
	bluetooth.terminal_pending = true;
	bluetooth.terminal_result = result;
	bluetooth.accepting_found = false;
	bluetooth.canceling = false;
	bluetooth.stopping = false;
	bluetooth.deadline_ms = 0;
}

static bool reported_contains(const char *address)
{
	for (size_t i = 0; i < bluetooth.reported_count; ++i) {
		if (!strcmp(bluetooth.reported[i], address))
			return true;
	}
	return false;
}

static void reported_reset(void)
{
	bluetooth.reported_count = 0;
}

static void reported_free(void)
{
	free(bluetooth.reported);
	bluetooth.reported = NULL;
	bluetooth.reported_count = 0;
	bluetooth.reported_capacity = 0;
}

static bool mark_reported(const char *address)
{
	size_t capacity;

	if (bluetooth.reported_count == bluetooth.reported_capacity) {
		capacity = bluetooth.reported_capacity ?
				   bluetooth.reported_capacity * 2 :
				   FPLINUX_BLUEZ_DEVICE_COUNT;
		void *grown =
			realloc(bluetooth.reported, capacity * ADDRESS_BYTES);

		if (!grown) {
			bluetooth.overflow = true;
			return false;
		}
		bluetooth.reported = grown;
		bluetooth.reported_capacity = capacity;
	}
	snprintf(bluetooth.reported[bluetooth.reported_count], ADDRESS_BYTES,
		 "%s", address);
	bluetooth.reported_count++;
	return true;
}

static bool cached_contains(const char *address)
{
	for (size_t i = 0; i < bluetooth.cached_count; ++i) {
		if (!strcmp(bluetooth.cached[i], address))
			return true;
	}
	return false;
}

static void cache_device(const char *address)
{
	if (bluetooth.cached_count == FPLINUX_BLUEZ_DEVICE_COUNT ||
	    cached_contains(address))
		return;
	snprintf(bluetooth.cached[bluetooth.cached_count++], ADDRESS_BYTES,
		 "%s", address);
}

/* The private BlueZ signal is a real BR/EDR MGMT DeviceFound event with a
 * present Class of Device for this adapter. Inventory, LE scans, connections
 * and name-only events never call it. Queue one JSR-82 device per address;
 * CACHED is updated only when the dispatcher delivers the event. */
static void adapter_device_found(const char *address, uint32_t class_value,
				 int16_t rssi, void *context)
{
	struct inquiry_event event = { .type = INQUIRY_EVENT_DEVICE };
	char normalized[ADDRESS_BYTES];

	(void)context;
	(void)rssi;
	if (!bluetooth.accepting_found || bluetooth.canceling ||
	    bluetooth.stopping || bluetooth.overflow ||
	    !bluetooth.discovery_adapter ||
	    !fplinux_bluez_adapter_discovery_owned(bluetooth.discovery_adapter))
		return;
	if (!address_text(address, normalized) || reported_contains(normalized))
		return;
	snprintf(event.address, sizeof(event.address), "%s", normalized);
	event.device_class = class_value > 0xFFFFFFu ? 0xFFFFFF :
						       (int)class_value;
	if (!mark_reported(normalized))
		return;
	if (bluetooth.count == EVENT_QUEUE || !queue_event(&event)) {
		/* Keep every event already queued and end this inquiry with
		 * one error after those callbacks have been delivered. */
		bluetooth.overflow = true;
		return;
	}
}

/* Only the discoverable-mode KNI call describes its pending mutation here;
 * inquiry mutations keep their existing polled state. */
static void adapter_mutation_finished(bool applied, void *context)
{
	(void)context;
	if (discoverable_set.phase != DISCOVERABLE_SET_WAIT ||
	    discoverable_set.completed ||
	    !fplinux_bluez_adapter_finished_discoverable(bluetooth.adapter))
		return;
	discoverable_set.applied = applied;
	discoverable_set.error =
		bluetooth.adapter ?
			fplinux_bluez_adapter_error(bluetooth.adapter) :
			ENODEV;
	discoverable_set.completed = true;
}

/* The resolver owns a private BlueZ connection.  Inquiry StopDiscovery
 * failure closes the shared inventory/discovery adapter, not this one. */
static void name_adapter_start(void)
{
	if (!bluetooth.name_adapter) {
		bluetooth.name_adapter =
			fplinux_bluez_adapter_open(&name_listener);
		if (!bluetooth.name_adapter)
			return;
	}
	if (!fplinux_bluez_adapter_connected(bluetooth.name_adapter))
		fplinux_bluez_adapter_connect(bluetooth.name_adapter);
	fplinux_bluez_adapter_dispatch(bluetooth.name_adapter);
}

static enum adapter_wait name_adapter_probe(void)
{
	name_adapter_start();
	if (bluetooth.name_adapter &&
	    fplinux_bluez_adapter_present(bluetooth.name_adapter)) {
		bluetooth.name_ensure_deadline_ms = 0;
		return ADAPTER_WAIT_READY;
	}
	if (!bluetooth.name_adapter)
		return ADAPTER_WAIT_UNAVAILABLE;
	if (!bluetooth.name_ensure_deadline_ms)
		bluetooth.name_ensure_deadline_ms =
			now_ms() + ADAPTER_TIMEOUT_MS;
	if (expired(bluetooth.name_ensure_deadline_ms)) {
		bluetooth.name_ensure_deadline_ms = 0;
		return ADAPTER_WAIT_UNAVAILABLE;
	}
	return ADAPTER_WAIT_AGAIN;
}

static void name_adapter_close(void)
{
	if (bluetooth.name_adapter) {
		fplinux_bluez_adapter_close(bluetooth.name_adapter);
		bluetooth.name_adapter = NULL;
	}
	bluetooth.name_ensure_deadline_ms = 0;
}

static enum fplinux_name_adapter_state name_adapter_state(void *context)
{
	(void)context;
	switch (name_adapter_probe()) {
	case ADAPTER_WAIT_READY:
		return FPLINUX_NAME_ADAPTER_READY;
	case ADAPTER_WAIT_AGAIN:
		return FPLINUX_NAME_ADAPTER_AGAIN;
	case ADAPTER_WAIT_FAILED:
		return FPLINUX_NAME_ADAPTER_FAILED;
	case ADAPTER_WAIT_UNAVAILABLE:
		break;
	}
	return FPLINUX_NAME_ADAPTER_UNAVAILABLE;
}

static bool name_device_name(void *context, const char *address,
			     const char **name)
{
	char candidate[ADDRESS_BYTES];

	(void)context;
	if (!bluetooth.name_adapter)
		return false;
	for (size_t i = 0;
	     i < fplinux_bluez_adapter_device_count(bluetooth.name_adapter);
	     ++i) {
		const struct fplinux_bluez_device *device =
			fplinux_bluez_adapter_device_at(bluetooth.name_adapter,
							i);

		if (!device || !address_text(device->address, candidate) ||
		    strcmp(candidate, address))
			continue;
		if (device->name_known && device->name[0]) {
			*name = device->name;
			return true;
		}
		return false;
	}
	return false;
}

static bool name_powered(void *context)
{
	(void)context;
	return bluetooth.name_adapter &&
	       fplinux_bluez_adapter_powered(bluetooth.name_adapter);
}

static bool name_request(void *context, const char *address, int timeout_ms)
{
	(void)context;
	if (!bluetooth.name_adapter)
		return false;
	return fplinux_bluez_adapter_request_name(bluetooth.name_adapter,
						  address, timeout_ms,
						  &name_result,
						  remote_name_done, NULL);
}

static bool name_pending(void *context)
{
	(void)context;
	return bluetooth.name_adapter &&
	       fplinux_bluez_adapter_name_pending(bluetooth.name_adapter);
}

static void name_cancel(void *context)
{
	(void)context;
	if (bluetooth.name_adapter)
		fplinux_bluez_adapter_cancel_name(bluetooth.name_adapter);
}

static bool name_wait(void *context)
{
	(void)context;
	return wait_native();
}

static int name_error(void *context)
{
	(void)context;
	return bluetooth.name_adapter ?
		       fplinux_bluez_adapter_error(bluetooth.name_adapter) :
		       ENODEV;
}

static uint64_t name_now(void *context)
{
	(void)context;
	return now_ms();
}

static const struct fplinux_name_adapter_ops name_ops = {
	.state = name_adapter_state,
	.device_name = name_device_name,
	.powered = name_powered,
	.request = name_request,
	.pending = name_pending,
	.cancel = name_cancel,
	.wait = name_wait,
	.error = name_error,
	.now_ms = name_now,
};

static void remote_name_done(void *context)
{
	(void)context;
	if (name_operation)
		fplinux_name_operation_resolved(name_operation,
						name_result.error,
						name_result.name, name_pump);
}

/*
 * Only a newly observed Device1.Name updates the operation cache, never
 * Device1.Alias.  The operation deduplicates an old Name on reconnect and a
 * Name signal that races a resolver result in the same pump.
 */
static void adapter_name_changed(const char *address, const char *name,
				 bool snapshot, void *context)
{
	char normalized[ADDRESS_BYTES];

	if (context == &bluetooth.adapter && bluetooth.name_adapter)
		return;
	if (!name_operation || !name || !address_text(address, normalized))
		return;
	if (snapshot)
		fplinux_name_operation_inventory_name(
			name_operation, normalized, name, name_pump);
	else
		fplinux_name_operation_changed_name(name_operation, normalized,
						    name);
}

static void name_operation_start(void)
{
	if (!name_operation)
		name_operation = fplinux_name_operation_new(&name_ops, NULL);
}

static void notify_radio_off(void)
{
	if (bluetooth.notice)
		bluetooth.notice(bluetooth.notice_context);
}

/*
 * The discovery owner is private.  Closing it here releases any discovery
 * session that a refused, timed-out or in-progress StartDiscovery may have
 * left in BlueZ, without making the shared inventory connection (and an
 * already accepted searchServices) look radio-off.
 */
static void finish_start_failure(void)
{
	reset_discovery_adapter();
	bluetooth.start_phase = START_IDLE;
	bluetooth.start_deadline_ms = 0;
	bluetooth.accepting_found = false;
	bluetooth.overflow = false;
	bluetooth.terminal_pending = false;
	bluetooth.terminal_cleanup_done = false;
	bluetooth.terminal_result = 0;
	reported_reset();
	clear_inquiry_events();
}

static void release_discovery_session(void)
{
	if (bluetooth.discovery_adapter &&
	    !fplinux_bluez_adapter_pending(bluetooth.discovery_adapter) &&
	    (fplinux_bluez_adapter_error(bluetooth.discovery_adapter) ||
	     fplinux_bluez_adapter_discovery_owned(bluetooth.discovery_adapter)))
		reset_discovery_adapter();
}

static void begin_stop(bool canceling)
{
	int result = canceling ? JAVA_INQUIRY_TERMINATED :
				 JAVA_INQUIRY_COMPLETED;

	if (!bluetooth.discovery_adapter ||
	    !fplinux_bluez_adapter_discovery_owned(
		    bluetooth.discovery_adapter)) {
		queue_terminal(result);
		return;
	}
	if (!fplinux_bluez_adapter_set_discovery(bluetooth.discovery_adapter,
						 false, ADAPTER_TIMEOUT_MS)) {
		int error = fplinux_bluez_adapter_error(
			bluetooth.discovery_adapter);

		if (error == EBUSY)
			return;
		/* Closing the isolated owner drops exactly this client's
		 * discovery session; a late D-Bus reply cannot keep the lease. */
		reset_discovery_adapter();
		queue_terminal(result);
		return;
	}
	bluetooth.stopping = true;
}

static MidpReentryData *bluetooth_wait(JVMSPI_BlockedThreadInfo *thread)
{
	MidpReentryData *info = thread->reentry_data;

	if (!info || thread->reentry_data_size != sizeof(*info))
		return NULL;
	if (info->waitingFor == AMS_SIGNAL &&
	    (info->descriptor == WAIT_DESCRIPTOR ||
	     info->descriptor == FPLINUX_PM_SDP_WAIT_DESCRIPTOR))
		return info;
	return NULL;
}

bool fplinux_pm_bluetooth_has_waiters(JVMSPI_BlockedThreadInfo *threads,
				      int count)
{
	for (int i = 0; i < count; i++) {
		if (bluetooth_wait(&threads[i]))
			return true;
	}
	return false;
}

bool fplinux_pm_bluetooth_service_ready(void)
{
	return bluetooth.adapter &&
	       fplinux_bluez_adapter_present(bluetooth.adapter) &&
	       fplinux_bluez_adapter_powered(bluetooth.adapter);
}

bool fplinux_pm_bluetooth_check_events(JVMSPI_BlockedThreadInfo *threads,
				       int count)
{
	bool ready = false;

	name_pump++;
	if (fplinux_pm_bluetooth_has_waiters(threads, count)) {
		midp_thread_signal_list(threads, count, AMS_SIGNAL,
					WAIT_DESCRIPTOR, 0);
		midp_thread_signal_list(threads, count, AMS_SIGNAL,
					FPLINUX_PM_SDP_WAIT_DESCRIPTOR, 0);
		ready = true;
	}
	fplinux_pm_sdp_pump(fplinux_pm_bluetooth_service_ready());
	if (bluetooth.name_adapter)
		fplinux_bluez_adapter_dispatch(bluetooth.name_adapter);
	if (bluetooth.discovery_adapter)
		fplinux_bluez_adapter_dispatch(bluetooth.discovery_adapter);
	if (bluetooth.adapter)
		fplinux_bluez_adapter_dispatch(bluetooth.adapter);
	if (bluetooth.overflow && bluetooth.inquiry_active &&
	    !bluetooth.terminal_pending)
		queue_terminal(JAVA_INQUIRY_ERROR);
	if (bluetooth.terminal_pending) {
		if (bluetooth.inquiry_active &&
		    !bluetooth.terminal_cleanup_done) {
			if (!bluetooth.discovery_adapter ||
			    !fplinux_bluez_adapter_discovery_owned(
				    bluetooth.discovery_adapter)) {
				bluetooth.terminal_cleanup_done = true;
			} else if (!bluetooth.stopping) {
				begin_stop(false);
			} else if (!fplinux_bluez_adapter_pending(
					   bluetooth.discovery_adapter)) {
				release_discovery_session();
				bluetooth.terminal_cleanup_done = true;
			}
		} else if (!bluetooth.inquiry_active) {
			bluetooth.terminal_cleanup_done = true;
		}
		if (has_queued_events() || terminal_cleanup_complete()) {
			midp_thread_signal_list(threads, count, AMS_SIGNAL,
						INQUIRY_DESCRIPTOR, 0);
			ready = true;
		}
		return ready;
	}
	if (!bluetooth.inquiry_active && bluetooth.start_phase == START_IDLE) {
		if (has_queued_events()) {
			midp_thread_signal_list(threads, count, AMS_SIGNAL,
						INQUIRY_DESCRIPTOR, 0);
			ready = true;
		}
		return ready;
	}
	if (bluetooth.inquiry_active) {
		if (bluetooth.canceling) {
			if (!bluetooth.stopping)
				begin_stop(true);
			else if (!bluetooth.discovery_adapter ||
				 !fplinux_bluez_adapter_pending(
					 bluetooth.discovery_adapter) ||
				 !fplinux_bluez_adapter_discovering(
					 bluetooth.discovery_adapter)) {
				release_discovery_session();
				queue_terminal(JAVA_INQUIRY_TERMINATED);
			}
		} else if (!bluetooth.discovery_adapter ||
			   !fplinux_bluez_adapter_present(
				   bluetooth.discovery_adapter) ||
			   !fplinux_bluez_adapter_powered(
				   bluetooth.discovery_adapter)) {
			reset_discovery_adapter();
			queue_terminal(JAVA_INQUIRY_ERROR);
		} else if (!fplinux_bluez_adapter_discovering(
				   bluetooth.discovery_adapter)) {
			release_discovery_session();
			queue_terminal(JAVA_INQUIRY_COMPLETED);
		} else if (expired(bluetooth.deadline_ms)) {
			if (!bluetooth.stopping)
				begin_stop(false);
			if (bluetooth.inquiry_active && bluetooth.stopping &&
			    (!fplinux_bluez_adapter_pending(
				     bluetooth.discovery_adapter) ||
			     !fplinux_bluez_adapter_discovering(
				     bluetooth.discovery_adapter))) {
				release_discovery_session();
				queue_terminal(JAVA_INQUIRY_COMPLETED);
			}
		} else if (bluetooth.stopping &&
			   !fplinux_bluez_adapter_pending(
				   bluetooth.discovery_adapter)) {
			release_discovery_session();
			queue_terminal(JAVA_INQUIRY_COMPLETED);
		}
	}
	if (has_queued_events()) {
		midp_thread_signal_list(threads, count, AMS_SIGNAL,
					INQUIRY_DESCRIPTOR, 0);
		ready = true;
	}
	return ready;
}

bool fplinux_pm_bluetooth_needs_poll(void)
{
	return bluetooth.inquiry_active || has_queued_events() ||
	       bluetooth.terminal_pending ||
	       bluetooth.start_phase != START_IDLE ||
	       fplinux_name_operation_needs_poll(name_operation) ||
	       fplinux_pm_sdp_pending() ||
	       (bluetooth.adapter &&
		fplinux_bluez_adapter_pending(bluetooth.adapter)) ||
	       (bluetooth.discovery_adapter &&
		fplinux_bluez_adapter_pending(bluetooth.discovery_adapter)) ||
	       (bluetooth.name_adapter &&
		fplinux_bluez_adapter_pending(bluetooth.name_adapter));
}

const char *fplinux_pm_bluetooth_adapter_path(void)
{
	adapter_start();
	if (bluetooth.adapter &&
	    fplinux_bluez_adapter_present(bluetooth.adapter))
		return fplinux_bluez_adapter_path(bluetooth.adapter);
	return NULL;
}

bool fplinux_pm_bluetooth_local_address(char text[13])
{
	const char *bluez;

	adapter_start();
	if (!bluetooth.adapter ||
	    !fplinux_bluez_adapter_present(bluetooth.adapter))
		return false;
	bluez = fplinux_bluez_adapter_address(bluetooth.adapter);
	return address_text(bluez, text);
}

static int ensure_connectable(void)
{
	int error;

	if (!bluetooth.adapter ||
	    !fplinux_bluez_adapter_present(bluetooth.adapter))
		return -1;
	if (fplinux_bluez_adapter_connectable(bluetooth.adapter))
		return 1;
	if (fplinux_bluez_adapter_pending(bluetooth.adapter))
		return wait_native() ? 0 : -2;
	error = fplinux_bluez_adapter_error(bluetooth.adapter);
	if (error)
		return error == EACCES || error == EPERM ? -1 : -2;
	if (!fplinux_bluez_adapter_enable_connections(bluetooth.adapter,
						      ADAPTER_TIMEOUT_MS)) {
		if (fplinux_bluez_adapter_pending(bluetooth.adapter))
			return wait_native() ? 0 : -2;
		error = fplinux_bluez_adapter_error(bluetooth.adapter);
		return error == EACCES || error == EPERM ? -1 : -2;
	}
	return wait_native() ? 0 : -2;
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_ensureConnectable(void)
{
	KNI_ReturnInt(ensure_connectable());
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_ensureConnectable(void)
{
	KNI_ReturnInt(ensure_connectable());
}

enum fplinux_pm_bluetooth_transport_state
fplinux_pm_bluetooth_transport_state(void)
{
	enum adapter_wait state = adapter_wait_state();

	if (state == ADAPTER_WAIT_AGAIN)
		return FPLINUX_PM_BLUETOOTH_TRANSPORT_PENDING;
	if (state == ADAPTER_WAIT_READY) {
		if (fplinux_bluez_adapter_powered(bluetooth.adapter))
			return FPLINUX_PM_BLUETOOTH_TRANSPORT_READY;
		notify_radio_off();
		return FPLINUX_PM_BLUETOOTH_TRANSPORT_OFF;
	}
	if (state == ADAPTER_WAIT_FAILED)
		return FPLINUX_PM_BLUETOOTH_TRANSPORT_FAILED;
	return FPLINUX_PM_BLUETOOTH_TRANSPORT_UNAVAILABLE;
}

void fplinux_pm_bluetooth_set_notice(fplinux_pm_bluetooth_notice_fn notice,
				     void *context)
{
	bluetooth.notice = notice;
	bluetooth.notice_context = context;
}

static void cancel_inquiry(void)
{
	reset_discovery_adapter();
	bluetooth.inquiry_active = false;
	bluetooth.canceling = false;
	bluetooth.stopping = false;
	bluetooth.start_phase = START_IDLE;
	bluetooth.start_deadline_ms = 0;
	bluetooth.deadline_ms = 0;
	bluetooth.accepting_found = false;
	bluetooth.overflow = false;
	bluetooth.terminal_pending = false;
	bluetooth.terminal_cleanup_done = false;
	bluetooth.terminal_result = 0;
	reset_discoverable_set();
	reported_free();
	clear_inquiry_events();
}

void fplinux_pm_bluetooth_cancel(void)
{
	fplinux_name_operation_cancel(name_operation);
	name_adapter_close();
	cancel_inquiry();
	fplinux_pm_sdp_reset();
	clear_events();
	midp_thread_signal(AMS_SIGNAL, WAIT_DESCRIPTOR, 0);
}

void fplinux_pm_bluetooth_cleanup(void)
{
	if (name_operation)
		fplinux_name_operation_cancel(name_operation);
	name_adapter_close();
	if (name_operation) {
		fplinux_name_operation_free(name_operation);
		name_operation = NULL;
	}
	reset_adapter();
	reset_discovery_adapter();
	fplinux_pm_sdp_cleanup();
	bluetooth.inquiry_active = false;
	bluetooth.canceling = false;
	bluetooth.stopping = false;
	bluetooth.start_phase = START_IDLE;
	bluetooth.start_deadline_ms = 0;
	bluetooth.deadline_ms = 0;
	bluetooth.accepting_found = false;
	bluetooth.overflow = false;
	bluetooth.terminal_pending = false;
	bluetooth.terminal_cleanup_done = false;
	bluetooth.terminal_result = 0;
	reset_discoverable_set();
	reported_free();
	fplinux_pm_sdp_reset();
	clear_events();
}

static bool java_string(jobject string, char *out, size_t capacity)
{
	jchar chars[64];
	int length = KNI_GetStringLength(string);

	if (length <= 0 || (size_t)length >= capacity ||
	    (size_t)length > sizeof(chars) / sizeof(chars[0]))
		return false;
	KNI_GetStringRegion(string, 0, length, chars);
	for (int i = 0; i < length; ++i) {
		if (chars[i] == 0 || chars[i] > 127)
			return false;
		out[i] = (char)chars[i];
	}
	out[length] = '\0';
	return true;
}

/*
 * KNI_NewStringUTF accepts modified UTF-8 only, so a standard four-byte
 * sequence (a surrogate pair) would be wrong or rejected.  Convert every
 * remote name through the PCSL UTF-8 decoder and create the String from UTF-16.
 */
static bool new_name_string(const char *text, jobject result)
{
	jchar units[FPLINUX_REMOTE_NAME_NAME_BYTES + 1];
	size_t count = 0;

	if (!text || !fplinux_name_utf8_to_utf16(
			     text, (uint16_t *)units,
			     sizeof(units) / sizeof(units[0]), &count))
		return false;
	KNI_NewString(units, (jsize)count, result);
	return !KNI_IsNullHandle(result);
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_ensure0(void)
{
	switch (adapter_wait_state()) {
	case ADAPTER_WAIT_READY:
		KNI_ReturnBoolean(KNI_TRUE);
	case ADAPTER_WAIT_UNAVAILABLE:
		KNI_ReturnBoolean(KNI_FALSE);
	case ADAPTER_WAIT_FAILED:
		KNI_ThrowNew("java/lang/OutOfMemoryError",
			     "Cannot wait for the Bluetooth adapter");
		KNI_ReturnBoolean(KNI_FALSE);
	case ADAPTER_WAIT_AGAIN:
		KNI_ReturnBoolean(KNI_FALSE);
	}
	KNI_ReturnBoolean(KNI_FALSE);
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_isPowerOn0(void)
{
	switch (adapter_wait_state()) {
	case ADAPTER_WAIT_READY:
		KNI_ReturnBoolean(
			fplinux_bluez_adapter_powered(bluetooth.adapter) ?
				KNI_TRUE :
				KNI_FALSE);
	case ADAPTER_WAIT_UNAVAILABLE:
		KNI_ReturnBoolean(KNI_FALSE);
	case ADAPTER_WAIT_FAILED:
		KNI_ThrowNew("java/lang/OutOfMemoryError",
			     "Cannot wait for the Bluetooth adapter");
		KNI_ReturnBoolean(KNI_FALSE);
	case ADAPTER_WAIT_AGAIN:
		KNI_ReturnBoolean(KNI_FALSE);
	}
	KNI_ReturnBoolean(KNI_FALSE);
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_address0(void)
{
	char address[ADDRESS_BYTES];
	const char *bluez;
	enum adapter_wait state = adapter_wait_state();

	KNI_StartHandles(1);
	KNI_DeclareHandle(result);
	/* On AGAIN the thread was marked blocked by adapter_wait_state(); this
	 * entry returns a null placeholder and the VM re-enters after a slice.
	 * Reading the inventory never powers on the radio. */
	if (state == ADAPTER_WAIT_READY) {
		bluez = fplinux_bluez_adapter_address(bluetooth.adapter);
		if (address_text(bluez, address))
			KNI_NewStringUTF(address, result);
	} else if (state == ADAPTER_WAIT_FAILED) {
		KNI_ThrowNew("java/lang/OutOfMemoryError",
			     "Cannot wait for the Bluetooth adapter");
	}
	KNI_EndHandlesAndReturnObject(result);
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_addressAbsent0(void)
{
	adapter_start();
	if (!bluetooth.adapter)
		return KNI_TRUE;
	if (!fplinux_bluez_adapter_inventory_loaded(bluetooth.adapter))
		return KNI_FALSE;
	return fplinux_bluez_adapter_present(bluetooth.adapter) ? KNI_FALSE :
								  KNI_TRUE;
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_name0(void)
{
	const char *name;

	KNI_StartHandles(1);
	KNI_DeclareHandle(result);
	adapter_start();
	if (bluetooth.adapter &&
	    fplinux_bluez_adapter_present(bluetooth.adapter)) {
		name = fplinux_bluez_adapter_name(bluetooth.adapter);
		if (name && name[0])
			KNI_NewStringUTF(name, result);
	}
	KNI_EndHandlesAndReturnObject(result);
}

/*
 * A successful cached remote name, including the empty string, or null when
 * this address has no successful result yet.  This call never waits for a
 * live resolver, so a cache hit for another address is not blocked by it.
 */
KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_cachedName0(void)
{
	char address[ADDRESS_BYTES];
	char normalized[ADDRESS_BYTES];
	const char *cached = NULL;
	bool valid;

	KNI_StartHandles(1);
	KNI_DeclareHandle(input);
	KNI_GetParameterAsObject(1, input);
	valid = java_string(input, address, sizeof(address));
	KNI_EndHandles();

	name_operation_start();
	KNI_StartHandles(1);
	KNI_DeclareHandle(result);
	if (valid && address_text(address, normalized) && name_operation &&
	    fplinux_name_operation_cache_lookup(name_operation, normalized,
						&cached) &&
	    !new_name_string(cached, result))
		KNI_ThrowNew("java/io/IOException",
			     "Remote name is not valid UTF-8");
	KNI_EndHandlesAndReturnObject(result);
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_remoteName0(void)
{
	char address[ADDRESS_BYTES];
	char normalized[ADDRESS_BYTES];
	const char *name = NULL;
	const char *error_class = NULL;
	const char *error_text = NULL;
	enum fplinux_name_action action;
	bool always_ask = KNI_GetParameterAsBoolean(2);
	bool valid;

	KNI_StartHandles(1);
	KNI_DeclareHandle(input);
	KNI_GetParameterAsObject(1, input);
	valid = java_string(input, address, sizeof(address));
	KNI_EndHandles();

	if (!valid || !address_text(address, normalized)) {
		KNI_StartHandles(1);
		KNI_DeclareHandle(result);
		KNI_EndHandlesAndReturnObject(result);
	}

	KNI_StartHandles(1);
	KNI_DeclareHandle(result);
	name_operation_start();
	action = fplinux_name_operation_step(name_operation, normalized,
					     always_ask, name_pump, &name,
					     &error_class, &error_text);
	switch (action) {
	case FPLINUX_NAME_RETURN:
		if (!new_name_string(name, result))
			KNI_ThrowNew("java/io/IOException",
				     "Remote name is not valid UTF-8");
		break;
	case FPLINUX_NAME_NULL:
		break;
	case FPLINUX_NAME_ERROR:
		KNI_ThrowNew(error_class, error_text);
		break;
	case FPLINUX_NAME_RADIO_OFF:
		notify_radio_off();
		KNI_ThrowNew("java/io/IOException", "Bluetooth is off");
		break;
	case FPLINUX_NAME_WAIT:
		/* the operation yielded; the VM re-enters this native */
		break;
	}
	KNI_EndHandlesAndReturnObject(result);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_trusted0(void)
{
	char address[ADDRESS_BYTES];
	char candidate[ADDRESS_BYTES];
	bool valid;
	int result = 0;
	enum adapter_wait state = ADAPTER_WAIT_UNAVAILABLE;

	KNI_StartHandles(1);
	KNI_DeclareHandle(input);
	KNI_GetParameterAsObject(1, input);
	valid = java_string(input, address, sizeof(address));
	KNI_EndHandles();

	if (!valid)
		KNI_ReturnInt(-1);
	state = adapter_wait_state();
	/* On AGAIN the current Java thread is already marked blocked. */
	if (state == ADAPTER_WAIT_AGAIN)
		KNI_ReturnInt(0);
	if (state != ADAPTER_WAIT_READY || !bluetooth.adapter ||
	    !fplinux_bluez_adapter_present(bluetooth.adapter))
		KNI_ReturnInt(-1);
	/* Device1.Trusted is the BCC trust bit. Pairing, a live ACL and the
	 * connection's requested security are different facts. */
	for (size_t i = 0;
	     i < fplinux_bluez_adapter_device_count(bluetooth.adapter); ++i) {
		const struct fplinux_bluez_device *device =
			fplinux_bluez_adapter_device_at(bluetooth.adapter, i);

		if (!device || !address_text(device->address, candidate) ||
		    strcmp(candidate, address))
			continue;
		result = device->trusted ? 1 : 0;
		break;
	}
	KNI_ReturnInt(result);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_linkState0(void)
{
	char address[ADDRESS_BYTES];
	const char *local;
	const char *phase = NULL;
	uint32_t bits = 0;
	int result;
	bool valid;
	enum adapter_wait state = ADAPTER_WAIT_UNAVAILABLE;

	KNI_StartHandles(1);
	KNI_DeclareHandle(input);
	KNI_GetParameterAsObject(1, input);
	valid = java_string(input, address, sizeof(address));
	KNI_EndHandles();

	if (!valid)
		KNI_ReturnInt(-1);
	state = adapter_wait_state();
	if (state == ADAPTER_WAIT_AGAIN)
		KNI_ReturnInt(0);
	if (state != ADAPTER_WAIT_READY || !bluetooth.adapter ||
	    !fplinux_bluez_adapter_present(bluetooth.adapter))
		KNI_ReturnInt(-1);
	local = fplinux_bluez_adapter_address(bluetooth.adapter);
	if (!local || !local[0])
		KNI_ReturnInt(-1);
	/* Read-only HCIGETCONNINFO against the live ACL, if one exists. */
	result = fplinux_pm_acl_query_text(local, address, NULL, &bits, &phase);
	if (result == FPLINUX_PM_ACL_ABSENT)
		KNI_ReturnInt(0);
	if (result != FPLINUX_PM_ACL_PRESENT)
		KNI_ReturnInt(-1);
	KNI_ReturnInt((int)bits);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_LinkSecurity_peerEncrypted0(void)
{
	char address[ADDRESS_BYTES];
	char local[ADDRESS_BYTES];
	const char *phase = NULL;
	uint32_t bits = 0;
	enum adapter_wait state;
	int result;
	bool valid;

	KNI_StartHandles(1);
	KNI_DeclareHandle(input);
	KNI_GetParameterAsObject(1, input);
	valid = java_string(input, address, sizeof(address));
	KNI_EndHandles();
	if (!valid)
		KNI_ReturnInt(0);
	state = adapter_wait_state();
	if (state != ADAPTER_WAIT_READY)
		KNI_ReturnInt(0);
	if (!bluetooth.adapter ||
	    !fplinux_bluez_adapter_present(bluetooth.adapter) ||
	    !address_text(fplinux_bluez_adapter_address(bluetooth.adapter),
			  local))
		KNI_ReturnInt(0);
	/* This runs after adapter readiness on every native invocation, including
	 * reentry. No address-only query occurs for matching or unknown fds. */
	result = fplinux_pm_network_peer_encrypted(local, address);
	if (result >= 0)
		KNI_ReturnInt(result == 1);
	result = fplinux_pm_acl_query_text(local, address, NULL, &bits, &phase);
	KNI_ReturnInt(result == FPLINUX_PM_ACL_PRESENT &&
		      (bits & FPLINUX_PM_ACL_ENCRYPT) != 0);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_class0(void)
{
	int record = -1;

	adapter_start();
	if (bluetooth.adapter)
		record = fplinux_bluez_adapter_class(bluetooth.adapter);
	KNI_ReturnInt(record);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_discoverable0(void)
{
	int mode;

	adapter_start();
	if (!bluetooth.adapter ||
	    !fplinux_bluez_adapter_present(bluetooth.adapter) ||
	    !fplinux_bluez_adapter_powered(bluetooth.adapter))
		KNI_ReturnInt(0);

	mode = fplinux_bluez_adapter_discoverable_mode(bluetooth.adapter);
	if (mode == FPLINUX_BLUEZ_DISCOVERABLE_OFF)
		KNI_ReturnInt(0);
	if (mode == FPLINUX_BLUEZ_DISCOVERABLE_LIMITED)
		KNI_ReturnInt(JAVA_LIAC);
	if (mode == FPLINUX_BLUEZ_DISCOVERABLE_GENERAL)
		KNI_ReturnInt(JAVA_GIAC);

	/* An older daemon has no private Mode property. */
	KNI_ReturnInt(fplinux_bluez_adapter_visibility(bluetooth.adapter) ==
				      FPLINUX_BLUEZ_HIDDEN ?
			      0 :
			      JAVA_GIAC);
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_setDiscoverable0(void)
{
	int mode = KNI_GetParameterAsInt(1);
	int timeout = KNI_GetParameterAsInt(2);

	/*
	 * One absolute deadline covers adapter readiness, the private SetMode
	 * call and its property readback.  A re-entry after wait_native() keeps
	 * the same deadline instead of starting a fresh per-stage timeout.
	 */
	if (!discoverable_set.deadline_ms)
		discoverable_set.deadline_ms =
			now_ms() + DISCOVERABLE_TIMEOUT_MS;

	for (;;) {
		if (discoverable_set.phase == DISCOVERABLE_SET_IDLE) {
			enum adapter_wait state;

			if (expired(discoverable_set.deadline_ms)) {
				finish_discoverable_set();
				KNI_ThrowNew(
					"javax/bluetooth/BluetoothStateException",
					"Bluetooth did not answer the discoverable request");
				KNI_ReturnBoolean(KNI_FALSE);
			}
			state = adapter_wait_state();

			if (state == ADAPTER_WAIT_AGAIN)
				KNI_ReturnBoolean(KNI_FALSE);
			if (state == ADAPTER_WAIT_UNAVAILABLE) {
				finish_discoverable_set();
				KNI_ThrowNew(
					"javax/bluetooth/BluetoothStateException",
					"Bluetooth is unavailable");
				KNI_ReturnBoolean(KNI_FALSE);
			}
			if (state == ADAPTER_WAIT_FAILED) {
				finish_discoverable_set();
				KNI_ThrowNew(
					"java/lang/OutOfMemoryError",
					"Cannot wait for the Bluetooth adapter");
				KNI_ReturnBoolean(KNI_FALSE);
			}
			if (!fplinux_bluez_adapter_powered(bluetooth.adapter)) {
				finish_discoverable_set();
				notify_radio_off();
				KNI_ThrowNew(
					"javax/bluetooth/BluetoothStateException",
					"Bluetooth is off");
				KNI_ReturnBoolean(KNI_FALSE);
			}
			if (mode < FPLINUX_BLUEZ_DISCOVERABLE_OFF ||
			    mode > FPLINUX_BLUEZ_DISCOVERABLE_LIMITED ||
			    timeout < 0 || timeout > UINT16_MAX ||
			    (mode == FPLINUX_BLUEZ_DISCOVERABLE_LIMITED &&
			     timeout == 0)) {
				finish_discoverable_set();
				KNI_ReturnBoolean(KNI_FALSE);
			}

			discoverable_set.phase = DISCOVERABLE_SET_WAIT;
			discoverable_set.applied = false;
			discoverable_set.completed = false;
			discoverable_set.error = 0;

			{
				uint64_t now = now_ms();
				uint64_t deadline =
					discoverable_set.deadline_ms;
				int remaining = now < deadline ?
							(int)(deadline - now) :
							0;

				if (!remaining) {
					finish_discoverable_set();
					KNI_ThrowNew(
						"javax/bluetooth/BluetoothStateException",
						"Bluetooth did not answer the discoverable request");
					KNI_ReturnBoolean(KNI_FALSE);
				}
				if (!fplinux_bluez_adapter_set_discoverable_mode(
					    bluetooth.adapter, mode,
					    (uint16_t)timeout, remaining)) {
					int error = fplinux_bluez_adapter_error(
						bluetooth.adapter);

					if (error == EBUSY &&
					    !expired(discoverable_set
							     .deadline_ms)) {
						/*
						 * Another mutation owns the
						 * adapter.  Return to the VM
						 * and retry under the same
						 * absolute deadline; do not
						 * reset the deadline here.
						 */
						discoverable_set.phase =
							DISCOVERABLE_SET_IDLE;
						discoverable_set.completed =
							false;
						if (!wait_native()) {
							KNI_ThrowNew(
								"java/lang/OutOfMemoryError",
								"Cannot wait for the Bluetooth adapter");
						}
						KNI_ReturnBoolean(KNI_FALSE);
					}
					finish_discoverable_set();
					if (error == ENETDOWN) {
						notify_radio_off();
						KNI_ThrowNew(
							"javax/bluetooth/BluetoothStateException",
							"Bluetooth is off");
					} else if (error == ENODEV) {
						KNI_ThrowNew(
							"javax/bluetooth/BluetoothStateException",
							"Bluetooth is unavailable");
					} else if (error == EINVAL ||
						   error == ENOTSUP) {
						KNI_ReturnBoolean(KNI_FALSE);
					} else {
						KNI_ThrowNew(
							"javax/bluetooth/BluetoothStateException",
							"Cannot change the discoverable mode");
					}
					KNI_ReturnBoolean(KNI_FALSE);
				}
			}
			if (!wait_native()) {
				finish_discoverable_set();
				KNI_ThrowNew(
					"java/lang/OutOfMemoryError",
					"Cannot wait for the Bluetooth adapter");
			}
			KNI_ReturnBoolean(KNI_FALSE);
		}

		if (expired(discoverable_set.deadline_ms)) {
			finish_discoverable_set();
			KNI_ThrowNew(
				"javax/bluetooth/BluetoothStateException",
				"Bluetooth did not answer the discoverable request");
			KNI_ReturnBoolean(KNI_FALSE);
		}
		if (!bluetooth.adapter) {
			finish_discoverable_set();
			KNI_ThrowNew("javax/bluetooth/BluetoothStateException",
				     "Bluetooth is unavailable");
			KNI_ReturnBoolean(KNI_FALSE);
		}
		if (!discoverable_set.completed &&
		    fplinux_bluez_adapter_pending(bluetooth.adapter)) {
			if (!wait_native()) {
				finish_discoverable_set();
				KNI_ThrowNew(
					"java/lang/OutOfMemoryError",
					"Cannot wait for the Bluetooth adapter");
			}
			KNI_ReturnBoolean(KNI_FALSE);
		}
		if (!discoverable_set.completed) {
			finish_discoverable_set();
			KNI_ThrowNew("javax/bluetooth/BluetoothStateException",
				     "Bluetooth is unavailable");
			KNI_ReturnBoolean(KNI_FALSE);
		}

		{
			bool applied = discoverable_set.applied;
			int error = discoverable_set.error;

			finish_discoverable_set();
			if (applied)
				KNI_ReturnBoolean(KNI_TRUE);
			if (!error || error == EACCES || error == EPERM ||
			    error == EINVAL || error == ENOTSUP)
				KNI_ReturnBoolean(KNI_FALSE);
			if (error == ENETDOWN) {
				notify_radio_off();
				KNI_ThrowNew(
					"javax/bluetooth/BluetoothStateException",
					"Bluetooth is off");
			} else {
				KNI_ThrowNew(
					"javax/bluetooth/BluetoothStateException",
					"Cannot change the discoverable mode");
			}
			KNI_ReturnBoolean(KNI_FALSE);
		}
	}
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_retrieve0(void)
{
	int option = KNI_GetParameterAsInt(1);

	KNI_StartHandles(2);
	KNI_DeclareHandle(array);
	KNI_DeclareHandle(text);
	if (option == 0 && bluetooth.cached_count) {
		SNI_NewArray(SNI_STRING_ARRAY, bluetooth.cached_count, array);
		if (KNI_IsNullHandle(array)) {
			KNI_ThrowNew("java/lang/OutOfMemoryError", NULL);
		} else {
			for (size_t i = 0; i < bluetooth.cached_count; ++i) {
				KNI_NewStringUTF(bluetooth.cached[i], text);
				if (KNI_IsNullHandle(text))
					break;
				KNI_SetObjectArrayElement(array, i, text);
			}
		}
	}
	KNI_EndHandlesAndReturnObject(array);
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_startInquiry0(void)
{
	if (bluetooth.start_phase == START_IDLE) {
		if (bluetooth.inquiry_active) {
			KNI_ThrowNew("javax/bluetooth/BluetoothStateException",
				     "an inquiry is already in progress");
			KNI_ReturnBoolean(KNI_FALSE);
		}
		adapter_start();
		discovery_adapter_start();
		if (!bluetooth.adapter || !bluetooth.discovery_adapter) {
			KNI_ThrowNew("javax/bluetooth/BluetoothStateException",
				     "Bluetooth is unavailable");
			KNI_ReturnBoolean(KNI_FALSE);
		}
		bluetooth.start_deadline_ms = now_ms() + START_TIMEOUT_MS;
		bluetooth.start_phase = START_ADAPTER;
		reported_reset();
		bluetooth.accepting_found = false;
		bluetooth.overflow = false;
		bluetooth.terminal_pending = false;
		bluetooth.terminal_cleanup_done = false;
		bluetooth.terminal_result = 0;
		clear_inquiry_events();
	}
	for (;;) {
		if (!bluetooth.adapter || !bluetooth.discovery_adapter) {
			finish_start_failure();
			KNI_ThrowNew("javax/bluetooth/BluetoothStateException",
				     "Bluetooth is unavailable");
			KNI_ReturnBoolean(KNI_FALSE);
		}
		/*
		 * A StartDiscovery request may already be outstanding when the
		 * radio-off property arrives.  EBUSY alone is not radio-off;
		 * only an accepted Powered=false changes the diagnostic.
		 */
		if (bluetooth.start_phase != START_ADAPTER &&
		    ((fplinux_bluez_adapter_present(bluetooth.adapter) &&
		      !fplinux_bluez_adapter_powered(bluetooth.adapter)) ||
		     (fplinux_bluez_adapter_present(
			      bluetooth.discovery_adapter) &&
		      !fplinux_bluez_adapter_powered(
			      bluetooth.discovery_adapter)))) {
			notify_radio_off();
			finish_start_failure();
			KNI_ThrowNew("javax/bluetooth/BluetoothStateException",
				     "Bluetooth is off");
			KNI_ReturnBoolean(KNI_FALSE);
		}
		if (bluetooth.start_deadline_ms &&
		    expired(bluetooth.start_deadline_ms)) {
			finish_start_failure();
			KNI_ThrowNew(
				"javax/bluetooth/BluetoothStateException",
				"Bluetooth did not answer the inquiry request");
			KNI_ReturnBoolean(KNI_FALSE);
		}
		switch (bluetooth.start_phase) {
		case START_ADAPTER:
			if (!fplinux_bluez_adapter_present(bluetooth.adapter) ||
			    !fplinux_bluez_adapter_present(
				    bluetooth.discovery_adapter)) {
				if (!wait_native()) {
					finish_start_failure();
					KNI_ThrowNew(
						"java/lang/OutOfMemoryError",
						"Cannot wait for the Bluetooth adapter");
				}
				KNI_ReturnBoolean(KNI_FALSE);
				break;
			}
			if (!fplinux_bluez_adapter_powered(bluetooth.adapter) ||
			    !fplinux_bluez_adapter_powered(
				    bluetooth.discovery_adapter)) {
				notify_radio_off();
				finish_start_failure();
				KNI_ThrowNew(
					"javax/bluetooth/BluetoothStateException",
					"Bluetooth is off");
				KNI_ReturnBoolean(KNI_FALSE);
			}
			bluetooth.start_phase = START_FILTER;
			break;
		case START_FILTER:
			if (fplinux_bluez_adapter_pending(
				    bluetooth.discovery_adapter)) {
				if (!wait_native()) {
					finish_start_failure();
					KNI_ThrowNew(
						"java/lang/OutOfMemoryError",
						"Cannot select the inquiry transport");
				}
				KNI_ReturnBoolean(KNI_FALSE);
			}
			if (!fplinux_bluez_adapter_set_discovery_transport(
				    bluetooth.discovery_adapter, "bredr",
				    ADAPTER_TIMEOUT_MS)) {
				int error = fplinux_bluez_adapter_error(
					bluetooth.discovery_adapter);

				if (error == EBUSY) {
					if (!wait_native()) {
						finish_start_failure();
						KNI_ThrowNew(
							"java/lang/OutOfMemoryError",
							"Cannot select the inquiry transport");
					}
					KNI_ReturnBoolean(KNI_FALSE);
				}
				if (error == ENETDOWN) {
					notify_radio_off();
					finish_start_failure();
					KNI_ThrowNew(
						"javax/bluetooth/BluetoothStateException",
						"Bluetooth is off");
					KNI_ReturnBoolean(KNI_FALSE);
				}
				finish_start_failure();
				KNI_ThrowNew(
					"javax/bluetooth/BluetoothStateException",
					"could not select a BR/EDR inquiry");
				KNI_ReturnBoolean(KNI_FALSE);
			}
			bluetooth.start_phase = START_DISCOVERY;
			break;
		case START_DISCOVERY:
			if (fplinux_bluez_adapter_pending(
				    bluetooth.discovery_adapter)) {
				if (!wait_native()) {
					finish_start_failure();
					KNI_ThrowNew(
						"java/lang/OutOfMemoryError",
						"Cannot start the inquiry");
				}
				KNI_ReturnBoolean(KNI_FALSE);
			}
			if (fplinux_bluez_adapter_error(
				    bluetooth.discovery_adapter)) {
				int error = fplinux_bluez_adapter_error(
					bluetooth.discovery_adapter);

				if (error == ENETDOWN) {
					notify_radio_off();
					finish_start_failure();
					KNI_ThrowNew(
						"javax/bluetooth/BluetoothStateException",
						"Bluetooth is off");
					KNI_ReturnBoolean(KNI_FALSE);
				}
				finish_start_failure();
				KNI_ThrowNew(
					"javax/bluetooth/BluetoothStateException",
					"could not select a BR/EDR inquiry");
				KNI_ReturnBoolean(KNI_FALSE);
			}
			/* The device found gate also requires this client's
			 * confirmed discovery session. */
			bluetooth.accepting_found = true;
			if (!fplinux_bluez_adapter_set_discovery(
				    bluetooth.discovery_adapter, true,
				    ADAPTER_TIMEOUT_MS)) {
				int error = fplinux_bluez_adapter_error(
					bluetooth.discovery_adapter);

				if (error == EBUSY) {
					if (!wait_native()) {
						finish_start_failure();
						KNI_ThrowNew(
							"java/lang/OutOfMemoryError",
							"Cannot start the inquiry");
					}
					KNI_ReturnBoolean(KNI_FALSE);
				}
				if (error == ENETDOWN) {
					notify_radio_off();
					finish_start_failure();
					KNI_ThrowNew(
						"javax/bluetooth/BluetoothStateException",
						"Bluetooth is off");
					KNI_ReturnBoolean(KNI_FALSE);
				}
				finish_start_failure();
				KNI_ThrowNew(
					"javax/bluetooth/BluetoothStateException",
					"could not start the inquiry");
				KNI_ReturnBoolean(KNI_FALSE);
			}
			bluetooth.start_phase = START_ACTIVE;
			break;
		case START_ACTIVE:
			if (fplinux_bluez_adapter_pending(
				    bluetooth.discovery_adapter)) {
				if (!wait_native()) {
					finish_start_failure();
					KNI_ThrowNew(
						"java/lang/OutOfMemoryError",
						"Cannot start the inquiry");
				}
				KNI_ReturnBoolean(KNI_FALSE);
			}
			if (fplinux_bluez_adapter_error(
				    bluetooth.discovery_adapter)) {
				int error = fplinux_bluez_adapter_error(
					bluetooth.discovery_adapter);

				if (error == ENETDOWN) {
					notify_radio_off();
					finish_start_failure();
					KNI_ThrowNew(
						"javax/bluetooth/BluetoothStateException",
						"Bluetooth is off");
					KNI_ReturnBoolean(KNI_FALSE);
				}
				finish_start_failure();
				KNI_ThrowNew(
					"javax/bluetooth/BluetoothStateException",
					"could not start the inquiry");
				KNI_ReturnBoolean(KNI_FALSE);
			}
			if (fplinux_bluez_adapter_discovering(
				    bluetooth.discovery_adapter)) {
				bluetooth.inquiry_active = true;
				bluetooth.canceling = false;
				bluetooth.stopping = false;
				bluetooth.deadline_ms =
					now_ms() + INQUIRY_DURATION_MS;
				bluetooth.start_phase = START_IDLE;
				bluetooth.start_deadline_ms = 0;
				if (bluetooth.overflow)
					queue_terminal(JAVA_INQUIRY_ERROR);
				KNI_ReturnBoolean(KNI_TRUE);
			}
			if (!wait_native()) {
				finish_start_failure();
				KNI_ThrowNew("java/lang/OutOfMemoryError",
					     "Cannot start the inquiry");
			}
			KNI_ReturnBoolean(KNI_FALSE);
			break;
		case START_IDLE:
			KNI_ReturnBoolean(KNI_FALSE);
			break;
		}
	}
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_cancelInquiry0(void)
{
	/* A committed terminal already owns the inquiry outcome. Cancelling it
	 * would discard queued device callbacks, so report that no cancellation
	 * was possible and let the terminal be delivered normally. */
	if (!bluetooth.inquiry_active || bluetooth.terminal_pending)
		KNI_ReturnBoolean(KNI_FALSE);
	if (bluetooth.canceling)
		KNI_ReturnBoolean(KNI_TRUE);
	bluetooth.canceling = true;
	bluetooth.stopping = false;
	clear_inquiry_events();
	KNI_ReturnBoolean(KNI_TRUE);
}

static void finish_abandon(void)
{
	bluetooth.inquiry_active = false;
	bluetooth.canceling = false;
	bluetooth.stopping = false;
	bluetooth.start_phase = START_IDLE;
	bluetooth.start_deadline_ms = 0;
	bluetooth.deadline_ms = 0;
	bluetooth.accepting_found = false;
	bluetooth.overflow = false;
	bluetooth.terminal_pending = false;
	bluetooth.terminal_cleanup_done = false;
	bluetooth.terminal_result = 0;
	reported_reset();
	clear_inquiry_events();
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_abandonInquiry0(void)
{
	if (!bluetooth.discovery_adapter ||
	    !fplinux_bluez_adapter_discovery_owned(
		    bluetooth.discovery_adapter)) {
		finish_abandon();
		KNI_ReturnBoolean(KNI_TRUE);
	}
	if (!bluetooth.stopping) {
		bluetooth.canceling = true;
		begin_stop(true);
	}
	if (!bluetooth.discovery_adapter ||
	    !fplinux_bluez_adapter_discovery_owned(
		    bluetooth.discovery_adapter)) {
		finish_abandon();
		KNI_ReturnBoolean(KNI_TRUE);
	}
	if (bluetooth.stopping &&
	    !fplinux_bluez_adapter_pending(bluetooth.discovery_adapter)) {
		release_discovery_session();
		finish_abandon();
		KNI_ReturnBoolean(KNI_TRUE);
	}
	if (!wait_native()) {
		reset_discovery_adapter();
		finish_abandon();
		KNI_ThrowNew("java/lang/OutOfMemoryError",
			     "Cannot release the abandoned inquiry");
	}
	KNI_ReturnBoolean(KNI_FALSE);
}

static struct {
	jfieldID type;
	jfieldID address;
	jfieldID device_class;
	jfieldID result;
	jfieldID trans_id;
	jfieldID record_count;
	jfieldID result_handle;
} event_fields;

KNIEXPORT KNI_RETURNTYPE_VOID
Java_org_fplinux_phoneme_bluetooth_Bluetooth_initEvent0(void)
{
	KNI_StartHandles(2);
	KNI_DeclareHandle(output);
	KNI_DeclareHandle(cls);
	KNI_GetParameterAsObject(1, output);
	KNI_GetObjectClass(output, cls);
	if (!KNI_IsNullHandle(cls)) {
		event_fields.type = KNI_GetFieldID(cls, "type", "I");
		event_fields.address =
			KNI_GetFieldID(cls, "address", "Ljava/lang/String;");
		event_fields.device_class =
			KNI_GetFieldID(cls, "deviceClass", "I");
		event_fields.result = KNI_GetFieldID(cls, "result", "I");
		event_fields.trans_id = KNI_GetFieldID(cls, "transID", "I");
		event_fields.record_count =
			KNI_GetFieldID(cls, "recordCount", "I");
		event_fields.result_handle =
			KNI_GetFieldID(cls, "resultHandle", "I");
	}
	if (KNI_IsNullHandle(cls) || !event_fields.type ||
	    !event_fields.address || !event_fields.device_class ||
	    !event_fields.result || !event_fields.trans_id ||
	    !event_fields.record_count || !event_fields.result_handle)
		KNI_ThrowNew("java/lang/IllegalStateException",
			     "BluetoothEvent fields unavailable");
	KNI_EndHandles();
	KNI_ReturnVoid();
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_nextEvent0(void)
{
	struct inquiry_event event;

	if (!has_queued_events()) {
		if (bluetooth.terminal_pending && terminal_cleanup_complete()) {
			event = (struct inquiry_event){
				.type = INQUIRY_EVENT_COMPLETED,
				.result = bluetooth.terminal_result,
			};
			bluetooth.terminal_pending = false;
			bluetooth.terminal_cleanup_done = false;
			bluetooth.terminal_result = 0;
			bluetooth.inquiry_active = false;
			bluetooth.canceling = false;
			bluetooth.stopping = false;
			bluetooth.deadline_ms = 0;
			bluetooth.accepting_found = false;
			bluetooth.overflow = false;
			reported_reset();
		} else {
			if (!bluetooth.inquiry_active &&
			    !bluetooth.terminal_pending &&
			    !fplinux_pm_sdp_event_pending())
				KNI_ReturnBoolean(KNI_FALSE);
			if (midp_thread_wait(AMS_SIGNAL, INQUIRY_DESCRIPTOR,
					     NULL) < 0) {
				cancel_inquiry();
				KNI_ThrowNew(
					"java/lang/OutOfMemoryError",
					"Cannot wait for an inquiry event");
			}
			KNI_ReturnBoolean(KNI_FALSE);
		}
	} else if (bluetooth.service_count) {
		event = bluetooth.service_events[bluetooth.service_first];
		bluetooth.service_first =
			(bluetooth.service_first + 1) % SERVICE_EVENT_QUEUE;
		bluetooth.service_count--;
	} else {
		event = bluetooth.events[bluetooth.first];
		bluetooth.first = (bluetooth.first + 1) % EVENT_QUEUE;
		bluetooth.count--;
	}
	if (event.type == INQUIRY_EVENT_DEVICE)
		cache_device(event.address);
	KNI_StartHandles(2);
	KNI_DeclareHandle(output);
	KNI_DeclareHandle(text);
	KNI_GetParameterAsObject(1, output);
	KNI_SetIntField(output, event_fields.type, event.type);
	if (event.address[0]) {
		KNI_NewStringUTF(event.address, text);
		if (KNI_IsNullHandle(text))
			KNI_ThrowNew("java/lang/OutOfMemoryError", NULL);
		else
			KNI_SetObjectField(output, event_fields.address, text);
	}
	KNI_SetIntField(output, event_fields.device_class, event.device_class);
	KNI_SetIntField(output, event_fields.result, event.result);
	KNI_SetIntField(output, event_fields.trans_id, event.trans_id);
	KNI_SetIntField(output, event_fields.record_count, event.record_count);
	KNI_SetIntField(output, event_fields.result_handle,
			event.result_handle);
	KNI_EndHandles();
	KNI_ReturnBoolean(KNI_TRUE);
}

#ifdef FPLINUX_PM_BLUETOOTH_TEST
/* Host test seam: the production object is compiled without this define. */
struct fplinux_bluez_adapter *fplinux_pm_bluetooth_test_adapter(void)
{
	return bluetooth.adapter;
}
#endif
