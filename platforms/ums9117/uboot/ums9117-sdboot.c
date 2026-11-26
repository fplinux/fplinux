// SPDX-License-Identifier: GPL-2.0-only
#define LOG_CATEGORY LOGC_BOARD
#include <asm/unaligned.h>
#include <blk.h>
#include <bootm.h>
#include <command.h>
#include <env.h>
#include <image.h>
#include <linux/errno.h>
#include <linux/libfdt.h>
#include <linux/types.h>
#include <log.h>
#include <memalign.h>
#include <mmc.h>
#include <part_dos.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <u-boot/sha256.h>

#include "stage0-handoff.h"
#include "ums9117-mmc.h"

#include <fplinux-uboot-target.h>

#define UMS9117_SDBOOT_SECTOR_BYTES 512U
#define UMS9117_SDBOOT_FAT_START_LBA 65536U
#define UMS9117_SDBOOT_SLOT_BYTES (12U * 1024U * 1024U)
#define UMS9117_SDBOOT_RECORD_PREFIX "FPLBOOT1 "
#define UMS9117_SDBOOT_GENERATION_DIGITS 10U
#define UMS9117_SDBOOT_SIZE_DIGITS 8U
#define UMS9117_SDBOOT_DIGEST_DIGITS (2U * SHA256_SUM_LEN)
#define UMS9117_SDBOOT_RECORD_BODY_BYTES 94U
#define UMS9117_SDBOOT_CONFIG FPLINUX_UBOOT_TARGET
#define UMS9117_SDBOOT_KERNEL "kernel"
#define UMS9117_SDBOOT_FDT "fdt"
#define UMS9117_SDBOOT_RAMDISK "ramdisk"
#define UMS9117_SDBOOT_VERIFY_VALUE "yes"

struct ums9117_sdboot_card {
	struct mmc *mmc;
	struct blk_desc *block;
	uint32_t cid[4];
	bool needs_reinit;
};

struct ums9117_sdboot_record {
	uint32_t generation;
	uint32_t fit_bytes;
	uint8_t fit_digest[SHA256_SUM_LEN];
};

struct ums9117_sdboot_slot {
	lbaint_t record_lbas[2];
	lbaint_t fit_lba;
	char name;
	struct ums9117_sdboot_record record;
};

static int range_contains(uint32_t base, uint32_t limit, uint32_t address,
			  ulong bytes)
{
	return bytes && address >= base && address - base < limit &&
	       bytes <= limit - (address - base);
}

static int read_card_blocks(struct ums9117_sdboot_card *card, lbaint_t start,
			    lbaint_t count, void *buffer)
{
	if (card->needs_reinit) {
		/* An MMC command error releases the controller and card power. */
		ums9117_mmc_release();
		if (mmc_init(card->mmc) || !IS_SD(card->mmc) ||
		    memcmp(card->cid, card->mmc->cid, sizeof(card->cid)) ||
		    card->block->blksz != UMS9117_SDBOOT_SECTOR_BYTES)
			return -EIO;
		card->needs_reinit = false;
	}
	if (blk_dread(card->block, start, count, buffer) == count)
		return 0;
	card->needs_reinit = true;
	return -EIO;
}

static bool card_layout_valid(struct ums9117_sdboot_card *card)
{
	ALLOC_CACHE_ALIGN_BUFFER(uint8_t, mbr, UMS9117_SDBOOT_SECTOR_BYTES);
	const dos_partition_t *partitions =
		(const void *)(mbr + DOS_PART_TBL_OFFSET);
	const dos_partition_t empty[2] = { 0 };
	uint32_t boot_start, boot_size, root_start, root_size;

	if (!IS_SD(card->mmc) || !card->block ||
	    card->block->blksz != UMS9117_SDBOOT_SECTOR_BYTES ||
	    card->block->lba <= UMS9117_SDBOOT_FAT_START_LBA ||
	    read_card_blocks(card, 0, 1, mbr))
		return false;
	if (mbr[DOS_PART_MAGIC_OFFSET] != 0x55 ||
	    mbr[DOS_PART_MAGIC_OFFSET + 1] != 0xaa || partitions[0].boot_ind ||
	    partitions[0].sys_ind != 0x0c || partitions[1].boot_ind ||
	    partitions[1].sys_ind != 0x83 ||
	    memcmp(&partitions[2], empty, sizeof(empty)))
		return false;
	boot_start = get_unaligned_le32(&partitions[0].start_sect);
	boot_size = get_unaligned_le32(&partitions[0].nr_sects);
	root_start = get_unaligned_le32(&partitions[1].start_sect);
	root_size = get_unaligned_le32(&partitions[1].nr_sects);
	return boot_start == UMS9117_SDBOOT_FAT_START_LBA && boot_size &&
	       root_start >= boot_start &&
	       root_start - boot_start == boot_size &&
	       root_start < card->block->lba && root_size &&
	       root_size <= card->block->lba - root_start;
}

static bool parse_decimal(const uint8_t *text, size_t digits, uint32_t *value)
{
	uint32_t parsed = 0;
	size_t i;

	for (i = 0; i < digits; ++i) {
		unsigned int digit = text[i] - '0';

		if (digit > 9 || parsed > (UINT32_MAX - digit) / 10)
			return false;
		parsed = parsed * 10 + digit;
	}
	*value = parsed;
	return true;
}

static int lowercase_hex_digit(uint8_t digit)
{
	if (digit >= '0' && digit <= '9')
		return digit - '0';
	if (digit >= 'a' && digit <= 'f')
		return digit - 'a' + 10;
	return -1;
}

static bool parse_digest(const uint8_t *hex, uint8_t digest[SHA256_SUM_LEN])
{
	size_t i;

	for (i = 0; i < SHA256_SUM_LEN; ++i) {
		int high = lowercase_hex_digit(hex[2 * i]);
		int low = lowercase_hex_digit(hex[2 * i + 1]);

		if (high < 0 || low < 0)
			return false;
		digest[i] = (high << 4) | low;
	}
	return true;
}

static bool digest_matches(const uint8_t *data, uint32_t bytes,
			   const uint8_t expected[SHA256_SUM_LEN])
{
	uint8_t digest[SHA256_SUM_LEN];

	sha256_csum_wd(data, bytes, digest, CHUNKSZ_SHA256);
	return !memcmp(digest, expected, sizeof(digest));
}

static void read_boot_record(struct ums9117_sdboot_card *card, lbaint_t lba,
			     struct ums9117_sdboot_record *record)
{
	ALLOC_CACHE_ALIGN_BUFFER(uint8_t, sector, UMS9117_SDBOOT_SECTOR_BYTES);
	const uint8_t *generation_text =
		sector + sizeof(UMS9117_SDBOOT_RECORD_PREFIX) - 1;
	const uint8_t *size_text =
		generation_text + UMS9117_SDBOOT_GENERATION_DIGITS + 1;
	const uint8_t *fit_digest_text =
		size_text + UMS9117_SDBOOT_SIZE_DIGITS + 1;
	const uint8_t *record_digest_text =
		sector + UMS9117_SDBOOT_RECORD_BODY_BYTES;
	uint8_t digest[SHA256_SUM_LEN];
	uint32_t generation, fit_bytes;
	size_t i;

	if (read_card_blocks(card, lba, 1, sector) ||
	    memcmp(sector, UMS9117_SDBOOT_RECORD_PREFIX,
		   generation_text - sector) ||
	    size_text[-1] != ' ' || fit_digest_text[-1] != ' ' ||
	    record_digest_text[-1] != '\n' ||
	    record_digest_text[UMS9117_SDBOOT_DIGEST_DIGITS] != '\n' ||
	    !parse_decimal(generation_text, UMS9117_SDBOOT_GENERATION_DIGITS,
			   &generation) ||
	    !generation ||
	    !parse_decimal(size_text, UMS9117_SDBOOT_SIZE_DIGITS, &fit_bytes) ||
	    !fit_bytes || fit_bytes > UMS9117_SDBOOT_SLOT_BYTES ||
	    !parse_digest(fit_digest_text, record->fit_digest) ||
	    !parse_digest(record_digest_text, digest) ||
	    !digest_matches(sector, UMS9117_SDBOOT_RECORD_BODY_BYTES, digest))
		return;
	for (i = UMS9117_SDBOOT_RECORD_BODY_BYTES +
		 UMS9117_SDBOOT_DIGEST_DIGITS + 1;
	     i < UMS9117_SDBOOT_SECTOR_BYTES; ++i) {
		if (sector[i])
			return;
	}
	record->generation = generation;
	record->fit_bytes = fit_bytes;
}

static bool read_slot_record(struct ums9117_sdboot_card *card,
			     struct ums9117_sdboot_slot *slot)
{
	struct ums9117_sdboot_record duplicate = { 0 };
	struct ums9117_sdboot_record *record = &slot->record;

	read_boot_record(card, slot->record_lbas[0], record);
	read_boot_record(card, slot->record_lbas[1], &duplicate);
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

static int load_slot_fit(struct ums9117_sdboot_card *card,
			 const struct fplinux_uboot_handoff *handoff,
			 const struct ums9117_sdboot_slot *slot)
{
	ALLOC_CACHE_ALIGN_BUFFER(uint8_t, tail, UMS9117_SDBOOT_SECTOR_BYTES);
	const struct ums9117_sdboot_record *record = &slot->record;
	uint8_t *fit = (void *)(uintptr_t)handoff->fit_phys;
	lbaint_t blocks = record->fit_bytes / UMS9117_SDBOOT_SECTOR_BYTES;
	size_t remaining = record->fit_bytes % UMS9117_SDBOOT_SECTOR_BYTES;

	if (record->fit_bytes > handoff->fit_limit)
		return -EFBIG;
	if (blocks && read_card_blocks(card, slot->fit_lba, blocks, fit))
		return -EIO;
	if (remaining) {
		if (read_card_blocks(card, slot->fit_lba + blocks, 1, tail))
			return -EIO;
		/* Do not write the sector's padding beyond the FIT arena. */
		memcpy(fit + blocks * UMS9117_SDBOOT_SECTOR_BYTES, tail,
		       remaining);
	}
	return digest_matches(fit, record->fit_bytes, record->fit_digest) ?
		       0 :
		       -EIO;
}

static int load_selected_fit(struct mmc *mmc,
			     const struct fplinux_uboot_handoff *handoff,
			     uint32_t *fit_bytes, char *slot)
{
	struct ums9117_sdboot_card card = { .mmc = mmc,
					    .block = mmc_get_blk_desc(mmc) };
	struct ums9117_sdboot_slot slots[] = {
		{ .record_lbas = { 2048, 3072 }, .fit_lba = 8192, .name = 'a' },
		{ .record_lbas = { 4096, 5120 }, .fit_lba = 32768, .name = 'b' },
	};
	unsigned int first, second;
	int ret;

	if (!card_layout_valid(&card))
		return -EINVAL;
	memcpy(card.cid, mmc->cid, sizeof(card.cid));
	if (!read_slot_record(&card, &slots[0]) ||
	    !read_slot_record(&card, &slots[1]) ||
	    slots[0].record.generation == slots[1].record.generation)
		return -EINVAL;
	first = slots[0].record.generation > slots[1].record.generation ? 0 : 1;
	second = 1 - first;
	ret = load_slot_fit(&card, handoff, &slots[first]);
	if (ret && slots[second].record.generation) {
		first = second;
		ret = load_slot_fit(&card, handoff, &slots[first]);
	}
	if (ret)
		return ret;
	*fit_bytes = slots[first].record.fit_bytes;
	*slot = slots[first].name;
	return 0;
}

static int has_sha256_hash(const void *fit, int image)
{
	const void *value;
	const char *algorithm;
	int hash;
	int length;

	hash = fdt_subnode_offset(fit, image, FIT_HASH_NODENAME);
	if (hash < 0 || fdt_getprop(fit, hash, FIT_IGNORE_PROP, NULL))
		return 0;
	algorithm = fdt_getprop(fit, hash, FIT_ALGO_PROP, &length);
	if (!algorithm || length != sizeof("sha256") ||
	    memcmp(algorithm, "sha256", sizeof("sha256")))
		return 0;
	value = fdt_getprop(fit, hash, FIT_VALUE_PROP, &length);
	return value && length == SHA256_SUM_LEN;
}

static int validate_ramdisk(const struct fplinux_uboot_handoff *handoff,
			    const void *fit, uint32_t fit_bytes, int image)
{
	const void *data;
	size_t size;
	uint8_t arch;
	uint8_t compression;
	uint8_t os;
	uint8_t type;

	return image >= 0 &&
	       !strcmp(fit_get_name(fit, image, NULL),
		       UMS9117_SDBOOT_RAMDISK) &&
	       !fit_image_get_type(fit, image, &type) &&
	       type == IH_TYPE_RAMDISK &&
	       !fit_image_get_arch(fit, image, &arch) && arch == IH_ARCH_ARM &&
	       !fit_image_get_os(fit, image, &os) && os == IH_OS_LINUX &&
	       !fit_image_get_comp(fit, image, &compression) &&
	       compression == IH_COMP_NONE &&
	       !fdt_getprop(fit, image, FIT_LOAD_PROP, NULL) &&
	       !fit_image_get_data(fit, image, &data, &size) &&
	       range_contains(handoff->fit_phys, fit_bytes,
			      (uint32_t)(uintptr_t)data, size) &&
	       has_sha256_hash(fit, image);
}

static int preflight_fit_selection(const struct fplinux_uboot_handoff *handoff,
				   uint32_t fit_bytes,
				   const struct bootm_headers *images)
{
	const void *fit = (const void *)(uintptr_t)handoff->fit_phys;
	const void *fdt_data;
	const void *kernel_data;
	size_t fdt_size;
	size_t kernel_size;
	uint8_t arch;
	uint8_t compression;
	uint8_t type;
	ulong load;
	int config;
	int fdt;
	int kernel;

	if (!images->fit_uname_cfg ||
	    strcmp(images->fit_uname_cfg, UMS9117_SDBOOT_CONFIG) ||
	    !images->fit_uname_os ||
	    strcmp(images->fit_uname_os, UMS9117_SDBOOT_KERNEL) ||
	    images->fit_hdr_os != fit ||
	    images->os.start != handoff->fit_phys ||
	    images->os.end != handoff->fit_phys + fit_bytes)
		return -EINVAL;
	config = fit_conf_get_node(fit, images->fit_uname_cfg);
	if (config < 0 ||
	    fit_conf_get_prop_node_count(fit, config, FIT_KERNEL_PROP) != 1 ||
	    fit_conf_get_prop_node_count(fit, config, FIT_FDT_PROP) != 1 ||
	    fit_conf_get_prop_node_count(fit, config, FIT_RAMDISK_PROP) != 1 ||
	    fdt_getprop(fit, config, FIT_LOADABLE_PROP, NULL) ||
	    fdt_getprop(fit, config, FIT_FPGA_PROP, NULL))
		return -EINVAL;
	kernel = fit_conf_get_prop_node_index(fit, config, FIT_KERNEL_PROP, 0);
	fdt = fit_conf_get_prop_node_index(fit, config, FIT_FDT_PROP, 0);
	if (!validate_ramdisk(handoff, fit, fit_bytes,
			      fit_conf_get_prop_node_index(
				      fit, config, FIT_RAMDISK_PROP, 0)))
		return -EINVAL;
	if (kernel != images->fit_noffset_os || fdt < 0 ||
	    strcmp(fit_get_name(fit, kernel, NULL), UMS9117_SDBOOT_KERNEL) ||
	    strcmp(fit_get_name(fit, fdt, NULL), UMS9117_SDBOOT_FDT) ||
	    images->os.type != IH_TYPE_KERNEL ||
	    images->os.arch != IH_ARCH_ARM || images->os.os != IH_OS_LINUX ||
	    images->os.comp != IH_COMP_NONE ||
	    images->os.load != handoff->zimage_phys ||
	    images->ep != handoff->zimage_phys ||
	    fit_image_get_data(fit, kernel, &kernel_data, &kernel_size) ||
	    kernel_size != images->os.image_len ||
	    kernel_size < FPLINUX_BOOT_ZIMAGE_HEADER_BYTES ||
	    !range_contains(handoff->fit_phys, fit_bytes,
			    (uint32_t)(uintptr_t)kernel_data, kernel_size) ||
	    !range_contains(handoff->zimage_phys, handoff->zimage_limit,
			    handoff->zimage_phys, kernel_size) ||
	    get_unaligned_le32((const uint8_t *)kernel_data +
			       FPLINUX_BOOT_ZIMAGE_MAGIC_OFFSET) !=
		    FPLINUX_BOOT_ZIMAGE_MAGIC ||
	    get_unaligned_le32((const uint8_t *)kernel_data +
			       FPLINUX_BOOT_ZIMAGE_SIZE_OFFSET) !=
		    kernel_size ||
	    !has_sha256_hash(fit, kernel))
		return -EINVAL;
	/* FINDOTHER checks the FDT header after copying to its aligned load address. */
	if (fit_image_get_type(fit, fdt, &type) ||
	    fit_image_get_arch(fit, fdt, &arch) ||
	    fit_image_get_comp(fit, fdt, &compression) ||
	    fit_image_get_load(fit, fdt, &load) ||
	    fit_image_get_data(fit, fdt, &fdt_data, &fdt_size) ||
	    type != IH_TYPE_FLATDT || arch != IH_ARCH_ARM ||
	    compression != IH_COMP_NONE || load != handoff->dtb_phys ||
	    !range_contains(handoff->fit_phys, fit_bytes,
			    (uint32_t)(uintptr_t)fdt_data, fdt_size) ||
	    !range_contains(handoff->dtb_phys, handoff->dtb_limit,
			    handoff->dtb_phys, fdt_size) ||
	    CONFIG_SYS_FDT_PAD > handoff->dtb_limit - fdt_size ||
	    fdt_totalsize(fdt_data) != fdt_size || !has_sha256_hash(fit, fdt))
		return -EINVAL;
	return 0;
}

static int validate_bootm_selection(const struct fplinux_uboot_handoff *handoff,
				    uint32_t fit_bytes,
				    const struct bootm_headers *images,
				    uint32_t *zimage_bytes)
{
	const void *fit = (const void *)(uintptr_t)handoff->fit_phys;
	uint8_t arch;
	uint8_t compression;
	uint8_t type;
	ulong load;

	if (!images->fit_uname_cfg ||
	    strcmp(images->fit_uname_cfg, UMS9117_SDBOOT_CONFIG) ||
	    !images->fit_uname_os ||
	    strcmp(images->fit_uname_os, UMS9117_SDBOOT_KERNEL) ||
	    !images->fit_uname_fdt ||
	    strcmp(images->fit_uname_fdt, UMS9117_SDBOOT_FDT) ||
	    !images->fit_uname_rd ||
	    strcmp(images->fit_uname_rd, UMS9117_SDBOOT_RAMDISK) ||
	    images->fit_hdr_os != fit || images->fit_hdr_fdt != fit ||
	    images->fit_hdr_rd != fit ||
	    images->os.start != handoff->fit_phys ||
	    images->os.end != handoff->fit_phys + fit_bytes ||
	    images->os.type != IH_TYPE_KERNEL ||
	    images->os.arch != IH_ARCH_ARM || images->os.os != IH_OS_LINUX ||
	    images->os.comp != IH_COMP_NONE ||
	    images->os.load != handoff->zimage_phys ||
	    images->ep != handoff->zimage_phys || !images->os.image_len ||
	    !range_contains(handoff->zimage_phys, handoff->zimage_limit,
			    handoff->zimage_phys, images->os.image_len) ||
	    images->rd_end <= images->rd_start ||
	    !range_contains(handoff->fit_phys, fit_bytes, images->rd_start,
			    images->rd_end - images->rd_start) ||
	    images->ft_addr != (void *)handoff->dtb_phys || !images->ft_len ||
	    images->ft_len > handoff->dtb_limit ||
	    CONFIG_SYS_FDT_PAD > handoff->dtb_limit - images->ft_len ||
	    fdt_check_header(images->ft_addr) ||
	    fdt_totalsize(images->ft_addr) != images->ft_len ||
	    !has_sha256_hash(fit, images->fit_noffset_os) ||
	    !has_sha256_hash(fit, images->fit_noffset_fdt))
		return -EINVAL;
	if (fit_image_get_type(fit, images->fit_noffset_fdt, &type) ||
	    fit_image_get_arch(fit, images->fit_noffset_fdt, &arch) ||
	    fit_image_get_comp(fit, images->fit_noffset_fdt, &compression) ||
	    fit_image_get_load(fit, images->fit_noffset_fdt, &load) ||
	    type != IH_TYPE_FLATDT || arch != IH_ARCH_ARM ||
	    compression != IH_COMP_NONE || load != handoff->dtb_phys)
		return -EINVAL;
	if (images->os.image_len < FPLINUX_BOOT_ZIMAGE_HEADER_BYTES ||
	    get_unaligned_le32((
		    const void *)(uintptr_t)(handoff->zimage_phys +
					     FPLINUX_BOOT_ZIMAGE_MAGIC_OFFSET)) !=
		    FPLINUX_BOOT_ZIMAGE_MAGIC ||
	    get_unaligned_le32((
		    const void *)(uintptr_t)(handoff->zimage_phys +
					     FPLINUX_BOOT_ZIMAGE_SIZE_OFFSET)) !=
		    images->os.image_len)
		return -EINVAL;
	*zimage_bytes = images->os.image_len;
	return 0;
}

static int pack_prepared_fdt(const struct fplinux_uboot_handoff *handoff,
			     const struct bootm_headers *images, char slot,
			     uint32_t *dtb_bytes)
{
	bool autonomous = handoff->entry == FPLINUX_UBOOT_ENTRY_SD;
	const char *entry = autonomous ? "sd" : "usb";
	const char slot_name[] = { slot, '\0' };
	int chosen;
	int size;

	if ((handoff->dtb_phys & (FPLINUX_BOOT_FDT_ALIGNMENT - 1U)) ||
	    images->ft_addr != (void *)handoff->dtb_phys ||
	    fdt_check_header(images->ft_addr))
		return -EINVAL;
	size = fdt_totalsize(images->ft_addr);
	if (size <= 0 || size > handoff->dtb_limit)
		return -EINVAL;
	if (fdt_open_into(images->ft_addr, images->ft_addr, handoff->dtb_limit))
		return -EINVAL;
	chosen = fdt_path_offset(images->ft_addr, "/chosen");
	if (chosen < 0 ||
	    fdt_setprop_string(images->ft_addr, chosen, "fplinux,uboot-sha256",
			       handoff->uboot_sha256) ||
	    fdt_setprop_string(images->ft_addr, chosen, "fplinux,boot-entry",
			       entry) ||
	    fdt_setprop_string(images->ft_addr, chosen, "fplinux,slot",
			       slot_name))
		return -EINVAL;
	if (autonomous) {
		int session =
			fdt_path_offset(images->ft_addr, "/fplinux-session");

		if (session < 0 || fdt_del_node(images->ft_addr, session))
			return -EINVAL;
		/* The card template's marker must never seed the RNG. */
		chosen = fdt_path_offset(images->ft_addr, "/chosen");
		if (chosen < 0 ||
		    fdt_delprop(images->ft_addr, chosen, "rng-seed"))
			return -EINVAL;
	}
	/* Unused bootm padding may retain duplicate session marker names. */
	if (fdt_pack(images->ft_addr))
		return -EINVAL;
	*dtb_bytes = fdt_totalsize(images->ft_addr);
	return 0;
}

static int prepare_fit(const struct fplinux_uboot_handoff *handoff,
		       uint32_t fit_bytes, char slot, uint32_t *zimage_bytes,
		       uint32_t *dtb_bytes)
{
	char fit_spec[2 * sizeof(handoff->fit_phys) +
		      sizeof("#" UMS9117_SDBOOT_CONFIG)];
	struct bootm_info bmi;
	ulong fdt_high;
	int length;
	int ret;

	if (fdt_check_header((const void *)(uintptr_t)handoff->fit_phys) ||
	    fdt_totalsize((const void *)(uintptr_t)handoff->fit_phys) !=
		    fit_bytes ||
	    fit_check_format((const void *)(uintptr_t)handoff->fit_phys,
			     fit_bytes))
		return -EINVAL;
	/* Keep FIT hash checks explicit. */
	if (env_set("verify", UMS9117_SDBOOT_VERIFY_VALUE))
		return -EIO;
	length = snprintf(fit_spec, sizeof(fit_spec), "%x#%s",
			  handoff->fit_phys, UMS9117_SDBOOT_CONFIG);
	if (length < 0 || length >= sizeof(fit_spec))
		return -EINVAL;
	bootm_init(&bmi);
	bmi.addr_img = fit_spec;
	bmi.cmd_name = "sdboot";
	ret = bootm_run_states(&bmi, BOOTM_STATE_START | BOOTM_STATE_FINDOS);
	if (ret)
		return ret;
	ret = preflight_fit_selection(handoff, fit_bytes, bmi.images);
	if (ret)
		return ret;
	ret = bootm_run_states(&bmi, BOOTM_STATE_FINDOTHER);
	if (ret)
		return ret;
	ret = bootm_run_states(&bmi, BOOTM_STATE_LOADOS);
	if (ret)
		return ret;
	ret = validate_bootm_selection(handoff, fit_bytes, bmi.images,
				       zimage_bytes);
	if (ret)
		return ret;
	/* The verified archive already lies inside the reserved FIT load range. */
	if (env_set_hex("initrd_high", ~0UL))
		return -EIO;
	ret = bootm_run_states(&bmi, BOOTM_STATE_RAMDISK);
	if (ret || bmi.images->initrd_start != bmi.images->rd_start ||
	    bmi.images->initrd_end != bmi.images->rd_end)
		return ret ? ret : -EINVAL;
	fdt_high = handoff->dtb_phys + bmi.images->ft_len + CONFIG_SYS_FDT_PAD;
	if (env_set_hex("fdt_high", fdt_high))
		return -EIO;
	ret = bootm_run_states(&bmi, BOOTM_STATE_OS_PREP);
	if (ret)
		return ret;
	return pack_prepared_fdt(handoff, bmi.images, slot, dtb_bytes);
}

static int do_ums9117_sdboot(struct cmd_tbl *cmdtp, int flag, int argc,
			     char *const argv[])
{
	const struct fplinux_uboot_handoff *handoff =
		ums9117_uboot_handoff_get();
	const struct fplinux_stage0_ops *ops = ums9117_stage0_ops();
	struct mmc *mmc;
	uint32_t fit_bytes;
	uint32_t zimage_bytes;
	uint32_t dtb_bytes;
	char slot;
	int ret;
	enum fplinux_sdboot_failure_detail stage =
		FPLINUX_SDBOOT_FAILURE_HANDOFF;

	(void)cmdtp;
	(void)flag;
	(void)argc;
	(void)argv;
	if (!handoff || !ops || !handoff->fit_phys || !handoff->fit_limit)
		goto fail;
	ops->checkpoint(FPLINUX_STAGE0_CHECKPOINT_UBOOT_READY, 0U);
	stage = FPLINUX_SDBOOT_FAILURE_MMC;
	mmc = find_mmc_device(0);
	if (!mmc)
		goto fail;
	if (mmc_init(mmc))
		goto fail_release;
	stage = FPLINUX_SDBOOT_FAILURE_LOAD;
	ret = load_selected_fit(mmc, handoff, &fit_bytes, &slot);
	if (ret) {
		if (ret == -EFBIG)
			stage = FPLINUX_SDBOOT_FAILURE_BOOTM;
		goto fail_release;
	}
	ops->checkpoint(FPLINUX_STAGE0_CHECKPOINT_FIT_LOADED, fit_bytes);
	stage = FPLINUX_SDBOOT_FAILURE_BOOTM;
	ret = prepare_fit(handoff, fit_bytes, slot, &zimage_bytes, &dtb_bytes);
	if (ret)
		goto fail_release;
	stage = FPLINUX_SDBOOT_FAILURE_RELEASE;
	ums9117_mmc_release();
	ops->checkpoint(FPLINUX_STAGE0_CHECKPOINT_LINUX_READY, zimage_bytes);
	ops->finalize_and_boot(handoff->zimage_phys, zimage_bytes,
			       handoff->dtb_phys, dtb_bytes);

fail_release:
	ums9117_mmc_release();
fail:
	if (ops)
		ops->fail(FPLINUX_STAGE0_FAILURE_SDBOOT, stage);
	log_err("microSD boot stage %u failed\n", (unsigned int)stage);
	return CMD_RET_FAILURE;
}

U_BOOT_CMD(sdboot, 1, 0, do_ums9117_sdboot,
	   "verify FPLINUX.ITB and boot Linux from the UMS9117 microSD", "");
