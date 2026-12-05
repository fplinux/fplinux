/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdlib.h>
#include <string.h>

int __real_setenv(const char *name, const char *value, int overwrite);
int __wrap_setenv(const char *name, const char *value, int overwrite);

int __wrap_setenv(const char *name, const char *value, int overwrite)
{
	if (getenv("TERMINAL_TEST_SETUP_ERROR") && !strcmp(name, "TERM")) {
		errno = EACCES;
		return -1;
	}
	return __real_setenv(name, value, overwrite);
}
