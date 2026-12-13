/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Behavioral test for a repeated timed visibility selection through the real
 * shared client and a private org.bluez peer.  clock_gettime is wrapped so a
 * real 120-second window can expire without shortening its timeout.
 */
#define _GNU_SOURCE
#include "fake-discoverable.h"
#include "fplinux-bluez-adapter.h"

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

static uint64_t fake_now_ms;

int __real_clock_gettime(clockid_t clock_id, struct timespec *time);
int __wrap_clock_gettime(clockid_t clock_id, struct timespec *time)
{
	if (clock_id != CLOCK_MONOTONIC)
		return __real_clock_gettime(clock_id, time);
	time->tv_sec = (time_t)(fake_now_ms / 1000u);
	time->tv_nsec = (long)(fake_now_ms % 1000u) * 1000000L;
	return 0;
}

struct driver {
	struct fplinux_bluez_adapter *adapter;
	struct fake_discoverable *fake;
	unsigned int answers;
	unsigned int changes;
	bool applied;
};

static uint64_t now_ms(void)
{
	return fake_now_ms;
}

static void finished(bool applied, void *context)
{
	struct driver *driver = context;

	driver->answers++;
	driver->applied = applied;
}

static void changed(void *context)
{
	struct driver *driver = context;

	driver->changes++;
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
	fake_now_ms++;
}

static bool wait_ready(struct driver *driver)
{
	for (unsigned int i = 0; i < 1500; ++i) {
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
	for (unsigned int i = 0; i < 1500; ++i) {
		if (fplinux_bluez_adapter_inventory_loaded(driver->adapter))
			return true;
		step(driver, 5);
	}
	return false;
}

static bool wait_mode(struct driver *driver, int expected)
{
	for (unsigned int i = 0; i < 1500; ++i) {
		if (fplinux_bluez_adapter_discoverable_mode(driver->adapter) ==
		    expected)
			return true;
		step(driver, 5);
	}
	return false;
}

static bool wait_deadline_after(struct driver *driver, uint64_t threshold)
{
	for (unsigned int i = 0; i < 600; ++i) {
		if (fplinux_bluez_adapter_visibility_deadline(driver->adapter) >
		    threshold)
			return true;
		step(driver, 5);
	}
	return false;
}

static bool wait_change_after(struct driver *driver, unsigned int before)
{
	for (unsigned int i = 0; i < 600; ++i) {
		if (driver->changes != before)
			return true;
		step(driver, 5);
	}
	return false;
}

static bool wait_pairable(struct driver *driver, bool expected)
{
	for (unsigned int i = 0; i < 600; ++i) {
		if (fplinux_bluez_adapter_pairable(driver->adapter) == expected)
			return true;
		step(driver, 5);
	}
	return false;
}

static bool wait_connectable(struct driver *driver, bool expected)
{
	for (unsigned int i = 0; i < 600; ++i) {
		if (fplinux_bluez_adapter_connectable(driver->adapter) ==
		    expected)
			return true;
		step(driver, 5);
	}
	return false;
}

static bool wait_answer_after(struct driver *driver, unsigned int before,
			      bool expected, unsigned int timeout_ms)
{
	(void)timeout_ms;
	for (unsigned int i = 0; i < 2000; ++i) {
		if (driver->answers > before)
			break;
		step(driver, 5);
	}
	return driver->answers > before && driver->applied == expected;
}

static void set_liac(struct driver *driver)
{
	fake_discoverable_set_configured_mode(
		driver->fake, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL);
	fake_discoverable_expire(driver->fake,
				 FPLINUX_BLUEZ_DISCOVERABLE_LIMITED);
}

static void make_known_window(struct driver *driver)
{
	fake_discoverable_set_external(driver->fake, false);
	(void)wait_mode(driver, FPLINUX_BLUEZ_DISCOVERABLE_OFF);
	fake_discoverable_set_external(driver->fake, true);
	(void)wait_mode(driver, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL);
}

static int expect_send(struct driver *driver, const char *message)
{
	unsigned int sets = fake_discoverable_property_sets(driver->fake);
	unsigned int pairing =
		fake_discoverable_pairable_timeout_sets(driver->fake);
	unsigned int before = driver->answers;

	if (!fplinux_bluez_adapter_set_visibility(
		    driver->adapter, FPLINUX_BLUEZ_VISIBLE_TIMED, 3000)) {
		fprintf(stderr, "FAIL %s: %s\n", message, "not queued");
		return 1;
	}
	if (!wait_answer_after(driver, before, true, 3000)) {
		fprintf(stderr, "FAIL %s: %s\n", message, "no answer");
		return 1;
	}
	if (fake_discoverable_property_sets(driver->fake) <= sets) {
		fprintf(stderr, "FAIL %s: %s\n", message, "no property write");
		return 1;
	}
	if (fake_discoverable_pairable_timeout_sets(driver->fake) <= pairing) {
		fprintf(stderr, "FAIL %s: %s\n", message,
			"pairing not renewed");
		return 1;
	}
	return 0;
}

static int expect_noop(struct driver *driver, const char *message)
{
	unsigned int sets = fake_discoverable_property_sets(driver->fake);
	unsigned int pairing =
		fake_discoverable_pairable_timeout_sets(driver->fake);
	uint64_t deadline =
		fplinux_bluez_adapter_visibility_deadline(driver->adapter);
	unsigned int before = driver->answers;

	if (!fplinux_bluez_adapter_set_visibility(
		    driver->adapter, FPLINUX_BLUEZ_VISIBLE_TIMED, 3000)) {
		fprintf(stderr, "FAIL %s: %s\n", message, "not queued");
		return 1;
	}
	if (!wait_answer_after(driver, before, true, 3000)) {
		fprintf(stderr, "FAIL %s: %s\n", message, "no answer");
		return 1;
	}
	if (fake_discoverable_property_sets(driver->fake) != sets) {
		fprintf(stderr, "FAIL %s: %s\n", message,
			"unexpected property write");
		return 1;
	}
	if (fake_discoverable_pairable_timeout_sets(driver->fake) != pairing) {
		fprintf(stderr, "FAIL %s: %s\n", message,
			"pairing was renewed");
		return 1;
	}
	if (deadline !=
	    fplinux_bluez_adapter_visibility_deadline(driver->adapter)) {
		fprintf(stderr, "FAIL %s: %s\n", message, "countdown changed");
		return 1;
	}
	return 0;
}

int main(void)
{
	struct fake_discoverable *fake;
	struct fplinux_bluez_adapter *adapter;
	struct driver driver;

	fake = fake_discoverable_start();
	CHECK(fake != NULL, "fake bus");
	fake_discoverable_remove_adapter(fake, false);
	fake_discoverable_set_timeout(fake, 120);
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
	CHECK(wait_inventory(&driver), "cold inventory loaded");
	fake_discoverable_add_adapter(fake);
	CHECK(wait_ready(&driver), "adapter ready");
	CHECK(fplinux_bluez_adapter_visibility(adapter) ==
		      FPLINUX_BLUEZ_VISIBLE_TIMED,
	      "initial timed visibility");

	/* A first inventory with no observed start is not proof of the
	 * active Settings window. */
	CHECK(expect_send(&driver, "undefined foreign window") == 0,
	      "undefined foreign window");

	/* Create a known, real 120-second Settings window. */
	make_known_window(&driver);
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL),
	      "known general window");
	CHECK(fplinux_bluez_adapter_visibility_deadline(adapter) > now_ms(),
	      "known countdown");

	CHECK(expect_noop(&driver, "active same 120s window") == 0,
	      "active same 120s window");

	/* Expire the real 120-second window without shortening its timeout. */
	CHECK(fake_discoverable_timeout(fake) == 120,
	      "expiry test keeps the real 120s timeout");
	fake_now_ms += 121000;
	CHECK(expect_send(&driver, "expired 120s window") == 0,
	      "expired 120s window");
	CHECK(fake_discoverable_timeout(fake) == 120,
	      "expiry test still used the real 120s timeout");
	make_known_window(&driver);
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL),
	      "general after expiry");

	/* A different configured timeout is not the Settings 120s window. */
	{
		uint64_t threshold = now_ms() + 150000;

		fake_discoverable_set_timeout(fake, 180);
		CHECK(wait_deadline_after(&driver, threshold),
		      "180s notification observed");
	}
	CHECK(fplinux_bluez_adapter_visibility(adapter) ==
		      FPLINUX_BLUEZ_VISIBLE_TIMED,
	      "180s timed visibility");
	CHECK(expect_send(&driver, "180s window") == 0, "180s window");
	CHECK(fake_discoverable_timeout(fake) == 120,
	      "180s selection sets the Settings 120s timeout");

	/* Pairable is part of the same Settings contract. */
	fake_discoverable_set_pairable(fake, false);
	CHECK(wait_pairable(&driver, false), "pairable false observed");
	CHECK(expect_send(&driver, "pairable false") == 0, "pairable false");

	/* The pairing timeout is part of the same Settings contract too. */
	{
		unsigned int before = driver.changes;

		fake_discoverable_set_pairable_timeout(fake, 0);
		fake_discoverable_set_pairable(fake, true);
		CHECK(wait_change_after(&driver, before),
		      "pairable timeout observed");
	}
	CHECK(expect_send(&driver, "pairable timeout 0") == 0,
	      "pairable timeout 0");

	/* A missing page scan is also outside the Settings window. */
	fake_discoverable_set_connectable(fake, false);
	CHECK(wait_connectable(&driver, false), "connectable false observed");
	CHECK(expect_send(&driver, "connectable false") == 0,
	      "connectable false");

	/* An explicit Settings choice must displace an active LIAC. */
	fake_discoverable_set_timeout(fake, 120);
	fake_discoverable_set_pairable(fake, true);
	fake_discoverable_set_pairable_timeout(fake, 120);
	make_known_window(&driver);
	set_liac(&driver);
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_LIMITED),
	      "LIAC visible");
	CHECK(fplinux_bluez_adapter_visibility(adapter) ==
		      FPLINUX_BLUEZ_VISIBLE_TIMED,
	      "LIAC reports configured timed");
	CHECK(expect_send(&driver, "explicit Settings over LIAC") == 0,
	      "explicit Settings displaces LIAC");
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_GENERAL),
	      "Settings displaced LIAC");

	/* The pending restore boundary: expired countdown with Mode still
	 * LIMITED is a real user command, not a no-op. */
	make_known_window(&driver);
	set_liac(&driver);
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_LIMITED),
	      "pending restore visible");
	fake_now_ms += 121000;
	CHECK(expect_send(&driver, "expired pending restore") == 0,
	      "expired pending restore is a new selection");

	/* Hidden is never absorbed and still cancels LIAC. */
	make_known_window(&driver);
	fake_discoverable_set_pairable(fake, true);
	set_liac(&driver);
	CHECK(wait_mode(&driver, FPLINUX_BLUEZ_DISCOVERABLE_LIMITED),
	      "hidden LIAC visible");
	{
		unsigned int before = driver.answers;

		CHECK(fplinux_bluez_adapter_set_visibility(
			      adapter, FPLINUX_BLUEZ_HIDDEN, 3000),
		      "hidden during LIAC queued");
		CHECK(wait_answer_after(&driver, before, true, 5000),
		      "hidden during LIAC answer");
	}
	CHECK(!fake_discoverable_discoverable(fake),
	      "hidden clears visibility during LIAC");
	CHECK(!fake_discoverable_pairable(fake),
	      "hidden closes pairing during LIAC");

	fplinux_bluez_adapter_close(adapter);
	fake_discoverable_stop(fake);
	printf("VISIBILITY-REPEAT PASS\n");
	return 0;
}
