// SPDX-License-Identifier: GPL-2.0-only
#include <linux/bitops.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/firmware.h>
#include <linux/kconfig.h>
#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/property.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "ums9117-audio-profile.h"

#define UMS9117_AUDIO_PROFILE_MAGIC_SIZE 8U
#define UMS9117_AUDIO_PROFILE_COMPATIBLE_SIZE 24U
/*
 * The header is followed by gains and processing for each available route,
 * in headphone, speaker, combined order, then the optional vibrate tone.
 */
#define UMS9117_AUDIO_PROFILE_HEADPHONE_BYTES \
	(sizeof(u8) + UMS9117_AUDIO_PROFILE_LEVEL_COUNT)
#define UMS9117_AUDIO_PROFILE_SPEAKER_BYTES \
	(sizeof(u16) + UMS9117_AUDIO_PROFILE_LEVEL_COUNT)
#define UMS9117_AUDIO_PROFILE_COMBINED_BYTES \
	(sizeof(u16) + sizeof(u8) + UMS9117_AUDIO_PROFILE_LEVEL_COUNT)
/*
 * The processing holds the headphone, speaker and combined routes in that
 * order. Each has S6, the ALC enable and its ALC words, then for each DAC rate
 * six EQ6 sections of scale, B0, B1, -A1, B2 and -A2, all little-endian.
 */
#define UMS9117_AUDIO_PROFILE_EQ_SECTION_BYTES (6 * sizeof(u16))
#define UMS9117_AUDIO_PROFILE_ROUTE_PROCESSING_BYTES                     \
	(sizeof(u16) + sizeof(u8) +                                      \
	 UMS9117_AUDIO_ALC_WORD_COUNT * sizeof(u16) +                    \
	 UMS9117_AUDIO_DAC_RATE_COUNT * UMS9117_AUDIO_EQ_SECTION_COUNT * \
		 UMS9117_AUDIO_PROFILE_EQ_SECTION_BYTES)
/* Oscillator pairs for each DAC rate, then level, fall, rise and hold. */
#define UMS9117_AUDIO_PROFILE_VIBRATE_TONE_BYTES \
	(2 * UMS9117_AUDIO_DAC_RATE_COUNT * sizeof(u32) + 5 * sizeof(u16))
/* Q30 rotation pairs are rounded to one part in 2^30 of unit norm. */
#define UMS9117_AUDIO_PROFILE_VIBRATE_NORM BIT_ULL(60)
#define UMS9117_AUDIO_PROFILE_VIBRATE_NORM_TOLERANCE BIT_ULL(40)
#define UMS9117_AUDIO_PROFILE_HEADPHONE_PGA_MIN 2U
#define UMS9117_AUDIO_PROFILE_HEADPHONE_PGA_MAX 7U
#define UMS9117_AUDIO_PROFILE_PA_WORD_MAX 0xffU
#define UMS9117_AUDIO_PROFILE_DAC_GAIN_MAX 127U

static const u8 ums9117_audio_profile_magic[UMS9117_AUDIO_PROFILE_MAGIC_SIZE] = {
	'F', 'P', 'A', 'U', 'D', 'I', 'O', '\0'
};

struct ums9117_audio_profile_data {
	u8 magic[UMS9117_AUDIO_PROFILE_MAGIC_SIZE];
	u8 compatible[UMS9117_AUDIO_PROFILE_COMPATIBLE_SIZE];
	u8 outputs;
};

static int parse_vibrate_tone(const u8 *data,
			      struct ums9117_audio_vibrate_tone *tone)
{
	const u8 *cos_data = data + UMS9117_AUDIO_DAC_RATE_COUNT * sizeof(u32);
	const u8 *envelope =
		cos_data + UMS9117_AUDIO_DAC_RATE_COUNT * sizeof(u32);
	unsigned int i;

	for (i = 0; i < UMS9117_AUDIO_DAC_RATE_COUNT; i++) {
		s64 sin = (s32)get_unaligned_le32(data + i * sizeof(u32));
		s64 cos = (s32)get_unaligned_le32(cos_data + i * sizeof(u32));
		s64 norm = sin * sin + cos * cos;

		/* Any other norm makes the recursive oscillator decay or grow. */
		if (abs(norm - (s64)UMS9117_AUDIO_PROFILE_VIBRATE_NORM) >
		    (s64)UMS9117_AUDIO_PROFILE_VIBRATE_NORM_TOLERANCE)
			return -EINVAL;
		tone->sin[i] = (u32)sin;
		tone->cos[i] = (u32)cos;
	}
	tone->level[0] = get_unaligned_le16(envelope);
	tone->level[1] = get_unaligned_le16(envelope + 2);
	tone->fall = get_unaligned_le16(envelope + 4);
	tone->rise = get_unaligned_le16(envelope + 6);
	tone->hold = get_unaligned_le16(envelope + 8);
	/* A zero level is silent and a zero hold never starts the tone. */
	if (!tone->level[0] || !tone->level[1] || !tone->hold)
		return -EINVAL;
	return 0;
}

/* Retain the fitted level order; each DAC gain is a seven-bit code. */
static int parse_dac_gains(const u8 *data, u8 *gains)
{
	unsigned int i;

	for (i = 0; i < UMS9117_AUDIO_PROFILE_LEVEL_COUNT; i++) {
		if (data[i] > UMS9117_AUDIO_PROFILE_DAC_GAIN_MAX)
			return -EINVAL;
		gains[i] = data[i];
	}
	return 0;
}

static bool headphone_pga_valid(u8 pga)
{
	return pga >= UMS9117_AUDIO_PROFILE_HEADPHONE_PGA_MIN &&
	       pga <= UMS9117_AUDIO_PROFILE_HEADPHONE_PGA_MAX;
}

static s16 read_s16(const u8 **data)
{
	s16 value = (s16)get_unaligned_le16(*data);

	*data += sizeof(u16);
	return value;
}

/*
 * An unstable section drives a full-scale DC or fs/2 square wave into the
 * speaker amplifier. With A0 as unity the quantized poles lie inside the unit
 * circle when |a2| < 1 and |a1| < 1 + a2.
 */
static int parse_dac_processing(const u8 *data,
				struct ums9117_audio_dac_processing *processing)
{
	struct sprd_vbc_eq6_section *section;
	unsigned int rate;
	unsigned int i;
	u8 alc_enabled;

	processing->output_scale = get_unaligned_le16(data);
	if (!processing->output_scale || processing->output_scale > S16_MAX)
		return -EINVAL;
	data += sizeof(u16);
	alc_enabled = *data++;
	if (alc_enabled > 1)
		return -EINVAL;
	processing->alc_enabled = alc_enabled;
	for (i = 0; i < UMS9117_AUDIO_ALC_WORD_COUNT; i++)
		processing->alc[i] = read_s16(&data);
	for (rate = 0; rate < UMS9117_AUDIO_DAC_RATE_COUNT; rate++) {
		for (i = 0; i < UMS9117_AUDIO_EQ_SECTION_COUNT; i++) {
			section = &processing->section[rate][i];
			sprd_vbc_eq6_read_section(&data, section);
			if (!sprd_vbc_eq6_section_valid(section))
				return -EINVAL;
		}
	}
	return 0;
}

int ums9117_audio_profile_parse(const char *machine_compatible, const u8 *bytes,
				size_t size, unsigned int outputs,
				bool speaker_vibration,
				struct ums9117_audio_profile *profile)
{
	u8 compatible[UMS9117_AUDIO_PROFILE_COMPATIBLE_SIZE] = {};
	const struct ums9117_audio_profile_data *data;
	const u8 *next;
	size_t compatible_length;
	size_t expected_size;
	u8 combined_pga;
	int ret;

	if (!outputs || (outputs & ~UMS9117_SC2720_OUTPUT_MASK) ||
	    (speaker_vibration && !(outputs & UMS9117_SC2720_OUTPUT_SPEAKER)))
		return -EINVAL;
	expected_size = sizeof(*data);
	if (outputs & UMS9117_SC2720_OUTPUT_HEADPHONES)
		expected_size += UMS9117_AUDIO_PROFILE_HEADPHONE_BYTES +
				 UMS9117_AUDIO_PROFILE_ROUTE_PROCESSING_BYTES;
	if (outputs & UMS9117_SC2720_OUTPUT_SPEAKER)
		expected_size += UMS9117_AUDIO_PROFILE_SPEAKER_BYTES +
				 UMS9117_AUDIO_PROFILE_ROUTE_PROCESSING_BYTES;
	if (outputs == UMS9117_SC2720_OUTPUT_MASK)
		expected_size += UMS9117_AUDIO_PROFILE_COMBINED_BYTES +
				 UMS9117_AUDIO_PROFILE_ROUTE_PROCESSING_BYTES;
	if (speaker_vibration)
		expected_size += UMS9117_AUDIO_PROFILE_VIBRATE_TONE_BYTES;
	if (size != expected_size)
		return -EINVAL;
	data = (const struct ums9117_audio_profile_data *)bytes;
	if (memcmp(data->magic, ums9117_audio_profile_magic,
		   UMS9117_AUDIO_PROFILE_MAGIC_SIZE) || data->outputs != outputs)
		return -EINVAL;
	compatible_length = strlen(machine_compatible);
	if (compatible_length >= sizeof(compatible))
		return -EINVAL;
	memcpy(compatible, machine_compatible, compatible_length);
	if (memcmp(data->compatible, compatible, sizeof(compatible)))
		return -EINVAL;
	next = bytes + sizeof(*data);
	if (outputs & UMS9117_SC2720_OUTPUT_HEADPHONES) {
		if (!headphone_pga_valid(*next))
			return -EINVAL;
		profile->codec_volume = *next++ - 1U;
		ret = parse_dac_gains(next, profile->dac_gain);
		if (ret)
			return ret;
		next += UMS9117_AUDIO_PROFILE_LEVEL_COUNT;
	}
	if (outputs & UMS9117_SC2720_OUTPUT_SPEAKER) {
		profile->speaker_pa_word = get_unaligned_le16(next);
		if (profile->speaker_pa_word > UMS9117_AUDIO_PROFILE_PA_WORD_MAX)
			return -EINVAL;
		next += sizeof(u16);
		ret = parse_dac_gains(next, profile->speaker_dac_gain);
		if (ret)
			return ret;
		next += UMS9117_AUDIO_PROFILE_LEVEL_COUNT;
	}
	if (outputs == UMS9117_SC2720_OUTPUT_MASK) {
		profile->combined_pa_word = get_unaligned_le16(next);
		if (profile->combined_pa_word > UMS9117_AUDIO_PROFILE_PA_WORD_MAX)
			return -EINVAL;
		next += sizeof(u16);
		combined_pga = *next++;
		if (!headphone_pga_valid(combined_pga))
			return -EINVAL;
		profile->combined_codec_volume = combined_pga - 1U;
		ret = parse_dac_gains(next, profile->combined_dac_gain);
		if (ret)
			return ret;
		next += UMS9117_AUDIO_PROFILE_LEVEL_COUNT;
	}
	if (outputs & UMS9117_SC2720_OUTPUT_HEADPHONES) {
		ret = parse_dac_processing(next, &profile->headphone_processing);
		if (ret)
			return ret;
		next += UMS9117_AUDIO_PROFILE_ROUTE_PROCESSING_BYTES;
	}
	if (outputs & UMS9117_SC2720_OUTPUT_SPEAKER) {
		ret = parse_dac_processing(next, &profile->speaker_processing);
		if (ret)
			return ret;
		next += UMS9117_AUDIO_PROFILE_ROUTE_PROCESSING_BYTES;
	}
	if (outputs == UMS9117_SC2720_OUTPUT_MASK) {
		ret = parse_dac_processing(next, &profile->combined_processing);
		if (ret)
			return ret;
		next += UMS9117_AUDIO_PROFILE_ROUTE_PROCESSING_BYTES;
	}
	if (speaker_vibration)
		return parse_vibrate_tone(next, &profile->vibrate_tone);
	return 0;
}

int ums9117_audio_profile_load(struct device *dev, unsigned int outputs,
			       bool speaker_vibration,
			       struct ums9117_audio_profile *profile)
{
	const struct firmware *firmware;
	const char *machine_compatible;
	const char *firmware_name;
	int ret;

	ret = device_property_read_string(dev, "firmware-name", &firmware_name);
	if (ret)
		return dev_err_probe(dev, ret, "invalid audio firmware name\n");
	ret = request_firmware(&firmware, firmware_name, dev);
	if (ret)
		return dev_err_probe(dev, ret, "cannot load audio profile\n");

	ret = of_property_read_string_index(of_root, "compatible", 0,
					    &machine_compatible);
	if (ret) {
		release_firmware(firmware);
		return dev_err_probe(dev, ret,
				     "cannot read machine compatible\n");
	}
	ret = ums9117_audio_profile_parse(machine_compatible, firmware->data,
					  firmware->size, outputs,
					  speaker_vibration, profile);
	release_firmware(firmware);
	if (ret)
		return dev_err_probe(dev, ret, "invalid audio profile\n");
	return 0;
}
