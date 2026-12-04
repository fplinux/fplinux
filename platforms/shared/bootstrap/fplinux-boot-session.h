/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_BOOT_SESSION_H
#define FPLINUX_BOOT_SESSION_H

#include <stdbool.h>
#include <stddef.h>

#define FPLINUX_SESSION_BYTES 512U
#define FPLINUX_SESSION_FLAGS_OFFSET 0x008U
#define FPLINUX_SESSION_FEATURES_MASK 0x0fU
#define FPLINUX_SESSION_READER 0x10U
#define FPLINUX_SESSION_SIZE_OFFSET 0x00cU
#define FPLINUX_SESSION_ID_OFFSET 0x010U
#define FPLINUX_SESSION_ID_BYTES 32U
#define FPLINUX_SESSION_SEED_OFFSET 0x030U
#define FPLINUX_SESSION_SEED_BYTES 64U
#define FPLINUX_SESSION_CLIENT_KEY_OFFSET 0x070U
#define FPLINUX_SESSION_CLIENT_KEY_BYTES 68U
#define FPLINUX_SESSION_USB_CONFIG_OFFSET 0x0b4U
#define FPLINUX_SESSION_USB_CONFIG_BYTES 256U
#define FPLINUX_SESSION_RESERVED_OFFSET 0x1b4U
#define FPLINUX_SESSION_CRC_OFFSET 0x1fcU
#define FPLINUX_SESSION_RESERVED_BYTES \
	(FPLINUX_SESSION_CRC_OFFSET - FPLINUX_SESSION_RESERVED_OFFSET)

enum fplinux_session_status {
	FPLINUX_SESSION_OK = 0,
	FPLINUX_SESSION_BAD_EXTENT,
	FPLINUX_SESSION_BAD_MAGIC,
	FPLINUX_SESSION_BAD_SIZE,
	FPLINUX_SESSION_BAD_CRC,
	FPLINUX_SESSION_BAD_RESERVED,
	FPLINUX_SESSION_BAD_ID,
	FPLINUX_SESSION_BAD_SEED,
	FPLINUX_SESSION_BAD_CLIENT_KEY,
	FPLINUX_SESSION_BAD_USB_CONFIG,
};

static inline bool fplinux_session_bytes_match(const unsigned char *bytes,
					       const unsigned char *expected,
					       size_t count)
{
	size_t i;

	for (i = 0; i < count; ++i)
		if (bytes[i] != expected[i])
			return false;
	return true;
}

static inline bool fplinux_session_zero(const unsigned char *bytes,
					size_t count)
{
	size_t i;

	for (i = 0; i < count; ++i)
		if (bytes[i] != 0)
			return false;
	return true;
}

/* Use the low 32 bits without depending on the runtime's uint32_t typedef. */
static inline unsigned long fplinux_session_le32(const unsigned char *bytes)
{
	return (unsigned long)bytes[0] | ((unsigned long)bytes[1] << 8) |
	       ((unsigned long)bytes[2] << 16) |
	       ((unsigned long)bytes[3] << 24);
}

static inline unsigned long fplinux_session_crc32(const unsigned char *bytes,
						  size_t count)
{
	unsigned long crc = 0xffffffffUL;
	size_t i;
	unsigned int bit;

	for (i = 0; i < count; ++i) {
		crc ^= bytes[i];
		for (bit = 0; bit < 8; ++bit)
			crc = (crc >> 1) ^ (crc & 1UL ? 0xedb88320UL : 0UL);
	}
	return crc ^ 0xffffffffUL;
}

static inline bool
fplinux_session_client_key_valid(const unsigned char *encoded)
{
	/* The 19-byte SSH header fixes 25 base64 digits and two more bits. */
	static const unsigned char prefix[] = "AAAAC3NzaC1lZDI1NTE5AAAAI";
	size_t payload_start = sizeof(prefix) - 1;
	size_t i;
	bool nonzero_key = false;

	if (!fplinux_session_bytes_match(encoded, prefix, payload_start) ||
	    encoded[payload_start] < 'A' || encoded[payload_start] > 'P')
		return false;
	for (i = payload_start; i < FPLINUX_SESSION_CLIENT_KEY_BYTES; ++i) {
		unsigned char digit = encoded[i];

		if (!((digit >= 'A' && digit <= 'Z') ||
		      (digit >= 'a' && digit <= 'z') ||
		      (digit >= '0' && digit <= '9') || digit == '+' ||
		      digit == '/'))
			return false;
		if (digit != 'A')
			nonzero_key = true;
	}
	return nonzero_key;
}

static inline bool fplinux_session_usb_config_valid(const unsigned char *config)
{
	size_t end = 0;

	while (end < FPLINUX_SESSION_USB_CONFIG_BYTES && config[end] != 0) {
		if (config[end] != '\n' &&
		    (config[end] < 0x20U || config[end] > 0x7eU))
			return false;
		++end;
	}
	return end != 0 && end < FPLINUX_SESSION_USB_CONFIG_BYTES &&
	       config[end - 1] == '\n' &&
	       fplinux_session_zero(config + end,
				    FPLINUX_SESSION_USB_CONFIG_BYTES - end);
}

/* Structural checks only; the caller owns placement and any USB policy. */
static inline enum fplinux_session_status
fplinux_session_validate(const unsigned char *record, size_t bytes)
{
	static const unsigned char magic[] = "FPLSESS";

	if (bytes != FPLINUX_SESSION_BYTES)
		return FPLINUX_SESSION_BAD_EXTENT;
	if (!fplinux_session_bytes_match(record, magic, sizeof(magic)))
		return FPLINUX_SESSION_BAD_MAGIC;
	if (fplinux_session_le32(record + FPLINUX_SESSION_SIZE_OFFSET) !=
	    FPLINUX_SESSION_BYTES)
		return FPLINUX_SESSION_BAD_SIZE;
	if (fplinux_session_le32(record + FPLINUX_SESSION_CRC_OFFSET) !=
	    fplinux_session_crc32(record, FPLINUX_SESSION_CRC_OFFSET))
		return FPLINUX_SESSION_BAD_CRC;
	if ((fplinux_session_le32(record + FPLINUX_SESSION_FLAGS_OFFSET) &
	     ~((unsigned long)(FPLINUX_SESSION_FEATURES_MASK |
			       FPLINUX_SESSION_READER))) ||
	    ((fplinux_session_le32(record + FPLINUX_SESSION_FLAGS_OFFSET) &
	      FPLINUX_SESSION_READER) &&
	     (fplinux_session_le32(record + FPLINUX_SESSION_FLAGS_OFFSET) &
	      FPLINUX_SESSION_FEATURES_MASK)) ||
	    !fplinux_session_zero(record + FPLINUX_SESSION_RESERVED_OFFSET,
				  FPLINUX_SESSION_RESERVED_BYTES))
		return FPLINUX_SESSION_BAD_RESERVED;
	if (fplinux_session_zero(record + FPLINUX_SESSION_ID_OFFSET,
				 FPLINUX_SESSION_ID_BYTES))
		return FPLINUX_SESSION_BAD_ID;
	if (fplinux_session_zero(record + FPLINUX_SESSION_SEED_OFFSET,
				 FPLINUX_SESSION_SEED_BYTES))
		return FPLINUX_SESSION_BAD_SEED;
	if (!fplinux_session_client_key_valid(
		    record + FPLINUX_SESSION_CLIENT_KEY_OFFSET))
		return FPLINUX_SESSION_BAD_CLIENT_KEY;
	if (!fplinux_session_usb_config_valid(
		    record + FPLINUX_SESSION_USB_CONFIG_OFFSET))
		return FPLINUX_SESSION_BAD_USB_CONFIG;
	return FPLINUX_SESSION_OK;
}

#endif
