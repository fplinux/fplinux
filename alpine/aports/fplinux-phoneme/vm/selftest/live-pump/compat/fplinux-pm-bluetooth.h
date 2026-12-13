/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TEST_FPLINUX_PM_BLUETOOTH_H
#define TEST_FPLINUX_PM_BLUETOOTH_H
enum fplinux_pm_bluetooth_transport_state {
	FPLINUX_PM_BLUETOOTH_TRANSPORT_READY,
	FPLINUX_PM_BLUETOOTH_TRANSPORT_PENDING,
	FPLINUX_PM_BLUETOOTH_TRANSPORT_FAILED,
	FPLINUX_PM_BLUETOOTH_TRANSPORT_OFF,
	FPLINUX_PM_BLUETOOTH_TRANSPORT_UNAVAILABLE,
};
enum fplinux_pm_bluetooth_transport_state
fplinux_pm_bluetooth_transport_state(void);
bool fplinux_pm_bluetooth_local_address(char text[13]);
#endif
