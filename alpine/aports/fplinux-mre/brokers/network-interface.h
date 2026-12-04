/* SPDX-License-Identifier: 0BSD */
#ifndef FPLINUX_MRE_NETWORK_INTERFACE_H
#define FPLINUX_MRE_NETWORK_INTERFACE_H

#include <net/if.h>
#include <stdbool.h>

bool mre_wifi_interface(char interface[IF_NAMESIZE], bool require_address);

#endif
