// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <linux/errno.h>
#include <linux/firmware.h>
#include <linux/of.h>
#include <linux/property.h>

#include "ums9117-audio-profile.h"

#define CHECK(condition)                                                   \
	do {                                                               \
		if (!(condition)) {                                        \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, \
				#condition);                               \
			exit(1);                                           \
		}                                                          \
	} while (0)

/* Literal packed-format examples; offsets are independent of native structs. */
static const u8 headphone_gains[9] = { 127, 120, 100, 80, 60, 40, 20, 10, 0 };
static const u8 speaker_gains[9] = { 90, 80, 70, 60, 50, 40, 30, 20, 10 };
static const u8 combined_gains[9] = { 100, 95, 90, 85, 80, 75, 70, 65, 60 };
static const s16 alc_words[11] = { -32768, -2, 0, 1, 32767, 5, 6, 7, 8, 9, 10 };

static void make_processing_bytes(u8 bytes[241], bool alc_enabled)
{
	static const u8 processing_header[25] = {
		0x00, 0x10, 0x00, 0x00, 0x80, 0xfe, 0xff, 0x00, 0x00,
		0x01, 0x00, 0xff, 0x7f, 0x05, 0x00, 0x06, 0x00, 0x07,
		0x00, 0x08, 0x00, 0x09, 0x00, 0x0a, 0x00,
	};
	static const u8 unity_section[12] = {
		0x00, 0x10, 0x00, 0x40, 0, 0, 0, 0, 0, 0, 0, 0,
	};
	size_t section;

	memcpy(bytes, processing_header, 25);
	bytes[2] = alc_enabled;
	for (section = 0; section < 18; section++)
		memcpy(bytes + 25 + section * 12, unity_section, 12);
}

static void make_headphone_profile_bytes(u8 bytes[284])
{
	memset(bytes, 0, 284);
	memcpy(bytes, "FPAUDIO", 8);
	memcpy(bytes + 8, "fplinux,test-phone", 18);
	bytes[32] = 1;
	bytes[33] = 2;
	memcpy(bytes + 34, headphone_gains, 9);
	make_processing_bytes(bytes + 43, false);
}

static void make_profile_bytes(u8 bytes[823])
{
	static const u8 tone[34] = {
		0,    0,    0,	  0,	0,    0,    0,	  0,	0,
		0,    0,    0,	  0,	0,    0,    0x40, 0,	0,
		0,    0x40, 0,	  0,	0,    0x40, 0x34, 0x12, 0x78,
		0x56, 0xbc, 0x9a, 0xf0, 0xde, 0x23, 0x01,
	};
	static const size_t routes[3] = { 66, 307, 548 };
	size_t route;

	memset(bytes, 0, 823);
	memcpy(bytes, "FPAUDIO", 8);
	memcpy(bytes + 8, "fplinux,test-phone", 18);
	bytes[32] = 3;
	bytes[33] = 2;
	memcpy(bytes + 34, headphone_gains, 9);
	bytes[43] = 255;
	memcpy(bytes + 45, speaker_gains, 9);
	bytes[54] = 17;
	bytes[56] = 7;
	memcpy(bytes + 57, combined_gains, 9);
	for (route = 0; route < 3; route++)
		make_processing_bytes(bytes + routes[route], route != 0);
	memcpy(bytes + 789, tone, 34);
}

static void
check_processing(const struct ums9117_audio_dac_processing *processing,
		 bool alc_enabled)
{
	size_t rate;
	size_t section;
	size_t word;

	CHECK(processing->output_scale == 4096);
	CHECK(processing->alc_enabled == alc_enabled);
	for (word = 0; word < 11; word++)
		CHECK(processing->alc[word] == alc_words[word]);
	for (rate = 0; rate < 3; rate++) {
		for (section = 0; section < 6; section++) {
			const struct sprd_vbc_eq6_section *eq =
				&processing->section[rate][section];

			CHECK(eq->scale == 4096);
			CHECK(eq->b0 == 16384);
			CHECK(eq->b1 == 0);
			CHECK(eq->minus_a1 == 0);
			CHECK(eq->b2 == 0);
			CHECK(eq->minus_a2 == 0);
		}
	}
}

static void check_decoded_profile(const struct ums9117_audio_profile *profile)
{
	CHECK(profile->codec_volume == 1);
	CHECK(profile->combined_codec_volume == 6);
	CHECK(profile->speaker_pa_word == 255);
	CHECK(profile->combined_pa_word == 17);
	CHECK(!memcmp(profile->dac_gain, headphone_gains, 9));
	CHECK(!memcmp(profile->speaker_dac_gain, speaker_gains, 9));
	CHECK(!memcmp(profile->combined_dac_gain, combined_gains, 9));
	check_processing(&profile->headphone_processing, false);
	check_processing(&profile->speaker_processing, true);
	check_processing(&profile->combined_processing, true);
}

static void check_decoded_tone(const struct ums9117_audio_vibrate_tone *tone)
{
	size_t rate;

	for (rate = 0; rate < 3; rate++) {
		CHECK(tone->sin[rate] == 0);
		CHECK(tone->cos[rate] == 1073741824);
	}
	CHECK(tone->level[0] == 0x1234);
	CHECK(tone->level[1] == 0x5678);
	CHECK(tone->fall == 0x9abc);
	CHECK(tone->rise == 0xdef0);
	CHECK(tone->hold == 0x0123);
}

static int parse(const u8 *bytes, size_t size, bool vibration,
		 struct ums9117_audio_profile *profile)
{
	return ums9117_audio_profile_parse("fplinux,test-phone", bytes, size,
					   3, vibration, profile);
}

static void test_headphone_only_profile(void)
{
	static const size_t invalid_sizes[] = { 0, 43, 283, 285, 789, 823 };
	static const u8 no_gains[9] = {};
	struct ums9117_audio_profile profile = {};
	u8 bytes[823] = {};
	size_t i;

	make_headphone_profile_bytes(bytes);
	CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes, 284,
					  1, false, &profile) == 0);
	CHECK(profile.codec_volume == 1);
	CHECK(!memcmp(profile.dac_gain, headphone_gains, 9));
	check_processing(&profile.headphone_processing, false);
	CHECK(!memcmp(profile.speaker_dac_gain, no_gains, 9));
	CHECK(!memcmp(profile.combined_dac_gain, no_gains, 9));
	CHECK(!profile.speaker_processing.output_scale);
	CHECK(!profile.combined_processing.output_scale);
	CHECK(!profile.speaker_pa_word);
	CHECK(!profile.combined_pa_word);
	for (i = 0; i < sizeof(invalid_sizes) / sizeof(invalid_sizes[0]); i++)
		CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes,
						  invalid_sizes[i], 1, false,
						  &profile) == -22);
	CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes, 284,
					  3, false, &profile) == -22);
	CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes, 284,
					  1, true, &profile) == -22);
	CHECK(ums9117_audio_profile_parse("fplinux,other-phone", bytes, 284,
					  1, false, &profile) == -22);
	memcpy(bytes, "FPAUDHP", 8);
	CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes, 284,
					  1, false, &profile) == -22);
	make_headphone_profile_bytes(bytes);
	bytes[45] = 2;
	CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes, 284,
					  1, false, &profile) == -22);
	make_profile_bytes(bytes);
	CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes, 789,
					  1, false, &profile) == -22);
}

static void test_speaker_only_profile_and_masks(void)
{
	struct ums9117_audio_profile profile = {};
	u8 bytes[285] = {};
	unsigned int mask;

	memcpy(bytes, "FPAUDIO", 8);
	memcpy(bytes + 8, "fplinux,test-phone", 18);
	bytes[32] = 2;
	bytes[33] = 0x27;
	memcpy(bytes + 35, speaker_gains, 9);
	make_processing_bytes(bytes + 44, true);
	CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes, 285, 2,
					  false, &profile) == 0);
	CHECK(profile.speaker_pa_word == 0x27);
	CHECK(!memcmp(profile.speaker_dac_gain, speaker_gains, 9));
	check_processing(&profile.speaker_processing, true);
	CHECK(!profile.headphone_processing.output_scale);
	CHECK(!profile.combined_processing.output_scale);
	for (mask = 0; mask <= 7; mask++) {
		if (mask == 2)
			continue;
		CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes,
						  285, mask, false,
						  &profile) == -EINVAL);
	}
	bytes[32] = 3;
	CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes, 285, 2,
					  false, &profile) == -EINVAL);
	bytes[32] = 0x82;
	CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes, 285, 2,
					  false, &profile) == -EINVAL);
	CHECK(ums9117_audio_profile_parse("fplinux,test-phone", bytes, 284, 2,
					  false, &profile) == -EINVAL);
}

static void test_decoded_values(void)
{
	struct ums9117_audio_profile profile = {};
	struct ums9117_audio_vibrate_tone untouched = {};
	u8 bytes[823];
	size_t group;
	size_t level;

	make_profile_bytes(bytes);
	CHECK(parse(bytes, 789, false, &profile) == 0);
	check_decoded_profile(&profile);
	CHECK(!memcmp(&profile.vibrate_tone, &untouched, sizeof(untouched)));
	memset(&profile, 0, sizeof(profile));
	CHECK(parse(bytes, 823, true, &profile) == 0);
	check_decoded_profile(&profile);
	check_decoded_tone(&profile.vibrate_tone);

	/* Both legal PGA extremes translate to codec levels, including combined. */
	bytes[33] = 7;
	bytes[56] = 2;
	bytes[43] = 0;
	bytes[54] = 255;
	for (group = 0; group < 2; group++) {
		memset(bytes + 34, group ? 127 : 0, 9);
		memset(bytes + 45, group ? 127 : 0, 9);
		memset(bytes + 57, group ? 127 : 0, 9);
		CHECK(parse(bytes, 789, false, &profile) == 0);
		CHECK(profile.codec_volume == 6);
		CHECK(profile.combined_codec_volume == 1);
		CHECK(profile.speaker_pa_word == 0);
		CHECK(profile.combined_pa_word == 255);
		for (level = 0; level < 9; level++) {
			CHECK(profile.dac_gain[level] == (group ? 127 : 0));
			CHECK(profile.speaker_dac_gain[level] ==
			      (group ? 127 : 0));
			CHECK(profile.combined_dac_gain[level] ==
			      (group ? 127 : 0));
		}
	}
}

static void test_headphone_fed_speaker_profile(void)
{
	struct ums9117_audio_profile profile = {};
	u8 bytes[823];

	make_profile_bytes(bytes);
	memset(bytes + 8, 0, 24);
	memcpy(bytes + 8, "bq,2830l", 8);
	bytes[33] = 7;
	bytes[43] = 0;
	bytes[54] = 0;
	CHECK(ums9117_audio_profile_parse("bq,2830l", bytes, 789, 3, false,
					  &profile) == 0);
	CHECK(profile.codec_volume == 6);
	CHECK(profile.combined_codec_volume == 6);
	CHECK(profile.speaker_pa_word == 0);
	CHECK(profile.combined_pa_word == 0);
	CHECK(!memcmp(profile.dac_gain, headphone_gains, 9));
	CHECK(!memcmp(profile.speaker_dac_gain, speaker_gains, 9));
	CHECK(!memcmp(profile.combined_dac_gain, combined_gains, 9));
	check_processing(&profile.headphone_processing, false);
	check_processing(&profile.speaker_processing, true);
	check_processing(&profile.combined_processing, true);
}

static void test_nonmonotonic_gains_preserve_level_order(void)
{
	static const u8 packed_gains[9] = { 0x6e, 0x61, 0x52, 0x45, 0x37,
					    0x2c, 0x1a, 0x25, 0x12 };
	static const u8 expected_gains[9] = { 110, 97, 82, 69, 55,
					      44,  26, 37, 18 };
	static const size_t offsets[3] = { 34, 45, 57 };
	struct ums9117_audio_profile profile = {};
	u8 bytes[823];
	size_t route;

	for (route = 0; route < 3; route++) {
		make_profile_bytes(bytes);
		memcpy(bytes + offsets[route], packed_gains, 9);
		CHECK(parse(bytes, 789, false, &profile) == 0);
		CHECK(!memcmp(profile.dac_gain,
			      route == 0 ? expected_gains : headphone_gains,
			      9));
		CHECK(!memcmp(profile.speaker_dac_gain,
			      route == 1 ? expected_gains : speaker_gains, 9));
		CHECK(!memcmp(profile.combined_dac_gain,
			      route == 2 ? expected_gains : combined_gains, 9));
	}
}

struct invalid_field {
	size_t offset;
	u8 low;
	u8 high;
	bool word;
};

static void check_invalid_fields(const struct invalid_field *fields,
				 size_t count)
{
	struct ums9117_audio_profile profile;
	u8 bytes[823];
	size_t i;

	for (i = 0; i < count; i++) {
		make_profile_bytes(bytes);
		bytes[fields[i].offset] = fields[i].low;
		if (fields[i].word)
			bytes[fields[i].offset + 1] = fields[i].high;
		memset(&profile, 0, sizeof(profile));
		CHECK(parse(bytes, 789, false, &profile) == -22);
	}
}

static void test_identity_and_length(void)
{
	static const struct invalid_field identity[] = {
		{ 0, 'X', 0, false }, { 7, '1', 0, false },
		{ 8, 'X', 0, false }, { 26, 1, 0, false },
		{ 31, 1, 0, false },
	};
	static const size_t no_tone_sizes[] = { 0, 43, 788, 790, 823 };
	static const size_t tone_sizes[] = { 789, 822, 824 };
	struct ums9117_audio_profile profile = {};
	u8 bytes[824];
	size_t i;

	check_invalid_fields(identity, sizeof(identity) / sizeof(identity[0]));
	make_profile_bytes(bytes);
	bytes[823] = 0;
	for (i = 0; i < sizeof(no_tone_sizes) / sizeof(no_tone_sizes[0]); i++)
		CHECK(parse(bytes, no_tone_sizes[i], false, &profile) == -22);
	for (i = 0; i < sizeof(tone_sizes) / sizeof(tone_sizes[0]); i++)
		CHECK(parse(bytes, tone_sizes[i], true, &profile) == -22);
	CHECK(ums9117_audio_profile_parse("fplinux,other-phone", bytes, 789,
					  3, false, &profile) == -22);
	CHECK(ums9117_audio_profile_parse("123456789012345678901234", bytes,
					  789, 3, false, &profile) == -22);
}

static void test_gain_and_processing_safety(void)
{
	static const struct invalid_field gain_fields[] = {
		{ 33, 1, 0, false },   { 33, 8, 0, false },
		{ 56, 1, 0, false },   { 56, 8, 0, false },
		{ 34, 128, 0, false }, { 45, 128, 0, false },
		{ 57, 128, 0, false }, { 42, 255, 0, false },
		{ 53, 255, 0, false }, { 65, 255, 0, false },
		{ 43, 0, 4, true },    { 54, 0, 4, true },
	};
	static const struct invalid_field processing_fields[] = {
		{ 66, 0, 0, true },    { 307, 0, 128, true },
		{ 550, 2, 0, false },  { 91, 0, 0, true },
		{ 332, 0, 128, true }, { 583, 0, 64, true },
		{ 583, 0, 192, true }, { 97, 0, 64, true },
		{ 338, 0, 192, true },
	};
	struct ums9117_audio_profile profile = {};
	u8 bytes[823];
	const struct sprd_vbc_eq6_section *last;

	check_invalid_fields(gain_fields,
			     sizeof(gain_fields) / sizeof(gain_fields[0]));
	check_invalid_fields(processing_fields,
			     sizeof(processing_fields) /
				     sizeof(processing_fields[0]));
	/* Signed coefficients at the final section retain their wire values. */
	make_profile_bytes(bytes);
	bytes[781] = 0x85;
	bytes[782] = 0xff;
	bytes[783] = 0x00;
	bytes[784] = 0x20;
	bytes[785] = 0xc8;
	bytes[786] = 0x01;
	bytes[787] = 0x00;
	bytes[788] = 0xf0;
	CHECK(parse(bytes, 789, false, &profile) == 0);
	last = &profile.combined_processing.section[2][5];
	CHECK(last->b1 == -123);
	CHECK(last->minus_a1 == 8192);
	CHECK(last->b2 == 456);
	CHECK(last->minus_a2 == -4096);
}

static void test_packed_pa_levels(void)
{
	struct ums9117_audio_profile profile = {};
	u8 bytes[823];
	unsigned int level;

	for (level = 0; level <= 3; level++) {
		make_profile_bytes(bytes);
		bytes[43] = 0x0a;
		bytes[44] = level;
		bytes[54] = 0x1a;
		bytes[55] = level;
		CHECK(parse(bytes, 789, false, &profile) == 0);
		CHECK(profile.speaker_pa_word == (level << 8 | 0x0a));
		CHECK(profile.combined_pa_word == (level << 8 | 0x1a));
	}
}

static void test_tone_capability(void)
{
	static const size_t silent_words[] = { 813, 815, 821 };
	struct ums9117_audio_profile profile;
	u8 bytes[823];
	size_t i;
	int expected = -22;

	for (i = 0; i < 3; i++) {
		make_profile_bytes(bytes);
		/* Removing each rate's cosine destroys its unit-norm pair. */
		memset(bytes + 801 + i * 4, 0, 4);
		memset(&profile, 0, sizeof(profile));
		CHECK(parse(bytes, 823, true, &profile) == expected);
		CHECK(parse(bytes, 789, false, &profile) == 0);
	}
	for (i = 0; i < 3; i++) {
		make_profile_bytes(bytes);
		memset(bytes + silent_words[i], 0, 2);
		memset(&profile, 0, sizeof(profile));
		CHECK(parse(bytes, 823, true, &profile) == expected);
	}
}

/* Controlled kernel services; firmware storage expires at release. */
struct device {
	bool property_present;
	int property_error;
	int request_error;
	int compatible_error;
	u8 bytes[823];
	struct firmware firmware;
	unsigned int acquired;
	unsigned int released;
	unsigned int requests;
	const char *error_message;
	bool firmware_live;
};

struct device_node {
	int unused;
};

static struct device_node root;
struct device_node *of_root = &root;
static struct device *active_device;

int device_property_read_string(struct device *dev, const char *name,
				const char **value)
{
	CHECK(!strcmp(name, "firmware-name"));
	if (!dev->property_present)
		return -EINVAL;
	if (dev->property_error)
		return dev->property_error;
	*value = "test-audio.bin";
	return 0;
}

int request_firmware(const struct firmware **firmware, const char *name,
		     struct device *dev)
{
	CHECK(!strcmp(name, "test-audio.bin"));
	CHECK(!dev->firmware_live);
	dev->requests++;
	if (dev->request_error)
		return dev->request_error;
	dev->firmware_live = true;
	dev->acquired++;
	*firmware = &dev->firmware;
	return 0;
}

void release_firmware(const struct firmware *firmware)
{
	CHECK(firmware == &active_device->firmware);
	CHECK(active_device->firmware_live);
	active_device->firmware_live = false;
	active_device->released++;
	memset(active_device->bytes, 0xa5, sizeof(active_device->bytes));
}

int of_property_read_string_index(const struct device_node *node,
				  const char *name, int index,
				  const char **value)
{
	CHECK(node == of_root);
	CHECK(!strcmp(name, "compatible"));
	CHECK(index == 0);
	if (active_device->compatible_error)
		return active_device->compatible_error;
	*value = "fplinux,test-phone";
	return 0;
}

int dev_err_probe(struct device *dev, int error, const char *format, ...)
{
	CHECK(dev == active_device);
	CHECK(format != NULL);
	dev->error_message = format;
	return error;
}

static void prepare_device(struct device *dev)
{
	memset(dev, 0, sizeof(*dev));
	dev->property_present = true;
	make_profile_bytes(dev->bytes);
	dev->firmware.data = dev->bytes;
	dev->firmware.size = 789;
	active_device = dev;
}

static void check_firmware_balance(const struct device *dev)
{
	CHECK(dev->released == dev->acquired);
	CHECK(!dev->firmware_live);
}

static void test_loader_missing_profile_and_errors(void)
{
	struct ums9117_audio_profile original;
	struct ums9117_audio_profile profile;
	struct device dev;
	size_t scenario;

	memset(&original, 0x5a, sizeof(original));
	for (scenario = 0; scenario < 2; scenario++) {
		prepare_device(&dev);
		if (!scenario)
			dev.property_present = false;
		else
			dev.request_error = -ENOENT;
		memcpy(&profile, &original, sizeof(profile));
		CHECK(ums9117_audio_profile_load(&dev, 3, false,
						 &profile) ==
		      (scenario ? -ENOENT : -EINVAL));
		CHECK(!memcmp(&profile, &original, sizeof(profile)));
		CHECK(dev.requests == scenario);
		CHECK(!strcmp(dev.error_message,
			      scenario ? "cannot load audio profile\n" :
					 "invalid audio firmware name\n"));
		check_firmware_balance(&dev);
	}
	prepare_device(&dev);
	dev.property_error = -EINVAL;
	CHECK(ums9117_audio_profile_load(&dev, 3, false, &profile) == -22);
	CHECK(!strcmp(dev.error_message, "invalid audio firmware name\n"));
	check_firmware_balance(&dev);
	prepare_device(&dev);
	dev.request_error = -EAGAIN;
	CHECK(ums9117_audio_profile_load(&dev, 3, false, &profile) == -11);
	CHECK(!strcmp(dev.error_message, "cannot load audio profile\n"));
	check_firmware_balance(&dev);
	prepare_device(&dev);
	dev.compatible_error = -ENODATA;
	CHECK(ums9117_audio_profile_load(&dev, 3, false, &profile) == -61);
	CHECK(!strcmp(dev.error_message, "cannot read machine compatible\n"));
	check_firmware_balance(&dev);
	prepare_device(&dev);
	dev.bytes[0] = 'X';
	CHECK(ums9117_audio_profile_load(&dev, 3, false, &profile) == -22);
	CHECK(!strcmp(dev.error_message, "invalid audio profile\n"));
	check_firmware_balance(&dev);
}

static void test_loader_copies_decoded_values(void)
{
	struct ums9117_audio_profile profile;
	struct device dev;

	prepare_device(&dev);
	memset(&profile, 0, sizeof(profile));
	CHECK(ums9117_audio_profile_load(&dev, 3, false, &profile) == 0);
	check_firmware_balance(&dev);
	CHECK(dev.released > 0);
	check_decoded_profile(&profile);
	prepare_device(&dev);
	dev.firmware.size = 823;
	memset(&profile, 0, sizeof(profile));
	CHECK(ums9117_audio_profile_load(&dev, 3, true, &profile) == 0);
	check_firmware_balance(&dev);
	CHECK(dev.released > 0);
	check_decoded_profile(&profile);
	check_decoded_tone(&profile.vibrate_tone);
	prepare_device(&dev);
	make_headphone_profile_bytes(dev.bytes);
	dev.firmware.size = 284;
	memset(&profile, 0, sizeof(profile));
	CHECK(ums9117_audio_profile_load(&dev, 1, false, &profile) == 0);
	check_firmware_balance(&dev);
	CHECK(dev.released > 0);
	CHECK(profile.codec_volume == 1);
	CHECK(!memcmp(profile.dac_gain, headphone_gains, 9));
	check_processing(&profile.headphone_processing, false);
}

int main(void)
{
	test_decoded_values();
	test_headphone_only_profile();
	test_speaker_only_profile_and_masks();
	test_headphone_fed_speaker_profile();
	test_nonmonotonic_gains_preserve_level_order();
	test_identity_and_length();
	test_gain_and_processing_safety();
	test_packed_pa_levels();
	test_tone_capability();
	test_loader_missing_profile_and_errors();
	test_loader_copies_decoded_values();
	puts("audio-profile host parsing and firmware lifetime: ok");
	return 0;
}
