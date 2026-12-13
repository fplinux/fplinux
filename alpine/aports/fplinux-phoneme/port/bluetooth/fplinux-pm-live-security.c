/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
/*
 * One live Classic ACL request waiter shared by L2CAP and RFCOMM.
 *
 * The transport only supplies an exact-ACL reader and a live setter. The
 * success oracle, deadline, cancellation and non-blocking pump contract stay
 * here so the two transports cannot drift apart.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/socket.h>
#include <time.h>

#include <commonKNIMacros.h>
#include <kni.h>
#include <sni.h>

#include "fplinux-pm-link-state.h"
#include "fplinux-pm-live-security.h"
#include "port/network/network-internal.h"

#define LIVE_SECURITY_TIMEOUT_MS 15000
#ifndef SOL_BLUETOOTH
#define SOL_BLUETOOTH 274
#endif

static int encryption_accepted(int fd)
{
	uint8_t accepted = 0;
	socklen_t length = sizeof(accepted);

	if (getsockopt(fd, SOL_BLUETOOTH, BT_SECURITY_ACCEPTED, &accepted,
		       &length) < 0)
		return -errno;
	if (length != sizeof(accepted) || accepted > 1)
		return -EIO;
	return accepted;
}

static uint64_t now_ms(void)
{
	struct timespec time;

	if (clock_gettime(CLOCK_MONOTONIC, &time) < 0)
		return 0;
	return (uint64_t)time.tv_sec * 1000u +
	       (uint64_t)time.tv_nsec / 1000000u;
}

static int read_exact(struct fplinux_pm_live_security *wait, uint16_t *handle,
		      uint32_t *bits)
{
	if (!wait || !wait->ops || !wait->ops->read_acl)
		return FPLINUX_PM_LINK_QUERY_UNAVAILABLE;
	return wait->ops->read_acl(wait->context, handle, bits);
}

static bool security_ready(void *context)
{
	struct fplinux_pm_live_security *wait = context;
	uint16_t current = 0;
	uint32_t bits = 0;

	if (!wait || !wait->pending)
		return false;
	if (read_exact(wait, &current, &bits) != FPLINUX_PM_LINK_QUERY_PRESENT)
		return false;
	if (current != wait->handle)
		return false;
	if (!fplinux_pm_link_satisfied(bits, wait->operation))
		return false;
	if (wait->operation == FPLINUX_PM_LINK_ENCRYPT_ON) {
		struct fplinux_pm_endpoint *endpoint =
			fplinux_pm_endpoint_get(wait->endpoint_id);

		if (!endpoint || encryption_accepted(endpoint->fd) != 1)
			return false;
	}
	/* The deadline is judged only after the exact read completes. */
	if (wait->deadline_ms && now_ms() >= wait->deadline_ms)
		return false;
	wait->ready = true;
	return true;
}

static void clear_endpoint_link(int id)
{
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);

	if (!endpoint)
		return;
	endpoint->link_deadline_ms = 0;
	endpoint->link_ready = NULL;
	endpoint->link_context = NULL;
}

void fplinux_pm_live_security_abort(int id)
{
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);

	clear_endpoint_link(id);
	if (endpoint) {
		struct fplinux_pm_live_security *wait =
			&endpoint->live_security;

		wait->pending = false;
		wait->ready = false;
		wait->operation = 0;
		wait->deadline_ms = 0;
		wait->handle = 0;
	}
}

static int finish(struct fplinux_pm_live_security *wait)
{
	uint16_t current = 0;
	uint32_t after = 0;

	if (!wait || !wait->pending)
		return FPLINUX_PM_LINK_FAILED;
	if (read_exact(wait, &current, &after) != FPLINUX_PM_LINK_QUERY_PRESENT)
		return FPLINUX_PM_LINK_FAILED;
	if (current != wait->handle)
		return FPLINUX_PM_LINK_FAILED;
	if (wait->operation == FPLINUX_PM_LINK_ENCRYPT_ON) {
		struct fplinux_pm_endpoint *endpoint =
			fplinux_pm_endpoint_get(wait->endpoint_id);

		if (!endpoint || encryption_accepted(endpoint->fd) != 1)
			return FPLINUX_PM_LINK_FAILED;
	}
	return fplinux_pm_link_satisfied(after, wait->operation) ?
		       FPLINUX_PM_LINK_OK :
		       FPLINUX_PM_LINK_FAILED;
}

static int complete(int id, struct fplinux_pm_live_security *wait)
{
	int result;

	clear_endpoint_link(id);
	result = finish(wait);
	fplinux_pm_live_security_abort(id);
	return result;
}

void fplinux_pm_live_security_attach(int id,
				     const struct fplinux_pm_live_ops *ops,
				     void *context)
{
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);

	if (!endpoint)
		return;
	endpoint->live_ops = ops;
	endpoint->live_context = context;
}

int fplinux_pm_live_security_encrypted(int id)
{
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);
	uint16_t before_handle = 0;
	uint16_t after_handle = 0;
	uint32_t before = 0;
	uint32_t after = 0;
	int accepted;

	if (!endpoint || endpoint->fd < 0 || !endpoint->live_ops ||
	    !endpoint->live_ops->read_acl)
		return 0;
	if (endpoint->live_ops->read_acl(endpoint->live_context, &before_handle,
					 &before) !=
		    FPLINUX_PM_LINK_QUERY_PRESENT ||
	    !fplinux_pm_link_satisfied(before, FPLINUX_PM_LINK_ENCRYPT_ON))
		return 0;
	accepted = encryption_accepted(endpoint->fd);
	if (accepted != 1 && accepted != -ENOPROTOOPT)
		return 0;
	if (endpoint->live_ops->read_acl(endpoint->live_context, &after_handle,
					 &after) !=
		    FPLINUX_PM_LINK_QUERY_PRESENT ||
	    before_handle != after_handle ||
	    !fplinux_pm_link_satisfied(after, FPLINUX_PM_LINK_ENCRYPT_ON))
		return 0;
	return 1;
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(void)
{
	return fplinux_pm_live_security_encrypted(KNI_GetParameterAsInt(1));
}

int fplinux_pm_live_security_start(int id, int operation, bool *pending)
{
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);
	struct fplinux_pm_live_security *wait;
	enum fplinux_pm_link_decision decision;
	uint16_t current = 0;
	uint16_t confirmed_handle = 0;
	uint32_t before = 0;
	uint32_t confirmed_bits = 0;
	int result;

	if (pending)
		*pending = false;
	if (!endpoint || endpoint->fd < 0 || !endpoint->live_ops)
		return FPLINUX_PM_LINK_FAILED;
	wait = &endpoint->live_security;
	if (wait->pending)
		return FPLINUX_PM_LINK_FAILED;
	wait->ops = endpoint->live_ops;
	wait->context = endpoint->live_context;
	if (read_exact(wait, &current, &before) !=
	    FPLINUX_PM_LINK_QUERY_PRESENT)
		return FPLINUX_PM_LINK_FAILED;
	decision = fplinux_pm_link_decide(before, operation);
	if (decision == FPLINUX_PM_LINK_DECISION_REFUSED)
		return FPLINUX_PM_LINK_REFUSED;
	if (decision == FPLINUX_PM_LINK_DECISION_ALREADY &&
	    operation != FPLINUX_PM_LINK_ENCRYPT_ON)
		return FPLINUX_PM_LINK_ALREADY;
	/* Both live operations use the same upgrade setter. Never send it
	 * without the acceptance oracle, including for authentication. */
	result = encryption_accepted(endpoint->fd);
	if (result == -ENOPROTOOPT &&
	    decision != FPLINUX_PM_LINK_DECISION_ALREADY)
		return FPLINUX_PM_LINK_UNSUPPORTED;
	if (result < 0 && result != -ENOPROTOOPT)
		return FPLINUX_PM_LINK_FAILED;
	if (decision == FPLINUX_PM_LINK_DECISION_ALREADY &&
	    (result == 1 || result == -ENOPROTOOPT)) {
		if (read_exact(wait, &confirmed_handle, &confirmed_bits) !=
			    FPLINUX_PM_LINK_QUERY_PRESENT ||
		    confirmed_handle != current ||
		    !fplinux_pm_link_satisfied(confirmed_bits, operation))
			return FPLINUX_PM_LINK_FAILED;
		return FPLINUX_PM_LINK_ALREADY;
	}

	wait->operation = operation;
	wait->endpoint_id = id;
	wait->deadline_ms = now_ms() + LIVE_SECURITY_TIMEOUT_MS;
	wait->handle = current;
	wait->ready = false;
	endpoint->link_ready = security_ready;
	endpoint->link_context = wait;
	endpoint->link_deadline_ms = wait->deadline_ms;

	/* Allocate the CLDC reentry block before the setter so a later wait
	 * cannot fail with OOM after the request has been accepted. */
	if (!fplinux_pm_endpoint_prepare_wait()) {
		fplinux_pm_live_security_abort(id);
		return FPLINUX_PM_LINK_FAILED;
	}
	result = wait->ops->request(wait->context);
	if (result == -ENOPROTOOPT) {
		fplinux_pm_live_security_abort(id);
		return FPLINUX_PM_LINK_UNSUPPORTED;
	}
	if (result != 0) {
		fplinux_pm_live_security_abort(id);
		return FPLINUX_PM_LINK_FAILED;
	}
	wait->pending = true;
	if (security_ready(wait)) {
		result = finish(wait);
		fplinux_pm_live_security_abort(id);
		return result;
	}
	if (wait->deadline_ms && now_ms() >= wait->deadline_ms) {
		fplinux_pm_live_security_abort(id);
		return FPLINUX_PM_LINK_TIMEOUT;
	}
	if (!fplinux_pm_endpoint_wait(id, NETWORK_EXCEPTION_SIGNAL, 0)) {
		fplinux_pm_live_security_abort(id);
		return FPLINUX_PM_LINK_FAILED;
	}
	if (pending)
		*pending = true;
	return FPLINUX_PM_LINK_FAILED;
}

int fplinux_pm_live_security_reentry(int id)
{
	MidpReentryData *info = SNI_GetReentryData(NULL);
	struct fplinux_pm_endpoint *endpoint;
	struct fplinux_pm_live_security *wait;

	if (!info)
		return FPLINUX_PM_LINK_FAILED;
	/* Cancellation means the endpoint owner already closed or the VM is
	 * stopping. Do not look up freed endpoint/state first. */
	if (info->status == ECANCELED)
		return FPLINUX_PM_LINK_CANCELLED;
	endpoint = fplinux_pm_endpoint_get(id);
	wait = endpoint ? &endpoint->live_security : NULL;
	if (!endpoint || !wait || !wait->pending) {
		clear_endpoint_link(id);
		return info->status == ETIMEDOUT ? FPLINUX_PM_LINK_TIMEOUT :
						   FPLINUX_PM_LINK_FAILED;
	}
	/* A timely read before the deadline wins even when this reentry is
	 * delayed past the deadline. */
	if (wait->ready)
		return complete(id, wait);
	if (info->status == ETIMEDOUT) {
		fplinux_pm_live_security_abort(id);
		return FPLINUX_PM_LINK_TIMEOUT;
	}
	if (info->status) {
		fplinux_pm_live_security_abort(id);
		return FPLINUX_PM_LINK_FAILED;
	}
	if (security_ready(wait))
		return complete(id, wait);
	/* Exact read completed; judge the deadline after it. */
	if (wait->deadline_ms && now_ms() >= wait->deadline_ms) {
		fplinux_pm_live_security_abort(id);
		return FPLINUX_PM_LINK_TIMEOUT;
	}
	fplinux_pm_live_security_abort(id);
	return FPLINUX_PM_LINK_FAILED;
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0(void)
{
	MidpReentryData *info = SNI_GetReentryData(NULL);

	if (info)
		return fplinux_pm_live_security_reentry(info->descriptor);
	{
		bool pending = false;
		int result = fplinux_pm_live_security_start(
			KNI_GetParameterAsInt(1), FPLINUX_PM_LINK_AUTHENTICATE,
			&pending);

		if (pending)
			return 0;
		return result;
	}
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0(void)
{
	MidpReentryData *info = SNI_GetReentryData(NULL);
	int operation = KNI_GetParameterAsBoolean(2) ?
				FPLINUX_PM_LINK_ENCRYPT_ON :
				FPLINUX_PM_LINK_ENCRYPT_OFF;

	if (info)
		return fplinux_pm_live_security_reentry(info->descriptor);
	{
		bool pending = false;
		int result = fplinux_pm_live_security_start(
			KNI_GetParameterAsInt(1), operation, &pending);

		if (pending)
			return 0;
		return result;
	}
}
