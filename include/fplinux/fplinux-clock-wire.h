/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_CLOCK_WIRE_H
#define FPLINUX_CLOCK_WIRE_H

#include "fplinux-clock-model.h"
#include "fplinux-storage.h"

/* Maximum encoded Clock snapshot size. */
#define CLOCK_WIRE_CAPACITY 16384

/* Application and persistence are independent: a published change is accepted
 * even when its directory synchronization must be retried.
 */
struct clock_result {
	enum clock_status status;
	bool applied;
	struct fplinux_storage_result storage;
};

enum clock_request_op {
	CLOCK_REQUEST_SNAPSHOT,
	CLOCK_REQUEST_ALARM_ADD,
	CLOCK_REQUEST_ALARM_EDIT,
	CLOCK_REQUEST_ALARM_ENABLE,
	CLOCK_REQUEST_ALARM_DELETE,
	CLOCK_REQUEST_DISMISS,
	CLOCK_REQUEST_SNOOZE,
	CLOCK_REQUEST_TIMER_SET,
	CLOCK_REQUEST_TIMER_START,
	CLOCK_REQUEST_TIMER_PAUSE,
	CLOCK_REQUEST_TIMER_RESUME,
	CLOCK_REQUEST_TIMER_STOP,
	CLOCK_REQUEST_TIMER_RESTART,
	CLOCK_REQUEST_STOPWATCH_START,
	CLOCK_REQUEST_STOPWATCH_PAUSE,
	CLOCK_REQUEST_STOPWATCH_RESET,
	CLOCK_REQUEST_STOPWATCH_LAP,
	CLOCK_REQUEST_WORLD_ADD,
	CLOCK_REQUEST_WORLD_EDIT,
	CLOCK_REQUEST_WORLD_DELETE,
	CLOCK_REQUEST_SET_VIEW,
	CLOCK_REQUEST_SET_SNOOZE,
	CLOCK_REQUEST_CLEAR_MISSED,
	CLOCK_REQUEST_SAVE,
	CLOCK_REQUEST_ALARM_CANCEL_SNOOZE,
};

/* Alarm/world IDs are stable uint32 IDs; event IDs remain exact uint64 values. */
struct clock_request {
	enum clock_request_op op;
	struct clock_alarm_spec alarm;
	uint32_t id;
	uint64_t event_id;
	bool cancel_active;
	bool enabled;
	unsigned int seconds;
	unsigned int minutes;
	int offset_minutes;
	enum clock_view view;
};

/* Launcher receives only the current event and presentation settings. NONE is
 * represented by an all-zero event. Ring actions use event.id, never row IDs.
 */
struct clock_ring {
	struct clock_event event;
	unsigned int snooze_minutes;
	uint64_t missed_total;
};

#endif
