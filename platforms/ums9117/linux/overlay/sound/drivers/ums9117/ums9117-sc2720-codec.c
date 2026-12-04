// SPDX-License-Identifier: GPL-2.0-only
#include <linux/bitfield.h>
#include <linux/bitops.h>
#include <linux/clk.h>
#include <linux/mfd/syscon.h>
#include <linux/regmap.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/irqflags.h>
#include <linux/kconfig.h>
#include <linux/preempt.h>
#include <linux/property.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "ums9117-sc2720-codec.h"
#include "ums9117-sc2720-calibration.h"
#include "ums9117-sc2720-regs.h"

/* Bound the wait with interrupts disabled during amplifier mode selection. */
#define UMS9117_SPEAKER_EDGE_COUNT_MAX 7
#define UMS9117_SPEAKER_EDGE_DELAY_US_MAX 10U
#define UMS9117_SPEAKER_OFF_DELAY_US_MAX 20000U

#define SC2720_CHIP_ID_LOW 0x0c00U
#define SC2720_CHIP_ID_HIGH 0x0c04U
#define SC2720_MODULE_EN0 0x0c08U
#define SC2720_ARM_CLK_EN0 0x0c0cU
#define SC2720_SOFT_RST0 0x0c14U
#define SC2720_AUDIO_CTRL0 0x0e08U

#define SC2720_ANA_PMU1 0x0704U
#define SC2720_ANA_PMU2 0x0708U
#define SC2720_ANA_PMU3 0x070cU
#define SC2720_ANA_PMU4 0x0710U
#define SC2720_ANA_PMU5 0x0714U
#define SC2720_ANA_CLK0 0x0718U
#define SC2720_ANA_CDC0 0x071cU
#define SC2720_ANA_CDC1 0x0720U
#define SC2720_ANA_HDT0 0x0730U
#define SC2720_ANA_HDT1 0x0734U
#define SC2720_ANA_HDT2 0x0738U
#define SC2720_ANA_DCL0 0x073cU
#define SC2720_ANA_CLK1 0x077cU
#define SC2720_AUD_CFGA_LP_MODULE_CTRL 0x0830U
#define SC2720_AUD_CFGA_ANA_ET2 0x0834U
#define SC2720_AUD_CFGA_CLK_EN 0x0838U

#define SC2720_ID_LOW 0xa003U
#define SC2720_ID_HIGH 0x2720U

#define SC2720_AUD_MODULE_EN BIT(4)
#define SC2720_AUD_IF_CLOCKS (BIT(1) | BIT(0))
#define SC2720_AUD_RESETS (BIT(13) | BIT(12) | BIT(8))
#define SC2720_AUD_IF_TX_INVERT BIT(3)

#define SC2720_AUD_VB_EN BIT(15)
#define SC2720_AUD_VB_SLEEP_PD BIT(13)
#define SC2720_MICBIAS_EN BIT(10)
#define SC2720_HEADMIC_BIAS_EN BIT(9)
#define SC2720_MICBIAS_POWER_DOWN BIT(2)
#define SC2720_HEADMIC_FILTER_EN BIT(0)
#define SC2720_MICBIAS_VOLTAGE_MASK GENMASK(2, 0)
#define SC2720_MICBIAS_VOLTAGE_DEFAULT 2U
#define SC2720_ADPGA_BIAS_CURRENT_MASK GENMASK(8, 5)
#define SC2720_VBG_SEL_1P50_V BIT(6)
#define SC2720_VBG_TEMP_TUNE_MASK GENMASK(4, 3)
#define SC2720_VBG_TEMP_TUNE_REDUCE BIT(3)
#define SC2720_VBG_CONFIG_MASK \
	(SC2720_VBG_SEL_1P50_V | SC2720_VBG_TEMP_TUNE_MASK)
#define SC2720_AUD_POWER                                                \
	(SC2720_AUD_VB_EN | SC2720_AUD_VB_SLEEP_PD | SC2720_AUD_BG_EN | \
	 SC2720_AUD_BIAS_EN)

#define SC2720_PA_OVP_VOLTAGE_MASK GENMASK(9, 7)
#define SC2720_PA_OVP_5P8_V 0U
#define SC2720_PA_SPREAD_EN BIT(7)
#define SC2720_PA_EMI_MASK GENMASK(10, 8)
#define SC2720_PA_CLASS_D_EN BIT(14)
#define SC2720_PA_FREQUENCY_MASK GENMASK(11, 9)
#define SC2720_PA_PROFILE_FREQUENCY_MASK GENMASK(2, 0)
#define SC2720_PA_PROFILE_SPREAD_EN BIT(3)
#define SC2720_PA_PROFILE_CLASS_D_EN BIT(4)
#define SC2720_PA_PROFILE_EMI_MASK GENMASK(7, 5)

#define SC2720_DIG_CLK_6P5M_EN BIT(14)
#define SC2720_ANA_CLK_EN BIT(12)
#define SC2720_AD_CLK_EN BIT(11)
#define SC2720_AD_CLK_RST BIT(10)
#define SC2720_DA_CLK_EN BIT(9)
#define SC2720_DRV_CLK_EN BIT(8)
#define SC2720_PLAYBACK_CLOCKS                                           \
	(SC2720_DIG_CLK_6P5M_EN | SC2720_ANA_CLK_EN | SC2720_DA_CLK_EN | \
	 SC2720_DRV_CLK_EN)

#define SC2720_DCL_EN BIT(6)
#define SC2720_DCL_RST BIT(5)
#define SC2720_DRV_SOFT_EN BIT(1)
#define SC2720_DPOP_AUTO_RST BIT(0)
#define SC2720_DCL_CONTROL                                     \
	(SC2720_DCL_EN | SC2720_DCL_RST | SC2720_DRV_SOFT_EN | \
	 SC2720_DPOP_AUTO_RST)
#define SC2720_AUD_CLK_PN_MASK 0x00ffU
#define SC2720_AUD_CLK_PN_VALUE 0x000dU

#define SC2720_CLK_AUD_6P5M_EN BIT(4)
#define SC2720_CLK_AUD_HID_EN BIT(2)
#define SC2720_CLK_AUD_1K_EN BIT(1)
#define SC2720_CLK_AUD_32K_EN BIT(0)
#define SC2720_CODEC_CLOCKS                               \
	(SC2720_CLK_AUD_6P5M_EN | SC2720_CLK_AUD_HID_EN | \
	 SC2720_CLK_AUD_1K_EN | SC2720_CLK_AUD_32K_EN)
#define SC2720_DAC_EN_L BIT(2)
#define SC2720_DAC_EN_R BIT(4)
#define SC2720_ADC_EN_L BIT(3)
#define SC2720_ADC_EN_R BIT(5)
#define SC2720_ADPGA_BIAS_EN BIT(15)
#define SC2720_ADPGA_BUFFER_EN BIT(14)
#define SC2720_ADPGAL_EN BIT(13)
#define SC2720_ADPGAL_BYPASS_MASK GENMASK(11, 10)
#define SC2720_ADCL_EN BIT(7)
#define SC2720_ADCL_RESET BIT(6)
#define SC2720_HEADMIC_DEPOP BIT(2)
#define SC2720_HEADMIC_DEPOP_VCM BIT(1)
#define SC2720_ADPGAL_GAIN_MASK GENMASK(11, 9)
#define SC2720_ADPGAL_GAIN_DEFAULT 7U
#define SC2720_MIC1_TO_PGAL BIT(3)
#define SC2720_HEADMIC_TO_PGAL BIT(1)
#define SC2720_ADC_INPUT_MIXERS GENMASK(3, 0)
#define SC2720_CAPTURE_CLOCKS \
	(SC2720_DIG_CLK_6P5M_EN | SC2720_ANA_CLK_EN | SC2720_AD_CLK_EN)
#define SC2720_CAPTURE_ANALOG                                               \
	(SC2720_ADPGA_BIAS_EN | SC2720_ADPGA_BUFFER_EN | SC2720_ADPGAL_EN | \
	 SC2720_ADCL_EN)
#define SC2720_DAC_ENABLE (SC2720_DAC_EN_L | SC2720_DAC_EN_R)
#define SC2720_DALR_MIX_MASK GENMASK(3, 2)
#define SC2720_DAS_MIX_MASK GENMASK(1, 0)

#define SC2720_ADVCMI_INT_SEL_MASK GENMASK(13, 12)
#define SC2720_DALR_OFFSET_MASK (BIT(5) | BIT(4) | BIT(3))
#define SC2720_DALR_OFFSET_2 BIT(4)
#define SC2720_DAS_OFFSET_MASK GENMASK(2, 0)
#define SC2720_DAS_OFFSET_2 2U
#define SC2720_DAC_EN_L_ANALOG BIT(12)
#define SC2720_DAC_EN_R_ANALOG BIT(11)
#define SC2720_HPL_DUMMY_LOOP BIT(10)
#define SC2720_HPL_DUMMY_LOOP_END BIT(9)
#define SC2720_HPR_DUMMY_LOOP BIT(8)
#define SC2720_HPR_DUMMY_LOOP_END BIT(7)
#define SC2720_HPL_EN BIT(4)
#define SC2720_HPR_EN BIT(3)
#define SC2720_DAS_OFFSET_EN BIT(11)
#define SC2720_HEADMIC_TO_PA_DEBUG BIT(5)
#define SC2720_HPL_GAIN_SHIFT 4
#define SC2720_HP_VOLUME_DEFAULT 1U
#define SC2720_PA_GAIN_MASK GENMASK(15, 12)
#define SC2720_PA_GAIN_STEP 5U

#define SC2720_HEDET_VREF_EN BIT(11)
#define SC2720_HEDET_V2AD_SCALE BIT(9)
#define SC2720_HEDET_V2I_SEL_MASK GENMASK(3, 0)
#define SC2720_HEDET_V2I_SEL_1_UA 2U
#define SC2720_HEDET_MICDET_REF_SEL_MASK GENMASK(15, 13)
#define SC2720_HEDET_MICDET_REF_SEL_2P6_V 6U
#define SC2720_HEDET_MICDET_HYS_SEL_MASK GENMASK(12, 11)
#define SC2720_HEDET_LDET_REFL_SEL_MASK GENMASK(10, 8)
#define SC2720_HEDET_LDET_REFL_SEL_300_MV 6U
#define SC2720_HEDET_LDET_REFH_SEL_MASK GENMASK(7, 6)
#define SC2720_HEDET_LDET_REFH_SEL_1P7_V 0U
#define SC2720_HEDET_LDET_PU_PD_MASK GENMASK(5, 4)
#define SC2720_HEDET_LDET_PULL_UP 0U
#define SC2720_HEDET_LDET_L_HYS_SEL_MASK GENMASK(3, 2)
#define SC2720_HEDET_LDET_H_HYS_SEL_MASK GENMASK(1, 0)
#define SC2720_HEDET_HYS_SEL_20_MV 1U
#define SC2720_HEDET_BDET_REF_SEL_MASK GENMASK(10, 7)
/* The stock button-detect threshold code. */
#define SC2720_HEDET_BDET_REF_SEL_STOCK 0xaU
#define SC2720_HEDET_BDET_HYS_SEL_MASK GENMASK(6, 5)
#define SC2720_PLGPD_EN BIT(4)
#define SC2720_HPL_EN_D2HDT_EN BIT(2)

#define SC2720_STS2_HARDWARE_CONTROLLED GENMASK(3, 1)
#define SC2720_STS2_RW_MASK 0xebceU
#define SC2720_STS2_START_MASK (SC2720_CALDC_START | SC2720_DEPOP_CHARGE_START)
#define SC2720_STS2_RESTORE_MASK \
	(SC2720_STS2_RW_MASK &   \
	 ~(SC2720_STS2_START_MASK | SC2720_STS2_HARDWARE_CONTROLLED))

enum ums9117_sc2720_codec_register {
	UMS9117_SC2720_CODEC_MODULE_EN0,
	UMS9117_SC2720_CODEC_SOFT_RST0,
	UMS9117_SC2720_CODEC_ARM_CLK_EN0,
	UMS9117_SC2720_CODEC_ANA_PMU0,
	UMS9117_SC2720_CODEC_ANA_CLK0,
	UMS9117_SC2720_CODEC_ANA_DCL0,
	UMS9117_SC2720_CODEC_ANA_CLK1,
	UMS9117_SC2720_CODEC_CFGA_CLK_EN,
	UMS9117_SC2720_CODEC_AUDIO_CTRL0,
	UMS9117_SC2720_CODEC_CFGA_LP_MODULE_CTRL,
	UMS9117_SC2720_CODEC_CFGA_ANA_ET2,
	UMS9117_SC2720_CODEC_ANA_CDC1,
	UMS9117_SC2720_CODEC_ANA_DCL4,
	UMS9117_SC2720_CODEC_ANA_DCL6,
	UMS9117_SC2720_CODEC_ANA_DCL7,
	UMS9117_SC2720_CODEC_ANA_STS0,
	UMS9117_SC2720_CODEC_ANA_STS2,
	UMS9117_SC2720_CODEC_ANA_CDC4,
	UMS9117_SC2720_CODEC_ANA_CDC3,
	UMS9117_SC2720_CODEC_ANA_CDC2,
	UMS9117_SC2720_CODEC_REGISTER_COUNT,
};

struct ums9117_sc2720_codec_register_desc {
	u16 offset;
	u16 mask;
};

static const struct ums9117_sc2720_codec_register_desc ums9117_sc2720_codec_registers[] = {
	[UMS9117_SC2720_CODEC_MODULE_EN0] = { SC2720_MODULE_EN0,
					      SC2720_AUD_MODULE_EN },
	[UMS9117_SC2720_CODEC_SOFT_RST0] = { SC2720_SOFT_RST0,
					     SC2720_AUD_RESETS },
	[UMS9117_SC2720_CODEC_ARM_CLK_EN0] = { SC2720_ARM_CLK_EN0,
					       SC2720_AUD_IF_CLOCKS },
	[UMS9117_SC2720_CODEC_ANA_PMU0] = { SC2720_ANA_PMU0,
					    SC2720_AUD_POWER |
						    SC2720_VBG_CONFIG_MASK },
	[UMS9117_SC2720_CODEC_ANA_CLK0] = { SC2720_ANA_CLK0,
					    SC2720_PLAYBACK_CLOCKS |
						    SC2720_AD_CLK_RST },
	[UMS9117_SC2720_CODEC_ANA_DCL0] = { SC2720_ANA_DCL0,
					    SC2720_DCL_CONTROL },
	[UMS9117_SC2720_CODEC_ANA_CLK1] = { SC2720_ANA_CLK1,
					    SC2720_AUD_CLK_PN_MASK },
	[UMS9117_SC2720_CODEC_CFGA_CLK_EN] = { SC2720_AUD_CFGA_CLK_EN,
					       SC2720_CODEC_CLOCKS },
	[UMS9117_SC2720_CODEC_AUDIO_CTRL0] = { SC2720_AUDIO_CTRL0,
					       SC2720_AUD_IF_TX_INVERT },
	[UMS9117_SC2720_CODEC_CFGA_LP_MODULE_CTRL] = { SC2720_AUD_CFGA_LP_MODULE_CTRL,
						       SC2720_DAC_ENABLE },
	[UMS9117_SC2720_CODEC_CFGA_ANA_ET2] = { SC2720_AUD_CFGA_ANA_ET2,
						SC2720_DALR_MIX_MASK },
	[UMS9117_SC2720_CODEC_ANA_CDC1] = { SC2720_ANA_CDC1,
					    SC2720_ADVCMI_INT_SEL_MASK |
						    SC2720_DALR_OFFSET_MASK },
	[UMS9117_SC2720_CODEC_ANA_DCL4] = { SC2720_ANA_DCL4, 0xffffU },
	[UMS9117_SC2720_CODEC_ANA_DCL6] = { SC2720_ANA_DCL6, 0x7ffeU },
	[UMS9117_SC2720_CODEC_ANA_DCL7] = { SC2720_ANA_DCL7, 0x7fffU },
	[UMS9117_SC2720_CODEC_ANA_STS0] = { SC2720_ANA_STS0, 0xffffU },
	[UMS9117_SC2720_CODEC_ANA_STS2] = { SC2720_ANA_STS2,
					    SC2720_STS2_RESTORE_MASK },
	[UMS9117_SC2720_CODEC_ANA_CDC4] = { SC2720_ANA_CDC4,
					    SC2720_HP_GAIN_MASK },
	[UMS9117_SC2720_CODEC_ANA_CDC3] = { SC2720_ANA_CDC3,
					    SC2720_DALR_OFFSET_EN |
						    SC2720_CDC3_OUTPUT_MIXERS },
	[UMS9117_SC2720_CODEC_ANA_CDC2] = { SC2720_ANA_CDC2,
					    SC2720_CDC2_OUTPUT_MASK },
};

/* These fields belong to speaker playback, not to the ADC or headphones. */
static const struct ums9117_sc2720_codec_register_desc speaker_registers[] = {
	{ SC2720_ANA_PMU3, SC2720_PA_OVP_VOLTAGE_MASK },
	{ SC2720_ANA_PMU4, SC2720_PA_SPREAD_EN | SC2720_PA_EMI_MASK },
	{ SC2720_ANA_PMU5, SC2720_PA_CLASS_D_EN | SC2720_PA_FREQUENCY_MASK },
	{ SC2720_AUD_CFGA_ANA_ET2, SC2720_DAS_MIX_MASK },
	{ SC2720_ANA_CDC1, SC2720_DAS_OFFSET_MASK },
	{ SC2720_ANA_CDC3, SC2720_DAS_OFFSET_EN | SC2720_HEADMIC_TO_PA_DEBUG },
	{ SC2720_ANA_CDC4, SC2720_PA_GAIN_MASK },
};

/* Capture does not run the headphone calibration or reset its registers. */
static const struct ums9117_sc2720_codec_register_desc capture_registers[] = {
	{ SC2720_MODULE_EN0, SC2720_AUD_MODULE_EN },
	{ SC2720_ARM_CLK_EN0, SC2720_AUD_IF_CLOCKS },
	{ SC2720_ANA_PMU0,
	  SC2720_AUD_POWER | SC2720_MICBIAS_EN | SC2720_MICBIAS_POWER_DOWN },
	{ SC2720_ANA_PMU1, SC2720_MICBIAS_VOLTAGE_MASK },
	{ SC2720_ANA_PMU2, SC2720_ADPGA_BIAS_CURRENT_MASK },
	{ SC2720_ANA_CLK0, SC2720_CAPTURE_CLOCKS | SC2720_AD_CLK_RST },
	{ SC2720_AUD_CFGA_CLK_EN, SC2720_CLK_AUD_6P5M_EN |
					  SC2720_CLK_AUD_1K_EN |
					  SC2720_CLK_AUD_32K_EN },
	{ SC2720_ANA_CDC1,
	  SC2720_ADVCMI_INT_SEL_MASK | SC2720_ADPGAL_GAIN_MASK },
	{ SC2720_ANA_CDC3, SC2720_ADC_INPUT_MIXERS },
	{ SC2720_ANA_CDC0, SC2720_CAPTURE_ANALOG | SC2720_ADPGAL_BYPASS_MASK |
				   SC2720_ADCL_RESET },
	{ SC2720_AUD_CFGA_LP_MODULE_CTRL, SC2720_ADC_EN_L },
};

/* Restore shared fields only after the last prepared direction releases them. */
static const struct ums9117_sc2720_codec_register_desc shared_registers[] = {
	{ SC2720_MODULE_EN0, SC2720_AUD_MODULE_EN },
	{ SC2720_SOFT_RST0, SC2720_AUD_RESETS },
	{ SC2720_ARM_CLK_EN0, SC2720_AUD_IF_CLOCKS },
	{ SC2720_ANA_PMU0, SC2720_AUD_POWER | SC2720_VBG_CONFIG_MASK },
	{ SC2720_ANA_CLK0,
	  SC2720_DIG_CLK_6P5M_EN | SC2720_ANA_CLK_EN | SC2720_AD_CLK_RST },
	{ SC2720_ANA_CLK1, SC2720_AUD_CLK_PN_MASK },
	{ SC2720_AUD_CFGA_CLK_EN, SC2720_CLK_AUD_6P5M_EN |
					  SC2720_CLK_AUD_1K_EN |
					  SC2720_CLK_AUD_32K_EN },
	{ SC2720_ANA_CDC1, SC2720_ADVCMI_INT_SEL_MASK },
};

struct ums9117_sc2720_codec_field {
	u16 offset;
	u16 mask;
	u16 value;
};

/*
 * The stock headset detector setup, in stock order. Stock firmware enables
 * the microphone and button detectors and the headset microphone bias only
 * after an insertion; they are not part of this setup.
 */
static const struct ums9117_sc2720_codec_field jack_detect_fields[] = {
	{ SC2720_MODULE_EN0, SC2720_AUD_MODULE_EN, SC2720_AUD_MODULE_EN },
	{ SC2720_AUD_CFGA_CLK_EN, SC2720_CLK_AUD_HID_EN,
	  SC2720_CLK_AUD_HID_EN },
	{ SC2720_ANA_HDT0,
	  SC2720_HEDET_VREF_EN | SC2720_HEDET_V2AD_SCALE |
		  SC2720_HEDET_V2I_SEL_MASK,
	  SC2720_HEDET_VREF_EN | SC2720_HEDET_V2AD_SCALE |
		  FIELD_PREP_CONST(SC2720_HEDET_V2I_SEL_MASK,
				   SC2720_HEDET_V2I_SEL_1_UA) },
	{ SC2720_ANA_HDT1,
	  SC2720_HEDET_MICDET_REF_SEL_MASK | SC2720_HEDET_MICDET_HYS_SEL_MASK |
		  SC2720_HEDET_LDET_REFL_SEL_MASK |
		  SC2720_HEDET_LDET_REFH_SEL_MASK |
		  SC2720_HEDET_LDET_PU_PD_MASK |
		  SC2720_HEDET_LDET_L_HYS_SEL_MASK |
		  SC2720_HEDET_LDET_H_HYS_SEL_MASK,
	  FIELD_PREP_CONST(SC2720_HEDET_MICDET_REF_SEL_MASK,
			   SC2720_HEDET_MICDET_REF_SEL_2P6_V) |
		  FIELD_PREP_CONST(SC2720_HEDET_MICDET_HYS_SEL_MASK,
				   SC2720_HEDET_HYS_SEL_20_MV) |
		  FIELD_PREP_CONST(SC2720_HEDET_LDET_REFL_SEL_MASK,
				   SC2720_HEDET_LDET_REFL_SEL_300_MV) |
		  FIELD_PREP_CONST(SC2720_HEDET_LDET_REFH_SEL_MASK,
				   SC2720_HEDET_LDET_REFH_SEL_1P7_V) |
		  FIELD_PREP_CONST(SC2720_HEDET_LDET_PU_PD_MASK,
				   SC2720_HEDET_LDET_PULL_UP) |
		  FIELD_PREP_CONST(SC2720_HEDET_LDET_L_HYS_SEL_MASK,
				   SC2720_HEDET_HYS_SEL_20_MV) |
		  FIELD_PREP_CONST(SC2720_HEDET_LDET_H_HYS_SEL_MASK,
				   SC2720_HEDET_HYS_SEL_20_MV) },
	{ SC2720_ANA_HDT2,
	  SC2720_HEDET_BDET_REF_SEL_MASK | SC2720_HEDET_BDET_HYS_SEL_MASK |
		  SC2720_PLGPD_EN | SC2720_HPL_EN_D2HDT_EN,
	  FIELD_PREP_CONST(SC2720_HEDET_BDET_REF_SEL_MASK,
			   SC2720_HEDET_BDET_REF_SEL_STOCK) |
		  FIELD_PREP_CONST(SC2720_HEDET_BDET_HYS_SEL_MASK,
				   SC2720_HEDET_HYS_SEL_20_MV) |
		  SC2720_PLGPD_EN | SC2720_HPL_EN_D2HDT_EN },
	{ SC2720_ANA_PMU0, SC2720_VBG_SEL_1P50_V | SC2720_MICBIAS_POWER_DOWN,
	  SC2720_VBG_SEL_1P50_V },
	{ SC2720_ANA_PMU0, SC2720_AUD_VB_EN, SC2720_AUD_VB_EN },
	{ SC2720_ANA_PMU0, SC2720_HEADMIC_FILTER_EN, SC2720_HEADMIC_FILTER_EN },
};

/* Mute, -15, -12, -9, -6, -3 and 0 dB, in increasing volume order. */
static const u8 sc2720_hp_gain[] = { 0xf, 0x9, 0x8, 0x7, 0x6, 0x5, 0x4 };

struct ums9117_sc2720_codec {
	struct device *dev;
	struct gpio_desc *speaker_enable;
	u32 speaker_enable_delays_us[UMS9117_SPEAKER_EDGE_COUNT_MAX];
	unsigned int speaker_enable_edges;
	u32 speaker_off_delay_us;
	bool headphone_fed_speaker;
	bool speaker_playback_active;
	/* Marked before mode selection so a partial enable is closed too. */
	bool speaker_on;
	struct regmap *regmap;
	struct clk *xtal;
	unsigned int saved[UMS9117_SC2720_CODEC_REGISTER_COUNT];
	unsigned int speaker_saved[ARRAY_SIZE(speaker_registers)];
	unsigned int capture_saved[ARRAY_SIZE(capture_registers)];
	unsigned int shared_saved[ARRAY_SIZE(shared_registers)];
	unsigned int shared_owned[ARRAY_SIZE(shared_registers)];
	unsigned int volume_left;
	unsigned int volume_right;
	/* Requested outputs; enabled playback opens them. */
	unsigned int outputs;
	u16 pa_word;
	unsigned int allowed_outputs;
	bool speaker_muted;
	/* The vibrate tone keeps the PA open and open headphones muted. */
	bool vibration;
	/* Marked before opening so that a partial open is closed as well. */
	bool hp_open;
	bool pa_open;
	/* A partial PA transition must be closed before it can be reopened. */
	bool pa_ready;
	/* A PA opened since prepare, so its fields must be restored. */
	bool pa_used;
	bool dirty;
	/* Successful DC/depop calibration survives ordinary playback stops. */
	bool prepared;
	bool enabled;
	bool xtal_held;
	bool capture_dirty;
	bool capture_prepared;
	enum ums9117_sc2720_capture_source capture_source;
};

static unsigned int shared_register_mask(u32 offset)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(shared_registers); i++)
		if (shared_registers[i].offset == offset)
			return shared_registers[i].mask;
	return 0;
}

static void claim_shared_fields(struct ums9117_sc2720_codec *codec, u32 offset,
				unsigned int mask)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(shared_registers); i++)
		if (shared_registers[i].offset == offset)
			codec->shared_owned[i] |= mask &
						  shared_registers[i].mask;
}

static int release_shared(struct ums9117_sc2720_codec *codec)
{
	unsigned int value;
	unsigned int i;
	int first_error = 0;
	int ret;

	if (codec->dirty || codec->capture_dirty || !codec->xtal_held)
		return 0;
	for (i = ARRAY_SIZE(shared_registers); i-- > 0;) {
		if (!codec->shared_owned[i])
			continue;
		ret = regmap_update_bits(codec->regmap,
					 shared_registers[i].offset,
					 codec->shared_owned[i],
					 codec->shared_saved[i]);
		if (!ret)
			ret = regmap_read(codec->regmap,
					  shared_registers[i].offset, &value);
		if (!ret &&
		    (value & codec->shared_owned[i]) !=
			    (codec->shared_saved[i] & codec->shared_owned[i]))
			ret = -EIO;
		first_error = first_error ?: ret;
	}
	if (first_error)
		return first_error;
	memset(codec->shared_owned, 0, sizeof(codec->shared_owned));
	clk_disable_unprepare(codec->xtal);
	codec->xtal_held = false;
	return 0;
}

static int acquire_shared(struct ums9117_sc2720_codec *codec)
{
	unsigned int i;
	int ret;

	/* Finish a failed final restore before starting a fresh ownership cycle. */
	ret = release_shared(codec);
	if (ret || codec->xtal_held)
		return ret;
	for (i = 0; i < ARRAY_SIZE(shared_registers); i++) {
		ret = regmap_read(codec->regmap, shared_registers[i].offset,
				  &codec->shared_saved[i]);
		if (ret)
			return ret;
	}
	ret = clk_prepare_enable(codec->xtal);
	if (!ret)
		codec->xtal_held = true;
	return ret;
}

static int ums9117_sc2720_codec_sts2_update(struct ums9117_sc2720_codec *codec,
					    u16 mask, unsigned int value)
{
	return regmap_write_bits(codec->regmap, SC2720_ANA_STS2, mask, value);
}

static int ums9117_sc2720_codec_sts2_restore(struct ums9117_sc2720_codec *codec,
					     u16 saved)
{
	unsigned int value;
	int ret;

	ret = ums9117_sc2720_codec_sts2_update(codec, SC2720_STS2_RESTORE_MASK,
					       saved);
	if (ret)
		return ret;
	ret = regmap_read(codec->regmap, SC2720_ANA_STS2, &value);
	if (ret)
		return ret;
	if ((value & SC2720_STS2_RESTORE_MASK) !=
	    (saved & SC2720_STS2_RESTORE_MASK))
		return -EIO;
	return 0;
}

static int
ums9117_sc2720_codec_check_identity(struct ums9117_sc2720_codec *codec)
{
	unsigned int high;
	unsigned int low;
	int ret;

	ret = regmap_read(codec->regmap, SC2720_CHIP_ID_LOW, &low);
	if (!ret)
		ret = regmap_read(codec->regmap, SC2720_CHIP_ID_HIGH, &high);
	if (ret)
		return ret;
	if (low != SC2720_ID_LOW || high != SC2720_ID_HIGH)
		return -ENODEV;
	return 0;
}

static int ums9117_sc2720_codec_snapshot(struct ums9117_sc2720_codec *codec)
{
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(ums9117_sc2720_codec_registers); i++) {
		const struct ums9117_sc2720_codec_register_desc *reg =
			&ums9117_sc2720_codec_registers[i];

		ret = regmap_read(codec->regmap, reg->offset, &codec->saved[i]);
		if (ret)
			return ret;
	}
	/* Any playback may open the PA, for the speaker or the vibrate tone. */
	for (i = 0; i < ARRAY_SIZE(speaker_registers); i++) {
		ret = regmap_read(codec->regmap, speaker_registers[i].offset,
				  &codec->speaker_saved[i]);
		if (ret)
			return ret;
	}
	return 0;
}

static int
ums9117_sc2720_codec_validate_idle(const struct ums9117_sc2720_codec *codec)
{
	if (codec->saved[UMS9117_SC2720_CODEC_SOFT_RST0] & SC2720_AUD_RESETS)
		return -EBUSY;
	if (codec->saved[UMS9117_SC2720_CODEC_ANA_CDC2] &
	    SC2720_CDC2_OUTPUT_MASK)
		return -EBUSY;
	if (codec->saved[UMS9117_SC2720_CODEC_ANA_CDC3] &
	    SC2720_CDC3_OUTPUT_MIXERS)
		return -EBUSY;
	return 0;
}

static int
ums9117_sc2720_codec_close_headphones(struct ums9117_sc2720_codec *codec)
{
	int first_error = 0;
	int ret;

	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC4,
				 SC2720_HP_GAIN_MASK, SC2720_HP_GAIN_MUTE);
	first_error = first_error ?: ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
				 SC2720_DACL_TO_HPL, 0);
	first_error = first_error ?: ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
				 SC2720_DACR_TO_HPR, 0);
	first_error = first_error ?: ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HPL_DUMMY_LOOP_END, 0);
	first_error = first_error ?: ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HPR_DUMMY_LOOP_END, 0);
	first_error = first_error ?: ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2, SC2720_HPL_EN,
				 0);
	first_error = first_error ?: ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2, SC2720_HPR_EN,
				 0);
	first_error = first_error ?: ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HP_BUFFER_EN, 0);
	first_error = first_error ?: ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_DAC_EN_L_ANALOG, 0);
	first_error = first_error ?: ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_DAC_EN_R_ANALOG, 0);
	first_error = first_error ?: ret;
	return first_error;
}

static int close_pa(struct ums9117_sc2720_codec *codec)
{
	int first_error;
	int ret;

	codec->pa_ready = false;
	/* PA_G has no mute code: disconnect its input before removing power. */
	first_error = regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
					 SC2720_DACS_TO_PA, 0);
	usleep_range(10000, 11000);
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2, SC2720_DAS_EN,
				 0);
	first_error = first_error ?: ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2, SC2720_PA_EN,
				 0);
	return first_error ?: ret;
}

static int set_external_speaker(struct ums9117_sc2720_codec *codec, bool on)
{
	unsigned long flags;
	unsigned int edge;
	int off_ret;
	int ret;

	if (codec->speaker_on == on)
		return 0;
	if (!on) {
		ret = gpiod_set_value_cansleep(codec->speaker_enable, 0);
		if (!ret)
			codec->speaker_on = false;
		usleep_range(codec->speaker_off_delay_us,
			     codec->speaker_off_delay_us + 100);
		return ret;
	}

	codec->speaker_on = true;
	preempt_disable();
	local_irq_save(flags);
	for (edge = 0; edge < codec->speaker_enable_edges; edge++) {
		ret = gpiod_set_value(codec->speaker_enable, !(edge % 2));
		if (ret)
			goto restore_low;
		udelay(codec->speaker_enable_delays_us[edge]);
	}
	local_irq_restore(flags);
	preempt_enable();
	return 0;

restore_low:
	off_ret = gpiod_set_value(codec->speaker_enable, 0);
	if (!off_ret)
		codec->speaker_on = false;
	local_irq_restore(flags);
	preempt_enable();
	usleep_range(codec->speaker_off_delay_us,
		     codec->speaker_off_delay_us + 100);
	if (off_ret)
		dev_err(codec->dev, "cannot disable external speaker: %pe\n",
			ERR_PTR(off_ret));
	return ret;
}

static int close_outputs(struct ums9117_sc2720_codec *codec)
{
	int first_error = 0;
	int ret;

	if (codec->speaker_on) {
		first_error = set_external_speaker(codec, false);
		if (first_error)
			return first_error;
	}
	if (codec->pa_open) {
		ret = close_pa(codec);
		first_error = first_error ?: ret;
		if (!ret)
			codec->pa_open = false;
	}
	if (codec->hp_open) {
		ret = ums9117_sc2720_codec_close_headphones(codec);
		if (!ret)
			codec->hp_open = false;
		first_error = first_error ?: ret;
	}
	return first_error;
}

static int ums9117_sc2720_codec_restore(struct ums9117_sc2720_codec *codec)
{
	int first_error = 0;
	unsigned int i;
	int ret;

	codec->speaker_playback_active = false;

	if (!codec->dirty)
		return release_shared(codec);
	ret = close_outputs(codec);
	/* Either kind of external speaker must be off before its source changes. */
	if (ret && codec->speaker_on)
		return ret;
	first_error = ret;
	ret = ums9117_sc2720_codec_sts2_update(codec, SC2720_CALDC_START, 0);
	first_error = first_error ?: ret;
	ret = ums9117_sc2720_codec_sts2_update(codec, SC2720_DEPOP_CHARGE_START,
					       0);
	first_error = first_error ?: ret;

	if (codec->pa_used) {
		for (i = ARRAY_SIZE(speaker_registers); i-- > 0;) {
			ret = regmap_update_bits(codec->regmap,
						 speaker_registers[i].offset,
						 speaker_registers[i].mask,
						 codec->speaker_saved[i]);
			first_error = first_error ?: ret;
		}
	}
	for (i = ARRAY_SIZE(ums9117_sc2720_codec_registers); i-- > 0;) {
		const struct ums9117_sc2720_codec_register_desc *reg =
			&ums9117_sc2720_codec_registers[i];
		unsigned int mask = reg->mask &
				    ~shared_register_mask(reg->offset);

		if (!mask)
			continue;
		if (reg->offset == SC2720_ANA_STS2)
			ret = ums9117_sc2720_codec_sts2_restore(
				codec, codec->saved[i]);
		else
			ret = regmap_update_bits(codec->regmap, reg->offset,
						 mask, codec->saved[i]);
		first_error = first_error ?: ret;
	}
	if (first_error)
		return first_error;

	codec->enabled = false;
	codec->prepared = false;
	codec->dirty = false;
	codec->pa_used = false;
	return release_shared(codec);
}

static int ums9117_sc2720_codec_pulse(struct ums9117_sc2720_codec *codec,
				      u32 offset, u16 mask)
{
	int ret;

	ret = regmap_update_bits(codec->regmap, offset, mask, mask);
	if (ret)
		return ret;
	udelay(1);
	return regmap_update_bits(codec->regmap, offset, mask, 0);
}

static int ums9117_sc2720_codec_power_up(struct ums9117_sc2720_codec *codec)
{
	int ret;

	ret = regmap_update_bits(codec->regmap, SC2720_MODULE_EN0,
				 SC2720_AUD_MODULE_EN, SC2720_AUD_MODULE_EN);
	if (ret)
		return ret;
	if (!codec->capture_dirty) {
		ret = ums9117_sc2720_codec_pulse(codec, SC2720_SOFT_RST0,
						 SC2720_AUD_RESETS);
		if (ret)
			return ret;
	}
	ret = regmap_update_bits(codec->regmap, SC2720_ARM_CLK_EN0,
				 SC2720_AUD_IF_CLOCKS, SC2720_AUD_IF_CLOCKS);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_AUD_CFGA_CLK_EN,
				 SC2720_CLK_AUD_HID_EN, SC2720_CLK_AUD_HID_EN);
	if (ret)
		return ret;
	/* Configure the soft driver before its VB supply is enabled. */
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_DCL0,
				 SC2720_DRV_SOFT_EN, SC2720_DRV_SOFT_EN);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_DCL0, SC2720_DCL_EN,
				 SC2720_DCL_EN);
	if (ret)
		return ret;
	if (!codec->capture_dirty) {
		ret = regmap_update_bits(
			codec->regmap, SC2720_ANA_PMU0, SC2720_VBG_CONFIG_MASK,
			SC2720_VBG_SEL_1P50_V |
				FIELD_PREP(SC2720_VBG_TEMP_TUNE_MASK, 1));
		if (ret)
			return ret;
		ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU0,
					 SC2720_AUD_VB_SLEEP_PD, 0);
		if (ret)
			return ret;
	}
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU0,
				 SC2720_AUD_VB_EN, SC2720_AUD_VB_EN);
	if (ret)
		return ret;
	usleep_range(1000, 2000);
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CLK0,
				 SC2720_DIG_CLK_6P5M_EN | SC2720_ANA_CLK_EN,
				 SC2720_DIG_CLK_6P5M_EN | SC2720_ANA_CLK_EN);
	if (ret)
		return ret;
	if (!codec->capture_dirty) {
		ret = ums9117_sc2720_codec_pulse(codec, SC2720_ANA_CLK0,
						 SC2720_AD_CLK_RST);
		if (ret)
			return ret;
	}
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CLK0,
				 SC2720_DA_CLK_EN | SC2720_DRV_CLK_EN,
				 SC2720_DA_CLK_EN | SC2720_DRV_CLK_EN);
	if (ret)
		return ret;
	ret = ums9117_sc2720_codec_pulse(codec, SC2720_ANA_DCL0,
					 SC2720_DCL_RST);
	if (ret)
		return ret;
	ret = ums9117_sc2720_codec_pulse(codec, SC2720_ANA_DCL0,
					 SC2720_DPOP_AUTO_RST);
	if (ret)
		return ret;
	if (!codec->capture_dirty) {
		ret = regmap_update_bits(codec->regmap, SC2720_ANA_CLK1,
					 SC2720_AUD_CLK_PN_MASK,
					 SC2720_AUD_CLK_PN_VALUE);
		if (ret)
			return ret;
	}
	ret = regmap_update_bits(codec->regmap, SC2720_AUD_CFGA_CLK_EN,
				 SC2720_CODEC_CLOCKS, SC2720_CODEC_CLOCKS);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU0,
				 SC2720_AUD_BG_EN | SC2720_AUD_BIAS_EN,
				 SC2720_AUD_BG_EN | SC2720_AUD_BIAS_EN);
	if (ret)
		return ret;
	if (!codec->capture_dirty) {
		ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU0,
					 SC2720_AUD_VB_SLEEP_PD,
					 SC2720_AUD_VB_SLEEP_PD);
		if (ret)
			return ret;
	}
	usleep_range(5000, 6000);

	ret = regmap_update_bits(codec->regmap, SC2720_AUDIO_CTRL0,
				 SC2720_AUD_IF_TX_INVERT,
				 SC2720_AUD_IF_TX_INVERT);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_AUD_CFGA_ANA_ET2,
				 SC2720_DALR_MIX_MASK, 0);
	if (ret)
		return ret;
	if (!codec->capture_dirty) {
		ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC1,
					 SC2720_ADVCMI_INT_SEL_MASK, 0);
		if (ret)
			return ret;
	}
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC1,
				 SC2720_DALR_OFFSET_MASK, SC2720_DALR_OFFSET_2);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
				 SC2720_DALR_OFFSET_EN, SC2720_DALR_OFFSET_EN);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_AUD_CFGA_LP_MODULE_CTRL,
				 SC2720_DAC_ENABLE, SC2720_DAC_ENABLE);
	if (ret)
		return ret;
	return 0;
}

static int ums9117_sc2720_codec_apply_volume(struct ums9117_sc2720_codec *codec,
					     unsigned int left,
					     unsigned int right)
{
	u16 gain = (sc2720_hp_gain[left] << SC2720_HPL_GAIN_SHIFT) |
		   sc2720_hp_gain[right];

	return regmap_update_bits(codec->regmap, SC2720_ANA_CDC4,
				  SC2720_HP_GAIN_MASK, gain);
}

int ums9117_sc2720_codec_set_volume(struct ums9117_sc2720_codec *codec,
				    unsigned int left, unsigned int right)
{
	int ret;

	if (left == codec->volume_left && right == codec->volume_right)
		return 0;
	/* The vibrate tone keeps open headphones muted until it ends. */
	if (codec->enabled && codec->hp_open && !codec->vibration) {
		ret = ums9117_sc2720_codec_apply_volume(codec, left, right);
		if (ret)
			return ret;
	}
	codec->volume_left = left;
	codec->volume_right = right;
	return 1;
}

static int
ums9117_sc2720_codec_open_headphones(struct ums9117_sc2720_codec *codec)
{
	int ret;

	msleep(80);
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2, SC2720_HPL_EN,
				 SC2720_HPL_EN);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2, SC2720_HPR_EN,
				 SC2720_HPR_EN);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HP_BUFFER_EN, SC2720_HP_BUFFER_EN);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HPL_DUMMY_LOOP, SC2720_HPL_DUMMY_LOOP);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HPR_DUMMY_LOOP, SC2720_HPR_DUMMY_LOOP);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HPL_DUMMY_LOOP_END, 0);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HPR_DUMMY_LOOP_END, 0);
	if (ret)
		return ret;
	usleep_range(1000, 2000);
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HPL_DUMMY_LOOP, 0);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HPR_DUMMY_LOOP, 0);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HPL_DUMMY_LOOP_END,
				 SC2720_HPL_DUMMY_LOOP_END);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_HPR_DUMMY_LOOP_END,
				 SC2720_HPR_DUMMY_LOOP_END);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_DAC_EN_L_ANALOG,
				 SC2720_DAC_EN_L_ANALOG);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2,
				 SC2720_DAC_EN_R_ANALOG,
				 SC2720_DAC_EN_R_ANALOG);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
				 SC2720_DACL_TO_HPL, SC2720_DACL_TO_HPL);
	if (ret)
		return ret;
	return regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
				  SC2720_DACR_TO_HPR, SC2720_DACR_TO_HPR);
}

/* Opens DACS to the PA without changing the headphone routes. */
static int open_pa(struct ums9117_sc2720_codec *codec)
{
	u16 pa_word = codec->pa_word;
	unsigned int value;
	int ret;

	/* The direct HEADMIC-to-PA path bypasses SDAPA; keep it closed. */
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
				 SC2720_HEADMIC_TO_PA_DEBUG, 0);
	if (ret)
		return ret;
	/*
	 * DACS sums L + R, so PCM supplies halved samples whenever the PA is a
	 * playback output. FM samples are not halved.
	 */
	ret = regmap_update_bits(codec->regmap, SC2720_AUD_CFGA_ANA_ET2,
				 SC2720_DAS_MIX_MASK, 0);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC1,
				 SC2720_DAS_OFFSET_MASK, SC2720_DAS_OFFSET_2);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
				 SC2720_DAS_OFFSET_EN, SC2720_DAS_OFFSET_EN);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC4,
				 SC2720_PA_GAIN_MASK,
				 FIELD_PREP(SC2720_PA_GAIN_MASK,
					    FIELD_GET(UMS9117_SC2720_PA_LEVEL_MASK,
						      pa_word) *
						    SC2720_PA_GAIN_STEP));
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU3,
				 SC2720_PA_OVP_VOLTAGE_MASK,
				 SC2720_PA_OVP_5P8_V);
	if (ret)
		return ret;
	value = pa_word & SC2720_PA_PROFILE_CLASS_D_EN ? SC2720_PA_CLASS_D_EN :
							 0;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU5,
				 SC2720_PA_CLASS_D_EN, value);
	if (ret)
		return ret;
	value = pa_word & SC2720_PA_PROFILE_SPREAD_EN ? SC2720_PA_SPREAD_EN : 0;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU4,
				 SC2720_PA_SPREAD_EN, value);
	if (ret)
		return ret;
	if (pa_word & SC2720_PA_PROFILE_SPREAD_EN) {
		value = FIELD_PREP(SC2720_PA_EMI_MASK,
				   FIELD_GET(SC2720_PA_PROFILE_EMI_MASK,
					     pa_word));
		ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU4,
					 SC2720_PA_EMI_MASK, value);
		if (ret)
			return ret;
	}
	value = FIELD_PREP(SC2720_PA_FREQUENCY_MASK,
			   FIELD_GET(SC2720_PA_PROFILE_FREQUENCY_MASK,
				     pa_word));
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU5,
				 SC2720_PA_FREQUENCY_MASK, value);
	if (ret)
		return ret;
	msleep(20);
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2, SC2720_DAS_EN,
				 SC2720_DAS_EN);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC2, SC2720_PA_EN,
				 SC2720_PA_EN);
	if (ret)
		return ret;
	usleep_range(10000, 11000);
	return regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
				  SC2720_DACS_TO_PA, SC2720_DACS_TO_PA);
}

static bool pa_wanted(const struct ums9117_sc2720_codec *codec)
{
	return codec->vibration ||
	       ((codec->outputs & UMS9117_SC2720_OUTPUT_SPEAKER) &&
		!codec->speaker_muted);
}

/*
 * Brings enabled playback to the requested outputs, speaker mute and vibrate
 * tone. An unwanted PA closes first, then joining headphones open and the
 * headphone gain is applied. A wanted PA opens beside any open headphone
 * amplifiers, and departing headphones close last. Closing the headphones
 * beside an open PA leaves the speaker-only register state. Headphone-fed
 * speakers retain the headphone source and gate their external amplifier
 * separately; silent idle and capture never enable that amplifier.
 */
static int apply_outputs(struct ums9117_sc2720_codec *codec)
{
	bool headphone_source =
		codec->headphone_fed_speaker &&
		(codec->outputs & UMS9117_SC2720_OUTPUT_SPEAKER);
	bool headphones = headphone_source ||
			  (codec->outputs & UMS9117_SC2720_OUTPUT_HEADPHONES);
	bool speaker = codec->speaker_enable &&
		       (codec->outputs & UMS9117_SC2720_OUTPUT_SPEAKER) &&
		       !codec->speaker_muted &&
		       codec->speaker_playback_active;
	bool pa = !codec->headphone_fed_speaker && pa_wanted(codec) &&
		  (!codec->speaker_enable || codec->speaker_playback_active);
	int ret;

	if (codec->speaker_on &&
	    (!speaker || (!codec->headphone_fed_speaker && !codec->pa_ready))) {
		ret = set_external_speaker(codec, false);
		if (ret)
			return ret;
	}
	if (codec->pa_open &&
	    (!pa || (codec->speaker_enable && !codec->pa_ready))) {
		ret = close_pa(codec);
		if (ret)
			return ret;
		codec->pa_open = false;
	}
	if (!codec->hp_open && headphones) {
		codec->hp_open = true;
		ret = ums9117_sc2720_codec_open_headphones(codec);
		if (ret)
			return ret;
	}
	if (codec->hp_open) {
		if (codec->vibration)
			ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC4,
						 SC2720_HP_GAIN_MASK,
						 SC2720_HP_GAIN_MUTE);
		else
			ret = ums9117_sc2720_codec_apply_volume(
				codec, codec->volume_left, codec->volume_right);
		if (ret)
			return ret;
	}
	if (!codec->pa_open && pa) {
		codec->pa_open = true;
		codec->pa_used = true;
		ret = open_pa(codec);
		if (ret)
			return ret;
		codec->pa_ready = true;
	}
	if (!codec->speaker_on && speaker) {
		usleep_range(10000, 11000);
		ret = set_external_speaker(codec, true);
		if (ret)
			return ret;
	}
	if (codec->hp_open && !headphones) {
		ret = ums9117_sc2720_codec_close_headphones(codec);
		if (ret)
			return ret;
		codec->hp_open = false;
	}
	return 0;
}

int ums9117_sc2720_codec_set_playback_active(struct ums9117_sc2720_codec *codec,
					     bool active)
{
	int restore_ret;
	int ret;

	if (!codec->speaker_enable || codec->speaker_playback_active == active)
		return 0;
	codec->speaker_playback_active = active;
	if (!codec->enabled)
		return 0;
	ret = apply_outputs(codec);
	if (!ret)
		return 0;
	codec->speaker_playback_active = false;
	restore_ret = apply_outputs(codec);
	if (restore_ret)
		dev_err(codec->dev, "cannot close external speaker: %pe\n",
			ERR_PTR(restore_ret));
	return ret;
}

int ums9117_sc2720_codec_set_vibration(struct ums9117_sc2720_codec *codec,
				       bool vibration)
{
	int restore_ret;
	int ret;

	if (vibration && !(codec->allowed_outputs & UMS9117_SC2720_OUTPUT_SPEAKER))
		return -EOPNOTSUPP;
	if (codec->vibration == vibration)
		return 0;
	codec->vibration = vibration;
	if (!codec->enabled)
		return 0;
	ret = apply_outputs(codec);
	if (!ret)
		return 0;
	/* Leave the PA as the playback outputs alone need it. */
	codec->vibration = false;
	restore_ret = apply_outputs(codec);
	if (restore_ret)
		dev_err(codec->dev,
			"cannot restore outputs after vibration error: %pe\n",
			ERR_PTR(restore_ret));
	return ret;
}

int ums9117_sc2720_codec_set_speaker_mute(struct ums9117_sc2720_codec *codec,
					  bool mute)
{
	int restore_ret;
	int ret;

	if (codec->speaker_muted == mute)
		return 0;
	codec->speaker_muted = mute;
	/* The vibrate tone keeps the PA open; the mute applies afterwards. */
	if (codec->enabled) {
		ret = apply_outputs(codec);
		if (ret) {
			codec->speaker_muted = true;
			restore_ret = apply_outputs(codec);
			if (restore_ret)
				dev_err(codec->dev,
					"cannot close speaker after mute error: %pe\n",
					ERR_PTR(restore_ret));
			return ret;
		}
	}
	return 1;
}

static unsigned int
capture_register_mask(struct ums9117_sc2720_codec *codec,
		      const struct ums9117_sc2720_codec_register_desc *reg)
{
	if (codec->capture_source == UMS9117_SC2720_CAPTURE_INTERNAL)
		return reg->mask;

	switch (reg->offset) {
	case SC2720_ANA_PMU0:
		return (reg->mask & ~SC2720_MICBIAS_EN) |
		       SC2720_HEADMIC_BIAS_EN | SC2720_HEADMIC_FILTER_EN |
		       SC2720_VBG_CONFIG_MASK;
	case SC2720_ANA_PMU1:
	case SC2720_ANA_PMU2:
		return 0;
	case SC2720_ANA_CDC0:
		return reg->mask | SC2720_HEADMIC_DEPOP |
		       SC2720_HEADMIC_DEPOP_VCM;
	default:
		return reg->mask;
	}
}

static int restore_capture(struct ums9117_sc2720_codec *codec)
{
	unsigned int value;
	unsigned int i;
	int first_error;
	int ret;

	if (!codec->capture_dirty)
		return release_shared(codec);
	/* Stop the analog producer while the digital receiver still has clocks. */
	first_error = ums9117_sc2720_codec_stop_capture(codec);
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC0,
				 SC2720_CAPTURE_ANALOG, 0);
	first_error = first_error ?: ret;
	for (i = ARRAY_SIZE(capture_registers); i-- > 0;) {
		const struct ums9117_sc2720_codec_register_desc *reg =
			&capture_registers[i];
		unsigned int mask = capture_register_mask(codec, reg) &
				    ~shared_register_mask(reg->offset);

		if (!mask)
			continue;
		ret = regmap_update_bits(codec->regmap, reg->offset, mask,
					 codec->capture_saved[i]);
		if (!ret)
			ret = regmap_read(codec->regmap, reg->offset, &value);
		if (!ret && (value & mask) != (codec->capture_saved[i] & mask))
			ret = -EIO;
		first_error = first_error ?: ret;
	}
	if (first_error)
		return first_error;
	codec->capture_dirty = false;
	codec->capture_prepared = false;
	return release_shared(codec);
}

static int enable_capture_bias(struct ums9117_sc2720_codec *codec)
{
	unsigned int mask = SC2720_MICBIAS_POWER_DOWN |
			    SC2720_HEADMIC_FILTER_EN;
	int ret;

	if (codec->capture_source == UMS9117_SC2720_CAPTURE_HEADSET) {
		/* Keep the programmed headset bias voltage; enable its RC filter. */
		if (!codec->dirty)
			mask |= SC2720_VBG_CONFIG_MASK;
		ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU0, mask,
					 SC2720_VBG_SEL_1P50_V |
						 SC2720_VBG_TEMP_TUNE_REDUCE |
						 SC2720_HEADMIC_FILTER_EN);
		if (ret)
			return ret;
		return regmap_update_bits(codec->regmap, SC2720_ANA_PMU0,
					  SC2720_HEADMIC_BIAS_EN,
					  SC2720_HEADMIC_BIAS_EN);
	}
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU1,
				 SC2720_MICBIAS_VOLTAGE_MASK,
				 SC2720_MICBIAS_VOLTAGE_DEFAULT);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU0,
				 SC2720_MICBIAS_POWER_DOWN | SC2720_MICBIAS_EN,
				 SC2720_MICBIAS_EN);
	if (ret)
		return ret;
	return regmap_update_bits(codec->regmap, SC2720_ANA_PMU2,
				  SC2720_ADPGA_BIAS_CURRENT_MASK,
				  SC2720_ADPGA_BIAS_CURRENT_MASK);
}

static int depop_headset_mic(struct ums9117_sc2720_codec *codec)
{
	int ret;

	/* Settle HEADMIC at VCM before connecting it to the ADC PGA. */
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC0,
				 SC2720_HEADMIC_DEPOP_VCM,
				 SC2720_HEADMIC_DEPOP_VCM);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC0,
				 SC2720_HEADMIC_DEPOP, SC2720_HEADMIC_DEPOP);
	if (ret)
		return ret;
	msleep(20);
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC0,
				 SC2720_HEADMIC_DEPOP_VCM, 0);
	if (ret)
		return ret;
	return regmap_update_bits(codec->regmap, SC2720_ANA_CDC0,
				  SC2720_HEADMIC_DEPOP, 0);
}

static int power_up_capture(struct ums9117_sc2720_codec *codec)
{
	unsigned int input = SC2720_MIC1_TO_PGAL;
	unsigned int power_mask = SC2720_AUD_POWER;
	int ret;

	ret = regmap_update_bits(codec->regmap, SC2720_MODULE_EN0,
				 SC2720_AUD_MODULE_EN, SC2720_AUD_MODULE_EN);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ARM_CLK_EN0,
				 SC2720_AUD_IF_CLOCKS, SC2720_AUD_IF_CLOCKS);
	if (ret)
		return ret;
	if (codec->dirty)
		power_mask &= ~SC2720_AUD_VB_SLEEP_PD;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU0, power_mask,
				 SC2720_AUD_VB_EN | SC2720_AUD_BG_EN |
					 SC2720_AUD_BIAS_EN);
	if (ret)
		return ret;
	usleep_range(1000, 2000);
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CLK0,
				 SC2720_CAPTURE_CLOCKS, SC2720_CAPTURE_CLOCKS);
	if (ret)
		return ret;
	ret = ums9117_sc2720_codec_pulse(codec, SC2720_ANA_CLK0,
					 SC2720_AD_CLK_RST);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_AUD_CFGA_CLK_EN,
				 SC2720_CLK_AUD_6P5M_EN | SC2720_CLK_AUD_1K_EN |
					 SC2720_CLK_AUD_32K_EN,
				 SC2720_CLK_AUD_6P5M_EN | SC2720_CLK_AUD_1K_EN |
					 SC2720_CLK_AUD_32K_EN);
	if (ret)
		return ret;
	ret = enable_capture_bias(codec);
	if (ret)
		return ret;
	/* The generic handset and headset recording profiles use +36 dB. */
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC1,
				 SC2720_ADVCMI_INT_SEL_MASK |
					 SC2720_ADPGAL_GAIN_MASK,
				 FIELD_PREP(SC2720_ADPGAL_GAIN_MASK,
					    SC2720_ADPGAL_GAIN_DEFAULT));
	if (ret)
		return ret;
	if (codec->capture_source == UMS9117_SC2720_CAPTURE_HEADSET) {
		ret = depop_headset_mic(codec);
		if (ret)
			return ret;
		input = SC2720_HEADMIC_TO_PGAL;
	}
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
				 SC2720_ADC_INPUT_MIXERS, input);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC0,
				 SC2720_CAPTURE_ANALOG |
					 SC2720_ADPGAL_BYPASS_MASK,
				 SC2720_CAPTURE_ANALOG);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC0,
				 SC2720_ADCL_RESET, SC2720_ADCL_RESET);
	if (ret)
		return ret;
	usleep_range(1000, 2000);
	return regmap_update_bits(codec->regmap, SC2720_ANA_CDC0,
				  SC2720_ADCL_RESET, 0);
}

int ums9117_sc2720_codec_prepare_capture(
	struct ums9117_sc2720_codec *codec,
	enum ums9117_sc2720_capture_source source)
{
	unsigned int value;
	unsigned int i;
	int restore_ret;
	int ret;

	if (source != UMS9117_SC2720_CAPTURE_INTERNAL &&
	    source != UMS9117_SC2720_CAPTURE_HEADSET)
		return -EINVAL;
	if (codec->capture_prepared)
		return codec->capture_source == source ? 0 : -EBUSY;
	ret = ums9117_sc2720_codec_disable_capture(codec);
	if (ret)
		return ret;
	ret = ums9117_sc2720_codec_check_identity(codec);
	if (ret)
		return ret;
	ret = regmap_read(codec->regmap, SC2720_SOFT_RST0, &value);
	if (ret || (value & SC2720_AUD_RESETS))
		return ret ?: -EBUSY;
	if (!codec->dirty) {
		ret = regmap_read(codec->regmap, SC2720_ANA_CDC2, &value);
		if (ret || (value & SC2720_CDC2_OUTPUT_MASK))
			return ret ?: -EBUSY;
	}
	ret = regmap_read(codec->regmap, SC2720_AUD_CFGA_LP_MODULE_CTRL,
			  &value);
	if (ret || (value & (SC2720_ADC_EN_L | SC2720_ADC_EN_R)))
		return ret ?: -EBUSY;
	codec->capture_source = source;
	for (i = 0; i < ARRAY_SIZE(capture_registers); i++) {
		ret = regmap_read(codec->regmap, capture_registers[i].offset,
				  &codec->capture_saved[i]);
		if (ret)
			return ret;
	}
	ret = acquire_shared(codec);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(capture_registers); i++)
		claim_shared_fields(
			codec, capture_registers[i].offset,
			capture_register_mask(codec, &capture_registers[i]));
	codec->capture_dirty = true;
	ret = power_up_capture(codec);
	if (ret) {
		restore_ret = restore_capture(codec);
		if (restore_ret)
			dev_err(codec->dev,
				"cannot restore codec after capture prepare: %pe\n",
				ERR_PTR(restore_ret));
		return ret;
	}
	codec->capture_prepared = true;
	return 0;
}

int ums9117_sc2720_codec_enable_capture(struct ums9117_sc2720_codec *codec)
{
	if (!codec->capture_prepared)
		return -EINVAL;
	return regmap_update_bits(codec->regmap, SC2720_AUD_CFGA_LP_MODULE_CTRL,
				  SC2720_ADC_EN_L, SC2720_ADC_EN_L);
}

int ums9117_sc2720_codec_stop_capture(struct ums9117_sc2720_codec *codec)
{
	if (!codec->capture_dirty)
		return 0;
	return regmap_update_bits(codec->regmap, SC2720_AUD_CFGA_LP_MODULE_CTRL,
				  SC2720_ADC_EN_L, 0);
}

int ums9117_sc2720_codec_disable_capture(struct ums9117_sc2720_codec *codec)
{
	return restore_capture(codec);
}

int ums9117_sc2720_codec_set_outputs(struct ums9117_sc2720_codec *codec,
				     unsigned int outputs, u16 pa_word)
{
	int ret;

	if (outputs & ~UMS9117_SC2720_OUTPUT_MASK)
		return -EINVAL;
	if (outputs & ~codec->allowed_outputs)
		return -EOPNOTSUPP;
	if (codec->enabled && codec->pa_open && codec->pa_word != pa_word) {
		if (codec->speaker_on) {
			ret = set_external_speaker(codec, false);
			if (ret)
				return ret;
		}
		ret = close_pa(codec);
		if (ret)
			return ret;
		codec->pa_open = false;
	}
	codec->outputs = outputs;
	codec->pa_word = pa_word;
	if (!codec->enabled)
		return 0;
	return apply_outputs(codec);
}

int ums9117_sc2720_codec_prepare(struct ums9117_sc2720_codec *codec,
				 unsigned int outputs, u16 pa_word)
{
	unsigned int i;
	int restore_ret;
	int ret;

	if (outputs & ~UMS9117_SC2720_OUTPUT_MASK)
		return -EINVAL;
	if (outputs & ~codec->allowed_outputs)
		return -EOPNOTSUPP;
	if (codec->prepared)
		return ums9117_sc2720_codec_set_outputs(codec, outputs,
							pa_word);
	if (codec->dirty) {
		ret = ums9117_sc2720_codec_restore(codec);
		if (ret)
			return ret;
	}
	codec->outputs = outputs;
	codec->pa_word = pa_word;
	ret = ums9117_sc2720_codec_check_identity(codec);
	if (ret)
		return ret;
	ret = ums9117_sc2720_codec_snapshot(codec);
	if (ret)
		return ret;
	ret = ums9117_sc2720_codec_validate_idle(codec);
	if (ret)
		return ret;

	/* The analog audio clocks also require the shared 26 MHz output. */
	ret = acquire_shared(codec);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(ums9117_sc2720_codec_registers); i++)
		claim_shared_fields(codec,
				    ums9117_sc2720_codec_registers[i].offset,
				    ums9117_sc2720_codec_registers[i].mask);
	codec->dirty = true;
	ret = ums9117_sc2720_codec_power_up(codec);
	if (!ret)
		ret = ums9117_sc2720_calibrate_headphones(codec->dev,
							  codec->regmap);
	if (ret) {
		restore_ret = ums9117_sc2720_codec_restore(codec);
		if (restore_ret)
			dev_err(codec->dev,
				"cannot restore codec after prepare error: %pe\n",
				ERR_PTR(restore_ret));
		return ret;
	}
	codec->prepared = true;
	return 0;
}

int ums9117_sc2720_codec_enable(struct ums9117_sc2720_codec *codec)
{
	unsigned int power_mask = SC2720_AUD_BG_EN;
	int close_ret;
	int ret;

	if (codec->enabled)
		return 0;
	if (!codec->prepared)
		return -EINVAL;

	/* Reopen only the playback pieces; the calibrated base stays powered. */
	if (!codec->capture_dirty)
		power_mask |= SC2720_AUD_VB_SLEEP_PD;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_PMU0, power_mask,
				 power_mask);
	if (ret)
		goto failed;
	usleep_range(5000, 6000);
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CLK0,
				 SC2720_DA_CLK_EN | SC2720_DRV_CLK_EN,
				 SC2720_DA_CLK_EN | SC2720_DRV_CLK_EN);
	if (ret)
		goto failed;
	ret = regmap_update_bits(codec->regmap, SC2720_AUD_CFGA_LP_MODULE_CTRL,
				 SC2720_DAC_ENABLE, SC2720_DAC_ENABLE);
	if (ret)
		goto failed;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
				 SC2720_DALR_OFFSET_EN, SC2720_DALR_OFFSET_EN);
	if (ret)
		goto failed;
	ret = apply_outputs(codec);
	if (ret)
		goto failed;
	codec->enabled = true;
	return 0;

failed:
	close_ret = close_outputs(codec);
	if (close_ret)
		dev_err(codec->dev,
			"cannot close playback output after enable error: %pe\n",
			ERR_PTR(close_ret));
	return ret;
}

int ums9117_sc2720_codec_stop(struct ums9117_sc2720_codec *codec)
{
	int ret;

	codec->speaker_playback_active = false;

	if (!codec->prepared)
		return 0;

	ret = close_outputs(codec);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_AUD_CFGA_LP_MODULE_CTRL,
				 SC2720_DAC_ENABLE, 0);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CDC3,
				 SC2720_DALR_OFFSET_EN, 0);
	if (ret)
		return ret;
	ret = regmap_update_bits(codec->regmap, SC2720_ANA_CLK0,
				 SC2720_DA_CLK_EN | SC2720_DRV_CLK_EN, 0);
	if (ret)
		return ret;
	if (!codec->capture_dirty) {
		ret = regmap_update_bits(
			codec->regmap, SC2720_ANA_PMU0,
			SC2720_AUD_BG_EN | SC2720_AUD_VB_SLEEP_PD, 0);
		if (ret)
			return ret;
	}
	codec->enabled = false;
	return 0;
}

int ums9117_sc2720_codec_disable(struct ums9117_sc2720_codec *codec)
{
	return ums9117_sc2720_codec_restore(codec);
}

int ums9117_sc2720_codec_enable_jack_detect(struct ums9117_sc2720_codec *codec)
{
	unsigned int i;
	int ret;

	ret = ums9117_sc2720_codec_check_identity(codec);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(jack_detect_fields); i++) {
		ret = regmap_update_bits(codec->regmap,
					 jack_detect_fields[i].offset,
					 jack_detect_fields[i].mask,
					 jack_detect_fields[i].value);
		if (ret)
			return ret;
	}
	return 0;
}

static void ums9117_sc2720_codec_release(void *data)
{
	struct ums9117_sc2720_codec *codec = data;
	int first_error;
	int ret;

	first_error = ums9117_sc2720_codec_disable_capture(codec);
	ret = ums9117_sc2720_codec_disable(codec);
	first_error = first_error ?: ret;
	if (first_error)
		dev_err(codec->dev,
			"cannot restore codec during removal: %pe\n",
			ERR_PTR(first_error));
}

bool ums9117_sc2720_codec_has_speaker(const struct ums9117_sc2720_codec *codec)
{
	return !!(codec->allowed_outputs & UMS9117_SC2720_OUTPUT_SPEAKER);
}

static int get_external_speaker(struct ums9117_sc2720_codec *codec)
{
	const char *enable_property = "fplinux,speaker-enable-delays-us";
	struct device *dev = codec->dev;
	int count;
	int edge;
	int ret;

	count = device_property_count_u32(dev, enable_property);
	if (count < 0)
		return count;
	/* The sequence starts and ends high, with alternating levels. */
	if (count > UMS9117_SPEAKER_EDGE_COUNT_MAX || !(count % 2))
		return -EINVAL;
	ret = device_property_read_u32_array(
		dev, enable_property, codec->speaker_enable_delays_us, count);
	if (ret)
		return ret;
	for (edge = 0; edge < count; edge++) {
		if (!codec->speaker_enable_delays_us[edge] ||
		    codec->speaker_enable_delays_us[edge] >
			    UMS9117_SPEAKER_EDGE_DELAY_US_MAX)
			return -EINVAL;
	}
	ret = device_property_read_u32(dev, "fplinux,speaker-off-delay-us",
				       &codec->speaker_off_delay_us);
	if (ret)
		return ret;
	if (!codec->speaker_off_delay_us ||
	    codec->speaker_off_delay_us > UMS9117_SPEAKER_OFF_DELAY_US_MAX)
		return -EINVAL;

	codec->speaker_enable =
		devm_gpiod_get(dev, "speaker-enable", GPIOD_ASIS);
	if (IS_ERR(codec->speaker_enable))
		return PTR_ERR(codec->speaker_enable);
	if (gpiod_cansleep(codec->speaker_enable))
		return -EINVAL;
	ret = gpiod_direction_output(codec->speaker_enable, 0);
	if (ret)
		return ret;
	codec->speaker_enable_edges = count;
	usleep_range(codec->speaker_off_delay_us,
		     codec->speaker_off_delay_us + 100);
	return 0;
}

struct ums9117_sc2720_codec *ums9117_sc2720_codec_create(struct device *dev,
							 unsigned int outputs)
{
	struct ums9117_sc2720_codec *codec;
	int ret;

	if (!outputs || (outputs & ~UMS9117_SC2720_OUTPUT_MASK))
		return ERR_PTR(-EINVAL);
	codec = devm_kzalloc(dev, sizeof(*codec), GFP_KERNEL);
	if (!codec)
		return ERR_PTR(-ENOMEM);
	codec->dev = dev;
	codec->allowed_outputs = outputs;
	codec->headphone_fed_speaker = device_property_read_bool(
		dev, "fplinux,headphone-fed-speaker");
	if (codec->headphone_fed_speaker &&
	    outputs != UMS9117_SC2720_OUTPUT_MASK)
		return ERR_PTR(-EINVAL);
	if (codec->headphone_fed_speaker ||
	    device_property_present(dev, "speaker-enable-gpios") ||
	    device_property_present(dev, "fplinux,speaker-enable-delays-us") ||
	    device_property_present(dev, "fplinux,speaker-off-delay-us")) {
		if (!(outputs & UMS9117_SC2720_OUTPUT_SPEAKER))
			return ERR_PTR(-EINVAL);
		ret = get_external_speaker(codec);
		if (ret)
			return ERR_PTR(ret);
	}
	codec->regmap =
		syscon_regmap_lookup_by_phandle(dev->of_node, "sprd,pmic");
	if (IS_ERR(codec->regmap)) {
		/* The SPI PMIC publishes its regmap after probing, not via MMIO. */
		ret = PTR_ERR(codec->regmap);
		return ERR_PTR(ret == -EINVAL ? -EPROBE_DEFER : ret);
	}
	codec->xtal = devm_clk_get(dev, "xtal");
	if (IS_ERR(codec->xtal))
		return ERR_CAST(codec->xtal);
	codec->volume_left = SC2720_HP_VOLUME_DEFAULT;
	codec->volume_right = SC2720_HP_VOLUME_DEFAULT;
	codec->speaker_muted = true;
	ret = devm_add_action_or_reset(dev, ums9117_sc2720_codec_release,
				       codec);
	if (ret)
		return ERR_PTR(ret);
	return codec;
}
