// SPDX-License-Identifier: GPL-2.0-only
// fplinux-check: package-embedded
#include <common.h>
#include <errno.h>
#include <asm/arch/sprd_reg.h>
#include <asm/io.h>

#include "sc9820e-sd.h"

#define SD_REG(offset) (SPRD_SDIO0_BASE + (offset))
#define SD_COUNT 0x00
#define SD_BLOCK_SIZE 0x04
#define SD_ARGUMENT 0x08
#define SD_TRANSFER_MODE 0x0c
#define SD_RESPONSE 0x10
#define SD_PRESENT_STATE 0x24
#define SD_HOST_CONTROL 0x28
#define SD_POWER_CONTROL 0x29
#define SD_CLOCK_CONTROL 0x2c
#define SD_TIMEOUT_CONTROL 0x2e
#define SD_SOFTWARE_RESET 0x2f
#define SD_INT_STATUS 0x30
#define SD_INT_ENABLE 0x34
#define SD_SIGNAL_ENABLE 0x38
#define SD_HOST_CONTROL2 0x3e
#define SD_DMA_ADDRESS 0x58
#define SD_DELAY 0x204
#define SD_INVERT 0x208
#define SD_DEBOUNCE 0x28c

#define SD_CMD_INHIBIT BIT(0)
#define SD_DATA_INHIBIT BIT(1)
#define SD_CMD_RESP_MASK 3
#define SD_CMD_RESP_NONE 0
#define SD_CMD_RESP_LONG 1
#define SD_CMD_RESP_SHORT 2
#define SD_CMD_RESP_SHORT_BUSY 3
#define SD_CMD_CRC BIT(3)
#define SD_CMD_INDEX BIT(4)
#define SD_CMD_DATA BIT(5)
#define SD_CMD_SHORT (SD_CMD_RESP_SHORT | SD_CMD_CRC | SD_CMD_INDEX)
#define SD_CMD_LONG (SD_CMD_RESP_LONG | SD_CMD_CRC)
#define SD_TRANSFER_READ (BIT(4) | BIT(1) | BIT(0))
#define SD_INT_RESPONSE BIT(0)
#define SD_INT_DATA_END BIT(1)
#define SD_INT_ERROR BIT(15)
#define SD_INT_ERROR_MASK 0xffff8000U
#define SD_INT_ALL_MASK 0xffffffffU
#define SD_CLOCK_INT_EN BIT(0)
#define SD_CLOCK_INT_STABLE BIT(1)
#define SD_CLOCK_CARD_EN BIT(2)
#define SD_RESET_ALL BIT(0)
#define SD_RESET_CARD_N BIT(3)
#define SD_POWER_300_ON 0x0d
#define SD_R1_ERRORS 0xfdffe008U
#define SD_SECTOR_BYTES 512U
#define SD_PAGE_BYTES 4096U
#define SD_MAX_BLOCKS (12U * 1024U * 1024U / SD_SECTOR_BYTES)
#define SD_SPINS 2000000U
#define SD_GATE BIT(8)
#define SD_RESET BIT(11)
#define SD_OCR_30V (BIT(17) | BIT(18))
#define ADI_READ (SPRD_MISC_PHYS + 0x28)
#define ADI_DATA (SPRD_MISC_PHYS + 0x2c)
#define ADI_FIFO (SPRD_MISC_PHYS + 0x30)
#define ADI_EMPTY BIT(10)
#define SC2721_UNLOCK 0x6e7f
#define SC2721_UNLOCKED BIT(15)
#define SC2721_SD_VSEL ((3000000 - 1200000) / 10000)

static const u32 rails[] = {
	ANA_REG_GLB_LDO_SD_REG1,
	ANA_REG_GLB_LDO_SDIO_REG1,
	ANA_REG_GLB_LDO_SD_PD_REG,
	ANA_REG_GLB_LDO_SDIO_PD_REG,
};
static const u16 rail_masks[] = { 0xff, 0xff, BIT(0), BIT(0) };

static void update_reg(u32 reg, u32 mask, u32 bits)
{
	writel((readl(reg) & ~mask) | bits, reg);
}

static int poll_reg(u32 reg, u32 mask, u32 expected, ulong timeout)
{
	ulong start = get_timer(0);
	unsigned int i;

	for (i = 0; i < SD_SPINS; i++) {
		if ((readl(reg) & mask) == expected)
			return 0;
		if (get_timer(start) >= timeout)
			break;
	}
	return -ETIMEDOUT;
}

static int wait_ms(ulong delay)
{
	ulong start = get_timer(0);
	unsigned int i;

	for (i = 0; i < SD_SPINS; i++)
		if (get_timer(start) >= delay)
			return 0;
	return -ETIMEDOUT;
}

static int adi_read(u32 reg, u16 *value)
{
	u32 reply;
	int ret;

	writel(reg, ADI_READ);
	ret = poll_reg(ADI_DATA, BIT(31), 0, 10);
	if (ret)
		return ret;
	reply = readl(ADI_DATA);
	if (((reply >> 16) & 0x3fff) != ((reg & 0xffff) >> 2))
		return -EIO;
	*value = reply & 0xffff;
	return 0;
}

static int adi_write(u32 reg, u16 value)
{
	int ret = poll_reg(ADI_FIFO, ADI_EMPTY, ADI_EMPTY, 10);

	if (ret)
		return ret;
	writel(value, reg);
	return poll_reg(ADI_FIFO, ADI_EMPTY, ADI_EMPTY, 10);
}

static int adi_update(u32 reg, u16 mask, u16 bits)
{
	u16 old, value;
	int ret;

	ret = adi_read(reg, &old);
	if (ret)
		return ret;
	ret = adi_write(reg, (old & ~mask) | bits);
	if (ret)
		return ret;
	ret = adi_read(reg, &value);
	if (ret)
		return ret;
	return (value & mask) == bits ? 0 : -EIO;
}

static int wait_irq(u32 bit)
{
	ulong start = get_timer(0);
	unsigned int i;
	u32 status;

	for (i = 0; i < SD_SPINS; i++) {
		status = readl(SD_REG(SD_INT_STATUS));
		if (status & SD_INT_ERROR_MASK)
			return -EIO;
		if (status & bit) {
			writel(bit, SD_REG(SD_INT_STATUS));
			return 0;
		}
		if (get_timer(start) >= 250)
			break;
	}
	return -ETIMEDOUT;
}

static int issue_command(u32 index, u32 arg, u16 flags, u32 *reply,
			 bool *issued)
{
	u32 wait = SD_CMD_INHIBIT;
	u32 mode = 0;
	int ret;

	*issued = false;
	if ((flags & SD_CMD_DATA) ||
	    (flags & SD_CMD_RESP_MASK) == SD_CMD_RESP_SHORT_BUSY)
		wait |= SD_DATA_INHIBIT;
	ret = poll_reg(SD_REG(SD_PRESENT_STATE), wait, 0, 100);
	if (ret)
		return ret;
	if (flags & SD_CMD_DATA)
		mode = SD_TRANSFER_READ;
	writel(SD_INT_ALL_MASK, SD_REG(SD_INT_STATUS));
	writel(arg, SD_REG(SD_ARGUMENT));
	*issued = true;
	writel((((index & 0xff) << 8 | (flags & 0xff)) << 16) | mode,
	       SD_REG(SD_TRANSFER_MODE));
	ret = wait_irq(SD_INT_RESPONSE);
	if (ret)
		return ret;
	*reply = readl(SD_REG(SD_RESPONSE));
	if ((flags & SD_CMD_RESP_MASK) == SD_CMD_RESP_SHORT_BUSY)
		return wait_irq(SD_INT_DATA_END);
	return 0;
}

static int command(u32 index, u32 arg, u16 flags, u32 *reply)
{
	bool issued;

	return issue_command(index, arg, flags, reply, &issued);
}

static int reset_host(void)
{
	writeb(readb(SD_REG(SD_SOFTWARE_RESET)) | SD_RESET_ALL |
		       SD_RESET_CARD_N,
	       SD_REG(SD_SOFTWARE_RESET));
	return poll_reg(SD_REG(SD_CLOCK_CONTROL), SD_RESET_ALL << 24, 0, 100);
}

static bool prepare_dma(void)
{
	u32 mode, control;

	asm volatile("mrs %0, cpsr" : "=r"(mode));
	if ((mode & 0x1f) != 0x1a)
		return false;
	dcache_disable();
	asm volatile("dsb sy" : : : "memory");
	asm volatile("mrc p15, 4, %0, c1, c0, 0" : "=r"(control));
	/* DMA uses CPU addresses only with HYP translation and D-cache off. */
	return !(control & (BIT(0) | BIT(2)));
}

static int set_clock(u16 divider, bool invert)
{
	u16 clock = (divider << 8) | SD_CLOCK_INT_EN;
	u32 inversion = BIT(13) | BIT(21);
	int ret;

	writew(0, SD_REG(SD_CLOCK_CONTROL));
	writew(clock, SD_REG(SD_CLOCK_CONTROL));
	ret = poll_reg(SD_REG(SD_CLOCK_CONTROL), SD_CLOCK_INT_STABLE,
		       SD_CLOCK_INT_STABLE, 100);
	if (ret)
		return ret;
	update_reg(SD_REG(SD_INVERT), inversion, invert ? inversion : 0);
	if (invert)
		writel(0, SD_REG(SD_DELAY));
	writew(clock | SD_CLOCK_CARD_EN, SD_REG(SD_CLOCK_CONTROL));
	return 0;
}

int sc9820e_sd_close(struct sc9820e_sd *sd)
{
	unsigned int i;
	int cleanup = 0;

	if (!sd)
		return -EINVAL;
	sd->opened = 0;
	if (sd->host_enabled) {
		writel(0, SD_REG(SD_SIGNAL_ENABLE));
		writel(0, SD_REG(SD_INT_ENABLE));
		writew(0, SD_REG(SD_CLOCK_CONTROL));
		writel(SD_INT_ALL_MASK, SD_REG(SD_INT_STATUS));
		cleanup |= reset_host();
		update_reg(REG_AP_CLK_CORE_CGM_SDIO0_2X_CFG, 7, sd->mux);
		update_reg(REG_AP_AHB_AHB_EB, SD_GATE, sd->gate);
		sd->host_enabled = 0;
	}
	while (sd->touched) {
		i = --sd->touched;
		cleanup |= adi_update(rails[i], rail_masks[i],
				      sd->previous[i] & rail_masks[i]);
	}
	if (sd->power_saved && !(sd->protect & SC2721_UNLOCKED))
		cleanup |= adi_write(ANA_REG_GLB_PWR_WR_PROT_VALUE, 0);
	sd->power_saved = 0;
	sd->blocks = 0;
	sd->bounce_page = NULL;
	return cleanup ? -EIO : 0;
}

int sc9820e_sd_open(struct sc9820e_sd *sd, void *bounce_page)
{
	u32 resp, rca, csd_high, csd_low;
	unsigned int i;
	ulong started;
	int ret;

	if (!sd || !bounce_page || ((ulong)bounce_page & (SD_PAGE_BYTES - 1)) ||
	    (ulong)bounce_page > ~0UL - SD_PAGE_BYTES)
		return -EINVAL;
	memset(sd, 0, sizeof(*sd));
	sd->bounce_page = bounce_page;
	if (!prepare_dma())
		return -EBUSY;
	for (i = 0; i < ARRAY_SIZE(rails); i++) {
		ret = adi_read(rails[i], &sd->previous[i]);
		if (ret)
			return ret;
	}
	ret = adi_read(ANA_REG_GLB_PWR_WR_PROT_VALUE, &sd->protect);
	if (ret)
		return ret;
	sd->power_saved = 1;
	if (!(sd->protect & SC2721_UNLOCKED)) {
		ret = adi_write(ANA_REG_GLB_PWR_WR_PROT_VALUE, SC2721_UNLOCK);
		if (ret)
			goto fail;
	}
	for (; sd->touched < ARRAY_SIZE(rails);) {
		i = sd->touched++;
		ret = adi_update(rails[i], rail_masks[i],
				 i < 2 ? SC2721_SD_VSEL : 0);
		if (ret)
			goto fail;
	}
	ret = wait_ms(10);
	if (ret)
		goto fail;
	sd->gate = readl(REG_AP_AHB_AHB_EB) & SD_GATE;
	sd->mux = readl(REG_AP_CLK_CORE_CGM_SDIO0_2X_CFG) & 7;
	update_reg(REG_AP_CLK_CORE_CGM_SDIO0_2X_CFG, 7, 1);
	update_reg(REG_AP_AHB_AHB_EB, SD_GATE, SD_GATE);
	sd->host_enabled = 1;
	update_reg(REG_AP_AHB_AHB_RST, SD_RESET, SD_RESET);
	update_reg(REG_AP_AHB_AHB_RST, SD_RESET, 0);
	ret = reset_host();
	if (ret)
		goto fail;
	writew(readw(SD_REG(SD_HOST_CONTROL2)) & ~(BIT(13) | BIT(11)),
	       SD_REG(SD_HOST_CONTROL2));
	update_reg(SD_REG(SD_DEBOUNCE), BIT(0) | BIT(1), BIT(0) | BIT(1));
	writeb(0, SD_REG(SD_HOST_CONTROL));
	writeb(SD_POWER_300_ON, SD_REG(SD_POWER_CONTROL));
	writel(0, SD_REG(SD_SIGNAL_ENABLE));
	writel(SD_INT_RESPONSE | SD_INT_DATA_END | SD_INT_ERROR | (0x7f << 16),
	       SD_REG(SD_INT_ENABLE));
	writeb(0xe, SD_REG(SD_TIMEOUT_CONTROL));
	ret = set_clock(33, true);
	if (ret)
		goto fail;
	ret = wait_ms(2);
	if (ret)
		goto fail;
	ret = command(0, 0, SD_CMD_RESP_NONE, &resp);
	if (ret)
		goto fail;
	ret = wait_ms(2);
	if (ret)
		goto fail;
	ret = command(8, 0x1aa, SD_CMD_SHORT, &resp);
	if (ret)
		goto fail;
	if ((resp & 0xfff) != 0x1aa) {
		ret = -EIO;
		goto fail;
	}
	started = get_timer(0);
	for (i = 0; i < 128; i++) {
		ret = command(55, 0, SD_CMD_SHORT, &resp);
		if (ret)
			goto fail;
		if ((resp & (SD_R1_ERRORS | BIT(5))) != BIT(5)) {
			ret = -EIO;
			goto fail;
		}
		ret = command(41, BIT(30) | SD_OCR_30V, SD_CMD_RESP_SHORT,
			      &resp);
		if (ret)
			goto fail;
		if (resp & BIT(31))
			break;
		if (get_timer(started) >= 1000) {
			ret = -ETIMEDOUT;
			goto fail;
		}
		ret = wait_ms(10);
		if (ret)
			goto fail;
	}
	if ((resp & (BIT(31) | BIT(30))) != (BIT(31) | BIT(30))) {
		ret = (resp & BIT(31)) ? -EIO : -ETIMEDOUT;
		goto fail;
	}
	ret = command(2, 0, SD_CMD_LONG, &resp);
	if (ret)
		goto fail;
	ret = command(3, 0, SD_CMD_SHORT, &resp);
	if (ret)
		goto fail;
	if (resp & (BIT(15) | BIT(14) | BIT(13))) {
		ret = -EIO;
		goto fail;
	}
	rca = resp & 0xffff0000;
	if (!rca) {
		ret = -EIO;
		goto fail;
	}
	ret = command(9, rca, SD_CMD_LONG, &resp);
	if (ret)
		goto fail;
	csd_high = readl(SD_REG(SD_RESPONSE + 12));
	csd_low = readl(SD_REG(SD_RESPONSE + 4));
	if (((csd_high >> 22) & 3) != 1) {
		ret = -EIO;
		goto fail;
	}
	sd->blocks = ((u64)((csd_low >> 8) & 0x3fffff) + 1) << 10;
	ret = command(7, rca,
		      SD_CMD_RESP_SHORT_BUSY | SD_CMD_CRC | SD_CMD_INDEX,
		      &resp);
	if (ret)
		goto fail;
	if (resp & SD_R1_ERRORS) {
		ret = -EIO;
		goto fail;
	}
	/* The 52 MHz base and divider 1 produce 13 MHz. */
	ret = set_clock(1, false);
	if (ret)
		goto fail;
	sd->opened = 1;
	return 0;

fail:
	if (sc9820e_sd_close(sd))
		hang();
	return ret;
}

int sc9820e_sd_read(struct sc9820e_sd *sd, uint32_t lba, void *destination,
		    size_t blocks)
{
	ulong start = (ulong)destination;
	ulong dma;
	size_t bytes, i;
	u32 resp;
	bool issued;
	int ret;

	if (!sd || !sd->opened || blocks > SD_MAX_BLOCKS ||
	    (u64)lba + blocks > sd->blocks)
		return -EINVAL;
	if (!blocks)
		return 0;
	bytes = blocks * SD_SECTOR_BYTES;
	dma = (ulong)sd->bounce_page;
	if (!destination || start > ~0UL - bytes ||
	    (start < dma + SD_PAGE_BYTES && start + bytes > dma))
		return -EINVAL;
	for (i = 0; i < blocks; i++) {
		memset(sd->bounce_page, 0xa5, SD_SECTOR_BYTES);
		asm volatile("dsb sy" : : : "memory");
		writel(dma, SD_REG(SD_DMA_ADDRESS));
		writel(1, SD_REG(SD_COUNT));
		writew(SD_SECTOR_BYTES, SD_REG(SD_BLOCK_SIZE));
		/* Until DATA_END, returning could release a live DMA destination. */
		ret = issue_command(17, lba + i, SD_CMD_SHORT | SD_CMD_DATA,
				    &resp, &issued);
		if (ret && !issued)
			return ret;
		if (ret || (resp & SD_R1_ERRORS) || wait_irq(SD_INT_DATA_END))
			hang();
		asm volatile("dsb sy" : : : "memory");
		memcpy((u8 *)destination + i * SD_SECTOR_BYTES, sd->bounce_page,
		       SD_SECTOR_BYTES);
	}
	return 0;
}
