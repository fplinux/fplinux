/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Inventory snapshots are not ordered observations.  A snapshot may replace
 * an earlier inventory-only cache entry, but a resolver result or a live
 * Device1.Name change signal stays authoritative.
 */
#include "fplinux-name-operation.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition, message)                                     \
	do {                                                          \
		if (!(condition)) {                                   \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, \
				__LINE__, message);                   \
			exit(1);                                      \
		}                                                     \
	} while (0)

#define A "AABBCCDDEEFF"
#define B "00AABBCCDDEE"
#define C "112233445566"

struct fake {
	enum fplinux_name_adapter_state state;
	bool powered;
	const char *device_name;
	bool pending;
	int request_calls;
	int error;
	uint64_t now;
};

static enum fplinux_name_adapter_state fake_state(void *context)
{
	return ((struct fake *)context)->state;
}

static bool fake_device_name(void *context, const char *address,
			     const char **name)
{
	struct fake *fake = context;

	(void)address;
	if (!fake->device_name || !fake->device_name[0])
		return false;
	*name = fake->device_name;
	return true;
}

static bool fake_powered(void *context)
{
	return ((struct fake *)context)->powered;
}

static bool fake_request(void *context, const char *address, int timeout_ms)
{
	struct fake *fake = context;

	(void)address;
	(void)timeout_ms;
	++fake->request_calls;
	if (fake->error)
		return false;
	fake->pending = true;
	return true;
}

static bool fake_pending(void *context)
{
	return ((struct fake *)context)->pending;
}

static void fake_cancel(void *context)
{
	((struct fake *)context)->pending = false;
}

static bool fake_wait(void *context)
{
	(void)context;
	return true;
}

static int fake_error(void *context)
{
	return ((struct fake *)context)->error;
}

static uint64_t fake_now(void *context)
{
	return ((struct fake *)context)->now;
}

static const struct fplinux_name_adapter_ops ops = {
	.state = fake_state,
	.device_name = fake_device_name,
	.powered = fake_powered,
	.request = fake_request,
	.pending = fake_pending,
	.cancel = fake_cancel,
	.wait = fake_wait,
	.error = fake_error,
	.now_ms = fake_now,
};

static enum fplinux_name_action step(struct fplinux_name_operation *operation,
				     const char *address, bool always_ask,
				     uint64_t pump, const char **name,
				     const char **error_class,
				     const char **error_text)
{
	return fplinux_name_operation_step(operation, address, always_ask, pump,
					   name, error_class, error_text);
}

static void seed_resolved(struct fplinux_name_operation *operation,
			  struct fake *fake, const char *address,
			  const char *name, uint64_t pump)
{
	const char *value = NULL;
	const char *error_class = NULL;
	const char *error_text = NULL;
	enum fplinux_name_action action;

	fake->state = FPLINUX_NAME_ADAPTER_READY;
	fake->powered = true;
	fake->pending = false;
	action = step(operation, address, true, pump, &value, &error_class,
		      &error_text);
	CHECK(action == FPLINUX_NAME_WAIT, "seed resolver start");
	fake->pending = false;
	fplinux_name_operation_resolved(operation, 0, name, pump);
	action = step(operation, address, true, pump, &value, &error_class,
		      &error_text);
	CHECK(action == FPLINUX_NAME_RETURN, "seed resolver return");
	CHECK(value && !strcmp(value, name), "seed resolver value");
}

int main(void)
{
	struct fake fake;
	struct fplinux_name_operation *operation;
	const char *name = NULL;
	const char *error_class = NULL;
	const char *error_text = NULL;
	enum fplinux_name_action action;

	memset(&fake, 0, sizeof(fake));
	fake.now = 1000;
	operation = fplinux_name_operation_new(&ops, &fake);
	CHECK(operation != NULL, "operation allocation");

	/* An inventory-only entry is a stale snapshot: a snapshot parsed after
	 * an adapter reconnect replaces it. */
	fplinux_name_operation_inventory_name(operation, A, "Snapshot one",
					      400);
	CHECK(fplinux_name_operation_cache_lookup(operation, A, &name) &&
		      !strcmp(name, "Snapshot one"),
	      "first inventory snapshot is cached");
	fplinux_name_operation_inventory_name(operation, A, "Snapshot two",
					      401);
	CHECK(fplinux_name_operation_cache_lookup(operation, A, &name) &&
		      !strcmp(name, "Snapshot two"),
	      "new inventory snapshot replaces a stale snapshot");
	fake.device_name = "Snapshot two";
	fake.powered = false;
	fake.request_calls = 0;
	action = step(operation, A, false, 401, &name, &error_class,
		      &error_text);
	CHECK(action == FPLINUX_NAME_RETURN && name &&
		      !strcmp(name, "Snapshot two"),
	      "false returns the refreshed snapshot");
	CHECK(fake.request_calls == 0, "refreshed snapshot does not use radio");

	/* A resolver result stays protected from a later inventory snapshot. */
	seed_resolved(operation, &fake, A, "Resolved name", 402);
	fplinux_name_operation_inventory_name(operation, A, "Snapshot three",
					      403);
	CHECK(fplinux_name_operation_cache_lookup(operation, A, &name) &&
		      !strcmp(name, "Resolved name"),
	      "inventory snapshot does not replace a resolver result");

	/* A live Device1.Name change signal has the same authority. */
	fplinux_name_operation_changed_name(operation, B, "Live B");
	fplinux_name_operation_inventory_name(operation, B, "Snapshot B", 404);
	CHECK(fplinux_name_operation_cache_lookup(operation, B, &name) &&
		      !strcmp(name, "Live B"),
	      "inventory snapshot does not replace a live Name change");

	/* A one-shot resolver reply without a Name signal is cached, so the
	 * next false request needs no radio. */
	fake.pending = false;
	fake.state = FPLINUX_NAME_ADAPTER_READY;
	fake.powered = true;
	fake.device_name = "Nearby phone";
	fake.request_calls = 0;
	action = step(operation, C, false, 500, &name, &error_class,
		      &error_text);
	CHECK(action == FPLINUX_NAME_RETURN && name &&
		      !strcmp(name, "Nearby phone"),
	      "inventory name before the live request");
	action =
		step(operation, C, true, 500, &name, &error_class, &error_text);
	CHECK(action == FPLINUX_NAME_WAIT && fake.request_calls == 1,
	      "alwaysAsk starts one resolver request");
	fake.pending = false;
	fplinux_name_operation_resolved(operation, 0, "Renamed phone", 500);
	action =
		step(operation, C, true, 500, &name, &error_class, &error_text);
	CHECK(action == FPLINUX_NAME_RETURN && name &&
		      !strcmp(name, "Renamed phone"),
	      "resolver result returned without a Name signal");
	fake.request_calls = 0;
	action = step(operation, C, false, 501, &name, &error_class,
		      &error_text);
	CHECK(action == FPLINUX_NAME_RETURN && name &&
		      !strcmp(name, "Renamed phone"),
	      "false uses the resolver cache");
	CHECK(fake.request_calls == 0, "false did not start a second request");

	printf("REMOTE-NAME-OPERATION PASS\n");
	fplinux_name_operation_free(operation);
	return 0;
}
