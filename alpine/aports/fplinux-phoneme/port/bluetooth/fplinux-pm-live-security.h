/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_LIVE_SECURITY_H
#define FPLINUX_PM_LIVE_SECURITY_H

#include <stdbool.h>
#include <stdint.h>

#include "fplinux-pm-link.h"

/*
 * Private kernel opt-in used for a live Classic ACL request. It is not a
 * UAPI header: the product defines the same value as the private kernel
 * delta, and ENOPROTOOPT means the running kernel does not provide it.
 */
#ifndef BT_SECURITY_UPGRADE
#define BT_SECURITY_UPGRADE 0x4001
#endif
#ifndef BT_SECURITY_ACCEPTED
#define BT_SECURITY_ACCEPTED 0x4002
#endif

/*
 * Transport-specific exact-ACL read, identity and live request. Callbacks receive
 * the transport context stored on the endpoint. read_acl returns one of the
 * FPLINUX_PM_LINK_QUERY_* values. request returns 0 when the option was
 * accepted, or -errno when setsockopt failed. identity writes normalized
 * controller and peer addresses, returning 0 or a negative error.
 */
struct fplinux_pm_live_ops {
	int (*read_acl)(void *context, uint16_t *handle, uint32_t *bits);
	int (*request)(void *context);
	int (*identity)(void *context, char local[13], char peer[13]);
};

/*
 * One live security operation. It is embedded in the network endpoint so the
 * pump and KNI reentry use one waiter regardless of the Classic transport.
 */
struct fplinux_pm_live_security {
	bool pending;
	bool ready;
	int operation;
	int endpoint_id;
	uint64_t deadline_ms;
	uint16_t handle;
	const struct fplinux_pm_live_ops *ops;
	void *context;
};

int fplinux_pm_live_security_start(int id, int operation, bool *pending);
int fplinux_pm_live_security_reentry(int id);
int fplinux_pm_live_security_encrypted(int id);
void fplinux_pm_live_security_abort(int id);

/* Set by the transport after a connected endpoint is adopted. */
void fplinux_pm_live_security_attach(int id,
				     const struct fplinux_pm_live_ops *ops,
				     void *context);

#endif /* FPLINUX_PM_LIVE_SECURITY_H */
