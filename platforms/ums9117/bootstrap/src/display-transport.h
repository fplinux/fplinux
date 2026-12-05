/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_UMS9117_DISPLAY_TRANSPORT_H
#define FPLINUX_UMS9117_DISPLAY_TRANSPORT_H

#define UMS9117_LCD_SENDER_SPI_8BIT 1
#define UMS9117_LCD_SENDER_SPI_FIFO_8BIT 2

#if defined(FPLINUX_LCD_SENDER) && \
	FPLINUX_LCD_SENDER == UMS9117_LCD_SENDER_SPI_8BIT
static void spi_send(unsigned index, unsigned data);

static void ums9117_spi_8bit_send(unsigned index, unsigned data)
{
	uint32_t control = MEM4(0x70b00008);

	MEM4(0x70b00008) = (control & ~0x817cU) | (8U << 2);
	spi_send(index, data);
	/* Memory Write keeps CS selected for the pixel transfer. */
	if (index || data != 0x2cU)
		MEM4(0x70b00008) |= 0x100U;
}
#define FPLINUX_LCD_SEND ums9117_spi_8bit_send
#elif defined(FPLINUX_LCD_SENDER) && \
	FPLINUX_LCD_SENDER == UMS9117_LCD_SENDER_SPI_FIFO_8BIT
#define UMS9117_SPI_BASE_PHYS 0x70b00000U
#define UMS9117_SPI_TIMEOUT_MS 250U

static void ums9117_spi_wait(uint32_t offset, uint32_t mask, uint32_t value)
{
	uint32_t started = sys_timer_ms();

	while ((MEM4(UMS9117_SPI_BASE_PHYS + offset) & mask) != value) {
		if ((uint32_t)(sys_timer_ms() - started) >=
		    UMS9117_SPI_TIMEOUT_MS)
			ERR_EXIT("LCD SPI transfer timed out\n");
	}
}

static void ums9117_spi_fifo_8bit_send(unsigned index, unsigned data)
{
	uintptr_t base = UMS9117_SPI_BASE_PHYS;
	uint32_t control;

	control = (MEM4(base + 0x008) & ~0xf7cU) | (8U << 2);
	MEM4(base + 0x008) = control;
	control = MEM4(base + 0x054) & ~0x83ffU;
	if (index)
		control |= 0x8000U;
	MEM4(base + 0x054) = control;
	MEM4(base + 0x058) = (MEM4(base + 0x058) & ~0xffffU) | 1U;
	MEM4(base + 0x024) = 0x100U;
	MEM4(base + 0x064) |= 2U;
	MEM4(base + 0x000) = data;
	ums9117_spi_wait(0x028, 0x100, 0x100);
	MEM4(base + 0x024) = 0x100U;
	ums9117_spi_wait(0x034, 0x180, 0x080);
	MEM4(base + 0x054) |= 0x8000U;
	/* Memory Write keeps CS selected for the pixel transfer. */
	if (index || data != 0x2cU)
		MEM4(base + 0x008) |= 0x100U;
}
#define FPLINUX_LCD_SEND ums9117_spi_fifo_8bit_send
#endif
#endif
