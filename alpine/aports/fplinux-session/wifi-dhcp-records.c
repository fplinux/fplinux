/* SPDX-License-Identifier: GPL-2.0-only */
#include "session-wifi-dhcp-records.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char *argv[])
{
	enum fplinux_session_wifi_dhcp_record kind;

	if (argc < 4)
		return 2;
	if (!strcmp(argv[2], "status"))
		kind = FPLINUX_SESSION_WIFI_DHCP_STATUS_RECORD;
	else if (!strcmp(argv[2], "address"))
		kind = FPLINUX_SESSION_WIFI_DHCP_ADDRESS_RECORD;
	else if (!strcmp(argv[2], "routes"))
		kind = FPLINUX_SESSION_WIFI_DHCP_ROUTES_RECORD;
	else
		return 2;

	if (!strcmp(argv[1], "write"))
		return !fplinux_session_wifi_dhcp_record_write(
			argv[3], kind, (size_t)argc - 4, argv + 4);
	if (argc == 4 && !strcmp(argv[1], "read")) {
		if (fplinux_session_wifi_dhcp_record_print(argv[3], kind))
			return 0;
		if (errno == ENOENT)
			return 3;
		perror(argv[3]);
		return 1;
	}
	return 2;
}
