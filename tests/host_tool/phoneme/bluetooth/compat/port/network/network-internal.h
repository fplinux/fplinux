/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TEST_NETWORK_INTERNAL_H
#define TEST_NETWORK_INTERNAL_H
#include "test_kni.h"
#include "fplinux-pm-live-security.h"
#include <stddef.h>

struct fplinux_pm_endpoint {
	int id;
	int fd;
	void *transport;
	void (*release_transport)(void *);
	bool deferred_close;
	uint64_t timeout_ms;
	uint64_t link_deadline_ms;
	bool (*link_ready)(void *context);
	void *link_context;
	struct fplinux_pm_live_security live_security;
	const struct fplinux_pm_live_ops *live_ops;
	void *live_context;
	bool input_closed;
	bool output_closed;
};
struct fplinux_pm_endpoint *fplinux_pm_endpoint_get(int id);
int fplinux_pm_network_adopt_l2cap(int fd, void *transport,
				   void (*release_transport)(void *));
int fplinux_pm_network_adopt_l2cap_listener(int fd, void *transport,
					    void (*release_transport)(void *));
int fplinux_pm_network_adopt_l2cap_accepted(int fd, void *transport,
					    void (*release_transport)(void *));
void fplinux_pm_network_close_endpoint(int id);
bool fplinux_pm_endpoint_wait(int id, midpSignalType signal, short events);
bool fplinux_pm_endpoint_prepare_wait(void);
bool fplinux_pm_endpoint_interrupted(void);
bool fplinux_pm_network_string(jobject string, char *out, size_t capacity);
#endif
