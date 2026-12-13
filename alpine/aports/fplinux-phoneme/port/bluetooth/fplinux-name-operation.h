/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_NAME_OPERATION_H
#define FPLINUX_NAME_OPERATION_H

#include <stdbool.h>
#include <stdint.h>

#include "fplinux-remote-name.h"

/*
 * One remote-name operation per VM.  The caller re-enters step() after every
 * SNI wait; the operation owns the address, the cold adapter wait, the
 * resolver wait and a cancel marker.  A canceled cold wait must not start the
 * request again on re-entry.
 */

enum fplinux_name_adapter_state {
	FPLINUX_NAME_ADAPTER_READY,
	FPLINUX_NAME_ADAPTER_AGAIN,
	FPLINUX_NAME_ADAPTER_UNAVAILABLE,
	FPLINUX_NAME_ADAPTER_FAILED,
};

struct fplinux_name_adapter_ops {
	enum fplinux_name_adapter_state (*state)(void *context);
	/* A non-empty, live Device1.Name; never Alias. */
	bool (*device_name)(void *context, const char *address,
			    const char **name);
	bool (*powered)(void *context);
	/* Starts one private resolver request. */
	bool (*request)(void *context, const char *address, int timeout_ms);
	bool (*pending)(void *context);
	void (*cancel)(void *context);
	/* Yields the Java thread; true when the VM will re-enter. */
	bool (*wait)(void *context);
	int (*error)(void *context);
	uint64_t (*now_ms)(void *context);
};

enum fplinux_name_action {
	FPLINUX_NAME_RETURN,
	FPLINUX_NAME_NULL,
	FPLINUX_NAME_ERROR,
	FPLINUX_NAME_RADIO_OFF,
	FPLINUX_NAME_WAIT,
};

struct fplinux_name_operation;

struct fplinux_name_operation *
fplinux_name_operation_new(const struct fplinux_name_adapter_ops *ops,
			   void *context);
void fplinux_name_operation_free(struct fplinux_name_operation *operation);
/* VM teardown: a re-entry of the current wait reports cancellation. */
void fplinux_name_operation_cancel(struct fplinux_name_operation *operation);
/* Resolver completion, including an empty successful name. */
void fplinux_name_operation_resolved(struct fplinux_name_operation *operation,
				     int error, const char *name,
				     uint64_t pump);
/* A newly parsed Device1.Name snapshot.  The observation is deduplicated
 * across adapter reconnects and against a resolver result in the same pump.
 * A live resolver result or Name change signal is not replaced by a later
 * snapshot; an earlier inventory-only snapshot is. */
void fplinux_name_operation_inventory_name(
	struct fplinux_name_operation *operation, const char *address,
	const char *name, uint64_t pump);
void fplinux_name_operation_changed_name(
	struct fplinux_name_operation *operation, const char *address,
	const char *name);
/* Pure cache lookup used by cachedName0; never waits. */
bool fplinux_name_operation_cache_lookup(
	const struct fplinux_name_operation *operation, const char *address,
	const char **name);
bool fplinux_name_operation_needs_poll(
	const struct fplinux_name_operation *operation);

enum fplinux_name_action
fplinux_name_operation_step(struct fplinux_name_operation *operation,
			    const char *address, bool always_ask, uint64_t pump,
			    const char **name, const char **error_class,
			    const char **error_text);

#endif
