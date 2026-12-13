/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_LINK_H
#define FPLINUX_PM_LINK_H

#include <stdbool.h>
#include <stdint.h>

/* Must match BluetoothLink.java. */
#define FPLINUX_PM_LINK_STATE_ABSENT 0
#define FPLINUX_PM_LINK_STATE_PRESENT 0x100
#define FPLINUX_PM_LINK_ACL_AUTH 0x1u
#define FPLINUX_PM_LINK_ACL_ENCRYPT 0x2u
#define FPLINUX_PM_LINK_STATE_UNAVAILABLE (-1)

/* fplinux_pm_acl_query() results, without including the RFCOMM UAPI here. */
#define FPLINUX_PM_LINK_QUERY_ABSENT 0
#define FPLINUX_PM_LINK_QUERY_PRESENT 1
#define FPLINUX_PM_LINK_QUERY_UNAVAILABLE (-1)

/* Must match LinkSecurity.java. */
enum fplinux_pm_link_operation {
	FPLINUX_PM_LINK_AUTHENTICATE = 1,
	FPLINUX_PM_LINK_ENCRYPT_ON = 2,
	FPLINUX_PM_LINK_ENCRYPT_OFF = 3,
};

enum fplinux_pm_link_result {
	FPLINUX_PM_LINK_FAILED = 0,
	FPLINUX_PM_LINK_OK = 1,
	FPLINUX_PM_LINK_ALREADY = 2,
	FPLINUX_PM_LINK_REFUSED = 3,
	FPLINUX_PM_LINK_TIMEOUT = 4,
	FPLINUX_PM_LINK_CANCELLED = 5,
	/* The kernel does not provide the required live-security options. */
	FPLINUX_PM_LINK_UNSUPPORTED = 6,
};

enum fplinux_pm_link_decision {
	FPLINUX_PM_LINK_APPLY,
	FPLINUX_PM_LINK_DECISION_ALREADY,
	FPLINUX_PM_LINK_DECISION_REFUSED,
};

/*
 * This header deliberately does not include fplinux-pm-acl.h: L2CAP source
 * already includes the shared HCI/ACL header. The one ACL lookup is
 * implemented by fplinux-pm-acl.c.
 */
int fplinux_pm_acl_query(const uint8_t local[6], const uint8_t peer[6],
			 uint16_t *handle, uint32_t *bits, const char **phase);

static inline enum fplinux_pm_link_decision
fplinux_pm_link_decide(uint32_t before, int operation)
{
	if (operation == FPLINUX_PM_LINK_AUTHENTICATE)
		return (before & FPLINUX_PM_LINK_ACL_AUTH) ?
			       FPLINUX_PM_LINK_DECISION_ALREADY :
			       FPLINUX_PM_LINK_APPLY;
	if (operation == FPLINUX_PM_LINK_ENCRYPT_ON)
		return ((before & FPLINUX_PM_LINK_ACL_AUTH) &&
			(before & FPLINUX_PM_LINK_ACL_ENCRYPT)) ?
			       FPLINUX_PM_LINK_DECISION_ALREADY :
			       FPLINUX_PM_LINK_APPLY;
	if (operation == FPLINUX_PM_LINK_ENCRYPT_OFF)
		return (before & FPLINUX_PM_LINK_ACL_ENCRYPT) ?
			       FPLINUX_PM_LINK_DECISION_REFUSED :
			       FPLINUX_PM_LINK_DECISION_ALREADY;
	return FPLINUX_PM_LINK_DECISION_REFUSED;
}

static inline bool fplinux_pm_link_satisfied(uint32_t after, int operation)
{
	if (operation == FPLINUX_PM_LINK_AUTHENTICATE)
		return (after & FPLINUX_PM_LINK_ACL_AUTH) != 0;
	if (operation == FPLINUX_PM_LINK_ENCRYPT_ON)
		return (after & FPLINUX_PM_LINK_ACL_AUTH) != 0 &&
		       (after & FPLINUX_PM_LINK_ACL_ENCRYPT) != 0;
	if (operation == FPLINUX_PM_LINK_ENCRYPT_OFF)
		return (after & FPLINUX_PM_LINK_ACL_ENCRYPT) == 0;
	return false;
}

#endif /* FPLINUX_PM_LINK_H */
