/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LCM_HOST_OF_H
#define LCM_HOST_OF_H

#include <linux/types.h>

struct of_device_id {
	char name[32];
	char type[32];
	char compatible[128];
	const void *data;
};

struct device_node;
int of_property_read_u32_array(const struct device_node *node, const char *name,
			       u32 *values, size_t count);

#endif
