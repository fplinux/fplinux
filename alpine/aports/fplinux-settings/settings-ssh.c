/* SPDX-License-Identifier: GPL-2.0-only */
#define _DEFAULT_SOURCE
#include "settings-ssh.h"

#include <fplinux/fplinux-files-browse.h>
#include <fplinux/fplinux-ui-file-picker.h>
#include <fplinux/fplinux-ui-screen.h>
#include <fplinux/fplinux-ui-session.h>
#include <fplinux/fplinux-ui-text.h>
#include <fplinux/fplinux-ui.h>
#include <errno.h>
#include <fcntl.h>
#include <libintl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define _(text) gettext(text)
#define PUBLIC_KEY_FILE_BYTES 4096

enum command {
	COMMAND_BACK,
	COMMAND_POWER,
	COMMAND_PASSWORD,
	COMMAND_KEY,
	COMMAND_ROOT,
	COMMAND_ROOT_PASSWORD,
	COMMAND_ROOT_KEY,
	COMMAND_SAVE,
};

enum detail_item {
	DETAIL_STATUS,
	DETAIL_NOTICE,
	DETAIL_POWER,
	DETAIL_AUTH,
	DETAIL_PASSWORD,
	DETAIL_KEY,
	DETAIL_ROOT,
	DETAIL_ROOT_PASSWORD,
	DETAIL_ROOT_KEY,
	DETAIL_ADDRESS,
	DETAIL_FINGERPRINT,
	DETAIL_COUNT,
};

struct fplinux_settings_ssh {
	struct fplinux_ui *ui;
	struct fplinux_ui_screen *details;
	struct fplinux_ui_screen *password_form;
	struct fplinux_ui_file_picker *picker;
	size_t items[DETAIL_COUNT];
	size_t password_item;
	size_t password_notice;
	bool password_protected;
	bool editing_root;
	bool known;
	struct fplinux_ui_ssh_state state;
	const char *notice;
	int notice_error;
	uint32_t serial;
	uint32_t pending;
	enum fplinux_ui_ssh_action action;
};

static const enum fplinux_ui_ssh_auth auth_modes[] = {
	FPLINUX_UI_SSH_PASSWORD,
	FPLINUX_UI_SSH_KEY,
	FPLINUX_UI_SSH_EITHER,
};

static size_t auth_index(enum fplinux_ui_ssh_auth auth)
{
	for (size_t i = 0; i < sizeof(auth_modes) / sizeof(auth_modes[0]); ++i)
		if (auth_modes[i] == auth)
			return i;
	return 0;
}

static const char *missing_credentials(const struct fplinux_ui_ssh_state *state)
{
	bool password = state->has_password ||
			(state->allow_root && state->root_has_password);
	bool key = state->has_key || (state->allow_root && state->root_has_key);

	switch (state->auth) {
	case FPLINUX_UI_SSH_PASSWORD:
		return password ? NULL :
				  _("Set a password to allow SSH access.");
	case FPLINUX_UI_SSH_KEY:
		return key ? NULL : _("Add a public key to allow SSH access.");
	case FPLINUX_UI_SSH_EITHER:
		return password || key ?
			       NULL :
			       _("Set a password or add a public key.");
	}
	return NULL;
}

static const char *status_text(const struct fplinux_settings_ssh *ssh,
			       const char *missing)
{
	const struct fplinux_ui_ssh_state *state = &ssh->state;

	if (!ssh->known)
		return ssh->notice ? _("Unavailable") : _("Checking…");
	if (!state->wifi_available)
		return _("Unavailable");
	if (state->listening)
		return _("Available");
	if (!state->enabled)
		return _("Disabled");
	if (state->error && !missing)
		return _("Error");
	if (missing)
		return _("Credentials required");
	return _("Waiting for Wi-Fi");
}

static void form_action(struct fplinux_ui_screen *form, size_t item, int id,
			const char *label)
{
	fplinux_ui_form_add_item_command(form, item,
					 &(const struct fplinux_ui_command){
						 .id = id,
						 .type = FPLINUX_UI_COMMAND_OK,
						 .label = label,
					 });
}

static void refresh(struct fplinux_settings_ssh *ssh)
{
	struct fplinux_ui_screen *form = ssh->details;
	const struct fplinux_ui_ssh_state *state = &ssh->state;
	const size_t *items = ssh->items;
	const char *missing =
		state->wifi_available ? missing_credentials(state) : NULL;
	const char *notice = ssh->notice ? ssh->notice : missing;
	int error = ssh->notice_error;
	char message[256];

	if (!form)
		return;
	if (!ssh->notice && state->error &&
	    !(missing && state->error == ENOKEY)) {
		notice = _("SSH access failed");
		error = state->error;
	}
	if (ssh->pending && ssh->action != FPLINUX_UI_SSH_STATUS && !error)
		notice = _("Applying…");
	if (error) {
		snprintf(message, sizeof(message), "%s\n%s", notice,
			 strerror(error));
		notice = message;
	}
	fplinux_ui_form_set_string(form, items[DETAIL_STATUS],
				   status_text(ssh, missing));
	fplinux_ui_form_set_hidden(form, items[DETAIL_STATUS],
				   ssh->known && !state->wifi_available);
	fplinux_ui_form_set_string(form, items[DETAIL_NOTICE], notice);
	fplinux_ui_form_set_value_text(form, items[DETAIL_POWER],
				       state->enabled ? _("On") : _("Off"));
	form_action(form, items[DETAIL_POWER], COMMAND_POWER,
		    state->enabled ? _("Turn off") : _("Turn on"));
	fplinux_ui_form_set_choice(form, items[DETAIL_AUTH],
				   auth_index(state->auth));
	fplinux_ui_form_set_value_text(form, items[DETAIL_PASSWORD],
				       state->has_password ? _("Configured") :
							     _("Not set"));
	form_action(form, items[DETAIL_PASSWORD], COMMAND_PASSWORD,
		    state->has_password ? _("Change") : _("Set password"));
	fplinux_ui_form_set_value_text(form, items[DETAIL_KEY],
				       state->has_key ? _("Configured") :
							_("Not set"));
	fplinux_ui_form_set_value_text(form, items[DETAIL_ROOT],
				       state->allow_root ? _("On") : _("Off"));
	form_action(form, items[DETAIL_ROOT], COMMAND_ROOT,
		    state->allow_root ? _("Turn off") : _("Turn on"));
	fplinux_ui_form_set_value_text(
		form, items[DETAIL_ROOT_PASSWORD],
		state->root_has_password ? _("Configured") : _("Not set"));
	form_action(form, items[DETAIL_ROOT_PASSWORD], COMMAND_ROOT_PASSWORD,
		    state->root_has_password ? _("Change") : _("Set password"));
	fplinux_ui_form_set_value_text(form, items[DETAIL_ROOT_KEY],
				       state->root_has_key ? _("Configured") :
							     _("Not set"));
	fplinux_ui_form_set_hidden(form, items[DETAIL_PASSWORD],
				   !state->available);
	for (size_t i = DETAIL_POWER; i <= DETAIL_ROOT; ++i)
		if (i != DETAIL_PASSWORD)
			fplinux_ui_form_set_hidden(form, items[i],
						   !state->wifi_available);
	fplinux_ui_form_set_hidden(form, items[DETAIL_ROOT_PASSWORD],
				   !state->wifi_available ||
					   !state->allow_root);
	fplinux_ui_form_set_hidden(form, items[DETAIL_ROOT_KEY],
				   !state->wifi_available ||
					   !state->allow_root);
	fplinux_ui_form_set_string(form, items[DETAIL_ADDRESS], state->address);
	fplinux_ui_form_set_hidden(form, items[DETAIL_ADDRESS],
				   !state->address[0]);
	fplinux_ui_form_set_string(form, items[DETAIL_FINGERPRINT],
				   state->fingerprint);
	fplinux_ui_form_set_hidden(form, items[DETAIL_FINGERPRINT],
				   !state->fingerprint[0]);
}

static void report_error(struct fplinux_settings_ssh *ssh, const char *notice,
			 int error)
{
	ssh->notice = notice;
	ssh->notice_error = error;
	refresh(ssh);
}

static void send_request(struct fplinux_settings_ssh *ssh,
			 enum fplinux_ui_ssh_action action, bool enabled,
			 enum fplinux_ui_ssh_auth auth, const char *value)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SSH_REQUEST,
		.ssh_request = { .action = action,
				 .enabled = enabled,
				 .root = value && ssh->editing_root,
				 .auth = auth },
	};
	bool sent;
	int error;

	if (++ssh->serial == 0)
		++ssh->serial;
	message.serial = ssh->serial;
	if (value)
		memcpy(message.ssh_request.value, value, strlen(value) + 1);
	sent = fplinux_ui_send(ssh->ui, &message);
	error = errno;
	explicit_bzero(message.ssh_request.value,
		       sizeof(message.ssh_request.value));
	if (!sent) {
		report_error(ssh, _("Access settings are unavailable"), error);
		return;
	}
	ssh->pending = message.serial;
	ssh->action = action;
	if (action != FPLINUX_UI_SSH_STATUS)
		report_error(ssh, NULL, 0);
}

static void request_status(struct fplinux_settings_ssh *ssh)
{
	if (ssh->details && !ssh->pending &&
	    fplinux_ui_lifecycle(ssh->ui) == FPLINUX_UI_FOREGROUND &&
	    fplinux_ui_is_visible(ssh->ui))
		send_request(ssh, FPLINUX_UI_SSH_STATUS, false,
			     FPLINUX_UI_SSH_PASSWORD, NULL);
}

static void receive_state(struct fplinux_settings_ssh *ssh,
			  const struct fplinux_ui_session_message *message)
{
	int request_error = message->ssh_state.request_error;

	if (message->serial && message->serial != ssh->pending)
		return;
	ssh->state = message->ssh_state;
	ssh->known = true;
	if (message->serial) {
		ssh->pending = 0;
		if (request_error) {
			if (ssh->action == FPLINUX_UI_SSH_SET_KEY &&
			    request_error == EINVAL)
				report_error(
					ssh,
					_("Choose an Ed25519 public key (.pub)"),
					0);
			else
				report_error(ssh, _("Access change failed"),
					     request_error);
			return;
		}
	}
	refresh(ssh);
}

static void add_command(struct fplinux_settings_ssh *ssh,
			struct fplinux_ui_screen *screen, int id,
			enum fplinux_ui_command_type type, const char *label,
			const char *glyph)
{
	const struct fplinux_ui_command command = {
		.id = id,
		.type = type,
		.label = label,
		.icon = fplinux_ui_glyph(ssh->ui, glyph, FPLINUX_UI_GLYPH_ROW),
	};

	fplinux_ui_screen_add_command(screen, &command);
}

static void close_password(struct fplinux_settings_ssh *ssh)
{
	if (!ssh->password_form)
		return;
	fplinux_ui_form_set_text(ssh->password_form, ssh->password_item, "");
	if (fplinux_ui_current(ssh->ui) == ssh->password_form &&
	    fplinux_ui_pop(ssh->ui))
		ssh->password_form = NULL;
}

static void password_command(struct fplinux_ui *ui,
			     struct fplinux_ui_screen *form, int id,
			     void *context)
{
	struct fplinux_settings_ssh *ssh = context;
	const char *password;

	(void)ui;
	if (id == COMMAND_BACK) {
		close_password(ssh);
		return;
	}
	if (id != COMMAND_SAVE)
		return;
	if (!ssh->state.available || ssh->pending) {
		close_password(ssh);
		return;
	}
	password = fplinux_ui_form_get_text(form, ssh->password_item);
	if (!password || !*password ||
	    strnlen(password, FPLINUX_UI_SSH_PASSWORD_BYTES) ==
		    FPLINUX_UI_SSH_PASSWORD_BYTES) {
		fplinux_ui_form_set_string(
			form, ssh->password_notice,
			_("Enter a password of 1–100 bytes."));
		return;
	}
	send_request(ssh, FPLINUX_UI_SSH_SET_PASSWORD, false,
		     FPLINUX_UI_SSH_PASSWORD, password);
	close_password(ssh);
}

static void open_password(struct fplinux_settings_ssh *ssh, bool root)
{
	struct fplinux_ui_screen *form;

	if (!ssh->password_protected) {
		report_error(ssh, _("Secure password entry is unavailable"), 0);
		return;
	}
	form = fplinux_ui_form_new(ssh->ui, root ? _("Root password") :
						   _("fplinux password"));
	if (!form)
		return;
	ssh->password_item = fplinux_ui_form_append_text_field(
		form, _("New password"), NULL,
		FPLINUX_UI_SSH_PASSWORD_BYTES - 1,
		FPLINUX_UI_TEXT_ANY | FPLINUX_UI_TEXT_PASSWORD);
	ssh->password_notice = fplinux_ui_form_append_string(form, NULL, NULL);
	if (ssh->password_item == SIZE_MAX || ssh->password_notice == SIZE_MAX)
		return;
	add_command(ssh, form, COMMAND_SAVE, FPLINUX_UI_COMMAND_OK, _("Save"),
		    "save");
	add_command(ssh, form, COMMAND_BACK, FPLINUX_UI_COMMAND_CANCEL, NULL,
		    "cancel");
	fplinux_ui_screen_set_listener(form, password_command, NULL, ssh);
	if (fplinux_ui_push(ssh->ui, form)) {
		ssh->password_form = form;
		ssh->editing_root = root;
	}
}

static int read_key_file(const char *path, char *contents, size_t capacity,
			 size_t *length)
{
	struct stat info;
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	int error = 0;

	if (fd < 0)
		return errno;
	if (fstat(fd, &info) < 0)
		error = errno;
	else if (!S_ISREG(info.st_mode))
		error = EINVAL;
	*length = 0;
	while (!error && *length < capacity) {
		ssize_t received =
			read(fd, contents + *length, capacity - *length);

		if (received < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}
		if (!received)
			break;
		*length += (size_t)received;
	}
	if (*length == capacity)
		error = EFBIG;
	close(fd);
	return error;
}

/* Keep the algorithm and blob; the optional OpenSSH comment is not a credential. */
static bool public_key_line(char *contents, size_t length,
			    char value[FPLINUX_UI_SSH_VALUE_BYTES])
{
	static const char algorithm[] = "ssh-ed25519";
	const char *blob;
	size_t bytes;

	if (length && contents[length - 1] == '\n') {
		--length;
		if (length && contents[length - 1] == '\r')
			--length;
	}
	if (length <= sizeof(algorithm) || memchr(contents, '\0', length) ||
	    memchr(contents, '\n', length) || memchr(contents, '\r', length))
		return false;
	contents[length] = '\0';
	if (strncmp(contents, algorithm, sizeof(algorithm) - 1) ||
	    !strchr(" \t", contents[sizeof(algorithm) - 1]))
		return false;
	blob = contents + sizeof(algorithm) - 1;
	blob += strspn(blob, " \t");
	bytes = strcspn(blob, " \t");
	if (!bytes || bytes >= FPLINUX_UI_SSH_VALUE_BYTES - sizeof(algorithm))
		return false;
	memcpy(value, algorithm, sizeof(algorithm) - 1);
	value[sizeof(algorithm) - 1] = ' ';
	memcpy(value + sizeof(algorithm), blob, bytes);
	value[sizeof(algorithm) + bytes] = '\0';
	return true;
}

static void close_picker(struct fplinux_settings_ssh *ssh)
{
	struct fplinux_ui_file_picker *picker = ssh->picker;

	ssh->picker = NULL;
	fplinux_ui_file_picker_close(picker);
}

static void picker_result(struct fplinux_ui_file_picker *picker,
			  enum fplinux_ui_file_picker_status status,
			  const char *path, int error, void *context)
{
	struct fplinux_settings_ssh *ssh = context;
	char contents[PUBLIC_KEY_FILE_BYTES + 1];
	char value[FPLINUX_UI_SSH_VALUE_BYTES];
	size_t length = 0;

	(void)picker;
	if (status == FPLINUX_UI_FILE_PICKER_SELECTED)
		error = read_key_file(path, contents, sizeof(contents),
				      &length);
	else if (status == FPLINUX_UI_FILE_PICKER_ERROR && !error)
		error = EIO;
	close_picker(ssh);
	if (status == FPLINUX_UI_FILE_PICKER_CANCELLED)
		return;
	if (error)
		report_error(ssh, _("Could not read the public key"), error);
	else if (!public_key_line(contents, length, value))
		report_error(ssh, _("Choose an Ed25519 public key (.pub)"), 0);
	else if (ssh->state.available && !ssh->pending)
		send_request(ssh, FPLINUX_UI_SSH_SET_KEY, false,
			     FPLINUX_UI_SSH_PASSWORD, value);
	explicit_bzero(contents, sizeof(contents));
	explicit_bzero(value, sizeof(value));
}

static void open_picker(struct fplinux_settings_ssh *ssh, bool root)
{
	static const char *const extensions[] = { "pub", NULL };
	char home[FPLINUX_FILES_PATH_MAX];
	const char *user_home = getenv("HOME");
	const struct fplinux_ui_file_picker_options options = {
		.mode = FPLINUX_UI_FILE_PICKER_FILE,
		.home = home,
		.title = _("Choose public key"),
		.extensions = extensions,
	};

	if (!user_home || fplinux_files_child_path(user_home, "Files", home,
						   sizeof(home)) < 0) {
		report_error(ssh, _("Could not open the file picker"), 0);
		return;
	}
	ssh->picker = fplinux_ui_file_picker_open(ssh->ui, &options,
						  picker_result, ssh);
	if (!ssh->picker)
		report_error(ssh, _("Could not open the file picker"), errno);
	else
		ssh->editing_root = root;
}

static void storage_result(struct fplinux_ui *ui,
			   const struct fplinux_volume_result *result,
			   void *context)
{
	struct fplinux_settings_ssh *ssh = context;

	(void)ui;
	if (ssh->picker)
		fplinux_ui_file_picker_storage_result(ssh->picker, result);
}

static void detail_command(struct fplinux_ui *ui,
			   struct fplinux_ui_screen *form, int id,
			   void *context)
{
	struct fplinux_settings_ssh *ssh = context;

	(void)ui;
	(void)form;
	if (id == COMMAND_BACK) {
		fplinux_settings_ssh_reset(ssh);
		return;
	}
	if (!ssh->state.available || ssh->pending)
		return;
	switch (id) {
	case COMMAND_POWER:
		send_request(ssh, FPLINUX_UI_SSH_SET_ENABLED,
			     !ssh->state.enabled, FPLINUX_UI_SSH_PASSWORD,
			     NULL);
		break;
	case COMMAND_PASSWORD:
	case COMMAND_ROOT_PASSWORD:
		open_password(ssh, id == COMMAND_ROOT_PASSWORD);
		break;
	case COMMAND_KEY:
	case COMMAND_ROOT_KEY:
		open_picker(ssh, id == COMMAND_ROOT_KEY);
		break;
	case COMMAND_ROOT:
		send_request(ssh, FPLINUX_UI_SSH_SET_ROOT,
			     !ssh->state.allow_root, FPLINUX_UI_SSH_PASSWORD,
			     NULL);
		break;
	}
}

static void detail_changed(struct fplinux_ui *ui,
			   struct fplinux_ui_screen *form, size_t item,
			   void *context)
{
	struct fplinux_settings_ssh *ssh = context;
	size_t selected;
	size_t current;

	(void)ui;
	if (item != ssh->items[DETAIL_AUTH])
		return;
	selected = fplinux_ui_form_get_choice(form, item);
	current = auth_index(ssh->state.auth);
	if (selected == current)
		return;
	fplinux_ui_form_set_choice(form, item, current);
	if (ssh->state.available && !ssh->pending &&
	    selected < sizeof(auth_modes) / sizeof(auth_modes[0]))
		send_request(ssh, FPLINUX_UI_SSH_SET_AUTH, false,
			     auth_modes[selected], NULL);
}

struct fplinux_settings_ssh *fplinux_settings_ssh_new(struct fplinux_ui *ui,
						      bool password_protected)
{
	struct fplinux_settings_ssh *ssh = calloc(1, sizeof(*ssh));

	if (ssh) {
		ssh->ui = ui;
		ssh->password_protected = password_protected;
		fplinux_ui_set_storage_handler(ui, storage_result, ssh);
	}
	return ssh;
}

void fplinux_settings_ssh_free(struct fplinux_settings_ssh *ssh)
{
	if (!ssh)
		return;
	fplinux_settings_ssh_reset(ssh);
	fplinux_ui_set_storage_handler(ssh->ui, NULL, NULL);
	free(ssh);
}

void fplinux_settings_ssh_show(struct fplinux_settings_ssh *ssh)
{
	const char *const labels[] = { _("Password"), _("Key"),
				       _("Key or password") };
	struct fplinux_ui_screen *form;
	size_t *items;

	if (!ssh || ssh->details)
		return;
	form = fplinux_ui_form_new(ssh->ui, _("Access"));
	if (!form)
		return;
	items = ssh->items;
	items[DETAIL_STATUS] =
		fplinux_ui_form_append_property(form, _("Status"), NULL);
	items[DETAIL_NOTICE] = fplinux_ui_form_append_string(form, NULL, NULL);
	items[DETAIL_POWER] =
		fplinux_ui_form_append_value(form, _("Remote access"), NULL);
	items[DETAIL_AUTH] = fplinux_ui_form_append_choice(
		form, _("Authentication"), FPLINUX_UI_CHOICE_POPUP, labels,
		sizeof(labels) / sizeof(labels[0]));
	items[DETAIL_PASSWORD] =
		fplinux_ui_form_append_value(form, _("fplinux password"), NULL);
	items[DETAIL_KEY] =
		fplinux_ui_form_append_value(form, _("Public key"), NULL);
	items[DETAIL_ROOT] =
		fplinux_ui_form_append_value(form, _("Root login"), NULL);
	items[DETAIL_ROOT_PASSWORD] =
		fplinux_ui_form_append_value(form, _("Root password"), NULL);
	items[DETAIL_ROOT_KEY] =
		fplinux_ui_form_append_value(form, _("Root public key"), NULL);
	items[DETAIL_ADDRESS] =
		fplinux_ui_form_append_property(form, _("IP address"), NULL);
	items[DETAIL_FINGERPRINT] = fplinux_ui_form_append_property(
		form, _("Server fingerprint"), NULL);
	for (size_t i = 0; i < DETAIL_COUNT; ++i)
		if (items[i] == SIZE_MAX)
			return;
	form_action(form, items[DETAIL_KEY], COMMAND_KEY, _("Select"));
	form_action(form, items[DETAIL_ROOT_KEY], COMMAND_ROOT_KEY,
		    _("Select"));
	add_command(ssh, form, COMMAND_BACK, FPLINUX_UI_COMMAND_BACK, NULL,
		    "back");
	fplinux_ui_screen_set_listener(form, detail_command, detail_changed,
				       ssh);
	if (fplinux_ui_push(ssh->ui, form)) {
		ssh->details = form;
		ssh->notice = NULL;
		ssh->notice_error = 0;
		refresh(ssh);
		request_status(ssh);
	}
}

void fplinux_settings_ssh_reset(struct fplinux_settings_ssh *ssh)
{
	if (!ssh || !ssh->details)
		return;
	close_picker(ssh);
	close_password(ssh);
	fplinux_ui_pop_to(ssh->ui, ssh->details);
	fplinux_ui_pop(ssh->ui);
	ssh->password_form = NULL;
	ssh->details = NULL;
}

bool fplinux_settings_ssh_shown(const struct fplinux_settings_ssh *ssh)
{
	return ssh && ssh->details;
}

void fplinux_settings_ssh_event(struct fplinux_settings_ssh *ssh,
				const struct fplinux_ui_event *event)
{
	if (!ssh)
		return;
	switch (event->type) {
	case FPLINUX_UI_EVENT_SESSION:
		if (event->session->type == FPLINUX_UI_SESSION_SSH_STATE)
			receive_state(ssh, event->session);
		break;
	case FPLINUX_UI_EVENT_LIFECYCLE:
		if (fplinux_ui_lifecycle(ssh->ui) != FPLINUX_UI_FOREGROUND) {
			close_picker(ssh);
			close_password(ssh);
			ssh->pending = 0;
		} else {
			request_status(ssh);
		}
		break;
	case FPLINUX_UI_EVENT_VISIBILITY:
		if (event->visible) {
			request_status(ssh);
		} else {
			close_picker(ssh);
			close_password(ssh);
		}
		break;
	default:
		break;
	}
}
