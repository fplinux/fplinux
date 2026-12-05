/* SPDX-License-Identifier: GPL-2.0-only */
#include "session-wifi-dhcp-records.h"

#include <errno.h>
#include <stdio.h>

int main(int argc, char *argv[])
{
	char address[INET_ADDRSTRLEN];

	if (argc != 2)
		return 2;
	if (fplinux_session_wifi_dhcp_status_read(argv[1], address)) {
		if (*address)
			printf("bound %s\n", address);
		else
			puts("failed");
	} else if (errno == ENOENT) {
		puts("absent");
	} else if (errno == EINVAL) {
		puts("invalid");
	} else if (errno == EIO) {
		puts("error");
	} else {
		return 1;
	}
	return 0;
}
