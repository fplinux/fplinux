// SPDX-License-Identifier: GPL-2.0-only

#include "fplinux-panel-data.h"

#define FPLINUX_LCD_BACKLIGHT_INIT konrow_backlight_init
#define FPLINUX_LCD_BACKLIGHT_START konrow_backlight_start
#define FPLINUX_LCD_BACKLIGHT_STOP konrow_backlight_stop

#define KONROW_WLED_CTRL_PHYS 0x40608180U
#define KONROW_WLED_CURRENT_PHYS 0x406081c4U
#define KONROW_WLED_PRESCALER_PHYS 0x406081c8U
#define KONROW_WLED_DUTY_PHYS 0x406081ccU
#define KONROW_WLED_MODULE_PHYS 0x40608c08U
#define KONROW_WLED_CLOCK_PHYS 0x40608c10U
#define KONROW_WLED_POWER_PHYS 0x40608decU

static void konrow_backlight_stop(void)
{
	adi_write(KONROW_WLED_CTRL_PHYS,
		  adi_read(KONROW_WLED_CTRL_PHYS) & ~0x1000U);
}

static void konrow_backlight_init(void)
{
	konrow_backlight_stop();
	adi_write(KONROW_WLED_MODULE_PHYS,
		  adi_read(KONROW_WLED_MODULE_PHYS) | 0x200U);
	adi_write(KONROW_WLED_CLOCK_PHYS,
		  adi_read(KONROW_WLED_CLOCK_PHYS) | 0x1080U);
	adi_write(KONROW_WLED_POWER_PHYS,
		  adi_read(KONROW_WLED_POWER_PHYS) & ~0x5U);
	adi_write(KONROW_WLED_PRESCALER_PHYS,
		  adi_read(KONROW_WLED_PRESCALER_PHYS) & ~0xffU);
}

static void konrow_backlight_start(void)
{
	unsigned int brightness = sys_data.brightness;

	if (brightness > 100)
		brightness = 100;
	if (!brightness) {
		konrow_backlight_stop();
		return;
	}
	adi_write(KONROW_WLED_CURRENT_PHYS,
		  (adi_read(KONROW_WLED_CURRENT_PHYS) & ~0x3fU) |
			  sys_data.bl_extra[3]);
	adi_write(KONROW_WLED_DUTY_PHYS,
		  (((brightness * 255U + 50U) / 100U) << 8) | 0xffU);
	adi_write(KONROW_WLED_CTRL_PHYS,
		  adi_read(KONROW_WLED_CTRL_PHYS) | 0x3000U);
}
