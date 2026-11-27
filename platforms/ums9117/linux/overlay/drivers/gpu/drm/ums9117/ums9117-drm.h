/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * UMS9117 DRM display profile contract.
 *
 * The build generates the OF match data from board panel profiles. The
 * core owns KMS and device lifetime; display operations own the LCDC
 * lifecycle, transfer completion, WLED and the fail-dark path. The common
 * SPI and LCM files own only their respective wire protocols.
 */
#ifndef FPLINUX_UMS9117_DRM_H
#define FPLINUX_UMS9117_DRM_H

#include <linux/types.h>

enum ums9117_drm_transport_kind {
	UMS9117_DRM_TRANSPORT_SPI1,
	UMS9117_DRM_TRANSPORT_LCM_DBI,
};

enum ums9117_drm_spi_mode {
	UMS9117_DRM_SPI_9BIT,
	UMS9117_DRM_SPI_RAW16,
	UMS9117_DRM_SPI_DUAL_DATA,
};

enum ums9117_drm_wled_mode {
	UMS9117_DRM_WLED_CURRENT,
	UMS9117_DRM_WLED_WHITE_PWM,
};

/*
 * A DCS command followed by zero or more byte parameters and an optional
 * delay. command == 0 with length == 0 is a delay-only script step.
 */
struct ums9117_drm_command {
	u8 command;
	u8 length;
	u16 delay_ms;
	u8 data[16];
};

/* Build-generated panel data; Devicetree selects a profile, not command bytes. */
struct ums9117_drm_profile {
	const char *name;
	enum ums9117_drm_transport_kind transport;
	const struct ums9117_drm_command *init;
	unsigned int init_count;
	/* Optional cold-start suffix after the shared initialization commands. */
	const struct ums9117_drm_command *init_finish;
	unsigned int init_finish_count;
	/* Reset and replay init before this suffix; NULL uses short DCS wake. */
	const struct ums9117_drm_command *wake_finish;
	unsigned int wake_finish_count;
	u16 width;
	u16 height;
	u16 reset_phase_ms;
	u16 reset_release_ms;
	u16 wake_reset_phase_ms;
	u16 display_off_ms;
	u16 sleep_in_ms;
	u16 sleep_out_ms;
	u16 spi_frame_clock_divider;
	/* Zero retains the shared initialization divider. */
	u16 spi_init_clock_divider;
	enum ums9117_drm_spi_mode spi_mode;
	/* LCDC CTRL bits required by this panel's transport. */
	u32 lcdc_ctrl_set;
	u32 lcdc_ctrl_clear;
};

#endif /* FPLINUX_UMS9117_DRM_H */
