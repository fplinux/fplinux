/* SPDX-License-Identifier: 0BSD */
#define _GNU_SOURCE
#include "network-interface.h"

#include <ifaddrs.h>
#include <netinet/in.h>
#include <stdio.h>
#include <unistd.h>

static bool configured(const struct ifaddrs *entry)
{
	if (!entry->ifa_addr || !(entry->ifa_flags & IFF_UP) ||
	    !(entry->ifa_flags & IFF_RUNNING))
		return false;
	if (entry->ifa_addr->sa_family == AF_INET)
		return true;
	if (entry->ifa_addr->sa_family != AF_INET6)
		return false;
	const struct sockaddr_in6 *ipv6 = (const void *)entry->ifa_addr;

	return !IN6_IS_ADDR_LINKLOCAL(&ipv6->sin6_addr);
}

bool mre_wifi_interface(char interface[IF_NAMESIZE], bool require_address)
{
	struct ifaddrs *addresses;
	bool found = false;

	interface[0] = '\0';
	if (getifaddrs(&addresses) < 0)
		return false;
	for (const struct ifaddrs *entry = addresses; entry;
	     entry = entry->ifa_next) {
		char path[sizeof("/sys/class/net//phy80211") + IF_NAMESIZE];

		if (require_address && !configured(entry))
			continue;
		int length = snprintf(path, sizeof(path),
				      "/sys/class/net/%s/phy80211",
				      entry->ifa_name);
		if (length < 0 || (size_t)length >= sizeof(path) ||
		    access(path, F_OK) < 0)
			continue;
		snprintf(interface, IF_NAMESIZE, "%s", entry->ifa_name);
		found = true;
		break;
	}
	freeifaddrs(addresses);
	return found;
}
