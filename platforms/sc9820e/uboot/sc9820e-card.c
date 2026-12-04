// SPDX-License-Identifier: GPL-2.0-only
/* fplinux-check: package-embedded */
#include <common.h>
#include <libfdt.h>
#include <stdbool.h>
#include <u-boot/sha256.h>
#include <u-boot/zlib.h>

#include "fplinux-boot-session.h"
#include "fplinux-card-fit.h"
#include "fplinux-sc9820e-card.h"
#include "sc9820e-sd.h"

struct fit_component {
	const uint8_t *data;
	uint32_t bytes;
};

void fplinux_card_sha256_sum(const unsigned char *input, unsigned int length,
			     unsigned char *output, unsigned int chunk_size);

static int read_card_blocks(void *context, uint32_t lba, uint32_t blocks,
			    void *data)
{
	return sc9820e_sd_read(context, lba, data, blocks);
}

static void card_digest(const void *data, uint32_t bytes, uint8_t sum[32])
{
	fplinux_card_sha256_sum(data, bytes, sum, CHUNKSZ_SHA256);
}

static int load_fit(void *fit, uint32_t *bytes, char *slot)
{
	struct sc9820e_sd sd = { 0 };
	struct fplinux_card_fit_reader reader = {
		.context = &sd,
		.read = read_card_blocks,
		.digest = card_digest,
	};
	void *bounce_page = (void *)(uintptr_t)FPLINUX_CARD_DMA_ADDR;
	int ret, close_ret;

	ret = sc9820e_sd_open(&sd, bounce_page);
	if (!ret) {
		reader.blocks = sd.blocks;
		ret = fplinux_card_fit_load(
			&reader, fit, FPLINUX_CARD_FIT_BYTES, bytes, slot);
	}
	close_ret = sc9820e_sd_close(&sd);
	return ret ? ret : close_ret;
}

static bool all_zero(const uint8_t *bytes, size_t count)
{
	size_t i;

	for (i = 0; i < count; ++i)
		if (bytes[i])
			return false;
	return true;
}

static bool session_serial_matches(const uint8_t *record)
{
	static const char hex[] = "0123456789abcdef";
	static const char serial_key[] = "usb_serial=";
	const char *line =
		(const char *)record + FPLINUX_SESSION_USB_CONFIG_OFFSET;
	const char *end;
	uint8_t digest[FPLINUX_CARD_DIGEST_BYTES];
	char serial_line[sizeof(serial_key) - 1 + 32 + 1];
	size_t i;

	card_digest(record + FPLINUX_SESSION_ID_OFFSET,
		    FPLINUX_SESSION_ID_BYTES, digest);
	memcpy(serial_line, serial_key, sizeof(serial_key) - 1);
	for (i = 0; i < 16; ++i) {
		serial_line[sizeof(serial_key) - 1 + 2 * i] =
			hex[digest[i] >> 4];
		serial_line[sizeof(serial_key) + 2 * i] = hex[digest[i] & 0xf];
	}
	serial_line[sizeof(serial_line) - 1] = '\n';

	/* Structural validation guarantees newline-terminated, padded text. */
	for (; (end = strchr(line, '\n')) != NULL; line = end + 1) {
		if ((size_t)(end - line + 1) == sizeof(serial_line) &&
		    !memcmp(line, serial_line, sizeof(serial_line)))
			return true;
	}
	return false;
}

/* The early libfdt header check does not bound the strings or reservations. */
static bool fdt_valid(const void *tree, uint32_t bytes)
{
	const uint8_t *data = tree;
	uint32_t rsv, structure, structure_bytes, strings, strings_bytes;
	int offset = 0, next, depth = 0;
	bool root_seen = false;

	if (bytes < sizeof(struct fdt_header) || fdt_check_header(tree) ||
	    fdt_magic(tree) != FDT_MAGIC || fdt_version(tree) != 17 ||
	    fdt_totalsize(tree) != bytes)
		return false;
	rsv = fdt_off_mem_rsvmap(tree);
	structure = fdt_off_dt_struct(tree);
	structure_bytes = fdt_size_dt_struct(tree);
	strings = fdt_off_dt_strings(tree);
	strings_bytes = fdt_size_dt_strings(tree);
	if (rsv < sizeof(struct fdt_header) || rsv % 8 || structure < rsv ||
	    structure % FDT_TAGSIZE || strings < structure ||
	    structure_bytes > strings - structure || strings > bytes ||
	    !strings_bytes || strings_bytes > bytes - strings ||
	    data[strings + strings_bytes - 1])
		return false;
	for (; structure - rsv >= sizeof(struct fdt_reserve_entry);
	     rsv += sizeof(struct fdt_reserve_entry)) {
		if (all_zero(data + rsv, sizeof(struct fdt_reserve_entry)))
			break;
	}
	if (structure - rsv < sizeof(struct fdt_reserve_entry))
		return false;

	while ((uint32_t)offset < structure_bytes) {
		const fdt32_t *tag = fdt_offset_ptr(tree, offset, sizeof(*tag));

		if (!tag)
			return false;
		if (fdt32_to_cpu(*tag) == FDT_PROP) {
			const struct fdt_property *prop =
				fdt_offset_ptr(tree, offset, sizeof(*prop));

			if (!depth || !prop ||
			    fdt32_to_cpu(prop->len) >
				    structure_bytes - offset - sizeof(*prop) ||
			    fdt32_to_cpu(prop->nameoff) >= strings_bytes)
				return false;
		}
		switch (fdt_next_tag(tree, offset, &next)) {
		case FDT_BEGIN_NODE:
			if (!depth && (root_seen ||
				       data[structure + offset + FDT_TAGSIZE]))
				return false;
			root_seen = true;
			++depth;
			break;
		case FDT_END_NODE:
			if (--depth < 0)
				return false;
			break;
		case FDT_END:
			return root_seen && !depth && next >= 0 &&
			       (uint32_t)next == structure_bytes;
		}
		if (next <= offset || (uint32_t)next > structure_bytes)
			return false;
		offset = next;
	}
	return false;
}

static bool property_equals(const void *tree, int node, const char *name,
			    const void *expected, size_t bytes)
{
	const void *data;
	int length;

	data = fdt_getprop(tree, node, name, &length);
	return data && length >= 0 && (size_t)length == bytes &&
	       !memcmp(data, expected, bytes);
}

static bool property_is_string(const void *tree, int node, const char *name,
			       const char *value)
{
	return property_equals(tree, node, name, value, strlen(value) + 1);
}

static bool property_is_cell(const void *tree, int node, const char *name,
			     uint32_t value)
{
	fdt32_t cell = cpu_to_fdt32(value);

	return property_equals(tree, node, name, &cell, sizeof(cell));
}

static int exact_subnode(const void *tree, int parent, const char *name)
{
	int node = fdt_subnode_offset(tree, parent, name);
	const char *actual;

	if (node < 0)
		return node;
	actual = fdt_get_name(tree, node, NULL);
	return actual && !strcmp(actual, name) ? node : -EINVAL;
}

static bool component_valid(const void *fit, uint32_t fit_bytes, int node,
			    struct fit_component *component)
{
	const uint8_t *data, *digest;
	uint8_t actual[FPLINUX_CARD_DIGEST_BYTES];
	int length, digest_length, hash;

	if (fdt_getprop(fit, node, "data-offset", NULL) ||
	    fdt_getprop(fit, node, "data-position", NULL) ||
	    fdt_getprop(fit, node, "data-size", NULL))
		return false;
	data = fdt_getprop(fit, node, "data", &length);
	if (!data || length <= 0 || data < (const uint8_t *)fit ||
	    (size_t)(data - (const uint8_t *)fit) >= fit_bytes ||
	    (uint32_t)length > fit_bytes - (data - (const uint8_t *)fit))
		return false;
	hash = exact_subnode(fit, node, "hash");
	if (hash < 0 || fdt_getprop(fit, hash, "ignore", NULL) ||
	    !property_is_string(fit, hash, "algo", "sha256"))
		return false;
	digest = fdt_getprop(fit, hash, "value", &digest_length);
	if (!digest || digest_length != sizeof(actual))
		return false;
	card_digest(data, length, actual);
	if (memcmp(digest, actual, sizeof(actual)))
		return false;
	component->data = data;
	component->bytes = length;
	return true;
}

static bool select_fit(const void *fit, uint32_t bytes,
		       struct fit_component *kernel, struct fit_component *dtb,
		       struct fit_component *ramdisk)
{
	int images, configs, config, kernel_node, dtb_node, ramdisk_node;

	if (!fdt_valid(fit, bytes) ||
	    !property_is_cell(fit, 0, "#address-cells", 1))
		return false;
	images = exact_subnode(fit, 0, "images");
	configs = exact_subnode(fit, 0, "configurations");
	if (images < 0 || configs < 0 ||
	    !property_is_string(fit, configs, "default", FPLINUX_CARD_TARGET))
		return false;
	config = exact_subnode(fit, configs, FPLINUX_CARD_TARGET);
	if (config < 0 ||
	    !property_is_string(fit, config, "kernel", "kernel") ||
	    !property_is_string(fit, config, "fdt", "fdt") ||
	    !property_is_string(fit, config, "ramdisk", "ramdisk") ||
	    fdt_getprop(fit, config, "loadables", NULL) ||
	    fdt_getprop(fit, config, "fpga", NULL))
		return false;

	kernel_node = exact_subnode(fit, images, "kernel");
	dtb_node = exact_subnode(fit, images, "fdt");
	ramdisk_node = exact_subnode(fit, images, "ramdisk");
	if (kernel_node < 0 || dtb_node < 0 || ramdisk_node < 0 ||
	    !property_is_string(fit, kernel_node, "type", "kernel") ||
	    !property_is_string(fit, kernel_node, "arch", "arm") ||
	    !property_is_string(fit, kernel_node, "os", "linux") ||
	    !property_is_string(fit, kernel_node, "compression", "gzip") ||
	    !property_is_cell(fit, kernel_node, "load",
			      FPLINUX_CARD_KERNEL_LOAD) ||
	    !property_is_cell(fit, kernel_node, "entry",
			      FPLINUX_CARD_KERNEL_LOAD) ||
	    !property_is_string(fit, dtb_node, "type", "flat_dt") ||
	    !property_is_string(fit, dtb_node, "arch", "arm") ||
	    !property_is_string(fit, dtb_node, "compression", "none") ||
	    !property_is_cell(fit, dtb_node, "load", FPLINUX_CARD_FDT_ADDR) ||
	    fdt_getprop(fit, dtb_node, "entry", NULL) ||
	    !property_is_string(fit, ramdisk_node, "type", "ramdisk") ||
	    !property_is_string(fit, ramdisk_node, "arch", "arm") ||
	    !property_is_string(fit, ramdisk_node, "os", "linux") ||
	    !property_is_string(fit, ramdisk_node, "compression", "none") ||
	    fdt_getprop(fit, ramdisk_node, "load", NULL) ||
	    fdt_getprop(fit, ramdisk_node, "entry", NULL))
		return false;

	return component_valid(fit, bytes, kernel_node, kernel) &&
	       component_valid(fit, bytes, dtb_node, dtb) &&
	       component_valid(fit, bytes, ramdisk_node, ramdisk);
}

static bool recipe_valid(const void *dtb, int chosen)
{
	const uint8_t *recipe;
	int length;
	size_t i;

	recipe = fdt_getprop(dtb, chosen, "fplinux,boot-recipe", &length);
	if (!recipe || length != FPLINUX_CARD_DIGEST_DIGITS + 1 ||
	    recipe[length - 1])
		return false;
	for (i = 0; i < FPLINUX_CARD_DIGEST_DIGITS; ++i)
		if (fplinux_card_hex_digit(recipe[i]) < 0)
			return false;
	return true;
}

static bool prepare_dtb(const struct fit_component *source,
			const uint8_t *record, char slot,
			uint32_t ramdisk_bytes)
{
	static const struct {
		const char *path, *name;
		uint32_t offset, bytes;
	} fields[] = {
		{ "/chosen", "rng-seed", FPLINUX_SESSION_SEED_OFFSET,
		  FPLINUX_SESSION_SEED_BYTES },
		{ "/fplinux-session", "fplinux,session-id",
		  FPLINUX_SESSION_ID_OFFSET, FPLINUX_SESSION_ID_BYTES },
		{ "/fplinux-session", "fplinux,ssh-client-key",
		  FPLINUX_SESSION_CLIENT_KEY_OFFSET,
		  FPLINUX_SESSION_CLIENT_KEY_BYTES },
		{ "/fplinux-session", "fplinux,usb-session",
		  FPLINUX_SESSION_USB_CONFIG_OFFSET,
		  FPLINUX_SESSION_USB_CONFIG_BYTES },
	};
	void *dtb = (void *)(uintptr_t)FPLINUX_CARD_FDT_ADDR;
	fdt32_t rd_start = cpu_to_fdt32(FPLINUX_CARD_RAMDISK_ADDR);
	fdt32_t rd_end =
		cpu_to_fdt32(FPLINUX_CARD_RAMDISK_ADDR + ramdisk_bytes);
	char slot_name[] = { slot, '\0' };
	int chosen, node, length;
	size_t i;

	if (source->bytes > FPLINUX_CARD_FDT_BYTES ||
	    !fdt_valid(source->data, source->bytes) ||
	    !property_is_cell(source->data, 0, "#address-cells", 1))
		return false;
	/* Inline FIT data need not be aligned for libfdt's 64-bit reservations. */
	memcpy(dtb, source->data, source->bytes);
	if (fdt_open_into(dtb, dtb, FPLINUX_CARD_FDT_BYTES))
		return false;
	chosen = fdt_path_offset(dtb, "/chosen");
	if (chosen < 0 || !recipe_valid(dtb, chosen))
		return false;
	for (i = 0; i < ARRAY_SIZE(fields); ++i) {
		node = fdt_path_offset(dtb, fields[i].path);
		if (node < 0 ||
		    !fdt_getprop(dtb, node, fields[i].name, &length) ||
		    length < 0 || (uint32_t)length != fields[i].bytes ||
		    fdt_setprop(dtb, node, fields[i].name,
				record + fields[i].offset, fields[i].bytes))
			return false;
	}
	return !fdt_setprop(dtb, chosen, "linux,initrd-start", &rd_start,
			    sizeof(rd_start)) &&
	       !fdt_setprop(dtb, chosen, "linux,initrd-end", &rd_end,
			    sizeof(rd_end)) &&
	       !fdt_setprop(dtb, chosen, "fplinux,slot", slot_name,
			    sizeof(slot_name)) &&
	       !fdt_setprop(dtb, chosen, "fplinux,boot-entry", "usb",
			    sizeof("usb")) &&
	       !fdt_pack(dtb);
}

static bool unpack_kernel(const struct fit_component *kernel, uint32_t *bytes)
{
	z_stream stream = {
		.next_in = (uint8_t *)kernel->data,
		.avail_in = kernel->bytes,
		.next_out = (void *)(uintptr_t)FPLINUX_CARD_KERNEL_STAGE,
		.avail_out = FPLINUX_CARD_KERNEL_BYTES,
	};
	int result;

	/* Decode one bounded gzip member, including its checksum and trailer. */
	if (inflateInit2(&stream, MAX_WBITS + 16) != Z_OK)
		return false;
	result = inflate(&stream, Z_FINISH);
	inflateEnd(&stream);
	if (result != Z_STREAM_END || stream.avail_in || !stream.total_out ||
	    stream.total_out > FPLINUX_CARD_KERNEL_BYTES)
		return false;
	*bytes = stream.total_out;
	return true;
}

void sc9820e_card_boot(void)
{
	const uint8_t *record =
		(const void *)(uintptr_t)FPLINUX_CARD_SESSION_ADDR;
	void *fit = (void *)(uintptr_t)FPLINUX_CARD_FIT_ADDR;
	void *ramdisk = (void *)(uintptr_t)FPLINUX_CARD_RAMDISK_ADDR;
	void (*entry)(uint32_t) =
		(void (*)(uint32_t))(uintptr_t)FPLINUX_CARD_ENTRY_ADDR;
	struct fit_component kernel, dtb, initramfs;
	uint32_t fit_bytes = 0, kernel_bytes;
	char slot = '\0';

	if (fplinux_session_validate(record, FPLINUX_SESSION_BYTES) !=
		    FPLINUX_SESSION_OK ||
	    fplinux_session_le32(record + FPLINUX_SESSION_FLAGS_OFFSET) != 0 ||
	    !session_serial_matches(record) ||
	    load_fit(fit, &fit_bytes, &slot) ||
	    !select_fit(fit, fit_bytes, &kernel, &dtb, &initramfs) ||
	    initramfs.bytes > FPLINUX_CARD_RAMDISK_BYTES ||
	    initramfs.bytes > (~(uint32_t)0 - FPLINUX_CARD_RAMDISK_ADDR) ||
	    !prepare_dtb(&dtb, record, slot, initramfs.bytes) ||
	    !unpack_kernel(&kernel, &kernel_bytes))
		hang();

	memcpy(ramdisk, initramfs.data, initramfs.bytes);
	entry(kernel_bytes);
	hang();
}
