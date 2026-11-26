/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_TEST_SDBOOT_PART_DOS_H
#define FPLINUX_TEST_SDBOOT_PART_DOS_H

#include <linux/types.h>

#define DOS_PART_TBL_OFFSET 446U
#define DOS_PART_MAGIC_OFFSET 510U

typedef struct dos_partition {
	uint8_t boot_ind;
	uint8_t first_chs[3];
	uint8_t sys_ind;
	uint8_t last_chs[3];
	__le32 start_sect;
	__le32 nr_sects;
} __packed dos_partition_t;

#endif
