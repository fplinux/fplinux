// SPDX-License-Identifier: GPL-2.0-only
#include <linux/init.h>
#include <linux/of.h>
#include <linux/panic.h>
#include <linux/slab.h>
#include <linux/string.h>

static struct property *__init fplinux_disabled_property(void)
{
	struct property *status;

	status = kzalloc_obj(*status, GFP_KERNEL);
	if (!status)
		return NULL;
	status->name = kstrdup("status", GFP_KERNEL);
	status->value = kstrdup("disabled", GFP_KERNEL);
	status->length = sizeof("disabled");
	if (!status->name || !status->value) {
		kfree(status->name);
		kfree(status->value);
		kfree(status);
		return NULL;
	}
	return status;
}

/*
 * Run before OF platform population and therefore before buses, including
 * the PMIC MFD, create devices from their children.
 */
static int __init fplinux_ram_gate(void)
{
	struct device_node *node;
	struct property *property;
	u32 features, purpose;
	int ret;

	node = of_find_node_by_path("/fplinux-session");
	property = of_find_property(node, "fplinux,features", NULL);
	if (!property || property->length != sizeof(__be32) ||
	    of_property_read_u32(node, "fplinux,features", &features) ||
	    (features & ~0xfU))
		panic("FPLinux: invalid session features");
	property = of_find_property(node, "fplinux,boot-purpose", NULL);
	if (!property || property->length != sizeof(__be32) ||
	    of_property_read_u32(node, "fplinux,boot-purpose", &purpose) ||
	    purpose > 1 || (purpose && features))
		panic("FPLinux: invalid boot purpose");
	of_node_put(node);

	for_each_of_allnodes(node) {
		struct property *status;
		u32 required;
		bool any = false;

		property = of_find_property(node, "fplinux,required-features",
					    NULL);
		if (!property) {
			property = of_find_property(
				node, "fplinux,required-any-feature", NULL);
			any = true;
		}
		if (!property)
			continue;
		if (property->length != sizeof(__be32) ||
		    of_property_read_u32(node, property->name, &required) ||
		    !required || (required & ~0xfU))
			panic("FPLinux: invalid feature requirement for %pOF",
			      node);
		if (any ? (features & required) :
			  ((features & required) == required))
			continue;

		status = fplinux_disabled_property();
		if (!status)
			panic("FPLinux: cannot disable %pOF", node);
		ret = of_update_property(node, status);
		if (ret || of_device_is_available(node))
			panic("FPLinux: cannot disable %pOF", node);
	}

	return 0;
}
pure_initcall(fplinux_ram_gate);
