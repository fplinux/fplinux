/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "bluez-fake.h"
#include "session-bluetooth-power.h"

#define HCI0 "/org/bluez/hci0"
#define HELPER_STARTED "helper-started"
#define HELPER_RESULT "helper-result"

struct driver {
	struct fplinux_session_bluetooth_power *power;
	struct bluez_fake *fake;
	uint64_t now_ms;
};

static struct fplinux_ui_bluetooth_power_status
state(const struct driver *driver)
{
	return fplinux_session_bluetooth_power_state(driver->power);
}

static void step(struct driver *driver)
{
	struct pollfd descriptor = {
		.fd = fplinux_session_bluetooth_power_fd(driver->power),
		.events = POLLIN,
	};

	bluez_fake_pump(driver->fake);
	if (poll(&descriptor, 1, 5) > 0)
		fplinux_session_bluetooth_power_dispatch(driver->power);
	driver->now_ms += 10;
	fplinux_session_bluetooth_power_advance(driver->power, driver->now_ms);
}

static void expect_state(struct driver *driver, bool available, bool powered,
			 enum fplinux_ui_bluetooth_power_phase phase, int error)
{
	for (int i = 0; i < 400; ++i) {
		struct fplinux_ui_bluetooth_power_status status = state(driver);

		if (status.available == available &&
		    status.powered == powered && status.phase == phase &&
		    status.error == error)
			return;
		step(driver);
	}
	struct fplinux_ui_bluetooth_power_status status = state(driver);

	fprintf(stderr,
		"Bluetooth state: available=%d powered=%d phase=%d error=%d\n",
		status.available, status.powered, status.phase, status.error);
	assert(false);
}

static void request(struct driver *driver, bool on,
		    enum fplinux_ui_bluetooth_power_phase phase)
{
	assert(!fplinux_session_bluetooth_power_request(driver->power, on,
							driver->now_ms));
	assert(state(driver).phase == phase);
	assert(state(driver).requested == on);
}

static int enable_helper(void)
{
	FILE *started = fopen(HELPER_STARTED, "w");
	assert(started);
	assert(!fclose(started));
	FILE *result = fopen(HELPER_RESULT, "r");
	assert(result);
	int status = fgetc(result);
	assert(!fclose(result));
	assert(status == '0' || status == '1');
	return status - '0';
}

static void release_helper(struct driver *driver, int status)
{
	for (int i = 0; i < 400 && access(HELPER_STARTED, F_OK); ++i)
		step(driver);
	assert(!access(HELPER_STARTED, F_OK));
	FILE *result = fopen(HELPER_RESULT, "w");
	assert(result);
	assert(fputc('0' + status, result) != EOF);
	assert(!fclose(result));
}

static void lazy_lifecycle(struct driver *driver, bool adapter_late)
{
	request(driver, false, FPLINUX_UI_BLUETOOTH_POWER_IDLE);
	for (int i = 0; i < 20; ++i)
		step(driver);
	assert(state(driver).available);
	assert(access(HELPER_STARTED, F_OK) && errno == ENOENT);
	assert(!bluez_fake_requests(driver->fake));
	request(driver, true, FPLINUX_UI_BLUETOOTH_POWER_STARTING);
	assert(!state(driver).powered);
	assert(fplinux_session_bluetooth_power_request(
		       driver->power, false, driver->now_ms) == EBUSY);
	if (adapter_late) {
		driver->now_ms += 181000;
		fplinux_session_bluetooth_power_advance(driver->power,
							driver->now_ms);
		assert(state(driver).phase == FPLINUX_UI_BLUETOOTH_POWER_IDLE);
		assert(state(driver).error == ETIMEDOUT &&
		       !state(driver).powered);
	}
	bluez_fake_add_adapter(driver->fake, HCI0, false);
	/* Hold the sysfs helper in flight while the new Adapter1 is powered. */
	expect_state(driver, true, true, FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
	assert(bluez_fake_powered(driver->fake, HCI0));
	assert(bluez_fake_connectable(driver->fake, HCI0));
	release_helper(driver, 0);
	request(driver, false, FPLINUX_UI_BLUETOOTH_POWER_STOPPING);
	assert(state(driver).powered);
	expect_state(driver, true, false, FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
	assert(!bluez_fake_powered(driver->fake, HCI0));
	bluez_fake_set_powered(driver->fake, HCI0, true);
	expect_state(driver, true, true, FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
	assert(state(driver).requested);
}

static void helper_failure(struct driver *driver)
{
	request(driver, true, FPLINUX_UI_BLUETOOTH_POWER_STARTING);
	release_helper(driver, 1);
	expect_state(driver, true, false, FPLINUX_UI_BLUETOOTH_POWER_IDLE, EIO);
	assert(!bluez_fake_requests(driver->fake));
	request(driver, true, FPLINUX_UI_BLUETOOTH_POWER_STARTING);
	bluez_fake_add_adapter(driver->fake, HCI0, false);
	release_helper(driver, 0);
	expect_state(driver, true, true, FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
}

static void late_power(struct driver *driver)
{
	/* No fitted sysfs endpoint. Saved on can still precede bus enumeration. */
	request(driver, true, FPLINUX_UI_BLUETOOTH_POWER_IDLE);
	assert(!state(driver).available);
	bluez_fake_answer(driver->fake, BLUEZ_FAKE_APPLY, 400);
	bluez_fake_add_adapter(driver->fake, HCI0, false);
	for (int i = 0; i < 400 && !bluez_fake_requests(driver->fake); ++i)
		step(driver);
	assert(bluez_fake_requests(driver->fake) == 1);
	assert(!state(driver).powered);
	driver->now_ms += 150000;
	fplinux_session_bluetooth_power_advance(driver->power, driver->now_ms);
	assert(state(driver).phase == FPLINUX_UI_BLUETOOTH_POWER_STARTING);
	driver->now_ms += 31000;
	fplinux_session_bluetooth_power_advance(driver->power, driver->now_ms);
	assert(state(driver).phase == FPLINUX_UI_BLUETOOTH_POWER_IDLE);
	assert(state(driver).error == ETIMEDOUT && !state(driver).powered);
	assert(state(driver).requested);
	bluez_fake_answer(driver->fake, BLUEZ_FAKE_APPLY, 0);
	expect_state(driver, true, true, FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
	assert(bluez_fake_connectable(driver->fake, HCI0));
	assert(access(HELPER_STARTED, F_OK) && errno == ENOENT);
}

int main(int argc, char **argv)
{
	assert(argc == 2);
	if (!strcmp(argv[1], "enable"))
		return enable_helper();
	struct driver driver = {
		.fake = bluez_fake_start(),
		.power = fplinux_session_bluetooth_power_create(),
		.now_ms = 1000,
	};
	assert(driver.fake && driver.power);
	if (!strcmp(argv[1], "lazy-lifecycle"))
		lazy_lifecycle(&driver, false);
	else if (!strcmp(argv[1], "late-adapter"))
		lazy_lifecycle(&driver, true);
	else if (!strcmp(argv[1], "helper-failure"))
		helper_failure(&driver);
	else if (!strcmp(argv[1], "late-power"))
		late_power(&driver);
	else
		assert(false);
	fplinux_session_bluetooth_power_destroy(driver.power);
	bluez_fake_stop(driver.fake);
	puts("session Bluetooth power: OK");
	return 0;
}
