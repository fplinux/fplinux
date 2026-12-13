/* SPDX-License-Identifier: GPL-2.0-only */
#include "fplinux-pm-bcc.h"
#include "fplinux-pm-bcc-vm.h"
#include "fplinux-pm-bluetooth.h"
#include "fplinux-pm-sdp.h"
#include "fplinux-bluez-adapter.h"
#include <midpServices.h>
#include <midp_thread.h>

#include <assert.h>
#include <stdio.h>

static int wake_count[2];
static int sdp_pumps;

/* The adapter is absent in this test; these satisfy unreachable BlueZ paths. */
bool fplinux_bluez_adapter_present(const struct fplinux_bluez_adapter *adapter)
{
	(void)adapter;
	return false;
}

bool fplinux_bluez_adapter_powered(const struct fplinux_bluez_adapter *adapter)
{
	(void)adapter;
	return false;
}

bool fplinux_bluez_adapter_discovery_owned(
	const struct fplinux_bluez_adapter *adapter)
{
	(void)adapter;
	return false;
}

bool fplinux_bluez_adapter_pending(const struct fplinux_bluez_adapter *adapter)
{
	(void)adapter;
	return false;
}

bool fplinux_bluez_adapter_discovering(
	const struct fplinux_bluez_adapter *adapter)
{
	(void)adapter;
	return false;
}

int fplinux_bluez_adapter_error(const struct fplinux_bluez_adapter *adapter)
{
	(void)adapter;
	return 0;
}

void fplinux_bluez_adapter_dispatch(struct fplinux_bluez_adapter *adapter)
{
	(void)adapter;
}

void fplinux_bluez_adapter_close(struct fplinux_bluez_adapter *adapter)
{
	(void)adapter;
}

bool fplinux_bluez_adapter_set_discovery(struct fplinux_bluez_adapter *adapter,
					 bool discover, int timeout_ms)
{
	(void)adapter;
	(void)discover;
	(void)timeout_ms;
	return false;
}

void midp_thread_signal_list(JVMSPI_BlockedThreadInfo *threads, int count,
			     int signal, int descriptor, int status)
{
	(void)status;
	for (int i = 0; i < count; i++) {
		MidpReentryData *reentry = threads[i].reentry_data;

		if (reentry &&
		    threads[i].reentry_data_size == sizeof(*reentry) &&
		    reentry->waitingFor == signal &&
		    reentry->descriptor == descriptor)
			wake_count[threads[i].thread_id]++;
	}
}

void fplinux_pm_sdp_pump(bool ready)
{
	(void)ready;
	sdp_pumps++;
}

static bool present(void *context, const struct fplinux_pm_bcc_request *request)
{
	(void)context;
	return request->id == 1;
}

int main(void)
{
	MidpReentryData waits[] = {
		{ .waitingFor = AMS_SIGNAL,
		  .descriptor = FPLINUX_PM_BCC_WAIT_DESCRIPTOR },
		{ .waitingFor = AMS_SIGNAL,
		  .descriptor = FPLINUX_PM_SDP_WAIT_DESCRIPTOR },
	};
	JVMSPI_BlockedThreadInfo threads[] = {
		{ &waits[0], sizeof(waits[0]), 0 },
		{ &waits[1], sizeof(waits[1]), 1 },
	};

	fplinux_pm_bcc_reset();
	fplinux_pm_bcc_set_present(present, NULL);
	assert(fplinux_pm_bcc_begin(1, FPLINUX_PM_BCC_RFCOMM, 1, "", "", "",
				    "") == 1);
	fplinux_pm_bluetooth_check_events(threads, 2);
	fplinux_pm_bcc_check_events(threads, 2);
	assert(wake_count[0] == 0);
	assert(wake_count[1] == 1);
	assert(sdp_pumps == 1);
	assert(fplinux_pm_bcc_state(1) == FPLINUX_PM_BCC_WAITING);

	assert(fplinux_pm_bcc_resolve(1, true));
	fplinux_pm_bluetooth_check_events(threads, 2);
	fplinux_pm_bcc_check_events(threads, 2);
	assert(wake_count[0] == 1);
	assert(wake_count[1] == 2);
	assert(sdp_pumps == 2);
	assert(fplinux_pm_bcc_take(1) == FPLINUX_PM_BCC_ALLOW);
	assert(fplinux_pm_bcc_state(1) == FPLINUX_PM_BCC_FREE);
	puts("BCC-PUMP pass");
	return 0;
}
