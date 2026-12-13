/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "fplinux-pm-midp.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *compatible;
static size_t compatible_size;
static const char *inquiry;
static const char *inquiry_scan;
static const char *page;
static const char *page_scan;
static const char *devices_max;
char *midp_systemKey[] = { NULL };

FILE *__wrap_fopen(const char *path, const char *mode)
{
	(void)mode;
	assert(strcmp(path, "/proc/device-tree/compatible") == 0);
	if (!compatible)
		return NULL;
	return fmemopen((void *)compatible, compatible_size, "r");
}

void JVMSPI_SetSystemProperty(const char *key, const char *val)
{
	if (!strcmp(key, "bluetooth.connected.inquiry"))
		inquiry = val;
	else if (!strcmp(key, "bluetooth.connected.inquiry.scan"))
		inquiry_scan = val;
	else if (!strcmp(key, "bluetooth.connected.page"))
		page = val;
	else if (!strcmp(key, "bluetooth.connected.page.scan"))
		page_scan = val;
	else if (!strcmp(key, "bluetooth.connected.devices.max"))
		devices_max = val;
}

char *getSystemProperty(const char *key)
{
	(void)key;
	return NULL;
}
void setSystemProperty(const char *key, const char *v)
{
	(void)key;
	(void)v;
}
char *getLocalTimeZone(void)
{
	return NULL;
}
char *getLocalHostName(void)
{
	return NULL;
}
int storageInitialize(char *home, char *path)
{
	(void)home;
	(void)path;
	return 0;
}
void storageFinalize(void)
{
}
int initializeConfig(void)
{
	return 0;
}
void finalizeConfig(void)
{
}
int InitializeEvents(void)
{
	return 0;
}
void FinalizeEvents(void)
{
}
void midp_resetEvents(void)
{
}
int lcdlf_ui_init(void)
{
	return 0;
}
void lcdlf_ui_finalize(void)
{
}

static void check(const char *data, size_t length, bool expected)
{
	compatible = data;
	compatible_size = length;
	inquiry = inquiry_scan = page = page_scan = devices_max = NULL;
	assert(fplinux_pm_midp_init(NULL));
	if (expected) {
		assert(inquiry && !strcmp(inquiry, "true"));
		assert(inquiry_scan && !strcmp(inquiry_scan, "true"));
		assert(page && !strcmp(page, "true"));
		assert(page_scan && !strcmp(page_scan, "true"));
		assert(devices_max && !strcmp(devices_max, "3"));
	} else {
		assert(!inquiry);
		assert(!inquiry_scan);
		assert(!page);
		assert(!page_scan);
		assert(!devices_max);
	}
	fplinux_pm_midp_cleanup();
}

int main(void)
{
	static const char first[] = "nokia,ta-1618\0sprd,ums9117\0";
	static const char second[] = "sprd,ums9117\0nokia,ta-1618\0";
	static const char bq_first[] = "bq,2830l\0sprd,ums9117\0";
	static const char bq_second[] = "sprd,ums9117\0bq,2830l\0";
	static const char other[] = "inoi,244\0sprd,ums9117\0";
	static const char platform[] = "sprd,ums9117\0";
	static const char prefix[] = "nokia,ta-16180\0";
	static const char bq_prefix[] = "bq,2830l0\0";
	static const char incomplete[] = "nokia,ta-1618";
	static const char bq_incomplete[] = "bq,2830l";

	check(first, sizeof(first) - 1, true);
	check(second, sizeof(second) - 1, true);
	check(bq_first, sizeof(bq_first) - 1, true);
	check(bq_second, sizeof(bq_second) - 1, true);
	check(other, sizeof(other) - 1, false);
	check(platform, sizeof(platform) - 1, false);
	check(prefix, sizeof(prefix) - 1, false);
	check(bq_prefix, sizeof(bq_prefix) - 1, false);
	check(incomplete, sizeof(incomplete) - 1, false);
	check(bq_incomplete, sizeof(bq_incomplete) - 1, false);
	check(NULL, 0, false);
	puts("CONNECTED-PROPERTY pass");
	return 0;
}
