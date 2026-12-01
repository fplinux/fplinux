// SPDX-License-Identifier: GPL-2.0-only
/*
 * UMS9117 cellular DSP loader.
 *
 * Loads the stock GSM/LTE CEVA layer-1 images into their fixed physical
 * regions and exposes a minimal sysfs interface for checking the result.
 * The header offset is configurable per image because the GSM partition has
 * a 0x80-byte "V1GGE_Bugid..." header while the LTE partition starts at 0.
 *
 * The optional "power_on" attribute reproduces the AON/PMU register sequence
 * reconstructed from the MOCOR CP (LTE ADX init) and polls for the DSP ready
 * magic in the LTE shared-memory page. It is opt-in: probing never touches
 * clocks or resets on its own. Enabling this driver requires the DSP regions
 * to be excluded from System RAM in the device tree.
 *
 * The stock CP also writes one calibration/NV configuration word into the LTE
 * shared page at +0xe00 before starting the DSP (FUN_811c2414). Its value is
 * derived from a runtime NV lookup that is not yet reproducible offline, so
 * "nv_stub" lets userspace supply the final word; "power_on" applies it after
 * the cold-start setup and before the AON vector handshake when configured.
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/errno.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/mailbox_client.h>
#include <linux/memblock.h>
#include <linux/mfd/syscon.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/nvmem-consumer.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>

/* Replay table generated from the live stock boot trace. */
#include "adx_replay_seq.h"

#define GSM_MAGIC "V1GGE_Bugid__990513_"

/* AON_APB (0x402e0000) offsets touched by the CP LTE ADX DSP init. */
#define AON_DSP_CTRL 0x24c /* bit0 = WTLCP_LDSP_BOOT */
#define AON_CLK_EB 0x130 /* APB_RST2; bit16 = WTLCP_LDSP_CORE_SRST (active high) */
#define AON_DSP_VEC 0x248 /* WTLCP_LDSP_BOOT_VECTOR */
#define AON_MISC_CFG 0x6c /* AON_REG_PROT; 0x9620 unlocks the LDSP registers */

/* AON clock/reset words the stock SPL sets up before Linux ever runs.  FDL1
 * RAM-boot skips that stage, so read them next to 0x130 and compare with the
 * live stock capture: 0x124=1, 0x134=0x3e300, 0x138=2, 0x13c=0x306.
 */
#define AON_CLK_124 0x124
#define AON_CLK_134 0x134
#define AON_CLK_138 0x138
#define AON_CLK_13C 0x13c
#define AON_DSP_VEC_LO 0x240
#define AON_DSP_VEC_HI 0x244

/* PMU power/sleep state words used by the sibling GSM DSP driver:
 * 0xc4 bits 4:0 (0 = on, 7 = off) and 0xd4 bits 7:4 (6 = awake).
 */
#define PMU_POWER_STATE 0x0c4
#define PMU_SLEEP_STATE 0x0d4

/* PMU_APB (0x402b0000) offsets written by pmu_dsp_cfg_80c25904(1).
 *
 * SPRD PMU exposes each register in three banks: the read/write register at
 * +0x0000, the write-one-to-set alias at +0x1000 and the write-one-to-clear
 * alias at +0x2000. The stock DSP code uses the clear aliases to release the
 * WTLCP power domains. Register names and bit meanings come from the vendor
 * U-Boot pmu_apb.h (arch-sharkle/chip_sharkle): each PD_*_CFG has
 * bit25 = FORCE_SHUTDOWN and bit24 = AUTO_SHUTDOWN_EN. Those aliases are
 * write-only, so read back the normal registers for diagnostics.
 */
#define PMU_WTLCP_SYS_CFG 0x0044 /* PD_WTLCP_SYS_CFG */
#define PMU_LDSP_CFG 0x0034 /* PD_WTLCP_LDSP_CFG (LTE DSP) */
#define PMU_SLEEP_CTRL 0x00cc /* WTLCP_FORCE_DEEP_SLEEP = bit17 */
#define PMU_PD_FORCE_SHUTDOWN BIT(25)
#define PMU_PD_AUTO_SHUTDOWN_EN BIT(24)
#define PMU_SET_BANK 0x1000
#define PMU_CLEAR_BANK 0x2000

/*
 * REG_PMU_APB_WTLCP_LDSP_CORE_INT_DISABLE (0x01b4), bit0. Live stock (LTE
 * registered) runs with it clear; a FPLinux release leaves it set. It masks
 * the interrupt input of the LTE DSP core, so the core can still execute its
 * polled boot ROM and cold entry (it writes e14 = 0x55555555) but never takes
 * the service interrupt that starts ADX. The CP image never writes this
 * register, so the boot chain is expected to clear it once after the release;
 * the driver re-clears it in a short loop right after the vector release.
 */
#define PMU_LDSP_CORE_INT_DISABLE 0x01b4
#define PMU_LDSP_CORE_INT_MASK BIT(0)

/* REG_PMU_APB_CP_SOFT_RST (0x00b0). The boot ROM leaves the whole WTLCP
 * subsystem and the DSP subsystem in soft reset: cold state is 0x107
 * (bit0 WTLCP_SOFT_RST, bit2 WTLCP_DSP_SYS_SRST, bit8 SP_SYS_SOFT_RST).
 * CP FUN_80C25928 releases bits 0 and 2 with a single clear-bank write of 5
 * before the LDSP core reset is deasserted. Without it the DSP never fetches
 * an instruction, even though PMU reports the LDSP power domain as ON.
 *
 * Differential capture (2026-11-25): a working stock modem runs with
 * 0x00b0 = 0x00000002, while FPLinux after the same release sequence reads
 * 0x00000102 - bit8 (SP_SYS_SOFT_RST) is still asserted.  dsp_hold sets the
 * whole 0x107, so bit8 is part of the DSP hold; leaving it set while the
 * boot ROM runs is exactly the "marker written, firmware stalls" signature.
 * Clear it with bits 0 and 2.
 */
#define PMU_CP_SOFT_RST 0x00b0
#define PMU_WTLCP_SOFT_RST BIT(0)
#define PMU_WTLCP_DSP_SYS_SRST BIT(2)
#define PMU_SP_SYS_SOFT_RST BIT(8)

/* WTLCP sub-domains with the same FORCE/AUTO_SHUTDOWN pair (pmu_apb.h).
 * pmu_dsp_cfg(1) only clears LDSP (0x34) and WTLCP_SYS (0x44); the LTE
 * P1/P2/P3/P4 and HU3GE_A domains are left to the boot chain. FDL1 RAM-boot
 * skips SPL/SML, so on this phone they can still be force-shutdown when the
 * LTE DSP is released: the LDSP core runs (writes e14) but its L1 datapath
 * blocks stay unpowered. spl_power_up clears the whole set.
 */
#define PMU_PD_WTLCP_LTE_P1 0x0028
#define PMU_PD_WTLCP_LTE_P2 0x002c
#define PMU_PD_WTLCP_TGDSP 0x0038
#define PMU_PD_WTLCP_HU3GE_A 0x003c
#define PMU_PD_WTLCP_LTE_P3 0x004c
#define PMU_PD_WTLCP_LTE_P4 0x0050
#define PMU_PD_CLEAR_BOTH (PMU_PD_FORCE_SHUTDOWN | PMU_PD_AUTO_SHUTDOWN_EN)

/* AON analog config the vendor SPL writes (pmu-dsp-power-sequencing note). */
#define AON_ANA_CFG 0x1144
#define AON_ANA_CFG_VALUE 26
/* Second (firmware-stage) DSP vector; stock reads 0x18000200 here after a
 * working boot. GSM wake vector is AON 0x250, status bit AON 0x254 bit0.
 */
#define AON_DSP_VEC_GSM 0x250
#define AON_DSP_VEC_GSM_STS 0x254

/*
 * GSM DSP (CEVA TeakLite-4) layout of this firmware.  The CP's BML loader
 * (sub_80AE1500 -> sub_80BC6990/94) reads the GSMDSPCODE partition raw to
 * 0x80100000 for 0x300000 bytes, header included.  The image begins with a
 * 0x80-byte header (magic, version, load fields) and the code entry is
 * image base + 0x80, i.e. 0x80100080 for the stock layout.  The itel IT9220
 * sibling places the same file at 0x80120000 and enters at 0x80120080, so
 * gsm_load_off selects the placement; the entry is always image+0x80.
 *
 * Verified on live stock 2026-12-01: 0x80100000 holds the "V1GGE" header,
 * 0x80100080 holds file offset 0x80, and the handshake words are 0x80100044
 * (0) and 0x80100048 (0xbb) - i.e. image-relative +0x44/+0x48, not the
 * +0x20044/+0x20048 the IT9220 layout uses.
 *
 * Cold start (CP sub_80ACFDD0): 0x130 bit17 hold, 0x254 bit0 off, 0x6c |=
 * 0x9620, 0x250 = vector >> 1, 10 us, 0x254 bit0 on, 0x130 bit17 release.
 * The DSP then writes 2 to the ready word at 0x801B8000 (RAM + 0xb8000).
 * Stock's prep (0x80F3F6B8) clears the two handshake words and block B.
 */
#define GSM_RAM_BASE 0x80100000
#define GSM_IMAGE_OFF_DEFAULT 0x0
#define GSM_ENTRY_OFF 0x80
#define GSM_READY_OFF 0xb8000
#define GSM_RUN_WORD_OFF 0x19ca4
/* Layer-1 parameter block in block A: +0 is the "parameters valid" word the
 * CP writes to 1 in 0x80ACFCD4 before the first cold release. */
#define GSM_PARAM_READY_OFF 0x19670
/* Handshake words live in the image header, right after the magic. */
#define GSM_IMAGE_44 0x44
#define GSM_IMAGE_48 0x48
#define GSM_BLOCK_B_OFF 0x2a8000
#define GSM_BLOCK_B_CLEAR 0xb0ac
#define GSM_DP_PHYS 0x00010000
#define GSM_DP_OFF 0xc00
#define GSM_DP_CLEAR 0xe00
#define GSM_DP_WINDOW 0x2000
/* CP sub_81146F1A writes 51 here just before every GSM start; the LTE ADX
 * path writes 17 to the same word (dsp_mode). It is the DSP boot mode word. */
#define GSM_DP_BOOT_MODE_OFF 0xbf8
#define GSM_DP_BOOT_MODE 0x33
#define AON_GSM_RST BIT(17) /* 0x130, active high */
#define AON_GSM_BOOT_EN BIT(0) /* 0x254 */
#define GSM_VECTOR_DEFAULT \
	((GSM_RAM_BASE + GSM_IMAGE_OFF_DEFAULT + GSM_ENTRY_OFF) >> 1) /* 0x40080040 */
#define GSM_READY_MAGIC 2

/* LTE DSP shared-memory page (0x80447000). */
/* FUN_811c2414 writes the NV-derived configuration word here. */
#define DSP_NV_STUB_OFFSET 0xe00
#define DSP_READY_OFFSET 0xe14
#define DSP_READY_MAGIC 0x22222222
/* The LTE DSP image writes this to e14 from its cold-boot path (the store is
 * visible in the image as "0x55555555 -> 0x40223f0a"). It is the only
 * positive proof that the core actually executed; the stock CP only waits
 * for DSP_READY_MAGIC on the wake/re-init path, never on first power-on.
 */
#define DSP_COLD_MAGIC 0x55555555
#define DSP_READY_POLLS 100
#define DSP_READY_DELAY_MS 10

/* LTE_adx_InitInterface (0x80d8903a) fills the rest of the shared page before
 * dsp_init_cold_dd8(): mode word 0, AON chip id and the two APCDAC
 * slope/intercept pairs.
 */
#define DSP_MODE_OFFSET 0xe0c
#define DSP_CHIP_ID_OFFSET 0xe18
#define DSP_APCDAC_P_SLOPE_OFFSET 0xe1c
#define DSP_APCDAC_P_INTERCEPT_OFFSET 0xe20
#define DSP_APCDAC_S_SLOPE_OFFSET 0xe24
#define DSP_APCDAC_S_INTERCEPT_OFFSET 0xe28

/* Get_APCDAC_Slope_And_Intercept: efuse block 24, slope=(w>>19)&0xfff,
 * intercept=w>>6 (drv_rf_ic.c). The kernel efuse nvmem exposes it at 0x60.
 */
#define DSP_APCDAC_EFUSE_OFFSET 0x60
#define DSP_APCDAC_SLOPE_SHIFT 19
#define DSP_APCDAC_SLOPE_MASK 0xfff
#define DSP_APCDAC_INTERCEPT_SHIFT 6

/* CP DAT_81147190 = 0x80448400; stored in AON_DSP_VEC as (addr >> 1). */
#define DSP_VECTOR_VALUE (0x80448400U >> 1)

/* AP-visible ADX window: the CP page table identity-maps VA 0xE400 to
 * physical 0xE400 (small pages). The vendor 0x5001F800 is DSP-local and
 * hangs the AP bus.
 */
#define DSP_ADX_PHYS 0x0000e400
#define DSP_ADX_WINDOW_SIZE 0x2000
#define DSP_ADX_CMD_IN 0x000
#define DSP_ADX_CMD_OUT 0x002
#define DSP_ADX_CMD0 0x004
#define DSP_ADX_CMD_PAYLOAD 0x0e0
#define DSP_ADX_RESP_WINDOW 0x17ec
/* Shared SRAM just past the ADX window (0xE400..0x103FF). The CP's
 * adx_rx_thread polls +0x10BF8 for 0x11 before arming the heartbeat, and
 * ring A's context words start at +0x10C00; both live in the 4 KiB page at
 * 0x10000 and need their own mapping. Ring A entries are at +0x11370 with the
 * u16 in/out indices at +0x113D0 (page 0x11000).
 */
#define DSP_SHARED_PAGE_PHYS 0x00010000
#define DSP_RING_A_PAGE_PHYS 0x00011000
#define DSP_SHARED_STATUS_OFF 0xbf8 /* 0x10BF8 */
/*
 * LTE_adx_InitInterface stores its mode argument (17) in the last word of the
 * ADX window, *0x10BF8, immediately before the cold release.  The AP reaches
 * that cell through the low internal-RAM page at PA 0x10000; the GSM DSP
 * driver maps the same page as its dual-port area at 0x10C00
 * (GSMDSP_DP_BASE).
 *
 * Measured 2026-11-24: the write sticks until the core is released, then the
 * cell reads back the DSP image's 0x5a5a5a5a fill, and ADX commands are still
 * not consumed.  The mode word alone is not the start condition; keep the
 * write for stock parity but do not expect it to unlock the transport.
 */
#define DSP_ADX_MODE_VALUE 0x11u
#define DSP_RING_A_OFF 0xc00 /* 0x10C00 */
#define DSP_RING_A_ENTRY_OFF 0x370 /* 0x11370 - page */
#define DSP_RING_A_INDEX_OFF 0x3d0 /* 0x113D0 - page */

/* DSP DDR scratch buffer the stock zeroes in LTE_adx_InitInterface before the
 * release (0x807EC440, 0x100 bytes). It is below the Linux memory node
 * (0x80800000), so it is not Linux RAM.
 */
#define DSP_DDR_BUFFER_PHYS 0x807ec400
#define DSP_DDR_BUFFER_OFF 0x40
#define DSP_DDR_BUFFER_SIZE 0x100

/*
 * The CP BSS holds the ADX ring/queue pointers.  The MOCOR DSP firmware is
 * linked against the same map and may read these words directly.  The DT
 * reserves 0x81700000..0x81800000 as "cp-globals", so the driver can publish
 * the stock values before releasing the DSP.
 */
#define CP_GLOBALS_PHYS 0x81700000
#define CP_GLOBALS_SIZE 0x00100000
#define CP_ADX_PTR_QUEUE 0x81790DB4
#define CP_ADX_PTR_BLK 0x81790DB8
#define CP_ADX_PTR_CMD 0x81790DC0
#define CP_ADX_PTR_UL 0x81790DC4

/*
 * CP DDR working blocks that lte_adx_init_interface() clears before the cold
 * release:
 *
 *   memset(0x819073D8, 0x9034);  four back-pointers at +12..+48
 *   memset(0x81E4AFC8, 0x198);
 *   memset(0x81E4B160, 0x22);
 *
 * Both windows are inside the kernel's memory node, so the DT carves them out
 * as no-map (dsp-adx blocks) or Linux would keep using the pages.
 */
#define CP_ADX_UL_PHYS 0x81907000
#define CP_ADX_UL_SIZE 0x0000a000
#define CP_ADX_UL_OFF 0x000003d8 /* 0x819073d8 */
#define CP_ADX_UL_LEN 0x00009034
#define CP_ADX_UL_SUB 0x00002400 /* 9216-byte descriptor groups */
#define CP_ADX_UL_SUB_OFF 0x34 /* first group at +52 */
#define CP_ADX_MISC_PHYS 0x81e4a000
#define CP_ADX_MISC_SIZE 0x00002000
#define CP_ADX_MISC1_OFF 0x00000fc8 /* 0x81e4afc8 */
#define CP_ADX_MISC1_LEN 0x00000198
#define CP_ADX_MISC2_OFF 0x00001160 /* 0x81e4b160 */
#define CP_ADX_MISC2_LEN 0x00000022
/* lte_adx_init_interface(): v2 = *(u16 **)0x81790DB8; *v2 = 0; v2[1] = 0;
 * zeroes the 4-byte response-block header at 0x81e4b184 (outside the 0x22-byte
 * MISC2 memset, so it must be cleared separately).
 */
#define CP_ADX_RESP_BLK_OFF 0x00001184 /* 0x81e4b184 */
#define CP_ADX_RESP_BLK_LEN 4

/* Exact values stock publishes in the CP BSS before the LTE cold release
 * (live capture 2026-12-01; see docs/evidence/stock-lte-adx-live-2026-12-01.md).
 * The queue/cmd/ul blocks live in the DSP share window; the response block is
 * the CP DDR page the DSP writes responses into.
 */
#define CP_ADX_PTR_QUEUE_VAL 0x0000e478
#define CP_ADX_PTR_BLK_VAL 0x81e4b184
#define CP_ADX_PTR_CMD_VAL 0x0000e400
#define CP_ADX_PTR_UL_VAL 0x0000e444
#define CP_ADX_STATE_D80 0x81790d80
#define CP_ADX_STATE_D92 0x81790d92
#define CP_ADX_STATE_D96 0x81790d96
#define CP_ADX_STATE_DA8 0x81790da8

/* LTE DSP on-chip share SRAM (vendor U-Boot sharklj1_modem.h):
 *   DSP_BOOT_IRAM_START  0x5001F000 (2K)
 *   LDSP_SHARE_MEM_START 0x5001F800 (10K)  <- CP ADX region [0xE400,0x10C00)
 *   TGDSP_SHARE_MEM_START 0x50022000 (4K)
 * Those are the DSP-local addresses. The AP cannot use them (0x5001F800 hangs
 * the bus); the CP page table identity-maps the window at PA 0xE400, so Linux
 * ioremaps 0xE400. Validated 2026-11-22: the first word reads 0 (idle ring).
 *
 * ADX control-block layout at PA 0xE400:
 *   0xE400 command block (0x44): u16 in, u16 out, 8 x 8-byte descriptors
 *   0xE444 UL data block (0x34)
 *   0xE478 response block (0x34)
 *   0xE4E0 command payload, 0xFBEC response payload
 */


/* CP FUN_811c2458 stages 55 NV records contiguously at 0x80670000 (offset
 * 0x228000 inside the 0x80448000 LTE load window) for 456124 bytes.
 */
#define LTE_NV_STAGE_OFFSET 0x228000
#define LTE_NV_STAGE_SIZE 456124

/* The stock CP downloader (FUN_80BC699A) copies exactly this many bytes of the
 * LTE DSP image; the prepared container is padded to 0x300000 with a small
 * trailer that is not part of the DSP image.
 */
#define LTE_IMAGE_COPY_SIZE 0x2E4000

#define LTEC_MAGIC "LTEC"
#define LTEC_VERSION 1

struct dsp_image {
	const char *name;
	phys_addr_t phys;
	size_t region;
	size_t header;
	/* Exact byte count the stock CP copies, 0 to use the whole file. */
	size_t limit;
};

struct ums9117_modem {
	struct device *dev;
	struct dsp_image gsm;
	struct dsp_image lte;
	void __iomem *gsm_virt;
	void __iomem *lte_virt;
	void __iomem *shared_virt;
	void __iomem *adx;
	void __iomem *adx_alt;
	void __iomem *dsp_ddr;
	void __iomem *adx_ul;   /* CP DDR ADX working block 0x819073D8 */
	void __iomem *adx_misc; /* CP DDR ADX blocks 0x81E4AFC8/0x81E4B160 */
	void __iomem *cp_globals;
	struct regmap *aon_apb;
	struct regmap *pmu_apb;
	struct mbox_client mbox_client;
	struct mbox_chan *dsp_chan;
	struct class *status_class;
	struct device *status_dev;
	u32 nv_stub;
	bool nv_stub_set;
	u32 nv_e00_hi;
	bool nv_e00_hi_set;
	u32 nv_e04_mask;
	bool nv_e04_mask_set;
	/* Shared-page calibration context (LTE_adx_InitInterface). */
	struct nvmem_cell *apcdac_cell;
	u32 apcdac_word;
	bool apcdac_word_set;
	u32 chip_id;
	bool chip_id_set;
	bool gsm_loaded;
	bool lte_loaded;
	bool lte_nv_staged;
	bool block_is_pmu;
	u32 block_base;
	bool ldsp_int_unmask;
	/* Delay between the AON 0x248 vector write and the 0x24c boot-enable.
	 * The stock GSM sibling driver uses 10 us here; the LTE path had none.
	 */
	u32 ldsp_boot_delay_us;
	/* GSM DSP bring-up: where the image is written in the region and the
	 * boot vector (DSP word address) written to AON 0x250.
	 */
	u32 gsm_load_off;
	u32 gsm_vector;
	u32 gsm_ready;
	u32 gsm_started_ms;
	/* First start uses the cold path (ready word 0, DSP writes 2); later
	 * starts must pre-set the ready word to 1 or the DSP stalls.
	 */
	bool gsm_started_once;
	/* Stock writes the dual-port mode word (0x10bf8 = 0x33) only from the
	 * restart 0x80ACFE40, not from the cold start 0x80DD8868.  This knob
	 * forces the old unconditional write for A/B testing.
	 */
	bool gsm_force_mode;
	u32 gsm_peek_off;
	u32 gsm_peek_words;
	unsigned int mbox_rx_count;
	u32 mbox_rx_last[2];
	/* Optional LTE calibration container (LTEC) used for P0 NV staging. */
	const char *lte_calib_name;
	/*
	 * Published by the Linux NAS/AT producer through sysfs. -1 and an empty
	 * name mean unknown; the loader never guesses either value from the DSP.
	 */
	int signal_level;
	char operator_name[64];
};

struct ltec_record {
	u16 id;
	u16 reserved;
	u32 len;
};

static int load_one(struct ums9117_modem *modem, const struct dsp_image *img,
		    void __iomem *virt, size_t region, bool check_magic)
{
	const struct firmware *fw;
	const u8 *payload;
	size_t len;
	int ret;

	ret = request_firmware_direct(&fw, img->name, modem->dev);
	if (ret) {
		dev_err(modem->dev, "failed to load %s: %d\n", img->name, ret);
		return ret;
	}
	if (fw->size <= img->header) {
		dev_err(modem->dev, "%s too small (%zu)\n", img->name,
			fw->size);
		ret = -EINVAL;
		goto out;
	}
	if (check_magic && memcmp(fw->data, GSM_MAGIC, strlen(GSM_MAGIC))) {
		dev_err(modem->dev, "%s bad magic\n", img->name);
		ret = -EINVAL;
		goto out;
	}

	payload = fw->data + img->header;
	len = fw->size - img->header;
	if (img->limit && len > img->limit) {
		dev_info(modem->dev,
			 "%s: copying %zu of %zu bytes (stock CP size)\n",
			 img->name, img->limit, len);
		len = img->limit;
	}
	if (len > region) {
		dev_warn(modem->dev, "%s truncated to region (%zu > %zu)\n",
			 img->name, len, region);
		len = region;
	}

	memcpy_toio(virt, payload, len);
	memset_io((void __iomem *)((uintptr_t)virt + len), 0, region - len);
	dev_info(modem->dev, "loaded %s: %zu bytes at %pa\n", img->name, len,
		 &img->phys);
out:
	release_firmware(fw);
	return ret;
}

static int load_gsm(struct ums9117_modem *modem)
{
	size_t off = modem->gsm_load_off;
	size_t region = modem->gsm.region;
	int ret;

	if (modem->gsm_loaded)
		return 0;
	if (off >= region)
		return -EINVAL;
	/*
	 * With the IT9220 layout the image starts at 0x80120000 and the
	 * 0x20000 bytes below it are shared block A, not image. Stock leaves
	 * block A for the layer-1 parameter staging (sub_80B49FEA writes it);
	 * a fresh boot has it zeroed, and the DSP's boot code reads it. Zero it
	 * so a previous layout-A load cannot leave image bytes there.
	 */
	if (off) {
		memset_io(modem->gsm_virt, 0, off);
		dev_info(modem->dev, "GSM block A (%zu bytes) zeroed\n", off);
	}
	ret = load_one(modem, &modem->gsm,
		       (void __iomem *)((uintptr_t)modem->gsm_virt + off),
		       region - off, true);
	if (!ret)
		modem->gsm_loaded = true;
	return ret;
}

static int load_lte(struct ums9117_modem *modem)
{
	int ret;

	if (modem->lte_loaded)
		return 0;
	ret = load_one(modem, &modem->lte, modem->lte_virt,
		       modem->lte.region, false);
	if (!ret)
		modem->lte_loaded = true;
	return ret;
}

static int dsp_ready(struct ums9117_modem *modem)
{
	return readl(modem->shared_virt + DSP_READY_OFFSET) == DSP_READY_MAGIC;
}

static void ums9117_modem_rx(struct mbox_client *cl, void *msg)
{
	struct ums9117_modem *modem = dev_get_drvdata(cl->dev);
	u32 *words = msg;

	modem->mbox_rx_count++;
	if (words) {
		modem->mbox_rx_last[0] = words[0];
		modem->mbox_rx_last[1] = words[1];
		dev_info(modem->dev, "DSP mbox rx: %08x %08x (count=%u)\n",
			 words[0], words[1], modem->mbox_rx_count);
	} else {
		dev_info(modem->dev, "DSP mbox rx: (null) (count=%u)\n",
			 modem->mbox_rx_count);
	}
}

/*
 * FUN_811c2458 staging order (decoded from CP payload): 55 physical LTE NV
 * records copied contiguously to 0x80670000. Total 456124 bytes. The source
 * is the LTEC calibration container (physical NV ids).
 */
static const u16 lte_nv_stage_ids[55] = {
	0x0a05, 0x09c4, 0x0a04, 0x09c8, 0x09c9, 0x09ca, 0x09cb, 0x09cc,
	0x09cd, 0x09ce, 0x09cf, 0x09d0, 0x09d1, 0x09d2, 0x09d3, 0x09d4,
	0x09d5, 0x09d6, 0x09d7, 0x0a01, 0x0a02, 0x0a08, 0x0a09, 0x0a0a,
	0x0a28, 0x0a30, 0x0a29, 0x0a31, 0x0a32, 0x0a33, 0x0a26, 0x0a2c,
	0x0a2f, 0x0a2d, 0x0a2b, 0x0a2e, 0x0a21, 0x0a22, 0x0a27, 0x0a23,
	0x0a24, 0x0a34, 0x0a35, 0x0a25, 0x0a2a, 0x0514, 0x0519, 0x051a,
	0x051f, 0x051c, 0x0528, 0x0841, 0x09c7, 0x051e, 0x0aa2,
};

static const struct firmware *ltec_find_record(const struct firmware *fw,
					       u16 id, const u8 **data,
					       u32 *len)
{
	const u8 *p = fw->data;
	size_t off;
	u16 magic_ver_src[4];
	u32 count;
	u32 i;

	if (fw->size < 12)
		return NULL;
	/* header: magic[4], version u16, source u16, count u32 */
	if (memcmp(p, LTEC_MAGIC, 4) != 0)
		return NULL;
	/* version */ if (get_unaligned_le16(p + 4) != LTEC_VERSION)
		return NULL;
	count = get_unaligned_le32(p + 8);
	off = 12;
	for (i = 0; i < count; i++) {
		u16 rid, rsv;
		u32 rlen, pad;

		if (off + 8 > fw->size)
			return NULL;
		rid = get_unaligned_le16(p + off);
		rsv = get_unaligned_le16(p + off + 2);
		rlen = get_unaligned_le32(p + off + 4);
		(void)rsv;
		off += 8;
		pad = (rlen + 3) & ~3U;
		if (off + pad > fw->size)
			return NULL;
		if (rid == id) {
			*data = p + off;
			*len = rlen;
			return fw;
		}
		off += pad;
	}
	(void)magic_ver_src;
	return NULL;
}

/* Stage calibration NV records in CP FUN_811c2458 order and derive +e00/+e04
 * side effects (FUN_811c2414 / tail). Best-effort: uses saved phone data only.
 */
static int dsp_stage_lte_calibration(struct ums9117_modem *modem)
{
	const struct firmware *fw;
	const u8 *rec;
	u32 rec_len, nv9 = 0;
	size_t off = 0;
	int i, ret;
	u32 e00, e04;

	modem->lte_nv_staged = false;
	if (!modem->lte_virt || !modem->shared_virt || !modem->lte_calib_name)
		return 0;
	if (LTE_NV_STAGE_OFFSET + LTE_NV_STAGE_SIZE > modem->lte.region)
		return -EINVAL;

	ret = request_firmware_direct(&fw, modem->lte_calib_name, modem->dev);
	if (ret) {
		dev_warn(modem->dev, "LTE calib %s unavailable: %d\n",
			 modem->lte_calib_name, ret);
		return 0;
	}
	if (fw->size < 12 || memcmp(fw->data, LTEC_MAGIC, 4) != 0) {
		dev_warn(modem->dev, "LTE calib %s has bad header\n",
			 modem->lte_calib_name);
		release_firmware(fw);
		return 0;
	}

	for (i = 0; i < 55; i++) {
		rec = NULL;
		rec_len = 0;
		if (!ltec_find_record(fw, lte_nv_stage_ids[i], &rec,
				      &rec_len)) {
			dev_warn(modem->dev,
				 "LTE calib missing NV 0x%04x at stage %d\n",
				 lte_nv_stage_ids[i], i);
			release_firmware(fw);
			return 0;
		}
		memcpy_toio(modem->lte_virt + LTE_NV_STAGE_OFFSET + off, rec,
			    rec_len);
		off += rec_len;
	}
	if (off != LTE_NV_STAGE_SIZE)
		dev_warn(modem->dev, "LTE NV staged %zu bytes (expected %u)\n",
			 off, LTE_NV_STAGE_SIZE);

	/* FUN_811c2414: +e00 = NV9_u32 (logical 9, physical 0x09c3) with its
	 * runtime-derived high half OR'ed in. NV9 is 4 bytes in saved data.
	 */
	rec = NULL;
	rec_len = 0;
	if (ltec_find_record(fw, 0x09c3, &rec, &rec_len) && rec_len >= 4)
		nv9 = get_unaligned_le32(rec);
	e00 = nv9;
	if (modem->nv_e00_hi_set)
		e00 |= (modem->nv_e00_hi & 0xffffu) << 16;
	if (modem->nv_stub_set)
		e00 = modem->nv_stub; /* explicit full override */
	writel(e00, modem->shared_virt + DSP_NV_STUB_OFFSET);

	/* FUN_811c2458 tail: *(+e04) |= (*(0x8198a7d8)+0x2c & ~0xf). Runtime
	 * source unknown outside MOCOR; apply optional mask if provided.
	 */
	if (modem->nv_e04_mask_set) {
		e04 = readl(modem->shared_virt + 0xe04);
		e04 |= modem->nv_e04_mask;
		writel(e04, modem->shared_virt + 0xe04);
	}

	modem->lte_nv_staged = true;
	dev_info(modem->dev,
		 "LTE NV staged %zu bytes from %s; nv9=0x%08x e00=0x%08x e04=0x%08x\n",
		 off, modem->lte_calib_name, nv9,
		 readl(modem->shared_virt + DSP_NV_STUB_OFFSET),
		 readl(modem->shared_virt + 0xe04));
	release_firmware(fw);
	return 0;
}

/* Reproduce the AON/PMU sequence from the CP LTE ADX DSP init. */
/* The CP only asks the DSP for a ready reply, and polls the shared magic,
 * when re-initialising an already-started DSP (FUN_81146c3a else branch).
 * The cold-start branch performs the register sequence below and returns
 * without touching the mailbox or the magic, so keep that handshake opt-in.
 */
static int dsp_handshake(struct ums9117_modem *modem)
{
	int ret, i;

	if (!modem->shared_virt)
		return -ENODEV;
	if (!modem->dsp_chan) {
		dev_warn(modem->dev,
			 "no DSP mailbox channel; skipping start command\n");
	} else {
		u32 msg[2] = { 0, 0 };

		ret = mbox_send_message(modem->dsp_chan, msg);
		if (ret < 0)
			return ret;
	}

	for (i = 0; i < DSP_READY_POLLS; i++) {
		if (dsp_ready(modem))
			return 0;
		mdelay(DSP_READY_DELAY_MS);
	}
	return -ETIMEDOUT;
}

/* Fill the APCDAC/chip-id fields of the LTE shared page exactly like the stock
 * LTE_adx_InitInterface() does before dsp_init_cold_dd8(). The DSP startup code
 * reads this context, so leaving the page uninitialised leaves random DDR
 * values where the firmware expects RF compensation data.
 */
static void dsp_apply_apcdac(struct ums9117_modem *modem)
{
	u32 slope = 0, intercept = 0;

	if (!modem->shared_virt)
		return;

	if (modem->apcdac_word_set) {
		slope = (modem->apcdac_word >> DSP_APCDAC_SLOPE_SHIFT) &
			DSP_APCDAC_SLOPE_MASK;
		intercept = modem->apcdac_word >> DSP_APCDAC_INTERCEPT_SHIFT;
	}

	writel(slope, modem->shared_virt + DSP_APCDAC_P_SLOPE_OFFSET);
	writel(intercept, modem->shared_virt + DSP_APCDAC_P_INTERCEPT_OFFSET);
	writel(slope, modem->shared_virt + DSP_APCDAC_S_SLOPE_OFFSET);
	writel(intercept, modem->shared_virt + DSP_APCDAC_S_INTERCEPT_OFFSET);
}

/* LTE_adx_InitInterface() zeroes the ADX command/UL/response blocks and the
 * DSP DDR scratch buffer before the release. The blocks are reachable at PA
 * 0xE400 (identity-mapped), and the DDR buffer sits below Linux RAM.
 */
static void dsp_adx_init(struct ums9117_modem *modem)
{
	if (!modem->adx)
		return;

	/*
	 * These blocks are System RAM reserved by the DTB without no-map, so
	 * they keep their normal cacheable linear mapping. Use that mapping
	 * (memremap WB) and clean the cache afterwards so the DSP, which is
	 * not coherent, sees the writes. Never scribble if the reservation is
	 * missing: that memory belongs to the allocator.
	 */
	if (!modem->adx_ul &&
	    memblock_is_region_reserved(CP_ADX_UL_PHYS, CP_ADX_UL_SIZE))
		modem->adx_ul = memremap(CP_ADX_UL_PHYS, CP_ADX_UL_SIZE,
					 MEMREMAP_WB);
	if (!modem->adx_misc &&
	    memblock_is_region_reserved(CP_ADX_MISC_PHYS, CP_ADX_MISC_SIZE))
		modem->adx_misc = memremap(CP_ADX_MISC_PHYS, CP_ADX_MISC_SIZE,
					   MEMREMAP_WB);
	if (!modem->adx_ul || !modem->adx_misc)
		dev_warn(modem->dev, "CP ADX DDR blocks unavailable\n");

	memset_io(modem->adx, 0, 0x44);
	memset_io(modem->adx + 0x44, 0, 0x34);
	/* Stock clears the full response queue: 4-byte header + 12 x 8 entries. */
	memset_io(modem->adx + 0x78, 0, 0x64);
	if (modem->dsp_ddr)
		memset_io(modem->dsp_ddr + DSP_DDR_BUFFER_OFF, 0,
			  DSP_DDR_BUFFER_SIZE);
	if (modem->adx_misc) {
		memset_io(modem->adx_misc + CP_ADX_MISC1_OFF, 0,
			  CP_ADX_MISC1_LEN);
		memset_io(modem->adx_misc + CP_ADX_MISC2_OFF, 0,
			  CP_ADX_MISC2_LEN);
		/* Stock zeroes the response-block header separately. */
		memset_io(modem->adx_misc + CP_ADX_RESP_BLK_OFF, 0,
			  CP_ADX_RESP_BLK_LEN);
		dma_sync_single_for_device(modem->dev, CP_ADX_MISC_PHYS,
					   CP_ADX_MISC_SIZE, DMA_TO_DEVICE);
	}
	if (modem->adx_ul) {
		u32 base = CP_ADX_UL_PHYS + CP_ADX_UL_OFF;
		int i;

		memset_io(modem->adx_ul + CP_ADX_UL_OFF, 0, CP_ADX_UL_LEN);
		/* Stock links four 9216-byte descriptor groups; the word at
		 * +12*(i+1) points at base + 9216*i + 52.
		 */
		for (i = 0; i < 4; i++)
			writel(base + CP_ADX_UL_SUB * i + CP_ADX_UL_SUB_OFF,
			       modem->adx_ul + CP_ADX_UL_OFF + 12 * (i + 1));
		dma_sync_single_for_device(modem->dev, CP_ADX_UL_PHYS,
					   CP_ADX_UL_SIZE, DMA_TO_DEVICE);
	}
	dev_info(modem->dev, "ADX working blocks cleared (SRAM + CP DDR)\n");
}

static void dsp_publish_adx_globals(struct ums9117_modem *modem)
{
	if (!modem->cp_globals)
		return;

	writel(CP_ADX_PTR_QUEUE_VAL, modem->cp_globals +
				    (CP_ADX_PTR_QUEUE - CP_GLOBALS_PHYS));
	writel(CP_ADX_PTR_BLK_VAL, modem->cp_globals +
				  (CP_ADX_PTR_BLK - CP_GLOBALS_PHYS));
	writel(CP_ADX_PTR_CMD_VAL, modem->cp_globals +
				  (CP_ADX_PTR_CMD - CP_GLOBALS_PHYS));
	writel(CP_ADX_PTR_UL_VAL, modem->cp_globals +
				 (CP_ADX_PTR_UL - CP_GLOBALS_PHYS));

	/* lte_adx_init_interface() state words. */
	writew(0, modem->cp_globals +
		   (CP_ADX_STATE_D80 - CP_GLOBALS_PHYS));
	writew(0, modem->cp_globals +
		   (CP_ADX_STATE_D80 + 2 - CP_GLOBALS_PHYS));
	writew(0, modem->cp_globals +
		   (CP_ADX_STATE_D80 + 4 - CP_GLOBALS_PHYS));
	writeb(0, modem->cp_globals +
		   (CP_ADX_STATE_D92 - CP_GLOBALS_PHYS));
	writeb(0, modem->cp_globals +
		   (CP_ADX_STATE_D96 - CP_GLOBALS_PHYS));
	writeb(1, modem->cp_globals +
		   (CP_ADX_STATE_DA8 - CP_GLOBALS_PHYS));
	dev_info(modem->dev, "ADX globals published (queue=%#x blk=%#x cmd=%#x ul=%#x)\n",
		 CP_ADX_PTR_QUEUE_VAL, CP_ADX_PTR_BLK_VAL,
		 CP_ADX_PTR_CMD_VAL, CP_ADX_PTR_UL_VAL);
}

static void dsp_init_shared_page(struct ums9117_modem *modem)
{
	if (!modem->shared_virt)
		return;

	writel(0, modem->shared_virt + DSP_MODE_OFFSET);

	if (!modem->apcdac_word_set && modem->apcdac_cell) {
		size_t len = 0;
		void *data;

		data = nvmem_cell_read(modem->apcdac_cell, &len);
		if (!IS_ERR_OR_NULL(data) && len >= sizeof(u32)) {
			memcpy(&modem->apcdac_word, data, sizeof(u32));
			modem->apcdac_word_set = true;
		}
		if (!IS_ERR_OR_NULL(data))
			kfree(data);
	}

	writel(modem->chip_id, modem->shared_virt + DSP_CHIP_ID_OFFSET);
	dsp_apply_apcdac(modem);
	dsp_publish_adx_globals(modem);
	dsp_adx_init(modem);

	dev_info(modem->dev,
		 "DSP shared context: chip_id=0x%08x apcdac_word=0x%08x%s\n",
		 modem->chip_id, modem->apcdac_word,
		 modem->apcdac_word_set ? "" : " (no efuse value)");
}

static int dsp_power_on(struct ums9117_modem *modem)
{
	int ret;

	if (!modem->gsm_loaded || !modem->lte_loaded)
		return -EINVAL;
	if (!modem->aon_apb || !modem->pmu_apb || !modem->shared_virt)
		return -ENODEV;

	/* Align with stock cold path: FUN_81146c24 in FUN_81146c3a then
	 * FUN_80c25904(1), before FUN_811c2458/810d1230/release in caller.
	 */
	/* LTE_adx_InitInterface primes the shared page. The ADX control blocks
	 * cannot be touched from the AP: the CP's low 0xE400 window is a
	 * CP-MMU view of the DSP share SRAM, and a direct 0x5001F000 access
	 * aborts on non-linefetch. The DSP brings its own rings up; publishing
	 * them needs the DSP host bridge, still to be wired. */
	dsp_init_shared_page(modem);

	/* FUN_81146c24: clear DSP start bit, enable DSP clock. */
	ret = regmap_update_bits(modem->aon_apb, AON_DSP_CTRL, BIT(0), 0);
	if (ret)
		return ret;
	ret = regmap_update_bits(modem->aon_apb, AON_CLK_EB, BIT(16), BIT(16));
	if (ret)
		return ret;

	/* pmu_dsp_cfg_80c25904(1), in exactly the stock store order:
	 *   0x402b2044 = 0x02000000  clear WTLCP_SYS FORCE_SHUTDOWN
	 *   0x402b2044 = 0x01000000  clear WTLCP_SYS AUTO_SHUTDOWN_EN
	 *   0x402b20cc = 0x00020000  clear WTLCP_FORCE_DEEP_SLEEP
	 *   0x402b2034 = 0x03000000  clear LDSP FORCE_SHUTDOWN/AUTO_SHUTDOWN_EN
	 * The two +0x2044 writes are distinct one-shot clear operations: the
	 * compiler emits both, but Hex-Rays drops the first as a dead store, so
	 * do not merge them into a single 0x03000000 write.
	 */
	ret = regmap_write(modem->pmu_apb,
			   PMU_CLEAR_BANK + PMU_WTLCP_SYS_CFG,
			   PMU_PD_FORCE_SHUTDOWN);
	if (ret)
		return ret;
	/* CP FUN_80C25928 releases WTLCP_SOFT_RST and WTLCP_DSP_SYS_SRST;
	 * stock additionally runs with SP_SYS_SOFT_RST (bit8) clear, while
	 * FDL1 leaves it set.  dsp_hold asserts all three, so release all
	 * three here (stock 0x00b0 = 0x02, not 0x102).
	 */
	ret = regmap_write(modem->pmu_apb, PMU_CLEAR_BANK + PMU_CP_SOFT_RST,
			   PMU_WTLCP_SOFT_RST | PMU_WTLCP_DSP_SYS_SRST |
			   PMU_SP_SYS_SOFT_RST);
	if (ret)
		return ret;
	ret = regmap_write(modem->pmu_apb,
			   PMU_CLEAR_BANK + PMU_WTLCP_SYS_CFG,
			   PMU_PD_AUTO_SHUTDOWN_EN);
	if (ret)
		return ret;
	ret = regmap_write(modem->pmu_apb, PMU_CLEAR_BANK + PMU_SLEEP_CTRL,
			   BIT(17));
	if (ret)
		return ret;
	ret = regmap_write(modem->pmu_apb, PMU_CLEAR_BANK + PMU_LDSP_CFG,
			   PMU_PD_FORCE_SHUTDOWN | PMU_PD_AUTO_SHUTDOWN_EN);
	if (ret)
		return ret;

	/* Stage LTE calibration/NV buffer and write shared-page side effects
	 * (FUN_811c2458/2414) before releasing the DSP. Falls back to an
	 * explicit nv_stub if no calibration container is available.
	 */
	ret = dsp_stage_lte_calibration(modem);
	if (ret)
		return ret;
	if (!modem->lte_nv_staged && modem->nv_stub_set) {
		writel(modem->nv_stub, modem->shared_virt + DSP_NV_STUB_OFFSET);
		dev_info(modem->dev, "DSP NV stub = 0x%08x\n", modem->nv_stub);
	}

	/* LTE_adx_InitInterface stores its mode argument at *0x10BF8 directly
	 * before dsp_init_cold_dd8().  The AP reaches it through the low
	 * internal-RAM page; the GSM DSP driver maps the same page as its
	 * dual-port area at 0x10C00.  The DSP runs its cold entry but does not
	 * enable ADX without this word.
	 */
	{
		void __iomem *mode = ioremap(DSP_SHARED_PAGE_PHYS, PAGE_SIZE);

		if (mode) {
			u32 previous = readl(mode + DSP_SHARED_STATUS_OFF);

			writel(DSP_ADX_MODE_VALUE, mode + DSP_SHARED_STATUS_OFF);
			dev_info(modem->dev,
				 "ADX mode word 0x%08x -> 0x%08x at PA 0x10bf8\n",
				 previous,
				 readl(mode + DSP_SHARED_STATUS_OFF));
			iounmap(mode);
		} else {
			dev_warn(modem->dev, "ADX mode word page not mappable\n");
		}
	}

	/* Tail of FUN_81146dd8: after FUN_811c2458, run FUN_810d1230(1)
	 * then release sequence 0xe984(0),0xe97c(1),0xe980(vec),0xe984(1),0xe97c(0).
	 */
	ret = regmap_update_bits(modem->aon_apb, AON_MISC_CFG, 0x9620, 0x9620);
	if (ret)
		return ret;
	ret = regmap_update_bits(modem->aon_apb, AON_DSP_CTRL, BIT(0), 0);
	if (ret)
		return ret;
	ret = regmap_update_bits(modem->aon_apb, AON_CLK_EB, BIT(16), BIT(16));
	if (ret)
		return ret;
	ret = regmap_write(modem->aon_apb, AON_DSP_VEC, DSP_VECTOR_VALUE);
	if (ret)
		return ret;
	/* The stock GSM sibling driver waits 10 us between the vector write and
	 * the boot-enable. The LTE path previously released immediately; keep
	 * the delay tunable so one image can bisect the window.
	 */
	if (modem->ldsp_boot_delay_us)
		udelay(modem->ldsp_boot_delay_us);
	ret = regmap_update_bits(modem->aon_apb, AON_DSP_CTRL, BIT(0), BIT(0));
	if (ret)
		return ret;
	ret = regmap_update_bits(modem->aon_apb, AON_CLK_EB, BIT(16), 0);
	if (ret)
		return ret;

	/*
	 * Unmask the LDSP core interrupt right after the release. Stock runs
	 * with PMU 0x1b4 = 0; the power-up sequence leaves bit0 set, which
	 * blocks the DSP's service interrupt (the cold entry itself is polled,
	 * so the core still reaches e14 = 0x55555555). Keep re-clearing for a
	 * few ms because the domain controller may assert it again while the
	 * core is starting.
	 */
	if (modem->ldsp_int_unmask) {
		u32 v = 0;
		int i, cleared = 0;

		for (i = 0; i < 50; i++) {
			regmap_read(modem->pmu_apb, PMU_LDSP_CORE_INT_DISABLE,
				    &v);
			if (v & PMU_LDSP_CORE_INT_MASK) {
				regmap_write(modem->pmu_apb,
					     PMU_LDSP_CORE_INT_DISABLE,
					     v & ~PMU_LDSP_CORE_INT_MASK);
				cleared++;
			}
			udelay(100);
		}
		regmap_read(modem->pmu_apb, PMU_LDSP_CORE_INT_DISABLE, &v);
		dev_info(modem->dev,
			 "LDSP core int unmask: %d clears, pmu[1b4]=0x%08x\n",
			 cleared, v);
	}

	if (modem->dsp_chan)
		dev_info(modem->dev, "DSP mailbox channel bound (target 3)\n");

	/* Give the DSP a moment to publish its cold-boot marker. This is the
	 * first time the core is known to fetch instructions; the stock CP
	 * does not wait here, so keep the timeout short.
	 */
	{
		int i;
		u32 e14 = 0;

		for (i = 0; i < 20; i++) {
			e14 = readl(modem->shared_virt + DSP_READY_OFFSET);
			if (e14 == DSP_COLD_MAGIC || e14 == DSP_READY_MAGIC)
				break;
			mdelay(10);
		}
		dev_info(modem->dev, "DSP alive=%d e14=0x%08x\n",
			 e14 == DSP_COLD_MAGIC || e14 == DSP_READY_MAGIC, e14);
	}

	{
		u32 aon_ctrl = 0, aon_vec = 0, aon_clk = 0, aon_misc = 0;
		u32 pmu_n44 = 0, pmu_ncc = 0, pmu_n34 = 0, pmu_rst = 0;
		u32 e00 = readl(modem->shared_virt + DSP_NV_STUB_OFFSET);
		u32 e04 = readl(modem->shared_virt + 0xe04);
		u32 e08 = readl(modem->shared_virt + 0xe08);
		u32 e0c = readl(modem->shared_virt + 0xe0c);
		u32 e10 = readl(modem->shared_virt + 0xe10);
		u32 e14 = readl(modem->shared_virt + DSP_READY_OFFSET);

		regmap_read(modem->aon_apb, AON_DSP_CTRL, &aon_ctrl);
		regmap_read(modem->aon_apb, AON_DSP_VEC, &aon_vec);
		regmap_read(modem->aon_apb, AON_CLK_EB, &aon_clk);
		regmap_read(modem->aon_apb, AON_MISC_CFG, &aon_misc);
		regmap_read(modem->pmu_apb, PMU_WTLCP_SYS_CFG, &pmu_n44);
		regmap_read(modem->pmu_apb, PMU_SLEEP_CTRL, &pmu_ncc);
		regmap_read(modem->pmu_apb, PMU_LDSP_CFG, &pmu_n34);
		regmap_read(modem->pmu_apb, PMU_CP_SOFT_RST, &pmu_rst);
		dev_info(
			modem->dev,
			"DSP power-on done; ready=%d magic=0x%08x e00=0x%08x e04=0x%08x nv_staged=%d\n",
			e14 == DSP_READY_MAGIC, e14, e00, e04,
			modem->lte_nv_staged);
		dev_info(
			modem->dev,
			"DSP shared: e08=0x%08x e0c=0x%08x e10=0x%08x e14=0x%08x\n",
			e08, e0c, e10, e14);
		dev_info(
			modem->dev,
			"DSP regs: aon[24c]=0x%08x aon[248]=0x%08x aon[130]=0x%08x aon[06c]=0x%08x\n",
			aon_ctrl, aon_vec, aon_clk, aon_misc);
		dev_info(
			modem->dev,
			"DSP pmu normal: [0044]=0x%08x [00cc]=0x%08x [0034]=0x%08x [00b0]=0x%08x\n",
			pmu_n44, pmu_ncc, pmu_n34, pmu_rst);
	}
	/* Cold start is complete here: the CP does not wait for a ready magic
	 * on the first boot path. Use the "handshake" attribute for the re-init
	 * mailbox exchange if that reply is needed.
	 */
	return 0;
}

static ssize_t dsp_ready_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	if (!modem->shared_virt)
		return -ENODEV;
	return sysfs_emit(buf, "0x%08x\n",
			  readl(modem->shared_virt + DSP_READY_OFFSET));
}

static ssize_t shared_e00_show(struct device *dev, struct device_attribute *attr,
			       char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	if (!modem->shared_virt)
		return -ENODEV;
	return sysfs_emit(buf, "0x%08x\n",
			  readl(modem->shared_virt + DSP_NV_STUB_OFFSET));
}

static ssize_t shared_e14_show(struct device *dev, struct device_attribute *attr,
			       char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	if (!modem->shared_virt)
		return -ENODEV;
	return sysfs_emit(buf, "0x%08x\n",
			  readl(modem->shared_virt + DSP_READY_OFFSET));
}

static ssize_t shared_e14_store(struct device *dev,
				struct device_attribute *attr, const char *buf,
				size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 value;
	int ret;

	if (!modem->shared_virt)
		return -ENODEV;
	ret = kstrtou32(buf, 0, &value);
	if (ret)
		return ret;
	writel(value, modem->shared_virt + DSP_READY_OFFSET);
	return count;
}

/* The stock word combines the NV lookup result in the low half with flags in
 * the high half. Until the runtime NV table is reconstructed, userspace owns
 * the final 32-bit value; show reads back what is actually in shared memory.
 */
static ssize_t nv_stub_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	if (!modem->shared_virt)
		return -ENODEV;
	return sysfs_emit(buf, "0x%08x\n",
			  readl(modem->shared_virt + DSP_NV_STUB_OFFSET));
}

static ssize_t nv_stub_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 value;
	int ret;

	if (!modem->shared_virt)
		return -ENODEV;
	ret = kstrtou32(buf, 0, &value);
	if (ret)
		return ret;
	modem->nv_stub = value;
	modem->nv_stub_set = true;
	writel(value, modem->shared_virt + DSP_NV_STUB_OFFSET);
	return count;
}

static ssize_t shared_word_show(struct device *dev, u32 offset, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	if (!modem->shared_virt)
		return -ENODEV;
	return sysfs_emit(buf, "0x%08x\n", readl(modem->shared_virt + offset));
}

static ssize_t shared_word_store(struct device *dev, u32 offset,
				 const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 value;
	int ret;

	if (!modem->shared_virt)
		return -ENODEV;
	ret = kstrtou32(buf, 0, &value);
	if (ret)
		return ret;
	writel(value, modem->shared_virt + offset);
	return count;
}

#define SHARED_ATTR(name, offset)                                            \
	static ssize_t name##_show(struct device *dev,                       \
				   struct device_attribute *attr, char *buf)  \
	{                                                                     \
		return shared_word_show(dev, offset, buf);                    \
	}                                                                     \
	static ssize_t name##_store(struct device *dev,                      \
				    struct device_attribute *attr,            \
				    const char *buf, size_t count)            \
	{                                                                     \
		return shared_word_store(dev, offset, buf, count);            \
	}                                                                     \
	static DEVICE_ATTR_RW(name)

/*
 * Direct AON word access for bring-up experiments. The live stock values are
 * the reference: 0x130=0 (both DSP core resets released), 0x134=0x3e300 (RF
 * test-interface clocks plus timer/32k enables), 0x240=0x10 and
 * 0x244=0x00010100 (WTLCP clock enable + WCDMA auto-gate). Reading these
 * after a release shows which words FPLinux never sets; the RW attributes
 * then let one cold boot bisect the remaining differences without a rebuild.
 */
static ssize_t aon_word_show(struct device *dev, u32 reg, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 value = 0;

	if (!modem->aon_apb)
		return -ENODEV;
	regmap_read(modem->aon_apb, reg, &value);
	return sysfs_emit(buf, "0x%08x\n", value);
}

static ssize_t aon_word_store(struct device *dev, u32 reg, const char *buf,
			      size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 value = 0, before = 0, after = 0;
	int ret;

	if (!modem->aon_apb)
		return -ENODEV;
	ret = kstrtou32(buf, 0, &value);
	if (ret)
		return ret;
	regmap_read(modem->aon_apb, reg, &before);
	ret = regmap_write(modem->aon_apb, reg, value);
	if (ret)
		return ret;
	regmap_read(modem->aon_apb, reg, &after);
	dev_info(modem->dev, "aon[%03x]: 0x%08x -> 0x%08x (wrote 0x%08x)\n",
		 reg, before, after, value);
	return count;
}

#define AON_ATTR(name, reg)                                                  \
	static ssize_t name##_show(struct device *dev,                       \
				   struct device_attribute *attr, char *buf)  \
	{                                                                     \
		return aon_word_show(dev, reg, buf);                          \
	}                                                                     \
	static ssize_t name##_store(struct device *dev,                      \
				    struct device_attribute *attr,            \
				    const char *buf, size_t count)            \
	{                                                                     \
		return aon_word_store(dev, reg, buf, count);                  \
	}                                                                     \
	static DEVICE_ATTR_RW(name)

AON_ATTR(aon130, 0x130);
AON_ATTR(aon134, 0x134);
AON_ATTR(aon240, 0x240);
AON_ATTR(aon244, 0x244);

/*
 * AON APB clock-enable gates (0x000 = APB_EB0, 0x004 = APB_EB1). Live stock
 * runs with 0x000=0xf459d708 and 0x004=0x16be0181. The FPLinux gate driver
 * only models a handful of AON gates; the SPL/SML normally enables the rest,
 * and an FDL1 RAM boot skips them. Bit 25 of 0x004 is WTLCP_LDSP_INTC_EB, the
 * LTE DSP interrupt-controller clock: with it gated the DSP can run its cold
 * entry, write e14 and never take an interrupt.
 *
 * The base registers are read-only status; enabling is a write of the bit
 * mask to base+0x1000 (set alias) and disabling to base+0x2000 (clear alias).
 */
#define AON_GATE_SET_OFFSET 0x1000
#define AON_GATE_CLR_OFFSET 0x2000

static ssize_t aon000_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	return aon_word_show(dev, 0x0, buf);
}
static DEVICE_ATTR_RO(aon000);

static ssize_t aon004_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	return aon_word_show(dev, 0x4, buf);
}
static DEVICE_ATTR_RO(aon004);

static ssize_t aon_gate_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 reg = 0, value = 0, after = 0;
	int ret;

	if (!modem->aon_apb)
		return -ENODEV;
	ret = sscanf(buf, "%x %x", &reg, &value);
	if (ret != 2 || reg > 0x1fff)
		return -EINVAL;
	ret = regmap_write(modem->aon_apb, reg + AON_GATE_SET_OFFSET, value);
	if (ret)
		return ret;
	regmap_read(modem->aon_apb, reg, &after);
	dev_info(modem->dev, "aon gate[%03x] |= 0x%08x -> 0x%08x\n", reg, value,
		 after);
	return count;
}
static DEVICE_ATTR_WO(aon_gate);

static ssize_t aon_gate_clr_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 reg = 0, value = 0, after = 0;
	int ret;

	if (!modem->aon_apb)
		return -ENODEV;
	ret = sscanf(buf, "%x %x", &reg, &value);
	if (ret != 2 || reg > 0x1fff)
		return -EINVAL;
	ret = regmap_write(modem->aon_apb, reg + AON_GATE_CLR_OFFSET, value);
	if (ret)
		return ret;
	regmap_read(modem->aon_apb, reg, &after);
	dev_info(modem->dev, "aon gate[%03x] &= ~0x%08x -> 0x%08x\n", reg,
		 value, after);
	return count;
}
static DEVICE_ATTR_WO(aon_gate_clr);

AON_ATTR(aon248, 0x248);
AON_ATTR(aon250, 0x250);
AON_ATTR(aon254, 0x254);

/*
 * Windowed AON/PMU block dump. Everything else has been compared word by word
 * against the live stock capture; these two blocks are the last state domain
 * that FDL1 RAM-boot may leave different from the stock SPL. A sysfs show is
 * limited to one page, so the caller selects a 0x100-byte window:
 *
 *     echo "a 0x400" > reg_block ; cat reg_block
 *     echo "p 0x0"   > reg_block ; cat reg_block
 *
 * "a" is the AON APB block (0x402e0000, upper half is the write-1 alias bank),
 * "p" is the PMU APB block (0x402b0000).
 */
static ssize_t reg_block_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	struct regmap *map = modem->block_is_pmu ? modem->pmu_apb : modem->aon_apb;
	const char *tag = modem->block_is_pmu ? "pmu" : "aon";
	u32 base = modem->block_base;
	int off = 0;
	u32 reg;

	if (!map)
		return -ENODEV;
	for (reg = base; reg < base + 0x100; reg += 4) {
		u32 value = 0;

		regmap_read(map, reg, &value);
		if ((reg & 0xf) == 0)
			off += sysfs_emit_at(buf, off, "%s+%03x:", tag, reg);
		off += sysfs_emit_at(buf, off, " %08x", value);
		if ((reg & 0xf) == 0xc)
			off += sysfs_emit_at(buf, off, "\n");
	}
	return off;
}

static ssize_t reg_block_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	unsigned int base = 0;
	char which = 0;
	int ret;

	ret = sscanf(buf, "%c %x", &which, &base);
	if (ret != 2 || base > 0x1fff || (which != 'a' && which != 'p'))
		return -EINVAL;
	modem->block_is_pmu = which == 'p';
	modem->block_base = base & ~0xf;
	return count;
}
static DEVICE_ATTR_RW(reg_block);

/*
 * Plain read-modify-write access to the PMU normal bank, for the remaining
 * stock-vs-Linux differences (0x034/0x044 AUTO_SHUTDOWN_EN bit24 and
 * 0x0cc SP_SYS_FORCE_DEEP_SLEEP bit21). The set/clear alias banks are at
 * +0x1000/+0x2000 and are reachable through the same attribute (e.g.
 * "1034 1000000" sets bit24, "20cc 200000" clears bit21), which is the safe
 * way to touch SLEEP_CTRL because its low bits are sleep-state status.
 */
static ssize_t pmu_rw_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 reg = 0, value = 0, before = 0, after = 0;
	int ret;

	if (!modem->pmu_apb)
		return -ENODEV;
	ret = sscanf(buf, "%x %x", &reg, &value);
	if (ret != 2 || reg > 0x2fff)
		return -EINVAL;
	regmap_read(modem->pmu_apb, reg, &before);
	ret = regmap_write(modem->pmu_apb, reg, value);
	if (ret)
		return ret;
	regmap_read(modem->pmu_apb, reg, &after);
	dev_info(modem->dev, "pmu[%03x]: 0x%08x -> 0x%08x (wrote 0x%08x)\n",
		 reg, before, after, value);
	return count;
}
static DEVICE_ATTR_WO(pmu_rw);

SHARED_ATTR(shared_e04, 0xe04);
SHARED_ATTR(shared_e08, 0xe08);
SHARED_ATTR(shared_e0c, 0xe0c);
SHARED_ATTR(shared_e10, 0xe10);
SHARED_ATTR(shared_e18, 0xe18);
SHARED_ATTR(shared_e1c, 0xe1c);
SHARED_ATTR(shared_e20, 0xe20);
SHARED_ATTR(shared_e24, 0xe24);
SHARED_ATTR(shared_e28, 0xe28);

/*
 * The ADX mode word the stock CP writes before it releases the DSP
 * (LTE_adx_InitInterface mode argument 17).  It lives at *0x10BF8, the last
 * word of the 10 KB ADX window, in the low internal-RAM page at PA 0x10000.
 * Power-on writes it automatically; this attribute allows a manual check.
 */
static ssize_t dsp_mode_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	void __iomem *mode;
	u32 value;

	if (!modem->shared_virt)
		return -ENODEV;
	mode = ioremap(DSP_SHARED_PAGE_PHYS, PAGE_SIZE);
	if (!mode)
		return -ENOMEM;
	value = readl(mode + DSP_SHARED_STATUS_OFF);
	iounmap(mode);
	return sysfs_emit(buf, "0x%08x\n", value);
}

static ssize_t dsp_mode_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	void __iomem *mode;
	u32 value;
	int ret;

	if (!modem->shared_virt)
		return -ENODEV;
	ret = kstrtou32(buf, 0, &value);
	if (ret)
		return ret;
	mode = ioremap(DSP_SHARED_PAGE_PHYS, PAGE_SIZE);
	if (!mode)
		return -ENOMEM;
	writel(value, mode + DSP_SHARED_STATUS_OFF);
	dev_info(modem->dev, "ADX mode word set to 0x%08x\n",
		 readl(mode + DSP_SHARED_STATUS_OFF));
	iounmap(mode);
	return count;
}

static DEVICE_ATTR_RW(dsp_mode);

static ssize_t apcdac_word_show(struct device *dev, struct device_attribute *attr,
				char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	return sysfs_emit(buf, "0x%08x\n", modem->apcdac_word);
}

static ssize_t apcdac_word_store(struct device *dev,
				 struct device_attribute *attr, const char *buf,
				 size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 value;
	int ret;

	ret = kstrtou32(buf, 0, &value);
	if (ret)
		return ret;
	modem->apcdac_word = value;
	modem->apcdac_word_set = true;
	dsp_apply_apcdac(modem);
	return count;
}

static DEVICE_ATTR_RW(apcdac_word);

/*
 * One-shot probe of the DSP share SRAM after the DSP is powered. The CP's
 * page table identity-maps VA 0xE400 to physical 0xE400 (the low 64 KB are
 * small pages), so that is the AP-visible ADX window; 0x5001F800 is the
 * DSP-local view and hangs the AP bus. A single read keeps a fault bounded
 * to this attribute instead of a loop.
 */
static ssize_t sram_probe_show(struct device *dev, struct device_attribute *attr,
			       char *buf)
{
	void __iomem *probe = ioremap(0x0000e400, 4);
	u32 value;

	if (!probe)
		return sysfs_emit(buf, "no-map\n");
	value = readl(probe);
	iounmap(probe);
	return sysfs_emit(buf, "0x%08x\n", value);
}

static DEVICE_ATTR_RO(sram_probe);

/*
 * Enqueue one ADX command on the ring and ring the doorbell. The descriptor
 * layout (stock adx_tx_enqueue) is: u16 cmd at +4, u16 size at +6, u32
 * payload offset at +8, with the descriptor slot at 8*index. The payload is
 * written at the start of the command window (0xE4E0, off 0).
 */
/*
 * Ring the DSP mailbox doorbell. Stock adx_tx_enqueue() calls
 * mbox_req_80e402a0(0, 3) after every enqueue when a4 == 0 (the normal
 * path), so the core is woken for each command even though the ring is
 * polled. Without this the core stays parked and never reads cmd_in.
 */
static void adx_ring_dsp(struct ums9117_modem *modem)
{
	u32 msg[2] = { 0, 0 };

	if (modem->dsp_chan)
		mbox_send_message(modem->dsp_chan, msg);
}

static int adx_send_cmd(struct ums9117_modem *modem, u16 cmd, u16 size,
			const u32 *payload, int words)
{
	u16 idx = readw(modem->adx + DSP_ADX_CMD_IN) & 7;
	u16 next = (idx + 1) & 7;
	void __iomem *slot = modem->adx + DSP_ADX_CMD0 + 8 * idx;
	void __iomem *next_slot = modem->adx + DSP_ADX_CMD0 + 8 * next;
	u32 next_off = ((size) & ~3u) + 4;
	int i;

	for (i = 0; i < words; i++)
		writel(payload[i], modem->adx + DSP_ADX_CMD_PAYLOAD + 4 * i);
	writew(cmd, slot);
	writew(size, slot + 2);
	writel(0, slot + 4);
	/* Stock leaves the next payload offset in the following descriptor
	 * (adx_tx_enqueue: ((payload + size - 0xE4E0) & ~3) + 4, wrapped to 0
	 * once it passes the 0xC80-byte window).
	 */
	if (next_off >= 0xC80)
		next_off = 0;
	writel(next_off, next_slot + 4);
	writew(next, modem->adx + DSP_ADX_CMD_IN);
	adx_ring_dsp(modem);
	return 0;
}

static u16 adx_poll_out(struct ums9117_modem *modem, u16 want)
{
	u16 out = 0;
	int i;

	for (i = 0; i < 500; i++) {
		out = readw(modem->adx + DSP_ADX_CMD_OUT);
		if (out == want)
			break;
		udelay(200);
	}
	return out;
}

/*
 * Send an arbitrary captured command. The stock descriptor points at the
 * payload window at (0xE4E0 + pay); the payload bytes are in capture order
 * and are written as little-endian words, reproducing the original ring.
 */
static int adx_send_blob(struct ums9117_modem *modem, u16 cmd, u16 size,
			 const u8 *payload, u16 pay)
{
	u16 idx = readw(modem->adx + DSP_ADX_CMD_IN) & 7;
	void __iomem *slot = modem->adx + DSP_ADX_CMD0 + 8 * idx;
	int i;

	for (i = 0; i < size; i += 4) {
		u32 word = 0;
		int n = size - i;

		if (n > 4)
			n = 4;
		memcpy(&word, payload + i, n);
		writel(word, modem->adx + DSP_ADX_CMD_PAYLOAD + pay + i);
	}
	writew(cmd, slot);
	writew(size, slot + 2);
	writel(pay, slot + 4);
	writew((idx + 1) & 7, modem->adx + DSP_ADX_CMD_IN);
	adx_ring_dsp(modem);
	return 0;
}

/*
 * L1 start probe: the stock cold path waits for the DSP dspcmd handshake, and
 * the layer-1 start sends command 13 (payload 18 00 01 00 <arg> 00 00).
 * Send cmd 13 arg=1, then cmd 5 (DSP version), and report how far the DSP
 * consumes the ring plus the response window.
 */
static ssize_t dsp_version_show(struct device *dev, struct device_attribute *attr,
				char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 start_payload[2] = { 0x00010018, 1 };
	u32 resp[8];
	u16 in, out1, out2;
	int ret, ret2 = 0;

	if (!modem->adx)
		return sysfs_emit(buf, "no-window\n");
	if (!modem->dsp_chan)
		return sysfs_emit(buf, "no-mailbox\n");

	writew(0, modem->adx + DSP_ADX_CMD_IN);
	writew(0, modem->adx + DSP_ADX_CMD_OUT);

	ret = adx_send_cmd(modem, 13, 8, start_payload, 2);
	out1 = adx_poll_out(modem, 1);

	ret2 = adx_send_cmd(modem, 5, 0, NULL, 0);
	out2 = adx_poll_out(modem, 2);
	in = readw(modem->adx + DSP_ADX_CMD_IN);

	{
		int i;

		for (i = 0; i < 8; i++)
			resp[i] = readl(modem->adx + DSP_ADX_RESP_WINDOW + 4 * i);
	}
	return sysfs_emit(buf,
			  "in=%u out13=%u out5=%u mbox=%d/%d resp=%08x %08x %08x %08x %08x %08x %08x %08x\n",
			  in, out1, out2, ret, ret2, resp[0], resp[1], resp[2],
			  resp[3], resp[4], resp[5], resp[6], resp[7]);
}

static DEVICE_ATTR_RO(dsp_version);

/*
 * Stock LTE L1 start configuration captured from the live ADX ring on
 * 2026-11-22 (cmd 0, size 120). The DSP consumed both stock startup commands,
 * so replaying this on the Linux-booted DSP is the Gate-2 experiment.
 */
static const u32 l1_start_config[30] = {
	[0] = 0x55550001,
	[1] = 0x00000036,
	[3] = 0x000703e3,
	[4] = 0x00834000,
	[28] = 0x00000001,
	[29] = 0x00000001,
};

static ssize_t adx_boot_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 resp[8];
	u16 in, out;
	int i, ret;

	if (!modem->adx)
		return sysfs_emit(buf, "no-window\n");
	if (!modem->dsp_chan)
		return sysfs_emit(buf, "no-mailbox\n");

	writew(0, modem->adx + DSP_ADX_CMD_IN);
	writew(0, modem->adx + DSP_ADX_CMD_OUT);
	for (i = 0; i < 30; i++)
		writel(l1_start_config[i], modem->adx + DSP_ADX_CMD_PAYLOAD + 4 * i);
	ret = adx_send_cmd(modem, 0, 120, NULL, 0);
	out = adx_poll_out(modem, 1);
	in = readw(modem->adx + DSP_ADX_CMD_IN);
	for (i = 0; i < 8; i++)
		resp[i] = readl(modem->adx + DSP_ADX_RESP_WINDOW + 4 * i);
	return sysfs_emit(buf,
			  "in=%u out=%u mbox=%d rx=%u resp=%08x %08x %08x %08x %08x %08x %08x %08x\n",
			  in, out, ret, modem->mbox_rx_count, resp[0], resp[1],
			  resp[2], resp[3], resp[4], resp[5], resp[6], resp[7]);
}

static DEVICE_ATTR_RO(adx_boot);

/*
 * Replay the captured stock boot TX stream (gist/gen_adx_replay.py). Each
 * command is queued and the ring consumer index is polled; the replay stops
 * after four consecutive commands the DSP did not consume, so an 8-entry ring
 * wrap cannot hide a stalled DSP.
 */
static ssize_t adx_replay_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 resp[8];
	u16 in, out, expect;
	int i, j, sent = 0, stall = 0, mbox_err = 0, first_stall = -1;

	if (!modem->adx)
		return sysfs_emit(buf, "no-window\n");
	if (!modem->dsp_chan)
		return sysfs_emit(buf, "no-mailbox\n");

	writew(0, modem->adx + DSP_ADX_CMD_IN);
	writew(0, modem->adx + DSP_ADX_CMD_OUT);

	for (i = 0; i < ADX_REPLAY_COUNT; i++) {
		const struct adx_replay_entry *e = &adx_replay_seq[i];

		if (adx_send_blob(modem, e->cmd, e->size,
				  adx_replay_blob + e->off, e->pay))
			mbox_err++;
		sent++;

		expect = (u16)((i + 1) & 7);
		out = readw(modem->adx + DSP_ADX_CMD_OUT);
		for (j = 0; j < 250; j++) {
			if (out == expect)
				break;
			udelay(200);
			out = readw(modem->adx + DSP_ADX_CMD_OUT);
		}
		if (out != expect) {
			if (first_stall < 0)
				first_stall = i;
			if (++stall >= 4)
				break;
		} else {
			stall = 0;
		}
	}

	in = readw(modem->adx + DSP_ADX_CMD_IN);
	out = readw(modem->adx + DSP_ADX_CMD_OUT);
	for (i = 0; i < 8; i++)
		resp[i] = readl(modem->adx + DSP_ADX_RESP_WINDOW + 4 * i);
	return sysfs_emit(buf,
			  "sent=%d/%d first_stall=%d out=%u in=%u mbox_err=%d rx=%u resp=%08x %08x %08x %08x %08x %08x %08x %08x\n",
			  sent, ADX_REPLAY_COUNT, first_stall, out, in, mbox_err,
			  modem->mbox_rx_count, resp[0], resp[1], resp[2],
			  resp[3], resp[4], resp[5], resp[6], resp[7]);
}

static DEVICE_ATTR_RO(adx_replay);

/*
 * Send the first captured boot command through the alternate 32-bit host
 * window at PA 0x8040e400 and watch the DSP consume it. This tests whether the
 * DSP's ADX ring view is the 32-bit window rather than PA 0xe400.
 */
static ssize_t adx_alt_probe_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	const struct adx_replay_entry *e = &adx_replay_seq[0];
	const u8 *payload = adx_replay_blob + e->off;
	u32 msg[2] = { 0, 0 };
	void __iomem *alt = modem->adx_alt;
	u32 resp[8];
	u16 out = 0;
	int i, ret;

	if (!alt)
		return sysfs_emit(buf, "no-alt-window\n");
	if (!modem->dsp_chan)
		return sysfs_emit(buf, "no-mailbox\n");

	writew(0, alt + DSP_ADX_CMD_IN);
	writew(0, alt + DSP_ADX_CMD_OUT);
	for (i = 0; i < e->size; i += 4) {
		u32 word = 0;
		int n = e->size - i;

		if (n > 4)
			n = 4;
		memcpy(&word, payload + i, n);
		writel(word, alt + DSP_ADX_CMD_PAYLOAD + e->pay + i);
	}
	writew(e->cmd, alt + DSP_ADX_CMD0);
	writew(e->size, alt + DSP_ADX_CMD0 + 2);
	writel(e->pay, alt + DSP_ADX_CMD0 + 4);
	writew(1, alt + DSP_ADX_CMD_IN);
	ret = mbox_send_message(modem->dsp_chan, msg);
	for (i = 0; i < 500; i++) {
		out = readw(alt + DSP_ADX_CMD_OUT);
		if (out == 1)
			break;
		udelay(200);
	}
	for (i = 0; i < 8; i++)
		resp[i] = readl(alt + DSP_ADX_RESP_WINDOW + 4 * i);
	return sysfs_emit(buf,
			  "alt out=%u mbox=%d rx=%u resp=%08x %08x %08x %08x %08x %08x %08x %08x\n",
			  out, ret, modem->mbox_rx_count, resp[0], resp[1], resp[2],
			  resp[3], resp[4], resp[5], resp[6], resp[7]);
}

static DEVICE_ATTR_RO(adx_alt_probe);

/*
 * Read the DSP->ARM response queue at PA 0xE478 (offset 0x78 from the ADX
 * window), captured from a stock boot:
 *
 *   +0 u16 in, +2 u16 out
 *   +4 entry[12]: {u16 cmd; u16 len; u32 addr}
 *
 * The stock DSP writes the cmd-5 version response here and rings the mailbox.
 * Reading `in` proves whether the Linux DSP produced any response even when
 * the mailbox doorbell path is broken.
 */
static ssize_t rx_queue_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	int off = 0, i;

	if (!modem->adx)
		return sysfs_emit(buf, "no-window\n");

	off += sysfs_emit_at(buf, off, "queue in=%u out=%u\n",
			     readw(modem->adx + 0x78),
			     readw(modem->adx + 0x7a));
	for (i = 0; i < 12; i++) {
		u16 cmd = readw(modem->adx + 0x7c + 8 * i);
		u16 len = readw(modem->adx + 0x7e + 8 * i);
		u32 addr = readl(modem->adx + 0x80 + 8 * i);

		if (!cmd && !len && !addr)
			continue;
		off += sysfs_emit_at(
			buf, off, "  slot %2d cmd=%#06x len=%u addr=%#010x\n",
			i, cmd, len, addr);
	}
	off += sysfs_emit_at(buf, off, "resp %08x %08x %08x %08x\n",
			     readl(modem->adx + DSP_ADX_RESP_WINDOW),
			     readl(modem->adx + DSP_ADX_RESP_WINDOW + 4),
			     readl(modem->adx + DSP_ADX_RESP_WINDOW + 8),
			     readl(modem->adx + DSP_ADX_RESP_WINDOW + 12));
	return off;
}

static DEVICE_ATTR_RO(rx_queue);

/*
 * Read the DSP state words around ring A without risking an oops: an
 * unmapped or aborting word reports -EFAULT instead of taking the phone down.
 *
 *   +0x10BF8  status the CP polls for 0x11 before arming its heartbeat
 *   +0x10C00  ring A base (context words; entries live at +0x11370)
 *   +0x11370  8 x 12-byte entries
 *   +0x113D0  u16 in / u16 out indices
 */
static int sram_read32(void __iomem *base, unsigned long off, u32 *value)
{
	return copy_from_kernel_nofault(value, base + off, sizeof(*value));
}

static ssize_t dsp_status_show(struct device *dev, struct device_attribute *attr,
			       char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	void __iomem *shared, *ring;
	u32 status = 0, base[8] = { 0 }, entry[6] = { 0 }, index[2] = { 0 };
	int status_err = -ENOMEM, base_err = -ENOMEM, ring_err = -ENOMEM;
	int i, off = 0;

	if (!modem->adx)
		return sysfs_emit(buf, "no-window\n");

	shared = ioremap(DSP_SHARED_PAGE_PHYS, PAGE_SIZE);
	if (shared) {
		status_err = sram_read32(shared, DSP_SHARED_STATUS_OFF, &status);
		base_err = 0;
		for (i = 0; i < 8; i++) {
			int err = sram_read32(shared, DSP_RING_A_OFF + 4 * i,
					      &base[i]);

			if (err && !base_err)
				base_err = err;
		}
		iounmap(shared);
	}

	ring = ioremap(DSP_RING_A_PAGE_PHYS, PAGE_SIZE);
	if (ring) {
		ring_err = 0;
		for (i = 0; i < 6; i++) {
			int err = sram_read32(ring, DSP_RING_A_ENTRY_OFF + 4 * i,
					      &entry[i]);

			if (err && !ring_err)
				ring_err = err;
		}
		for (i = 0; i < 2; i++) {
			int err = sram_read32(ring, DSP_RING_A_INDEX_OFF + 4 * i,
					      &index[i]);

			if (err && !ring_err)
				ring_err = err;
		}
		iounmap(ring);
	}

	off += sysfs_emit_at(buf, off, "status=%#010x err=%d\n", status,
			     status_err);
	off += sysfs_emit_at(buf, off,
			     "base=%#010x %#010x %#010x %#010x %#010x %#010x %#010x %#010x err=%d\n",
			     base[0], base[1], base[2], base[3], base[4],
			     base[5], base[6], base[7], base_err);
	off += sysfs_emit_at(buf, off,
			     "entry0=%#010x %#010x %#010x entry1=%#010x %#010x %#010x\n",
			     entry[0], entry[1], entry[2], entry[3], entry[4],
			     entry[5]);
	off += sysfs_emit_at(buf, off, "index=%#010x %#010x err=%d\n",
			     index[0], index[1], ring_err);
	return off;
}

static DEVICE_ATTR_RO(dsp_status);

/*
 * Publish the stock ADX ring/queue pointers into the reserved CP BSS, matching
 * a live stock LTE boot.  power_on does this automatically now; the attribute
 * stays as a manual re-publish hook.
 */
static ssize_t adx_ptrs_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	if (!modem->cp_globals)
		return -ENODEV;

	dsp_publish_adx_globals(modem);
	return count;
}

static DEVICE_ATTR_WO(adx_ptrs);


static ssize_t chip_id_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	return sysfs_emit(buf, "0x%08x\n", modem->chip_id);
}

static ssize_t chip_id_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 value;
	int ret;

	ret = kstrtou32(buf, 0, &value);
	if (ret)
		return ret;
	modem->chip_id = value;
	modem->chip_id_set = true;
	if (modem->shared_virt)
		writel(value, modem->shared_virt + DSP_CHIP_ID_OFFSET);
	return count;
}

static DEVICE_ATTR_RW(chip_id);

static ssize_t mbox_rx_count_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", modem->mbox_rx_count);
}

static ssize_t mbox_rx_last_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	return sysfs_emit(buf, "0x%08x 0x%08x\n", modem->mbox_rx_last[0],
			  modem->mbox_rx_last[1]);
}

static DEVICE_ATTR_RO(mbox_rx_count);
static DEVICE_ATTR_RO(mbox_rx_last);

static ssize_t nv_e00_hi_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	return sysfs_emit(buf, "0x%04x\n", modem->nv_e00_hi & 0xffff);
}
static ssize_t nv_e00_hi_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 v;
	int ret = kstrtou32(buf, 0, &v);
	if (ret)
		return ret;
	modem->nv_e00_hi = v & 0xffff;
	modem->nv_e00_hi_set = true;
	return count;
}
static DEVICE_ATTR_RW(nv_e00_hi);

/* Opt-out for the release-time LDSP core interrupt unmask (PMU 0x1b4 bit0). */
static ssize_t ldsp_int_unmask_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%u\n", modem->ldsp_int_unmask ? 1 : 0);
}
static ssize_t ldsp_int_unmask_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 v;
	int ret = kstrtou32(buf, 0, &v);
	if (ret)
		return ret;
	modem->ldsp_int_unmask = !!v;
	return count;
}
static DEVICE_ATTR_RW(ldsp_int_unmask);

/* Vector-write to boot-enable delay in microseconds (stock GSM sibling: 10). */
static ssize_t ldsp_boot_delay_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%u\n", modem->ldsp_boot_delay_us);
}
static ssize_t ldsp_boot_delay_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 v;
	int ret = kstrtou32(buf, 0, &v);
	if (ret)
		return ret;
	modem->ldsp_boot_delay_us = v;
	return count;
}
static DEVICE_ATTR_RW(ldsp_boot_delay);

static ssize_t nv_e04_mask_show(struct device *dev, struct device_attribute *attr,
				char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	return sysfs_emit(buf, "0x%08x\n", modem->nv_e04_mask);
}
static ssize_t nv_e04_mask_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 v;
	int ret = kstrtou32(buf, 0, &v);
	if (ret)
		return ret;
	modem->nv_e04_mask = v;
	modem->nv_e04_mask_set = true;
	return count;
}
static DEVICE_ATTR_RW(nv_e04_mask);

static ssize_t lte_nv_staged_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%d\n", modem->lte_nv_staged);
}
static DEVICE_ATTR_RO(lte_nv_staged);

static ssize_t lte_calib_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	return sysfs_emit(buf, "%s\n",
			  modem->lte_calib_name ? modem->lte_calib_name : "");
}
static ssize_t lte_calib_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	size_t len = count;
	char *name;

	if (len && buf[len - 1] == '\n')
		len--;
	name = devm_kmalloc(dev, len + 1, GFP_KERNEL);
	if (!name)
		return -ENOMEM;
	memcpy(name, buf, len);
	name[len] = '\0';
	modem->lte_calib_name = name;
	modem->lte_nv_staged = false;
	return count;
}
static DEVICE_ATTR_RW(lte_calib);

/*
 * Dump the structured part of the LTE DSP shared page (0x80447000 + 0xE00 ..
 * 0xF00) as 64 words. Stock reference for this phone:
 *
 *   e00 00010001  e04 0000ab80  e08 00000001  e0c 00000000
 *   e10 aaaaaaaa  e14 55555555  e18 98180001  e1c 00000000
 *   e20 00000000  e24 00000000  e28 aaaaaaaa
 *
 * Only e00/e04/e08/e0c/e14/e18 carry values; the 0xAA words are DDR fill.
 * Reading this before and after power_on shows which words the DSP writes
 * itself. Only e14 (the cold marker 0x55555555) has been observed; e08 is
 * written by the CP, not the DSP (CP code at 0x80D8919C stores it as
 * base+offset into 0x80447E08).
 */
static ssize_t shared_dump_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	int off = 0, i;

	if (!modem->shared_virt)
		return -ENODEV;

	for (i = 0; i < 64; i++) {
		if (!(i % 8))
			off += sysfs_emit_at(buf, off, "%04x:", 0xe00 + 4 * i);
		off += sysfs_emit_at(buf, off, " %08x",
				     readl(modem->shared_virt + 0xe00 + 4 * i));
		if (i % 8 == 7)
			off += sysfs_emit_at(buf, off, "\n");
	}
	return off;
}
static DEVICE_ATTR_RO(shared_dump);

/*
 * Put the DSP back into the stock reset state and gate its clock. Stock boot
 * leaves PMU_CP_SOFT_RST = 0x107 (WTLCP_SOFT_RST, WTLCP_DSP_SYS_SRST, ...).
 * The PMU is write-1-to-clear on the CLEAR bank and write-1-to-set on the SET
 * bank, so 0x107 on SET re-asserts the resets. Used to stop the DSP before a
 * reboot or after an experiment so a stalled core cannot wedge the AP bus.
 */
static ssize_t dsp_hold_store(struct device *dev,
			      struct device_attribute *attr, const char *buf,
			      size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	if (!count || buf[0] != '1')
		return count;
	if (!modem->pmu_apb || !modem->aon_apb)
		return -ENODEV;

	regmap_update_bits(modem->aon_apb, AON_CLK_EB, BIT(16), BIT(16));
	regmap_update_bits(modem->aon_apb, AON_DSP_CTRL, BIT(0), 0);
	regmap_write(modem->pmu_apb, PMU_SET_BANK + PMU_CP_SOFT_RST, 0x107);
	dev_info(dev, "DSP held in reset (PMU 0x00b0 = 0x107)\n");
	return count;
}
static DEVICE_ATTR_WO(dsp_hold);

/*
 * Live AON/PMU snapshot for the SPL power-up gap. Read-only; safe at any time.
 * `pmu` values are the normal (readable) bank, so bit25/bit24 show the
 * FORCE_SHUTDOWN/AUTO_SHUTDOWN_EN state of each WTLCP power domain.
 */
static ssize_t reg_dump_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	static const u16 pmu_regs[] = {
		PMU_PD_WTLCP_LTE_P1, PMU_PD_WTLCP_LTE_P2, PMU_LDSP_CFG,
		PMU_PD_WTLCP_TGDSP,  PMU_PD_WTLCP_HU3GE_A, PMU_WTLCP_SYS_CFG,
		PMU_PD_WTLCP_LTE_P3, PMU_PD_WTLCP_LTE_P4, PMU_CP_SOFT_RST,
		PMU_SLEEP_CTRL,
	};
	int off = 0, i;
	u32 aon_misc = 0, aon_clk = 0, aon_vec = 0, aon_ctrl = 0;
	u32 vec_gsm = 0, vec_gsm_sts = 0, ana = 0;
	u32 a124 = 0, a134 = 0, a138 = 0, a13c = 0, a240 = 0, a244 = 0;
	u32 p_c4 = 0, p_d4 = 0;

	if (!modem->aon_apb || !modem->pmu_apb)
		return -ENODEV;

	regmap_read(modem->aon_apb, AON_MISC_CFG, &aon_misc);
	regmap_read(modem->aon_apb, AON_CLK_EB, &aon_clk);
	regmap_read(modem->aon_apb, AON_DSP_VEC, &aon_vec);
	regmap_read(modem->aon_apb, AON_DSP_CTRL, &aon_ctrl);
	regmap_read(modem->aon_apb, AON_DSP_VEC_GSM, &vec_gsm);
	regmap_read(modem->aon_apb, AON_DSP_VEC_GSM_STS, &vec_gsm_sts);
	regmap_read(modem->aon_apb, AON_ANA_CFG, &ana);
	regmap_read(modem->aon_apb, AON_CLK_124, &a124);
	regmap_read(modem->aon_apb, AON_CLK_134, &a134);
	regmap_read(modem->aon_apb, AON_CLK_138, &a138);
	regmap_read(modem->aon_apb, AON_CLK_13C, &a13c);
	regmap_read(modem->aon_apb, AON_DSP_VEC_LO, &a240);
	regmap_read(modem->aon_apb, AON_DSP_VEC_HI, &a244);
	regmap_read(modem->pmu_apb, PMU_POWER_STATE, &p_c4);
	regmap_read(modem->pmu_apb, PMU_SLEEP_STATE, &p_d4);

	off += sysfs_emit_at(buf, off,
			     "aon: 06c=%08x 130=%08x 248=%08x 24c=%08x\n",
			     aon_misc, aon_clk, aon_vec, aon_ctrl);
	off += sysfs_emit_at(buf, off,
			     "aon: 250=%08x 254=%08x 1144=%08x\n",
			     vec_gsm, vec_gsm_sts, ana);
	off += sysfs_emit_at(buf, off,
			     "aon: 124=%08x 134=%08x 138=%08x 13c=%08x 240=%08x 244=%08x\n",
			     a124, a134, a138, a13c, a240, a244);
	{
		u32 p_1b4 = 0, p_204 = 0;

		regmap_read(modem->pmu_apb, 0x1b4, &p_1b4);
		regmap_read(modem->pmu_apb, 0x204, &p_204);
		off += sysfs_emit_at(buf, off,
				     "pmu: c4=%08x d4=%08x 1b4=%08x 204=%08x\n",
				     p_c4, p_d4, p_1b4, p_204);
	}
	off += sysfs_emit_at(buf, off, "pmu:");
	for (i = 0; i < ARRAY_SIZE(pmu_regs); i++) {
		u32 v = 0;

		regmap_read(modem->pmu_apb, pmu_regs[i], &v);
		off += sysfs_emit_at(buf, off, " %03x=%08x", pmu_regs[i], v);
	}
	off += sysfs_emit_at(buf, off, "\n");
	if (modem->shared_virt)
		off += sysfs_emit_at(buf, off,
				     "shared: e00=%08x e08=%08x e14=%08x\n",
				     readl(modem->shared_virt + 0xe00),
				     readl(modem->shared_virt + 0xe08),
				     readl(modem->shared_virt + 0xe14));
	return off;
}
static DEVICE_ATTR_RO(reg_dump);

/*
 * Raw AP mailbox registers. The Linux sprd-mailbox driver owns these blocks,
 * but its status is not visible from user space. Stock runs with an empty
 * outbox FIFO whose last message came from core 3 (the DSP): a non-empty
 * outbox after a cold release means the DSP did send and the IRQ path is the
 * problem, while an empty outbox means the DSP never reached its send.
 */
#define MBOX_INBOX_PHYS 0x400a0000
#define MBOX_OUTBOX_PHYS 0x400a8000

static ssize_t mbox_dump_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	void __iomem *in, *out;
	int off = 0;

	in = ioremap(MBOX_INBOX_PHYS, 0x1000);
	out = ioremap(MBOX_OUTBOX_PHYS, 0x1000);
	if (!in || !out) {
		if (in)
			iounmap(in);
		if (out)
			iounmap(out);
		return sysfs_emit(buf, "unmapped\n");
	}
	off += sysfs_emit_at(buf, off,
			     "inbox %08x: id=%u low=%08x high=%08x fifo=%08x sts=%08x msk=%08x depth=%08x ver=%08x\n",
			     MBOX_INBOX_PHYS, readl(in + 0x0), readl(in + 0x4),
			     readl(in + 0x8), readl(in + 0x14), readl(in + 0x18),
			     readl(in + 0x1c), readl(in + 0x24), readl(in + 0x28));
	off += sysfs_emit_at(buf, off,
			     "outbox %08x: id=%u low=%08x high=%08x fifo=%08x sts=%08x msk=%08x depth=%08x ver=%08x\n",
			     MBOX_OUTBOX_PHYS, readl(out + 0x0), readl(out + 0x4),
			     readl(out + 0x8), readl(out + 0x14), readl(out + 0x18),
			     readl(out + 0x1c), readl(out + 0x24), readl(out + 0x28));
	iounmap(in);
	iounmap(out);
	return off;
}
static DEVICE_ATTR_RO(mbox_dump);

/*
 * GSM DSP bring-up.  This mirrors the sequence the sibling UMS9117 port
 * proved on hardware: load the image, hold reset, clear the handshake words,
 * point the boot vector at 0x80120080, release, and wait for ready word 2.
 * The DSP is put back into reset immediately afterwards: without a layer-1
 * task refilling its frame queue within 4.6 ms a running DSP asserts.
 */
static void dsp_pmu_release(struct ums9117_modem *modem)
{
	regmap_write(modem->pmu_apb, PMU_CLEAR_BANK + PMU_WTLCP_SYS_CFG,
		     PMU_PD_FORCE_SHUTDOWN);
	regmap_write(modem->pmu_apb, PMU_CLEAR_BANK + PMU_CP_SOFT_RST,
		     PMU_WTLCP_SOFT_RST | PMU_WTLCP_DSP_SYS_SRST |
			     PMU_SP_SYS_SOFT_RST);
	regmap_write(modem->pmu_apb, PMU_CLEAR_BANK + PMU_WTLCP_SYS_CFG,
		     PMU_PD_AUTO_SHUTDOWN_EN);
	regmap_write(modem->pmu_apb, PMU_CLEAR_BANK + PMU_SLEEP_CTRL, BIT(17));
	regmap_write(modem->pmu_apb, PMU_CLEAR_BANK + PMU_LDSP_CFG,
		     PMU_PD_FORCE_SHUTDOWN | PMU_PD_AUTO_SHUTDOWN_EN);
}

static int gsm_start(struct ums9117_modem *modem, unsigned int wait_ms)
{
	void __iomem *dp;
	bool cold = !modem->gsm_started_once;
	u32 ready = 0;
	u16 run = 0;
	unsigned int polls;

	if (!modem->gsm_loaded)
		return -EINVAL;
	if (!modem->aon_apb || !modem->pmu_apb || !modem->gsm_virt)
		return -ENODEV;

	/* FDL1 RAM-boot skips SPL/SML, so release the WTLCP domains first. */
	dsp_pmu_release(modem);

	/*
	 * Stock runs with AON 0x130 = 0.  Bit16 is the LTE DSP core SRST,
	 * released by the boot chain that FDL1 skips; nothing in the GSM path
	 * touches it, so a cold start otherwise keeps the whole WTLCP DSP
	 * subsystem's second core held.  Clear it for stock parity.
	 */
	regmap_update_bits(modem->aon_apb, AON_CLK_EB, BIT(16), 0);

	/* gd_hw_stop(): hold the GSM core before touching its memory. */
	regmap_update_bits(modem->aon_apb, AON_CLK_EB, AON_GSM_RST,
			   AON_GSM_RST);
	regmap_update_bits(modem->aon_apb, AON_DSP_VEC_GSM_STS,
			   AON_GSM_BOOT_EN, 0);

	/*
	 * Stock's 0x80F3F6B8 clears the handshake words and block B; stock's
	 * 0x81476420 zeroes the frame/response queues in the dual-port RAM.
	 */
	writel(0, modem->gsm_virt + modem->gsm_load_off + GSM_IMAGE_44);
	writel(0, modem->gsm_virt + GSM_READY_OFF);
	writel(0xbb, modem->gsm_virt + modem->gsm_load_off + GSM_IMAGE_48);
	memset_io(modem->gsm_virt + GSM_BLOCK_B_OFF, 0, GSM_BLOCK_B_CLEAR);
	/*
	 * CP 0x80ACFCD4, run once before the first cold release, marks the
	 * layer-1 parameter block valid by writing 1 at block A +0x19670
	 * (it zeroes the 0x6f8-byte block first).  The DSP boot code waits
	 * for that word before it answers with ready word 2.  Only valid for
	 * the IT9220 layout: in layout A this address is image code.
	 */
	if (modem->gsm_load_off)
		writel(1, modem->gsm_virt + GSM_PARAM_READY_OFF);
	dp = ioremap(GSM_DP_PHYS, GSM_DP_WINDOW);
	if (dp) {
		memset_io(dp + GSM_DP_OFF, 0, GSM_DP_CLEAR);
		/* CP sub_81146F1A is reached only from the restart 0x80ACFE40;
		 * the cold start 0x80DD8868 does not write this word and the
		 * proven sibling sequence never writes it either.  A cold start
		 * that announces "restart" while the ready word is 0 can stall.
		 */
		if (!cold || modem->gsm_force_mode)
			writel(GSM_DP_BOOT_MODE, dp + GSM_DP_BOOT_MODE_OFF);
		iounmap(dp);
	}

	/*
	 * gd_hw_start().  The cold path leaves the ready word at zero; the
	 * restart path pre-sets it to 1.  The DSP itself writes 2 when it has
	 * passed its boot stall.
	 */
	if (!cold)
		writel(1, modem->gsm_virt + GSM_READY_OFF);
	if (cold)
		regmap_update_bits(modem->aon_apb, AON_CLK_EB, AON_GSM_RST,
				   AON_GSM_RST);
	regmap_update_bits(modem->aon_apb, AON_MISC_CFG, 0x9620, 0x9620);
	/* The DSP counts 16-bit words. */
	regmap_write(modem->aon_apb, AON_DSP_VEC_GSM, modem->gsm_vector);
	udelay(10);
	regmap_update_bits(modem->aon_apb, AON_DSP_VEC_GSM_STS,
			   AON_GSM_BOOT_EN, AON_GSM_BOOT_EN);
	regmap_update_bits(modem->aon_apb, AON_CLK_EB, AON_GSM_RST, 0);

	/* Poll finely so the core is put back into reset as soon as possible:
	 * with no layer-1 task feeding it a frame every 4.6 ms it must not be
	 * left running.
	 */
	for (polls = 0; polls < wait_ms * 10; polls++) {
		ready = readl(modem->gsm_virt + GSM_READY_OFF);
		if (ready == GSM_READY_MAGIC)
			break;
		udelay(100);
	}
	run = readw(modem->gsm_virt + GSM_RUN_WORD_OFF);
	modem->gsm_ready = ready;
	modem->gsm_started_ms = polls / 10;
	modem->gsm_started_once = true;

	/* Back into reset: no frame instructions are being supplied. */
	regmap_update_bits(modem->aon_apb, AON_CLK_EB, AON_GSM_RST,
			   AON_GSM_RST);
	regmap_update_bits(modem->aon_apb, AON_DSP_VEC_GSM_STS,
			   AON_GSM_BOOT_EN, 0);

	dev_info(modem->dev,
		 "GSM DSP start (%s): load_off=0x%x vector=0x%x ready=%u after %u ms run=0x%x\n",
		 cold ? "cold" : "restart", modem->gsm_load_off,
		 modem->gsm_vector, ready, polls / 10, run);
	return ready == GSM_READY_MAGIC ? 0 : -ETIMEDOUT;
}

static ssize_t gsm_start_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	unsigned int wait_ms = 50;
	int ret;

	if (sscanf(buf, "%u", &wait_ms) != 1)
		wait_ms = 50;
	if (wait_ms < 1)
		wait_ms = 1;
	if (wait_ms > 2000)
		wait_ms = 2000;
	ret = gsm_start(modem, wait_ms);
	return ret ?: count;
}
static DEVICE_ATTR_WO(gsm_start);

static ssize_t gsm_hold_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	if (!modem->aon_apb)
		return -ENODEV;
	regmap_update_bits(modem->aon_apb, AON_CLK_EB, AON_GSM_RST,
			   AON_GSM_RST);
	regmap_update_bits(modem->aon_apb, AON_DSP_VEC_GSM_STS,
			   AON_GSM_BOOT_EN, 0);
	return count;
}
static DEVICE_ATTR_WO(gsm_hold);

static ssize_t gsm_state_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 rst = 0, vec = 0, ben = 0, pmu = 0, fifo = 0, depth = 0;
	u32 ready = 0, hs44 = 0, hs48 = 0, mode = 0;
	u32 fi_in = 0, fi_out = 0, rq_in = 0, rq_out = 0;
	u16 run = 0;
	void __iomem *out, *dp;

	if (modem->aon_apb) {
		regmap_read(modem->aon_apb, AON_CLK_EB, &rst);
		regmap_read(modem->aon_apb, AON_DSP_VEC_GSM, &vec);
		regmap_read(modem->aon_apb, AON_DSP_VEC_GSM_STS, &ben);
	}
	if (modem->pmu_apb)
		regmap_read(modem->pmu_apb, PMU_CP_SOFT_RST, &pmu);
	if (modem->gsm_virt) {
		ready = readl(modem->gsm_virt + GSM_READY_OFF);
		run = readw(modem->gsm_virt + GSM_RUN_WORD_OFF);
		hs44 = readl(modem->gsm_virt + modem->gsm_load_off +
			     GSM_IMAGE_44);
		hs48 = readl(modem->gsm_virt + modem->gsm_load_off +
			     GSM_IMAGE_48);
	}
	dp = ioremap(GSM_DP_PHYS, GSM_DP_WINDOW);
	if (dp) {
		mode = readl(dp + GSM_DP_BOOT_MODE_OFF);
		fi_in = readw(dp + GSM_DP_OFF + 0x3aa);
		fi_out = readw(dp + GSM_DP_OFF + 0x3a8);
		rq_in = readw(dp + GSM_DP_OFF + 0x7d2);
		rq_out = readw(dp + GSM_DP_OFF + 0x7d0);
		iounmap(dp);
	}
	out = ioremap(MBOX_OUTBOX_PHYS, 0x1000);
	if (out) {
		fifo = readl(out + 0x14);
		depth = readl(out + 0x24);
		iounmap(out);
	}
	return sysfs_emit(buf,
			  "load_off=0x%x loaded=%d vector=0x%x\n"
			  "reset=0x%08x (gsm %s) boot_en=0x%08x pmu_b0=0x%08x\n"
			  "ready=%u run=0x%04x last_ready=%u waited_ms=%u\n"
			  "hs44=0x%08x hs48=0x%08x dp_mode=0x%08x\n"
			  "fi in=%u out=%u rq in=%u out=%u\n"
			  "out_fifo=0x%08x depth=0x%08x\n",
			  modem->gsm_load_off, modem->gsm_loaded,
			  modem->gsm_vector, rst,
			  rst & AON_GSM_RST ? "held" : "released", ben, pmu,
			  ready, run, modem->gsm_ready, modem->gsm_started_ms,
			  hs44, hs48, mode, fi_in, fi_out, rq_in, rq_out,
			  fifo, depth);
}
static DEVICE_ATTR_RO(gsm_state);

static ssize_t gsm_load_off_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	return sysfs_emit(buf, "0x%x\n", modem->gsm_load_off);
}

static ssize_t gsm_load_off_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 off;
	int ret;

	ret = kstrtou32(buf, 0, &off);
	if (ret)
		return ret;
	if (off >= modem->gsm.region)
		return -EINVAL;
	modem->gsm_load_off = off;
	/* The entry is always image base + 0x80. */
	modem->gsm_vector = (GSM_RAM_BASE + off + GSM_ENTRY_OFF) >> 1;
	modem->gsm_loaded = false;
	modem->gsm_started_once = false;
	memset_io(modem->gsm_virt, 0, modem->gsm.region);
	dev_info(modem->dev,
		 "GSM DSP load offset 0x%x vector 0x%x; reload needed\n",
		 off, modem->gsm_vector);
	return count;
}
static DEVICE_ATTR_RW(gsm_load_off);

static ssize_t gsm_vector_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	return sysfs_emit(buf, "0x%x\n", modem->gsm_vector);
}

static ssize_t gsm_vector_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	u32 vec;
	int ret;

	ret = kstrtou32(buf, 0, &vec);
	if (ret)
		return ret;
	modem->gsm_vector = vec;
	return count;
}
static DEVICE_ATTR_RW(gsm_vector);

/*
 * Debug helper: write one 32-bit word into the loaded GSM image window while
 * the core is held in reset, for testing parameter/block-A values without a
 * rebuild.  Input: "offset value" in hex (offset from 0x80100000).
 */
static ssize_t gsm_poke_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	unsigned int off, val, rst = 0;
	int ret;

	if (sscanf(buf, "%x %x", &off, &val) != 2)
		return -EINVAL;
	if (!modem->gsm_virt || !modem->aon_apb)
		return -ENODEV;
	if ((off & 3) || off > modem->gsm.region - 4)
		return -EINVAL;
	ret = regmap_read(modem->aon_apb, AON_CLK_EB, &rst);
	if (ret)
		return ret;
	if (!(rst & AON_GSM_RST))
		return -EBUSY;
	writel(val, modem->gsm_virt + off);
	return count;
}
static DEVICE_ATTR_WO(gsm_poke);

/*
 * Read the loaded GSM window.  "offset [words]" (hex, offset from 0x80100000)
 * is stored by a write and dumped by a read, so one attribute both selects and
 * prints.  Used to inspect the parameter block, the boot header and block B
 * after a release without /dev/mem.
 */
static ssize_t gsm_peek_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	unsigned int off = 0, words = 16;

	if (sscanf(buf, "%x %x", &off, &words) < 1)
		return -EINVAL;
	if (!modem->gsm_virt)
		return -ENODEV;
	if ((off & 3) || off >= modem->gsm.region)
		return -EINVAL;
	if (words > 512)
		words = 512;
	if (off + words * 4 > modem->gsm.region)
		words = (modem->gsm.region - off) / 4;
	modem->gsm_peek_off = off;
	modem->gsm_peek_words = words;
	return count;
}

static ssize_t gsm_peek_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	unsigned int i;
	int n = 0;

	if (!modem->gsm_virt)
		return -ENODEV;
	for (i = 0; i < modem->gsm_peek_words; i++) {
		u32 off = modem->gsm_peek_off + i * 4;

		n += sysfs_emit_at(buf, n, "%06x: %08x\n", off,
				   readl(modem->gsm_virt + off));
	}
	return n;
}
static DEVICE_ATTR_RW(gsm_peek);

static ssize_t gsm_force_mode_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", modem->gsm_force_mode);
}

static ssize_t gsm_force_mode_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	unsigned int v;

	if (sscanf(buf, "%u", &v) != 1)
		return -EINVAL;
	modem->gsm_force_mode = !!v;
	return count;
}
static DEVICE_ATTR_RW(gsm_force_mode);

/*
 * Apply the SPL power-up writes FDL1 skips, before a single cold release:
 * clear FORCE_SHUTDOWN/AUTO_SHUTDOWN_EN on every WTLCP power domain (the
 * pmu_dsp_cfg path only does LDSP + WTLCP_SYS), and set the AON analog
 * config word if the boot chain left it at zero. Logs the normal bank
 * before/after so the result is visible without /dev/mem.
 */
static ssize_t spl_power_up_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	static const u16 pmu_regs[] = {
		PMU_PD_WTLCP_LTE_P1, PMU_PD_WTLCP_LTE_P2, PMU_LDSP_CFG,
		PMU_PD_WTLCP_TGDSP,  PMU_PD_WTLCP_HU3GE_A, PMU_WTLCP_SYS_CFG,
		PMU_PD_WTLCP_LTE_P3, PMU_PD_WTLCP_LTE_P4,
	};
	u32 before[ARRAY_SIZE(pmu_regs)], after, ana = 0;
	int i;

	if (!count || buf[0] != '1')
		return count;
	if (!modem->aon_apb || !modem->pmu_apb)
		return -ENODEV;

	for (i = 0; i < ARRAY_SIZE(pmu_regs); i++)
		regmap_read(modem->pmu_apb, pmu_regs[i], &before[i]);

	for (i = 0; i < ARRAY_SIZE(pmu_regs); i++)
		regmap_write(modem->pmu_apb,
			     PMU_CLEAR_BANK + pmu_regs[i], PMU_PD_CLEAR_BOTH);

	for (i = 0; i < ARRAY_SIZE(pmu_regs); i++) {
		regmap_read(modem->pmu_apb, pmu_regs[i], &after);
		dev_info(dev, "SPL pmu[%03x]: %08x -> %08x\n",
			 pmu_regs[i], before[i], after);
	}

	regmap_read(modem->aon_apb, AON_ANA_CFG, &ana);
	if (!ana) {
		regmap_write(modem->aon_apb, AON_ANA_CFG, AON_ANA_CFG_VALUE);
		regmap_read(modem->aon_apb, AON_ANA_CFG, &ana);
		dev_info(dev, "SPL aon[1144]: 0 -> %08x\n", ana);
	} else {
		dev_info(dev, "SPL aon[1144]: left at %08x\n", ana);
	}
	return count;
}
static DEVICE_ATTR_WO(spl_power_up);

static ssize_t power_on_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	int ret;

	if (!count || buf[0] != '1')
		return count;
	ret = dsp_power_on(modem);
	if (ret)
		return ret;
	return count;
}

static ssize_t handshake_store(struct device *dev,
			       struct device_attribute *attr, const char *buf,
			       size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	int ret;

	if (!count || buf[0] != '1')
		return count;
	ret = dsp_handshake(modem);
	if (ret)
		return ret;
	return count;
}

static ssize_t loaded_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", modem->gsm_loaded && modem->lte_loaded);
}

static ssize_t load_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	int ret;

	if (count && buf[0] == '1') {
		ret = load_gsm(modem);
		if (ret)
			return ret;
		ret = load_lte(modem);
		if (ret)
			return ret;
	}
	return count;
}

static ssize_t load_gsm_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	if (count && buf[0] == '1')
		return load_gsm(dev_get_drvdata(dev)) ?: count;
	return count;
}

static ssize_t load_lte_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	if (count && buf[0] == '1')
		return load_lte(dev_get_drvdata(dev)) ?: count;
	return count;
}

/*
 * The loader does not derive cellular status from the DSP. A Linux NAS/AT
 * producer owns these two attributes; until it publishes a measurement, signal
 * is -1 and the operator name is empty.
 */
static ssize_t signal_level_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", modem->signal_level);
}

static ssize_t signal_level_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	int level;
	int ret;

	ret = kstrtoint(buf, 10, &level);
	if (ret)
		return ret;
	if (level < -1 || level > 5)
		return -EINVAL;
	modem->signal_level = level;
	return count;
}

static bool operator_name_valid(const char *name, size_t length)
{
	if (length >= sizeof(((struct ums9117_modem *)0)->operator_name))
		return false;
	for (size_t i = 0; i < length; ++i) {
		unsigned char byte = name[i];

		if (byte < 0x20 || byte == 0x7f)
			return false;
	}
	return true;
}

static ssize_t operator_name_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%s\n", modem->operator_name);
}

static ssize_t operator_name_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct ums9117_modem *modem = dev_get_drvdata(dev);
	size_t length = count;

	/* sysfs show appends a newline; accept it as a terminator only. */
	if (length && buf[length - 1] == '\n')
		--length;
	if (!operator_name_valid(buf, length))
		return -EINVAL;
	memcpy(modem->operator_name, buf, length);
	modem->operator_name[length] = '\0';
	return count;
}

static DEVICE_ATTR_RO(loaded);
static DEVICE_ATTR_RO(dsp_ready);
static DEVICE_ATTR_RO(shared_e00);
static DEVICE_ATTR_RW(shared_e14);
static DEVICE_ATTR_RW(nv_stub);
static DEVICE_ATTR_WO(load);
static DEVICE_ATTR_WO(load_gsm);
static DEVICE_ATTR_WO(load_lte);
static DEVICE_ATTR_WO(power_on);
static DEVICE_ATTR_WO(handshake);
static DEVICE_ATTR_RW(signal_level);
static DEVICE_ATTR_RW(operator_name);

static struct attribute *status_attrs[] = {
	&dev_attr_signal_level.attr,
	&dev_attr_operator_name.attr,
	&dev_attr_loaded.attr,
	&dev_attr_dsp_ready.attr,
	&dev_attr_lte_nv_staged.attr,
	&dev_attr_shared_e00.attr,
	&dev_attr_shared_e04.attr,
	&dev_attr_shared_e08.attr,
	&dev_attr_shared_e0c.attr,
	&dev_attr_shared_e10.attr,
	&dev_attr_shared_e14.attr,
	&dev_attr_shared_e18.attr,
	&dev_attr_shared_e1c.attr,
	&dev_attr_shared_e20.attr,
	&dev_attr_shared_e24.attr,
	&dev_attr_shared_e28.attr,
	&dev_attr_shared_dump.attr,
	&dev_attr_aon130.attr,
	&dev_attr_aon134.attr,
	&dev_attr_aon240.attr,
	&dev_attr_aon244.attr,
	&dev_attr_aon248.attr,
	&dev_attr_aon250.attr,
	&dev_attr_aon254.attr,
	&dev_attr_reg_block.attr,
	&dev_attr_pmu_rw.attr,
	&dev_attr_ldsp_int_unmask.attr,
	&dev_attr_ldsp_boot_delay.attr,
	&dev_attr_aon000.attr,
	&dev_attr_aon004.attr,
	&dev_attr_aon_gate.attr,
	&dev_attr_aon_gate_clr.attr,
	&dev_attr_apcdac_word.attr,
	&dev_attr_sram_probe.attr,
	&dev_attr_dsp_version.attr,
	&dev_attr_adx_boot.attr,
	&dev_attr_adx_replay.attr,
	&dev_attr_adx_alt_probe.attr,
	&dev_attr_rx_queue.attr,
	&dev_attr_dsp_status.attr,
	&dev_attr_adx_ptrs.attr,
	&dev_attr_chip_id.attr,
	&dev_attr_mbox_rx_count.attr,
	&dev_attr_mbox_rx_last.attr,
	&dev_attr_mbox_dump.attr,
	NULL,
};
ATTRIBUTE_GROUPS(status);

static void destroy_status(struct ums9117_modem *modem)
{
	if (modem->status_dev) {
		device_destroy(modem->status_class, 0);
		modem->status_dev = NULL;
	}
	if (!IS_ERR_OR_NULL(modem->status_class)) {
		class_destroy(modem->status_class);
		modem->status_class = NULL;
	}
}

static struct attribute *modem_attrs[] = {
	&dev_attr_loaded.attr,
	&dev_attr_dsp_ready.attr,
	&dev_attr_nv_stub.attr,
	&dev_attr_nv_e00_hi.attr,
	&dev_attr_nv_e04_mask.attr,
	&dev_attr_lte_nv_staged.attr,
	&dev_attr_lte_calib.attr,
	&dev_attr_shared_e00.attr,
	&dev_attr_shared_e04.attr,
	&dev_attr_shared_e08.attr,
	&dev_attr_shared_e0c.attr,
	&dev_attr_shared_e10.attr,
	&dev_attr_shared_e14.attr,
	&dev_attr_shared_e18.attr,
	&dev_attr_shared_e1c.attr,
	&dev_attr_shared_e20.attr,
	&dev_attr_shared_e24.attr,
	&dev_attr_shared_e28.attr,
	&dev_attr_shared_dump.attr,
	&dev_attr_aon130.attr,
	&dev_attr_aon134.attr,
	&dev_attr_aon240.attr,
	&dev_attr_aon244.attr,
	&dev_attr_aon248.attr,
	&dev_attr_aon250.attr,
	&dev_attr_aon254.attr,
	&dev_attr_reg_block.attr,
	&dev_attr_pmu_rw.attr,
	&dev_attr_ldsp_int_unmask.attr,
	&dev_attr_ldsp_boot_delay.attr,
	&dev_attr_aon000.attr,
	&dev_attr_aon004.attr,
	&dev_attr_aon_gate.attr,
	&dev_attr_aon_gate_clr.attr,
	&dev_attr_dsp_mode.attr,
	&dev_attr_apcdac_word.attr,
	&dev_attr_sram_probe.attr,
	&dev_attr_dsp_version.attr,
	&dev_attr_adx_boot.attr,
	&dev_attr_adx_replay.attr,
	&dev_attr_adx_alt_probe.attr,
	&dev_attr_rx_queue.attr,
	&dev_attr_dsp_status.attr,
	&dev_attr_adx_ptrs.attr,
	&dev_attr_chip_id.attr,
	&dev_attr_mbox_rx_count.attr,
	&dev_attr_mbox_rx_last.attr,
	&dev_attr_mbox_dump.attr,
	&dev_attr_load.attr,
	&dev_attr_load_gsm.attr,
	&dev_attr_load_lte.attr,
	&dev_attr_gsm_load_off.attr,
	&dev_attr_gsm_vector.attr,
	&dev_attr_gsm_poke.attr,
	&dev_attr_gsm_peek.attr,
	&dev_attr_gsm_force_mode.attr,
	&dev_attr_gsm_start.attr,
	&dev_attr_gsm_state.attr,
	&dev_attr_gsm_hold.attr,
	&dev_attr_power_on.attr,
	&dev_attr_handshake.attr,
	&dev_attr_dsp_hold.attr,
	&dev_attr_reg_dump.attr,
	&dev_attr_spl_power_up.attr,
	NULL,
};
ATTRIBUTE_GROUPS(modem);

static int ums9117_modem_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct ums9117_modem *modem;
	struct resource *res;
	int ret;

	modem = devm_kzalloc(dev, sizeof(*modem), GFP_KERNEL);
	if (!modem)
		return -ENOMEM;
	modem->dev = dev;
	modem->signal_level = -1;
	modem->ldsp_int_unmask = true;
	modem->ldsp_boot_delay_us = 10;
	modem->gsm_peek_words = 16;

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "dsp-gsm");
	if (!res)
		return -ENODEV;
	modem->gsm.phys = res->start;
	modem->gsm.region = resource_size(res);

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "dsp-lte");
	if (!res)
		return -ENODEV;
	modem->lte.phys = res->start;
	modem->lte.region = resource_size(res);
	modem->lte.limit = LTE_IMAGE_COPY_SIZE;

	/* A bulk image copy into System RAM would corrupt the running kernel and
	 * hard-reset the phone. Refuse to probe unless both DSP windows are
	 * excluded from System RAM (the DTB memory node must start above them).
	 */
	if (region_intersects(modem->gsm.phys, modem->gsm.region,
			      IORESOURCE_SYSTEM_RAM,
			      IORES_DESC_NONE) != REGION_DISJOINT ||
	    region_intersects(modem->lte.phys, modem->lte.region,
			      IORESOURCE_SYSTEM_RAM,
			      IORES_DESC_NONE) != REGION_DISJOINT)
		return dev_err_probe(dev, -EBUSY,
				     "DSP regions overlap System RAM\n");

	/* The DSP regions are SRAM shared with another processor, not ordinary
	 * kernel memory. Map them uncached so memcpy_toio() writes reach the SRAM
	 * (and readl() of the ready magic is not served from a stale cache line).
	 * devm_ioremap_resource() cannot be used because the reserved-memory nodes
	 * already own these ranges, but the ranges are now outside System RAM so
	 * plain devm_ioremap() succeeds.
	 */
	modem->gsm_virt = devm_ioremap(dev, modem->gsm.phys, modem->gsm.region);
	if (!modem->gsm_virt)
		return -ENOMEM;
	modem->lte_virt = devm_ioremap(dev, modem->lte.phys, modem->lte.region);
	if (!modem->lte_virt)
		return -ENOMEM;

	/* LTE DSP shared-memory page holds the ready magic at +0xe14. */
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "dsp-shared");
	if (res) {
		modem->shared_virt =
			devm_ioremap(dev, res->start, resource_size(res));
		if (!modem->shared_virt)
			return -ENOMEM;
	}

	/* AP-visible ADX window (identity-mapped at PA 0xE400). */
	modem->adx = devm_ioremap(dev, DSP_ADX_PHYS, DSP_ADX_WINDOW_SIZE);
	if (!modem->adx)
		dev_warn(dev, "ADX window ioremap failed; ADX commands disabled\n");
	/* Alternate 32-bit host window used by the stock ADX command region. */
	modem->adx_alt = devm_ioremap(dev, 0x8040e400, DSP_ADX_WINDOW_SIZE);
	if (!modem->adx_alt)
		dev_warn(dev, "ADX alt window ioremap failed\n");
	modem->dsp_ddr = devm_ioremap(dev, DSP_DDR_BUFFER_PHYS, 0x200);
	if (!modem->dsp_ddr)
		dev_warn(dev, "DSP DDR buffer ioremap failed\n");
	/*
	 * The CP ADX DDR blocks are mapped lazily in dsp_adx_init(), right
	 * before the cold release, so probe does not touch the reserved pages.
	 */
	modem->cp_globals = devm_ioremap(dev, CP_GLOBALS_PHYS, CP_GLOBALS_SIZE);
	if (!modem->cp_globals)
		dev_warn(dev, "CP globals ioremap failed\n");

	/* AON/PMU regmaps are optional so the loader still works without them. */	modem->aon_apb = syscon_regmap_lookup_by_phandle(dev->of_node,
							 "fplinux,aon-apb");
	if (IS_ERR(modem->aon_apb))
		modem->aon_apb = NULL;
	modem->pmu_apb = syscon_regmap_lookup_by_phandle(dev->of_node,
							 "fplinux,pmu-apb");
	if (IS_ERR(modem->pmu_apb))
		modem->pmu_apb = NULL;

	/* CP LTE ADX registers target 3 (MBOX_DSP_CMD) for the ready exchange. */
	modem->mbox_client.dev = dev;
	modem->mbox_client.rx_callback = ums9117_modem_rx;
	modem->dsp_chan =
		mbox_request_channel_byname(&modem->mbox_client, "dsp");
	if (IS_ERR(modem->dsp_chan)) {
		ret = PTR_ERR(modem->dsp_chan);
		dev_warn(dev, "DSP mailbox channel unavailable: %d\n", ret);
		modem->dsp_chan = NULL;
	}

	{
		u32 header;

		/* CP FUN_80BC6990/80BC6994 loads the GSM partition raw (header
		 * included) at 0x80100000 for 0x300000 bytes, so do not skip the
		 * V1GGE_Bugid header here: the DSP entry expects it in place.
		 */
		modem->gsm.header = 0;
		modem->lte.header = 0; /* raw CEVA image */
		if (!of_property_read_u32(dev->of_node, "fplinux,gsm-header",
					  &header))
			modem->gsm.header = header;
		if (!of_property_read_u32(dev->of_node, "fplinux,lte-header",
					  &header))
			modem->lte.header = header;
		if (!of_property_read_u32(dev->of_node,
					  "fplinux,lte-copy-size", &header))
			modem->lte.limit = header;
	}

	if (of_property_read_string(dev->of_node, "firmware-name-gsm",
				    &modem->gsm.name))
		modem->gsm.name = "ums9117/gsm_dsp.bin";
	if (of_property_read_string(dev->of_node, "firmware-name-lte",
				    &modem->lte.name))
		modem->lte.name = "ums9117/lte_dsp.bin";
	if (of_property_read_string(dev->of_node, "firmware-name-lte-calib",
				    &modem->lte_calib_name))
		modem->lte_calib_name = "fplinux/inoi244-lte-calibration-downloaded.bin";

	/* Optional pre-seeded value for the NV calibration word. The sysfs
	 * attribute can still override it before "power_on" is written.
	 */
	if (!of_property_read_u32(dev->of_node, "fplinux,dsp-nv-stub",
				  &modem->nv_stub))
		modem->nv_stub_set = true;
	if (!of_property_read_u32(dev->of_node, "fplinux,dsp-nv-e00-hi",
				  &modem->nv_e00_hi))
		modem->nv_e00_hi_set = true;
	if (!of_property_read_u32(dev->of_node, "fplinux,dsp-nv-e04-mask",
				  &modem->nv_e04_mask))
		modem->nv_e04_mask_set = true;

	/* APCDAC calibration word (efuse block 24) and AON chip id, both copied
	 * into the LTE shared page before the DSP starts.
	 */
	if (!of_property_read_u32(dev->of_node, "fplinux,chip-id",
				  &modem->chip_id))
		modem->chip_id_set = true;
	modem->apcdac_cell = nvmem_cell_get(dev, "apcdac");
	if (IS_ERR(modem->apcdac_cell)) {
		dev_warn(dev, "APCDAC efuse cell unavailable: %ld\n",
			 PTR_ERR(modem->apcdac_cell));
		modem->apcdac_cell = NULL;
	}

	platform_set_drvdata(pdev, modem);

	modem->gsm_load_off = GSM_IMAGE_OFF_DEFAULT;
	modem->gsm_vector = GSM_VECTOR_DEFAULT;

	/* A stable class device lets userspace publish cellular status without
	 * depending on the platform device's numbered path.
	 */
	modem->status_class = class_create("fplinux_modem");
	if (IS_ERR(modem->status_class)) {
		ret = PTR_ERR(modem->status_class);
		modem->status_class = NULL;
		goto out_mbox;
	}
	modem->status_dev = device_create_with_groups(
		modem->status_class, dev, 0, modem, status_groups, "modem");
	if (IS_ERR(modem->status_dev)) {
		ret = PTR_ERR(modem->status_dev);
		modem->status_dev = NULL;
		destroy_status(modem);
		goto out_mbox;
	}
	ret = sysfs_create_groups(&dev->kobj, modem_groups);
	if (ret)
		goto out_status;
	return 0;

out_status:
	destroy_status(modem);
out_mbox:
	if (modem->dsp_chan)
		mbox_free_channel(modem->dsp_chan);
	if (modem->apcdac_cell)
		nvmem_cell_put(modem->apcdac_cell);
	return ret;
}

static void ums9117_modem_remove(struct platform_device *pdev)
{
	struct ums9117_modem *modem = platform_get_drvdata(pdev);

	sysfs_remove_groups(&pdev->dev.kobj, modem_groups);
	destroy_status(modem);
	if (modem->dsp_chan)
		mbox_free_channel(modem->dsp_chan);
	if (modem->apcdac_cell)
		nvmem_cell_put(modem->apcdac_cell);
}

static const struct of_device_id ums9117_modem_of_match[] = {
	{ .compatible = "fplinux,ums9117-modem" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, ums9117_modem_of_match);

static struct platform_driver ums9117_modem_driver = {
	.probe = ums9117_modem_probe,
	.remove = ums9117_modem_remove,
	.driver = {
		.name = "ums9117-modem",
		.of_match_table = ums9117_modem_of_match,
	},
};
module_platform_driver(ums9117_modem_driver);

MODULE_DESCRIPTION("UMS9117 cellular DSP loader foundation");
MODULE_LICENSE("GPL");
