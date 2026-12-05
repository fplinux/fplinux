/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef FPLINUX_AUDIO_CONTROL_H
#define FPLINUX_AUDIO_CONTROL_H

#include "fplinux-audio-protocol.h"

#include <stdbool.h>
#include <sys/types.h>

/*
 * Each packet on the control socket is one CBOR record. APP and CLOCK replace
 * a process's policy. A new APP background grant revokes the old one.
 * GONE ends a process's connections. ELIGIBLE follows the foreground state
 * of an APP or the lifetime of the single registered CLOCK helper.
 *
 * The manager waits for the volume and output acknowledgements before
 * replaying processes and sending SYNC. Until SYNC the streams are paused.
 * The service reports APP activity after SYNC and on each change.
 */
enum fplinux_audio_control_type {
	FPLINUX_AUDIO_SET_VOLUME = 1,
	FPLINUX_AUDIO_SET_OUTPUT = 2,
	FPLINUX_AUDIO_CONTROL_APP = 3,
	FPLINUX_AUDIO_CONTROL_CLOCK = 4,
	FPLINUX_AUDIO_CONTROL_GONE = 5,
	FPLINUX_AUDIO_CONTROL_ELIGIBLE = 6,
	FPLINUX_AUDIO_CONTROL_SYNC = 7,
	FPLINUX_AUDIO_VOLUME_APPLIED = 8,
	FPLINUX_AUDIO_OUTPUT_APPLIED = 9,
	FPLINUX_AUDIO_OUTPUT_ERROR = 10,
	FPLINUX_AUDIO_CONTROL_ACTIVITY = 11,
	FPLINUX_AUDIO_SET_BLUETOOTH = 12,
	FPLINUX_AUDIO_BLUETOOTH_LOST = 13,
	FPLINUX_AUDIO_HEADPHONE_JACK = 14,
};

enum fplinux_audio_control_direction {
	FPLINUX_AUDIO_TO_SERVICE,
	FPLINUX_AUDIO_TO_MANAGER,
};

enum fplinux_audio_class {
	FPLINUX_AUDIO_MEDIA = 1,
	FPLINUX_AUDIO_ALARM = 2,
};

enum fplinux_audio_activity {
	FPLINUX_AUDIO_ACTIVITY_NONE = 0,
	FPLINUX_AUDIO_ACTIVITY_PAUSED = 1,
	FPLINUX_AUDIO_ACTIVITY_HELD = 2,
	FPLINUX_AUDIO_ACTIVITY_UNAVAILABLE = 3,
	FPLINUX_AUDIO_ACTIVITY_PLAYING = 4,
};

struct fplinux_audio_control {
	enum fplinux_audio_control_type type;
	union {
		struct {
			enum fplinux_audio_class class;
			unsigned int level;
		} volume;
		struct {
			pid_t pid;
			uid_t uid;
			bool background;
		} app;
		struct {
			pid_t pid;
			uid_t uid;
		} clock;
		pid_t gone;
		struct {
			pid_t pid;
			bool enabled;
		} eligible;
		struct {
			pid_t pid;
			uid_t uid;
			enum fplinux_audio_activity state;
		} activity;
		enum fplinux_audio_route route;
		char bluetooth_address[FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES];
		int error;
		bool headphones_plugged;
	};
};

int fplinux_audio_control_send(int fd,
			       const struct fplinux_audio_control *message);
/* Nonblocking. Returns 1 on success, 0 on EOF, or -1 with errno. */
int fplinux_audio_control_receive(int fd,
				  enum fplinux_audio_control_direction direction,
				  struct fplinux_audio_control *message);

const char *fplinux_audio_route_name(enum fplinux_audio_route route);
bool fplinux_audio_route_parse(const char *name,
			       enum fplinux_audio_route *route);

#endif
