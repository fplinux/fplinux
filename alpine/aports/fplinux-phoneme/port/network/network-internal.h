/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_NETWORK_INTERNAL_H
#define FPLINUX_PM_NETWORK_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#include <kni.h>
#include <midp_thread.h>

#include "port/bluetooth/fplinux-pm-live-security.h"

struct fplinux_pm_tls;

struct fplinux_pm_endpoint {
	int id;
	int fd;
	bool input_closed;
	bool output_closed;
	struct fplinux_pm_tls *tls;
	/* Optional transport state owned by the endpoint; RFCOMM uses it for
	 * a connect that is still pending. */
	void *transport;
	void (*release_transport)(void *);
	/* Absolute monotonic deadline for a pending transport wait; 0 none. */
	uint64_t timeout_ms;
	/* Separate deadline for an ACL security wait; it must never reuse
	 * timeout_ms because that would also time out concurrent send/receive
	 * waiters. Only NETWORK_EXCEPTION_SIGNAL uses it. */
	uint64_t link_deadline_ms;
	/* Completion test independent of socket write capacity. */
	bool (*link_ready)(void *context);
	void *link_context;
	/* One live Classic ACL waiter shared by L2CAP and RFCOMM. */
	struct fplinux_pm_live_security live_security;
	const struct fplinux_pm_live_ops *live_ops;
	void *live_context;
	bool rfcomm_listener;
	uint32_t rfcomm_security;
	/* Connected L2CAP descriptors can block in close() while ERTM ACKs
	 * are outstanding; the network release path hands them to the single
	 * deferred-close owner instead of closing on the VM thread. A listener
	 * is closed directly because it has no connected ACK wait. */
	bool deferred_close;
};

struct fplinux_pm_endpoint *fplinux_pm_endpoint_get(int id);
int fplinux_pm_endpoint_fd(int id);
/* 1 confirmed, 0 matching/unknown but unconfirmed, -1 no live match. */
int fplinux_pm_network_peer_encrypted(const char *local, const char *peer);
bool fplinux_pm_endpoint_wait(int id, midpSignalType signal, short events);
/* Allocate the reentry block before a native operation with side effects. */
bool fplinux_pm_endpoint_prepare_wait(void);
bool fplinux_pm_endpoint_interrupted(void);
void fplinux_pm_endpoint_error(const char *operation, int error);
bool fplinux_pm_network_string(jobject string, char *out, size_t capacity);
int fplinux_pm_network_adopt_rfcomm(int fd, void *transport,
				    void (*release_transport)(void *));
int fplinux_pm_network_adopt_rfcomm_listener(int fd, uint32_t security);
int fplinux_pm_network_adopt_rfcomm_accepted(int fd);
int fplinux_pm_network_adopt_l2cap(int fd, void *transport,
				   void (*release_transport)(void *));
int fplinux_pm_network_adopt_l2cap_listener(int fd, void *transport,
					    void (*release_transport)(void *));
int fplinux_pm_network_adopt_l2cap_accepted(int fd, void *transport,
					    void (*release_transport)(void *));
void fplinux_pm_network_close_endpoint(int id);

int fplinux_pm_tls_transfer(struct fplinux_pm_tls *tls, bool write,
			    unsigned char *buffer, int length);
int fplinux_pm_tls_available(const struct fplinux_pm_tls *tls);
void fplinux_pm_tls_free(struct fplinux_pm_tls *tls, bool notify);
void fplinux_pm_tls_cleanup(void);
short fplinux_pm_tls_poll_events(int result);

#endif
