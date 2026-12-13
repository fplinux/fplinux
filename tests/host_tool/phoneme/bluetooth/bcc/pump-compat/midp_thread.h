/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TEST_PUMP_THREAD_H
#define TEST_PUMP_THREAD_H
#include "jvmspi.h"
#include "kni.h"
int midp_thread_wait(int signal, int descriptor, void *context);
void midp_thread_signal(int signal, int descriptor, int status);
void midp_thread_signal_list(JVMSPI_BlockedThreadInfo *threads, int count,
			     int signal, int descriptor, int status);
#endif
