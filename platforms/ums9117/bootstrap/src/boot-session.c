// SPDX-License-Identifier: GPL-2.0-only
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "boot-session.h"
#include "bootstrap.h"
#include "fplinux-boot-session.h"

#if FPLINUX_SESSION_ID_BYTES != FPLINUX_HANDOFF_SESSION_ID_BYTES
#error "Bootstrap session and handoff identifier lengths must match"
#endif

#define FPLINUX_DTB_RNG_SEED_MARKER 0xa1U
#define FPLINUX_DTB_CLIENT_KEY_MARKER 0xb2U
#define FPLINUX_DTB_SESSION_ID_MARKER 0xc3U
#define FPLINUX_DTB_USB_CONFIG_MARKER 0xd4U
#define FPLINUX_DTB_INITRD_START_MARKER 0xe5U
#define FPLINUX_DTB_INITRD_END_MARKER 0xf6U

#define FPLINUX_NEWC_HEADER_BYTES 110U

extern unsigned char fplinux_session_start[];
extern unsigned char fplinux_session_end[];

static void write_be32(unsigned char *destination, uint32_t value)
{
	destination[0] = (unsigned char)(value >> 24);
	destination[1] = (unsigned char)(value >> 16);
	destination[2] = (unsigned char)(value >> 8);
	destination[3] = (unsigned char)value;
}

static uint32_t read_be32(const unsigned char *source)
{
	return ((uint32_t)source[0] << 24) | ((uint32_t)source[1] << 16) |
	       ((uint32_t)source[2] << 8) | source[3];
}

/* Locate the fixed property by node and name, never by its common zero bytes. */
static unsigned char *session_property(unsigned char *tree, size_t bytes,
				       const char *property)
{
	size_t property_bytes = strlen(property) + 1;
	size_t pos, end, strings, strings_end;
	unsigned int depth = 0;
	int session_node = 0;
	unsigned char *found = NULL;

	if (bytes < 40 || read_be32(tree) != 0xd00dfeedU ||
	    read_be32(tree + 4) != bytes)
		return NULL;
	pos = read_be32(tree + 8);
	strings = read_be32(tree + 12);
	if (pos > bytes || read_be32(tree + 36) > bytes - pos ||
	    strings > bytes || read_be32(tree + 32) > bytes - strings)
		return NULL;
	end = pos + read_be32(tree + 36);
	strings_end = strings + read_be32(tree + 32);
	while (pos <= end && end - pos >= 4) {
		uint32_t token = read_be32(tree + pos);

		pos += 4;
		if (token == 1) {
			size_t start = pos;

			while (pos < end && tree[pos])
				++pos;
			if (pos == end)
				return NULL;
			if (depth == 1 && pos - start == 15 &&
			    memcmp(tree + start, "fplinux-session", 15) == 0)
				session_node = 1;
			++depth;
			pos = (pos + 4U) & ~(size_t)3U;
		} else if (token == 2) {
			if (!depth)
				return NULL;
			if (depth == 2)
				session_node = 0;
			--depth;
		} else if (token == 3) {
			uint32_t length, name;

			if (end - pos < 8)
				return NULL;
			length = read_be32(tree + pos);
			name = read_be32(tree + pos + 4);
			pos += 8;
			if (length > end - pos || name >= strings_end - strings)
				return NULL;
			if (session_node && depth == 2 &&
			    property_bytes <= strings_end - strings - name &&
			    memcmp(tree + strings + name, property,
				   property_bytes) == 0) {
				if (found || length != 4 ||
				    read_be32(tree + pos) != 0)
					return NULL;
				found = tree + pos;
			}
			pos = (pos + length + 3U) & ~(size_t)3U;
		} else if (token == 4) {
			continue;
		} else if (token == 9) {
			return depth == 0 ? found : NULL;
		} else {
			return NULL;
		}
		if (pos > end)
			return NULL;
	}
	return NULL;
}

int ums9117_boot_session_set_features(unsigned char *tree, size_t tree_bytes,
				      uint32_t flags)
{
	unsigned char *features =
		session_property(tree, tree_bytes, "fplinux,features");
	unsigned char *purpose =
		session_property(tree, tree_bytes, "fplinux,boot-purpose");

	if (!features || !purpose ||
	    (flags &
	     ~(FPLINUX_SESSION_FEATURES_MASK | FPLINUX_SESSION_READER)) ||
	    ((flags & FPLINUX_SESSION_READER) &&
	     (flags & FPLINUX_SESSION_FEATURES_MASK)))
		return 0;
	write_be32(features, flags & FPLINUX_SESSION_FEATURES_MASK);
	write_be32(purpose, !!(flags & FPLINUX_SESSION_READER));
	return 1;
}

static int bytes_are_zero(const unsigned char *bytes, size_t count)
{
	size_t index;

	for (index = 0; index < count; ++index) {
		if (bytes[index] != 0)
			return 0;
	}
	return 1;
}

static int find_run_once(unsigned char *bytes, size_t count,
			 unsigned char value, size_t run, unsigned char **match)
{
	size_t found = 0;
	size_t offset;
	size_t index;

	if (run == 0 || count < run)
		return 0;
	for (offset = 0; offset <= count - run; ++offset) {
		for (index = 0; index < run; ++index) {
			if (bytes[offset + index] != value)
				break;
		}
		if (index != run)
			continue;
		*match = bytes + offset;
		if (++found > 1)
			return 0;
	}
	return found == 1;
}

static int bytes_appear_once(unsigned char *bytes, size_t count,
			     const unsigned char *needle, size_t needle_bytes)
{
	size_t found = 0;
	size_t offset;

	if (needle_bytes == 0 || count < needle_bytes)
		return 0;
	for (offset = 0; offset <= count - needle_bytes; ++offset) {
		if (memcmp(bytes + offset, needle, needle_bytes) != 0)
			continue;
		if (++found > 1)
			return 0;
	}
	return found == 1;
}

int ums9117_boot_session_set_initrd(unsigned char *tree, size_t tree_bytes,
				    uint32_t start, uint32_t end)
{
	static const unsigned char start_name[] = "linux,initrd-start";
	static const unsigned char end_name[] = "linux,initrd-end";
	unsigned char *start_marker;
	unsigned char *end_marker;

	if ((start == 0) != (end == 0) || (start != 0 && end <= start) ||
	    !find_run_once(tree, tree_bytes, FPLINUX_DTB_INITRD_START_MARKER,
			   sizeof(uint32_t), &start_marker) ||
	    !find_run_once(tree, tree_bytes, FPLINUX_DTB_INITRD_END_MARKER,
			   sizeof(uint32_t), &end_marker) ||
	    !bytes_appear_once(tree, tree_bytes, start_name,
			       sizeof(start_name)) ||
	    !bytes_appear_once(tree, tree_bytes, end_name, sizeof(end_name)))
		return 0;
	write_be32(start_marker, start);
	write_be32(end_marker, end);
	return 1;
}

static int read_newc_hex32(const unsigned char *text, uint32_t *value)
{
	uint32_t result = 0;
	unsigned index;
	unsigned digit;

	for (index = 0; index < 8; ++index) {
		digit = text[index];
		if (digit >= '0' && digit <= '9')
			digit -= '0';
		else if (digit >= 'a' && digit <= 'f')
			digit = digit - 'a' + 10;
		else if (digit >= 'A' && digit <= 'F')
			digit = digit - 'A' + 10;
		else
			return 0;
		result = (result << 4) | digit;
	}
	*value = result;
	return 1;
}

static int device_data_archive_valid(const unsigned char *archive, size_t bytes)
{
	static const unsigned char trailer[] = "TRAILER!!!";
	const unsigned char *name;
	size_t offset = 0;
	uint32_t name_bytes;
	uint32_t file_bytes;
	uint32_t fields[13];

	while (bytes - offset >= FPLINUX_NEWC_HEADER_BYTES) {
		unsigned int i;

		if (memcmp(archive + offset, "070701", 6) != 0)
			return 0;
		for (i = 0; i < 13; ++i)
			if (!read_newc_hex32(archive + offset + 6 + i * 8,
					     &fields[i]))
				return 0;
		file_bytes = fields[6];
		name_bytes = fields[11];
		offset += FPLINUX_NEWC_HEADER_BYTES;
		if (name_bytes == 0 || name_bytes > bytes - offset)
			return 0;
		name = archive + offset;
		if (name[name_bytes - 1] != 0)
			return 0;
		for (i = 0; i + 1 < name_bytes; ++i)
			if (name[i] == 0)
				return 0;
		offset = (offset + name_bytes + 3U) & ~(size_t)3U;
		if (offset > bytes || file_bytes > bytes - offset)
			return 0;
		if (name_bytes == sizeof(trailer) &&
		    memcmp(name, trailer, sizeof(trailer)) == 0)
			return file_bytes == 0 &&
			       bytes_are_zero(archive + offset, bytes - offset);
		offset = (offset + file_bytes + 3U) & ~(size_t)3U;
		if (offset > bytes)
			return 0;
	}
	return 0;
}

enum ums9117_bootstrap_device_data_status
ums9117_boot_session_load_device_data(unsigned char *arena, size_t arena_bytes,
				      unsigned char **destination,
				      size_t *bytes)
{
	FILE *stream = fopen("device-data.cpio", "rb");
	unsigned char *data = NULL;
	size_t aligned_bytes;
	long file_bytes;
	enum ums9117_bootstrap_device_data_status status =
		UMS9117_BOOTSTRAP_DEVICE_DATA_READ;

	*destination = NULL;
	*bytes = 0;
	if (stream == NULL)
		return UMS9117_BOOTSTRAP_DEVICE_DATA_OK;
	if (fseek(stream, 0, SEEK_END) != 0)
		goto out;
	file_bytes = ftell(stream);
	if (file_bytes < 0)
		goto out;
	status = UMS9117_BOOTSTRAP_DEVICE_DATA_SIZE;
	if ((size_t)file_bytes < FPLINUX_NEWC_HEADER_BYTES ||
	    (size_t)file_bytes > arena_bytes)
		goto out;
	aligned_bytes = ((size_t)file_bytes + 3U) & ~(size_t)3U;
	if (aligned_bytes > arena_bytes)
		goto out;
	/* Keep the loaded capsule immediately below the separate device tree. */
	data = arena + arena_bytes - aligned_bytes;
	status = UMS9117_BOOTSTRAP_DEVICE_DATA_READ;
	if (fseek(stream, 0, SEEK_SET) != 0 ||
	    fread(data, 1, (size_t)file_bytes, stream) != (size_t)file_bytes)
		goto out;
	status = device_data_archive_valid(data, (size_t)file_bytes) ?
			 UMS9117_BOOTSTRAP_DEVICE_DATA_OK :
			 UMS9117_BOOTSTRAP_DEVICE_DATA_FORMAT;
out:
	if (fclose(stream) != 0)
		status = UMS9117_BOOTSTRAP_DEVICE_DATA_READ;
	if (status == UMS9117_BOOTSTRAP_DEVICE_DATA_OK) {
		*destination = data;
		*bytes = (size_t)file_bytes;
	}
	return status;
}

const char *ums9117_bootstrap_device_data_error(
	enum ums9117_bootstrap_device_data_status status)
{
	switch (status) {
	case UMS9117_BOOTSTRAP_DEVICE_DATA_SIZE:
		return "DEVICE DATA SIZE";
	case UMS9117_BOOTSTRAP_DEVICE_DATA_READ:
		return "DEVICE DATA READ";
	case UMS9117_BOOTSTRAP_DEVICE_DATA_FORMAT:
		return "DEVICE DATA FORMAT";
	case UMS9117_BOOTSTRAP_DEVICE_DATA_OK:
	default:
		return "DEVICE DATA UNKNOWN";
	}
}

static void clear_session_record(unsigned char *record)
{
	volatile unsigned char *bytes = record;
	size_t index;

	for (index = 0; index < FPLINUX_SESSION_BYTES; ++index)
		bytes[index] = 0;
	ums9117_bootstrap_flush_dcache_range(record, FPLINUX_SESSION_BYTES);
}

static enum ums9117_bootstrap_session_status
session_record_status(const unsigned char *record, size_t record_bytes)
{
	if (((uintptr_t)record & 63U) != 0)
		return UMS9117_BOOTSTRAP_SESSION_LAYOUT;
	switch (fplinux_session_validate(record, record_bytes)) {
	case FPLINUX_SESSION_OK:
		return UMS9117_BOOTSTRAP_SESSION_OK;
	case FPLINUX_SESSION_BAD_EXTENT:
		return UMS9117_BOOTSTRAP_SESSION_LAYOUT;
	case FPLINUX_SESSION_BAD_MAGIC:
		return UMS9117_BOOTSTRAP_SESSION_MAGIC;
	case FPLINUX_SESSION_BAD_SIZE:
		return UMS9117_BOOTSTRAP_SESSION_SIZE;
	case FPLINUX_SESSION_BAD_CRC:
		return UMS9117_BOOTSTRAP_SESSION_CRC;
	case FPLINUX_SESSION_BAD_RESERVED:
		return UMS9117_BOOTSTRAP_SESSION_RESERVED;
	case FPLINUX_SESSION_BAD_ID:
		return UMS9117_BOOTSTRAP_SESSION_ID;
	case FPLINUX_SESSION_BAD_SEED:
		return UMS9117_BOOTSTRAP_SESSION_SEED;
	case FPLINUX_SESSION_BAD_CLIENT_KEY:
		return UMS9117_BOOTSTRAP_SESSION_CLIENT_KEY;
	case FPLINUX_SESSION_BAD_USB_CONFIG:
		return UMS9117_BOOTSTRAP_SESSION_USB_CONFIG;
	}
	return UMS9117_BOOTSTRAP_SESSION_LAYOUT;
}

enum ums9117_bootstrap_session_status ums9117_boot_session_copy_to_dtb(
	const unsigned char *record, size_t record_bytes, unsigned char *tree,
	size_t tree_bytes, uint8_t session_id[FPLINUX_HANDOFF_SESSION_ID_BYTES])
{
	static const unsigned char rng_seed_name[] = "rng-seed";
	static const unsigned char client_key_name[] = "fplinux,ssh-client-key";
	static const unsigned char session_id_name[] = "fplinux,session-id";
	static const unsigned char usb_config_name[] = "fplinux,usb-session";
	unsigned char *seed_marker;
	unsigned char *client_key_marker;
	unsigned char *session_id_marker;
	unsigned char *usb_config_marker;
	enum ums9117_bootstrap_session_status status;

	if (session_id == NULL)
		return UMS9117_BOOTSTRAP_SESSION_OUTPUT;
	status = session_record_status(record, record_bytes);
	if (status != UMS9117_BOOTSTRAP_SESSION_OK)
		return status;

	if (!find_run_once(tree, tree_bytes, FPLINUX_DTB_RNG_SEED_MARKER,
			   FPLINUX_SESSION_SEED_BYTES, &seed_marker) ||
	    !find_run_once(tree, tree_bytes, FPLINUX_DTB_CLIENT_KEY_MARKER,
			   FPLINUX_SESSION_CLIENT_KEY_BYTES,
			   &client_key_marker) ||
	    !find_run_once(tree, tree_bytes, FPLINUX_DTB_SESSION_ID_MARKER,
			   FPLINUX_SESSION_ID_BYTES, &session_id_marker) ||
	    !find_run_once(tree, tree_bytes, FPLINUX_DTB_USB_CONFIG_MARKER,
			   FPLINUX_SESSION_USB_CONFIG_BYTES,
			   &usb_config_marker) ||
	    !bytes_appear_once(tree, tree_bytes, rng_seed_name,
			       sizeof(rng_seed_name)) ||
	    !bytes_appear_once(tree, tree_bytes, client_key_name,
			       sizeof(client_key_name)) ||
	    !bytes_appear_once(tree, tree_bytes, session_id_name,
			       sizeof(session_id_name)) ||
	    !bytes_appear_once(tree, tree_bytes, usb_config_name,
			       sizeof(usb_config_name)))
		return UMS9117_BOOTSTRAP_SESSION_DTB;

	memcpy(seed_marker, record + FPLINUX_SESSION_SEED_OFFSET,
	       FPLINUX_SESSION_SEED_BYTES);
	memcpy(client_key_marker, record + FPLINUX_SESSION_CLIENT_KEY_OFFSET,
	       FPLINUX_SESSION_CLIENT_KEY_BYTES);
	memcpy(session_id_marker, record + FPLINUX_SESSION_ID_OFFSET,
	       FPLINUX_SESSION_ID_BYTES);
	memcpy(usb_config_marker, record + FPLINUX_SESSION_USB_CONFIG_OFFSET,
	       FPLINUX_SESSION_USB_CONFIG_BYTES);
	memcpy(session_id, record + FPLINUX_SESSION_ID_OFFSET,
	       FPLINUX_HANDOFF_SESSION_ID_BYTES);
	return UMS9117_BOOTSTRAP_SESSION_OK;
}

enum ums9117_bootstrap_session_status
ums9117_bootstrap_session_mode(uint32_t *flags)
{
	uintptr_t start = (uintptr_t)fplinux_session_start;
	uintptr_t end = (uintptr_t)fplinux_session_end;
	size_t record_bytes = end < start ? 0 : (size_t)(end - start);
	enum ums9117_bootstrap_session_status status;

	if (!flags)
		return UMS9117_BOOTSTRAP_SESSION_OUTPUT;
	status = session_record_status(fplinux_session_start, record_bytes);
	if (status != UMS9117_BOOTSTRAP_SESSION_OK)
		return status;
	*flags = fplinux_session_le32(fplinux_session_start +
				      FPLINUX_SESSION_FLAGS_OFFSET);
	return UMS9117_BOOTSTRAP_SESSION_OK;
}

enum ums9117_bootstrap_session_status ums9117_bootstrap_personalize_dtb(
	uint32_t destination, size_t bytes,
	uint8_t session_id[FPLINUX_HANDOFF_SESSION_ID_BYTES],
	uint32_t *session_flags)
{
	unsigned char *record = fplinux_session_start;
	unsigned char *tree = (unsigned char *)(uintptr_t)destination;
	uintptr_t start = (uintptr_t)fplinux_session_start;
	uintptr_t end = (uintptr_t)fplinux_session_end;
	size_t record_bytes = end < start ? 0 : (size_t)(end - start);
	enum ums9117_bootstrap_session_status status;
	unsigned long flags;

	if (fplinux_session_validate(record, record_bytes) !=
	    FPLINUX_SESSION_OK)
		return ums9117_boot_session_copy_to_dtb(
			record, record_bytes, tree, bytes, session_id);
	flags = fplinux_session_le32(record + FPLINUX_SESSION_FLAGS_OFFSET);
	if (session_flags == NULL) {
		if (flags)
			return UMS9117_BOOTSTRAP_SESSION_RESERVED;
	} else if (!session_property(tree, bytes, "fplinux,features") ||
		   !session_property(tree, bytes, "fplinux,boot-purpose"))
		return UMS9117_BOOTSTRAP_SESSION_DTB;

	status = ums9117_boot_session_copy_to_dtb(record, record_bytes, tree,
						  bytes, session_id);
	if (status != UMS9117_BOOTSTRAP_SESSION_OK)
		return status;
	if (session_flags) {
		if (!ums9117_boot_session_set_features(tree, bytes, flags))
			return UMS9117_BOOTSTRAP_SESSION_DTB;
		*session_flags = flags;
	}
	ums9117_bootstrap_flush_dcache_range(tree, bytes);
	clear_session_record(record);
	return UMS9117_BOOTSTRAP_SESSION_OK;
}

const char *
ums9117_bootstrap_session_error(enum ums9117_bootstrap_session_status status)
{
	switch (status) {
	case UMS9117_BOOTSTRAP_SESSION_LAYOUT:
		return "SESSION LAYOUT";
	case UMS9117_BOOTSTRAP_SESSION_MAGIC:
		return "SESSION MAGIC";
	case UMS9117_BOOTSTRAP_SESSION_SIZE:
		return "SESSION SIZE";
	case UMS9117_BOOTSTRAP_SESSION_CRC:
		return "SESSION CRC";
	case UMS9117_BOOTSTRAP_SESSION_RESERVED:
		return "SESSION RESERVED";
	case UMS9117_BOOTSTRAP_SESSION_ID:
		return "SESSION ID";
	case UMS9117_BOOTSTRAP_SESSION_SEED:
		return "SESSION RNG SEED";
	case UMS9117_BOOTSTRAP_SESSION_CLIENT_KEY:
		return "SESSION CLIENT KEY";
	case UMS9117_BOOTSTRAP_SESSION_USB_CONFIG:
		return "SESSION USB CONFIG";
	case UMS9117_BOOTSTRAP_SESSION_DTB:
		return "SESSION DTB MARKERS";
	case UMS9117_BOOTSTRAP_SESSION_OUTPUT:
		return "SESSION OUTPUT";
	case UMS9117_BOOTSTRAP_SESSION_OK:
	default:
		return "SESSION UNKNOWN";
	}
}
