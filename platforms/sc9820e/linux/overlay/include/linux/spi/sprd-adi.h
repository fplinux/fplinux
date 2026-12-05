/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_SPRD_ADI_H
#define FPLINUX_SPRD_ADI_H

struct spi_device;

/* Final SC2721 power-off through r3p0 ADI, with local IRQs disabled. */
int sprd_adi_sc2721_power_off(struct spi_device *spi);

#endif
