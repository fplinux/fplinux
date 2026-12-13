/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_NAME_UTF8_H
#define FPLINUX_NAME_UTF8_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Converts standard UTF-8 to UTF-16 code units.  A four-byte sequence becomes
 * a surrogate pair, so the result can be passed to KNI_NewString instead of
 * the modified-UTF-8-only KNI_NewStringUTF.
 *
 * Returns false for malformed input, a missing output buffer or a result
 * longer than capacity.  On success *units receives the number of UTF-16
 * units written.  The output is not NUL-terminated.
 */
bool fplinux_name_utf8_to_utf16(const char *text, uint16_t *out,
				size_t capacity, size_t *units);

#endif
