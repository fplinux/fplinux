/* SPDX-License-Identifier: LGPL-2.1-or-later */
#define _GNU_SOURCE
#include "fplinux-ui-session-internal.h"
#include "fplinux-ui-session-documents.h"
#include "fplinux-ui-session-scene.h"
#include "fplinux-ui-session-settings-wire.h"
#include "fplinux-ui-session-tasks-wire.h"
#include "fplinux-ui-session-wifi.h"
#include "fplinux-utf8.h"
#include "fplinux-clock-cbor.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <tinycbor/cbor.h>
#include <unistd.h>

#define SESSION_MAX_FDS 253

_Static_assert(FPLINUX_UI_SESSION_SSH_REQUEST == 51 &&
		       FPLINUX_UI_SESSION_SSH_STATE == 52 &&
		       FPLINUX_UI_SESSION_STANDBY == 53 &&
		       FPLINUX_UI_SESSION_FILE_JOB == 54 &&
		       FPLINUX_UI_SESSION_STANDBY_PREPARE == 55,
	       "Session CBOR tags must match the schema");
_Static_assert(FPLINUX_UI_SESSION_CLOCK_REPLY == 56,
	       "Clock reply must not overlap the SSH tags");
_Static_assert(FPLINUX_UI_SESSION_MODEM == 57,
	       "Modem status must follow the clock reply tag");
static const char *const message_names[] = {
	[FPLINUX_UI_SESSION_HELLO] = "HELLO",
	[FPLINUX_UI_SESSION_READY] = "READY",
	[FPLINUX_UI_SESSION_LAUNCH] = "LAUNCH",
	[FPLINUX_UI_SESSION_TITLE] = "TITLE",
	[FPLINUX_UI_SESSION_SOFTKEYS] = "SOFTKEYS",
	[FPLINUX_UI_SESSION_HOME] = "HOME",
	[FPLINUX_UI_SESSION_EXIT] = "EXIT",
	[FPLINUX_UI_SESSION_SELECT] = "SELECT",
	[FPLINUX_UI_SESSION_CONFIG] = "CONFIG",
	[FPLINUX_UI_SESSION_ACTIVE] = "ACTIVE",
	[FPLINUX_UI_SESSION_CLOSE] = "CLOSE",
	[FPLINUX_UI_SESSION_ERROR] = "ERROR",
	[FPLINUX_UI_SESSION_VISIBILITY] = "VISIBILITY",
	[FPLINUX_UI_SESSION_KEEP_SCREEN_ON] = "KEEP_SCREEN_ON",
	[FPLINUX_UI_SESSION_SETTING] = "SETTING",
	[FPLINUX_UI_SESSION_DISMISS] = "DISMISS",
	[FPLINUX_UI_SESSION_MODE] = "MODE",
	[FPLINUX_UI_SESSION_ACTIVE_ACK] = "ACTIVE_ACK",
	[FPLINUX_UI_SESSION_CANCEL] = "CANCEL",
	[FPLINUX_UI_SESSION_BUSY] = "BUSY",
	[FPLINUX_UI_SESSION_LIFECYCLE] = "LIFECYCLE",
	[FPLINUX_UI_SESSION_TASKS] = "TASKS",
	[FPLINUX_UI_SESSION_ACTIVATE] = "ACTIVATE",
	[FPLINUX_UI_SESSION_CLOSE_TASK] = "CLOSE_TASK",
	[FPLINUX_UI_SESSION_REDRAW_ACK] = "REDRAW_ACK",
	[FPLINUX_UI_SESSION_CLOCK] = "clock",
	[FPLINUX_UI_SESSION_VIBRATE] = "VIBRATE",
	[FPLINUX_UI_SESSION_PREPARE_CLOSE] = "PREPARE_CLOSE",
	[FPLINUX_UI_SESSION_CLOSE_REPLY] = "CLOSE_REPLY",
	[FPLINUX_UI_SESSION_CLOSE_ACK] = "CLOSE_ACK",
	[FPLINUX_UI_SESSION_ACTIVATION] = "ACTIVATION",
	[FPLINUX_UI_SESSION_ACTIVATION_ACK] = "ACTIVATION_ACK",
	[FPLINUX_UI_SESSION_OPEN_FILE] = "OPEN_FILE",
	[FPLINUX_UI_SESSION_DOCUMENT_CHOICES] = "DOCUMENT_CHOICES",
	[FPLINUX_UI_SESSION_DOCUMENT_CHOICE] = "DOCUMENT_CHOICE",
	[FPLINUX_UI_SESSION_DOCUMENT] = "DOCUMENT",
	[FPLINUX_UI_SESSION_DOCUMENT_RESULT] = "DOCUMENT_RESULT",
	[FPLINUX_UI_SESSION_STORAGE_REQUEST] = "STORAGE_REQUEST",
	[FPLINUX_UI_SESSION_STORAGE_RESULT] = "STORAGE_RESULT",
	[FPLINUX_UI_SESSION_SYSTEM_LEVELS] = "SYSTEM_LEVELS",
	[FPLINUX_UI_SESSION_LIGHT_EFFECT] = "LIGHT_EFFECT",
	[FPLINUX_UI_SESSION_WIFI_REQUEST] = "WIFI_REQUEST",
	[FPLINUX_UI_SESSION_WIFI_STATE] = "WIFI_STATE",
	[FPLINUX_UI_SESSION_WIFI_RESULT] = "WIFI_RESULT",
	[FPLINUX_UI_SESSION_WIFI_STATUS] = "WIFI_STATUS",
	[FPLINUX_UI_SESSION_BLUETOOTH_READY] = "BLUETOOTH_READY",
	[FPLINUX_UI_SESSION_BLUETOOTH_ACTION] = "BLUETOOTH_ACTION",
	[FPLINUX_UI_SESSION_BLUETOOTH_SEND] = "BLUETOOTH_SEND",
	[FPLINUX_UI_SESSION_BACK_KEEP_RUNNING] = "BACK_KEEP_RUNNING",
	[FPLINUX_UI_SESSION_BLUETOOTH_POWER] = "BLUETOOTH_POWER",
	[FPLINUX_UI_SESSION_BLUETOOTH_POWER_STATUS] = "BLUETOOTH_POWER_STATUS",
	[FPLINUX_UI_SESSION_SSH_REQUEST] = "SSH_REQUEST",
	[FPLINUX_UI_SESSION_SSH_STATE] = "SSH_STATE",
	[FPLINUX_UI_SESSION_STANDBY] = "STANDBY",
	[FPLINUX_UI_SESSION_FILE_JOB] = "FILE_JOB",
	[FPLINUX_UI_SESSION_STANDBY_PREPARE] = "STANDBY_PREPARE",
	[FPLINUX_UI_SESSION_CLOCK_REPLY] = "CLOCK_REPLY",
	[FPLINUX_UI_SESSION_MODEM] = "MODEM",
};
static const char *const bluetooth_actions[] = { "accept", "decline", "hide",
						 "cancel", "close",   "open",
						 "folder" };

int fplinux_ui_session_document_path_error(const char *path)
{
	char copy[FPLINUX_UI_SESSION_PATH_BYTES];
	const unsigned char *cursor, *end;
	char *save = NULL, *component;
	uint32_t scalar;
	int directory, error = 0;

	if (!path || path[0] != '/' || strlen(path) >= sizeof(copy))
		return EINVAL;
	cursor = (const unsigned char *)path;
	end = cursor + strlen(path);
	while (cursor != end)
		if (!fplinux_utf8_next(&cursor, end, &scalar))
			return EILSEQ;
	strcpy(copy, path);
	directory = open("/", O_PATH | O_DIRECTORY | O_CLOEXEC);
	if (directory < 0)
		return errno;
	component = strtok_r(copy, "/", &save);
	if (!component)
		error = EISDIR;
	while (component && !error) {
		char *next = strtok_r(NULL, "/", &save);
		struct stat status;
		int fd;

		if (!strcmp(component, ".") || !strcmp(component, "..")) {
			error = EINVAL;
			break;
		}
		fd = openat(directory, component,
			    O_PATH | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0) {
			error = errno;
			break;
		}
		if (fstat(fd, &status) < 0)
			error = errno;
		else if (S_ISLNK(status.st_mode))
			error = ELOOP;
		else if (next && !S_ISDIR(status.st_mode))
			error = ENOTDIR;
		else if (!next && !S_ISREG(status.st_mode))
			error = S_ISDIR(status.st_mode) ? EISDIR : ENOTSUP;
		close(directory);
		directory = fd;
		component = next;
	}
	close(directory);
	return error;
}

bool fplinux_ui_session_vibrate_valid(
	const struct fplinux_ui_session_message *message)
{
	const unsigned int *pattern = message->pattern;
	unsigned int count = message->pattern_count;
	unsigned int last_pulse, pause;

	if (message->type != FPLINUX_UI_SESSION_VIBRATE ||
	    count > FPLINUX_UI_SESSION_PATTERN)
		return false;
	if (!count)
		return !message->repeat;
	if (count < 2 || pattern[0] > 60000)
		return false;
	for (unsigned int i = 1; i < count; ++i) {
		bool pulse = i % 2;
		unsigned int min = pulse ? 50 : i + 1 < count ? 100 : 0;
		unsigned int max = pulse ? 3000 : 60000;

		if (pattern[i] < min || pattern[i] > max)
			return false;
	}
	if (!message->repeat)
		return true;
	last_pulse = count % 2 ? count - 2 : count - 1;
	pause = pattern[0] + (count % 2 ? pattern[count - 1] : 0);
	if (pause)
		return pause >= 100;
	return last_pulse > 1 && pattern[last_pulse] + pattern[1] <= 3000;
}

bool fplinux_ui_session_light_effect_valid(
	const struct fplinux_ui_light_effect *effect)
{
	unsigned int mask = FPLINUX_UI_LIGHT_SCREEN | FPLINUX_UI_LIGHT_KEYPAD;

	return effect && !(effect->resources & ~mask) &&
	       (effect->resources & FPLINUX_UI_LIGHT_SCREEN ?
			effect->display_level >= 1 &&
				effect->display_level <= 10 :
			!effect->display_level) &&
	       ((effect->resources & FPLINUX_UI_LIGHT_KEYPAD) ||
		!effect->keypad_on);
}

static bool text_valid(const char *text, size_t capacity)
{
	size_t length = strnlen(text, capacity);
	const unsigned char *p = (const unsigned char *)text;
	const unsigned char *end = p + length;
	uint32_t scalar;

	if (length == capacity)
		return false;
	while (p != end)
		if (!fplinux_utf8_next(&p, end, &scalar) || scalar < 0x20 ||
		    scalar == 0x7f)
			return false;
	return true;
}

static bool ssh_valid(const struct fplinux_ui_session_message *m)
{
	if (m->type == FPLINUX_UI_SESSION_SSH_REQUEST) {
		const struct fplinux_ui_ssh_request *r = &m->ssh_request;
		bool credential = r->action == FPLINUX_UI_SSH_SET_PASSWORD ||
				  r->action == FPLINUX_UI_SSH_SET_KEY;

		return m->serial &&
		       (unsigned int)r->action <= FPLINUX_UI_SSH_SET_ROOT &&
		       (unsigned int)r->auth <= FPLINUX_UI_SSH_EITHER &&
		       !!r->value[0] == credential &&
		       (!r->root || credential) &&
		       text_valid(r->value, sizeof(r->value)) &&
		       (r->action != FPLINUX_UI_SSH_SET_PASSWORD ||
			strlen(r->value) < FPLINUX_UI_SSH_PASSWORD_BYTES);
	}
	const struct fplinux_ui_ssh_state *s = &m->ssh_state;
	struct in_addr address;

	return (unsigned int)s->auth <= FPLINUX_UI_SSH_EITHER &&
	       s->error >= 0 && s->request_error >= 0 &&
	       (!s->request_error || m->serial) &&
	       text_valid(s->address, sizeof(s->address)) &&
	       text_valid(s->fingerprint, sizeof(s->fingerprint)) &&
	       (s->listening ?
			s->available && s->wifi_available && s->enabled &&
				inet_pton(AF_INET, s->address, &address) == 1 :
			!s->address[0]);
}

static bool put_text(CborEncoder *e, const char *text, size_t capacity)
{
	return text_valid(text, capacity) &&
	       cbor_encode_text_stringz(e, text) == CborNoError;
}

static bool get_uint(CborValue *v, uint64_t max, uint64_t *out)
{
	return cbor_value_is_unsigned_integer(v) &&
	       cbor_value_get_uint64(v, out) == CborNoError && *out <= max &&
	       cbor_value_advance_fixed(v) == CborNoError;
}

static bool get_bool(CborValue *v, bool *out)
{
	return cbor_value_is_boolean(v) &&
	       cbor_value_get_boolean(v, out) == CborNoError &&
	       cbor_value_advance_fixed(v) == CborNoError;
}

static bool get_text(CborValue *v, char *text, size_t capacity)
{
	CborValue next;
	size_t size = capacity;

	if (!cbor_value_is_text_string(v) || !cbor_value_is_length_known(v) ||
	    cbor_value_copy_text_string(v, text, &size, &next) != CborNoError ||
	    size >= capacity || memchr(text, 0, size))
		return false;
	text[size] = 0;
	if (!text_valid(text, capacity))
		return false;
	*v = next;
	return true;
}

static void scene_from_message(struct fplinux_launcher_scene *scene,
			       const struct fplinux_ui_session_message *m)
{
	memset(scene, 0, sizeof(*scene));
	scene->serial = m->serial;
	scene->token = m->token;
	scene->display = m->display;
	scene->theme = m->theme;
	scene->launcher_view = m->launcher_view;
	scene->launcher_catalogue = m->launcher_catalogue;
	scene->locked = m->locked;
	scene->enabled = m->enabled;
	scene->tasks_view = m->tasks_view;
#define COPY_SCENE_FIELD(field) \
	memcpy(scene->field, m->field, sizeof(scene->field))
	COPY_SCENE_FIELD(app_id);
	COPY_SCENE_FIELD(active_id);
	COPY_SCENE_FIELD(selected_id);
	COPY_SCENE_FIELD(title);
	COPY_SCENE_FIELD(left);
	COPY_SCENE_FIELD(centre);
	COPY_SCENE_FIELD(right);
	COPY_SCENE_FIELD(reason);
	COPY_SCENE_FIELD(notice);
	COPY_SCENE_FIELD(locale);
	COPY_SCENE_FIELD(input_locale);
#undef COPY_SCENE_FIELD
	scene->status_bar = m->status_bar;
	scene->clock_presentation = m->clock_presentation;
	scene->bluetooth_prompt = m->bluetooth_prompt;
	scene->ring = m->clock_ring;
	scene->modem = m->modem;
}

static void message_from_scene(struct fplinux_ui_session_message *m,
			       const struct fplinux_launcher_scene *scene)
{
	m->serial = scene->serial;
	m->token = scene->token;
	m->display = scene->display;
	m->theme = scene->theme;
	m->launcher_view = scene->launcher_view;
	m->launcher_catalogue = scene->launcher_catalogue;
	m->locked = scene->locked;
	m->enabled = scene->enabled;
	m->tasks_view = scene->tasks_view;
#define COPY_MESSAGE_FIELD(field) \
	memcpy(m->field, scene->field, sizeof(m->field))
	COPY_MESSAGE_FIELD(app_id);
	COPY_MESSAGE_FIELD(active_id);
	COPY_MESSAGE_FIELD(selected_id);
	COPY_MESSAGE_FIELD(title);
	COPY_MESSAGE_FIELD(left);
	COPY_MESSAGE_FIELD(centre);
	COPY_MESSAGE_FIELD(right);
	COPY_MESSAGE_FIELD(reason);
	COPY_MESSAGE_FIELD(notice);
	COPY_MESSAGE_FIELD(locale);
	COPY_MESSAGE_FIELD(input_locale);
#undef COPY_MESSAGE_FIELD
	m->status_bar = scene->status_bar;
	m->clock_presentation = scene->clock_presentation;
	m->bluetooth_prompt = scene->bluetooth_prompt;
	m->clock_ring = scene->ring;
	m->modem = scene->modem;
}

static bool encode_ssh(CborEncoder *e,
		       const struct fplinux_ui_session_message *m)
{
	if (!ssh_valid(m) || cbor_encode_uint(e, m->serial) != CborNoError)
		return false;
	if (m->type == FPLINUX_UI_SESSION_SSH_REQUEST) {
		const struct fplinux_ui_ssh_request *r = &m->ssh_request;

		return cbor_encode_uint(e, r->action) == CborNoError &&
		       cbor_encode_uint(e, r->auth) == CborNoError &&
		       cbor_encode_boolean(e, r->enabled) == CborNoError &&
		       cbor_encode_boolean(e, r->root) == CborNoError &&
		       put_text(e, r->value, sizeof(r->value));
	}
	const struct fplinux_ui_ssh_state *s = &m->ssh_state;

	return cbor_encode_uint(e, s->auth) == CborNoError &&
	       cbor_encode_uint(e, s->error) == CborNoError &&
	       cbor_encode_uint(e, s->request_error) == CborNoError &&
	       cbor_encode_boolean(e, s->available) == CborNoError &&
	       cbor_encode_boolean(e, s->wifi_available) == CborNoError &&
	       cbor_encode_boolean(e, s->enabled) == CborNoError &&
	       cbor_encode_boolean(e, s->listening) == CborNoError &&
	       cbor_encode_boolean(e, s->allow_root) == CborNoError &&
	       cbor_encode_boolean(e, s->has_password) == CborNoError &&
	       cbor_encode_boolean(e, s->has_key) == CborNoError &&
	       cbor_encode_boolean(e, s->root_has_password) == CborNoError &&
	       cbor_encode_boolean(e, s->root_has_key) == CborNoError &&
	       put_text(e, s->address, sizeof(s->address)) &&
	       put_text(e, s->fingerprint, sizeof(s->fingerprint));
}

static bool decode_ssh(CborValue *v, struct fplinux_ui_session_message *m)
{
	uint64_t serial, auth, action, error, request_error;

	if (!get_uint(v, UINT32_MAX, &serial))
		return false;
	m->serial = serial;
	if (m->type == FPLINUX_UI_SESSION_SSH_REQUEST) {
		struct fplinux_ui_ssh_request *r = &m->ssh_request;

		if (!get_uint(v, FPLINUX_UI_SSH_SET_ROOT, &action) ||
		    !get_uint(v, FPLINUX_UI_SSH_EITHER, &auth) ||
		    !get_bool(v, &r->enabled) || !get_bool(v, &r->root) ||
		    !get_text(v, r->value, sizeof(r->value)))
			return false;
		r->action = action;
		r->auth = auth;
	} else {
		struct fplinux_ui_ssh_state *s = &m->ssh_state;

		if (!get_uint(v, FPLINUX_UI_SSH_EITHER, &auth) ||
		    !get_uint(v, INT_MAX, &error) ||
		    !get_uint(v, INT_MAX, &request_error) ||
		    !get_bool(v, &s->available) ||
		    !get_bool(v, &s->wifi_available) ||
		    !get_bool(v, &s->enabled) || !get_bool(v, &s->listening) ||
		    !get_bool(v, &s->allow_root) ||
		    !get_bool(v, &s->has_password) ||
		    !get_bool(v, &s->has_key) ||
		    !get_bool(v, &s->root_has_password) ||
		    !get_bool(v, &s->root_has_key) ||
		    !get_text(v, s->address, sizeof(s->address)) ||
		    !get_text(v, s->fingerprint, sizeof(s->fingerprint)))
			return false;
		s->auth = auth;
		s->error = error;
		s->request_error = request_error;
	}
	return ssh_valid(m);
}

static size_t packet_fields(enum fplinux_ui_session_message_type type)
{
	switch (type) {
	case FPLINUX_UI_SESSION_READY:
	case FPLINUX_UI_SESSION_HOME:
	case FPLINUX_UI_SESSION_CANCEL:
	case FPLINUX_UI_SESSION_BACK_KEEP_RUNNING:
		return 1;
	case FPLINUX_UI_SESSION_HELLO:
	case FPLINUX_UI_SESSION_TITLE:
	case FPLINUX_UI_SESSION_CLOSE:
	case FPLINUX_UI_SESSION_DISMISS:
	case FPLINUX_UI_SESSION_EXIT:
	case FPLINUX_UI_SESSION_VISIBILITY:
	case FPLINUX_UI_SESSION_KEEP_SCREEN_ON:
	case FPLINUX_UI_SESSION_MODE:
	case FPLINUX_UI_SESSION_LIFECYCLE:
	case FPLINUX_UI_SESSION_BLUETOOTH_READY:
	case FPLINUX_UI_SESSION_ACTIVE_ACK:
	case FPLINUX_UI_SESSION_REDRAW_ACK:
	case FPLINUX_UI_SESSION_CLOSE_ACK:
	case FPLINUX_UI_SESSION_ACTIVATION_ACK:
	case FPLINUX_UI_SESSION_STANDBY:
	case FPLINUX_UI_SESSION_STANDBY_PREPARE:
	case FPLINUX_UI_SESSION_FILE_JOB:
	case FPLINUX_UI_SESSION_CONFIG:
	case FPLINUX_UI_SESSION_ACTIVE:
	case FPLINUX_UI_SESSION_ERROR:
	case FPLINUX_UI_SESSION_SETTING:
	case FPLINUX_UI_SESSION_SYSTEM_LEVELS:
	case FPLINUX_UI_SESSION_TASKS:
	case FPLINUX_UI_SESSION_LAUNCH:
	case FPLINUX_UI_SESSION_OPEN_FILE:
	case FPLINUX_UI_SESSION_DOCUMENT:
	case FPLINUX_UI_SESSION_BLUETOOTH_SEND:
	case FPLINUX_UI_SESSION_DOCUMENT_CHOICES:
	case FPLINUX_UI_SESSION_DOCUMENT_CHOICE:
	case FPLINUX_UI_SESSION_STORAGE_REQUEST:
	case FPLINUX_UI_SESSION_STORAGE_RESULT:
	case FPLINUX_UI_SESSION_WIFI_REQUEST:
	case FPLINUX_UI_SESSION_WIFI_STATE:
	case FPLINUX_UI_SESSION_WIFI_RESULT:
	case FPLINUX_UI_SESSION_WIFI_STATUS:
		return 2;
	case FPLINUX_UI_SESSION_BUSY:
	case FPLINUX_UI_SESSION_PREPARE_CLOSE:
	case FPLINUX_UI_SESSION_CLOSE_REPLY:
	case FPLINUX_UI_SESSION_ACTIVATION:
	case FPLINUX_UI_SESSION_ACTIVATE:
	case FPLINUX_UI_SESSION_CLOSE_TASK:
	case FPLINUX_UI_SESSION_BLUETOOTH_POWER:
	case FPLINUX_UI_SESSION_BLUETOOTH_ACTION:
	case FPLINUX_UI_SESSION_VIBRATE:
	case FPLINUX_UI_SESSION_CLOCK:
	case FPLINUX_UI_SESSION_MODEM:
		return 3;
	case FPLINUX_UI_SESSION_DOCUMENT_RESULT:
		return 4;
	case FPLINUX_UI_SESSION_SOFTKEYS:
	case FPLINUX_UI_SESSION_SELECT:
	case FPLINUX_UI_SESSION_LIGHT_EFFECT:
		return 5;
	case FPLINUX_UI_SESSION_SSH_REQUEST:
		return 7;
	case FPLINUX_UI_SESSION_SSH_STATE:
		return 16;
	case FPLINUX_UI_SESSION_CLOCK_REPLY:
		/* The reply shape depends on the kind and is checked separately. */
		return 4;
	case FPLINUX_UI_SESSION_BLUETOOTH_POWER_STATUS:
		return 8;
	default:
		return 0;
	}
}

static bool modem_valid(const struct fplinux_ui_session_modem *modem)
{
	return modem->signal >= -1 && modem->signal <= 5 &&
	       text_valid(modem->operator_name, sizeof(modem->operator_name));
}

static bool encode_payload(CborEncoder *e,
			   const struct fplinux_ui_session_message *m)
{
	switch (m->type) {
	case FPLINUX_UI_SESSION_READY:
	case FPLINUX_UI_SESSION_HOME:
	case FPLINUX_UI_SESSION_CANCEL:
	case FPLINUX_UI_SESSION_BACK_KEEP_RUNNING:
		return true;
	case FPLINUX_UI_SESSION_HELLO:
		return put_text(e, m->app_id, sizeof(m->app_id));
	case FPLINUX_UI_SESSION_TITLE:
		return put_text(e, m->title, sizeof(m->title));
	case FPLINUX_UI_SESSION_CLOSE:
		return put_text(e, m->reason, sizeof(m->reason));
	case FPLINUX_UI_SESSION_DISMISS:
		return put_text(e, m->notice, sizeof(m->notice));
	case FPLINUX_UI_SESSION_EXIT:
		return cbor_encode_uint(e, m->serial) == CborNoError;
	case FPLINUX_UI_SESSION_VISIBILITY:
		return cbor_encode_boolean(e, m->visible) == CborNoError;
	case FPLINUX_UI_SESSION_KEEP_SCREEN_ON:
	case FPLINUX_UI_SESSION_BLUETOOTH_READY:
		return cbor_encode_boolean(e, m->enabled) == CborNoError;
	case FPLINUX_UI_SESSION_MODE:
		return (unsigned int)m->mode <= FPLINUX_UI_SESSION_FULLSCREEN &&
		       cbor_encode_uint(e, m->mode) == CborNoError;
	case FPLINUX_UI_SESSION_LIFECYCLE:
		return (unsigned int)m->lifecycle <=
			       FPLINUX_UI_SESSION_CLOSING &&
		       cbor_encode_uint(e, m->lifecycle) == CborNoError;
	case FPLINUX_UI_SESSION_BUSY:
		return cbor_encode_boolean(e, m->enabled) == CborNoError &&
		       put_text(e, m->title, sizeof(m->title));
	case FPLINUX_UI_SESSION_SOFTKEYS:
		return cbor_encode_boolean(e, m->visible) == CborNoError &&
		       put_text(e, m->left, sizeof(m->left)) &&
		       put_text(e, m->centre, sizeof(m->centre)) &&
		       put_text(e, m->right, sizeof(m->right));
	case FPLINUX_UI_SESSION_PREPARE_CLOSE:
		return m->serial &&
		       cbor_encode_uint(e, m->serial) == CborNoError &&
		       put_text(e, m->reason, sizeof(m->reason));
	case FPLINUX_UI_SESSION_CLOSE_REPLY:
		return m->serial && !m->value[0] &&
		       m->close_response >= FPLINUX_UI_SESSION_CLOSE_READY &&
		       m->close_response <= FPLINUX_UI_SESSION_CLOSE_WAIT &&
		       cbor_encode_uint(e, m->serial) == CborNoError &&
		       cbor_encode_uint(e, m->close_response) == CborNoError;
	case FPLINUX_UI_SESSION_ACTIVATION:
		return m->serial &&
		       (unsigned int)m->activation <=
			       FPLINUX_UI_SESSION_ACTIVATION_RESUME &&
		       cbor_encode_uint(e, m->serial) == CborNoError &&
		       cbor_encode_uint(e, m->activation) == CborNoError;
	case FPLINUX_UI_SESSION_ACTIVATE:
	case FPLINUX_UI_SESSION_CLOSE_TASK:
		return m->token && put_text(e, m->app_id, sizeof(m->app_id)) &&
		       m->app_id[0] &&
		       strspn(m->app_id,
			      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") ==
			       strlen(m->app_id) &&
		       cbor_encode_uint(e, m->token) == CborNoError;
	case FPLINUX_UI_SESSION_BLUETOOTH_POWER:
		return m->serial &&
		       cbor_encode_uint(e, m->serial) == CborNoError &&
		       cbor_encode_boolean(e, m->enabled) == CborNoError;
	case FPLINUX_UI_SESSION_BLUETOOTH_ACTION:
		if (!text_valid(m->value, sizeof(m->value)))
			return false;
		for (size_t i = 0; i < sizeof(bluetooth_actions) /
					       sizeof(bluetooth_actions[0]);
		     ++i)
			if (!strcmp(m->value, bluetooth_actions[i]))
				return m->serial &&
				       cbor_encode_uint(e, m->serial) ==
					       CborNoError &&
				       cbor_encode_uint(e, i + 1) ==
					       CborNoError;
		return false;
	case FPLINUX_UI_SESSION_BLUETOOTH_POWER_STATUS: {
		const struct fplinux_ui_bluetooth_power_status *s =
			&m->bluetooth_power;

		return s->error >= 0 &&
		       (unsigned int)s->phase <=
			       FPLINUX_UI_BLUETOOTH_POWER_STOPPING &&
		       (s->available || (!s->powered && !s->phase)) &&
		       cbor_encode_uint(e, m->serial) == CborNoError &&
		       cbor_encode_boolean(e, s->available) == CborNoError &&
		       cbor_encode_boolean(e, s->powered) == CborNoError &&
		       cbor_encode_boolean(e, s->requested) == CborNoError &&
		       cbor_encode_uint(e, s->phase) == CborNoError &&
		       cbor_encode_uint(e, s->error) == CborNoError &&
		       cbor_encode_uint(e, s->visibility_deadline_ms) ==
			       CborNoError;
	}
	case FPLINUX_UI_SESSION_VIBRATE: {
		CborEncoder pattern;

		if (!fplinux_ui_session_vibrate_valid(m) ||
		    cbor_encoder_create_array(e, &pattern, m->pattern_count) !=
			    CborNoError)
			return false;
		for (unsigned int i = 0; i < m->pattern_count; ++i)
			if (cbor_encode_uint(&pattern, m->pattern[i]) !=
			    CborNoError)
				return false;
		return cbor_encoder_close_container_checked(e, &pattern) ==
			       CborNoError &&
		       cbor_encode_boolean(e, m->repeat) == CborNoError;
	}
	case FPLINUX_UI_SESSION_LIGHT_EFFECT:
		return m->serial &&
		       fplinux_ui_session_light_effect_valid(
			       &m->light_effect) &&
		       cbor_encode_uint(e, m->serial) == CborNoError &&
		       cbor_encode_uint(e, m->light_effect.resources) ==
			       CborNoError &&
		       cbor_encode_uint(e, m->light_effect.display_level) ==
			       CborNoError &&
		       cbor_encode_boolean(e, m->light_effect.keypad_on) ==
			       CborNoError;
	case FPLINUX_UI_SESSION_SELECT:
		return !m->name[0] && !m->value[0] &&
		       (unsigned int)m->launcher_view <=
			       FPLINUX_UI_LAUNCHER_VIEW_QUICK_SETTINGS &&
		       (unsigned int)m->launcher_catalogue <=
			       FPLINUX_UI_LAUNCHER_CATALOGUE_LIST &&
		       (m->launcher_view <=
				FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE ||
			(!m->launcher_catalogue && !m->selected_id[0])) &&
		       cbor_encode_uint(e, m->launcher_view) == CborNoError &&
		       cbor_encode_uint(e, m->launcher_catalogue) ==
			       CborNoError &&
		       put_text(e, m->selected_id, sizeof(m->selected_id)) &&
		       cbor_encode_boolean(e, m->enabled) == CborNoError;
	case FPLINUX_UI_SESSION_DOCUMENT_RESULT:
		return m->serial &&
		       (unsigned int)m->document_status <=
			       FPLINUX_UI_DOCUMENT_RESTART_REQUIRED &&
		       m->document_error >= 0 &&
		       ((m->document_status == FPLINUX_UI_DOCUMENT_ERROR) ==
			(m->document_error > 0)) &&
		       cbor_encode_uint(e, m->serial) == CborNoError &&
		       cbor_encode_uint(e, m->document_status) == CborNoError &&
		       cbor_encode_uint(e, m->document_error) == CborNoError;
	case FPLINUX_UI_SESSION_ACTIVE_ACK:
	case FPLINUX_UI_SESSION_REDRAW_ACK:
	case FPLINUX_UI_SESSION_CLOSE_ACK:
	case FPLINUX_UI_SESSION_ACTIVATION_ACK:
	case FPLINUX_UI_SESSION_STANDBY:
	case FPLINUX_UI_SESSION_STANDBY_PREPARE:
		return m->serial &&
		       cbor_encode_uint(e, m->serial) == CborNoError;
	case FPLINUX_UI_SESSION_FILE_JOB:
		return cbor_encode_boolean(e, m->enabled) == CborNoError;
	case FPLINUX_UI_SESSION_SSH_REQUEST:
	case FPLINUX_UI_SESSION_SSH_STATE:
		return encode_ssh(e, m);
	case FPLINUX_UI_SESSION_CONFIG:
	case FPLINUX_UI_SESSION_ERROR:
	case FPLINUX_UI_SESSION_SETTING:
	case FPLINUX_UI_SESSION_SYSTEM_LEVELS:
		return fplinux_ui_session_settings_encode(e, m);
	case FPLINUX_UI_SESSION_ACTIVE: {
		struct fplinux_launcher_scene scene;

		scene_from_message(&scene, m);
		return fplinux_ui_session_scene_encode(e, &scene);
	}
	case FPLINUX_UI_SESSION_CLOCK:
		return m->serial &&
		       cbor_encode_uint(e, m->serial) == CborNoError &&
		       clock_cbor_request_encode_item(e, &m->clock_request);
	case FPLINUX_UI_SESSION_MODEM:
		return modem_valid(&m->modem) &&
		       cbor_encode_int(e, m->modem.signal) == CborNoError &&
		       put_text(e, m->modem.operator_name,
				sizeof(m->modem.operator_name));
	case FPLINUX_UI_SESSION_CLOCK_REPLY: {
		const struct fplinux_ui_session_clock_reply *r =
			&m->clock_reply;

		if (!m->serial ||
		    (unsigned int)r->operation >
			    CLOCK_REQUEST_ALARM_CANCEL_SNOOZE ||
		    (unsigned int)r->kind > FPLINUX_UI_CLOCK_UNAVAILABLE ||
		    cbor_encode_uint(e, m->serial) != CborNoError ||
		    cbor_encode_uint(e, r->operation) != CborNoError ||
		    cbor_encode_uint(e, r->kind) != CborNoError)
			return false;
		if (r->kind == FPLINUX_UI_CLOCK_UNAVAILABLE)
			return true;
		if (r->kind == FPLINUX_UI_CLOCK_SNAPSHOT)
			return clock_cbor_snapshot_encode_item(e, &r->snapshot,
							       &r->result);
		return (r->operation == CLOCK_REQUEST_DISMISS ||
			r->operation == CLOCK_REQUEST_SNOOZE) &&
		       (unsigned int)r->status <= CLOCK_STORAGE_ERROR &&
		       cbor_encode_uint(e, r->status) == CborNoError &&
		       clock_cbor_ring_encode_item(e, &r->ring);
	}
	case FPLINUX_UI_SESSION_TASKS:
		return fplinux_ui_session_tasks_encode(e, m);
	case FPLINUX_UI_SESSION_LAUNCH:
		return fplinux_ui_session_launch_encode(e, m);
	case FPLINUX_UI_SESSION_OPEN_FILE:
	case FPLINUX_UI_SESSION_DOCUMENT:
		return fplinux_ui_session_document_path_encode(
			e, m->serial, m->document_origin, m->path);
	case FPLINUX_UI_SESSION_BLUETOOTH_SEND:
		return fplinux_ui_session_document_path_encode(e, m->serial, 0,
							       m->path);
	case FPLINUX_UI_SESSION_DOCUMENT_CHOICES: {
		struct fplinux_ui_session_document_choices choices = {
			.request_id = m->serial,
			.count = m->document_choice_count
		};
		if (choices.count > FPLINUX_UI_SESSION_DOCUMENT_CHOICE_MAX)
			return false;
		memcpy(choices.choices, m->document_choices,
		       choices.count * sizeof(choices.choices[0]));
		return fplinux_ui_session_document_choices_encode(e, &choices);
	}
	case FPLINUX_UI_SESSION_DOCUMENT_CHOICE:
		return fplinux_ui_session_document_choice_encode(e, m->serial,
								 m->app_id);
	case FPLINUX_UI_SESSION_STORAGE_REQUEST: {
		struct fplinux_ui_session_storage_request request = {
			.request_id = m->serial,
			.operation = m->volume_operation,
			.volume_id = m->volume_id
		};
		return fplinux_ui_session_storage_request_encode(e, &request);
	}
	case FPLINUX_UI_SESSION_STORAGE_RESULT:
		return m->serial == m->volume_result.request_id &&
		       fplinux_ui_session_storage_result_encode(
			       e, &m->volume_result);
	case FPLINUX_UI_SESSION_WIFI_REQUEST:
		return fplinux_ui_session_wifi_request_encode(e, m->serial,
							      &m->wifi_request);
	case FPLINUX_UI_SESSION_WIFI_STATE:
		return fplinux_ui_session_wifi_state_encode(e, &m->wifi_state);
	case FPLINUX_UI_SESSION_WIFI_RESULT:
		return fplinux_ui_session_wifi_result_encode(e, m->serial,
							     m->wifi_result);
	case FPLINUX_UI_SESSION_WIFI_STATUS:
		return fplinux_ui_session_wifi_status_encode(e,
							     &m->wifi_status);
	default:
		return false;
	}
}

static bool decode_payload(CborValue *v, struct fplinux_ui_session_message *m)
{
	uint64_t number, other;

	switch (m->type) {
	case FPLINUX_UI_SESSION_READY:
	case FPLINUX_UI_SESSION_HOME:
	case FPLINUX_UI_SESSION_CANCEL:
	case FPLINUX_UI_SESSION_BACK_KEEP_RUNNING:
		return true;
	case FPLINUX_UI_SESSION_HELLO:
		return get_text(v, m->app_id, sizeof(m->app_id));
	case FPLINUX_UI_SESSION_TITLE:
		return get_text(v, m->title, sizeof(m->title));
	case FPLINUX_UI_SESSION_CLOSE:
		return get_text(v, m->reason, sizeof(m->reason));
	case FPLINUX_UI_SESSION_DISMISS:
		return get_text(v, m->notice, sizeof(m->notice));
	case FPLINUX_UI_SESSION_VISIBILITY:
		return get_bool(v, &m->visible);
	case FPLINUX_UI_SESSION_KEEP_SCREEN_ON:
	case FPLINUX_UI_SESSION_BLUETOOTH_READY:
		return get_bool(v, &m->enabled);
	case FPLINUX_UI_SESSION_MODE:
		if (!get_uint(v, FPLINUX_UI_SESSION_FULLSCREEN, &number))
			return false;
		m->mode = number;
		return true;
	case FPLINUX_UI_SESSION_LIFECYCLE:
		if (!get_uint(v, FPLINUX_UI_SESSION_CLOSING, &number))
			return false;
		m->lifecycle = number;
		return true;
	case FPLINUX_UI_SESSION_BUSY:
		return get_bool(v, &m->enabled) &&
		       get_text(v, m->title, sizeof(m->title));
	case FPLINUX_UI_SESSION_SOFTKEYS:
		return get_bool(v, &m->visible) &&
		       get_text(v, m->left, sizeof(m->left)) &&
		       get_text(v, m->centre, sizeof(m->centre)) &&
		       get_text(v, m->right, sizeof(m->right));
	case FPLINUX_UI_SESSION_PREPARE_CLOSE:
		if (!get_uint(v, UINT32_MAX, &number) || !number ||
		    !get_text(v, m->reason, sizeof(m->reason)))
			return false;
		m->serial = number;
		return true;
	case FPLINUX_UI_SESSION_CLOSE_REPLY:
		if (!get_uint(v, UINT32_MAX, &number) || !number ||
		    !get_uint(v, FPLINUX_UI_SESSION_CLOSE_WAIT, &other) ||
		    other < FPLINUX_UI_SESSION_CLOSE_READY)
			return false;
		m->serial = number;
		m->close_response = other;
		return true;
	case FPLINUX_UI_SESSION_ACTIVATION:
		if (!get_uint(v, UINT32_MAX, &number) || !number ||
		    !get_uint(v, FPLINUX_UI_SESSION_ACTIVATION_RESUME, &other))
			return false;
		m->serial = number;
		m->activation = other;
		return true;
	case FPLINUX_UI_SESSION_ACTIVATE:
	case FPLINUX_UI_SESSION_CLOSE_TASK:
		if (!get_text(v, m->app_id, sizeof(m->app_id)) ||
		    !m->app_id[0] ||
		    strspn(m->app_id,
			   "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") !=
			    strlen(m->app_id) ||
		    !get_uint(v, UINT32_MAX, &number) || !number)
			return false;
		m->token = number;
		return true;
	case FPLINUX_UI_SESSION_BLUETOOTH_POWER:
		if (!get_uint(v, UINT32_MAX, &number) || !number ||
		    !get_bool(v, &m->enabled))
			return false;
		m->serial = number;
		return true;
	case FPLINUX_UI_SESSION_BLUETOOTH_ACTION:
		if (!get_uint(v, UINT32_MAX, &number) || !number ||
		    !get_uint(v,
			      sizeof(bluetooth_actions) /
				      sizeof(bluetooth_actions[0]),
			      &other) ||
		    !other)
			return false;
		m->serial = number;
		strcpy(m->value, bluetooth_actions[other - 1]);
		return true;
	case FPLINUX_UI_SESSION_BLUETOOTH_POWER_STATUS: {
		struct fplinux_ui_bluetooth_power_status *s =
			&m->bluetooth_power;
		uint64_t phase, error;

		if (!get_uint(v, UINT32_MAX, &number) ||
		    !get_bool(v, &s->available) || !get_bool(v, &s->powered) ||
		    !get_bool(v, &s->requested) ||
		    !get_uint(v, FPLINUX_UI_BLUETOOTH_POWER_STOPPING, &phase) ||
		    !get_uint(v, INT_MAX, &error) ||
		    !get_uint(v, UINT64_MAX, &s->visibility_deadline_ms) ||
		    (!s->available && (s->powered || phase)))
			return false;
		m->serial = number;
		s->phase = phase;
		s->error = error;
		return true;
	}
	case FPLINUX_UI_SESSION_VIBRATE: {
		CborValue pattern;
		size_t count;

		if (!cbor_value_is_array(v) ||
		    cbor_value_get_array_length(v, &count) != CborNoError ||
		    count > FPLINUX_UI_SESSION_PATTERN ||
		    cbor_value_enter_container(v, &pattern) != CborNoError)
			return false;
		for (size_t i = 0; i < count; ++i) {
			if (!get_uint(&pattern, UINT_MAX, &number))
				return false;
			m->pattern[i] = number;
		}
		m->pattern_count = count;
		return cbor_value_at_end(&pattern) &&
		       cbor_value_leave_container(v, &pattern) == CborNoError &&
		       get_bool(v, &m->repeat) &&
		       fplinux_ui_session_vibrate_valid(m);
	}
	case FPLINUX_UI_SESSION_LIGHT_EFFECT: {
		uint64_t level;

		if (!get_uint(v, UINT32_MAX, &number) || !number ||
		    !get_uint(v, UINT_MAX, &other) ||
		    !get_uint(v, UINT_MAX, &level) ||
		    !get_bool(v, &m->light_effect.keypad_on))
			return false;
		m->serial = number;
		m->light_effect.resources = other;
		m->light_effect.display_level = level;
		return fplinux_ui_session_light_effect_valid(&m->light_effect);
	}
	case FPLINUX_UI_SESSION_SELECT:
		if (!get_uint(v, FPLINUX_UI_LAUNCHER_VIEW_QUICK_SETTINGS,
			      &number) ||
		    !get_uint(v, FPLINUX_UI_LAUNCHER_CATALOGUE_LIST, &other) ||
		    !get_text(v, m->selected_id, sizeof(m->selected_id)) ||
		    !get_bool(v, &m->enabled))
			return false;
		m->launcher_view = number;
		m->launcher_catalogue = other;
		return number <= FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE ||
		       (!other && !m->selected_id[0]);
	case FPLINUX_UI_SESSION_DOCUMENT_RESULT: {
		uint64_t error;

		if (!get_uint(v, UINT32_MAX, &number) || !number ||
		    !get_uint(v, FPLINUX_UI_DOCUMENT_RESTART_REQUIRED,
			      &other) ||
		    !get_uint(v, INT_MAX, &error) ||
		    ((other == FPLINUX_UI_DOCUMENT_ERROR) != (error > 0)))
			return false;
		m->serial = number;
		m->document_status = other;
		m->document_error = error;
		return true;
	}
	case FPLINUX_UI_SESSION_EXIT:
	case FPLINUX_UI_SESSION_ACTIVE_ACK:
	case FPLINUX_UI_SESSION_REDRAW_ACK:
	case FPLINUX_UI_SESSION_CLOSE_ACK:
	case FPLINUX_UI_SESSION_ACTIVATION_ACK:
	case FPLINUX_UI_SESSION_STANDBY:
	case FPLINUX_UI_SESSION_STANDBY_PREPARE:
		if (!get_uint(v, UINT32_MAX, &number) ||
		    (!number && m->type != FPLINUX_UI_SESSION_EXIT))
			return false;
		m->serial = number;
		return true;
	case FPLINUX_UI_SESSION_FILE_JOB:
		return get_bool(v, &m->enabled);
	case FPLINUX_UI_SESSION_SSH_REQUEST:
	case FPLINUX_UI_SESSION_SSH_STATE:
		return decode_ssh(v, m);
	case FPLINUX_UI_SESSION_CONFIG:
	case FPLINUX_UI_SESSION_ERROR:
	case FPLINUX_UI_SESSION_SETTING:
	case FPLINUX_UI_SESSION_SYSTEM_LEVELS:
		return fplinux_ui_session_settings_decode(v, m);
	case FPLINUX_UI_SESSION_ACTIVE: {
		struct fplinux_launcher_scene scene;

		if (!fplinux_ui_session_scene_decode(v, &scene))
			return false;
		message_from_scene(m, &scene);
		return true;
	}
	case FPLINUX_UI_SESSION_CLOCK:
		if (!get_uint(v, UINT32_MAX, &number) || !number)
			return false;
		m->serial = number;
		return clock_cbor_request_decode_item(v, &m->clock_request);
	case FPLINUX_UI_SESSION_MODEM: {
		int64_t signal;

		if (!cbor_value_is_integer(v) ||
		    cbor_value_get_int64_checked(v, &signal) != CborNoError ||
		    signal < -1 || signal > 5 ||
		    cbor_value_advance_fixed(v) != CborNoError)
			return false;
		m->modem.signal = (int)signal;
		return get_text(v, m->modem.operator_name,
				sizeof(m->modem.operator_name)) &&
		       modem_valid(&m->modem);
	}
	case FPLINUX_UI_SESSION_CLOCK_REPLY: {
		struct fplinux_ui_session_clock_reply *r = &m->clock_reply;
		uint64_t kind, status;

		if (!get_uint(v, UINT32_MAX, &number) || !number ||
		    !get_uint(v, CLOCK_REQUEST_ALARM_CANCEL_SNOOZE, &other) ||
		    !get_uint(v, FPLINUX_UI_CLOCK_UNAVAILABLE, &kind))
			return false;
		m->serial = number;
		r->operation = other;
		r->kind = kind;
		if (kind == FPLINUX_UI_CLOCK_UNAVAILABLE)
			return true;
		if (kind == FPLINUX_UI_CLOCK_SNAPSHOT)
			return clock_cbor_snapshot_decode_item(v, &r->snapshot,
							       &r->result);
		if ((other != CLOCK_REQUEST_DISMISS &&
		     other != CLOCK_REQUEST_SNOOZE) ||
		    !get_uint(v, CLOCK_STORAGE_ERROR, &status))
			return false;
		r->status = status;
		return clock_cbor_ring_decode_item(v, &r->ring);
	}
	case FPLINUX_UI_SESSION_TASKS:
		return fplinux_ui_session_tasks_decode(v, m);
	case FPLINUX_UI_SESSION_LAUNCH:
		return fplinux_ui_session_launch_decode(v, m);
	case FPLINUX_UI_SESSION_OPEN_FILE:
	case FPLINUX_UI_SESSION_DOCUMENT:
		return fplinux_ui_session_document_path_decode(
			v, &m->serial, &m->document_origin, m->path);
	case FPLINUX_UI_SESSION_BLUETOOTH_SEND:
		if (!fplinux_ui_session_document_path_decode(
			    v, &m->serial, &m->document_origin, m->path))
			return false;
		return m->document_origin == 0;
	case FPLINUX_UI_SESSION_DOCUMENT_CHOICES: {
		struct fplinux_ui_session_document_choices choices;

		if (!fplinux_ui_session_document_choices_decode(v, &choices))
			return false;
		m->serial = choices.request_id;
		m->document_choice_count = choices.count;
		memcpy(m->document_choices, choices.choices,
		       choices.count * sizeof(choices.choices[0]));
		return true;
	}
	case FPLINUX_UI_SESSION_DOCUMENT_CHOICE:
		return fplinux_ui_session_document_choice_decode(v, &m->serial,
								 m->app_id);
	case FPLINUX_UI_SESSION_STORAGE_REQUEST: {
		struct fplinux_ui_session_storage_request request;

		if (!fplinux_ui_session_storage_request_decode(v, &request))
			return false;
		m->serial = request.request_id;
		m->volume_operation = request.operation;
		m->volume_id = request.volume_id;
		return true;
	}
	case FPLINUX_UI_SESSION_STORAGE_RESULT:
		if (!fplinux_ui_session_storage_result_decode(
			    v, &m->volume_result))
			return false;
		m->serial = m->volume_result.request_id;
		return true;
	case FPLINUX_UI_SESSION_WIFI_REQUEST:
		return fplinux_ui_session_wifi_request_decode(v, &m->serial,
							      &m->wifi_request);
	case FPLINUX_UI_SESSION_WIFI_STATE:
		return fplinux_ui_session_wifi_state_decode(v, &m->wifi_state);
	case FPLINUX_UI_SESSION_WIFI_RESULT:
		return fplinux_ui_session_wifi_result_decode(v, &m->serial,
							     &m->wifi_result);
	case FPLINUX_UI_SESSION_WIFI_STATUS:
		return fplinux_ui_session_wifi_status_decode(v,
							     &m->wifi_status);
	default:
		return false;
	}
}

bool fplinux_ui_session_send(int fd,
			     const struct fplinux_ui_session_message *message)
{
	uint8_t packet[FPLINUX_UI_SESSION_PACKET_BYTES];
	union {
		struct cmsghdr alignment;
		char bytes[CMSG_SPACE(sizeof(int))];
	} control = { 0 };
	struct iovec iov = { .iov_base = packet };
	struct msghdr header = { .msg_iov = &iov, .msg_iovlen = 1 };
	CborEncoder encoder, fields;
	size_t count = packet_fields(message->type);
	ssize_t sent;
	int error;
	bool valid;

	if (message->type == FPLINUX_UI_SESSION_CLOCK_REPLY) {
		if (message->clock_reply.kind == FPLINUX_UI_CLOCK_SNAPSHOT)
			count = 5;
		else if (message->clock_reply.kind == FPLINUX_UI_CLOCK_RING)
			count = 6;
	}
	cbor_encoder_init(&encoder, packet, sizeof(packet), 0);
	valid = count &&
		(message->type == FPLINUX_UI_SESSION_CONFIG ||
		 (!message->audio && !message->background_audio &&
		  !message->vibration && !message->standby &&
		  !message->audio_available && !message->light_effects)) &&
		(message->type == FPLINUX_UI_SESSION_CONFIG ||
		 message->type == FPLINUX_UI_SESSION_ACTIVE ||
		 !message->input_locale[0]) &&
		(message->type == FPLINUX_UI_SESSION_VIBRATE ||
		 (!message->pattern_count && !message->repeat)) &&
		(!message->has_frame ||
		 (message->type == FPLINUX_UI_SESSION_LAUNCH &&
		  message->frame_fd >= 0)) &&
		cbor_encoder_create_array(&encoder, &fields, count) ==
			CborNoError &&
		cbor_encode_uint(&fields, message->type) == CborNoError &&
		encode_payload(&fields, message) &&
		cbor_encoder_close_container_checked(&encoder, &fields) ==
			CborNoError;
	if (!valid) {
		explicit_bzero(packet, sizeof(packet));
		errno = EINVAL;
		return false;
	}
	iov.iov_len = cbor_encoder_get_buffer_size(&encoder, packet);
	if (message->has_frame) {
		struct cmsghdr *cmsg;

		header.msg_control = control.bytes;
		header.msg_controllen = sizeof(control.bytes);
		cmsg = CMSG_FIRSTHDR(&header);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(cmsg), &message->frame_fd, sizeof(int));
	}
	do {
		sent = sendmsg(fd, &header, MSG_NOSIGNAL);
	} while (sent < 0 && errno == EINTR);
	error = sent < 0 ? errno : EIO;
	explicit_bzero(packet, sizeof(packet));
	if (sent >= 0 && (size_t)sent == iov.iov_len)
		return true;
	/* Without a retransmission queue, a lost update invalidates the stream. */
	fprintf(stderr,
		"fplinux-ui: control send failed (%s): %s; disconnecting\n",
		message_names[message->type], strerror(error));
	shutdown(fd, SHUT_RDWR);
	errno = error;
	return false;
}

int fplinux_ui_session_receive(int fd,
			       struct fplinux_ui_session_message *message)
{
	uint8_t packet[FPLINUX_UI_SESSION_PACKET_BYTES];
	union {
		struct cmsghdr alignment;
		char bytes[CMSG_SPACE(SESSION_MAX_FDS * sizeof(int))];
	} control;
	struct iovec iov = { .iov_base = packet, .iov_len = sizeof(packet) };
	struct msghdr header;
	struct fplinux_ui_session_message decoded = { 0 };
	CborParser parser;
	CborValue array, fields;
	uint64_t type;
	size_t count;
	ssize_t received;
	int frame_fd = -1;
	int frame_flags;
	unsigned int fd_count = 0;
	bool valid = true;

	decoded.modem.signal = -1;
	do {
		memset(&header, 0, sizeof(header));
		header.msg_iov = &iov;
		header.msg_iovlen = 1;
		header.msg_control = control.bytes;
		header.msg_controllen = sizeof(control.bytes);
		received = recvmsg(fd, &header, MSG_TRUNC | MSG_CMSG_CLOEXEC);
	} while (received < 0 && errno == EINTR);
	if (received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
		return 0;
	if (received < 0)
		return -1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
	for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&header); cmsg;
	     cmsg = CMSG_NXTHDR(&header, cmsg)) {
		size_t available = (char *)header.msg_control +
				   header.msg_controllen - (char *)cmsg;
		size_t bytes;

		if (cmsg->cmsg_len < CMSG_LEN(0) ||
		    cmsg->cmsg_len > available) {
			valid = false;
			break;
		}
		if (cmsg->cmsg_level != SOL_SOCKET ||
		    cmsg->cmsg_type != SCM_RIGHTS) {
			valid = false;
			continue;
		}
		bytes = cmsg->cmsg_len - CMSG_LEN(0);
		if (!bytes || bytes % sizeof(int))
			valid = false;
		for (size_t i = 0; i + sizeof(int) <= bytes; i += sizeof(int)) {
			int attached;

			memcpy(&attached, (char *)CMSG_DATA(cmsg) + i,
			       sizeof(attached));
			++fd_count;
			if (frame_fd < 0)
				frame_fd = attached;
			else
				close(attached);
		}
	}
#pragma GCC diagnostic pop
	frame_flags = fd_count ? fcntl(frame_fd, F_GETFD) : 0;
	valid = valid && received > 0 && (size_t)received < sizeof(packet) &&
		!(header.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) &&
		fd_count <= 1 &&
		(!fd_count ||
		 (frame_flags >= 0 && (frame_flags & FD_CLOEXEC))) &&
		cbor_parser_init(packet, received, 0, &parser, &array) ==
			CborNoError &&
		cbor_value_is_array(&array) &&
		cbor_value_get_array_length(&array, &count) == CborNoError &&
		cbor_value_enter_container(&array, &fields) == CborNoError &&
		get_uint(&fields, FPLINUX_UI_SESSION_CLOCK_REPLY, &type);
	if (valid) {
		decoded.type = type;
		valid = (decoded.type == FPLINUX_UI_SESSION_CLOCK_REPLY ?
				 (count >= 4 && count <= 6) :
				 packet_fields(decoded.type) == count &&
					 count) &&
			decode_payload(&fields, &decoded) &&
			cbor_value_at_end(&fields) &&
			cbor_value_leave_container(&array, &fields) ==
				CborNoError &&
			cbor_value_get_next_byte(&array) == packet + received &&
			(decoded.type == FPLINUX_UI_SESSION_LAUNCH ?
				 decoded.has_frame == (frame_fd >= 0) :
				 frame_fd < 0);
	}
	explicit_bzero(packet, sizeof(packet));
	if (!valid) {
		if (frame_fd >= 0)
			close(frame_fd);
		message->has_frame = false;
		message->frame_fd = -1;
		explicit_bzero(&decoded, sizeof(decoded));
		errno = EPROTO;
		return -1;
	}
	if (frame_fd >= 0)
		decoded.frame_fd = frame_fd;
	*message = decoded;
	explicit_bzero(&decoded, sizeof(decoded));
	return 1;
}

int fplinux_ui_session_connect_at(const char *path, const char *app_id)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	struct fplinux_ui_session_message hello = {
		.type = FPLINUX_UI_SESSION_HELLO
	};
	int fd, flags, error;

	if (strlen(path) >= sizeof(address.sun_path) ||
	    strlen(app_id) >= sizeof(hello.app_id)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	strcpy(address.sun_path, path);
	strcpy(hello.app_id, app_id);
	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	if (connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0 ||
	    !fplinux_ui_session_send(fd, &hello))
		goto fail;
	flags = fcntl(fd, F_GETFL);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
		goto fail;
	return fd;
fail:
	error = errno;
	close(fd);
	errno = error;
	return -1;
}

int fplinux_ui_session_connect(const char *app_id)
{
	const char *path = getenv("FPLINUX_UI_SESSION_SOCKET");

	return fplinux_ui_session_connect_at(
		path && path[0] ? path : FPLINUX_UI_SESSION_SOCKET, app_id);
}
