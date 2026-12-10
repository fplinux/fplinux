/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef FPLINUX_AUDIO_RADIO_H
#define FPLINUX_AUDIO_RADIO_H

#define FPLINUX_AUDIO_FM_LOW_100KHZ 875U
#define FPLINUX_AUDIO_FM_HIGH_100KHZ 1080U
#define FPLINUX_AUDIO_FM_CHANNEL_COUNT \
	(FPLINUX_AUDIO_FM_HIGH_100KHZ - FPLINUX_AUDIO_FM_LOW_100KHZ + 1U)

/*
 * SCAN and SEEK return a terminal reply and close the lease. SCAN returns
 * candidates found before an error. CANCEL requests worker cancellation.
 * PLAY waits for the service to apply the FM route. An active clock may
 * interrupt FM; playback resumes at the current station. A ready PLAY lease
 * accepts another PLAY, SCAN or SEEK. Close releases FM.
 * Each packet contains the array defined in fplinux-audio-radio.cddl.
 */
enum fplinux_audio_radio_type {
	FPLINUX_AUDIO_RADIO_SCAN = 1,
	FPLINUX_AUDIO_RADIO_PLAY = 2, /* frequency in 100 kHz units */
	FPLINUX_AUDIO_RADIO_READY = 3,
	FPLINUX_AUDIO_RADIO_ERROR = 4, /* positive errno */
	FPLINUX_AUDIO_RADIO_SCANNED = 5,
	FPLINUX_AUDIO_RADIO_SEEK = 6,
	FPLINUX_AUDIO_RADIO_FOUND = 7,
	FPLINUX_AUDIO_RADIO_CANCEL = 8,
};

enum fplinux_audio_radio_direction {
	FPLINUX_AUDIO_RADIO_REQUEST,
	FPLINUX_AUDIO_RADIO_REPLY,
};

struct fplinux_audio_radio {
	enum fplinux_audio_radio_type type;
	union {
		unsigned int frequency;
		int error;
		struct {
			unsigned int frequency;
			unsigned int upward;
		} seek;
		struct {
			unsigned int count;
			unsigned int frequencies[FPLINUX_AUDIO_FM_CHANNEL_COUNT];
			int error; /* zero on completion, otherwise positive errno */
		} scanned;
	};
};

int fplinux_audio_radio_send(int fd, const struct fplinux_audio_radio *message);
/* Uses the fd's blocking mode. Returns 1, 0 on EOF, or -1 with errno. */
int fplinux_audio_radio_receive(int fd,
				enum fplinux_audio_radio_direction direction,
				struct fplinux_audio_radio *message);

#endif
