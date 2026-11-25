/* SPDX-License-Identifier: MIT */
#ifndef FPLINUX_WIFI_SSH_H
#define FPLINUX_WIFI_SSH_H

#include <sys/types.h>

#ifndef FPLINUX_WIFI_SSH_DIRECTORY
#define FPLINUX_WIFI_SSH_DIRECTORY "/var/lib/fplinux/wifi-ssh"
#endif

#define FPLINUX_WIFI_SSH_USER "fplinux"
#define FPLINUX_WIFI_SSH_ADMIN "root"

enum fplinux_wifi_ssh_auth {
	FPLINUX_WIFI_SSH_AUTH_INVALID,
	FPLINUX_WIFI_SSH_AUTH_PASSWORD,
	FPLINUX_WIFI_SSH_AUTH_KEY,
	FPLINUX_WIFI_SSH_AUTH_EITHER,
};

enum fplinux_wifi_ssh_auth fplinux_wifi_ssh_parse_auth(const char *name);
int fplinux_wifi_ssh_accepts_account(const char *name, uid_t uid);
int fplinux_wifi_ssh_main(int argc, char **argv);

#endif
