/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_LINK_STATE_H
#define FPLINUX_PM_LINK_STATE_H

#include <stdint.h>

/* Must match BluetoothLink.java. */
#define FPLINUX_PM_LINK_STATE_ABSENT 0
#define FPLINUX_PM_LINK_STATE_PRESENT 0x100
#define FPLINUX_PM_LINK_STATE_AUTH 0x1u
#define FPLINUX_PM_LINK_STATE_ENCRYPT 0x2u
#define FPLINUX_PM_LINK_STATE_UNAVAILABLE (-1)

/* fplinux_pm_acl_query() results without pulling RFCOMM UAPI into L2CAP. */
#define FPLINUX_PM_LINK_QUERY_ABSENT 0
#define FPLINUX_PM_LINK_QUERY_PRESENT 1
#define FPLINUX_PM_LINK_QUERY_UNAVAILABLE (-1)

int fplinux_pm_acl_query(const uint8_t local[6], const uint8_t peer[6],
			 uint16_t *handle, uint32_t *bits, const char **phase);

#endif /* FPLINUX_PM_LINK_STATE_H */
