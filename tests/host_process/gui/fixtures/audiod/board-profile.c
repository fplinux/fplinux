// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

FILE *__real_fopen(const char *path, const char *mode);

FILE *__wrap_fopen(const char *path, const char *mode)
{
	const char *profile = getenv("FPLINUX_AUDIOD_TEST_PROFILE");

	if (profile && !strcmp(path, "/usr/share/fplinux/audiod.cbor"))
		path = profile;
	return __real_fopen(path, mode);
}
