/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_BLUETOOTH_H
#define FPLINUX_PM_BLUETOOTH_H

#include <stdbool.h>
#include <jvmspi.h>
#include "fplinux-pm-bluetooth-notice.h"

/* Called only on the VM thread, with a fresh SNI blocked-thread snapshot. */
bool fplinux_pm_bluetooth_check_events(JVMSPI_BlockedThreadInfo *threads,
				       int count);
/* True while a Java thread is blocked on the Bluetooth WAIT_DESCRIPTOR. */
bool fplinux_pm_bluetooth_has_waiters(JVMSPI_BlockedThreadInfo *threads,
				      int count);
/* True while a Bluetooth wait or an inquiry needs another VM slice. */
bool fplinux_pm_bluetooth_needs_poll(void);
/* True while the local adapter exists and is powered. */
bool fplinux_pm_bluetooth_service_ready(void);
/* Queue one service discovery event on the shared Java event queue. */
bool fplinux_pm_bluetooth_queue_service(int type, int trans_id,
					int record_count, int result_handle,
					int result);
/* Drop queued result events for one cancelled search. */
void fplinux_pm_bluetooth_drop_service_records(int trans_id);
/* Drop all queued service events (shutdown/reset). */
void fplinux_pm_bluetooth_drop_service_events(void);
/* Stops an owned discovery session while the VM shuts down. */
void fplinux_pm_bluetooth_cancel(void);
void fplinux_pm_bluetooth_cleanup(void);

/* State of the local adapter for a radio-requiring transport. */
enum fplinux_pm_bluetooth_transport_state {
	FPLINUX_PM_BLUETOOTH_TRANSPORT_READY,
	FPLINUX_PM_BLUETOOTH_TRANSPORT_PENDING,
	FPLINUX_PM_BLUETOOTH_TRANSPORT_OFF,
	FPLINUX_PM_BLUETOOTH_TRANSPORT_UNAVAILABLE,
	FPLINUX_PM_BLUETOOTH_TRANSPORT_FAILED,
};

/* Shows the existing radio-off notice only for a present but powered-off
 * adapter. Unavailable or failed adapters report their state without a
 * notice, so a caller can choose the spec exception. */
enum fplinux_pm_bluetooth_transport_state
fplinux_pm_bluetooth_transport_state(void);

/* Borrowed adapter object path for a local SDP registry operation. */
const char *fplinux_pm_bluetooth_adapter_path(void);

/* Copies the active BlueZ adapter's 12 uppercase hex digits. False while no
 * adapter address is known. A local L2CAP listener binds this address so the
 * kernel allocates its PSM for the same adapter that owns the SDP record. */
bool fplinux_pm_bluetooth_local_address(char text[13]);

#endif
