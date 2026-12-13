/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-name-operation.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REMOTE_NAME_TIMEOUT_MS 20000u
#define REMOTE_NAME_DEADLINE_MS 25000u
#define OBSERVED_ENTRIES FPLINUX_REMOTE_NAME_ENTRIES

enum operation_phase {
	OPERATION_IDLE,
	OPERATION_ADAPTER_WAIT,
	OPERATION_RESOLVER_WAIT,
	OPERATION_CANCELED,
};

struct observation {
	char address[FPLINUX_REMOTE_NAME_ADDRESS_BYTES];
	char name[FPLINUX_REMOTE_NAME_NAME_BYTES];
	bool known;
};

struct fplinux_name_operation {
	const struct fplinux_name_adapter_ops *ops;
	void *context;
	struct fplinux_remote_name_cache *cache;
	enum operation_phase phase;
	char address[FPLINUX_REMOTE_NAME_ADDRESS_BYTES];
	bool always_ask;
	bool done;
	bool unsupported;
	int error;
	char result_name[FPLINUX_REMOTE_NAME_NAME_BYTES];
	uint64_t deadline_ms;
	char resolved_address[FPLINUX_REMOTE_NAME_ADDRESS_BYTES];
	uint64_t resolved_pump;
	bool resolved_valid;
	size_t observed_next;
	struct observation observed[OBSERVED_ENTRIES];
};

static bool valid_address(const char *address)
{
	return address && strlen(address) == 12;
}

static struct observation *
find_observation(struct fplinux_name_operation *operation, const char *address)
{
	for (size_t i = 0; i < OBSERVED_ENTRIES; ++i)
		if (operation->observed[i].known &&
		    !strcmp(operation->observed[i].address, address))
			return &operation->observed[i];
	for (size_t i = 0; i < OBSERVED_ENTRIES; ++i)
		if (!operation->observed[i].known)
			return &operation->observed[i];
	/* Keep accepting live names after the table fills; replace the next
	 * slot instead of dropping the new address. */
	{
		struct observation *entry =
			&operation->observed[operation->observed_next %
					     OBSERVED_ENTRIES];

		operation->observed_next =
			(operation->observed_next + 1) % OBSERVED_ENTRIES;
		entry->known = false;
		return entry;
	}
}

static void reset_operation(struct fplinux_name_operation *operation)
{
	operation->phase = OPERATION_IDLE;
	operation->address[0] = '\0';
	operation->always_ask = false;
	operation->done = false;
	operation->unsupported = false;
	operation->error = 0;
	operation->deadline_ms = 0;
}

static enum fplinux_name_action
finish_operation(struct fplinux_name_operation *operation, const char **name,
		 const char **error_class, const char **error_text)
{
	if (operation->unsupported) {
		reset_operation(operation);
		return FPLINUX_NAME_NULL;
	}
	if (operation->error) {
		int error = operation->error;

		reset_operation(operation);
		if (error == ENETDOWN)
			return FPLINUX_NAME_RADIO_OFF;
		*error_class = "java/io/IOException";
		if (error == ENODEV)
			*error_text = "Bluetooth is unavailable";
		else
			*error_text = "Cannot contact the remote device";
		return FPLINUX_NAME_ERROR;
	}
	*name = operation->result_name;
	reset_operation(operation);
	return FPLINUX_NAME_RETURN;
}

struct fplinux_name_operation *
fplinux_name_operation_new(const struct fplinux_name_adapter_ops *ops,
			   void *context)
{
	struct fplinux_name_operation *operation;

	if (!ops || !ops->state || !ops->device_name || !ops->powered ||
	    !ops->request || !ops->pending || !ops->cancel || !ops->wait ||
	    !ops->error || !ops->now_ms)
		return NULL;
	operation = calloc(1, sizeof(*operation));
	if (!operation)
		return NULL;
	operation->cache = fplinux_remote_name_cache_new();
	if (!operation->cache) {
		free(operation);
		return NULL;
	}
	operation->ops = ops;
	operation->context = context;
	operation->phase = OPERATION_IDLE;
	return operation;
}

void fplinux_name_operation_free(struct fplinux_name_operation *operation)
{
	if (!operation)
		return;
	fplinux_remote_name_cache_free(operation->cache);
	free(operation);
}

void fplinux_name_operation_cancel(struct fplinux_name_operation *operation)
{
	if (!operation)
		return;
	if (operation->phase == OPERATION_ADAPTER_WAIT ||
	    operation->phase == OPERATION_RESOLVER_WAIT) {
		if (operation->phase == OPERATION_RESOLVER_WAIT &&
		    operation->ops->pending(operation->context))
			operation->ops->cancel(operation->context);
		operation->phase = OPERATION_CANCELED;
	}
}

void fplinux_name_operation_resolved(struct fplinux_name_operation *operation,
				     int error, const char *name, uint64_t pump)
{
	if (!operation || operation->phase != OPERATION_RESOLVER_WAIT)
		return;
	operation->done = true;
	operation->error = error;
	operation->unsupported = error == EOPNOTSUPP;
	if (error)
		return;
	if (!name || strlen(name) >= sizeof(operation->result_name)) {
		operation->error = EPROTO;
		return;
	}
	snprintf(operation->result_name, sizeof(operation->result_name), "%s",
		 name);
	/* A successful resolver result, including "", is the newest knowledge
	 * and survives a later adapter loss.  Mark it live so an inventory
	 * snapshot cannot replace it. */
	fplinux_remote_name_cache_store_live(
		operation->cache, operation->address, operation->result_name);
	snprintf(operation->resolved_address,
		 sizeof(operation->resolved_address), "%s", operation->address);
	operation->resolved_pump = pump;
	operation->resolved_valid = true;
}

void fplinux_name_operation_inventory_name(
	struct fplinux_name_operation *operation, const char *address,
	const char *name, uint64_t pump)
{
	struct observation *observation;
	const char *cached = NULL;
	bool have_cache;
	bool cache_live = false;
	bool same_pump;

	if (!operation || !valid_address(address) || !name || !name[0])
		return;
	observation = find_observation(operation, address);
	if (!observation)
		return;
	have_cache = fplinux_remote_name_cache_lookup(operation->cache, address,
						      &cached);
	if (have_cache)
		cache_live = fplinux_remote_name_cache_is_live(operation->cache,
							       address);
	if (observation->known && !strcmp(observation->name, name) &&
	    have_cache)
		return;
	same_pump = operation->resolved_valid &&
		    operation->resolved_pump == pump &&
		    !strcmp(operation->resolved_address, address) &&
		    strcmp(operation->result_name, name) != 0;
	/* Snapshots are not ordered observations of a name change. */
	snprintf(observation->address, sizeof(observation->address), "%s",
		 address);
	snprintf(observation->name, sizeof(observation->name), "%s", name);
	observation->known = true;
	/* A resolver result or a live Device1.Name change is newer than any
	 * inventory snapshot, including one parsed after an adapter reconnect.
	 * An inventory-only entry is itself a stale snapshot, so a new one
	 * replaces it and a peer renamed only in the inventory becomes visible. */
	if (same_pump || cache_live)
		return;
	fplinux_remote_name_cache_store(operation->cache, address, name);
}

void fplinux_name_operation_changed_name(
	struct fplinux_name_operation *operation, const char *address,
	const char *name)
{
	struct observation *observation;

	if (!operation || !valid_address(address) || !name || !name[0])
		return;
	observation = find_observation(operation, address);
	snprintf(observation->address, sizeof(observation->address), "%s",
		 address);
	snprintf(observation->name, sizeof(observation->name), "%s", name);
	observation->known = true;
	fplinux_remote_name_cache_store_live(operation->cache, address, name);
}

bool fplinux_name_operation_cache_lookup(
	const struct fplinux_name_operation *operation, const char *address,
	const char **name)
{
	return operation && fplinux_remote_name_cache_lookup(operation->cache,
							     address, name);
}

bool fplinux_name_operation_needs_poll(
	const struct fplinux_name_operation *operation)
{
	return operation && (operation->phase == OPERATION_ADAPTER_WAIT ||
			     operation->phase == OPERATION_RESOLVER_WAIT);
}

enum fplinux_name_action
fplinux_name_operation_step(struct fplinux_name_operation *operation,
			    const char *address, bool always_ask, uint64_t pump,
			    const char **name, const char **error_class,
			    const char **error_text)
{
	enum fplinux_name_adapter_state state;

	*name = NULL;
	*error_class = NULL;
	*error_text = NULL;
	if (!operation) {
		*error_class = "java/lang/OutOfMemoryError";
		*error_text = "Cannot allocate the remote name cache";
		return FPLINUX_NAME_ERROR;
	}
	if (!valid_address(address)) {
		*error_class = "java/io/IOException";
		*error_text = "Bluetooth address";
		return FPLINUX_NAME_ERROR;
	}

	if (operation->phase == OPERATION_CANCELED) {
		if (!strcmp(operation->address, address)) {
			reset_operation(operation);
			*error_class = "java/io/IOException";
			*error_text = "Remote name request was canceled";
			return FPLINUX_NAME_ERROR;
		}
		*error_class = "java/io/IOException";
		*error_text = "Another remote name request is in progress";
		return FPLINUX_NAME_ERROR;
	}

	if (operation->phase != OPERATION_IDLE &&
	    strcmp(operation->address, address)) {
		*error_class = "java/io/IOException";
		*error_text = "Another remote name request is in progress";
		return FPLINUX_NAME_ERROR;
	}

	if (operation->phase == OPERATION_IDLE) {
		if (!always_ask && fplinux_remote_name_cache_lookup(
					   operation->cache, address, name))
			return FPLINUX_NAME_RETURN;
		snprintf(operation->address, sizeof(operation->address), "%s",
			 address);
		operation->always_ask = always_ask;
		operation->done = false;
		operation->unsupported = false;
		operation->error = 0;
		operation->deadline_ms = 0;
		operation->phase = OPERATION_ADAPTER_WAIT;
	}

	/* A ready answer is returned before the adapter is checked, so an
	 * inquiry cleanup that reset the adapter cannot lose it. */
	if (operation->done)
		return finish_operation(operation, name, error_class,
					error_text);

	/* A cache fill during the cold adapter wait is still a false hit. */
	if (operation->phase == OPERATION_ADAPTER_WAIT &&
	    !operation->always_ask &&
	    fplinux_remote_name_cache_lookup(operation->cache,
					     operation->address, name)) {
		reset_operation(operation);
		return FPLINUX_NAME_RETURN;
	}

	if (operation->phase == OPERATION_ADAPTER_WAIT) {
		state = operation->ops->state(operation->context);
		if (state == FPLINUX_NAME_ADAPTER_AGAIN) {
			if (!operation->ops->wait(operation->context)) {
				reset_operation(operation);
				*error_class = "java/lang/OutOfMemoryError";
				*error_text =
					"Cannot wait for the Bluetooth adapter";
				return FPLINUX_NAME_ERROR;
			}
			return FPLINUX_NAME_WAIT;
		}
		if (state == FPLINUX_NAME_ADAPTER_UNAVAILABLE) {
			reset_operation(operation);
			*error_class = "java/io/IOException";
			*error_text = "Bluetooth is unavailable";
			return FPLINUX_NAME_ERROR;
		}
		if (state == FPLINUX_NAME_ADAPTER_FAILED) {
			reset_operation(operation);
			*error_class = "java/lang/OutOfMemoryError";
			*error_text = "Cannot wait for the Bluetooth adapter";
			return FPLINUX_NAME_ERROR;
		}

		if (!operation->always_ask) {
			const char *live = NULL;

			if (operation->ops->device_name(operation->context,
							operation->address,
							&live) &&
			    live && live[0]) {
				fplinux_name_operation_inventory_name(
					operation, operation->address, live,
					pump);
				if (fplinux_remote_name_cache_lookup(
					    operation->cache,
					    operation->address, name)) {
					reset_operation(operation);
					return FPLINUX_NAME_RETURN;
				}
			}
		}
		if (!operation->ops->powered(operation->context)) {
			reset_operation(operation);
			return FPLINUX_NAME_RADIO_OFF;
		}
		if (!operation->ops->request(operation->context,
					     operation->address,
					     REMOTE_NAME_TIMEOUT_MS)) {
			int error = operation->ops->error(operation->context);

			reset_operation(operation);
			if (error == EOPNOTSUPP)
				return FPLINUX_NAME_NULL;
			if (error == ENETDOWN)
				return FPLINUX_NAME_RADIO_OFF;
			*error_class = "java/io/IOException";
			if (error == ENODEV)
				*error_text = "Bluetooth is unavailable";
			else if (error == EBUSY)
				*error_text =
					"Another remote name request is in progress";
			else
				*error_text =
					"Cannot contact the remote device";
			return FPLINUX_NAME_ERROR;
		}
		operation->phase = OPERATION_RESOLVER_WAIT;
		operation->deadline_ms =
			operation->ops->now_ms(operation->context) +
			REMOTE_NAME_DEADLINE_MS;
		if (!operation->ops->wait(operation->context)) {
			operation->ops->cancel(operation->context);
			reset_operation(operation);
			*error_class = "java/lang/OutOfMemoryError";
			*error_text = "Cannot wait for the remote name";
			return FPLINUX_NAME_ERROR;
		}
		return FPLINUX_NAME_WAIT;
	}

	/* OPERATION_RESOLVER_WAIT, no ready answer. */
	if (operation->ops->pending(operation->context)) {
		if (operation->ops->now_ms(operation->context) >=
		    operation->deadline_ms) {
			operation->ops->cancel(operation->context);
			reset_operation(operation);
			*error_class = "java/io/IOException";
			*error_text = "Remote name request timed out";
			return FPLINUX_NAME_ERROR;
		}
		if (!operation->ops->wait(operation->context)) {
			operation->ops->cancel(operation->context);
			reset_operation(operation);
			*error_class = "java/lang/OutOfMemoryError";
			*error_text = "Cannot wait for the remote name";
			return FPLINUX_NAME_ERROR;
		}
		return FPLINUX_NAME_WAIT;
	}
	reset_operation(operation);
	*error_class = "java/io/IOException";
	*error_text = "Bluetooth is unavailable";
	return FPLINUX_NAME_ERROR;
}
