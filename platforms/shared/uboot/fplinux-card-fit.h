// SPDX-License-Identifier: GPL-2.0-only
#ifndef FPLINUX_CARD_FIT_H
#define FPLINUX_CARD_FIT_H

#include <errno.h>
#include <linux/string.h>
#include <linux/types.h>
#include <stdbool.h>

#define FPLINUX_CARD_SECTOR_BYTES 512U
#define FPLINUX_CARD_FAT_START_LBA 65536U
#define FPLINUX_CARD_SLOT_BYTES (12U * 1024U * 1024U)
#define FPLINUX_CARD_RECORD_PREFIX "FPLBOOT1 "
#define FPLINUX_CARD_GENERATION_DIGITS 10U
#define FPLINUX_CARD_SIZE_DIGITS 8U
#define FPLINUX_CARD_DIGEST_BYTES 32U
#define FPLINUX_CARD_DIGEST_DIGITS (2U * FPLINUX_CARD_DIGEST_BYTES)
#define FPLINUX_CARD_RECORD_BODY_BYTES 94U

struct fplinux_card_fit_reader {
	void *context;
	uint64_t blocks;
	int (*read)(void *context, uint32_t lba, uint32_t blocks, void *data);
	void (*digest)(const void *data, uint32_t size, uint8_t sum[32]);
};

struct fplinux_card_record {
	uint32_t generation;
	uint32_t fit_bytes;
	uint8_t fit_digest[FPLINUX_CARD_DIGEST_BYTES];
};

struct fplinux_card_slot {
	uint32_t record_lbas[2];
	uint32_t fit_lba;
	char name;
	struct fplinux_card_record record;
};

static uint32_t fplinux_card_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
	       (uint32_t)p[3] << 24;
}

static bool
fplinux_card_layout_valid(const struct fplinux_card_fit_reader *reader)
{
	/* Both supported controllers require DMA-safe sector buffers. */
	uint8_t mbr[FPLINUX_CARD_SECTOR_BYTES] __attribute__((aligned(512)));
	const uint8_t *boot = mbr + 446;
	const uint8_t *root = boot + 16;
	const uint8_t empty[32] = { 0 };
	uint32_t boot_start, boot_size, root_start, root_size;

	if (reader->blocks <= FPLINUX_CARD_FAT_START_LBA ||
	    reader->read(reader->context, 0, 1, mbr))
		return false;
	if (mbr[510] != 0x55 || mbr[511] != 0xaa || boot[0] ||
	    boot[4] != 0x0c || root[0] || root[4] != 0x83 ||
	    memcmp(root + 16, empty, sizeof(empty)))
		return false;
	boot_start = fplinux_card_le32(boot + 8);
	boot_size = fplinux_card_le32(boot + 12);
	root_start = fplinux_card_le32(root + 8);
	root_size = fplinux_card_le32(root + 12);
	return boot_start == FPLINUX_CARD_FAT_START_LBA && boot_size &&
	       root_start >= boot_start &&
	       root_start - boot_start == boot_size &&
	       root_start < reader->blocks && root_size &&
	       root_size <= reader->blocks - root_start;
}

static bool fplinux_card_parse_decimal(const uint8_t *text, size_t digits,
				       uint32_t *value)
{
	uint32_t parsed = 0;
	size_t i;

	for (i = 0; i < digits; ++i) {
		unsigned int digit = text[i] - '0';

		if (digit > 9 || parsed > (~(uint32_t)0 - digit) / 10)
			return false;
		parsed = parsed * 10 + digit;
	}
	*value = parsed;
	return true;
}

static int fplinux_card_hex_digit(uint8_t digit)
{
	if (digit >= '0' && digit <= '9')
		return digit - '0';
	if (digit >= 'a' && digit <= 'f')
		return digit - 'a' + 10;
	return -1;
}

static bool fplinux_card_parse_digest(const uint8_t *hex, uint8_t digest[32])
{
	size_t i;

	for (i = 0; i < FPLINUX_CARD_DIGEST_BYTES; ++i) {
		int high = fplinux_card_hex_digit(hex[2 * i]);
		int low = fplinux_card_hex_digit(hex[2 * i + 1]);

		if (high < 0 || low < 0)
			return false;
		digest[i] = (high << 4) | low;
	}
	return true;
}

static bool
fplinux_card_digest_matches(const struct fplinux_card_fit_reader *reader,
			    const void *data, uint32_t bytes,
			    const uint8_t expected[32])
{
	uint8_t digest[FPLINUX_CARD_DIGEST_BYTES];

	reader->digest(data, bytes, digest);
	return !memcmp(digest, expected, sizeof(digest));
}

static void
fplinux_card_read_record(const struct fplinux_card_fit_reader *reader,
			 uint32_t lba, struct fplinux_card_record *record)
{
	uint8_t sector[FPLINUX_CARD_SECTOR_BYTES] __attribute__((aligned(512)));
	const uint8_t *generation_text =
		sector + sizeof(FPLINUX_CARD_RECORD_PREFIX) - 1;
	const uint8_t *size_text =
		generation_text + FPLINUX_CARD_GENERATION_DIGITS + 1;
	const uint8_t *fit_digest_text =
		size_text + FPLINUX_CARD_SIZE_DIGITS + 1;
	const uint8_t *record_digest_text =
		sector + FPLINUX_CARD_RECORD_BODY_BYTES;
	uint8_t digest[FPLINUX_CARD_DIGEST_BYTES];
	uint32_t generation, fit_bytes;
	size_t i;

	if (reader->read(reader->context, lba, 1, sector) ||
	    memcmp(sector, FPLINUX_CARD_RECORD_PREFIX,
		   generation_text - sector) ||
	    size_text[-1] != ' ' || fit_digest_text[-1] != ' ' ||
	    record_digest_text[-1] != '\n' ||
	    record_digest_text[FPLINUX_CARD_DIGEST_DIGITS] != '\n' ||
	    !fplinux_card_parse_decimal(generation_text,
					FPLINUX_CARD_GENERATION_DIGITS,
					&generation) ||
	    !generation ||
	    !fplinux_card_parse_decimal(size_text, FPLINUX_CARD_SIZE_DIGITS,
					&fit_bytes) ||
	    !fit_bytes || fit_bytes > FPLINUX_CARD_SLOT_BYTES ||
	    !fplinux_card_parse_digest(fit_digest_text, record->fit_digest) ||
	    !fplinux_card_parse_digest(record_digest_text, digest) ||
	    !fplinux_card_digest_matches(
		    reader, sector, FPLINUX_CARD_RECORD_BODY_BYTES, digest))
		return;
	for (i = FPLINUX_CARD_RECORD_BODY_BYTES + FPLINUX_CARD_DIGEST_DIGITS +
		 1;
	     i < FPLINUX_CARD_SECTOR_BYTES; ++i) {
		if (sector[i])
			return;
	}
	record->generation = generation;
	record->fit_bytes = fit_bytes;
}

static bool fplinux_card_read_slot(const struct fplinux_card_fit_reader *reader,
				   struct fplinux_card_slot *slot)
{
	struct fplinux_card_record duplicate = { 0 };
	struct fplinux_card_record *record = &slot->record;

	fplinux_card_read_record(reader, slot->record_lbas[0], record);
	fplinux_card_read_record(reader, slot->record_lbas[1], &duplicate);
	if (duplicate.generation > record->generation) {
		*record = duplicate;
	} else if (duplicate.generation &&
		   duplicate.generation == record->generation &&
		   (duplicate.fit_bytes != record->fit_bytes ||
		    memcmp(duplicate.fit_digest, record->fit_digest,
			   sizeof(record->fit_digest)))) {
		return false;
	}
	return true;
}

static int fplinux_card_load_slot(const struct fplinux_card_fit_reader *reader,
				  void *fit, uint32_t fit_limit,
				  const struct fplinux_card_slot *slot)
{
	uint8_t tail[FPLINUX_CARD_SECTOR_BYTES] __attribute__((aligned(512)));
	const struct fplinux_card_record *record = &slot->record;
	uint32_t blocks = record->fit_bytes / FPLINUX_CARD_SECTOR_BYTES;
	size_t remaining = record->fit_bytes % FPLINUX_CARD_SECTOR_BYTES;

	if (record->fit_bytes > fit_limit)
		return -EFBIG;
	if (blocks && reader->read(reader->context, slot->fit_lba, blocks, fit))
		return -EIO;
	if (remaining) {
		if (reader->read(reader->context, slot->fit_lba + blocks, 1,
				 tail))
			return -EIO;
		/* Do not write the sector's padding beyond the FIT arena. */
		memcpy((uint8_t *)fit + blocks * FPLINUX_CARD_SECTOR_BYTES,
		       tail, remaining);
	}
	return fplinux_card_digest_matches(reader, fit, record->fit_bytes,
					   record->fit_digest) ?
		       0 :
		       -EIO;
}

/* The caller admits the SD device and supplies a DMA-safe FIT arena. */
static int fplinux_card_fit_load(const struct fplinux_card_fit_reader *reader,
				 void *fit, uint32_t fit_limit,
				 uint32_t *fit_bytes, char *slot)
{
	struct fplinux_card_slot slots[] = {
		{ .record_lbas = { 2048, 3072 }, .fit_lba = 8192, .name = 'a' },
		{ .record_lbas = { 4096, 5120 }, .fit_lba = 32768, .name = 'b' },
	};
	unsigned int first, second;
	int ret;

	if (!fplinux_card_layout_valid(reader))
		return -EINVAL;
	if (!fplinux_card_read_slot(reader, &slots[0]) ||
	    !fplinux_card_read_slot(reader, &slots[1]) ||
	    slots[0].record.generation == slots[1].record.generation)
		return -EINVAL;
	first = slots[0].record.generation > slots[1].record.generation ? 0 : 1;
	second = 1 - first;
	ret = fplinux_card_load_slot(reader, fit, fit_limit, &slots[first]);
	if (ret && slots[second].record.generation) {
		first = second;
		ret = fplinux_card_load_slot(reader, fit, fit_limit,
					     &slots[first]);
	}
	if (ret)
		return ret;
	*fit_bytes = slots[first].record.fit_bytes;
	*slot = slots[first].name;
	return 0;
}

#endif
