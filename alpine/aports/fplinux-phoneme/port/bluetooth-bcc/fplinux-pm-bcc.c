/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-pm-bcc.h"

#include <errno.h>

#include <string.h>

struct bcc_slot {
	int state;
	int id;
	int transport;
	int channel;
	char peer[FPLINUX_PM_BCC_PEER_BYTES];
	char local[FPLINUX_PM_BCC_PEER_BYTES];
	char uuid[FPLINUX_PM_BCC_UUID_BYTES];
	char name[FPLINUX_PM_BCC_NAME_BYTES];
};

static struct {
	fplinux_pm_bcc_present_fn present;
	void *present_context;
	fplinux_pm_bcc_dismiss_fn dismiss;
	void *dismiss_context;
	fplinux_pm_bcc_wake_fn wake;
	void *wake_context;
	int presented; /* slot index, or -1 */
	int cancelled_later[FPLINUX_PM_BCC_SLOTS];
	struct bcc_slot slots[FPLINUX_PM_BCC_SLOTS];
} bcc = { .presented = -1 };

static bool take_cancelled_later(int id)
{
	for (size_t i = 0; i < FPLINUX_PM_BCC_SLOTS; ++i) {
		if (bcc.cancelled_later[i] == id) {
			bcc.cancelled_later[i] = 0;
			return true;
		}
	}
	return false;
}

static void remember_cancelled_later(int id)
{
	for (size_t i = 0; i < FPLINUX_PM_BCC_SLOTS; ++i) {
		if (bcc.cancelled_later[i] == id)
			return;
		if (bcc.cancelled_later[i] == 0) {
			bcc.cancelled_later[i] = id;
			return;
		}
	}
}

static bool copy_text(char *out, size_t capacity, const char *text)
{
	size_t length;

	if (!out || !capacity)
		return false;
	if (!text) {
		out[0] = '\0';
		return true;
	}
	length = strlen(text);
	if (length >= capacity)
		return false;
	memcpy(out, text, length + 1);
	return true;
}

static struct bcc_slot *find_id(int id)
{
	for (size_t i = 0; i < FPLINUX_PM_BCC_SLOTS; ++i) {
		if (bcc.slots[i].state != FPLINUX_PM_BCC_FREE &&
		    bcc.slots[i].id == id)
			return &bcc.slots[i];
	}
	return NULL;
}

static int slot_index(const struct bcc_slot *slot)
{
	if (!slot)
		return -1;
	return (int)(slot - bcc.slots);
}

static bool waiting_exists(void)
{
	for (size_t i = 0; i < FPLINUX_PM_BCC_SLOTS; ++i) {
		if (bcc.slots[i].state == FPLINUX_PM_BCC_WAITING)
			return true;
	}
	return false;
}

static bool final_exists(void)
{
	for (size_t i = 0; i < FPLINUX_PM_BCC_SLOTS; ++i) {
		int state = bcc.slots[i].state;

		if (state == FPLINUX_PM_BCC_ALLOW ||
		    state == FPLINUX_PM_BCC_DENY ||
		    state == FPLINUX_PM_BCC_CANCELLED ||
		    state == FPLINUX_PM_BCC_UNAVAILABLE)
			return true;
	}
	return false;
}

void fplinux_pm_bcc_reset(void)
{
	for (size_t i = 0; i < FPLINUX_PM_BCC_SLOTS; ++i) {
		bcc.slots[i] = (struct bcc_slot){ 0 };
		bcc.cancelled_later[i] = 0;
	}
	bcc.presented = -1;
}

void fplinux_pm_bcc_set_present(fplinux_pm_bcc_present_fn present,
				void *context)
{
	bcc.present = present;
	bcc.present_context = context;
	if (present)
		fplinux_pm_bcc_present_next();
}

void fplinux_pm_bcc_set_dismiss(fplinux_pm_bcc_dismiss_fn dismiss,
				void *context)
{
	bcc.dismiss = dismiss;
	bcc.dismiss_context = context;
}

void fplinux_pm_bcc_set_wake(fplinux_pm_bcc_wake_fn wake, void *context)
{
	bcc.wake = wake;
	bcc.wake_context = context;
}

static void wake(void)
{
	if (bcc.wake)
		bcc.wake(bcc.wake_context);
}

int fplinux_pm_bcc_begin(int id, int transport, int channel,
			 const char *peer_address, const char *local_address,
			 const char *service_uuid, const char *service_name)
{
	struct bcc_slot *slot = NULL;

	if (id <= 0)
		return 0;
	for (size_t i = 0; i < FPLINUX_PM_BCC_SLOTS; ++i) {
		if (bcc.slots[i].state == FPLINUX_PM_BCC_FREE) {
			slot = &bcc.slots[i];
			break;
		}
	}
	if (!slot)
		return 0;
	if (!copy_text(slot->peer, sizeof(slot->peer), peer_address) ||
	    !copy_text(slot->local, sizeof(slot->local), local_address) ||
	    !copy_text(slot->uuid, sizeof(slot->uuid), service_uuid) ||
	    !copy_text(slot->name, sizeof(slot->name), service_name)) {
		slot->state = FPLINUX_PM_BCC_FREE;
		return 0;
	}
	slot->id = id;
	slot->transport = transport;
	slot->channel = channel;
	slot->state = take_cancelled_later(id) ? FPLINUX_PM_BCC_CANCELLED :
						 FPLINUX_PM_BCC_WAITING;
	if (slot->state == FPLINUX_PM_BCC_WAITING)
		fplinux_pm_bcc_present_next();
	return id;
}

int fplinux_pm_bcc_state(int id)
{
	struct bcc_slot *slot = find_id(id);

	return slot ? slot->state : FPLINUX_PM_BCC_FREE;
}

int fplinux_pm_bcc_take(int id)
{
	struct bcc_slot *slot = find_id(id);
	int state;

	if (!slot)
		return FPLINUX_PM_BCC_UNAVAILABLE;
	state = slot->state;
	if (state == FPLINUX_PM_BCC_WAITING)
		return FPLINUX_PM_BCC_WAITING;
	if (slot_index(slot) == bcc.presented)
		bcc.presented = -1;
	slot->state = FPLINUX_PM_BCC_FREE;
	return state;
}

bool fplinux_pm_bcc_resolve(int id, bool allow)
{
	struct bcc_slot *slot = find_id(id);

	if (!slot || slot->state != FPLINUX_PM_BCC_WAITING ||
	    slot_index(slot) != bcc.presented)
		return false;
	slot->state = allow ? FPLINUX_PM_BCC_ALLOW : FPLINUX_PM_BCC_DENY;
	bcc.presented = -1;
	wake();
	return true;
}

bool fplinux_pm_bcc_cancel(int id)
{
	struct bcc_slot *slot = find_id(id);
	bool was_presented;

	if (!slot)
		return false;
	was_presented = slot_index(slot) == bcc.presented;
	if (slot->state == FPLINUX_PM_BCC_WAITING) {
		if (was_presented)
			bcc.presented = -1;
		slot->state = FPLINUX_PM_BCC_CANCELLED;
		if (was_presented && bcc.dismiss)
			bcc.dismiss(bcc.dismiss_context, id);
		fplinux_pm_bcc_present_next();
		wake();
		return true;
	}
	/* Resolved but not yet taken: close/VM exit must not hand it out. */
	if (slot->state == FPLINUX_PM_BCC_ALLOW ||
	    slot->state == FPLINUX_PM_BCC_DENY) {
		if (was_presented)
			bcc.presented = -1;
		slot->state = FPLINUX_PM_BCC_CANCELLED;
	}
	return true;
}

void fplinux_pm_bcc_cancel_later(int id)
{
	if (id > 0)
		remember_cancelled_later(id);
}

void fplinux_pm_bcc_cancel_all(void)
{
	int presented_id = 0;

	if (bcc.presented >= 0)
		presented_id = bcc.slots[bcc.presented].id;
	for (size_t i = 0; i < FPLINUX_PM_BCC_SLOTS; ++i) {
		int state = bcc.slots[i].state;

		if (state == FPLINUX_PM_BCC_WAITING ||
		    state == FPLINUX_PM_BCC_ALLOW ||
		    state == FPLINUX_PM_BCC_DENY)
			bcc.slots[i].state = FPLINUX_PM_BCC_CANCELLED;
	}
	bcc.presented = -1;
	if (presented_id && bcc.dismiss)
		bcc.dismiss(bcc.dismiss_context, presented_id);
	wake();
}

bool fplinux_pm_bcc_present_next(void)
{
	if (bcc.presented >= 0)
		return false;
	if (!bcc.present) {
		bool changed = false;

		for (size_t i = 0; i < FPLINUX_PM_BCC_SLOTS; ++i) {
			if (bcc.slots[i].state == FPLINUX_PM_BCC_WAITING) {
				bcc.slots[i].state = FPLINUX_PM_BCC_UNAVAILABLE;
				changed = true;
			}
		}
		if (changed)
			wake();
		return false;
	}
	for (size_t i = 0; i < FPLINUX_PM_BCC_SLOTS; ++i) {
		struct bcc_slot *slot = &bcc.slots[i];
		struct fplinux_pm_bcc_request request;
		bool shown;

		if (slot->state != FPLINUX_PM_BCC_WAITING)
			continue;
		request = (struct fplinux_pm_bcc_request){
			.id = slot->id,
			.transport = slot->transport,
			.channel = slot->channel,
			.peer_address = slot->peer,
			.local_address = slot->local,
			.service_uuid = slot->uuid,
			.service_name = slot->name,
		};
		bcc.presented = (int)i;
		errno = 0;
		shown = bcc.present(bcc.present_context, &request);
		if (shown)
			return true;
		if (bcc.presented == (int)i)
			bcc.presented = -1;
		if (errno == EAGAIN && slot->state == FPLINUX_PM_BCC_WAITING)
			return false;
		if (slot->state == FPLINUX_PM_BCC_WAITING) {
			slot->state = FPLINUX_PM_BCC_UNAVAILABLE;
			wake();
		}
	}
	return false;
}

bool fplinux_pm_bcc_has_waiting(void)
{
	return waiting_exists();
}

bool fplinux_pm_bcc_has_final(void)
{
	return final_exists();
}
