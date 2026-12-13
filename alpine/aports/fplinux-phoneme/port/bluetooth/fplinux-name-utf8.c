/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
#include "fplinux-name-utf8.h"

#include <limits.h>
#include <string.h>

#include <pcsl_string.h>

bool fplinux_name_utf8_to_utf16(const char *text, uint16_t *out,
				size_t capacity, size_t *units)
{
	jsize converted = 0;

	if (!text || !out || capacity == 0 || capacity > INT_MAX)
		return false;
	if (pcsl_utf8_convert_to_utf16((const jbyte *)text, (jsize)strlen(text),
				       (jchar *)out, (jsize)capacity,
				       &converted) != PCSL_STRING_OK)
		return false;
	if (units)
		*units = (size_t)converted;
	return true;
}
