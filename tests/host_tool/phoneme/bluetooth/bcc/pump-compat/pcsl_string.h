/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TEST_PUMP_PCSL_STRING_H
#define TEST_PUMP_PCSL_STRING_H
#include "kni.h"
#define PCSL_STRING_OK 0
int pcsl_utf16_convert_to_utf8(const jchar *input, jsize length, jbyte *output,
			       size_t capacity, jsize *written);
#endif
