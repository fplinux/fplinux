// SPDX-License-Identifier: GPL-2.0-only
/* Host sdboot consumer: real libfdt and SHA-256; fake MMC and bootm runtime. */
#include <blk.h>
#include <bootm.h>
#include <command.h>
#include <errno.h>
#include <image.h>
#include <mmc.h>
#include <openssl/sha.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <u-boot/sha256.h>

#include "stage0-handoff.h"

#define ARENA_BYTES 0x10000U
#define FIT_ADDRESS 0x10000000U
#define KERNEL_ADDRESS 0x10010000U
#define DTB_ADDRESS 0x10020000U
#define CARD_SECTOR_BYTES 512U
#define FIT_GUARD_BYTE 0x5a

extern struct cmd_tbl test_command;
static struct bootm_headers selected;
static struct mmc fake_mmc = { .version = SD_VERSION_SD,
			       .cid = { 1, 2, 3, 4 } };
static struct blk_desc fake_block = { .blksz = CARD_SECTOR_BYTES };
static FILE *card;
static jmp_buf finished;
static uint32_t failure;
static size_t fit_bytes;
static int expected_alignment;
static int released;
static int padded_fdt;
static int autonomous;
static const char *expected_usb_status;
static char expected_slot;
static lbaint_t bad_lba;
static int replace_card;
static unsigned int init_count;
static unsigned int reserved_reads;
static char fit_attempts[3];

static void fail(uint32_t code, uint32_t detail) __attribute__((noreturn));
static void finalize(uint32_t kernel, uint32_t kernel_size, uint32_t dtb,
		     uint32_t dtb_size) __attribute__((noreturn));

static struct fplinux_uboot_handoff handoff = {
	.fit_phys = FIT_ADDRESS,
	.fit_limit = ARENA_BYTES,
	.zimage_phys = KERNEL_ADDRESS,
	.zimage_limit = ARENA_BYTES,
	.dtb_phys = DTB_ADDRESS,
	.dtb_limit = ARENA_BYTES,
	.uboot_sha256 =
		"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
};

static int checkpoint(uint32_t code, uint32_t value)
{
	const unsigned char *fit = (const void *)(uintptr_t)FIT_ADDRESS;
	const void *dtb;
	size_t size;

	if (code != FPLINUX_STAGE0_CHECKPOINT_FIT_LOADED)
		return 0;
	fit_bytes = value;
	if (fit[handoff.fit_limit] != FIT_GUARD_BYTE)
		failure = UINT32_MAX;
	if (expected_alignment >= 0 &&
	    (fit_image_get_data(fit, fdt_path_offset(fit, "/images/fdt"), &dtb,
				&size) ||
	     (uintptr_t)dtb % 8 != expected_alignment))
		failure = UINT32_MAX;
	return 0;
}

static void fail(uint32_t code, uint32_t detail)
{
	if (!failure)
		failure = code == 2 ? detail : UINT32_MAX;
	longjmp(finished, 1);
}

static int padded_tree_handoff_valid(uint32_t dtb_bytes)
{
	static const unsigned char seed[] = {
		0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
	};
	static const char seed_name[] = "rng-seed";
	const unsigned char *tree = (const void *)(uintptr_t)DTB_ADDRESS;
	const void *value;
	size_t offset;
	unsigned names = 0;
	int length;
	int chosen;

	if (dtb_bytes >= 0x1000U || fdt_check_header(tree) ||
	    fdt_totalsize(tree) != dtb_bytes || dtb_bytes < sizeof(seed_name))
		return 0;
	chosen = fdt_path_offset(tree, "/chosen");
	if (chosen < 0)
		return 0;
	value = fdt_getprop(tree, chosen, "rng-seed", &length);
	if (!value || length != sizeof(seed) ||
	    memcmp(value, seed, sizeof(seed)))
		return 0;
	for (offset = 0; offset <= dtb_bytes - sizeof(seed_name); ++offset) {
		if (!memcmp(tree + offset, seed_name, sizeof(seed_name)))
			++names;
	}
	return names == 1;
}

static int session_handoff_valid(const void *tree, int autonomous_boot)
{
	static const struct {
		const char *name;
		unsigned char byte;
		int length;
	} credentials[] = {
		{ "fplinux,ssh-client-key", 0xb2, 68 },
		{ "fplinux,session-id", 0xc3, 32 },
		{ "fplinux,usb-session", 0xd4, 256 },
	};
	static const unsigned char features[] = { 0, 0, 0, 0x0b };
	static const unsigned char purpose[] = { 0, 0, 0, 0 };
	const unsigned char *value;
	int session = fdt_path_offset(tree, "/fplinux-session");
	int length;
	size_t i;
	int j;

	if (session < 0)
		return 0;
	value = fdt_getprop(tree, session, "compatible", &length);
	if (!value || length != sizeof("fplinux,ram-session") ||
	    memcmp(value, "fplinux,ram-session", length))
		return 0;
	value = fdt_getprop(tree, session, "fplinux,features", &length);
	if (!value || length != sizeof(features) ||
	    memcmp(value, features, sizeof(features)))
		return 0;
	value = fdt_getprop(tree, session, "fplinux,boot-purpose", &length);
	if (!value || length != sizeof(purpose) ||
	    memcmp(value, purpose, sizeof(purpose)))
		return 0;
	for (i = 0; i < sizeof(credentials) / sizeof(credentials[0]); ++i) {
		value = fdt_getprop(tree, session, credentials[i].name,
				    &length);
		if (autonomous_boot) {
			if (value)
				return 0;
			continue;
		}
		if (!value || length != credentials[i].length)
			return 0;
		for (j = 0; j < length; ++j) {
			if (value[j] != credentials[i].byte)
				return 0;
		}
	}
	return 1;
}

static void finalize(uint32_t kernel, uint32_t kernel_size, uint32_t dtb,
		     uint32_t dtb_size)
{
	const void *tree = (const void *)(uintptr_t)dtb;
	int chosen = fdt_path_offset(tree, "/chosen");
	int slot_length;
	const char *slot =
		fdt_getprop(tree, chosen, "fplinux,slot", &slot_length);

	if (kernel != KERNEL_ADDRESS || kernel_size != 64 ||
	    dtb != DTB_ADDRESS || !dtb_size)
		failure = UINT32_MAX;
	if (!slot || slot_length != 2 || slot[1] || slot[0] != expected_slot)
		failure = UINT32_MAX;
	if (padded_fdt && !padded_tree_handoff_valid(dtb_size)) {
		fputs("DTB handoff includes padding or changed the RNG property\n",
		      stderr);
		failure = UINT32_MAX;
	}
	if (autonomous || padded_fdt) {
		const char *entry =
			fdt_getprop(tree, chosen, "fplinux,boot-entry", NULL);

		if (!entry || strcmp(entry, autonomous ? "sd" : "usb") ||
		    !session_handoff_valid(tree, autonomous) ||
		    (autonomous &&
		     (fdt_getprop(tree, chosen, "rng-seed", NULL) ||
		      !fdt_getprop(tree, chosen, "linux,initrd-end", NULL))))
			failure = UINT32_MAX;
	}
	if (expected_usb_status) {
		int usb = fdt_path_offset(tree, "/usb");
		const char *status = fdt_getprop(tree, usb, "status", NULL);

		if (!status || strcmp(status, expected_usb_status)) {
			fprintf(stderr, "expected USB status %s, got %s\n",
				expected_usb_status,
				status ? status : "(missing)");
			failure = UINT32_MAX;
		}
	}
	longjmp(finished, 1);
}

static const struct fplinux_stage0_ops ops = {
	.checkpoint = checkpoint,
	.fail = fail,
	.finalize_and_boot = finalize,
};

const struct fplinux_uboot_handoff *ums9117_uboot_handoff_get(void)
{
	return &handoff;
}

const struct fplinux_stage0_ops *ums9117_stage0_ops(void)
{
	return &ops;
}

void ums9117_mmc_release(void)
{
	fake_mmc.initialized = 0;
	released = 1;
}

struct mmc *find_mmc_device(int device)
{
	return device == 0 ? &fake_mmc : NULL;
}

int mmc_init(struct mmc *mmc)
{
	if (mmc->initialized < 0)
		return -EIO;
	if (++init_count > 1 && replace_card)
		mmc->cid[0] = 5;
	mmc->initialized = 1;
	released = 0;
	return 0;
}

struct blk_desc *mmc_get_blk_desc(struct mmc *mmc)
{
	return mmc->initialized == 1 ? &fake_block : NULL;
}

unsigned long blk_dread(struct blk_desc *desc, lbaint_t start, lbaint_t count,
			void *buffer)
{
	char slot = start == 8192 ? 'a' : start == 32768 ? 'b' : '\0';
	size_t attempts = strlen(fit_attempts);

	if (start)
		++reserved_reads;
	if (slot) {
		if (attempts >= sizeof(fit_attempts) - 1)
			failure = UINT32_MAX;
		else
			fit_attempts[attempts] = slot;
	}
	if (desc != &fake_block || fake_mmc.initialized != 1 || !count ||
	    ((uintptr_t)buffer & 3U) || start >= desc->lba ||
	    count > desc->lba - start) {
		failure = UINT32_MAX;
		return 0;
	}
	if (bad_lba >= start && bad_lba - start < count) {
		/* The platform restores the slot after a failed MMC command. */
		fake_mmc.initialized = -1;
		return 0;
	}
	if (fseek(card, start * CARD_SECTOR_BYTES, SEEK_SET))
		return 0;
	return fread(buffer, CARD_SECTOR_BYTES, count, card);
}

void sha256_csum_wd(const unsigned char *input, unsigned int bytes,
		    unsigned char *digest, unsigned int chunk_bytes)
{
	(void)chunk_bytes;
	if (!SHA256(input, bytes, digest))
		abort();
}

int env_set(const char *name, const char *value)
{
	return strcmp(name, "verify") || strcmp(value, "yes");
}

int env_set_hex(const char *name, ulong value)
{
	if (!strcmp(name, "initrd_high"))
		return value != ~0UL;
	return strcmp(name, "fdt_high") || value <= DTB_ADDRESS;
}

/* U-Boot FIT accessors backed by the real libfdt ABI. */
int fit_check_format(const void *fit, ulong size)
{
	return fdt_check_header(fit) || fdt_totalsize(fit) != size;
}

int fit_conf_get_node(const void *fit, const char *name)
{
	return fdt_subnode_offset(fit, fdt_path_offset(fit, "/configurations"),
				  name);
}

int fit_conf_get_prop_node_index(const void *fit, int node, const char *name,
				 int index)
{
	const char *image = fdt_getprop(fit, node, name, NULL);

	return image && !index ?
		       fdt_subnode_offset(fit, fdt_path_offset(fit, "/images"),
					  image) :
		       -1;
}

int fit_image_get_data(const void *fit, int node, const void **data,
		       size_t *size)
{
	int length;

	*data = fdt_getprop(fit, node, "data", &length);
	*size = length > 0 ? (size_t)length : 0;
	return *data ? 0 : -1;
}

int fit_image_get_load(const void *fit, int node, ulong *load)
{
	int length;
	const uint32_t *value = fdt_getprop(fit, node, "load", &length);

	if (!value || length != 4)
		return -1;
	*load = be32toh(*value);
	return 0;
}

static int image_enum(const void *fit, int node, const char *property,
		      const char *name, uint8_t value, uint8_t *result)
{
	const char *actual = fdt_getprop(fit, node, property, NULL);

	if (!actual || strcmp(actual, name))
		return -1;
	*result = value;
	return 0;
}

int fit_image_get_type(const void *fit, int node, uint8_t *type)
{
	if (!image_enum(fit, node, "type", "kernel", IH_TYPE_KERNEL, type))
		return 0;
	if (!image_enum(fit, node, "type", "ramdisk", IH_TYPE_RAMDISK, type))
		return 0;
	return image_enum(fit, node, "type", "flat_dt", IH_TYPE_FLATDT, type);
}

int fit_image_get_arch(const void *fit, int node, uint8_t *arch)
{
	return image_enum(fit, node, "arch", "arm", IH_ARCH_ARM, arch);
}

int fit_image_get_comp(const void *fit, int node, uint8_t *comp)
{
	return image_enum(fit, node, "compression", "none", IH_COMP_NONE, comp);
}

int fit_image_get_os(const void *fit, int node, uint8_t *os)
{
	return image_enum(fit, node, "os", "linux", IH_OS_LINUX, os);
}

void bootm_init(struct bootm_info *bmi)
{
	memset(bmi, 0, sizeof(*bmi));
	bmi->images = &selected;
}

int bootm_run_states(struct bootm_info *bmi, int states)
{
	const void *fit = (const void *)(uintptr_t)FIT_ADDRESS;
	const void *data;
	size_t size;
	int node;

	if (states == (BOOTM_STATE_START | BOOTM_STATE_FINDOS)) {
		const char *config = strchr(bmi->addr_img, '#');

		if (!config || fit_conf_get_node(fit, config + 1) < 0)
			return -1;
		selected.fit_uname_cfg = config + 1;
		selected.fit_uname_os = "kernel";
		selected.fit_hdr_os = fit;
		node = fdt_path_offset(fit, "/images/kernel");
		selected.fit_noffset_os = node;
		fit_image_get_data(fit, node, &data, &size);
		selected.os.start = FIT_ADDRESS;
		selected.os.end = FIT_ADDRESS + fit_bytes;
		selected.os.load = KERNEL_ADDRESS;
		selected.os.image_len = size;
		selected.os.type = IH_TYPE_KERNEL;
		selected.os.arch = IH_ARCH_ARM;
		selected.os.os = IH_OS_LINUX;
		selected.os.comp = IH_COMP_NONE;
		selected.ep = KERNEL_ADDRESS;
	} else if (states == BOOTM_STATE_FINDOTHER) {
		node = fdt_path_offset(fit, "/images/fdt");
		fit_image_get_data(fit, node, &data, &size);
		selected.ft_addr = (void *)(uintptr_t)DTB_ADDRESS;
		/* Like U-Boot fit_image_load(): copy, then refuse a non-FDT subimage. */
		memcpy(selected.ft_addr, data, size);
		if (fdt_check_header(selected.ft_addr))
			return -1;
		selected.ft_len = fdt_totalsize(selected.ft_addr);
		selected.fit_hdr_fdt = fit;
		selected.fit_uname_fdt = "fdt";
		selected.fit_noffset_fdt = node;
		node = fdt_path_offset(fit, "/images/ramdisk");
		if (fit_image_get_data(fit, node, &data, &size))
			return -1;
		selected.fit_hdr_rd = fit;
		selected.fit_uname_rd = "ramdisk";
		selected.rd_start = (ulong)(uintptr_t)data;
		selected.rd_end = selected.rd_start + size;
	} else if (states == BOOTM_STATE_LOADOS) {
		fit_image_get_data(fit, selected.fit_noffset_os, &data, &size);
		memcpy((void *)(uintptr_t)KERNEL_ADDRESS, data, size);
	} else if (states == BOOTM_STATE_RAMDISK) {
		selected.initrd_start = selected.rd_start;
		selected.initrd_end = selected.rd_end;
	} else if (states == BOOTM_STATE_OS_PREP && autonomous) {
		int chosen;
		uint32_t end = htobe32(selected.initrd_end);

		if (fdt_open_into(selected.ft_addr, selected.ft_addr, 0x1000))
			return -1;
		chosen = fdt_path_offset(selected.ft_addr, "/chosen");
		if (fdt_setprop(selected.ft_addr, chosen, "linux,initrd-end",
				&end, sizeof(end)))
			return -1;
	} else if (states == BOOTM_STATE_OS_PREP && padded_fdt) {
		static const char stale_name[] = "rng-seed";
		unsigned char *tree = selected.ft_addr;
		size_t active_bytes = fdt_totalsize(tree);

		/* Model unused page padding left by the external bootm runtime. */
		if (active_bytes + 32U + sizeof(stale_name) > 0x1000U)
			return -1;
		memset(tree + active_bytes, 0, 0x1000U - active_bytes);
		memcpy(tree + active_bytes + 32U, stale_name,
		       sizeof(stale_name));
		((uint32_t *)tree)[1] = htobe32(0x1000U);
	}
	return 0;
}

int main(int argc, char **argv)
{
	unsigned char *fit;
	const char *setting;
	long size;
	int expected;

	if (argc < 5 || argc > 7)
		return 2;
	if (argc == 7)
		expected_usb_status = argv[6];
	if (argc >= 6) {
		if (!strcmp(argv[5], "padded-fdt")) {
			padded_fdt = 1;
		} else if (!strcmp(argv[5], "autonomous")) {
			autonomous = 1;
			handoff.entry = FPLINUX_UBOOT_ENTRY_SD;
		} else {
			return 2;
		}
	}
	expected_alignment = atoi(argv[2]);
	expected = atoi(argv[3]);
	expected_slot = argv[4][0];
	setting = getenv("FPLINUX_TEST_SDBOOT_BAD_LBA");
	bad_lba = setting ? strtoul(setting, NULL, 10) : ~0UL;
	setting = getenv("FPLINUX_TEST_SDBOOT_SECTOR_BYTES");
	if (setting)
		fake_block.blksz = strtoul(setting, NULL, 10);
	setting = getenv("FPLINUX_TEST_SDBOOT_FIT_LIMIT");
	if (setting)
		handoff.fit_limit = strtoul(setting, NULL, 10);
	replace_card = getenv("FPLINUX_TEST_SDBOOT_REPLACE_CARD") != NULL;
	fit = mmap((void *)(uintptr_t)FIT_ADDRESS, 3 * ARENA_BYTES,
		   PROT_READ | PROT_WRITE,
		   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (fit == MAP_FAILED || handoff.fit_limit > ARENA_BYTES)
		return 2;
	card = fopen(argv[1], "rb");
	if (!card || fseek(card, 0, SEEK_END))
		return 2;
	size = ftell(card);
	if (size < 0 || size % CARD_SECTOR_BYTES)
		return 2;
	fake_block.lba = size / CARD_SECTOR_BYTES;
	fit[handoff.fit_limit] = FIT_GUARD_BYTE;
	if (!setjmp(finished)) {
		test_command.command(&test_command, 0, 0, NULL);
		return 2;
	}
	printf("failure=%u released=%d reserved_reads=%u fit_attempts=%s\n",
	       failure, released, reserved_reads, fit_attempts);
	fclose(card);
	munmap(fit, 3 * ARENA_BYTES);
	return failure != (unsigned int)expected || !released;
}
