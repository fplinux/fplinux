// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdint.h>

static uint32_t registers[0x1000 / 4];

static struct {
	unsigned int brightness;
	uint8_t bl_extra[4];
} sys_data;

static uint32_t adi_read(uint32_t address)
{
	assert(address >= 0x40608000U && address < 0x40609000U);
	return registers[(address - 0x40608000U) / 4];
}

static void adi_write(uint32_t address, uint32_t value)
{
	assert(address >= 0x40608000U && address < 0x40609000U);
	registers[(address - 0x40608000U) / 4] = value;
}

#include "lcd_config.h"

int main(void)
{
	registers[0x180 / 4] = 0xa5a5;
	registers[0x1b8 / 4] = 0x1234;
	registers[0x1c4 / 4] = 0xabc0;
	registers[0x1c8 / 4] = 0x5a5a;
	registers[0x1d8 / 4] = 0xbeef;
	registers[0xc08 / 4] = 0x101;
	registers[0xc10 / 4] = 0x11;
	registers[0xdec / 4] = 0xffff;
	sys_data.bl_extra[3] = 0x22;
	sys_data.brightness = 50;

	FPLINUX_LCD_BACKLIGHT_INIT();
	assert(registers[0x180 / 4] == 0xa5a5);
	assert(registers[0xc08 / 4] == 0x301);
	assert(registers[0xc10 / 4] == 0x1091);
	assert(registers[0xdec / 4] == 0xfffa);
	assert(registers[0x1c8 / 4] == 0x5a00);
	FPLINUX_LCD_BACKLIGHT_START();
	assert(registers[0x1c4 / 4] == 0xabe2);
	assert(registers[0x1cc / 4] == 0x80ff);
	assert(registers[0x180 / 4] == 0xb5a5);
	assert(registers[0x1b8 / 4] == 0x1234);
	assert(registers[0x1d8 / 4] == 0xbeef);

	sys_data.brightness = 100;
	FPLINUX_LCD_BACKLIGHT_START();
	assert(registers[0x1cc / 4] == 0xffff);
	FPLINUX_LCD_BACKLIGHT_STOP();
	assert(registers[0x180 / 4] == 0xa5a5);
	sys_data.brightness = 0;
	FPLINUX_LCD_BACKLIGHT_START();
	assert(registers[0x180 / 4] == 0xa5a5);
	return 0;
}
