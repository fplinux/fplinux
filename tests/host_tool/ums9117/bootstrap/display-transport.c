// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

#define MEM4(address) (*(volatile uint32_t *)(uintptr_t)(address))
#define ERR_EXIT(...) abort()

uint32_t sys_timer_ms(void)
{
	return 0;
}

uint32_t adi_read(uint32_t address)
{
	(void)address;
	return 0;
}

void adi_write(uint32_t address, uint32_t value)
{
	(void)address;
	(void)value;
}

typedef struct {
	uint32_t id, mask;
	uint16_t width, height, access;
	uint8_t timing[6];
	struct {
		uint32_t hz;
	} spi;
	const uint8_t *commands;
} lcd_config_t;

#define LCM_CMD(command, length) (0x80 | (length)), (command)
#define LCM_DELAY(ms) (0x40 | (((ms) >> 8) & 0x1f)), ((ms) & 0xff)
#define LCM_END 0

#include "lcd_config.h"

static unsigned sent_index, sent_data, sent_control;

static void spi_send(unsigned index, unsigned data)
{
	sent_index = index;
	sent_data = data;
	sent_control = MEM4(0x70b00008);
}

#include "display-transport.h"

int main(void)
{
	void (*send)(unsigned, unsigned) = spi_send;
	void *mapping = mmap((void *)0x70b00000, 0x1000, PROT_READ | PROT_WRITE,
			     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
			     -1, 0);

	assert(mapping == (void *)0x70b00000);
	(void)lcd_config_t117;
	(void)fplinux_panel_pads;
#ifdef FPLINUX_BOARD_INIT
	if (0)
		FPLINUX_BOARD_INIT();
#endif
#ifdef FPLINUX_LCD_BACKLIGHT_START
	(void)&FPLINUX_LCD_BACKLIGHT_START;
#endif
#ifdef FPLINUX_LCD_SEND
	send = FPLINUX_LCD_SEND;
#endif
	MEM4(0x70b00028) = 0x100;
	MEM4(0x70b00034) = 0x80;
	MEM4(0x70b00008) = 0xffff;
	send(0, 0x2c);
	printf("memory %x %x %x %x\n", MEM4(0x70b00008), MEM4(0x70b00000),
	       sent_control, sent_data);
	MEM4(0x70b00008) = 0xffff;
	send(1, 0x55);
	printf("data %x %x %x %x %u\n", MEM4(0x70b00008), MEM4(0x70b00000),
	       sent_control, sent_data, sent_index);
	assert(munmap(mapping, 0x1000) == 0);
	return 0;
}
