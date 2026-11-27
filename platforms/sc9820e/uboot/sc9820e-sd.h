// SPDX-License-Identifier: GPL-2.0-only
#ifndef FPLINUX_SC9820E_SD_H
#define FPLINUX_SC9820E_SD_H

#include <linux/types.h>
#include <stddef.h>

struct sc9820e_sd {
	uint64_t blocks;
	void *bounce_page;
	uint16_t previous[4];
	uint16_t protect;
	uint32_t gate;
	uint32_t mux;
	unsigned int touched;
	unsigned int power_saved;
	unsigned int host_enabled;
	unsigned int opened;
};

/* The caller owns a disjoint, DMA-addressable 4 KiB aligned page and SDIO0. */
int sc9820e_sd_open(struct sc9820e_sd *sd, void *bounce_page);
int sc9820e_sd_read(struct sc9820e_sd *sd, uint32_t lba, void *destination,
		    size_t blocks);
/* A failed close prohibits handoff. */
int sc9820e_sd_close(struct sc9820e_sd *sd);

#endif
