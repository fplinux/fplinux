// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <linux/firmware.h>
#include <linux/gpio/consumer.h>
#include <linux/property.h>
#include <linux/soc/ums9117/jack-state.h>
#include <linux/unaligned.h>
#include <media/v4l2-device.h>

#include "cm4-fm.h"
#include "cm4-hci.h"

/* External firmware and V4L2 registration doubles; the driver is linked whole. */
enum response_fault {
	REPLY_OK,
	READ_ERROR,
	READ_ADDRESS,
	READ_OPERATION,
	READ_SHORT,
	WRITE_ERROR,
	WRITE_READBACK,
	MUTE_TIMEOUT,
	TUNE_ECHO,
};

static struct {
	struct video_device *video;
	u32 clock;
	unsigned int writes;
	bool enabled;
	bool muted;
	bool held;
	int quarantine;
	enum response_fault fault;
	struct gpio_desc lna;
	bool lna_supported;
	bool lna_enabled;
	bool lna_fail;
	bool antenna_ready_for_mute;
	int antenna;
	int expected_antenna;
	bool expected_lna;
	unsigned int antenna_writes;
	unsigned int lna_writes;
	unsigned int tunes;
	unsigned int seeks;
	enum ums9117_jack_state jack_state;
} fake;

int device_property_read_string(struct device *dev, const char *name,
				const char **value)
{
	*value = "test-fm.bin";
	return 0;
}

int request_firmware(const struct firmware **fw, const char *name,
		     struct device *dev)
{
	static const u8 config[128];
	static const struct firmware firmware = { sizeof(config), config };

	*fw = &firmware;
	return 0;
}

void release_firmware(const struct firmware *fw)
{
}

struct gpio_desc *gpiod_get_optional(struct device *dev, const char *con_id,
				     enum gpiod_flags flags)
{
	assert(!strcmp(con_id, "fm-lna"));
	assert(flags == GPIOD_OUT_LOW);
	return fake.lna_supported ? &fake.lna : NULL;
}

void gpiod_put(struct gpio_desc *desc)
{
	assert(desc == &fake.lna || desc == NULL);
}

int gpiod_set_value_cansleep(struct gpio_desc *desc, int value)
{
	assert(desc == &fake.lna);
	fake.lna_writes++;
	if (fake.lna_fail && value) {
		fake.lna_fail = false;
		return -EIO;
	}
	fake.lna_enabled = value;
	return 0;
}

enum ums9117_jack_state ums9117_jack_headphone_state(void)
{
	return fake.jack_state;
}

int v4l2_device_register(struct device *dev, struct v4l2_device *v4l2)
{
	v4l2->dev = dev;
	return 0;
}

void v4l2_device_unregister(struct v4l2_device *v4l2)
{
}

void v4l2_device_disconnect(struct v4l2_device *v4l2)
{
}

void v4l2_device_put(struct v4l2_device *v4l2)
{
	v4l2->release(v4l2);
}

int video_register_device(struct video_device *video, int type, int number)
{
	video->registered = true;
	fake.video = video;
	return 0;
}

void video_unregister_device(struct video_device *video)
{
	video->registered = false;
}

void video_device_release_empty(struct video_device *video)
{
}

int v4l2_fh_open(struct file *file)
{
	return 0;
}

int v4l2_fh_release(struct file *file)
{
	return 0;
}

long video_ioctl2(struct file *file, unsigned int request, unsigned long arg)
{
	abort();
}

void v4l2_ctrl_handler_init(struct v4l2_ctrl_handler *handler,
			    unsigned int count)
{
}

void v4l2_ctrl_handler_free(struct v4l2_ctrl_handler *handler)
{
	free(handler->control);
}

struct v4l2_ctrl *v4l2_ctrl_new_std(struct v4l2_ctrl_handler *handler,
				    const struct v4l2_ctrl_ops *ops, u32 id,
				    int min, int max, int step, int value)
{
	struct v4l2_ctrl *control = calloc(1, sizeof(*control));

	assert(control);
	control->handler = handler;
	control->ops = ops;
	control->val = value;
	handler->control = control;
	return control;
}

int v4l2_ctrl_s_ctrl(struct v4l2_ctrl *control, int value)
{
	control->val = value;
	return control->ops->s_ctrl(control);
}

int ums9117_hci_fm_hold(void)
{
	assert(!fake.held);
	fake.held = true;
	return 0;
}

void ums9117_hci_fm_release(void)
{
	assert(fake.held && !fake.enabled);
	assert(fake.clock == 0xa47b);
	fake.held = false;
}

void ums9117_hci_fm_quarantine(int error)
{
	assert(error < 0);
	fake.quarantine = error;
}

static int clock_reply(const u8 *payload, size_t bytes, u8 *reply,
		       size_t capacity)
{
	static const u8 read_request[] = { 0, 0x94, 0x41, 0, 0, 0, 0, 0, 0, 1 };
	static const u8 write_request[] = { 0,	  0x94, 0x41, 0, 0,
					    0x7b, 0xa4, 0,    0, 0 };
	static const u8 header[] = { 4, 0x0e, 0x0e, 1, 0x8c, 0xfc, 0 };
	bool read;

	assert(fake.enabled && fake.muted && fake.held);
	assert(bytes == 10 && capacity == 17);
	read = payload[9] == 1;
	assert(!memcmp(payload, read ? read_request : write_request, 10));
	if (!read) {
		fake.writes++;
		fake.clock = 0xa47b;
	}
	memcpy(reply, header, sizeof(header));
	reply[7] = 0;
	put_unaligned_le32(0x4194, reply + 8);
	put_unaligned_le32(fake.clock, reply + 12);
	reply[16] = read ? 3 : 2;
	if ((read && fake.fault == READ_ERROR) ||
	    (!read && fake.fault == WRITE_ERROR))
		reply[7] = 1;
	if (read && fake.fault == READ_ADDRESS)
		reply[8] = 0x95;
	if (read && fake.fault == READ_OPERATION)
		reply[16] = 1;
	if (!read && fake.fault == WRITE_READBACK)
		reply[13] = 0xa0;
	return read && fake.fault == READ_SHORT ? 16 : 17;
}

int ums9117_hci_fm_command(u8 subcommand, const u8 *payload,
			   size_t payload_bytes, u8 *reply, size_t reply_bytes,
			   bool seek)
{
	assert(fake.held && !fake.quarantine);
	memset(reply, 0, reply_bytes);
	switch (subcommand) {
	case 0x00:
		assert(!seek);
		fake.enabled = true;
		break;
	case 0x01:
		assert(!seek);
		assert(payload_bytes == 2 && reply_bytes == 11);
		if (fake.lna_supported) {
			assert(fake.antenna == fake.expected_antenna &&
			       fake.lna_enabled == fake.expected_lna);
			if (!fake.tunes)
				assert(fake.muted);
		}
		fake.tunes++;
		memcpy(reply + 9, payload, 2);
		if (fake.fault == TUNE_ECHO)
			reply[9]++;
		break;
	case 0x02:
		assert(!seek);
		if (fake.fault == MUTE_TIMEOUT)
			return -ETIMEDOUT;
		if (fake.lna_supported && payload[0])
			fake.antenna_ready_for_mute =
				fake.antenna == fake.expected_antenna &&
				fake.lna_enabled == fake.expected_lna;
		fake.muted = !!payload[0];
		reply[7] = payload[0];
		break;
	case 0x04: {
		u16 previous;

		assert(seek);
		assert(payload_bytes == 3 && reply_bytes == 9);
		if (fake.lna_supported)
			assert(fake.antenna == fake.expected_antenna &&
			       fake.lna_enabled == fake.expected_lna);
		fake.seeks++;
		previous = get_unaligned_le16(payload);
		put_unaligned_le16(previous + 1, reply + 7);
		break;
	}
	case 0x1b:
		assert(!seek);
		fake.antenna = payload[0];
		fake.antenna_ready_for_mute = false;
		fake.antenna_writes++;
		reply[7] = payload[0];
		break;
	case 0x22:
		assert(!seek);
		return clock_reply(payload, payload_bytes, reply, reply_bytes);
	case 0x12:
		assert(!seek);
		assert(fake.clock == 0xa47b && fake.muted);
		fake.enabled = false;
		break;
	default:
		abort();
	}
	return reply_bytes;
}

static void expect_antenna(bool short_antenna)
{
	fake.expected_antenna = short_antenna;
	fake.expected_lna = short_antenna;
}

static int tune(struct file *file)
{
	const struct v4l2_frequency frequency = {
		.type = V4L2_TUNER_RADIO,
		.frequency = 1628800,
	};

	return file->video->ioctl_ops->vidioc_s_frequency(file, NULL,
							  &frequency);
}

static int seek(struct file *file)
{
	const struct v4l2_hw_freq_seek request = {
		.type = V4L2_TUNER_RADIO,
		.seek_upward = 1,
	};

	return file->video->ioctl_ops->vidioc_s_hw_freq_seek(file, NULL,
							     &request);
}

static struct ums9117_fm *open_radio_config(struct file *file, u32 clock,
					    bool lna_supported,
					    enum ums9117_jack_state jack_state)
{
	static struct device device;
	struct ums9117_fm *radio;

	memset(&fake, 0, sizeof(fake));
	fake.clock = clock;
	fake.lna_supported = lna_supported;
	fake.jack_state = jack_state;
	radio = ums9117_fm_register(&device);
	assert(radio && fake.video);
	*file = (struct file){ .video = fake.video };
	assert(file->video->fops->open(file) == 0);
	return radio;
}

static struct ums9117_fm *open_radio(struct file *file, u32 clock)
{
	return open_radio_config(file, clock, false, UMS9117_JACK_UNAVAILABLE);
}

static void normal_close_restores_clock_and_releases_hold(void)
{
	struct file file;
	struct ums9117_fm *radio = open_radio(&file, 0xa57b);

	assert(tune(&file) == 0);
	assert(fake.held && fake.enabled);
	assert(file.video->fops->release(&file) == 0);
	assert(fake.clock == 0xa47b && fake.writes == 1);
	assert(!fake.enabled && !fake.held && !fake.quarantine);
	ums9117_fm_unregister(radio);
}

static void clear_clock_closes_without_rf_write(void)
{
	struct file file;
	struct ums9117_fm *radio = open_radio(&file, 0xa47b);

	assert(tune(&file) == 0);
	assert(file.video->fops->release(&file) == 0);
	assert(fake.clock == 0xa47b && !fake.writes);
	assert(!fake.enabled && !fake.held && !fake.quarantine);
	ums9117_fm_unregister(radio);
}

static void failed_close_keeps_hold_and_rejects_reopen_tune(void)
{
	static const struct {
		enum response_fault fault;
		int error;
	} cases[] = {
		{ READ_ERROR, -EREMOTEIO },   { READ_ADDRESS, -EPROTO },
		{ READ_OPERATION, -EPROTO },  { READ_SHORT, -EPROTO },
		{ WRITE_ERROR, -EREMOTEIO },  { WRITE_READBACK, -EPROTO },
		{ MUTE_TIMEOUT, -ETIMEDOUT },
	};
	size_t index;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		struct file file;
		struct ums9117_fm *radio = open_radio(&file, 0xa57b);

		assert(tune(&file) == 0);
		fake.fault = cases[index].fault;
		assert(file.video->fops->release(&file) == 0);
		assert(fake.held && fake.enabled);
		assert(fake.quarantine == cases[index].error);
		assert(file.video->fops->open(&file) == 0);
		assert(tune(&file) == -EIO);
		assert(file.video->fops->release(&file) == 0);
		ums9117_fm_unregister(radio);
		assert(fake.held);
	}
}

static void failed_tune_stays_quarantined_on_close(void)
{
	struct file file;
	struct ums9117_fm *radio = open_radio(&file, 0xa57b);

	fake.fault = TUNE_ECHO;
	assert(tune(&file) == -EPROTO);
	assert(file.video->fops->release(&file) == 0);
	assert(fake.held && fake.enabled && !fake.writes);
	assert(fake.quarantine == -EPROTO);
	ums9117_fm_unregister(radio);
}

static void antenna_follows_jack_before_tune_and_seek(void)
{
	struct file file;
	struct ums9117_fm *radio =
		open_radio_config(&file, 0xa57b, true, UMS9117_JACK_UNPLUGGED);

	expect_antenna(true);
	assert(tune(&file) == 0);
	assert(fake.tunes == 1 && fake.antenna_writes == 1);
	assert(fake.antenna_ready_for_mute && fake.lna_enabled);

	assert(tune(&file) == 0);
	assert(fake.tunes == 2 && fake.antenna_writes == 1);

	fake.jack_state = UMS9117_JACK_HEADPHONES;
	expect_antenna(false);
	assert(tune(&file) == 0);
	assert(fake.tunes == 3 && fake.antenna_writes == 2);
	assert(!fake.lna_enabled);

	fake.jack_state = UMS9117_JACK_UNPLUGGED;
	expect_antenna(true);
	assert(seek(&file) == 0);
	assert(fake.seeks == 1 && fake.antenna_writes == 3);
	assert(fake.lna_enabled);

	assert(seek(&file) == 0);
	assert(fake.seeks == 2 && fake.antenna_writes == 3);

	assert(file.video->fops->release(&file) == 0);
	assert(!fake.lna_enabled);

	assert(file.video->fops->open(&file) == 0);
	expect_antenna(true);
	assert(tune(&file) == 0);
	assert(fake.antenna_writes == 4);
	assert(fake.antenna_ready_for_mute && fake.lna_enabled);

	assert(file.video->fops->release(&file) == 0);
	assert(!fake.lna_enabled);
	ums9117_fm_unregister(radio);
}

static void unavailable_jack_keeps_long_antenna(void)
{
	struct file file;
	struct ums9117_fm *radio = open_radio_config(&file, 0xa57b, true,
						     UMS9117_JACK_UNAVAILABLE);

	expect_antenna(false);
	assert(tune(&file) == 0);
	assert(fake.tunes == 1 && fake.antenna_writes == 1);
	assert(!fake.lna_enabled);

	assert(tune(&file) == 0);
	assert(fake.tunes == 2 && fake.antenna_writes == 1);

	assert(file.video->fops->release(&file) == 0);
	assert(!fake.lna_enabled);
	ums9117_fm_unregister(radio);
}

static void failed_lna_selection_does_not_tune_or_cache(void)
{
	struct file file;
	struct ums9117_fm *radio =
		open_radio_config(&file, 0xa57b, true, UMS9117_JACK_UNPLUGGED);

	expect_antenna(true);
	fake.lna_fail = true;
	assert(tune(&file) == -EIO);
	assert(fake.tunes == 0);
	assert(fake.antenna == 1 && fake.antenna_writes == 1);
	assert(!fake.lna_enabled && !fake.antenna_ready_for_mute);
	assert(fake.muted);

	assert(tune(&file) == 0);
	assert(fake.tunes == 1 && fake.antenna_writes == 2);
	assert(fake.lna_enabled);

	assert(file.video->fops->release(&file) == 0);
	assert(!fake.lna_enabled);
	ums9117_fm_unregister(radio);
}

static void lna_failure_does_not_keep_stale_antenna(void)
{
	struct file file;
	struct ums9117_fm *radio =
		open_radio_config(&file, 0xa57b, true, UMS9117_JACK_HEADPHONES);

	expect_antenna(false);
	assert(tune(&file) == 0);
	assert(fake.tunes == 1 && fake.antenna_writes == 1);
	assert(!fake.lna_enabled);

	fake.jack_state = UMS9117_JACK_UNPLUGGED;
	expect_antenna(true);
	fake.lna_fail = true;
	assert(tune(&file) == -EIO);
	assert(fake.tunes == 1 && fake.antenna_writes == 2);
	assert(fake.antenna == 1 && !fake.lna_enabled);

	fake.jack_state = UMS9117_JACK_HEADPHONES;
	expect_antenna(false);
	assert(tune(&file) == 0);
	assert(fake.tunes == 2 && fake.antenna_writes == 3);
	assert(fake.antenna == 0 && !fake.lna_enabled);

	assert(file.video->fops->release(&file) == 0);
	assert(!fake.lna_enabled);
	ums9117_fm_unregister(radio);
}

int main(void)
{
	normal_close_restores_clock_and_releases_hold();
	clear_clock_closes_without_rf_write();
	failed_close_keeps_hold_and_rejects_reopen_tune();
	failed_tune_stays_quarantined_on_close();
	antenna_follows_jack_before_tune_and_seek();
	unavailable_jack_keeps_long_antenna();
	failed_lna_selection_does_not_tune_or_cache();
	lna_failure_does_not_keep_stale_antenna();
	return 0;
}
