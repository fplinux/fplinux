/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_BCC_VM_H
#define FPLINUX_PM_BCC_VM_H

#include <stdbool.h>
#include <jvmspi.h>

/* Called only on the VM thread with a fresh SNI blocked-thread snapshot. */
bool fplinux_pm_bcc_check_events(JVMSPI_BlockedThreadInfo *threads, int count);

#endif
