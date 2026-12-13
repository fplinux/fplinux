/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
#include "fplinux-pm-address.h"

#include <stddef.h>

static int hex_value(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

int fplinux_pm_address_parse(const char *text, uint8_t address[6])
{
	char digits[12];
	size_t used = 0;

	if (!text || !address)
		return -1;
	for (const char *at = text; *at; ++at) {
		if (*at == ':' || *at == '-' || *at == ' ' || *at == '\t')
			continue;
		if (hex_value(*at) < 0 || used == sizeof(digits))
			return -1;
		digits[used++] = *at;
	}
	if (used != sizeof(digits))
		return -1;
	for (size_t i = 0; i < 6; ++i) {
		int high = hex_value(digits[i * 2]);
		int low = hex_value(digits[i * 2 + 1]);

		if (high < 0 || low < 0)
			return -1;
		address[5 - i] = (uint8_t)((high << 4) | low);
	}
	return 0;
}

int fplinux_pm_address_text(const uint8_t address[6], char text[13])
{
	static const char hex[] = "0123456789ABCDEF";

	if (!address || !text)
		return -1;
	for (size_t i = 0; i < 6; ++i) {
		uint8_t value = address[5 - i];

		text[i * 2] = hex[value >> 4];
		text[i * 2 + 1] = hex[value & 0x0f];
	}
	text[12] = '\0';
	return 0;
}
