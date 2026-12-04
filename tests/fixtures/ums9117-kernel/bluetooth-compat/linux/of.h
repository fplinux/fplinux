/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_TEST_BLUETOOTH_OF_H
#define FPLINUX_TEST_BLUETOOTH_OF_H

#include <linux/types.h>

struct device_node;
struct device_node *of_find_node_by_path(const char *path);
int of_property_read_u32(const struct device_node *node, const char *name,
			 u32 *value);
void of_node_put(struct device_node *node);

#endif
