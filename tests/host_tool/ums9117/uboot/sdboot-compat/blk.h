/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_TEST_SDBOOT_BLK_H
#define FPLINUX_TEST_SDBOOT_BLK_H

typedef unsigned long lbaint_t;

struct blk_desc {
	lbaint_t lba;
	unsigned long blksz;
};

unsigned long blk_dread(struct blk_desc *desc, lbaint_t start, lbaint_t count,
			void *buffer);

#endif
