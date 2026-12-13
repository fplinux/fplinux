/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_BCC_H
#define FPLINUX_PM_BCC_H

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

/*
 * One pending BCC decision. The Java side owns the token, so a notifier close
 * can cancel exactly its own waiter. The shell presents one request at a time
 * and resolves by the same token; a late answer for an already resolved or
 * cancelled request is ignored.
 */
#define FPLINUX_PM_BCC_WAIT_DESCRIPTOR (INT_MIN + 0x4258)
#define FPLINUX_PM_BCC_PEER_BYTES 13
#define FPLINUX_PM_BCC_UUID_BYTES 33
#define FPLINUX_PM_BCC_NAME_BYTES 256
#define FPLINUX_PM_BCC_SLOTS 4

enum fplinux_pm_bcc_transport {
	FPLINUX_PM_BCC_UNKNOWN = 0,
	FPLINUX_PM_BCC_RFCOMM = 1,
	FPLINUX_PM_BCC_L2CAP = 2,
	FPLINUX_PM_BCC_GOEP = 3,
};

enum fplinux_pm_bcc_state {
	FPLINUX_PM_BCC_FREE = 0,
	FPLINUX_PM_BCC_WAITING = 1,
	FPLINUX_PM_BCC_ALLOW = 2,
	FPLINUX_PM_BCC_DENY = 3,
	FPLINUX_PM_BCC_CANCELLED = 4,
	FPLINUX_PM_BCC_UNAVAILABLE = 5,
};

struct fplinux_pm_bcc_request {
	int id;
	int transport;
	int channel;
	const char *peer_address;
	const char *local_address;
	const char *service_uuid;
	const char *service_name;
};

/*
 * The shell callback shows one system dialog and returns true when it became
 * visible. It must not approve the request itself. False means no visible
 * dialog exists; the request then fails closed. The pointer is valid only
 * during the callback.
 */
typedef bool (*fplinux_pm_bcc_present_fn)(
	void *context, const struct fplinux_pm_bcc_request *request);

/*
 * The shell removes the alert for this id. It must only remove the matching
 * modal dialog and must not resolve the request. It is called for a presented
 * request that close/visibility/VM exit cancels.
 */
typedef void (*fplinux_pm_bcc_dismiss_fn)(void *context, int id);

/* Wakes an idle VM after a decision or cancellation changed the state. */
typedef void (*fplinux_pm_bcc_wake_fn)(void *context);

void fplinux_pm_bcc_reset(void);
void fplinux_pm_bcc_set_present(fplinux_pm_bcc_present_fn present,
				void *context);
void fplinux_pm_bcc_set_dismiss(fplinux_pm_bcc_dismiss_fn dismiss,
				void *context);
void fplinux_pm_bcc_set_wake(fplinux_pm_bcc_wake_fn wake, void *context);

/* Enqueues one request. Returns the id, or 0 when the table is full. */
int fplinux_pm_bcc_begin(int id, int transport, int channel,
			 const char *peer_address, const char *local_address,
			 const char *service_uuid, const char *service_name);

/* Current state of one id, FPLINUX_PM_BCC_FREE when it is no longer known. */
int fplinux_pm_bcc_state(int id);

/*
 * Returns a final state and releases the slot. PENDING means the decision is
 * not ready yet, and UNKNOWN ids also report UNAVAILABLE.
 */
int fplinux_pm_bcc_take(int id);

/* Resolves the currently presented request. Stale or unreviewed ids fail. */
bool fplinux_pm_bcc_resolve(int id, bool allow);

/*
 * Cancels one waiting request and removes its visible alert. A resolved
 * ALLOW/DENY that has not been taken yet is also cancelled.
 */
bool fplinux_pm_bcc_cancel(int id);
/*
 * Records a cancel that raced ahead of begin(id). The next begin(id) is
 * returned as CANCELLED without showing a dialog. This closes the window
 * between Java's pending registration and the native request.
 */
void fplinux_pm_bcc_cancel_later(int id);
/*
 * Cancels every request, including an ALLOW/DENY that was resolved but not
 * taken by the waiting Java thread, and dismisses the visible alert.
 */
void fplinux_pm_bcc_cancel_all(void);

/* Shows the oldest waiting request when nothing is presented. */
bool fplinux_pm_bcc_present_next(void);

/* Slice helpers for the VM poll: a waiter needs a wake when any result is
 * ready; a free presenter can show the next queued request. */
bool fplinux_pm_bcc_has_waiting(void);
bool fplinux_pm_bcc_has_final(void);

#endif
