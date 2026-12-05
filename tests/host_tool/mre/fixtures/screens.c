/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "fplinux-ui-profile.h"
#include "ui-frame-peer.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

struct capture {
	struct fplinux_ui_frame_peer peer;
	int session, listener, width, height;
	pid_t application;
	struct fplinux_ui_session_message result;
	uint32_t close_serial;
	unsigned int results, close_waits, close_cancels, close_ready, exits;
	unsigned int accepted;
	unsigned int softkey_messages;
	char left[128];
	char centre[128];
	char right[128];
	/* The labels of the last presented frame, each between bars. */
	FILE *frames;
	char labels[2048];
	/* Changes of the labels and legend messages while recording. */
	bool recording;
	unsigned int screens, legends;
	char first_centre[128];
	char first_right[128];
};

static void read_frames(struct capture *capture)
{
	const char *path = getenv("FPLINUX_APP_FRAME_RECORD");
	char line[sizeof(capture->labels) - 1];
	char *newline;
	long start;

	if (!capture->frames)
		capture->frames = fopen(path, "r");
	if (!capture->frames)
		return;
	for (;;) {
		start = ftell(capture->frames);
		if (!fgets(line, sizeof(line), capture->frames)) {
			clearerr(capture->frames);
			return;
		}
		newline = strchr(line, '\n');
		if (!newline) {
			/* The application has not finished writing it. */
			assert(strlen(line) < sizeof(line) - 1);
			assert(fseek(capture->frames, start, SEEK_SET) == 0);
			return;
		}
		*newline = 0;
		if (strcmp(capture->labels + 1, line)) {
			snprintf(capture->labels, sizeof(capture->labels),
				 "|%s", line);
			capture->screens += capture->recording;
		}
	}
}

static bool has_label(const struct capture *capture, const char *text)
{
	char label[256];

	snprintf(label, sizeof(label), "|%s|", text);
	return strstr(capture->labels, label) != NULL;
}

static void pump(struct capture *capture)
{
	struct fplinux_ui_session_message message;
	int received;

	fplinux_ui_frame_pump(&capture->peer);
	while ((received = fplinux_ui_session_receive(capture->session,
						      &message)) == 1) {
		if (message.type == FPLINUX_UI_SESSION_MODE) {
			bool fullscreen = message.mode ==
					  FPLINUX_UI_SESSION_FULLSCREEN;
			const struct fplinux_ui_profile_spec *profile =
				fplinux_ui_profile_spec(
					fplinux_ui_profile_for_screen(
						capture->width,
						capture->height));
			int height = fullscreen ?
					     capture->height :
					     capture->height -
						     profile->status_height -
						     profile->softkey_height;
			fplinux_ui_frame_configure(&capture->peer,
						   capture->width, height,
						   fullscreen);
		} else if (message.type == FPLINUX_UI_SESSION_STORAGE_REQUEST) {
			struct fplinux_ui_session_message reply = {
				.type = FPLINUX_UI_SESSION_STORAGE_RESULT,
				.serial = message.serial,
				.volume_result = {
					.request_id = message.serial,
					.snapshot = { .home_persistent = true },
				},
			};
			assert(message.volume_operation ==
			       FPLINUX_VOLUME_REFRESH);
			assert(fplinux_ui_session_send(capture->session,
						       &reply));
		} else if (message.type == FPLINUX_UI_SESSION_DOCUMENT_RESULT) {
			capture->results++;
			capture->accepted += message.document_status ==
					     FPLINUX_UI_DOCUMENT_ACCEPTED;
			capture->result = message;
		} else if (message.type == FPLINUX_UI_SESSION_SOFTKEYS) {
			++capture->softkey_messages;
			strcpy(capture->left, message.left);
			strcpy(capture->centre, message.centre);
			strcpy(capture->right, message.right);
			if (capture->recording && !capture->legends++) {
				strcpy(capture->first_centre, message.centre);
				strcpy(capture->first_right, message.right);
			}
		} else if (message.type == FPLINUX_UI_SESSION_EXIT) {
			capture->exits++;
		} else if (message.type == FPLINUX_UI_SESSION_CLOSE_REPLY) {
			capture->close_waits += message.close_response ==
						FPLINUX_UI_SESSION_CLOSE_WAIT;
			capture->close_cancels +=
				message.close_response ==
				FPLINUX_UI_SESSION_CLOSE_CANCEL;
			if (message.serial == capture->close_serial &&
			    message.close_response ==
				    FPLINUX_UI_SESSION_CLOSE_READY)
				capture->close_ready++;
		}
	}
	assert(received == 0);
	read_frames(capture);
}

static void pump_for(struct capture *capture, unsigned int milliseconds)
{
	uint64_t until = fplinux_ui_frame_now_ms() + milliseconds;
	while (fplinux_ui_frame_now_ms() < until)
		pump(capture);
}

static void wait_result(struct capture *capture, uint32_t serial,
			enum fplinux_ui_document_status status)
{
	uint64_t until = fplinux_ui_frame_now_ms() + 5000;

	do {
		pump(capture);
		if (capture->result.serial == serial &&
		    capture->result.document_status == status)
			return;
	} while (fplinux_ui_frame_now_ms() < until);
	fprintf(stderr, "expected document %u status %d; got %u status %d\n",
		serial, status, capture->result.serial,
		capture->result.document_status);
	assert(false);
}

static void press(struct capture *capture, unsigned int code)
{
	fplinux_ui_frame_send_key(&capture->peer.keyboards[1], code, true);
	fplinux_ui_frame_send_key(&capture->peer.keyboards[1], code, false);
	pump_for(capture, 40);
}

static void document(struct capture *capture, const char *directory,
		     const char *name, uint32_t serial)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_DOCUMENT,
		.serial = serial,
	};

	assert(snprintf(message.path, sizeof(message.path), "%s/%s", directory,
			name) < (int)sizeof(message.path));
	assert(fplinux_ui_session_send(capture->session, &message));
}

static void wait_centre(struct capture *capture, const char *label)
{
	uint64_t until = fplinux_ui_frame_now_ms() + 5000;

	do {
		pump(capture);
		if (!strcmp(capture->centre, label))
			return;
	} while (fplinux_ui_frame_now_ms() < until);
	fprintf(stderr, "expected centre %s, actual centre %s\n", label,
		capture->centre);
	assert(false);
}

static void wait_label(struct capture *capture, const char *text)
{
	uint64_t until = fplinux_ui_frame_now_ms() + 5000;

	do {
		pump(capture);
		if (has_label(capture, text))
			return;
	} while (fplinux_ui_frame_now_ms() < until);
	fprintf(stderr, "expected label %s, actual labels %s\n", text,
		capture->labels);
	assert(false);
}

static void wait_home_frame(struct capture *capture, const char *text,
			    int height, unsigned int previous_commits)
{
	uint64_t until = fplinux_ui_frame_now_ms() + 5000;

	do {
		pump(capture);
		if (capture->peer.width == capture->width &&
		    capture->peer.height == height &&
		    capture->peer.commits > previous_commits &&
		    !capture->peer.configure_pending &&
		    has_label(capture, text))
			return;
	} while (fplinux_ui_frame_now_ms() < until);
	fprintf(stderr, "home frame not presented at %dx%d; labels %s\n",
		capture->width, height, capture->labels);
	assert(false);
}

static void wait_labels(struct capture *capture, const char *labels)
{
	uint64_t until = fplinux_ui_frame_now_ms() + 5000;

	do {
		pump(capture);
		if (!strcmp(capture->labels, labels))
			return;
	} while (fplinux_ui_frame_now_ms() < until);
	fprintf(stderr, "expected labels %s, actual labels %s\n", labels,
		capture->labels);
	assert(false);
}

/* Counts the screens and legends that one user step shows. */
static void begin_recording(struct capture *capture)
{
	pump_for(capture, 100);
	capture->recording = true;
	capture->screens = capture->legends = 0;
}

/* Ends the recording of a step that showed this many changes. */
static void end_recording(struct capture *capture, unsigned int screens,
			  unsigned int legends)
{
	pump_for(capture, 100);
	capture->recording = false;
	if (capture->screens == screens && capture->legends == legends)
		return;
	fprintf(stderr, "expected %u screens and %u legends, saw %u and %u\n",
		screens, legends, capture->screens, capture->legends);
	assert(false);
}

static void create(const char *path)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);

	assert(fd >= 0 && close(fd) == 0);
}

static void decision(struct capture *capture, const char *locale)
{
	wait_centre(capture, !strcmp(locale, "ru") ? "Закрыть" : "Close");
}

static void assert_frame(struct capture *capture, uint16_t expected)
{
	int left = 0;

	pump_for(capture, 60);
	assert(capture->peer.width == capture->width &&
	       capture->peer.height == capture->height);
	assert(capture->peer.pixels[(capture->height / 2) * capture->width +
				    capture->width / 2] == expected);
	if (capture->width == 128)
		left = capture->height == 128 ? 16 : 4;
	else if (capture->width == 176)
		left = 5;
	else if (capture->width == 320)
		left = 70;
	const uint16_t *row =
		capture->peer.pixels + (capture->height / 2) * capture->width;
	assert(row[left] == expected);
	if (left)
		assert(row[left - 1] == 0xf7be && row[0] == 0xf7be);
}

static void open_pointer_settings(struct capture *capture, uint32_t serial,
				  bool program)
{
	const struct fplinux_ui_session_message activation = {
		.type = FPLINUX_UI_SESSION_ACTIVATION,
		.activation = FPLINUX_UI_SESSION_ACTIVATION_OPEN,
		.serial = serial,
	};

	assert(fplinux_ui_session_send(capture->session, &activation));
	wait_label(capture, "Continue");
	for (int row = 0; row < 3; ++row)
		press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_label(capture, "This program");
	if (!program)
		press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_label(capture, "Pointer");
}

static void resume_pointer_guest(struct capture *capture)
{
	press(capture, KEY_F14);
	press(capture, KEY_F14);
	wait_label(capture, "Continue");
	for (int row = 0; row < 3; ++row)
		press(capture, KEY_UP);
	press(capture, KEY_OK);

	uint64_t until = fplinux_ui_frame_now_ms() + 5000;
	do {
		pump(capture);
		if (capture->peer.height == capture->height &&
		    !capture->peer.configure_pending)
			return;
	} while (fplinux_ui_frame_now_ms() < until);
	assert(false);
}

static void pointer_settings(struct capture *capture, const char *directory)
{
	document(capture, directory, "first.vxp", 1);
	wait_result(capture, 1, FPLINUX_UI_DOCUMENT_ACCEPTED);
	press(capture, KEY_OK);
	press(capture, KEY_NUMERIC_POUND);
	press(capture, KEY_OK);

	/* An inherited Scale starts on the final Use default choice. */
	open_pointer_settings(capture, 6, true);
	press(capture, KEY_OK);
	wait_label(capture, "Integer");
	press(capture, KEY_UP);
	press(capture, KEY_OK);
	resume_pointer_guest(capture);
	press(capture, KEY_OK);

	/* The running program's explicit Off masks the global change. */
	open_pointer_settings(capture, 7, false);
	press(capture, KEY_DOWN);
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_label(capture, "On");
	press(capture, KEY_UP);
	press(capture, KEY_OK);
	resume_pointer_guest(capture);
	press(capture, KEY_OK);

	/* Setting On and then inheriting global Off changes the active mode. */
	open_pointer_settings(capture, 8, true);
	press(capture, KEY_DOWN);
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	wait_label(capture, "On");
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	press(capture, KEY_OK);
	wait_label(capture, "Use default");
	press(capture, KEY_DOWN);
	press(capture, KEY_OK);
	resume_pointer_guest(capture);
	press(capture, KEY_OK);
}

/* The editor keeps its legends from Replace until the new VXP's frame. */
static void replace_editor(struct capture *capture, const char *centre,
			   const char *right)
{
	begin_recording(capture);
	press(capture, KEY_OK);
	wait_result(capture, 3, FPLINUX_UI_DOCUMENT_ACCEPTED);
	assert_frame(capture, 0x001f);
	capture->recording = false;
	if (capture->legends && !strcmp(capture->first_centre, centre) &&
	    !strcmp(capture->first_right, right))
		return;
	fprintf(stderr, "expected editor legends %s/%s, saw %s/%s first\n",
		centre, right, capture->first_centre, capture->first_right);
	assert(false);
}

static void check_editor_action(struct capture *capture, const char *scenario,
				bool russian)
{
	const char *select = russian ? "Выбрать" : "Select";
	const char *cancel = russian ? "Отмена" : "Cancel";
	const char *done = russian ? "Готово" : "Done";
	const char *options = russian ? "Опции" : "Options";

	if (!strcmp(scenario, "edit-cancel")) {
		press(capture, KEY_F13);
		wait_centre(capture, select);
		wait_label(capture, cancel);
		press(capture, KEY_OK);
	} else if (!strcmp(scenario, "edit-delete")) {
		for (size_t i = 0; i < 3; ++i)
			press(capture, KEY_F14);
		assert(!strcmp(capture->left, options) &&
		       !strcmp(capture->centre, done) &&
		       !strcmp(capture->right, cancel));
		press(capture, KEY_OK);
	} else if (!strcmp(scenario, "edit-multiline")) {
		press(capture, KEY_NUMERIC_STAR);
		wait_centre(capture, russian ? "Вставить" : "Insert");
		assert(!capture->left[0] && !strcmp(capture->right, cancel));
		press(capture, KEY_F14);
		wait_centre(capture, russian ? "Строка" : "New line");
		press(capture, KEY_OK);
		press(capture, KEY_F13);
		wait_centre(capture, select);
		wait_label(capture, done);
		press(capture, KEY_OK);
	} else if (!strcmp(scenario, "edit-numeric-start")) {
		wait_label(capture, "123");
		press(capture, KEY_NUMERIC_2);
		press(capture, KEY_NUMERIC_POUND);
		wait_label(capture, "Абв");
		press(capture, KEY_NUMERIC_2);
		press(capture, KEY_OK);
	} else if (!strcmp(scenario, "edit-lowercase-start")) {
		wait_label(capture, "абв");
		press(capture, KEY_NUMERIC_2);
		press(capture, KEY_OK);
	} else {
		assert(!strcmp(scenario, "edit-readonly"));
		press(capture, KEY_OK);
	}
	assert_frame(capture, 0x001f);
}

static void first_guest_ui(struct capture *capture, const char *directory,
			   const char *locale, const char *scenario)
{
	const char *release = getenv("FPLINUX_MRE_ENGINE_RELEASE");
	bool selector = !strcmp(scenario, "selector");
	bool read_only = !strcmp(scenario, "edit-readonly");
	bool multiline = !strcmp(scenario, "edit-multiline");
	bool russian = !strcmp(locale, "ru");
	const char *options = russian ? "Опции" : "Options";
	const char *select = russian ? "Выбрать" : "Select";
	const char *cancel = russian ? "Отмена" : "Cancel";
	const char *clear = russian ? "Стереть" : "Clear";
	const char *done = russian ? "Готово" : "Done";
	const char *centre = done;
	const char *right = clear;
	char editor_centre[sizeof(capture->centre)];
	char editor_right[sizeof(capture->right)];
	char previous_left[sizeof(capture->left)];
	char previous_centre[sizeof(capture->centre)];
	char previous_right[sizeof(capture->right)];
	uint64_t until;
	unsigned int commits, softkey_messages;
	int fd;

	if (selector) {
		centre = select;
		right = cancel;
	} else if (read_only) {
		centre = russian ? "Закрыть" : "Close";
		right = cancel;
	} else if (multiline) {
		centre = russian ? "Строка" : "New line";
	}
	/* Hold both SHM buffers before the peer publishes its first guest UI. */
	capture->peer.release_frames = false;
	document(capture, directory, "first.vxp", 1);
	wait_result(capture, 1, FPLINUX_UI_DOCUMENT_WAIT);
	until = fplinux_ui_frame_now_ms() + 5000;
	while ((!capture->peer.held[0] || !capture->peer.held[1]) &&
	       fplinux_ui_frame_now_ms() < until)
		pump(capture);
	assert(capture->peer.held[0] && capture->peer.held[1]);
	pump_for(capture, 100);
	assert(capture->result.serial == 1 &&
	       capture->result.document_status == FPLINUX_UI_DOCUMENT_WAIT &&
	       !capture->accepted);
	commits = capture->peer.commits;
	softkey_messages = capture->softkey_messages;
	strcpy(previous_left, capture->left);
	strcpy(previous_centre, capture->centre);
	strcpy(previous_right, capture->right);
	fd = open(release, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	assert(fd >= 0 && close(fd) == 0);
	if (!strcmp(scenario, "malformed")) {
		wait_result(capture, 1, FPLINUX_UI_DOCUMENT_ERROR);
		assert(capture->result.document_error == EIO &&
		       !capture->accepted);
	} else {
		/* The guest UI is drawn; its legends wait for its commit. */
		wait_label(capture, selector ? "E:\\" : "Input expression");
		pump_for(capture, 100);
		if (capture->peer.commits != commits ||
		    capture->softkey_messages != softkey_messages ||
		    strcmp(capture->left, previous_left) ||
		    strcmp(capture->centre, previous_centre) ||
		    strcmp(capture->right, previous_right) ||
		    capture->result.document_status !=
			    FPLINUX_UI_DOCUMENT_WAIT ||
		    capture->accepted)
			fprintf(stderr,
				"before guest commit: commits %u/%u, softkeys %u/%u, status %d, accepted %u, legends [%s|%s|%s] expected [%s|%s|%s]\n",
				capture->peer.commits, commits,
				capture->softkey_messages, softkey_messages,
				capture->result.document_status,
				capture->accepted, capture->left,
				capture->centre, capture->right, previous_left,
				previous_centre, previous_right);
		assert(capture->peer.commits == commits &&
		       capture->softkey_messages == softkey_messages &&
		       !strcmp(capture->left, previous_left) &&
		       !strcmp(capture->centre, previous_centre) &&
		       !strcmp(capture->right, previous_right) &&
		       capture->result.document_status ==
			       FPLINUX_UI_DOCUMENT_WAIT &&
		       !capture->accepted);
	}
	capture->peer.release_frames = true;
	fplinux_ui_frame_release_buffers(&capture->peer);
	if (!strcmp(scenario, "malformed"))
		return;
	/*
	 * The legends follow the commit at once, while a queued commit cannot
	 * acknowledge the view before its Wayland sync.
	 */
	struct pollfd descriptor = { .fd = capture->session, .events = POLLIN };
	struct fplinux_ui_session_message legends;
	assert(poll(&descriptor, 1, 3000) == 1);
	assert(fplinux_ui_session_receive(capture->session, &legends) == 1 &&
	       legends.type == FPLINUX_UI_SESSION_SOFTKEYS);
	++capture->softkey_messages;
	strcpy(capture->left, legends.left);
	strcpy(capture->centre, legends.centre);
	strcpy(capture->right, legends.right);
	assert(!strcmp(capture->left, read_only ? "" : options));
	assert(!strcmp(capture->centre, centre));
	assert(!strcmp(capture->right, right));
	assert(poll(&descriptor, 1, 100) == 0);
	wait_result(capture, 1, FPLINUX_UI_DOCUMENT_ACCEPTED);
	assert(capture->peer.commits > commits && capture->accepted == 1);
	assert(capture->peer.width == capture->width &&
	       capture->peer.height < capture->height);
	if (!strncmp(scenario, "edit-", 5)) {
		check_editor_action(capture, scenario, russian);
		return;
	}
	if (!strncmp(scenario, "editor-", 7)) {
		if (strstr(scenario, "options")) {
			press(capture, KEY_F13);
			wait_centre(capture, select);
		}
		if (strstr(scenario, "end")) {
			const char *end = getenv("FPLINUX_MRE_ENGINE_END");
			int status;

			fd = open(end, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
				  0600);
			assert(fd >= 0 && close(fd) == 0);
			until = fplinux_ui_frame_now_ms() + 5000;
			while (!capture->exits &&
			       fplinux_ui_frame_now_ms() < until)
				pump(capture);
			assert(capture->exits == 1);
			/* The manager has not sent CLOSE yet; pending input must be harmless. */
			press(capture, KEY_F14);
			press(capture, KEY_NUMERIC_9);
			press(capture, KEY_OK);
			assert(waitpid(capture->application, &status,
				       WNOHANG) == 0);
			assert(capture->accepted == 1 && capture->results == 2);
		}
		return;
	}
	/* A second open reaches validation and consent while the modal stays live. */
	document(capture, directory, "invalid.vxp", 2);
	wait_result(capture, 2, FPLINUX_UI_DOCUMENT_ERROR);
	assert(capture->result.document_error == ENOEXEC);
	strcpy(editor_centre, capture->centre);
	strcpy(editor_right, capture->right);
	document(capture, directory, "second.vxp", 3);
	decision(capture, locale);
	if (!strcmp(scenario, "replace-editor")) {
		replace_editor(capture, editor_centre, editor_right);
		return;
	}
	press(capture, KEY_F14);
	wait_result(capture, 3, FPLINUX_UI_DOCUMENT_CANCELLED);
	assert(!strcmp(capture->left, options) &&
	       !strcmp(capture->centre, centre) &&
	       !strcmp(capture->right, right) && capture->accepted == 1);
	press(capture, selector ? KEY_F14 : KEY_OK);
	assert_frame(capture, 0x001f);
	assert(capture->accepted == 1);
}

static void wait_slow_open_alert(struct capture *capture)
{
	uint64_t until = fplinux_ui_frame_now_ms() + 5000;

	do {
		pump(capture);
		/* The labels and the session legends arrive independently. */
		if (has_label(capture, "slow.vxp") &&
		    has_label(capture, "Opening…") &&
		    !strcmp(capture->right, "Cancel"))
			return;
	} while (fplinux_ui_frame_now_ms() < until);
	fprintf(stderr,
		"expected slow-open alert; labels %s, right legend %s\n",
		capture->labels, capture->right);
	assert(false);
}

/*
 * Checking slow.vxp waits for the release file and its first frame for the
 * end file. Bounds leave room for a loaded host.
 */
static void slow_open(struct capture *capture, const char *directory)
{
	char before[sizeof(capture->labels)];
	uint64_t sent, shown;

	/* Cancel on the busy alert stops the check; the screen stays. */
	begin_recording(capture);
	strcpy(before, capture->labels);
	sent = fplinux_ui_frame_now_ms();
	document(capture, directory, "slow.vxp", 1);
	wait_slow_open_alert(capture);
	shown = fplinux_ui_frame_now_ms();
	assert(shown - sent >= 300);
	press(capture, KEY_F14);
	wait_result(capture, 1, FPLINUX_UI_DOCUMENT_CANCELLED);
	/* The alert stays long enough to be read, then the screen returns. */
	wait_labels(capture, before);
	assert(fplinux_ui_frame_now_ms() - shown >= 300);
	/* Cancel, once used, leaves the alert's legends until it goes. */
	end_recording(capture, 2, 3);

	/* Back before the alert stops it without one. */
	begin_recording(capture);
	document(capture, directory, "slow.vxp", 2);
	wait_result(capture, 2, FPLINUX_UI_DOCUMENT_WAIT);
	press(capture, KEY_F14);
	wait_result(capture, 2, FPLINUX_UI_DOCUMENT_CANCELLED);
	pump_for(capture, 700);
	end_recording(capture, 0, 0);

	/* One alert from the check until the engine's first frame. */
	begin_recording(capture);
	document(capture, directory, "slow.vxp", 3);
	wait_slow_open_alert(capture);
	create(getenv("FPLINUX_MRE_ENGINE_RELEASE"));
	pump_for(capture, 700);
	assert(has_label(capture, "slow.vxp") && capture->screens == 1);
	assert(capture->result.document_status == FPLINUX_UI_DOCUMENT_WAIT);
	create(getenv("FPLINUX_MRE_ENGINE_END"));
	wait_result(capture, 3, FPLINUX_UI_DOCUMENT_ACCEPTED);
	assert_frame(capture, 0x001f);
	end_recording(capture, 2, 2);
}

/*
 * failing.vxp fails once its first frame, which already ended the wait, is
 * acknowledged: the error, not the frame, follows the busy alert.
 */
static void failed_start(struct capture *capture, const char *directory)
{
	begin_recording(capture);
	document(capture, directory, "failing.vxp", 1);
	wait_label(capture, "failing.vxp");
	create(getenv("FPLINUX_MRE_ENGINE_RELEASE"));
	wait_result(capture, 1, FPLINUX_UI_DOCUMENT_ERROR);
	assert(capture->result.document_error == EIO);
	wait_label(capture, "Application error");
	end_recording(capture, 2, 2);
}

static void prepare_close(struct capture *capture, uint32_t serial)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_PREPARE_CLOSE,
		.serial = serial,
		.reason = "user",
	};
	uint64_t until = fplinux_ui_frame_now_ms() + 5000;

	capture->close_serial = serial;
	assert(fplinux_ui_session_send(capture->session, &message));
	do {
		pump(capture);
		if (capture->close_ready)
			return;
	} while (fplinux_ui_frame_now_ms() < until);
	fprintf(stderr, "no ready close reply for serial %u\n", serial);
	assert(false);
}

static void close_application(struct capture *capture, const char *session_path)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_CLOSE,
	};
	uint64_t until = fplinux_ui_frame_now_ms() + 5000;
	int status;
	pid_t ended;

	assert(fplinux_ui_session_send(capture->session, &message));
	do {
		fplinux_ui_frame_pump(&capture->peer);
		ended = waitpid(capture->application, &status, WNOHANG);
	} while (!ended && fplinux_ui_frame_now_ms() < until);
	assert(ended == capture->application && WIFEXITED(status) &&
	       WEXITSTATUS(status) == 0);
	close(capture->session);
	close(capture->listener);
	if (capture->frames)
		assert(fclose(capture->frames) == 0);
	fplinux_ui_frame_cleanup(&capture->peer);
	assert(unlink(session_path) == 0);
}

static unsigned int tick_count(char *last)
{
	const char *path = getenv("FPLINUX_MRE_TICK_RECORD");
	FILE *input = fopen(path, "r");
	unsigned int ticks = 0;
	int value;

	assert(input);
	*last = 0;
	while ((value = fgetc(input)) != EOF) {
		if (value == 'T')
			ticks++;
		if (value != '\n')
			*last = (char)value;
	}
	assert(!ferror(input) && fclose(input) == 0);
	return ticks;
}

static void assert_idle_tick(struct capture *capture)
{
	uint64_t until = fplinux_ui_frame_now_ms() + 5000;
	char last;
	unsigned int ticks;

	do {
		pump(capture);
		ticks = tick_count(&last);
	} while (last != 'P' && fplinux_ui_frame_now_ms() < until);
	assert(last == 'P');
	pump_for(capture, 150);
	assert(tick_count(&last) == ticks && last == 'P');
}

static pid_t read_idle_guest_pid(void)
{
	FILE *input = fopen(getenv("FPLINUX_MRE_ENGINE_RECORD"), "r");
	long pid;

	assert(input);
	assert(fscanf(input, "S P %ld", &pid) == 1 && pid > 0);
	assert(fclose(input) == 0);
	return (pid_t)pid;
}

static void wait_guest_reaped(struct capture *capture, pid_t pid)
{
	uint64_t until = fplinux_ui_frame_now_ms() + 5000;

	do {
		pump(capture);
		/* Signal 0 still finds an exited child until it is reaped. */
		if (kill(pid, 0) < 0) {
			assert(errno == ESRCH);
			return;
		}
	} while (fplinux_ui_frame_now_ms() < until);
	fprintf(stderr, "hidden guest %ld still present\n", (long)pid);
	assert(false);
}

static void idle_and_background_completion(struct capture *capture,
					   const char *directory)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_LIFECYCLE,
		.lifecycle = FPLINUX_UI_SESSION_BACKGROUND,
	};
	pid_t guest;

	assert_idle_tick(capture);
	document(capture, directory, "invalid.vxp", 1);
	wait_result(capture, 1, FPLINUX_UI_DOCUMENT_ERROR);
	assert(capture->result.document_error == ENOEXEC);
	assert_idle_tick(capture);
	document(capture, directory, "first.vxp", 2);
	wait_result(capture, 2, FPLINUX_UI_DOCUMENT_ACCEPTED);
	assert_frame(capture, 0x001f);
	guest = read_idle_guest_pid();
	assert(kill(guest, 0) == 0);
	assert(fplinux_ui_session_send(capture->session, &message));
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_VISIBILITY,
		.visible = false,
	};
	assert(fplinux_ui_session_send(capture->session, &message));
	/* The execution peer exits on hide and asks to retain its picture. */
	wait_guest_reaped(capture, guest);
	assert_idle_tick(capture);
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_LIFECYCLE,
		.lifecycle = FPLINUX_UI_SESSION_FOREGROUND,
	};
	assert(fplinux_ui_session_send(capture->session, &message));
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_VISIBILITY,
		.visible = true,
	};
	assert(fplinux_ui_session_send(capture->session, &message));
	message = (struct fplinux_ui_session_message){
		.type = FPLINUX_UI_SESSION_ACTIVATION,
		.activation = FPLINUX_UI_SESSION_ACTIVATION_RESUME,
		.serial = 5,
	};
	assert(fplinux_ui_session_send(capture->session, &message));
	assert_frame(capture, 0x001f);
	assert_idle_tick(capture);
	prepare_close(capture, 90);
	assert(capture->close_ready == 1 && !capture->close_waits);
}

int main(int argc, char **argv)
{
	struct capture capture = { 0 };
	struct fplinux_ui_session_message config = {
		.type = FPLINUX_UI_SESSION_CONFIG,
		.mode = FPLINUX_UI_SESSION_INTEGRATED,
	};
	int wayland[2], status;

	assert(argc == 8 || argc == 9);
	capture.width = config.screen_width = atoi(argv[5]);
	capture.height = config.screen_height = atoi(argv[6]);
	snprintf(config.locale, sizeof(config.locale), "%s", argv[7]);
	strcpy(config.input_locale, "en");
	if (argc == 9 && (!strcmp(argv[8], "edit-numeric-start") ||
			  !strcmp(argv[8], "edit-lowercase-start")))
		strcpy(config.input_locale, "ru");
	const struct fplinux_ui_profile_spec *profile = fplinux_ui_profile_spec(
		fplinux_ui_profile_for_screen(capture.width, capture.height));
	capture.listener = fplinux_ui_frame_listen_session(argv[3]);
	fplinux_ui_frame_socketpair(wayland);
	capture.application = fork();
	assert(capture.application >= 0);
	if (!capture.application) {
		close(capture.listener);
		close(wayland[0]);
		fplinux_ui_frame_client_environment(wayland[1], argv[3]);
		assert(setenv("HOME", argv[4], 1) == 0);
		assert(setenv("LANG", "en_US.UTF-8", 1) == 0);
		assert(unsetenv("LANGUAGE") == 0);
		execl(argv[1], argv[1], (char *)NULL);
		_exit(127);
	}
	close(wayland[1]);
	fplinux_ui_frame_init(&capture.peer, wayland[0], capture.width,
			      capture.height - profile->status_height -
				      profile->softkey_height,
			      argv[2]);
	capture.session = fplinux_ui_frame_accept_session(&capture.peer,
							  capture.listener);
	struct fplinux_ui_session_message hello =
		fplinux_ui_frame_wait_message(&capture.peer, capture.session);
	assert(hello.type == FPLINUX_UI_SESSION_HELLO &&
	       !strcmp(hello.app_id, "org.fplinux.mre"));
	assert(fplinux_ui_session_send(capture.session, &config));
	pump_for(&capture, 100);
	fplinux_ui_frame_focus_keyboard(&capture.peer.keyboards[1]);
	if (argc == 9) {
		if (!strcmp(argv[8], "recent-open") ||
		    !strcmp(argv[8], "recent-open-error")) {
			document(&capture, argv[4], "first.vxp", 1);
			wait_result(&capture, 1, FPLINUX_UI_DOCUMENT_ACCEPTED);
			if (!strcmp(argv[8], "recent-open-error"))
				wait_label(&capture, "Cannot save");
			else
				assert_frame(&capture, 0xf800);
		} else if (!strcmp(argv[8], "recent-remove-last")) {
			wait_centre(&capture, "Select");
			press(&capture, KEY_DOWN);
			press(&capture, KEY_OK);
			wait_centre(&capture, "");
			assert(!capture.left[0] &&
			       !strcmp(capture.right, "Back"));
			press(&capture, KEY_F13);
			assert(!capture.left[0] &&
			       !has_label(&capture, "Remove"));
			press(&capture, KEY_F14);
			document(&capture, argv[4], "first.vxp", 1);
			wait_result(&capture, 1, FPLINUX_UI_DOCUMENT_ACCEPTED);
			assert_frame(&capture, 0xf800);
			unsigned int previous_commits = capture.peer.commits;
			struct fplinux_ui_session_message activation = {
				.type = FPLINUX_UI_SESSION_ACTIVATION,
				.activation =
					FPLINUX_UI_SESSION_ACTIVATION_OPEN,
				.serial = 6,
			};
			assert(fplinux_ui_session_send(capture.session,
						       &activation));
			wait_home_frame(&capture, "Continue",
					capture.height -
						profile->status_height -
						profile->softkey_height,
					previous_commits);
			press(&capture, KEY_DOWN);
			press(&capture, KEY_DOWN);
			press(&capture, KEY_OK);
			wait_label(&capture, "first.vxp");
			wait_centre(&capture, "Select");
			assert(!strcmp(capture.left, "Options"));
			press(&capture, KEY_F13);
			wait_label(&capture, "Remove");
			press(&capture, KEY_OK);
			wait_centre(&capture, "");
			assert(!capture.left[0] &&
			       !strcmp(capture.right, "Back"));
			assert(!has_label(&capture, "first.vxp"));
			press(&capture, KEY_F13);
			assert(!capture.left[0] &&
			       !has_label(&capture, "Remove"));
		} else if (!strcmp(argv[8], "pointer-home")) {
			document(&capture, argv[4], "first.vxp", 1);
			wait_result(&capture, 1, FPLINUX_UI_DOCUMENT_ACCEPTED);
			press(&capture, KEY_RIGHT);
			fplinux_ui_frame_send_key(&capture.peer.keyboards[1],
						  KEY_OK, true);
			pump_for(&capture, 40);
			struct fplinux_ui_session_message visibility = {
				.type = FPLINUX_UI_SESSION_VISIBILITY,
				.visible = false,
			};
			assert(fplinux_ui_session_send(capture.session,
						       &visibility));
			pump_for(&capture, 40);
			unsigned int previous_commits = capture.peer.commits;
			struct fplinux_ui_session_message activation = {
				.type = FPLINUX_UI_SESSION_ACTIVATION,
				.activation =
					FPLINUX_UI_SESSION_ACTIVATION_OPEN,
				.serial = 6,
			};
			assert(fplinux_ui_session_send(capture.session,
						       &activation));
			visibility.visible = true;
			assert(fplinux_ui_session_send(capture.session,
						       &visibility));
			wait_home_frame(&capture, "Continue",
					capture.height -
						profile->status_height -
						profile->softkey_height,
					previous_commits);
			fplinux_ui_frame_send_key(&capture.peer.keyboards[1],
						  KEY_OK, false);
			pump_for(&capture, 40);
			previous_commits = capture.peer.commits;
			press(&capture, KEY_OK);
			uint64_t until = fplinux_ui_frame_now_ms() + 5000;
			while ((capture.peer.height != capture.height ||
				capture.peer.configure_pending ||
				capture.peer.commits <= previous_commits) &&
			       fplinux_ui_frame_now_ms() < until)
				pump(&capture);
			assert(capture.peer.height == capture.height &&
			       !capture.peer.configure_pending &&
			       capture.peer.commits > previous_commits);
			press(&capture, KEY_OK);
		} else if (!strcmp(argv[8], "pointer-settings")) {
			pointer_settings(&capture, argv[4]);
		} else if (!strcmp(argv[8], "rotation")) {
			document(&capture, argv[4], "first.vxp", 1);
			wait_result(&capture, 1, FPLINUX_UI_DOCUMENT_ACCEPTED);
			pump_for(&capture, 60);
			assert(capture.peer.pixels[(capture.height / 2) *
							   capture.width +
						   capture.width / 2] ==
			       0xf800);
			press(&capture, KEY_UP);
		} else if (!strcmp(argv[8], "idle-background"))
			idle_and_background_completion(&capture, argv[4]);
		else if (!strcmp(argv[8], "slow"))
			slow_open(&capture, argv[4]);
		else if (!strcmp(argv[8], "failed-start"))
			failed_start(&capture, argv[4]);
		else
			first_guest_ui(&capture, argv[4], argv[7], argv[8]);
		close_application(&capture, argv[3]);
		puts("mre-ui: first modal document lifecycle checked");
		return 0;
	}
	/* A quick open goes from the current screen straight to the frame. */
	begin_recording(&capture);
	document(&capture, argv[4], "first.vxp", 1);
	wait_result(&capture, 1, FPLINUX_UI_DOCUMENT_ACCEPTED);
	assert_frame(&capture, 0xf800);
	end_recording(&capture, 1, 1);
	press(&capture, KEY_OK);
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_LIFECYCLE,
		.lifecycle = FPLINUX_UI_SESSION_BACKGROUND,
	};
	assert(fplinux_ui_session_send(capture.session, &message));
	message.type = FPLINUX_UI_SESSION_VISIBILITY;
	message.visible = false;
	assert(fplinux_ui_session_send(capture.session, &message));
	pump_for(&capture, 60);
	assert(waitpid(capture.application, &status, WNOHANG) == 0);
	message.type = FPLINUX_UI_SESSION_LIFECYCLE;
	message.lifecycle = FPLINUX_UI_SESSION_FOREGROUND;
	assert(fplinux_ui_session_send(capture.session, &message));
	message.type = FPLINUX_UI_SESSION_VISIBILITY;
	message.visible = true;
	assert(fplinux_ui_session_send(capture.session, &message));
	message.type = FPLINUX_UI_SESSION_ACTIVATION;
	message.activation = FPLINUX_UI_SESSION_ACTIVATION_RESUME;
	message.serial = 5;
	assert(fplinux_ui_session_send(capture.session, &message));
	assert_frame(&capture, 0xf800);
	unsigned int previous_commits = capture.peer.commits;
	message.activation = FPLINUX_UI_SESSION_ACTIVATION_OPEN;
	message.serial = 6;
	assert(fplinux_ui_session_send(capture.session, &message));
	wait_home_frame(&capture,
			!strcmp(argv[7], "ru") ? "Продолжить" : "Continue",
			capture.height - profile->status_height -
				profile->softkey_height,
			previous_commits);
	press(&capture, KEY_OK);
	assert_frame(&capture, 0xf800);
	begin_recording(&capture);
	document(&capture, argv[4], "invalid.vxp", 2);
	wait_result(&capture, 2, FPLINUX_UI_DOCUMENT_ERROR);
	assert_frame(&capture, 0xf800);
	end_recording(&capture, 0, 0);
	document(&capture, argv[4], "second.vxp", 3);
	decision(&capture, argv[7]);
	assert(capture.result.serial != 3 ||
	       capture.result.document_status == FPLINUX_UI_DOCUMENT_WAIT);
	press(&capture, KEY_F14);
	wait_result(&capture, 3, FPLINUX_UI_DOCUMENT_CANCELLED);
	assert_frame(&capture, 0xf800);
	press(&capture, KEY_OK);
	/* The question follows the frame, and the new frame the question. */
	begin_recording(&capture);
	document(&capture, argv[4], "second.vxp", 4);
	decision(&capture, argv[7]);
	end_recording(&capture, 1, 1);
	begin_recording(&capture);
	press(&capture, KEY_OK);
	wait_result(&capture, 4, FPLINUX_UI_DOCUMENT_ACCEPTED);
	assert_frame(&capture, 0x001f);
	end_recording(&capture, 1, 1);
	prepare_close(&capture, 90);
	assert(capture.close_ready == 1 && !capture.close_waits &&
	       !capture.close_cancels);
	assert_frame(&capture, 0x001f);
	close_application(&capture, argv[3]);
	puts("mre-ui: first frame; retained Home/Resume; invalid preflight; cancel preserves guest; consent replaces; close ready");
	return 0;
}
