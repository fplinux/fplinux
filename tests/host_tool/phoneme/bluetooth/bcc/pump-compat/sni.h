/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TEST_PUMP_SNI_H
#define TEST_PUMP_SNI_H
#include "kni.h"
#define SNI_STRING_ARRAY 0
#define SNI_NewArray(type, size, handle) \
	((void)(type), (void)(size), (handle) = NULL)
#endif
