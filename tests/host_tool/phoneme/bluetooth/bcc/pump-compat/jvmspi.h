/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TEST_PUMP_JVMSPI_H
#define TEST_PUMP_JVMSPI_H
#include <stddef.h>
typedef struct {
	void *reentry_data;
	size_t reentry_data_size;
	int thread_id;
} JVMSPI_BlockedThreadInfo;
#endif
