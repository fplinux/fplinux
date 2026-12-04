/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_PM_NETWORK_INTERNAL_H
#define FPLINUX_PM_NETWORK_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#include <kni.h>
#include <midp_thread.h>

struct fplinux_pm_tls;

struct fplinux_pm_endpoint {
	int id;
	int fd;
	bool input_closed;
	bool output_closed;
	struct fplinux_pm_tls *tls;
};

struct fplinux_pm_endpoint *fplinux_pm_endpoint_get(int id);
int fplinux_pm_endpoint_fd(int id);
bool fplinux_pm_endpoint_wait(int id, midpSignalType signal, short events);
bool fplinux_pm_endpoint_interrupted(void);
void fplinux_pm_endpoint_error(const char *operation, int error);
bool fplinux_pm_network_string(jobject string, char *out, size_t capacity);

int fplinux_pm_tls_transfer(struct fplinux_pm_tls *tls, bool write,
			    unsigned char *buffer, int length);
int fplinux_pm_tls_available(const struct fplinux_pm_tls *tls);
void fplinux_pm_tls_free(struct fplinux_pm_tls *tls, bool notify);
void fplinux_pm_tls_cleanup(void);
short fplinux_pm_tls_poll_events(int result);

#endif
