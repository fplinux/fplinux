/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_SESSION_WIFI_DHCP_RECORDS_H
#define FPLINUX_SESSION_WIFI_DHCP_RECORDS_H

#include <arpa/inet.h>
#include <stdbool.h>
#include <stddef.h>

#define FPLINUX_SESSION_WIFI_DHCP_STATUS "status.cbor"

enum fplinux_session_wifi_dhcp_record {
	FPLINUX_SESSION_WIFI_DHCP_STATUS_RECORD,
	FPLINUX_SESSION_WIFI_DHCP_ADDRESS_RECORD,
	FPLINUX_SESSION_WIFI_DHCP_ROUTES_RECORD,
};

/*
 * A null status leaves address empty. An absent file reports ENOENT and an
 * invalid document reports EINVAL. A failed publication reports EIO.
 */
bool fplinux_session_wifi_dhcp_status_read(const char *path,
					   char address[INET_ADDRSTRLEN]);
bool fplinux_session_wifi_dhcp_record_print(
	const char *path, enum fplinux_session_wifi_dhcp_record kind);
bool fplinux_session_wifi_dhcp_record_write(
	const char *path, enum fplinux_session_wifi_dhcp_record kind,
	size_t count, char *const fields[]);

#endif
