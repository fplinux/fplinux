/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_BLUETOOTH_NOTICE_H
#define FPLINUX_PM_BLUETOOTH_NOTICE_H

/* A foreground notice for a radio-off request; absent in headless runs. */
typedef void (*fplinux_pm_bluetooth_notice_fn)(void *context);
void fplinux_pm_bluetooth_set_notice(fplinux_pm_bluetooth_notice_fn notice,
				     void *context);

#endif
