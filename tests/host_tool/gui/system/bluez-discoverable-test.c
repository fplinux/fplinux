/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Host D-Bus test for the shared BlueZ client additions.  The fake replaces
 * bluetoothd at the D-Bus boundary; no controller or radio is involved.
 */
#define _GNU_SOURCE
#include "fake-discoverable.h"
#include "fplinux-bluez-adapter.h"

#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define CHECK(condition, message)                                     \
	do {                                                          \
		if (!(condition)) {                                   \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, \
				__LINE__, message);                   \
			return 1;                                     \
		}                                                     \
	} while (0)

struct driver {
	struct fplinux_bluez_adapter *adapter;
	struct fake_discoverable *fake;
	unsigned int changes;
	unsigned int answers;
	bool applied;
};

static uint64_t now_ms(void)
{
	struct timespec now;

	assert(!clock_gettime(CLOCK_MONOTONIC, &now));
	return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static void changed(void *context)
{
	((struct driver *)context)->changes++;
}

static void finished(bool applied, void *context)
{
	struct driver *driver = context;

	driver->answers++;
	driver->applied = applied;
}

static void step(struct driver *driver, int timeout_ms)
{
	struct pollfd descriptor = {
		.fd = fplinux_bluez_adapter_fd(driver->adapter),
		.events = POLLIN,
	};

	fake_discoverable_pump(driver->fake);
	if (poll(&descriptor, 1, timeout_ms) > 0)
		fplinux_bluez_adapter_dispatch(driver->adapter);
	fake_discoverable_pump(driver->fake);
}

static void run_for(struct driver *driver, unsigned int duration_ms)
{
	uint64_t end = now_ms() + duration_ms;

	while (now_ms() < end)
		step(driver, 5);
}

static bool wait_ready(struct driver *driver)
{
	uint64_t end = now_ms() + 3000;

	while (now_ms() < end) {
		if (fplinux_bluez_adapter_present(driver->adapter) &&
		    fplinux_bluez_adapter_powered(driver->adapter) &&
		    fplinux_bluez_adapter_discoverable_mode(driver->adapter) >=
			    0)
			return true;
		step(driver, 5);
	}
	return false;
}

static bool wait_inventory(struct driver *driver)
{
	uint64_t end = now_ms() + 3000;

	while (now_ms() < end) {
		if (fplinux_bluez_adapter_inventory_loaded(driver->adapter))
			return true;
		step(driver, 5);
	}
	return false;
}

static bool wait_mode(struct driver *driver, int expected)
{
	uint64_t end = now_ms() + 3000;

	while (now_ms() < end) {
		if (fplinux_bluez_adapter_discoverable_mode(driver->adapter) ==
		    expected)
			return true;
		step(driver, 5);
	}
	return false;
}

static bool wait_answer_after(struct driver *driver, unsigned int before,
			      bool expected, unsigned int timeout_ms)
{
	uint64_t end = now_ms() + timeout_ms;

	while (driver->answers == before && now_ms() < end)
		step(driver, 5);
	return driver->answers > before && driver->applied == expected;
}

int main(void)
{
	struct fake_discoverable *fake;
	struct fplinux_bluez_adapter *adapter;
	struct driver driver;
	unsigned int before;
	unsigned int om_before;
	unsigned int connectable_before;

	fake = fake_discoverable_start();
	CHECK(fake != NULL, "fake bus");
	/* Cold start: the bus is alive but no adapter is exported yet. */
	fake_discoverable_remove_adapter(fake, false);
	adapter = fplinux_bluez_adapter_open(
		&(const struct fplinux_bluez_adapter_listener){
			.changed = changed,
			.finished = finished,
			.context = &driver,
		});
	CHECK(adapter != NULL, "adapter allocation");
	memset(&driver, 0, sizeof(driver));
	driver.adapter = adapter;
	driver.fake = fake;
	fplinux_bluez_adapter_connect(adapter);
	CHECK(wait_inventory(&driver), "cold empty inventory loaded");
	CHECK(!fplinux_bluez_adapter_present(adapter),
	      "cold start has no adapter");
	fake_discoverable_add_adapter(fake);
	CHECK(wait_ready(&driver), "adapter appears after InterfacesAdded");
	CHECK(fplinux_bluez_adapter_discoverable_mode(adapter) ==
		      FPLINUX_BLUEZ_DISCOVERABLE_GENERAL,
	      "initial general mode");
	CHECK(fplinux_bluez_adapter_pairable(adapter), "initial pairable");
	CHECK(fake_discoverable_object_manager_calls(fake) > 0,
	      "initial inventory came from GetManagedObjects");
	om_before = fake_discoverable_object_manager_calls(fake);

	/* Limited request, then readback of the private Mode property. */
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_LIMITED, 60, 2000),
	      "limited request queued");
	CHECK(wait_answer_after(&driver, before, true, 3000), "limited answer");
	CHECK(fplinux_bluez_adapter_finished_discoverable(adapter),
	      "SetMode completion is identified");
	CHECK(fake_discoverable_last_mode(fake) ==
			      FPLINUX_BLUEZ_DISCOVERABLE_LIMITED &&
		      fake_discoverable_last_timeout(fake) == 60,
	      "limited request fields");
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_LIMITED),
	      "limited readback");
	CHECK(fake_discoverable_mode_gets(fake) > 0,
	      "readback used a direct Mode property Get");
	CHECK(fake_discoverable_object_manager_calls(fake) == om_before,
	      "readback did not use a GetManagedObjects snapshot");
	CHECK(fplinux_bluez_adapter_pairable(adapter),
	      "limited keeps pairable");
	CHECK(fake_discoverable_pairable(fake), "peer pairable untouched");
	CHECK(fake_discoverable_property_sets(fake) == 0,
	      "no standard property sets");

	/* A newer Settings choice must be visible without a restore. */
	fake_discoverable_set_external(fake, false);
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_OFF),
	      "external off followed");
	run_for(&driver, 100);
	CHECK(fake_discoverable_set_mode_calls(fake) == 1,
	      "external off sends no restore");
	fake_discoverable_set_external(fake, true);
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL),
	      "external general followed");

	/* The BlueZ policy restores the previous mode at the limited deadline. */
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_LIMITED, 60, 2000),
	      "second limited request");
	CHECK(wait_answer_after(&driver, before, true, 3000),
	      "second limited answer");
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_LIMITED),
	      "second limited readback");
	fake_discoverable_expire(fake, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL);
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL),
	      "limited restore followed");
	CHECK(fake_discoverable_property_sets(fake) == 0,
	      "restore did not use standard properties");

	/* General and off preserve page scan and Pairable. */
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL, 0, 2000),
	      "general request");
	CHECK(wait_answer_after(&driver, before, true, 3000), "general answer");
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL),
	      "general readback");
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_OFF, 0, 2000),
	      "off request");
	CHECK(wait_answer_after(&driver, before, true, 3000), "off answer");
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_OFF),
	      "off readback");
	CHECK(fake_discoverable_connectable(fake),
	      "off keeps peer connectable");
	CHECK(fake_discoverable_pairable(fake), "off keeps peer pairable");
	CHECK(fake_discoverable_pairable_sets(fake) == 0,
	      "client never set Pairable");
	CHECK(fake_discoverable_connectable_sets(fake) == 0,
	      "client never set Connectable");

	/* A LIAC window reports the configured Settings mode, and an inquiry
	 * does not convert or clear the limited window. */
	fake_discoverable_set_external(fake, true);
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL),
	      "general before configured-mode check");
	fake_discoverable_set_configured_mode(fake,
					      FPLINUX_BLUEZ_DISCOVERABLE_OFF);
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_LIMITED, 60, 2000),
	      "configured limited request");
	CHECK(wait_answer_after(&driver, before, true, 3000),
	      "configured limited answer");
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_LIMITED),
	      "configured limited readback");
	CHECK(fplinux_bluez_adapter_visibility(adapter) == FPLINUX_BLUEZ_HIDDEN,
	      "LIAC reports the configured hidden mode");
	{
		unsigned int mode_calls_before =
			fake_discoverable_set_mode_calls(fake);

		before = driver.answers;
		CHECK(fplinux_bluez_adapter_set_discovery(adapter, true, 2000),
		      "inquiry starts during LIAC");
		CHECK(wait_answer_after(&driver, before, true, 3000),
		      "inquiry start answer");
		CHECK(!fplinux_bluez_adapter_finished_discoverable(adapter),
		      "inquiry completion is not a SetMode completion");
		run_for(&driver, 50);
		CHECK(fplinux_bluez_adapter_discoverable_mode(adapter) ==
			      FPLINUX_BLUEZ_DISCOVERABLE_LIMITED,
		      "inquiry does not change LIAC");
		CHECK(fake_discoverable_set_mode_calls(fake) ==
			      mode_calls_before,
		      "inquiry sends no private SetMode");
	}
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discovery(adapter, false, 2000),
	      "inquiry stops");
	CHECK(wait_answer_after(&driver, before, true, 3000),
	      "inquiry stop answer");
	fake_discoverable_expire(fake, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL);
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL),
	      "configured limited restore");
	run_for(&driver, 50);
	CHECK(fplinux_bluez_adapter_visibility(adapter) ==
		      FPLINUX_BLUEZ_VISIBLE_TIMED,
	      "restore follows the configured timeout");

	/* Removing the private interface during a mutation releases the slot
	 * immediately, and a later InterfacesAdded is not rejected with EBUSY. */
	fake_discoverable_set_answer(fake, true, true);
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_OFF, 0, 2000),
	      "mutation held across interface removal");
	fake_discoverable_remove_adapter(fake, true);
	CHECK(wait_answer_after(&driver, before, false, 3000),
	      "interface removal ends the mutation");
	CHECK(fplinux_bluez_adapter_error(adapter) == ENODEV,
	      "removal reports ENODEV");
	CHECK(!fplinux_bluez_adapter_pending(adapter),
	      "mutation slot released after removal");
	fake_discoverable_release_silent(fake, false);
	fake_discoverable_add_adapter(fake);
	CHECK(wait_ready(&driver), "adapter available after re-add");
	fake_discoverable_set_answer(fake, true, false);
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL, 0, 2000),
	      "new mutation after re-add is accepted");
	CHECK(fplinux_bluez_adapter_error(adapter) == 0,
	      "re-add did not leave EBUSY");
	CHECK(wait_answer_after(&driver, before, true, 3000),
	      "new mutation completes");

	/* The visibility path reads Connectable first and does not resend a
	 * redundant Set Connectable(1). */
	fake_discoverable_set_external(fake, true);
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL),
	      "general before visibility");
	fake_discoverable_set_connectable(fake, false);
	connectable_before = fake_discoverable_connectable_sets(fake);
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_visibility(
		      adapter, FPLINUX_BLUEZ_VISIBLE_ALWAYS, 3000),
	      "show visibility queued");
	CHECK(wait_answer_after(&driver, before, true, 5000),
	      "show visibility answer");
	CHECK(fake_discoverable_connectable_sets(fake) ==
		      connectable_before + 1,
	      "one Connectable Set when it was off");
	CHECK(fplinux_bluez_adapter_connectable(adapter),
	      "connectable after show");
	connectable_before = fake_discoverable_connectable_sets(fake);
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_visibility(
		      adapter, FPLINUX_BLUEZ_VISIBLE_ALWAYS, 3000),
	      "second show visibility queued");
	CHECK(wait_answer_after(&driver, before, true, 5000),
	      "second show visibility answer");
	CHECK(fake_discoverable_connectable_sets(fake) == connectable_before,
	      "no redundant Connectable Set");

	/* Repeated visibility churn leaves no pending slot. */
	for (unsigned int i = 0; i < 4; ++i) {
		before = driver.answers;
		CHECK(fplinux_bluez_adapter_set_visibility(
			      adapter, FPLINUX_BLUEZ_VISIBLE_ALWAYS, 3000),
		      "churn show queued");
		CHECK(wait_answer_after(&driver, before, true, 5000),
		      "churn show answer");
		before = driver.answers;
		CHECK(fplinux_bluez_adapter_set_visibility(
			      adapter, FPLINUX_BLUEZ_HIDDEN, 3000),
		      "churn hide queued");
		CHECK(wait_answer_after(&driver, before, true, 5000),
		      "churn hide answer");
	}
	CHECK(!fplinux_bluez_adapter_pending(adapter),
	      "churn leaves no pending mutation");
	CHECK(fplinux_bluez_adapter_visibility(adapter) == FPLINUX_BLUEZ_HIDDEN,
	      "churn ends hidden");

	/* BCC-style refusal is false, not a state exception. */
	fake_discoverable_set_answer(fake, false, false);
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_LIMITED, 60, 2000),
	      "denied request queued");
	CHECK(wait_answer_after(&driver, before, false, 3000), "denied answer");
	CHECK(fplinux_bluez_adapter_error(adapter) == 0,
	      "denial has no transport error");
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_OFF),
	      "denial leaves mode");
	fake_discoverable_set_answer(fake, true, false);

	/* A BlueZ busy/not-ready completion is distinguished at the client
	 * boundary, not collapsed into a generic failure or a boolean false. */
	fake_discoverable_set_answer_error(fake, "org.bluez.Error.InProgress");
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL, 0, 1000),
	      "busy reply request queued");
	CHECK(wait_answer_after(&driver, before, false, 3000),
	      "busy reply answer");
	CHECK(fplinux_bluez_adapter_error(adapter) == EBUSY,
	      "InProgress maps to EBUSY");
	fake_discoverable_set_answer_error(fake, "org.bluez.Error.NotReady");
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL, 0, 1000),
	      "not-ready reply request queued");
	CHECK(wait_answer_after(&driver, before, false, 3000),
	      "not-ready reply answer");
	CHECK(fplinux_bluez_adapter_error(adapter) == ENETDOWN,
	      "NotReady maps to ENETDOWN");
	fake_discoverable_set_answer_error(fake, NULL);
	fake_discoverable_set_answer(fake, true, false);

	/* A BlueZ error is reported as a failed mutation. */
	fake_discoverable_set_answer(fake, true, true);
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL, 0, 1000),
	      "error request queued");
	fake_discoverable_release_silent(fake, false);
	CHECK(wait_answer_after(&driver, before, false, 3000), "error answer");
	CHECK(fplinux_bluez_adapter_error(adapter) != 0, "error recorded");

	/* An unanswered request times out and releases the mutation slot. */
	fake_discoverable_set_answer(fake, true, true);
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL, 0, 200),
	      "timeout request queued");
	CHECK(wait_answer_after(&driver, before, false, 3000),
	      "timeout answer");
	CHECK(fplinux_bluez_adapter_error(adapter) != 0,
	      "timeout leaves an error");
	fake_discoverable_release_silent(fake, false);

	/* A second mutation is rejected while the first is still pending. */
	fake_discoverable_set_answer(fake, true, true);
	before = driver.answers;
	CHECK(fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL, 0, 1000),
	      "busy first request");
	CHECK(!fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_OFF, 0, 1000),
	      "second mutation rejected");
	CHECK(fplinux_bluez_adapter_error(adapter) == EBUSY, "busy error");
	fake_discoverable_release_silent(fake, false);
	CHECK(wait_answer_after(&driver, before, false, 3000),
	      "busy first ends");
	fake_discoverable_set_answer(fake, true, false);

	/* Radio off is a state error before any request is sent. */
	fake_discoverable_set_powered(fake, false);
	run_for(&driver, 100);
	CHECK(!fplinux_bluez_adapter_set_discoverable_mode(
		      adapter, FPLINUX_BLUEZ_DISCOVERABLE_OFF, 0, 1000),
	      "radio-off request rejected");
	CHECK(fplinux_bluez_adapter_error(adapter) == ENETDOWN,
	      "radio-off error");

	fplinux_bluez_adapter_close(adapter);
	fake_discoverable_stop(fake);
	printf("DISCOVERABLE-CLIENT PASS\n");
	return 0;
}
