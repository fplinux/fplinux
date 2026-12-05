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
#define AUDIO_STARTED "audio-started"
#define AUDIO_STOPPED "audio-stopped"
#define AUDIO_REFUSE_STOP "audio-refuse-stop"
#define AUDIO_STOP_FAILED "audio-stop-failed"
#define AUDIO_RESULT "audio-result"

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

static void mark_helper(const char *path)
{
	FILE *started = fopen(path, "w");

	assert(started);
	assert(!fclose(started));
}

static int held_helper(const char *started_path, const char *result_path)
{
	mark_helper(started_path);
	FILE *result = fopen(result_path, "r");

	assert(result);
	int status = fgetc(result);
	assert(!fclose(result));
	assert(status == '0' || status == '1');
	return status - '0';
}

static void wait_for_helper(struct driver *driver, const char *path)
{
	for (int i = 0; i < 400 && access(path, F_OK); ++i)
		step(driver);
	if (access(path, F_OK)) {
		fprintf(stderr, "Helper did not mark %s\n", path);
		assert(false);
	}
}

static void send_helper_result(const char *path, int status)
{
	FILE *result = fopen(path, "w");

	assert(result);
	assert(fputc('0' + status, result) != EOF);
	assert(!fclose(result));
}

static void wait_for_retried_helper(struct driver *driver, const char *path)
{
	for (int i = 0; i < 400; ++i) {
		uint64_t next = fplinux_session_bluetooth_power_advance(
			driver->power, driver->now_ms);

		if (next > driver->now_ms + 1000) {
			assert(access(path, F_OK) && errno == ENOENT);
			driver->now_ms += 6000;
			wait_for_helper(driver, path);
			return;
		}
		step(driver);
	}
	fputs("Audio service retry was not scheduled\n", stderr);
	assert(false);
}

static void release_helper(struct driver *driver, int status)
{
	wait_for_helper(driver, HELPER_STARTED);
	send_helper_result(HELPER_RESULT, status);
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
	if (adapter_late) {
		/* Hold the Connectable reply after the Powered request completes. */
		for (int i = 0;
		     i < 400 && !bluez_fake_powered(driver->fake, HCI0); ++i)
			step(driver);
		assert(bluez_fake_powered(driver->fake, HCI0));
		bluez_fake_answer(driver->fake, BLUEZ_FAKE_SILENT, 0);
		for (int i = 0;
		     i < 400 && bluez_fake_requests(driver->fake) < 2; ++i)
			step(driver);
		assert(bluez_fake_requests(driver->fake) == 2);

		/* Powered changes bracket Connectable as a delivery barrier. */
		bluez_fake_set_powered(driver->fake, HCI0, false);
		expect_state(driver, true, false,
			     FPLINUX_UI_BLUETOOTH_POWER_IDLE, ETIMEDOUT);
		bluez_fake_set_connectable(driver->fake, HCI0, true);
		bluez_fake_set_powered(driver->fake, HCI0, true);
		expect_state(driver, true, true,
			     FPLINUX_UI_BLUETOOTH_POWER_IDLE, ETIMEDOUT);
		bluez_fake_timeout_silent(driver->fake);
		bluez_fake_answer(driver->fake, BLUEZ_FAKE_APPLY, 0);
	}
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

static void audio_lifecycle(struct driver *driver, bool saved_on,
			    bool initially_powered, int helper_status)
{
	if (saved_on)
		request(driver, true, FPLINUX_UI_BLUETOOTH_POWER_IDLE);
	bluez_fake_add_adapter(driver->fake, HCI0, initially_powered);
	if (!saved_on) {
		expect_state(driver, true, false,
			     FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
		wait_for_helper(driver, AUDIO_STOPPED);
		assert(!unlink(AUDIO_STOPPED));
		assert(access(AUDIO_STARTED, F_OK) && errno == ENOENT);
		request(driver, true, FPLINUX_UI_BLUETOOTH_POWER_STARTING);
	}
	wait_for_helper(driver, AUDIO_STARTED);
	for (int i = 0; i < 20; ++i)
		step(driver);
	assert(state(driver).phase == FPLINUX_UI_BLUETOOTH_POWER_STARTING);
	assert(bluez_fake_powered(driver->fake, HCI0) == initially_powered);
	assert(!bluez_fake_requests(driver->fake));
	assert(!bluez_fake_connectable(driver->fake, HCI0));
	assert(access(AUDIO_STOPPED, F_OK) && errno == ENOENT);
	send_helper_result(AUDIO_RESULT, helper_status);
	expect_state(driver, true, true, FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
	assert(bluez_fake_connectable(driver->fake, HCI0));
	if (helper_status) {
		assert(!unlink(AUDIO_STARTED));
		bluez_fake_remove_adapter(driver->fake, HCI0);
		expect_state(driver, false, false,
			     FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
		assert(!fplinux_session_bluetooth_power_advance(
			driver->power, driver->now_ms));
		bluez_fake_add_adapter(driver->fake, HCI0, true);
		expect_state(driver, true, true,
			     FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
		wait_for_retried_helper(driver, AUDIO_STARTED);
		send_helper_result(AUDIO_RESULT, 0);
	}

	bluez_fake_answer(driver->fake, BLUEZ_FAKE_FAIL, 0);
	request(driver, false, FPLINUX_UI_BLUETOOTH_POWER_STOPPING);
	expect_state(driver, true, true, FPLINUX_UI_BLUETOOTH_POWER_IDLE, EIO);
	for (int i = 0; i < 20; ++i)
		step(driver);
	assert(bluez_fake_powered(driver->fake, HCI0));
	assert(access(AUDIO_STOPPED, F_OK) && errno == ENOENT);
	bluez_fake_answer(driver->fake, BLUEZ_FAKE_APPLY, 0);
	request(driver, false, FPLINUX_UI_BLUETOOTH_POWER_STOPPING);
	expect_state(driver, true, false, FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
	wait_for_helper(driver, AUDIO_STOPPED);
}

static void audio_stop_retry(struct driver *driver)
{
	bluez_fake_add_adapter(driver->fake, HCI0, true);
	wait_for_helper(driver, AUDIO_STARTED);
	send_helper_result(AUDIO_RESULT, 0);
	mark_helper(AUDIO_REFUSE_STOP);
	request(driver, false, FPLINUX_UI_BLUETOOTH_POWER_STOPPING);
	expect_state(driver, true, false, FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
	wait_for_helper(driver, AUDIO_STOP_FAILED);
	wait_for_retried_helper(driver, AUDIO_STOPPED);
	for (int i = 0; i < 400; ++i) {
		if (!fplinux_session_bluetooth_power_advance(driver->power,
							     driver->now_ms))
			return;
		step(driver);
	}
	fputs("Stopped audio service still needs a timer\n", stderr);
	assert(false);
}

static void audio_readiness_timeout(struct driver *driver)
{
	request(driver, true, FPLINUX_UI_BLUETOOTH_POWER_IDLE);
	bluez_fake_add_adapter(driver->fake, HCI0, false);
	wait_for_helper(driver, AUDIO_STARTED);
	assert(!bluez_fake_powered(driver->fake, HCI0));
	/* Let the radio finish while the optional audio service is still busy. */
	driver->now_ms += 25000;
	expect_state(driver, true, true, FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
	assert(bluez_fake_connectable(driver->fake, HCI0));

	request(driver, false, FPLINUX_UI_BLUETOOTH_POWER_STOPPING);
	expect_state(driver, true, false, FPLINUX_UI_BLUETOOTH_POWER_IDLE, 0);
	assert(access(AUDIO_STOPPED, F_OK) && errno == ENOENT);
	send_helper_result(AUDIO_RESULT, 0);
	wait_for_helper(driver, AUDIO_STOPPED);
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "bluetooth")) {
		if (!strcmp(argv[2], "start"))
			return held_helper(AUDIO_STARTED, AUDIO_RESULT);
		assert(!strcmp(argv[2], "stop"));
		if (!unlink(AUDIO_REFUSE_STOP)) {
			mark_helper(AUDIO_STOP_FAILED);
			return 1;
		}
		assert(errno == ENOENT);
		mark_helper(AUDIO_STOPPED);
		return 0;
	}
	assert(argc == 2);
	if (!strcmp(argv[1], "enable"))
		return held_helper(HELPER_STARTED, HELPER_RESULT);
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
	else if (!strcmp(argv[1], "audio-enable"))
		audio_lifecycle(&driver, false, false, 0);
	else if (!strcmp(argv[1], "audio-restore-powered"))
		audio_lifecycle(&driver, true, true, 0);
	else if (!strcmp(argv[1], "audio-failure"))
		audio_lifecycle(&driver, true, false, 1);
	else if (!strcmp(argv[1], "audio-stop-retry"))
		audio_stop_retry(&driver);
	else if (!strcmp(argv[1], "audio-readiness-timeout"))
		audio_readiness_timeout(&driver);
	else
		assert(false);
	fplinux_session_bluetooth_power_destroy(driver.power);
	bluez_fake_stop(driver.fake);
	puts("session Bluetooth power: OK");
	return 0;
}
