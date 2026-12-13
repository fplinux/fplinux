/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_ACL_H
#define FPLINUX_PM_ACL_H

#include <stdbool.h>
#include <stdint.h>

#include "fplinux-pm-hci.h"

/* The only link-mode facts exposed to the Java state queries. */
#define FPLINUX_PM_ACL_AUTH 0x1u
#define FPLINUX_PM_ACL_ENCRYPT 0x2u

enum fplinux_pm_acl_result {
	FPLINUX_PM_ACL_UNAVAILABLE = -1,
	/* The exact controller is known but no ACL to this peer exists. */
	FPLINUX_PM_ACL_ABSENT = 0,
	FPLINUX_PM_ACL_PRESENT = 1,
};

/* Result of one exact-controller/exact-peer HCIGETCONNINFO attempt. */
struct fplinux_pm_acl_observation {
	bool controller_found;
	bool query_ok;
	/* ioctl failed with ENOENT: no matching ACL, not a query failure. */
	bool no_link;
	uint32_t link_mode;
};

/*
 * Convert one observation into the state-query result. A present ACL with
 * neither AUTH nor ENCRYPT is still present; a missing ACL, a failed query
 * and an absent controller remain distinct internally even though the JSR-82
 * boolean queries all return false for them.
 */
static inline enum fplinux_pm_acl_result
fplinux_pm_acl_interpret(const struct fplinux_pm_acl_observation *observation,
			 uint32_t *bits, const char **phase)
{
	const char *unused = NULL;

	if (!phase)
		phase = &unused;
	if (bits)
		*bits = 0;
	*phase = "ok";
	if (!observation) {
		*phase = "invalid";
		return FPLINUX_PM_ACL_UNAVAILABLE;
	}
	if (!observation->controller_found) {
		*phase = "controller-missing";
		return FPLINUX_PM_ACL_UNAVAILABLE;
	}
	if (!observation->query_ok) {
		if (observation->no_link) {
			*phase = "no-link";
			return FPLINUX_PM_ACL_ABSENT;
		}
		*phase = "query-unavailable";
		return FPLINUX_PM_ACL_UNAVAILABLE;
	}
	if (bits) {
		if (observation->link_mode & HCI_LM_AUTH)
			*bits |= FPLINUX_PM_ACL_AUTH;
		if (observation->link_mode & HCI_LM_ENCRYPT)
			*bits |= FPLINUX_PM_ACL_ENCRYPT;
	}
	return FPLINUX_PM_ACL_PRESENT;
}

/*
 * One read-only HCIGETCONNINFO lookup on the controller whose address equals
 * local. No raw HCI command is queued or sent, and no ACL state is changed.
 */
int fplinux_pm_acl_query(const uint8_t local[6], const uint8_t peer[6],
			 uint16_t *handle, uint32_t *bits, const char **phase);

/* Same lookup from the 12-hex/colon text forms used by Java and BlueZ. */
int fplinux_pm_acl_query_text(const char *local_text, const char *peer_text,
			      uint16_t *handle, uint32_t *bits,
			      const char **phase);

#endif /* FPLINUX_PM_ACL_H */
