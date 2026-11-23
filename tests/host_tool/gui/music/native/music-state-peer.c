/* SPDX-License-Identifier: GPL-2.0-only */
#define _POSIX_C_SOURCE 200809L
#include "audio-streams.h"
#include "fplinux-ui-prefs.h"
#include "fplinux-ui-profile.h"
#include "ui-frame-peer.h"

#include <assert.h>
#include <errno.h>
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void press(struct fplinux_ui_frame_peer *compositor, unsigned int code)
{
	struct fplinux_ui_frame_keyboard *keypad = &compositor->keyboards[1];

	fplinux_ui_frame_send_key(keypad, code, true);
	fplinux_ui_frame_send_key(keypad, code, false);
}

static void wait_labels(struct fplinux_ui_frame_peer *compositor, int session,
			const char *centre, const char *right)
{
	struct fplinux_ui_session_message message;

	do {
		message = fplinux_ui_frame_wait_message(compositor, session);
	} while (message.type != FPLINUX_UI_SESSION_SOFTKEYS ||
		 (centre && strcmp(message.centre, centre)) ||
		 strcmp(message.right, right));
}

static void wait_saved(struct fplinux_ui_frame_peer *compositor,
		       const char *key, const char *value)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;

	do {
		struct fplinux_ui_prefs *prefs =
			fplinux_ui_prefs_open("org.fplinux.music");
		assert(prefs);
		bool matched =
			!strcmp(fplinux_ui_prefs_get(prefs, key, ""), value);
		fplinux_ui_prefs_close(prefs);
		if (matched)
			return;
		fplinux_ui_frame_pump(compositor);
	} while (fplinux_ui_frame_now_ms() < deadline);
	fprintf(stderr, "Music did not save %s=%s\n", key, value);
	assert(false);
}

static void open_document(struct fplinux_ui_frame_peer *compositor, int session,
			  const char *path, uint32_t serial, int error)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_DOCUMENT,
		.activation = FPLINUX_UI_SESSION_ACTIVATION_OPEN,
		.serial = serial,
	};
	assert(strlen(path) < sizeof(message.path));
	strcpy(message.path, path);
	assert(fplinux_ui_session_send(session, &message));
	bool waiting = false;
	for (;;) {
		message = fplinux_ui_frame_wait_message(compositor, session);
		if (message.type != FPLINUX_UI_SESSION_DOCUMENT_RESULT)
			continue;
		assert(message.serial == serial);
		if (message.document_status == FPLINUX_UI_DOCUMENT_WAIT) {
			waiting = true;
			continue;
		}
		assert(waiting);
		assert(message.document_status ==
		       (error ? FPLINUX_UI_DOCUMENT_ERROR :
				FPLINUX_UI_DOCUMENT_ACCEPTED));
		assert(message.document_error == error);
		return;
	}
}

static void exercise_restoration(struct fplinux_ui_frame_peer *compositor,
				 int session, const char *replacement,
				 const char *track)
{
	/* Music adds the default repeat option when it finishes restoration. */
	wait_saved(compositor, "repeat", "0");
	fplinux_ui_frame_focus_keyboard(&compositor->keyboards[1]);
	press(compositor, KEY_RIGHT);
	wait_labels(compositor, session, NULL, "Close");
	if (strcmp(replacement, "-")) {
		assert(rename(replacement, track) == 0);
		press(compositor, KEY_ESC);
		wait_labels(compositor, session, NULL, "Back");
		press(compositor, KEY_RIGHT);
		wait_saved(compositor, "track", "b.wav");
	}
}

static void wait_audio_reason(struct fplinux_ui_frame_peer *compositor,
			      struct fplinux_audio_streams *audio,
			      enum fplinux_audio_ring_reason reason)
{
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;

	do {
		fplinux_ui_frame_pump(compositor);
		fplinux_audio_streams_receive(audio, 0);
		fplinux_audio_streams_refresh(audio);
		struct fplinux_audio_ring *ring = audio->streams[0].ring;

		if (ring && atomic_load(&ring->write) &&
		    atomic_load(&ring->reason) == (unsigned int)reason)
			return;
	} while (fplinux_ui_frame_now_ms() < deadline);
	fprintf(stderr, "Music did not reach audio reason %u\n",
		(unsigned int)reason);
	assert(false);
}

static void exercise_playback_back(struct fplinux_ui_frame_peer *compositor,
				   int session,
				   struct fplinux_audio_streams *audio,
				   int listener, pid_t child)
{
	struct fplinux_audio_control policy = {
		.type = FPLINUX_AUDIO_CONTROL_APP,
		.app = { .pid = child, .uid = getuid(), .background = true },
	};
	struct fplinux_ui_session_message message;

	fplinux_audio_streams_init(audio);
	audio->output = FPLINUX_AUDIO_OUTPUT_OPEN;
	fplinux_audio_streams_command(audio, &policy);
	policy = (struct fplinux_audio_control){
		.type = FPLINUX_AUDIO_CONTROL_ELIGIBLE,
		.eligible = { .pid = child, .enabled = true },
	};
	fplinux_audio_streams_command(audio, &policy);
	fplinux_audio_streams_command(
		audio, &(struct fplinux_audio_control){
			       .type = FPLINUX_AUDIO_CONTROL_SYNC,
		       });

	wait_saved(compositor, "repeat", "0");
	wait_labels(compositor, session, "Play", "Back");
	fplinux_ui_frame_focus_keyboard(&compositor->keyboards[1]);
	press(compositor, KEY_ENTER);
	int stream_fd = fplinux_ui_frame_accept_session(compositor, listener);
	assert(fplinux_audio_streams_accept(audio, stream_fd, child, getuid(),
					    fplinux_ui_frame_now_ms()));
	wait_audio_reason(compositor, audio, FPLINUX_AUDIO_REASON_NONE);
	press(compositor, KEY_ENTER);
	wait_audio_reason(compositor, audio, FPLINUX_AUDIO_REASON_USER);
	press(compositor, KEY_ENTER);
	wait_audio_reason(compositor, audio, FPLINUX_AUDIO_REASON_NONE);

	press(compositor, KEY_F14);
	do {
		message = fplinux_ui_frame_wait_message(compositor, session);
		assert(message.type != FPLINUX_UI_SESSION_EXIT);
	} while (message.type != FPLINUX_UI_SESSION_BACK_KEEP_RUNNING);
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_LIFECYCLE,
		.lifecycle = FPLINUX_UI_SESSION_BACKGROUND,
	};
	assert(fplinux_ui_session_send(session, &message));
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_VISIBILITY, .visible = false
	};
	assert(fplinux_ui_session_send(session, &message));
	policy.eligible.enabled = false;
	fplinux_audio_streams_command(audio, &policy);

	/* Consume the old queue and require new frames from the retained stream. */
	struct fplinux_audio_ring *ring = audio->streams[0].ring;
	uint32_t queued_through = atomic_load(&ring->write);
	uint64_t deadline = fplinux_ui_frame_now_ms() + 3000;
	do {
		int32_t output[480 * 2];

		fplinux_ui_frame_pump(compositor);
		fplinux_audio_streams_receive(audio, 0);
		assert(audio->streams[0].ring == ring);
		fplinux_audio_streams_refresh(audio);
		fplinux_audio_streams_mix(audio, output, 480);
		fplinux_audio_streams_publish(audio, audio->mixed);
		if (atomic_load(&ring->heard) > queued_through)
			return;
	} while (fplinux_ui_frame_now_ms() < deadline);
	fputs("Music stopped supplying frames after Back\n", stderr);
	assert(false);
}

int main(int argc, char **argv)
{
	bool playback_back = argc == 7 && !strcmp(argv[6], "playback-back");
	assert(argc == 6 || playback_back ||
	       (argc == 7 && (!strcmp(argv[6], "document") ||
			      !strcmp(argv[6], "restore-file"))));
	alarm(10);
	const struct fplinux_ui_session_message config = {
		.type = FPLINUX_UI_SESSION_CONFIG,
		.mode = FPLINUX_UI_SESSION_INTEGRATED,
		.screen_width = 240,
		.screen_height = 320,
		.locale = "en",
		.input_locale = "en",
		.audio = playback_back,
		.background_audio = playback_back,
	};
	const struct fplinux_ui_profile_spec *profile = fplinux_ui_profile_spec(
		fplinux_ui_profile_for_screen(config.screen_width,
					      config.screen_height));
	assert(profile);
	struct fplinux_ui_frame_peer compositor = { 0 };
	struct fplinux_audio_streams audio;
	int wayland[2];
	int listener = fplinux_ui_frame_listen_session(argv[2]);
	int audio_listener =
		playback_back ? fplinux_ui_frame_listen_session(argv[4]) : -1;
	fplinux_ui_frame_socketpair(wayland);
	pid_t child = fork();
	assert(child >= 0);
	if (!child) {
		close(listener);
		close(wayland[0]);
		fplinux_ui_frame_client_environment(wayland[1], argv[2]);
		if (playback_back)
			assert(setenv(FPLINUX_AUDIO_STREAM_SOCKET_ENV, argv[4],
				      1) == 0);
		execl(argv[1], argv[1], (char *)NULL);
		_exit(127);
	}
	close(wayland[1]);
	int height = config.screen_height - profile->status_height -
		     profile->softkey_height;
	fplinux_ui_frame_init(&compositor, wayland[0], config.screen_width,
			      height, argv[3]);
	compositor.release_frames = true;
	int session = fplinux_ui_frame_accept_session(&compositor, listener);
	struct fplinux_ui_session_message message =
		fplinux_ui_frame_wait_message(&compositor, session);
	assert(message.type == FPLINUX_UI_SESSION_HELLO);
	assert(fplinux_ui_session_send(session, &config));
	do {
		message = fplinux_ui_frame_wait_message(&compositor, session);
	} while (message.type != FPLINUX_UI_SESSION_READY);
	if (playback_back) {
		exercise_playback_back(&compositor, session, &audio,
				       audio_listener, child);
	} else if (argc == 7 && !strcmp(argv[6], "document")) {
		open_document(&compositor, session, argv[4], 1, 0);
		open_document(&compositor, session, argv[5], 2, EINVAL);
	} else if (argc == 7) {
		wait_saved(&compositor, "folder", "0");
	} else {
		exercise_restoration(&compositor, session, argv[4], argv[5]);
	}

	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_CLOSE,
	};
	assert(fplinux_ui_session_send(session, &message));
	int status;
	pid_t finished;
	while ((finished = waitpid(child, &status, WNOHANG)) == 0)
		fplinux_ui_frame_pump(&compositor);
	assert(finished == child && WIFEXITED(status) &&
	       WEXITSTATUS(status) == 0);
	if (playback_back) {
		fplinux_audio_streams_stop(&audio);
		close(audio_listener);
		assert(unlink(argv[4]) == 0);
	}
	close(session);
	close(listener);
	fplinux_ui_frame_cleanup(&compositor);
	assert(unlink(argv[2]) == 0);
	return 0;
}
