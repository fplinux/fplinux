// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host-side org.bluez peer for the phoneme Bluetooth self-test. It exports
 * one adapter and emits the private BR/EDR observation signal that the
 * patched bluetoothd produces from MGMT DeviceFound; no controller is
 * involved.
 */
#define _GNU_SOURCE
#include "bluez-fake.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define ADAPTER "/org/bluez/hci0"
#define CACHED "/org/bluez/hci0/dev_00_11_22_33_44_55"
#define NOISE "/org/bluez/hci0/dev_12_34_56_78_9A_BC"
#define NEARBY "/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF"
#define ALIAS_ONLY "/org/bluez/hci0/dev_00_AA_BB_CC_DD_EE"
#define TARGET_ADDRESS "AA:BB:CC:DD:EE:FF"
#define ALIAS_ADDRESS "00:AA:BB:CC:DD:EE"
#define TARGET_CLASS 0x5A020C
#define TARGET_RSSI (-40)

static uint64_t now_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return 0;
	return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static void sleep_ms(unsigned int milliseconds)
{
	usleep(milliseconds * 1000u);
}

static void ready(const char *path)
{
	FILE *file;

	if (!path)
		return;
	file = fopen(path, "w");
	if (!file)
		return;
	fputs("ready\n", file);
	fclose(file);
}

static void emit_burst_at(struct bluez_fake *fake, int first, int count)
{
	char address[18];

	for (int i = first; i < first + count; ++i) {
		snprintf(address, sizeof(address), "02:00:00:00:%02X:%02X",
			 (unsigned)(i >> 8) & 0xFF, (unsigned)i & 0xFF);
		bluez_fake_device_found(fake, ADAPTER, address, TARGET_CLASS,
					TARGET_RSSI);
	}
}

static void emit_burst(struct bluez_fake *fake, int count)
{
	emit_burst_at(fake, 0, count);
}

int main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "discovery";
	const char *ready_path = argc > 2 ? argv[2] : NULL;
	bool burst64 = !strcmp(mode, "burst64");
	bool burst64hold = !strcmp(mode, "burst64hold");
	bool backlog = !strcmp(mode, "backlog");
	bool drained = !strcmp(mode, "drain65");
	bool slowcancel = !strcmp(mode, "slowcancel");
	bool powered = strcmp(mode, "off") != 0 &&
		       strcmp(mode, "cold-off") != 0 &&
		       strcmp(mode, "cold-rfcomm-off") != 0 &&
		       strcmp(mode, "cold-address") != 0;
	bool cold = !strcmp(mode, "cold") || !strcmp(mode, "cold-off") ||
		    !strcmp(mode, "cold-name") || !strcmp(mode, "cold-race") ||
		    !strcmp(mode, "cold-rfcomm-off") ||
		    !strcmp(mode, "cold-address");
	bool repeating = !strcmp(mode, "repeat");
	bool canceling = !strcmp(mode, "cancel");
	bool denied = !strcmp(mode, "denied");
	bool passive = !strcmp(mode, "off") || cold;
	struct bluez_fake *fake;
	int cycles = repeating ? 2 : 1;
	int cycle = 0;
	int drain_stage = 0;
	int backlog_stage = 0;
	int burst_hold_stage = 0;
	bool added = false;
	uint64_t added_at = 0;
	uint64_t stopped_at = 0;
	uint64_t deadline = now_ms() + (passive ? 2000 : 12000);
	bool emitted = false;

	fake = bluez_fake_start();
	if (denied)
		bluez_fake_answer(fake, BLUEZ_FAKE_FAIL, 500);
	bluez_fake_add_adapter(fake, ADAPTER, powered);
	bluez_fake_add_device(fake, CACHED, "00:11:22:33:44:55", "Cached phone",
			      false);
	bluez_fake_add_device(fake, NOISE, "12:34:56:78:9A:BC", "LE phone",
			      false);
	bluez_fake_add_device(fake, NEARBY, TARGET_ADDRESS, "Nearby phone",
			      false);
	/* No Device1.Name; Alias is a local override, not a remote name. */
	bluez_fake_add_device(fake, ALIAS_ONLY, ALIAS_ADDRESS, NULL, false);
	bluez_fake_set_device_alias(fake, ALIAS_ONLY, "Local override");
	bluez_fake_set_remote_name(fake, NEARBY, "Renamed phone");
	/* Keep Device1.Name at "Nearby phone": only the one-shot resolver reply
	 * carries the renamed value.  A later getFriendlyName(false) must come
	 * from the resolver cache, not a live Name signal or a second call. */
	bluez_fake_set_remote_name_reply(fake, NEARBY, false, false);
	bluez_fake_set_remote_name(fake, ALIAS_ONLY, "Resolved phone");
	if (cold)
		bluez_fake_delay_objects(fake, 300);
	ready(ready_path);

	while (now_ms() < deadline) {
		bool discovering = bluez_fake_discovering(fake, ADAPTER);

		bluez_fake_pump(fake);
		if (denied && !emitted && bluez_fake_requests(fake)) {
			/* A BR/EDR observation from another active scan before our
			 * StartDiscovery is accepted must never enter CACHED. */
			bluez_fake_device_found(fake, ADAPTER, TARGET_ADDRESS,
						TARGET_CLASS, TARGET_RSSI);
			emitted = true;
		}
		if (passive) {
			sleep_ms(20);
			continue;
		}
		if (discovering && !added) {
			if (cycle == 0 && !backlog)
				sleep_ms(120);
			if (drained) {
				emit_burst(fake, 64);
			} else if (burst64) {
				emit_burst(fake, 64);
			} else if (backlog) {
				/* One event first, then a larger burst after the slow
				 * first callback has taken it. */
				emit_burst_at(fake, 0, 1);
			} else if (burst64hold) {
				/* One event first; the slow callback holds it while
				 * exactly 64 more events and a normal COMPLETED are
				 * queued behind it. */
				emit_burst_at(fake, 0, 1);
			} else if (slowcancel) {
				emit_burst(fake, 3);
			} else {
				/* Inventory and RSSI changes deliberately produce no
				 * observation; only the private DeviceFound signal does. */
				bluez_fake_set_device_rssi(fake, NOISE, -50,
							   true);
				bluez_fake_set_device_rssi(fake, NEARBY,
							   TARGET_RSSI, true);
				bluez_fake_device_found(fake, ADAPTER,
							TARGET_ADDRESS,
							TARGET_CLASS,
							TARGET_RSSI);
				if (!repeating && !canceling)
					bluez_fake_device_found(fake, ADAPTER,
								ALIAS_ADDRESS,
								TARGET_CLASS,
								TARGET_RSSI);
			}
			added = true;
			added_at = now_ms();
		}
		if (drained && added && !stopped_at) {
			uint64_t elapsed = now_ms() - added_at;

			if (drain_stage == 0 && elapsed >= 1000) {
				emit_burst_at(fake, 64, 1);
				drain_stage = 1;
				added_at = now_ms();
			} else if (drain_stage == 1 && elapsed >= 400) {
				/* The same address again: it must not be delivered. */
				emit_burst_at(fake, 64, 1);
				drain_stage = 2;
				added_at = now_ms();
			} else if (drain_stage == 2 && elapsed >= 400) {
				bluez_fake_stop_discovery(fake, ADAPTER);
				stopped_at = now_ms();
				cycle++;
			}
		} else if (backlog && added && !stopped_at) {
			uint64_t elapsed = now_ms() - added_at;

			if (backlog_stage == 0 && elapsed >= 1200) {
				emit_burst_at(fake, 1, 255);
				backlog_stage = 1;
				added_at = now_ms();
			} else if (backlog_stage == 1 && elapsed >= 600) {
				bluez_fake_stop_discovery(fake, ADAPTER);
				stopped_at = now_ms();
				cycle++;
			}
		} else if (burst64hold && added && !stopped_at) {
			uint64_t elapsed = now_ms() - added_at;

			if (burst_hold_stage == 0 && elapsed >= 1200) {
				emit_burst_at(fake, 1, 64);
				burst_hold_stage = 1;
				added_at = now_ms();
			} else if (burst_hold_stage == 1 && elapsed >= 600) {
				bluez_fake_stop_discovery(fake, ADAPTER);
				stopped_at = now_ms();
				cycle++;
			}
		} else if (!drained && !backlog && added && !stopped_at &&
			   now_ms() - added_at >= 250) {
			bluez_fake_stop_discovery(fake, ADAPTER);
			stopped_at = now_ms();
			cycle++;
		}
		if (canceling && added && !stopped_at &&
		    now_ms() - added_at >= 1500)
			break;
		if (stopped_at && now_ms() - stopped_at >= 350) {
			if (cycle >= cycles)
				break;
			added = false;
			stopped_at = 0;
		}
		sleep_ms(20);
	}
	bluez_fake_stop(fake);
	return 0;
}
