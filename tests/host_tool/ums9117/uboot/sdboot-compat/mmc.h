/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_TEST_SDBOOT_MMC_H
#define FPLINUX_TEST_SDBOOT_MMC_H

#include <stdint.h>

#define SD_VERSION_SD (1U << 9)
#define IS_SD(mmc) ((mmc)->version & SD_VERSION_SD)

struct blk_desc;

struct mmc {
	int initialized;
	unsigned int version;
	uint32_t cid[4];
};
struct mmc *find_mmc_device(int device);
int mmc_init(struct mmc *mmc);
struct blk_desc *mmc_get_blk_desc(struct mmc *mmc);

#endif
