/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef FPLINUX_AUDIO_ROUTE_H
#define FPLINUX_AUDIO_ROUTE_H

#include <stdbool.h>

#define FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES 18

enum fplinux_audio_route {
	FPLINUX_AUDIO_ROUTE_AUTO = 0,
	FPLINUX_AUDIO_ROUTE_SPEAKER = 1,
	FPLINUX_AUDIO_ROUTE_HEADPHONES = 2,
	FPLINUX_AUDIO_ROUTE_BLUETOOTH = 3,
};

static inline bool fplinux_audio_bluetooth_address_valid(const char *address)
{
	bool nonzero = false;

	if (!address)
		return false;
	for (unsigned int i = 0; i < FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES - 1;
	     ++i) {
		char c = address[i];

		if (i % 3 == 2) {
			if (c != ':')
				return false;
		} else {
			if (!((c >= '0' && c <= '9') ||
			      (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')))
				return false;
			nonzero |= c != '0';
		}
	}
	/* The all-zero address selects any available device. */
	return nonzero && !address[FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES - 1];
}

#endif
