/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "session-core-internal.h"

#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/rtc.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "fplinux-audio-control.h"
#include "fplinux-audio-status.h"
#include "fplinux-brightness-client.h"
#include "fplinux-clock-cbor.h"
#include "fplinux-desktop-entry.h"
#include "fplinux-keypad-light.h"
#include "fplinux-keypad.h"
#include "fplinux-settings-values.h"
#include "fplinux-ui-profile.h"
#include "session-audio.h"
#include "session-battery.h"
#include "session-bluealsa.h"
#include "session-bluetooth.h"
#include "session-bluetooth-power.h"
#include "session-child.h"
#include "session-clock.h"
#include "session-modem.h"
#include "session-power.h"
#include "session-settings.h"
#include "session-storage.h"
#include "session-vibration.h"
#include "session-vibrator.h"
#include "session-wireless.h"

#define FPLINUX_SESSION_LAUNCHER FPLINUX_DESKTOP_LAUNCHER_ID
#define FPLINUX_SESSION_SETTINGS "org.fplinux.settings"
#define FPLINUX_SESSION_FILES "org.fplinux.files"
#define FPLINUX_SESSION_TERMINAL "org.fplinux.terminal"
#define FPLINUX_SESSION_CLOCK "org.fplinux.clock"
#define FPLINUX_SESSION_PROGRESS_MS 200U
#define FPLINUX_SESSION_PROCESS_TICK_MS 100U
#define FPLINUX_SESSION_STARTUP_MS 10000U
/* How long a swap waits for the launcher's frame; see hand_off(). */
#define FPLINUX_SESSION_HANDOFF_MS 500U
#define FPLINUX_SESSION_CHARGER_POLL_MS 2000U
#define FPLINUX_SESSION_BRIGHTNESS_RETRY_MS 2000U
#define FPLINUX_SESSION_BRIGHTNESS_TIMEOUT_MS 250
#define BLUETOOTH_PCM_TIMEOUT_MS 5000
#define FPLINUX_SESSION_CLOSE_TERM_MS 500U
#define FPLINUX_SESSION_CLOSE_KILL_MS 1000U
#define FPLINUX_SESSION_PREPARE_CLOSE_MS 3000U
#define FPLINUX_SESSION_DOCUMENT_CANCEL_MS 1000U
#define FPLINUX_SESSION_SETTINGS_RETRY_MS 2000U
#define FPLINUX_SESSION_SETTINGS_RETRY_MAX_MS 30000U
#define FPLINUX_SESSION_WIFI_NOTICE_MS 3000U
#define FPLINUX_SESSION_WIFI_RESTORE_ATTEMPTS 3U
#define FPLINUX_SESSION_WIFI_RESTORE_RETRY_MS 2000U
#define FPLINUX_SESSION_STANDBY_PREPARE_MS 2000U
#define FPLINUX_SESSION_STANDBY_RESUME_MS 150U
#define FPLINUX_SESSION_AUTOSLEEP_IDLE_MS 8000U
#define FPLINUX_SESSION_AUTOSLEEP_RETRY_MS 30000U
#define FPLINUX_SESSION_WAKEUP_COUNT_MS 1000U

static void cancel_manual_standby(struct fplinux_session *session,
				  const char *reason);
static bool power_key_wakeups(const struct fplinux_session *session,
			      unsigned long *count);

static uint64_t system_ms(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (uint64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

uint64_t fplinux_session_now_ms(const struct fplinux_session *session)
{
	if (session->options.clock_ms)
		return session->options.clock_ms(session->options.context);
	return system_ms();
}

static int64_t wall_utc(const struct fplinux_session *session)
{
	return session->options.clock_utc ?
		       session->options.clock_utc(session->options.context) :
		       (int64_t)time(NULL);
}

static void changed(struct fplinux_session *session)
{
	if (!session->destroying && session->options.changed)
		session->options.changed(session->options.context);
}

static bool add_fd(struct fplinux_session *session, int fd)
{
	struct epoll_event event = { .events = EPOLLIN, .data.fd = fd };

	return epoll_ctl(session->epoll_fd, EPOLL_CTL_ADD, fd, &event) == 0;
}

static void remove_fd(struct fplinux_session *session, int fd)
{
	if (fd < 0)
		return;
	epoll_ctl(session->epoll_fd, EPOLL_CTL_DEL, fd, NULL);
	close(fd);
}

bool fplinux_session_copy_value(char *destination, size_t capacity,
				const char *value)
{
	size_t bytes = strlen(value);

	if (bytes >= capacity)
		return false;
	memcpy(destination, value, bytes + 1);
	return true;
}

static bool read_entry(struct fplinux_session *session, const char *id,
		       struct fplinux_desktop_entry *entry)
{
	return fplinux_desktop_entry_read(session->options.applications, id,
					  session->settings.locale,
					  session->options.metadata_uid, entry,
					  NULL, NULL) &&
	       !entry->hidden;
}

static struct process *process_for_pid(struct fplinux_session *session,
				       pid_t pid)
{
	unsigned int i;

	if (pid > 0 && session->launcher.policy.pid == pid)
		return &session->launcher;
	for (i = 0; pid > 0 && i < FPLINUX_UI_SESSION_TASK_MAX; ++i)
		if (session->tasks[i].policy.pid == pid)
			return &session->tasks[i];
	return NULL;
}

static struct process *task_for_id(struct fplinux_session *session,
				   const char *id)
{
	unsigned int i;

	for (i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i)
		if (session->tasks[i].policy.pid &&
		    !strcmp(session->tasks[i].policy.app_id, id))
			return &session->tasks[i];
	return NULL;
}

static struct process *free_task(struct fplinux_session *session)
{
	unsigned int i;

	for (i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i)
		if (!session->tasks[i].policy.pid)
			return &session->tasks[i];
	return NULL;
}

static struct process *task_for_token(struct fplinux_session *session,
				      uint32_t token)
{
	for (unsigned int i = 0; token && i < FPLINUX_UI_SESSION_TASK_MAX; ++i)
		if (session->tasks[i].policy.pid &&
		    session->tasks[i].policy.token == token)
			return &session->tasks[i];
	return NULL;
}

static bool app_in_foreground(const struct fplinux_session *session);
static void send_system_levels(struct fplinux_session *session,
			       struct process *process);

static void storage_reply(struct process *process, uint32_t request_id,
			  int error,
			  const struct fplinux_volume_snapshot *snapshot)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_STORAGE_RESULT,
		.serial = request_id,
		.volume_result = {
			.request_id = request_id,
			.error = error,
			.snapshot = *snapshot,
		},
	};

	if (process && process->control_fd >= 0 && !process->policy.closing)
		fplinux_ui_session_send(process->control_fd, &message);
}

static bool ensure_storage(struct fplinux_session *session)
{
	struct fplinux_session_storage_config config = { 0 };
	int error;

	if (session->storage)
		return true;
	if (session->options.storage)
		config = *session->options.storage;
	config.uid = session->options.app_uid;
	config.gid = session->options.app_gid;
	config.home_path = session->options.home;
	session->storage = fplinux_session_storage_create(&config);
	if (!session->storage)
		return false;
	if (add_fd(session, fplinux_session_storage_fd(session->storage)))
		return true;
	error = errno;
	fplinux_session_storage_destroy(session->storage);
	session->storage = NULL;
	errno = error;
	return false;
}

static void storage_request(struct fplinux_session *session,
			    struct process *process,
			    const struct fplinux_ui_session_message *message)
{
	int error = 0;

	if (process->policy.closing ||
	    (message->volume_operation != FPLINUX_VOLUME_REFRESH &&
	     (process != session->app || !app_in_foreground(session) ||
	      session->power.locked)))
		error = EPERM;
	else if (!ensure_storage(session) ||
		 fplinux_session_storage_request(
			 session->storage, message->volume_operation,
			 message->volume_id, message->serial) < 0)
		error = errno;
	if (error) {
		storage_reply(process, message->serial, error,
			      &session->storage_snapshot);
		return;
	}
	session->storage_origin_token = process->policy.token;
	session->storage_origin_fd = process->control_fd;
}

static void dispatch_storage(struct fplinux_session *session)
{
	struct fplinux_volume_result result;
	struct process *origin;

	if (!session->storage ||
	    fplinux_session_storage_take_result(session->storage, &result) != 1)
		return;
	session->storage_snapshot = result.snapshot;
	origin = task_for_token(session, session->storage_origin_token);
	if (origin && origin->control_fd == session->storage_origin_fd)
		storage_reply(origin, result.request_id, result.error,
			      &result.snapshot);
	session->storage_origin_token = 0;
	session->storage_origin_fd = -1;
}

static void report_document_result(struct fplinux_session *session,
				   enum fplinux_ui_document_status status,
				   int error, bool restore_origin)
{
	struct document_request *request = &session->document;
	struct process *origin = task_for_token(session, request->origin_token);
	/* The idle slot owns the handoff until a handler has been started. */
	struct process *handler =
		request->handler_token ?
			task_for_token(session, request->handler_token) :
			&session->idle_app;
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_DOCUMENT_RESULT,
		.serial = request->request_id,
		.document_status = status,
		.document_error = error,
	};

	if (!request->request_id)
		return;
	if (origin && origin->control_fd >= 0 && !origin->policy.closing)
		fplinux_ui_session_send(origin->control_fd, &message);
	if (status == FPLINUX_UI_DOCUMENT_WAIT)
		return;
	if (restore_origin && status != FPLINUX_UI_DOCUMENT_ACCEPTED &&
	    origin &&
	    ((session->app == handler && origin != session->app) ||
	     (session->launch_starting && request->serial &&
	      request->serial == session->launch_generation)))
		session->return_token = origin->policy.token;
	else if (restore_origin && status != FPLINUX_UI_DOCUMENT_ACCEPTED &&
		 !origin && request->self_target &&
		 request->self_return_origin && !request->detached &&
		 !(request->document_origin && handler == session->app))
		session->return_token = request->self_return_origin;
	memset(request, 0, sizeof(*request));
}

static void document_result(struct fplinux_session *session,
			    enum fplinux_ui_document_status status, int error)
{
	report_document_result(session, status, error, true);
}

static void document_launch_result(struct fplinux_session *session,
				   enum fplinux_ui_document_status status,
				   int error)
{
	if (session->document.request_id && session->document.serial &&
	    session->document.serial == session->launch_generation &&
	    !strcmp(session->document.handler_id, session->launch_id))
		document_result(session, status, error);
}

static bool document_delivered(struct fplinux_session *session)
{
	struct process *handler =
		task_for_token(session, session->document.handler_token);

	return handler && handler->connected;
}

/* The launcher is separate from the bounded application registry. */
static struct process *process_at(struct fplinux_session *session,
				  unsigned int index)
{
	return index ? &session->tasks[index - 1] : &session->launcher;
}

static void send_tasks(struct fplinux_session *session)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_TASKS,
		.has_tasks = true,
	};

	if (session->launcher.control_fd < 0 || session->destroying)
		return;
	for (unsigned int i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		const struct process *process = &session->tasks[i];
		const struct fplinux_session_process *policy = &process->policy;
		struct fplinux_ui_session_task *task;

		if (!policy->pid)
			continue;
		task = &message.tasks[message.task_count++];
		fplinux_session_copy_value(task->app_id, sizeof(task->app_id),
					   policy->app_id);
		fplinux_session_copy_value(task->title, sizeof(task->title),
					   policy->title[0] ? policy->title :
							      policy->app_id);
		task->lifecycle = policy->lifecycle;
		task->playback = fplinux_session_audio_playback(
			&session->audio, policy->pid, process->uid);
		task->token = policy->token;
	}
	fplinux_ui_session_send(session->launcher.control_fd, &message);
}

static void refresh_audio_activity(struct fplinux_session *session)
{
	bool changed = false;

	for (unsigned int i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		struct process *process = &session->tasks[i];
		enum fplinux_ui_session_playback playback =
			fplinux_session_audio_playback(&session->audio,
						       process->policy.pid,
						       process->uid);

		if (process->playback != playback) {
			process->playback = playback;
			changed = true;
		}
	}
	if (changed)
		send_tasks(session);
}

static bool background_playing(const struct fplinux_session *session)
{
	for (unsigned int i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		const struct process *process = &session->tasks[i];

		if (process->policy.lifecycle ==
			    FPLINUX_UI_SESSION_BACKGROUND &&
		    fplinux_session_audio_playback(&session->audio,
						   process->policy.pid,
						   process->uid) ==
			    FPLINUX_UI_SESSION_PLAYBACK_PLAYING)
			return true;
	}
	return false;
}

static void set_lifecycle(struct fplinux_session *session,
			  struct process *process,
			  enum fplinux_ui_session_lifecycle lifecycle)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_LIFECYCLE,
		.lifecycle = lifecycle,
	};

	if (process == &session->launcher || !process->policy.pid ||
	    process->policy.lifecycle == lifecycle)
		return;
	process->policy.lifecycle = lifecycle;
	if (process->control_fd >= 0) {
		if (lifecycle == FPLINUX_UI_SESSION_FOREGROUND)
			send_system_levels(session, process);
		fplinux_ui_session_send(process->control_fd, &message);
	}
	send_tasks(session);
}

/* A leaving application is still shown but no longer gets keys or focus. */
static bool app_in_foreground(const struct fplinux_session *session)
{
	return session->app && session->app->policy.pid &&
	       !session->app->policy.closing && !session->app->leaving;
}

/*
 * ACTIVE names the application only once it has a buffer, so that the
 * launcher keeps its catalogue on screen until the application can replace
 * it.
 */
static bool app_announced(const struct fplinux_session *session)
{
	return app_in_foreground(session) && session->app->drawn &&
	       session->app->policy.ready &&
	       (!session->launch_starting || session->activation_ready);
}

static bool is_running(const struct process *process)
{
	return process->policy.pid && !process->policy.closing;
}

static pid_t startup_launcher(const struct fplinux_session *session)
{
	const struct process *launcher = &session->launcher;
	const struct fplinux_ui_session_message *active = &session->last_active;

	if (!is_running(launcher) || launcher->control_fd < 0 ||
	    !launcher->policy.ready || !session->last_active_sent ||
	    session->startup_commit_serial != active->serial ||
	    session->startup_ack_serial != active->serial ||
	    active->display == FPLINUX_UI_SESSION_DISPLAY_OFF ||
	    active->display != session->power.display ||
	    active->locked != session->power.locked ||
	    (!active->locked &&
	     (active->active_id[0] ||
	      active->launcher_view != FPLINUX_UI_LAUNCHER_VIEW_HOME)))
		return 0;
	return launcher->policy.pid;
}

static bool launch_in_progress(const struct fplinux_session *session)
{
	return session->launch_starting || session->app_busy ||
	       session->app_busy_finishing;
}

static void release_scene(struct fplinux_session *session, unsigned int scenes)
{
	unsigned int previous = session->held_scene;

	session->held_scene &= ~scenes;
	if (previous && !session->held_scene && session->options.hold_frame)
		session->options.hold_frame(session->options.context, false);
	if (scenes & HELD_SCENE_APPEARANCE) {
		session->redraw_serial = 0;
		session->redraw_pid = 0;
		session->redraw_token = 0;
		session->redraw_ready = false;
	}
	if (scenes & HELD_SCENE_CLOSE) {
		session->close_pid = 0;
		session->close_token = 0;
		session->close_scene_serial = 0;
		session->close_frame_ready = false;
	}
}

static void clear_held_scene(struct fplinux_session *session)
{
	release_scene(session, HELD_SCENE_LAUNCH | HELD_SCENE_HOME |
				       HELD_SCENE_APPEARANCE |
				       HELD_SCENE_CLOSE);
}

static void hold_scene(struct fplinux_session *session, enum held_scene scene)
{
	if (session->power.locked ||
	    session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF)
		return;
	if (!session->held_scene && session->options.hold_frame)
		session->options.hold_frame(session->options.context, true);
	session->held_scene |= scene;
}

/*
 * A system dialog is due while unlocked with the display on or dimmed; the
 * lock screen shows no notices and nothing is drawn while the display is off.
 */
static bool notice_due(const struct fplinux_session *session)
{
	return session->battery_notice != FPLINUX_SESSION_BATTERY_ALERT_NONE &&
	       !session->power.locked &&
	       session->power.display != FPLINUX_UI_SESSION_DISPLAY_OFF;
}

/*
 * The shell raises the launcher above the foreground application for a due
 * notice once the launcher has drawn the current dialog, so the application
 * keeps its frame and keys until the replacement is ready.
 */
static bool notice_raises_launcher(const struct fplinux_session *session)
{
	const struct process *launcher = &session->launcher;

	return notice_due(session) &&
	       (app_in_foreground(session) || launch_in_progress(session)) &&
	       is_running(launcher) && launcher->control_fd >= 0 &&
	       launcher->policy.ready && launcher->policy.framed &&
	       session->battery_notice_drawn;
}

/*
 * The notice covers the application only once the shell reports the
 * launcher's view above it: until then the application stays visible and
 * keeps the keys, so a raise that did not happen never takes them.
 */
static bool notice_covers_app(const struct fplinux_session *session)
{
	return notice_raises_launcher(session) && session->launcher_shown;
}

static bool clock_due(const struct fplinux_session *session)
{
	return fplinux_session_clock_ringing(&session->clock);
}

static bool clock_raises_launcher(const struct fplinux_session *session)
{
	const struct process *launcher = &session->launcher;

	return clock_due(session) && is_running(launcher) &&
	       launcher->control_fd >= 0 && launcher->policy.ready &&
	       launcher->policy.framed &&
	       session->clock_drawn_event == session->clock.model.active.id;
}

static bool clock_covers_app(const struct fplinux_session *session)
{
	return clock_raises_launcher(session) && session->launcher_shown;
}

static bool bluetooth_due(const struct fplinux_session *session)
{
	const struct fplinux_ui_bluetooth_prompt *prompt =
		&session->bluetooth_prompt;

	return prompt->id && !session->power.locked && !clock_due(session) &&
	       !notice_due(session) &&
	       session->power.display != FPLINUX_UI_SESSION_DISPLAY_OFF &&
	       (prompt->phase != FPLINUX_UI_BLUETOOTH_RECEIVING ||
		prompt->id != session->bluetooth_hidden_id);
}

static bool bluetooth_raises_launcher(const struct fplinux_session *session)
{
	const struct process *launcher = &session->launcher;

	return bluetooth_due(session) && is_running(launcher) &&
	       launcher->control_fd >= 0 && launcher->policy.ready &&
	       launcher->policy.framed &&
	       session->bluetooth_drawn_id == session->bluetooth_prompt.id &&
	       (session->launcher_shown ||
		session->bluetooth_drawn_phase ==
			session->bluetooth_prompt.phase);
}

bool fplinux_session_clock_keys_eligible(const struct fplinux_session *session)
{
	return clock_covers_app(session) &&
	       session->power.display != FPLINUX_UI_SESSION_DISPLAY_OFF;
}

static void clock_power(struct fplinux_session *session, uint64_t time)
{
	uint64_t event = session->clock.model.active.id;

	if (!clock_due(session)) {
		session->clock_wake_event = 0;
		session->clock_display_suppressed = false;
		return;
	}
	if (event != session->clock_wake_event) {
		session->clock_wake_event = event;
		session->clock_display_suppressed = false;
	}
	if (!session->clock_display_suppressed)
		fplinux_session_power_activity(&session->power, true, time);
}

/* Visibility, focus and keys: the launcher is what the user sees on top. */
static bool launcher_on_top(const struct fplinux_session *session)
{
	return session->power.locked || notice_covers_app(session) ||
	       clock_covers_app(session) ||
	       (bluetooth_raises_launcher(session) && session->launcher_shown);
}

/*
 * Quick settings covers Home in the unlocked launcher. Only while it is shown
 * may the launcher preview and save the brightness; a launcher preview ends
 * with it.
 */
bool fplinux_session_quick_settings_shown(const struct fplinux_session *session)
{
	const struct process *launcher = &session->launcher;

	return session->launcher_quick_settings_view && is_running(launcher) &&
	       launcher->control_fd >= 0 && session->launcher_home_view &&
	       !session->power.locked && !app_in_foreground(session) &&
	       !launch_in_progress(session) && !clock_due(session);
}

static bool launch_is_shown(const struct fplinux_session *session)
{
	return launch_in_progress(session) &&
	       fplinux_session_now_ms(session) - session->launch_ms >=
		       FPLINUX_SESSION_PROGRESS_MS &&
	       session->power.display != FPLINUX_UI_SESSION_DISPLAY_OFF &&
	       !launcher_on_top(session) && !clock_due(session);
}

static void read_system_levels(struct fplinux_session *session,
			       struct fplinux_system_levels *levels)
{
	memset(levels, 0, sizeof(*levels));
	fplinux_session_volume_read_levels(session, levels);
	struct fplinux_system_level_state *brightness =
		&levels->level[FPLINUX_SYSTEM_LEVEL_BRIGHTNESS];

	brightness->minimum = FPLINUX_SETTINGS_BRIGHTNESS_MIN;
	brightness->maximum = FPLINUX_SETTINGS_BRIGHTNESS_MAX;
	if (!session->options.brightness_socket || session->brightness_failed)
		brightness->availability = FPLINUX_SYSTEM_LEVEL_UNAVAILABLE;
	else if (session->brightness_known) {
		brightness->availability = FPLINUX_SYSTEM_LEVEL_READY;
		brightness->value = session->brightness_applied;
		brightness->pending = session->brightness_pending_set;
	} else {
		brightness->availability = FPLINUX_SYSTEM_LEVEL_UNKNOWN;
		brightness->pending = session->brightness_pending_set;
	}
}

static void send_system_levels(struct fplinux_session *session,
			       struct process *process)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SYSTEM_LEVELS,
	};

	if (process->control_fd < 0)
		return;
	read_system_levels(session, &message.system_levels);
	fplinux_ui_session_send(process->control_fd, &message);
}

static void publish_system_levels(struct fplinux_session *session)
{
	struct fplinux_system_levels levels;

	read_system_levels(session, &levels);
	if (!memcmp(&levels, &session->system_levels, sizeof(levels)))
		return;
	session->system_levels = levels;
	if (app_in_foreground(session) && !launcher_on_top(session) &&
	    session->power.display != FPLINUX_UI_SESSION_DISPLAY_OFF)
		send_system_levels(session, session->app);
	else if (is_running(&session->launcher) &&
		 session->power.display != FPLINUX_UI_SESSION_DISPLAY_OFF)
		send_system_levels(session, &session->launcher);
}

void fplinux_session_get_indicator(struct fplinux_session *session,
				   struct fplinux_session_indicator *state)
{
	if (!state)
		return;
	*state = session->volume.indicator;
	if (!session->wifi_notice_deadline_ms || session->power.locked ||
	    session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF ||
	    notice_due(session) || clock_due(session) || bluetooth_due(session))
		return;
	*state = (struct fplinux_session_indicator){
		.visible = true,
	};
	if (!strcmp(session->settings.locale, "bn"))
		state->wifi_title = "Wi-Fi সংযুক্ত";
	else if (!strcmp(session->settings.locale, "ru"))
		state->wifi_title = "Подключено к Wi-Fi";
	else
		state->wifi_title = "Connected to Wi-Fi";
	memcpy(state->wifi_name, session->wifi_notice.name,
	       sizeof(state->wifi_name));
}

static void initialize_process(struct process *process)
{
	memset(process, 0, sizeof(*process));
	process->pid_fd = -1;
	process->control_fd = -1;
	process->visible = true;
}

static void send_config(struct fplinux_session *session,
			struct process *process);

static bool uses_midi_soundfont(const char *app_id)
{
	return !strcmp(app_id, "org.fplinux.phoneme") ||
	       !strcmp(app_id, "org.fplinux.mre") ||
	       !strcmp(app_id, "org.fplinux.music");
}

static const char *app_soundfont(const struct fplinux_session *session,
				 const char *app_id, char path[PATH_MAX])
{
	const char *directory = session->options.soundfonts_dir;
	const char *id = session->settings.midi_soundfont;

	if (!uses_midi_soundfont(app_id))
		return NULL;
	if (fplinux_session_soundfont_path(directory, id, path, PATH_MAX))
		return path;
	if (strcmp(id, FPLINUX_SESSION_SOUNDFONT_DEFAULT) &&
	    fplinux_session_soundfont_path(directory,
					   FPLINUX_SESSION_SOUNDFONT_DEFAULT,
					   path, PATH_MAX))
		return path;
	return NULL;
}

static bool start_process(struct fplinux_session *session,
			  struct process *process,
			  const struct fplinux_desktop_entry *entry)
{
	char soundfont_path[PATH_MAX];
	const char *soundfont =
		app_soundfont(session, entry->app_id, soundfont_path);
	pid_t manager = getpid();
	pid_t pid;

	pid = fork();

	if (pid < 0)
		return false;
	if (!pid)
		fplinux_session_child_start(&session->options, entry,
					    session->settings.lang, soundfont,
					    manager);
	initialize_process(process);
	process->uid = session->options.app_uid;
	process->policy.pid = pid;
	if (process != &session->launcher) {
		process->policy.lifecycle = FPLINUX_UI_SESSION_FOREGROUND;
		if (!++session->next_task_token)
			++session->next_task_token;
		process->policy.token = session->next_task_token;
		if (session->document.request_id &&
		    session->document.serial == session->launch_generation &&
		    !strcmp(entry->app_id, session->document.handler_id))
			session->document.handler_token = process->policy.token;
	}
	/* Each start begins in the declared mode. */
	process->policy.mode = entry->mode;
	process->policy.configured_mode = entry->mode;
	process->declared_mode = entry->mode;
	process->requested_mode = entry->mode;
	process->background_audio = entry->background_audio &&
				    process != &session->launcher;
	process->light_effects = entry->light_effects &&
				 process != &session->launcher;
	for (unsigned int i = 0;
	     process->background_audio && i < FPLINUX_UI_SESSION_TASK_MAX;
	     ++i) {
		struct process *previous = &session->tasks[i];

		if (previous == process || !previous->background_audio)
			continue;
		previous->background_audio = false;
		if (previous->control_fd >= 0)
			send_config(session, previous);
	}
	fplinux_session_copy_value(process->policy.app_id,
				   sizeof(process->policy.app_id),
				   entry->app_id);
	fplinux_session_copy_value(process->policy.title,
				   sizeof(process->policy.title), entry->title);
	process->started_ms = fplinux_session_now_ms(session);
	if (process != &session->launcher)
		fplinux_session_audio_app(&session->audio, pid, process->uid,
					  process->policy.app_id,
					  process->background_audio,
					  process->started_ms);
	/* A new launcher's view is not placed yet and shows nothing. */
	if (process == &session->launcher) {
		session->battery_notice_drawn = false;
		session->clock_drawn_event = 0;
		session->bluetooth_drawn_id = 0;
		session->launcher_tasks_view = session->launcher_restore_tasks;
		session->launcher_quick_settings_view = false;
		session->launcher_shown = false;
		session->launcher_named_app = false;
		session->launcher_wait_serial = 0;
		session->launcher_ack_serial = 0;
		session->launcher_draws_app = false;
		session->last_active_sent = false;
		session->startup_commit_serial = 0;
		session->startup_ack_serial = 0;
	}
	setpgid(pid, pid);
	process->pid_fd = syscall(SYS_pidfd_open, pid, 0);
	if (process->pid_fd >= 0 && !add_fd(session, process->pid_fd)) {
		close(process->pid_fd);
		process->pid_fd = -1;
	}
	/*
	 * Launching an application is activity; starting the launcher, e.g.
	 * for a battery notice above a fullscreen application, is not.
	 */
	if (process != &session->launcher) {
		fplinux_session_power_activity(&session->power, false,
					       process->started_ms);
	}
	fprintf(stderr, "fplinux-session: started %s pid=%ld\n", entry->app_id,
		(long)pid);
	send_tasks(session);
	changed(session);
	return true;
}

static void stop_clock_signal(struct fplinux_session *session, uint64_t time)
{
	if (!session->clock_signal_pid || session->clock_signal_stopping)
		return;
	fplinux_session_audio_gone(&session->audio, session->clock_signal_pid,
				   fplinux_session_now_ms(session));
	kill(session->clock_signal_pid, SIGTERM);
	session->clock_signal_stopping = true;
	session->clock_signal_stop_ms = time;
}

/* The helper owns its stream and evdev effect; the manager owns authorization. */
static void manage_clock_signal(struct fplinux_session *session, uint64_t time,
				bool *needs_tick)
{
	uint64_t event = session->clock.model.active.id;
	const char *path = session->options.clock_signal_path;

	if (session->clock_signal_pid) {
		pid_t reaped =
			waitpid(session->clock_signal_pid, NULL, WNOHANG);

		if (reaped == session->clock_signal_pid ||
		    (reaped < 0 && errno == ECHILD)) {
			fplinux_session_audio_gone(&session->audio,
						   session->clock_signal_pid,
						   time);
			remove_fd(session, session->clock_signal_fd);
			session->clock_signal_fd = -1;
			session->clock_signal_pid = 0;
			session->clock_signal_stopping = false;
		} else {
			if (!clock_due(session) ||
			    event != session->clock_signal_event ||
			    session->destroying)
				stop_clock_signal(session, time);
			if (session->clock_signal_stopping &&
			    time - session->clock_signal_stop_ms >=
				    FPLINUX_SESSION_CLOSE_KILL_MS)
				kill(session->clock_signal_pid, SIGKILL);
			if (session->clock_signal_fd < 0 ||
			    session->clock_signal_stopping)
				*needs_tick = true;
		}
	}
	if (!session->clock_signal_pid && !session->destroying &&
	    clock_due(session) && event != session->clock_signal_event &&
	    path && (session->has_audio || session->has_vibrator)) {
		pid_t manager = getpid();
		pid_t pid;

		/* A failed helper is not restarted repeatedly for the same ring. */
		session->clock_signal_event = event;
		pid = fork();
		if (pid == 0) {
			sigset_t signals;

			sigemptyset(&signals);
			sigprocmask(SIG_SETMASK, &signals, NULL);
			signal(SIGTERM, SIG_DFL);
			signal(SIGINT, SIG_DFL);
			if (prctl(PR_SET_PDEATHSIG, SIGTERM) < 0 ||
			    getppid() != manager)
				_exit(126);
			if (session->has_audio)
				execl(path, path, (char *)NULL);
			else
				execl(path, path, "--no-audio", (char *)NULL);
			_exit(127);
		}
		if (pid < 0) {
			fprintf(stderr,
				"fplinux-session: cannot start clock signal: %s\n",
				strerror(errno));
			return;
		}
		session->clock_signal_pid = pid;
		if (session->has_audio &&
		    fplinux_session_audio_clock(&session->audio, pid, geteuid(),
						time))
			fplinux_session_audio_eligible(&session->audio, pid,
						       true, time);
		session->clock_signal_fd = syscall(SYS_pidfd_open, pid, 0);
		if (session->clock_signal_fd >= 0 &&
		    !add_fd(session, session->clock_signal_fd)) {
			close(session->clock_signal_fd);
			session->clock_signal_fd = -1;
		}
		if (session->clock_signal_fd < 0)
			*needs_tick = true;
	}
}

static const char *notice_code(enum fplinux_session_notice notice)
{
	switch (notice) {
	case FPLINUX_SESSION_NOTICE_UNLOCK_PRESS_STAR:
		return "unlock-press-star";
	case FPLINUX_SESSION_NOTICE_UNLOCK_HELP:
		return "unlock-help";
	default:
		return "";
	}
}

static const char *
battery_notice_code(enum fplinux_session_battery_alert notice)
{
	switch (notice) {
	case FPLINUX_SESSION_BATTERY_ALERT_LOW:
		return "battery-low";
	case FPLINUX_SESSION_BATTERY_ALERT_CRITICAL:
		return "battery-critical";
	default:
		return "";
	}
}

static void status_bar_set_wifi(struct fplinux_session *session,
				enum fplinux_ui_wifi_power power,
				enum fplinux_ui_wifi_link link)
{
	session->wifi_connected = power == FPLINUX_UI_WIFI_ON &&
				  link == FPLINUX_UI_WIFI_CONNECTED;
}

static void
status_bar_snapshot(const struct fplinux_session *session,
		    const struct fplinux_ui_session_clock_presentation *clock,
		    struct fplinux_ui_status_bar *status)
{
	memset(status, 0, sizeof(*status));
	status->battery = -1;
	if (session->battery.known)
		status->battery =
			fplinux_session_battery_percent(&session->battery);
	status->charging = session->charger_online;
	status->wifi = session->wifi_connected;
	status->alarm = clock->alarm_utc || clock->snooze_deadline_ms;
	status->background_playing = background_playing(session);
}

static void send_active(struct fplinux_session *session)
{
	struct fplinux_ui_session_message message;
	struct process *app = session->app;
	bool named = app_announced(session);
	uint64_t event_id = 0;

	if (session->launcher.control_fd < 0)
		return;
	/* Zeroed padding too, so that a repeated message compares equal. */
	memset(&message, 0, sizeof(message));
	message.type = FPLINUX_UI_SESSION_ACTIVE;
	message.display = session->power.display;
	message.locked = session->power.locked;
	message.theme = session->settings.theme;
	clock_cbor_ring_from_model(&session->clock.model, &message.clock_ring);
	event_id = message.clock_ring.event.id;
	fplinux_session_clock_presentation(&session->clock,
					   &message.clock_presentation);
	status_bar_snapshot(session, &message.clock_presentation,
			    &message.status_bar);
	if (bluetooth_due(session))
		message.bluetooth_prompt = session->bluetooth_prompt;
	message.modem = session->modem;
	fplinux_session_copy_value(
		message.notice, sizeof(message.notice),
		battery_notice_code(session->battery_notice));
	fplinux_session_copy_value(message.selected_id,
				   sizeof(message.selected_id),
				   session->selected_id);
	fplinux_session_copy_value(message.locale, sizeof(message.locale),
				   session->settings.locale);
	fplinux_session_copy_value(message.input_locale,
				   sizeof(message.input_locale),
				   session->settings.input_locale);
	if (named) {
		message.token = app->policy.token;
		fplinux_session_copy_value(message.active_id,
					   sizeof(message.active_id),
					   app->policy.app_id);
		fplinux_session_copy_value(message.title, sizeof(message.title),
					   app->policy.title);
		fplinux_session_copy_value(message.left, sizeof(message.left),
					   app->left);
		fplinux_session_copy_value(message.centre,
					   sizeof(message.centre), app->centre);
		fplinux_session_copy_value(message.right, sizeof(message.right),
					   app->right);
	} else {
		/* The launcher localizes its own legends. */
		fplinux_session_copy_value(message.title, sizeof(message.title),
					   session->launcher.policy.title);
	}
	message.enabled = launch_in_progress(session);
	if (message.enabled) {
		fplinux_session_copy_value(message.app_id,
					   sizeof(message.app_id),
					   session->launch_id);
		fplinux_session_copy_value(message.title, sizeof(message.title),
					   session->launch_title);
	}
	/* A new launcher opens the view that the previous one showed. */
	message.launcher_view = session->launcher_home_view ?
					FPLINUX_UI_LAUNCHER_VIEW_HOME :
					FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE;
	message.launcher_catalogue =
		session->launcher_list ? FPLINUX_UI_LAUNCHER_CATALOGUE_LIST :
					 FPLINUX_UI_LAUNCHER_CATALOGUE_GRID;
	message.tasks_view = !named && session->launcher_tasks_view;
	/*
	 * While locked, reason is the current unlock hint. Otherwise it reports
	 * an application notice once, so later updates do not raise it again.
	 */
	if (session->power.locked) {
		fplinux_session_copy_value(message.reason,
					   sizeof(message.reason),
					   notice_code(session->power.notice));
	} else {
		fplinux_session_copy_value(
			message.reason, sizeof(message.reason), session->error);
	}
	/*
	 * The launcher redraws its whole view for each ACTIVE; a repeat, for
	 * instance for a starting application's legends, would only take the
	 * processor from that application.
	 */
	message.serial = session->last_active.serial;
	if (session->last_active_sent &&
	    !memcmp(&message, &session->last_active, sizeof(message)))
		return;
	if (!++message.serial)
		++message.serial;
	if (!fplinux_ui_session_send(session->launcher.control_fd, &message))
		return;
	if (message.tasks_view)
		session->launcher_restore_tasks = false;
	session->last_active = message;
	session->last_active_clock_event = event_id;
	session->last_active_sent = true;
	session->active_known = true;
	session->active_display = session->power.display;
	session->active_locked = session->power.locked;
	session->active_notice = session->power.notice;
	session->active_battery_notice = session->battery_notice;
	if (!session->power.locked)
		session->error[0] = '\0';
	session->launcher_named_app = named;
	session->launcher_wait_serial = message.serial;
}

static void request_close(struct fplinux_session *session,
			  struct process *process)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_CLOSE,
	};

	if (!process->policy.pid || process->policy.closing)
		return;
	fplinux_session_audio_gone(&session->audio, process->policy.pid,
				   fplinux_session_now_ms(session));
	process->policy.closing = true;
	process->close_serial = 0;
	process->close_waiting = false;
	process->close_activate = false;
	process->close_return_tasks = false;
	set_lifecycle(session, process, FPLINUX_UI_SESSION_CLOSING);
	process->closing_ms = fplinux_session_now_ms(session);
	fplinux_session_copy_value(message.reason, sizeof(message.reason),
				   "home");
	if (process->control_fd >= 0)
		fplinux_ui_session_send(process->control_fd, &message);
	else
		kill(-process->policy.pid, SIGTERM);
	changed(session);
}

static void send_activation(struct fplinux_session *session,
			    struct process *process)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_ACTIVATION,
		.serial = session->launch_generation,
		.activation = session->launch_activation,
	};

	if (session->document.request_id &&
	    session->document.serial == session->launch_generation &&
	    !strcmp(process->policy.app_id, session->document.handler_id) &&
	    process == session->app && session->launch_starting) {
		message.type = FPLINUX_UI_SESSION_DOCUMENT;
		message.activation = FPLINUX_UI_SESSION_ACTIVATION_OPEN;
		message.serial = session->document.serial;
		fplinux_session_copy_value(message.path, sizeof(message.path),
					   session->document.path);
		if (session->document.self_target &&
		    session->document.restarted &&
		    !session->document.origin_token &&
		    !session->document.detached)
			message.document_origin =
				session->document.document_origin;
		session->document.handler_token = process->policy.token;
	}
	if (process == session->app && session->launch_starting &&
	    process->control_fd >= 0 &&
	    !strcmp(process->policy.app_id, session->launch_id))
		fplinux_ui_session_send(process->control_fd, &message);
}

static unsigned int
configured_light_effects(const struct fplinux_session *session,
			 const struct process *process)
{
	if (!process->light_effects)
		return 0;
	return (session->options.brightness_socket ? FPLINUX_UI_LIGHT_SCREEN :
						     0) |
	       (session->led_open ? FPLINUX_UI_LIGHT_KEYPAD : 0);
}

static void send_config(struct fplinux_session *session,
			struct process *process)
{
	/* MODE cannot precede CONFIG, which therefore gives the declared mode. */
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_CONFIG,
		.mode = process->declared_mode,
		.screen_width = session->output_width,
		.screen_height = session->output_height,
		.theme = session->settings.theme,
		.audio = session->has_audio && process != &session->launcher,
		.background_audio = session->has_audio &&
				    process->background_audio,
		.vibration = session->has_vibrator &&
			     process != &session->launcher,
		.standby = session->standby_available &&
			   process == &session->launcher,
		.light_effects = configured_light_effects(session, process),
		.audio_available = session->audio_available,
	};

	fplinux_session_copy_value(message.app_id, sizeof(message.app_id),
				   process->policy.app_id);
	fplinux_session_copy_value(message.title, sizeof(message.title),
				   process->policy.title);
	fplinux_session_copy_value(message.selected_id,
				   sizeof(message.selected_id),
				   session->selected_id);
	fplinux_session_copy_value(message.locale, sizeof(message.locale),
				   session->settings.locale);
	fplinux_session_copy_value(message.input_locale,
				   sizeof(message.input_locale),
				   session->settings.input_locale);
	fplinux_ui_session_send(process->control_fd, &message);
	send_system_levels(session, process);
	if (process != &session->launcher) {
		struct fplinux_ui_session_message lifecycle = {
			.type = FPLINUX_UI_SESSION_LIFECYCLE,
			.lifecycle = process->policy.lifecycle,
		};

		fplinux_ui_session_send(process->control_fd, &lifecycle);
		send_activation(session, process);
	}
	send_active(session);
	if (process == &session->launcher)
		send_tasks(session);
}

static void finish_launch(struct fplinux_session *session)
{
	bool active = launch_in_progress(session) || session->launch_id[0];

	session->launch_starting = false;
	session->launch_retained = false;
	session->activation_ready = false;
	session->app_busy = false;
	session->app_busy_finishing = false;
	session->launch_id[0] = '\0';
	session->launch_title[0] = '\0';
	session->launch_shown = false;
	if (active)
		changed(session);
}

static void clear_pending_launch(struct fplinux_session *session)
{
	session->pending_id[0] = '\0';
}

static void clear_tasks_return(struct fplinux_session *session)
{
	session->launcher_restore_tasks = false;
	for (unsigned int i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i)
		session->tasks[i].close_return_tasks = false;
}

static bool leave_app(struct fplinux_session *session, bool retain);

static void finish_activation(struct fplinux_session *session)
{
	if (!session->launch_starting || !session->activation_ready ||
	    !session->app->policy.ready || !session->app->drawn)
		return;
	session->launch_starting = false;
	if (!session->app_busy && !session->app_busy_finishing)
		finish_launch(session);
}

void fplinux_session_cancel_launch(struct fplinux_session *session)
{
	struct itimerspec soon = { .it_value.tv_nsec = 1000000 };
	bool owns_operation =
		session->app && !session->pending_id[0] &&
		!strcmp(session->app->policy.app_id, session->launch_id);
	bool retained = session->launch_retained;

	if (!launch_in_progress(session))
		return;
	document_launch_result(session, FPLINUX_UI_DOCUMENT_CANCELLED, 0);
	clear_pending_launch(session);
	session->launcher_home_view = false;
	session->error[0] = '\0';
	/* Before the fork, the selected record may still be an unrelated task
	 * completing its Home handoff. Cancelling the new launch retains it. */
	if (owns_operation) {
		if (retained) {
			leave_app(session, true);
		} else {
			session->app->cancelled = true;
			request_close(session, session->app);
		}
	}
	finish_launch(session);
	send_active(session);
	changed(session);
	/* Shell cancellation also wakes the manager's close/restart timers. */
	timerfd_settime(session->timer_fd, 0, &soon, NULL);
}

static bool cancel_self_document(struct fplinux_session *session)
{
	struct document_request *request = &session->document;
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_DOCUMENT_RESULT,
		.document_status = FPLINUX_UI_DOCUMENT_CANCELLED,
	};
	struct process *handler = session->app;

	if (!request->self_target || !request->document_origin ||
	    request->restarting || !request->serial ||
	    request->handler_token != handler->policy.token ||
	    handler->control_fd < 0)
		return false;
	if (request->cancel_requested)
		return true;
	message.serial = request->serial;
	if (!fplinux_ui_session_send(handler->control_fd, &message))
		return false;
	request->cancel_requested = true;
	request->cancel_requested_ms = fplinux_session_now_ms(session);
	return true;
}

static void set_busy(struct fplinux_session *session,
		     const struct fplinux_ui_session_message *message)
{
	if (!app_in_foreground(session))
		return;
	if (message->enabled) {
		bool fresh = !launch_in_progress(session);

		if (fresh) {
			session->launch_retained = false;
			session->launch_ms = fplinux_session_now_ms(session);
			if (!++session->launch_generation)
				++session->launch_generation;
		}
		fplinux_session_copy_value(session->launch_id,
					   sizeof(session->launch_id),
					   session->app->policy.app_id);
		fplinux_session_copy_value(session->launch_title,
					   sizeof(session->launch_title),
					   message->title[0] ?
						   message->title :
						   session->app->policy.title);
		session->app_busy = true;
		session->app_busy_finishing = false;
		if (fresh && session->options.launch_frame)
			session->options.launch_frame(session->options.context,
						      -1, 0, 0);
	} else {
		if (session->app_busy)
			session->app_busy_finishing = true;
		session->app_busy = false;
	}
	send_active(session);
	changed(session);
}

/* Retaining a task never moves its record, peer or pidfd. */
static void park_app(struct fplinux_session *session)
{
	struct process *app = session->app;

	if (!app->policy.pid)
		return;
	app->policy.shown = false;
	app->leaving = false;
	app->park_on_leave = false;
	app->wake_due = false;
	app->wake_committed = false;
	set_lifecycle(session, app, FPLINUX_UI_SESSION_BACKGROUND);
	session->app = &session->idle_app;
	changed(session);
}

/*
 * A shown application leaves without keys, until the launcher draws its
 * replacement; hand_off() then closes it or retains it in one repaint.
 * Off-screen clients close/park at once. EXIT always closes.
 */
static void settings_gone(struct fplinux_session *session,
			  const struct process *process);

static bool leave_app(struct fplinux_session *session, bool retain)
{
	struct process *app = session->app;

	if (is_running(app) && app->policy.shown &&
	    !(session->held_scene & HELD_SCENE_LAUNCH))
		hold_scene(session, HELD_SCENE_HOME);
	if (!is_running(app) || app->leaving)
		return false;
	if (!session->pending_id[0])
		finish_launch(session);
	app->park_on_leave = retain;
	/* A brightness preview is a temporary foreground operation. */
	if (retain)
		settings_gone(session, app);
	set_lifecycle(session, app,
		      retain ? FPLINUX_UI_SESSION_BACKGROUND :
			       FPLINUX_UI_SESSION_CLOSING);
	if (!app->policy.shown || launcher_on_top(session) ||
	    session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF) {
		if (app->park_on_leave)
			park_app(session);
		else
			request_close(session, app);
		return true;
	}
	app->leaving = true;
	app->handoff_ms = fplinux_session_now_ms(session);
	if (!retain)
		fplinux_session_audio_gone(&session->audio, app->policy.pid,
					   app->handoff_ms);
	changed(session);
	return true;
}

static bool begin_launch(struct fplinux_session *session,
			 const struct fplinux_desktop_entry *entry,
			 enum fplinux_ui_session_activation activation,
			 int frame_fd, int width, int height)
{
	struct process *existing = task_for_id(session, entry->app_id);

	/* A full registry keeps its existing applications intact. */
	if (!existing && !free_task(session)) {
		fplinux_session_copy_value(
			session->error, sizeof(session->error), "tasks-full");
		send_active(session);
		return false;
	}
	session->launcher_restore_tasks = false;
	session->launcher_tasks_view = false;
	clear_pending_launch(session);
	fplinux_session_copy_value(session->pending_id,
				   sizeof(session->pending_id), entry->app_id);
	fplinux_session_copy_value(session->selected_id,
				   sizeof(session->selected_id), entry->app_id);
	fplinux_session_copy_value(session->launch_id,
				   sizeof(session->launch_id), entry->app_id);
	fplinux_session_copy_value(session->launch_title,
				   sizeof(session->launch_title), entry->title);
	session->launch_ms = fplinux_session_now_ms(session);
	session->launch_starting = true;
	session->launch_activation = activation;
	session->launch_retained = existing != NULL;
	session->activation_ready = false;
	session->app_busy = false;
	session->app_busy_finishing = false;
	if (!++session->launch_generation)
		++session->launch_generation;
	session->error[0] = '\0';
	hold_scene(session, HELD_SCENE_LAUNCH);
	/* The shell copies the launch card before fullscreen releases its owner. */
	if (session->options.launch_frame)
		session->options.launch_frame(session->options.context,
					      frame_fd, width, height);
	send_active(session);
	leave_app(session, true);
	if (entry->mode == FPLINUX_UI_SESSION_FULLSCREEN)
		request_close(session, &session->launcher);
	send_active(session);
	changed(session);
	return true;
}

static void launch(struct fplinux_session *session, const char *id,
		   enum fplinux_ui_session_activation activation, int frame_fd,
		   int width, int height)
{
	struct fplinux_desktop_entry entry;

	/* An impatient second press cannot replace the operation being cancelled. */
	if (launch_in_progress(session))
		return;
	clear_pending_launch(session);
	if (!read_entry(session, id, &entry) ||
	    entry.mode == FPLINUX_UI_SESSION_LAUNCHER) {
		fplinux_session_copy_value(session->error,
					   sizeof(session->error),
					   "app-unavailable");
		send_active(session);
		return;
	}
	if (activation == FPLINUX_UI_SESSION_ACTIVATION_OPEN) {
		struct process *existing = task_for_id(session, id);

		if (existing)
			existing->return_origin = 0;
		if (existing &&
		    session->document.handler_token == existing->policy.token)
			session->document.detached = true;
	}
	begin_launch(session, &entry, activation, frame_fd, width, height);
}

static void open_document_with(struct fplinux_session *session, const char *id)
{
	struct fplinux_desktop_entry entry;
	struct document_request *request = &session->document;
	struct process *origin = task_for_token(session, request->origin_token);
	struct process *handler = task_for_id(session, id);
	int error = fplinux_ui_session_document_path_error(request->path);

	if (error || !read_entry(session, id, &entry) ||
	    entry.mode == FPLINUX_UI_SESSION_LAUNCHER ||
	    (!request->system_handler &&
	     !fplinux_desktop_entry_handles(&entry, request->path))) {
		document_result(session, FPLINUX_UI_DOCUMENT_ERROR,
				error ? error : ENOENT);
		return;
	}
	if (!handler && !free_task(session)) {
		document_result(session, FPLINUX_UI_DOCUMENT_ERROR, EUSERS);
		return;
	}
	if (origin && origin == handler) {
		request->self_target = true;
		request->self_return_origin = origin->return_origin;
	}
	fplinux_session_copy_value(request->handler_id,
				   sizeof(request->handler_id), id);
	if (!begin_launch(session, &entry, FPLINUX_UI_SESSION_ACTIVATION_OPEN,
			  -1, 0, 0)) {
		document_result(session, FPLINUX_UI_DOCUMENT_ERROR, EBUSY);
		return;
	}
	request->serial = session->launch_generation;
}

static int compare_document_choices(const void *first, const void *second)
{
	const struct fplinux_ui_session_document_choice *left = first;
	const struct fplinux_ui_session_document_choice *right = second;
	int order = strcmp(left->title, right->title);

	return order ? order : strcmp(left->app_id, right->app_id);
}

static bool bluetooth_powered(const struct fplinux_session *session)
{
	return session->bluetooth_power_status.available &&
	       session->bluetooth_power_status.powered;
}

static void open_document(struct fplinux_session *session,
			  struct process *origin,
			  const struct fplinux_ui_session_message *message)
{
	struct fplinux_ui_session_message choices = {
		.type = FPLINUX_UI_SESSION_DOCUMENT_CHOICES,
		.serial = message->serial,
	};
	DIR *directory;
	struct dirent *item;
	int error = 0;

	if (origin != session->app || !app_in_foreground(session) ||
	    session->power.locked || session->document.request_id ||
	    launch_in_progress(session)) {
		struct fplinux_ui_session_message busy = {
			.type = FPLINUX_UI_SESSION_DOCUMENT_RESULT,
			.serial = message->serial,
			.document_status = FPLINUX_UI_DOCUMENT_ERROR,
			.document_error = EBUSY,
		};

		fplinux_ui_session_send(origin->control_fd, &busy);
		return;
	}
	session->document.request_id = message->serial;
	session->document.origin_token = origin->policy.token;
	if (message->type == FPLINUX_UI_SESSION_OPEN_FILE)
		session->document.document_origin = message->document_origin;
	fplinux_session_copy_value(session->document.path,
				   sizeof(session->document.path),
				   message->path);
	error = fplinux_ui_session_document_path_error(message->path);
	if (error) {
		document_result(session, FPLINUX_UI_DOCUMENT_ERROR, error);
		return;
	}
	if (message->type == FPLINUX_UI_SESSION_BLUETOOTH_SEND) {
		if (!bluetooth_powered(session)) {
			document_result(session, FPLINUX_UI_DOCUMENT_ERROR,
					ENODEV);
			return;
		}
		session->document.system_handler = true;
		open_document_with(session, FPLINUX_SESSION_SETTINGS);
		return;
	}
	directory = opendir(session->options.applications);
	if (!directory) {
		document_result(session, FPLINUX_UI_DOCUMENT_ERROR, errno);
		return;
	}
	while ((item = readdir(directory))) {
		struct fplinux_desktop_entry entry;
		struct fplinux_ui_session_document_choice *choice;
		char id[FPLINUX_UI_SESSION_ID_BYTES];
		size_t bytes = strlen(item->d_name);

		if (bytes <= 8 || bytes - 8 >= sizeof(id) ||
		    strcmp(item->d_name + bytes - 8, ".desktop"))
			continue;
		memcpy(id, item->d_name, bytes - 8);
		id[bytes - 8] = '\0';
		if (!read_entry(session, id, &entry) ||
		    entry.mode == FPLINUX_UI_SESSION_LAUNCHER ||
		    !fplinux_desktop_entry_handles(&entry, message->path))
			continue;
		if (choices.document_choice_count ==
		    FPLINUX_UI_SESSION_DOCUMENT_CHOICE_MAX) {
			error = EOVERFLOW;
			break;
		}
		choice = &choices.document_choices
				  [choices.document_choice_count++];
		fplinux_session_copy_value(
			choice->app_id, sizeof(choice->app_id), entry.app_id);
		fplinux_session_copy_value(choice->title, sizeof(choice->title),
					   entry.title);
		if (entry.icon_valid)
			fplinux_session_copy_value(
				choice->icon, sizeof(choice->icon), entry.icon);
	}
	closedir(directory);
	if (error || !choices.document_choice_count)
		document_result(session, FPLINUX_UI_DOCUMENT_ERROR,
				error ? error : ENOEXEC);
	else if (choices.document_choice_count == 1)
		open_document_with(session, choices.document_choices[0].app_id);
	else {
		qsort(choices.document_choices, choices.document_choice_count,
		      sizeof(choices.document_choices[0]),
		      compare_document_choices);
		fplinux_ui_session_send(origin->control_fd, &choices);
	}
}

static void bluetooth_ready(struct fplinux_session *session,
			    struct process *process)
{
	struct fplinux_ui_session_message ready = {
		.type = FPLINUX_UI_SESSION_BLUETOOTH_READY,
	};

	if (!process || process->control_fd < 0 || process->policy.closing)
		return;
	if (!strcmp(process->policy.app_id, FPLINUX_SESSION_SETTINGS))
		ready.enabled = bluetooth_powered(session) &&
				!session->settings.bluetooth_receive_disabled &&
				session->bluetooth_receive_ready;
	else if (!strcmp(process->policy.app_id, FPLINUX_SESSION_FILES))
		ready.enabled = bluetooth_powered(session);
	else
		return;
	fplinux_ui_session_send(process->control_fd, &ready);
}

/* A single installed handler can be opened without a second selection. */
static void bluetooth_find_handler(struct fplinux_session *session)
{
	struct fplinux_desktop_entry entry;
	DIR *directory = opendir(session->options.applications);
	struct dirent *item;

	session->bluetooth_handler_id[0] = '\0';
	if (!directory)
		return;
	while ((item = readdir(directory))) {
		char id[FPLINUX_UI_SESSION_ID_BYTES];
		size_t bytes = strlen(item->d_name);

		if (bytes <= 8 || bytes - 8 >= sizeof(id) ||
		    strcmp(item->d_name + bytes - 8, ".desktop"))
			continue;
		memcpy(id, item->d_name, bytes - 8);
		id[bytes - 8] = '\0';
		if (!read_entry(session, id, &entry) ||
		    entry.mode == FPLINUX_UI_SESSION_LAUNCHER ||
		    !fplinux_desktop_entry_handles(
			    &entry, session->bluetooth_received_path))
			continue;
		if (session->bluetooth_handler_id[0]) {
			session->bluetooth_handler_id[0] = '\0';
			break;
		}
		strcpy(session->bluetooth_handler_id, id);
	}
	closedir(directory);
}

static void clear_bluetooth_prompt(struct fplinux_session *session)
{
	memset(&session->bluetooth_prompt, 0,
	       sizeof(session->bluetooth_prompt));
	session->bluetooth_drawn_id = 0;
	session->bluetooth_hidden_id = 0;
}

static void bluetooth_event(struct fplinux_session *session,
			    const struct fplinux_session_bluetooth_event *event)
{
	struct fplinux_ui_bluetooth_prompt *prompt = &session->bluetooth_prompt;
	bool old_ready = session->bluetooth_receive_ready;

	switch (event->state) {
	case FPLINUX_SESSION_BLUETOOTH_READY:
		session->bluetooth_receive_ready = true;
		break;
	case FPLINUX_SESSION_BLUETOOTH_OFF:
	case FPLINUX_SESSION_BLUETOOTH_UNAVAILABLE:
	case FPLINUX_SESSION_BLUETOOTH_BUSY:
		session->bluetooth_receive_ready = false;
		if (prompt->phase == FPLINUX_UI_BLUETOOTH_OFFER)
			clear_bluetooth_prompt(session);
		break;
	case FPLINUX_SESSION_BLUETOOTH_STOPPED:
		session->bluetooth_receive_ready = false;
		if (prompt->phase == FPLINUX_UI_BLUETOOTH_OFFER ||
		    prompt->phase == FPLINUX_UI_BLUETOOTH_RECEIVING)
			clear_bluetooth_prompt(session);
		break;
	case FPLINUX_SESSION_BLUETOOTH_CLEARED:
		if (event->id == prompt->id)
			clear_bluetooth_prompt(session);
		break;
	case FPLINUX_SESSION_BLUETOOTH_OFFER:
		if (!bluetooth_powered(session) ||
		    session->settings.bluetooth_receive_disabled) {
			fplinux_session_bluetooth_decide(session->bluetooth,
							 event->id, false);
			break;
		}
		clear_bluetooth_prompt(session);
		prompt->id = event->id;
		prompt->phase = FPLINUX_UI_BLUETOOTH_OFFER;
		fplinux_session_copy_value(prompt->peer, sizeof(prompt->peer),
					   event->peer);
		fplinux_session_copy_value(prompt->filename,
					   sizeof(prompt->filename),
					   event->filename);
		prompt->total_bytes = event->total_bytes;
		prompt->total_known = event->total_known;
		if (!session->power.locked)
			fplinux_session_power_activity(
				&session->power, false,
				fplinux_session_now_ms(session));
		break;
	case FPLINUX_SESSION_BLUETOOTH_TRANSFERRING:
		if (event->id == prompt->id) {
			prompt->phase = FPLINUX_UI_BLUETOOTH_RECEIVING;
			prompt->transferred_bytes = event->transferred_bytes;
			prompt->total_bytes = event->total_bytes;
			prompt->total_known = event->total_known;
		}
		break;
	case FPLINUX_SESSION_BLUETOOTH_COMPLETE:
	case FPLINUX_SESSION_BLUETOOTH_FAILED:
		if (event->id != prompt->id)
			break;
		prompt->phase =
			event->state == FPLINUX_SESSION_BLUETOOTH_COMPLETE ?
				FPLINUX_UI_BLUETOOTH_COMPLETE :
				FPLINUX_UI_BLUETOOTH_FAILED;
		if (event->filename[0])
			fplinux_session_copy_value(prompt->filename,
						   sizeof(prompt->filename),
						   event->filename);
		if (prompt->phase == FPLINUX_UI_BLUETOOTH_COMPLETE) {
			fplinux_session_copy_value(
				session->bluetooth_received_path,
				sizeof(session->bluetooth_received_path),
				event->path);
			bluetooth_find_handler(session);
			prompt->can_open = session->bluetooth_handler_id[0] !=
					   '\0';
		}
		break;
	}
	if (old_ready != session->bluetooth_receive_ready)
		bluetooth_ready(session,
				task_for_id(session, FPLINUX_SESSION_SETTINGS));
}

static void
bluetooth_receive_setting(struct fplinux_session *session,
			  struct process *process,
			  const struct fplinux_ui_session_message *message)
{
	const struct fplinux_ui_setting *setting = &message->setting;
	bool set = setting->operation == FPLINUX_UI_SETTING_SET;
	bool enabled = setting->value.enabled;

	if (set) {
		if (!fplinux_session_bluetooth_configure(
			    session->bluetooth, bluetooth_powered(session),
			    enabled)) {
			fplinux_session_setting_error(process, message,
						      "unavailable");
			return;
		}
		session->settings.bluetooth_receive_disabled = !enabled;
		bluetooth_ready(session, process);
		if (!enabled && session->bluetooth_prompt.phase ==
					FPLINUX_UI_BLUETOOTH_OFFER) {
			clear_bluetooth_prompt(session);
			send_active(session);
			changed(session);
		}
		session->settings_retry_delay_ms = 0;
		fplinux_session_save_settings(session);
	}
	fplinux_session_setting_reply(
		session, process, setting->kind,
		fplinux_session_settings_value(&session->settings,
					       setting->kind),
		message->serial, set);
}

static void bluetooth_action(struct fplinux_session *session,
			     const struct fplinux_ui_session_message *message)
{
	struct fplinux_ui_bluetooth_prompt *prompt = &session->bluetooth_prompt;
	const char *action = message->value;

	if (!bluetooth_due(session) || message->serial != prompt->id ||
	    prompt->id != session->bluetooth_drawn_id ||
	    prompt->phase != session->bluetooth_drawn_phase)
		return;
	switch (prompt->phase) {
	case FPLINUX_UI_BLUETOOTH_OFFER: {
		bool accept = !strcmp(action, "accept");

		if (!accept && strcmp(action, "decline"))
			return;
		if (session->bluetooth &&
		    fplinux_session_bluetooth_decide(session->bluetooth,
						     prompt->id, accept) &&
		    accept) {
			prompt->phase = FPLINUX_UI_BLUETOOTH_RECEIVING;
		} else {
			clear_bluetooth_prompt(session);
		}
		break;
	}
	case FPLINUX_UI_BLUETOOTH_RECEIVING:
		if (!strcmp(action, "hide"))
			session->bluetooth_hidden_id = prompt->id;
		else if (!strcmp(action, "cancel") &&
			 fplinux_session_bluetooth_decide(session->bluetooth,
							  prompt->id, false))
			session->bluetooth_hidden_id = prompt->id;
		break;
	case FPLINUX_UI_BLUETOOTH_COMPLETE:
		if ((!strcmp(action, "folder") || !strcmp(action, "open")) &&
		    !session->document.request_id &&
		    !launch_in_progress(session)) {
			bool open = !strcmp(action, "open") && prompt->can_open;

			session->document.request_id = prompt->id;
			session->document.system_handler = !open;
			if (app_in_foreground(session))
				session->document.origin_token =
					session->app->policy.token;
			fplinux_session_copy_value(
				session->document.path,
				sizeof(session->document.path),
				session->bluetooth_received_path);
			clear_bluetooth_prompt(session);
			open_document_with(
				session, open ? session->bluetooth_handler_id :
						FPLINUX_SESSION_FILES);
		} else if (!strcmp(action, "close")) {
			clear_bluetooth_prompt(session);
		}
		break;
	case FPLINUX_UI_BLUETOOTH_FAILED:
		if (!strcmp(action, "close"))
			clear_bluetooth_prompt(session);
		break;
	case FPLINUX_UI_BLUETOOTH_IDLE:
		break;
	}
	send_active(session);
	changed(session);
}

void fplinux_session_home(struct fplinux_session *session)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_HOME,
	};
	unsigned int i;

	cancel_manual_standby(session, NULL);
	if (session->document.handler_id[0] && !document_delivered(session))
		document_result(session, FPLINUX_UI_DOCUMENT_CANCELLED, 0);
	session->return_token = 0;
	clear_pending_launch(session);
	finish_launch(session);
	clear_tasks_return(session);
	for (i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i)
		session->tasks[i].close_activate = false;
	/* Home preserves the decision, but no longer waits for its hidden frame. */
	if (app_in_foreground(session) && session->app->policy.shown)
		hold_scene(session, HELD_SCENE_HOME);
	release_scene(session, HELD_SCENE_CLOSE);
	/* The launcher shows its home view once the application is gone. */
	if (session->launcher.control_fd >= 0)
		fplinux_ui_session_send(session->launcher.control_fd, &message);
	session->launcher_home_view = true;
	session->launcher_tasks_view = false;
	session->launcher_quick_settings_view = false;
	leave_app(session, true);
	send_active(session);
}

static bool return_to_document_origin(struct fplinux_session *session,
				      struct process *process, bool retain)
{
	struct process *origin =
		task_for_token(session, process->return_origin);
	struct fplinux_desktop_entry entry;

	if (!origin || !is_running(origin) || session->pending_id[0] ||
	    !read_entry(session, origin->policy.app_id, &entry) ||
	    entry.mode == FPLINUX_UI_SESSION_LAUNCHER)
		return false;
	finish_launch(session);
	/* Keep the current scene until the caller and its bars can replace it. */
	hold_scene(session, HELD_SCENE_LAUNCH);
	if (!retain)
		request_close(session, process);
	if (begin_launch(session, &entry, FPLINUX_UI_SESSION_ACTIVATION_RESUME,
			 -1, 0, 0))
		process->return_origin = 0;
	return true;
}

static void back_keep_running(struct fplinux_session *session,
			      struct process *process)
{
	if (process != session->app || !app_in_foreground(session) ||
	    process->close_serial || clock_due(session))
		return;
	session->launcher_home_view = false;
	if (return_to_document_origin(session, process, true))
		return;
	leave_app(session, true);
	send_active(session);
}

static void finish_user_close(struct fplinux_session *session,
			      struct process *process)
{
	struct document_request *request = &session->document;
	bool return_tasks = process->close_return_tasks;

	/* Replies to a document are ignored after the final CLOSE. */
	if (request->request_id && request->waiting && !request->restarting &&
	    request->handler_token == process->policy.token)
		report_document_result(session, FPLINUX_UI_DOCUMENT_CANCELLED,
				       0, !return_tasks);
	process->close_serial = 0;
	process->close_waiting = false;
	process->close_activate = false;
	process->close_return_tasks = false;
	if (return_tasks) {
		/* Explicit task closure supersedes a document's earlier return. */
		process->return_origin = 0;
		session->launcher_tasks_view = true;
		session->launcher_restore_tasks = true;
	}
	if (process != session->app) {
		if (session->close_pid == process->policy.pid &&
		    session->close_token == process->policy.token)
			release_scene(session, HELD_SCENE_CLOSE);
		request_close(session, process);
		if (return_tasks)
			send_active(session);
		return;
	}
	process->park_on_leave = false;
	if (process->policy.shown)
		hold_scene(session, HELD_SCENE_HOME);
	if (session->close_pid == process->policy.pid &&
	    session->close_token == process->policy.token)
		release_scene(session, HELD_SCENE_CLOSE);
	if (!return_tasks && app_in_foreground(session)) {
		session->launcher_home_view = false;
		if (return_to_document_origin(session, process, false))
			return;
	}
	if (process->leaving)
		request_close(session, process);
	else
		leave_app(session, false);
	send_active(session);
}

static void prepare_user_close(struct fplinux_session *session,
			       struct process *process)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_PREPARE_CLOSE,
	};

	if (!is_running(process) || process->policy.closing)
		return;
	if (process->close_serial && !process->close_waiting)
		return;
	if (!process->close_serial) {
		if (!++session->next_close_serial)
			++session->next_close_serial;
		process->close_serial = session->next_close_serial;
		process->close_requested_ms = fplinux_session_now_ms(session);
	}
	/* Capture before PREPARE_CLOSE can replace a covering menu or dialog. */
	hold_scene(session, HELD_SCENE_CLOSE);
	session->close_pid = process->policy.pid;
	session->close_token = process->policy.token;
	session->close_scene_serial = process->close_serial;
	session->close_frame_ready = false;
	process->close_activate = process != session->app;
	message.serial = process->close_serial;
	fplinux_session_copy_value(message.reason, sizeof(message.reason),
				   "exit");
	if (process->control_fd < 0 ||
	    !fplinux_ui_session_send(process->control_fd, &message))
		finish_user_close(session, process);
	changed(session);
}

static void close_reply(struct fplinux_session *session,
			struct process *process,
			const struct fplinux_ui_session_message *message)
{
	if (!process->close_serial ||
	    process->close_serial != message->serial || process->policy.closing)
		return;
	if (message->close_response == FPLINUX_UI_SESSION_CLOSE_READY) {
		if (session->document.restarting &&
		    session->document.handler_token == process->policy.token) {
			release_scene(session, HELD_SCENE_CLOSE);
			request_close(session, process);
		} else {
			finish_user_close(session, process);
		}
	} else if (message->close_response == FPLINUX_UI_SESSION_CLOSE_CANCEL) {
		if (session->document.restarting &&
		    session->document.handler_token == process->policy.token)
			document_result(session, FPLINUX_UI_DOCUMENT_CANCELLED,
					0);
		process->close_serial = 0;
		process->close_waiting = false;
		process->close_activate = false;
		process->close_return_tasks = false;
		if (process != session->app &&
		    session->close_pid == process->policy.pid &&
		    session->close_token == process->policy.token)
			release_scene(session, HELD_SCENE_CLOSE);
	} else if (message->close_response == FPLINUX_UI_SESSION_CLOSE_WAIT) {
		process->close_waiting = true;
		process->close_activate &= process != session->app;
	}
	changed(session);
}

static bool owns_document_request(const struct document_request *request,
				  const struct process *process,
				  uint32_t serial)
{
	return request->request_id && serial && request->serial == serial &&
	       request->handler_token == process->policy.token &&
	       !process->policy.closing;
}

static void set_document_return_origin(struct process *process,
				       const struct document_request *request)
{
	if (request->detached)
		process->return_origin = 0;
	else if (request->self_target)
		process->return_origin = request->self_return_origin;
	else
		process->return_origin = request->origin_token;
}

static void
handler_document_result(struct fplinux_session *session,
			struct process *process,
			const struct fplinux_ui_session_message *message)
{
	struct document_request *request = &session->document;
	bool owns_launch = session->launch_starting &&
			   request->serial == session->launch_generation &&
			   process == session->app;

	if (!owns_document_request(request, process, message->serial))
		return;
	if (message->document_status == FPLINUX_UI_DOCUMENT_RESTART_REQUIRED) {
		if (request->restarted) {
			document_result(session, FPLINUX_UI_DOCUMENT_ERROR,
					ENOTSUP);
			if (owns_launch)
				finish_launch(session);
			return;
		}
		request->restarted = true;
		request->restarting = true;
		request->waiting = true;
		/* The existing close callback owns the only ready/cancel/wait decision. */
		if (owns_launch) {
			finish_launch(session);
			send_active(session);
		}
		prepare_user_close(session, process);
		return;
	}
	if (message->document_status == FPLINUX_UI_DOCUMENT_WAIT) {
		request->waiting = true;
		document_result(session, FPLINUX_UI_DOCUMENT_WAIT, 0);
		return;
	}
	if (message->document_status == FPLINUX_UI_DOCUMENT_ACCEPTED) {
		set_document_return_origin(process, request);
		if (owns_launch) {
			session->activation_ready = true;
			finish_activation(session);
		}
	} else {
		if (request->self_target && request->document_origin &&
		    !task_for_token(session, request->origin_token))
			set_document_return_origin(process, request);
		if (owns_launch)
			finish_launch(session);
	}
	document_result(session, message->document_status,
			message->document_error);
	send_active(session);
	changed(session);
}

/* ---- Lights: backlight through the brightness service, keypad LED ---- */

static void brightness_lost(struct fplinux_session *session,
			    const char *operation)
{
	int error = errno;

	if (!session->brightness_failed)
		fprintf(stderr,
			"fplinux-session: brightness service %s failed: %s\n",
			operation, strerror(errno));
	session->brightness_failed = true;
	session->brightness_known = false;
	fplinux_brightness_close(&session->brightness);
	session->brightness_leased = false;
	session->brightness_shown = -1;
	session->brightness_retry_ms = fplinux_session_now_ms(session) +
				       FPLINUX_SESSION_BRIGHTNESS_RETRY_MS;
	errno = error;
}

static bool brightness_connect(struct fplinux_session *session)
{
	struct timeval timeout = {
		.tv_usec = FPLINUX_SESSION_BRIGHTNESS_TIMEOUT_MS * 1000,
	};
	unsigned int level;

	if (session->brightness.fd >= 0)
		return true;
	if (!session->options.brightness_socket ||
	    fplinux_session_now_ms(session) < session->brightness_retry_ms) {
		errno = session->options.brightness_socket ? EAGAIN : ENODEV;
		return false;
	}
	if (fplinux_brightness_connect(&session->brightness,
				       session->options.brightness_socket) <
	    0) {
		brightness_lost(session, "connection");
		return false;
	}
	/* A stalled service must not stall the compositor. */
	setsockopt(session->brightness.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout,
		   sizeof(timeout));
	setsockopt(session->brightness.fd, SOL_SOCKET, SO_SNDTIMEO, &timeout,
		   sizeof(timeout));
	session->brightness_leased = false;
	session->brightness_shown = -1;
	if (session->brightness_pending_set) {
		if (fplinux_brightness_set(&session->brightness,
					   session->user_level) < 0) {
			brightness_lost(session, "set");
			return false;
		}
		session->brightness_pending_set = false;
	}
	if (fplinux_brightness_get(&session->brightness, &level) < 0) {
		brightness_lost(session, "get");
		return false;
	}
	session->user_level = level;
	session->brightness_applied = level;
	session->brightness_known = true;
	if (session->brightness_failed)
		fprintf(stderr, "fplinux-session: brightness service ready\n");
	session->brightness_failed = false;
	return true;
}

/* Negative level releases the lease and restores the user's level. */
static bool show_backlight(struct fplinux_session *session, int level)
{
	if (level < 0 && !session->brightness_leased &&
	    !session->brightness_pending_set)
		return true;
	if (level >= 0 && session->brightness_leased &&
	    session->brightness_shown == level)
		return true;
	if (!brightness_connect(session))
		return false;
	if (level < 0) {
		if (session->brightness_leased &&
		    fplinux_brightness_release(&session->brightness) < 0) {
			brightness_lost(session, "release");
			return false;
		}
		session->brightness_leased = false;
		session->brightness_shown = -1;
		return true;
	}
	if (!session->brightness_leased) {
		if (fplinux_brightness_claim(&session->brightness) < 0) {
			brightness_lost(session, "claim");
			return false;
		}
		session->brightness_leased = true;
	}
	if (fplinux_brightness_show(&session->brightness, (unsigned int)level) <
	    0) {
		brightness_lost(session, "show");
		return false;
	}
	session->brightness_shown = level;
	return true;
}

static void open_keypad_light(struct fplinux_session *session)
{
	const char *directory = session->options.leds_dir;
	char path[512];

	if (!directory)
		return;
	if (fplinux_keypad_light_find(path, sizeof(path), directory) < 0)
		return;
	session->led_open =
		fplinux_keypad_light_open(&session->keypad_light, path) == 0;
}

static bool show_keypad_light(struct fplinux_session *session, bool lit)
{
	if (!session->led_open) {
		errno = ENODEV;
		return false;
	}
	if (session->led_state == (int)lit)
		return true;
	if (fplinux_keypad_light_set(&session->keypad_light, lit) < 0)
		return false;
	session->led_state = lit;
	return true;
}

static unsigned int dim_level(unsigned int user_level)
{
	unsigned int level = user_level / 3;

	if (!level)
		level = 1;
	return level < user_level ? level : user_level;
}

static bool light_effect_eligible(const struct fplinux_session *session,
				  const struct process *process)
{
	return process == session->app && app_in_foreground(session) &&
	       process->control_fd >= 0 && process->policy.ready &&
	       process->policy.shown && process->visible &&
	       process->policy.lifecycle == FPLINUX_UI_SESSION_FOREGROUND &&
	       !process->close_serial && !session->power.locked &&
	       session->power.display == FPLINUX_UI_SESSION_DISPLAY_ON &&
	       !session->light_pending && !notice_due(session) &&
	       !clock_due(session) && !launch_in_progress(session) &&
	       !session->held_scene;
}

static void clear_light_effect(struct fplinux_session *session)
{
	session->light_effect_pid = 0;
	session->light_effect_token = 0;
	session->light_effect_serial = 0;
	memset(&session->light_effect, 0, sizeof(session->light_effect));
}

static void light_effect_error(struct process *process, uint32_t serial,
			       const char *reason, int error)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_ERROR,
		.serial = serial,
	};

	if (!process || process->control_fd < 0)
		return;
	fprintf(stderr, "fplinux-session: light effect serial=%u failed: %s\n",
		serial, strerror(error));
	fplinux_session_copy_value(message.name, sizeof(message.name),
				   "light_effect");
	fplinux_session_copy_value(message.reason, sizeof(message.reason),
				   reason);
	fplinux_ui_session_send(process->control_fd, &message);
}

/* Returns the first failure affecting a selected or just-released resource. */
static int apply_light_policy(struct fplinux_session *session,
			      unsigned int required)
{
	enum fplinux_ui_session_display display = session->power.display;
	const struct fplinux_ui_light_effect *effect = &session->light_effect;
	int level = -1, error = 0;
	bool keypad;

	if (!session->brightness_known && session->brightness.fd < 0 &&
	    !brightness_connect(session) &&
	    (required & FPLINUX_UI_LIGHT_SCREEN))
		error = errno;

	if (session->light_pending)
		display = FPLINUX_UI_SESSION_DISPLAY_OFF;
	keypad = display == FPLINUX_UI_SESSION_DISPLAY_ON;
	if (display == FPLINUX_UI_SESSION_DISPLAY_DIM)
		level = (int)dim_level(session->user_level);
	else if (display == FPLINUX_UI_SESSION_DISPLAY_OFF)
		level = 0;
	if (effect->resources & FPLINUX_UI_LIGHT_SCREEN)
		level = (int)effect->display_level;
	if (effect->resources & FPLINUX_UI_LIGHT_KEYPAD)
		keypad = effect->keypad_on;
	if (!show_keypad_light(session, keypad) && !error &&
	    (required & FPLINUX_UI_LIGHT_KEYPAD))
		error = errno;
	if (!show_backlight(session, level) && !error &&
	    (required & FPLINUX_UI_LIGHT_SCREEN))
		error = errno;
	return error;
}

static void apply_lights(struct fplinux_session *session)
{
	struct process *owner =
		process_for_pid(session, session->light_effect_pid);
	unsigned int resources = session->light_effect.resources;
	uint32_t serial = session->light_effect_serial;
	int error;

	if (owner && owner->policy.token != session->light_effect_token)
		owner = NULL;
	if (resources && (!owner || !light_effect_eligible(session, owner)))
		clear_light_effect(session);
	error = apply_light_policy(session, resources);
	if (!error)
		return;
	clear_light_effect(session);
	apply_light_policy(session, 0);
	light_effect_error(owner, serial, "unavailable", error);
}

static void
handle_light_effect(struct fplinux_session *session, struct process *process,
		    const struct fplinux_ui_session_message *request)
{
	unsigned int resources = request->light_effect.resources;
	unsigned int supported = configured_light_effects(session, process);
	unsigned int released = 0;
	int error = 0;

	if (resources & ~supported) {
		light_effect_error(process, request->serial, "unsupported",
				   ENOTSUP);
		return;
	}
	if (resources && !light_effect_eligible(session, process)) {
		light_effect_error(process, request->serial, "not-visible",
				   EAGAIN);
		return;
	}
	if (session->light_effect_pid == process->policy.pid &&
	    session->light_effect_token == process->policy.token)
		released = session->light_effect.resources;
	if (resources) {
		session->light_effect_pid = process->policy.pid;
		session->light_effect_token = process->policy.token;
		session->light_effect_serial = request->serial;
		session->light_effect = request->light_effect;
	} else if (released) {
		clear_light_effect(session);
	}
	if (resources || released)
		error = apply_light_policy(session, resources | released);
	if (error) {
		clear_light_effect(session);
		apply_light_policy(session, 0);
		light_effect_error(process, request->serial, "unavailable",
				   error);
	} else {
		fplinux_ui_session_send(process->control_fd, request);
	}
}

/*
 * A charger replaces a battery notice; otherwise each alert of the discharge
 * cycle raises its notice, critical over low, until the launcher dismisses it.
 */
static void check_battery(struct fplinux_session *session)
{
	enum fplinux_session_battery_alert alert;

	if (!session->battery.known)
		return;
	alert = fplinux_session_battery_alert(
		&session->battery_alerts,
		fplinux_session_battery_percent(&session->battery),
		fplinux_session_battery_raw_percent(&session->battery),
		session->charger_online);
	if (session->charger_online) {
		session->battery_notice = FPLINUX_SESSION_BATTERY_ALERT_NONE;
		session->battery_notice_drawn = false;
	} else if (alert > session->battery_notice) {
		fprintf(stderr, "fplinux-session: battery %s at %d%%\n",
			alert == FPLINUX_SESSION_BATTERY_ALERT_CRITICAL ?
				"critical" :
				"low",
			fplinux_session_battery_raw_percent(&session->battery));
		session->battery_notice = alert;
		session->battery_notice_drawn = false;
	}
}

/*
 * The phone charger raises no uevent, so the state is polled every 2 s. The
 * battery is read every minute while the display is on or dimmed, and at once
 * after it was off.
 */
static void poll_power(struct fplinux_session *session, uint64_t time)
{
	struct fplinux_session_supply_sample sample;
	bool battery;

	if (!session->options.power_supply_dir)
		return;
	if (session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF)
		session->battery_poll_ms = 0;
	battery = session->power.display != FPLINUX_UI_SESSION_DISPLAY_OFF &&
		  time >= session->battery_poll_ms;
	if (!battery && time < session->charger_poll_ms)
		return;
	session->charger_poll_ms = time + FPLINUX_SESSION_CHARGER_POLL_MS;
	fplinux_session_supply_read(session->options.power_supply_dir, battery,
				    &sample);
	if (session->charger_known &&
	    sample.charging != session->charger_online) {
		fprintf(stderr, "fplinux-session: charger %s\n",
			sample.charging ? "connected" : "disconnected");
		if (session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF) {
			fplinux_session_supply_read(
				session->options.power_supply_dir, true,
				&sample);
			battery = true;
		}
		fplinux_session_power_activity(&session->power, true, time);
	}
	session->charger_known = true;
	session->charger_online = sample.charging;
	if (battery) {
		session->battery_poll_ms =
			time + FPLINUX_SESSION_BATTERY_POLL_MS;
		fplinux_session_battery_update(&session->battery, &sample,
					       time);
	}
	check_battery(session);
}

/* ---- Visibility, keep-screen-on and settings ---- */

static bool is_visible(const struct fplinux_session *session,
		       const struct process *process)
{
	if (session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF)
		return false;
	/* The launcher draws the bars or the lock screen whenever it runs. */
	if (process == &session->launcher)
		return true;
	return process == session->app && !process->leaving &&
	       process->policy.lifecycle == FPLINUX_UI_SESSION_FOREGROUND &&
	       !launcher_on_top(session);
}

static void update_visibility(struct fplinux_session *session)
{
	unsigned int i;

	for (i = 0; i <= FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		struct process *process = process_at(session, i);
		struct fplinux_ui_session_message message = {
			.type = FPLINUX_UI_SESSION_VISIBILITY,
		};

		if (!is_running(process) || process->control_fd < 0)
			continue;
		message.visible = is_visible(session, process);
		if (message.visible == process->visible)
			continue;
		if (message.visible)
			send_system_levels(session, process);
		if (!fplinux_ui_session_send(process->control_fd, &message))
			continue;
		process->visible = message.visible;
		process->wake_due = message.visible && session->light_pending;
		process->wake_committed = false;
	}
}

static bool foreground_media_eligible(const struct fplinux_session *session)
{
	const struct process *app = session->app;

	return is_running(app) && app->control_fd >= 0 && !app->leaving &&
	       app->visible && is_visible(session, app);
}

static void vibration_error(struct fplinux_session *session, int error)
{
	struct process *owner =
		process_for_pid(session, session->vibration_pid);
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_ERROR,
	};

	fprintf(stderr, "fplinux-session: vibration failed: %s\n",
		strerror(error));
	if (!owner || owner->control_fd < 0)
		return;
	fplinux_session_copy_value(message.name, sizeof(message.name),
				   "vibration");
	fplinux_session_copy_value(message.reason, sizeof(message.reason),
				   strerror(error));
	fplinux_ui_session_send(owner->control_fd, &message);
}

static void show_vibration(struct fplinux_session *session, bool on)
{
	bool ok;

	if (session->vibrating == on)
		return;
	if (session->options.vibrate)
		ok = session->options.vibrate(session->options.context, on);
	else
		ok = fplinux_session_vibrator_set(&session->vibrator, on);
	if (ok) {
		session->vibrating = on;
		return;
	}
	vibration_error(session, errno);
	fplinux_session_vibration_stop(&session->vibration);
	session->has_vibrator = false;
	session->vibrating = false;
}

/* ACTIVE remains launcher-only; other consumers receive a typed MODEM. */
static void send_modem_to(struct fplinux_session *session,
			  struct process *process,
			  const struct fplinux_ui_session_modem *modem)
{
	struct fplinux_ui_session_message message;

	if (!process || process == &session->launcher || !is_running(process) ||
	    process->control_fd < 0 || process->policy.closing)
		return;
	memset(&message, 0, sizeof(message));
	message.type = FPLINUX_UI_SESSION_MODEM;
	message.modem = *modem;
	fplinux_ui_session_send(process->control_fd, &message);
}

static void publish_modem(struct fplinux_session *session)
{
	for (unsigned int i = 1; i <= FPLINUX_UI_SESSION_TASK_MAX; ++i)
		send_modem_to(session, process_at(session, i), &session->modem);
}

static void poll_modem(struct fplinux_session *session, uint64_t time)
{
	struct fplinux_ui_session_modem state;

	if (!session->options.modem_dir || time < session->modem_poll_ms)
		return;
	session->modem_poll_ms = time + FPLINUX_SESSION_MODEM_POLL_MS;
	fplinux_session_modem_read(session->options.modem_dir, &state);
	if (!memcmp(&state, &session->modem, sizeof(state)))
		return;
	session->modem = state;
	publish_modem(session);
}

static void advance_media(struct fplinux_session *session, uint64_t time,
			  uint64_t *earliest)
{
	struct fplinux_session_vibration_state state = {
		.eligible = foreground_media_eligible(session) &&
			    session->vibration_pid == session->app->policy.pid,
		.shown = session->app->policy.shown,
		.lit = session->power.display !=
			       FPLINUX_UI_SESSION_DISPLAY_OFF &&
		       !session->light_pending,
		.battery_low =
			session->battery.known && !session->charger_online &&
			fplinux_session_battery_percent(&session->battery) <
				FPLINUX_SESSION_BATTERY_LOW_PERCENT,
		.activity_ms = session->power.activity_ms,
	};
	unsigned int i;
	uint64_t deadline;

	for (i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		struct process *process = &session->tasks[i];

		fplinux_session_audio_eligible(
			&session->audio, process->policy.pid,
			process == session->app &&
				foreground_media_eligible(session) &&
				state.shown && state.lit,
			time);
	}
	fplinux_session_vibration_advance(&session->vibration, &state, time);
	show_vibration(session, session->vibration.vibrating);
	deadline = fplinux_session_vibration_deadline(&session->vibration,
						      &state, time);
	if (deadline && (!*earliest || deadline < *earliest))
		*earliest = deadline;
	if (!session->vibration.playing)
		session->vibration_pid = 0;
	deadline = fplinux_session_audio_deadline(&session->audio);
	if (deadline && (!*earliest || deadline < *earliest))
		*earliest = deadline;
}

static bool keeps_screen_on(const struct fplinux_session *session)
{
	const struct process *processes[] = { &session->launcher,
					      session->app };
	unsigned int i;

	if (session->power.locked)
		return false;
	for (i = 0; i < 2; ++i)
		if (is_running(processes[i]) && processes[i]->keep_screen_on &&
		    is_visible(session, processes[i]))
			return true;
	return false;
}

static void reply(struct process *process,
		  enum fplinux_ui_session_message_type type, const char *name,
		  const char *value, const char *reason)
{
	struct fplinux_ui_session_message message = {
		.type = type,
	};

	fplinux_session_copy_value(message.name, sizeof(message.name), name);
	fplinux_session_copy_value(message.value, sizeof(message.value), value);
	fplinux_session_copy_value(message.reason, sizeof(message.reason),
				   reason);
	fplinux_ui_session_send(process->control_fd, &message);
}

void fplinux_session_setting_error(
	struct process *process,
	const struct fplinux_ui_session_message *request, const char *reason)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_ERROR,
		.serial = request->serial,
		.setting = request->setting,
	};

	if (request->setting.kind == FPLINUX_UI_SETTING_UNKNOWN)
		fplinux_session_copy_value(message.name, sizeof(message.name),
					   request->name);
	fplinux_session_copy_value(message.reason, sizeof(message.reason),
				   reason);
	fplinux_ui_session_send(process->control_fd, &message);
}

static void setting_result(struct process *process,
			   enum fplinux_ui_setting_kind kind,
			   union fplinux_ui_setting_value value)
{
	const struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.applied = true,
		.setting = { .kind = kind,
			     .operation = FPLINUX_UI_SETTING_RESULT,
			     .value = value },
	};

	fplinux_ui_session_send(process->control_fd, &message);
}

void fplinux_session_save_settings(struct fplinux_session *session)
{
	struct fplinux_storage_result previous = session->settings_storage;
	struct fplinux_storage_result result = {
		.state = FPLINUX_STORAGE_UNPUBLISHED,
	};

	if (session->options.settings_path)
		result = fplinux_session_settings_save(
			&session->settings, session->options.settings_path);
	session->settings_storage = result;
	if (!result.error) {
		session->settings_retry_ms = 0;
		session->settings_retry_delay_ms = 0;
		if (previous.error)
			fprintf(stderr, "fplinux-session: settings saved: %s\n",
				session->options.settings_path);
		return;
	}
	if (!session->settings_retry_delay_ms)
		session->settings_retry_delay_ms =
			FPLINUX_SESSION_SETTINGS_RETRY_MS;
	else if (session->settings_retry_delay_ms <
		 FPLINUX_SESSION_SETTINGS_RETRY_MAX_MS)
		session->settings_retry_delay_ms *= 2;
	if (session->settings_retry_delay_ms >
	    FPLINUX_SESSION_SETTINGS_RETRY_MAX_MS)
		session->settings_retry_delay_ms =
			FPLINUX_SESSION_SETTINGS_RETRY_MAX_MS;
	session->settings_retry_ms = fplinux_session_now_ms(session) +
				     session->settings_retry_delay_ms;
	if (previous.state != result.state || previous.error != result.error)
		fprintf(stderr, "fplinux-session: cannot save %s: %s\n",
			session->options.settings_path, strerror(result.error));
}

void fplinux_session_setting_reply(struct fplinux_session *session,
				   struct process *process,
				   enum fplinux_ui_setting_kind kind,
				   union fplinux_ui_setting_value value,
				   uint32_t serial, bool mutation)
{
	struct fplinux_ui_session_message message = {
		.type = mutation && session->settings_storage.error ?
				FPLINUX_UI_SESSION_ERROR :
				FPLINUX_UI_SESSION_SETTING,
		.serial = serial,
		.applied = true,
		.storage_state = session->settings_storage.state,
		.storage_error = session->settings_storage.error,
		.setting = { .kind = kind,
			     .operation = FPLINUX_UI_SETTING_RESULT,
			     .value = value },
	};

	if (message.storage_error)
		fplinux_session_copy_value(
			message.reason, sizeof(message.reason), "save-failed");
	fplinux_ui_session_send(process->control_fd, &message);
}

static void set_rtc(const char *path, time_t seconds)
{
	struct rtc_time value = { 0 };
	struct tm time;
	int fd;

	if (!path || !gmtime_r(&seconds, &time))
		return;
	value.tm_sec = time.tm_sec;
	value.tm_min = time.tm_min;
	value.tm_hour = time.tm_hour;
	value.tm_mday = time.tm_mday;
	value.tm_mon = time.tm_mon;
	value.tm_year = time.tm_year;
	value.tm_wday = time.tm_wday;
	value.tm_yday = time.tm_yday;
	/* The RTC holds UTC; the system clock stays set if it fails. */
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || ioctl(fd, RTC_SET_TIME, &value) < 0)
		fprintf(stderr, "fplinux-session: cannot set %s: %s\n", path,
			strerror(errno));
	if (fd >= 0)
		close(fd);
}

static void time_setting(struct fplinux_session *session,
			 struct process *process,
			 const struct fplinux_ui_session_message *message)
{
	struct timespec clock_time = { 0 };
	struct tm current;
	time_t now;

	if (message->setting.operation == FPLINUX_UI_SETTING_SET) {
		if (!fplinux_session_time_setpoint(&message->setting.value.time,
						   &clock_time.tv_sec)) {
			fplinux_session_setting_error(process, message,
						      "invalid-value");
			return;
		}
		if (clock_settime(CLOCK_REALTIME, &clock_time) < 0) {
			fprintf(stderr,
				"fplinux-session: cannot set the clock: %s\n",
				strerror(errno));
			fplinux_session_setting_error(process, message,
						      "failed");
			return;
		}
		set_rtc(session->options.rtc_path, clock_time.tv_sec);
		send_active(session);
	}
	now = time(NULL);
	if (!localtime_r(&now, &current)) {
		fplinux_session_setting_error(process, message, "failed");
		return;
	}
	setting_result(process, FPLINUX_UI_SETTING_TIME,
		       (union fplinux_ui_setting_value){
			       .time = {
				       .year = current.tm_year + 1900,
				       .month = current.tm_mon + 1,
				       .day = current.tm_mday,
				       .hour = current.tm_hour,
				       .minute = current.tm_min,
			       } });
}

static void brightness_setting(struct fplinux_session *session,
			       struct process *process,
			       const struct fplinux_ui_session_message *message)
{
	bool set = message->setting.operation == FPLINUX_UI_SETTING_SET;
	unsigned int level = message->setting.value.level;
	int result;

	if (set && (level < FPLINUX_SETTINGS_BRIGHTNESS_MIN ||
		    level > FPLINUX_SETTINGS_BRIGHTNESS_MAX)) {
		fplinux_session_setting_error(process, message,
					      "invalid-value");
		return;
	}
	if (!brightness_connect(session)) {
		fplinux_session_setting_error(process, message, "unavailable");
		return;
	}
	/* While dimmed or off, the service applies a new level on release. */
	if (set)
		result = fplinux_brightness_set(&session->brightness, level);
	else
		result = fplinux_brightness_get(&session->brightness, &level);
	if (result < 0) {
		brightness_lost(session, set ? "set" : "get");
		fplinux_session_setting_error(process, message, "unavailable");
		return;
	}
	if (set) {
		session->settings.brightness = level;
		session->settings.has_brightness = true;
		/* The saved level replaces the one a preview would restore. */
		session->preview_active = false;
		session->settings_retry_delay_ms = 0;
		fplinux_session_save_settings(session);
	}
	session->user_level = level;
	session->brightness_applied = session->user_level;
	session->brightness_known = true;
	fplinux_session_setting_reply(
		session, process, FPLINUX_UI_SETTING_BRIGHTNESS,
		(union fplinux_ui_setting_value){ .level = level }, 0, set);
}

/*
 * Ends a brightness preview with the level from before it. Returns
 * false when the service is unreachable; the level is then applied when the
 * connection comes back.
 */
static bool end_brightness_preview(struct fplinux_session *session)
{
	unsigned int level = session->preview_restore_level;

	if (!session->preview_active)
		return true;
	session->preview_active = false;
	if (!brightness_connect(session)) {
		session->user_level = level;
		session->brightness_pending_set = true;
		return false;
	}
	/* A new connection read the preview level from the service. */
	session->user_level = level;
	if (fplinux_brightness_set(&session->brightness, level) < 0) {
		brightness_lost(session, "set");
		session->brightness_pending_set = true;
		return false;
	}
	session->brightness_applied = level;
	session->brightness_known = true;
	return true;
}

/*
 * A level shown while the Settings or Quick settings slider moves; nothing
 * is saved. The first step remembers the level that ending the preview
 * restores.
 */
static void brightness_preview(struct fplinux_session *session,
			       struct process *process,
			       const struct fplinux_ui_session_message *message)
{
	unsigned int level = message->setting.value.level;

	if (message->setting.operation == FPLINUX_UI_SETTING_CANCEL) {
		if (!end_brightness_preview(session)) {
			struct fplinux_ui_session_message request = {
				.setting.kind = FPLINUX_UI_SETTING_BRIGHTNESS,
			};

			fplinux_session_setting_error(process, &request,
						      "unavailable");
			return;
		}
		fplinux_session_setting_reply(
			session, process, FPLINUX_UI_SETTING_BRIGHTNESS,
			(union fplinux_ui_setting_value){
				.level = session->user_level },
			0, false);
		return;
	}
	if (level < FPLINUX_SETTINGS_BRIGHTNESS_MIN ||
	    level > FPLINUX_SETTINGS_BRIGHTNESS_MAX) {
		fplinux_session_setting_error(process, message,
					      "invalid-value");
		return;
	}
	if (!brightness_connect(session)) {
		fplinux_session_setting_error(process, message, "unavailable");
		return;
	}
	if (!session->preview_active)
		session->preview_restore_level = session->user_level;
	if (fplinux_brightness_set(&session->brightness, level) < 0) {
		brightness_lost(session, "set");
		fplinux_session_setting_error(process, message, "unavailable");
		return;
	}
	session->preview_active = true;
	session->preview_launcher = process == &session->launcher;
	session->user_level = level;
	session->brightness_applied = level;
	session->brightness_known = true;
	setting_result(process, FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW,
		       (union fplinux_ui_setting_value){ .level = level });
}

struct process *
fplinux_session_setting_requester(struct fplinux_session *session,
				  const struct setting_request *request)
{
	struct process *process = process_for_pid(session, request->pid);

	if (!process || process->policy.token != request->token ||
	    process->control_fd < 0)
		return NULL;
	if (process == &session->launcher)
		return fplinux_session_quick_settings_shown(session) ? process :
								       NULL;
	return process == session->app && app_in_foreground(session) &&
			       !launcher_on_top(session) ?
		       process :
		       NULL;
}

void fplinux_session_remember_setting_request(
	struct setting_request *request, const struct process *process,
	const struct fplinux_ui_session_message *message)
{
	request->pid = process->policy.pid;
	request->token = process->policy.token;
	request->serial = message->serial;
	request->kind = message->setting.kind;
	request->pending = true;
}

static void wireless_reply(struct process *process,
			   struct fplinux_session_wireless_state state,
			   bool initialized, int error,
			   const struct fplinux_ui_session_message *message)
{
	const struct fplinux_ui_session_message reply = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.serial = message->serial,
		.applied = true,
		.setting = { .kind = FPLINUX_UI_SETTING_WIFI,
			     .operation = FPLINUX_UI_SETTING_RESULT,
			     .value.enabled = state.enabled },
	};

	if (!initialized || error || state.error || !state.known) {
		const char *reason = error == ETIMEDOUT ? "timeout" :
				     initialized && !state.error &&
						     !state.supported ?
							  "unsupported" :
							  "unavailable";

		fplinux_session_setting_error(process, message, reason);
		return;
	}
	fplinux_ui_session_send(process->control_fd, &reply);
}

static void wifi_publish(struct fplinux_session *session,
			 struct process *process);

static void wifi_begin_power(struct fplinux_session *session, bool enabled)
{
	session->wifi_power_timed_out = false;
	session->wifi_power_transition = enabled ? FPLINUX_UI_WIFI_STARTING :
						   FPLINUX_UI_WIFI_STOPPING;
	wifi_publish(session, &session->launcher);
	wifi_publish(session, task_for_id(session, FPLINUX_SESSION_SETTINGS));
}

static void wifi_power_applied(struct fplinux_session *session, bool enabled)
{
	if (session->settings.wifi_enabled == enabled)
		return;
	session->settings.wifi_enabled = enabled;
	fplinux_session_save_settings(session);
}

static void wifi_cancel_restore(struct fplinux_session *session)
{
	session->wifi_restore_attempts = 0;
	session->wifi_restore_deadline_ms = 0;
}

static void wifi_advance_restore(struct fplinux_session *session, uint64_t time)
{
	struct fplinux_ui_wifi_state station;
	int error;

	if (!session->wireless_initialized || !session->wifi_restore_attempts ||
	    time < session->wifi_restore_deadline_ms)
		return;
	session->wifi_restore_deadline_ms = 0;
	if (session->wifi_power_transition || session->wifi_request.pending)
		return;
	fplinux_session_wireless_wifi_state(session->wireless, &station);
	if (station.power == FPLINUX_UI_WIFI_ON) {
		wifi_cancel_restore(session);
		return;
	}
	if (station.power != FPLINUX_UI_WIFI_OFF)
		return;
	error = fplinux_session_wireless_request(session->wireless, true);
	if (!error) {
		--session->wifi_restore_attempts;
		wifi_begin_power(session, true);
	} else if (error != EBUSY) {
		wifi_cancel_restore(session);
	}
}

static void wireless_setting(struct fplinux_session *session,
			     struct process *process,
			     const struct fplinux_ui_session_message *message)
{
	struct fplinux_session_wireless_state state =
		fplinux_session_wireless_state(session->wireless);
	int error;

	if (message->setting.operation == FPLINUX_UI_SETTING_GET) {
		wireless_reply(process, state, session->wireless_initialized, 0,
			       message);
		return;
	}
	if (!session->wireless_initialized || state.error || !state.known) {
		wireless_reply(process, state, session->wireless_initialized, 0,
			       message);
		return;
	}
	if (session->wifi_power_transition) {
		fplinux_session_setting_error(process, message, "busy");
		return;
	}
	error = fplinux_session_wireless_request(
		session->wireless, message->setting.value.enabled);
	if (error) {
		fplinux_session_setting_error(process, message,
					      error == EBUSY ? "busy" :
							       "unavailable");
		return;
	}
	fplinux_session_remember_setting_request(&session->wireless_request,
						 process, message);
	session->wireless_request.level = message->setting.value.enabled;
	wifi_cancel_restore(session);
	wifi_begin_power(session, message->setting.value.enabled);
}

static void wifi_state(struct process *process,
		       const struct fplinux_ui_wifi_state *state)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_WIFI_STATE,
		.wifi_state = *state,
	};

	if (!process || process->control_fd < 0 || !process->policy.ready ||
	    process->policy.closing)
		return;
	fplinux_ui_session_send(process->control_fd, &message);
}

static void wifi_status(struct process *launcher,
			const struct fplinux_ui_wifi_state *state)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_WIFI_STATUS,
		.wifi_status = { .power = state->power,
				 .link = state->link,
				 .power_timed_out = state->power_timed_out },
	};

	if (launcher->control_fd < 0 || !launcher->policy.ready ||
	    launcher->policy.closing)
		return;
	if (state->link != FPLINUX_UI_WIFI_DISCONNECTED)
		memcpy(message.wifi_status.name, state->current.name,
		       sizeof(message.wifi_status.name));
	fplinux_ui_session_send(launcher->control_fd, &message);
}

static void wifi_publish(struct fplinux_session *session,
			 struct process *process)
{
	struct fplinux_ui_wifi_state state;

	if (!process)
		return;
	fplinux_session_wireless_wifi_state(session->wireless, &state);
	if (session->wifi_power_transition) {
		state.power = session->wifi_power_transition;
		state.link = FPLINUX_UI_WIFI_DISCONNECTED;
		state.scan = FPLINUX_UI_WIFI_SCAN_IDLE;
		state.available_count = 0;
		state.address[0] = '\0';
	}
	state.power_timed_out = session->wifi_power_timed_out;
	if (process == &session->launcher)
		wifi_status(process, &state);
	else
		wifi_state(process, &state);
}

static bool wifi_connected_to(const struct fplinux_ui_wifi_state *state,
			      const struct fplinux_ui_wifi_network *network)
{
	/* Escaped names are a unique representation of the SSID bytes. */
	return state->link == FPLINUX_UI_WIFI_CONNECTED && network->id &&
	       state->current.security == network->security &&
	       !strcmp(state->current.name, network->name);
}

static void wifi_result(struct process *process, uint32_t serial,
			enum fplinux_ui_wifi_result result)
{
	const struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_WIFI_RESULT,
		.serial = serial,
		.wifi_result = result,
	};

	fplinux_ui_session_send(process->control_fd, &message);
}

static void wifi_request(struct fplinux_session *session,
			 struct process *process,
			 const struct fplinux_ui_session_message *message)
{
	struct fplinux_ui_wifi_request request = message->wifi_request;
	struct setting_request *pending = &session->wifi_request;
	uint32_t ticket = session->wifi_ticket + 1;
	int error;

	if (process != session->app || !app_in_foreground(session) ||
	    launcher_on_top(session)) {
		wifi_result(process, message->serial, FPLINUX_UI_WIFI_FAILED);
		goto clear;
	}
	if (session->wifi_power_transition) {
		wifi_result(process, message->serial, FPLINUX_UI_WIFI_BUSY);
		goto clear;
	}
	if (request.action == FPLINUX_UI_WIFI_CANCEL) {
		if (!pending->pending || request.target != pending->serial ||
		    pending->token != process->policy.token ||
		    pending->pid != process->policy.pid) {
			wifi_result(process, message->serial,
				    FPLINUX_UI_WIFI_FAILED);
			goto clear;
		}
		request.target = session->wifi_ticket;
	} else if (pending->pending) {
		wifi_result(process, message->serial, FPLINUX_UI_WIFI_BUSY);
		goto clear;
	}
	if (!ticket)
		++ticket;
	error = fplinux_session_wireless_wifi_request(session->wireless,
						      &request, ticket);
	if (error) {
		wifi_result(process, message->serial,
			    error == EBUSY ? FPLINUX_UI_WIFI_BUSY :
					     FPLINUX_UI_WIFI_FAILED);
		goto clear;
	}
	session->wifi_ticket = ticket;
	fplinux_session_remember_setting_request(pending, process, message);
	if (request.action == FPLINUX_UI_WIFI_SET_POWER) {
		wifi_cancel_restore(session);
		wifi_begin_power(session, request.enabled);
	}
clear:
	explicit_bzero(request.key, sizeof(request.key));
}

static void ssh_publish(struct fplinux_session *session,
			struct process *process, uint32_t serial, int error)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SSH_STATE,
		.serial = serial,
	};

	if (!process || process->control_fd < 0)
		return;
	fplinux_session_wireless_ssh_state(session->wireless,
					   &message.ssh_state);
	message.ssh_state.request_error = error;
	fplinux_ui_session_send(process->control_fd, &message);
}

static void ssh_request(struct fplinux_session *session,
			struct process *process,
			const struct fplinux_ui_session_message *message)
{
	struct setting_request *pending = &session->ssh_request;
	uint32_t ticket = session->ssh_ticket + 1;
	int error;

	if (message->ssh_request.action != FPLINUX_UI_SSH_STATUS &&
	    (process != session->app || !app_in_foreground(session) ||
	     launcher_on_top(session) || session->power.locked)) {
		ssh_publish(session, process, message->serial, EACCES);
		return;
	}
	if (pending->pending) {
		ssh_publish(session, process, message->serial, EBUSY);
		return;
	}
	if (!ticket)
		++ticket;
	error = fplinux_session_wireless_ssh_request(
		session->wireless, &message->ssh_request, ticket);
	if (error) {
		ssh_publish(session, process, message->serial, error);
		return;
	}
	session->ssh_ticket = ticket;
	*pending = (struct setting_request){
		.pid = process->policy.pid,
		.token = process->policy.token,
		.serial = message->serial,
		.pending = true,
	};
}

static void dispatch_ssh(struct fplinux_session *session,
			 struct process *settings)
{
	struct setting_request *pending = &session->ssh_request;
	uint32_t ticket;
	int error;

	if (fplinux_session_wireless_take_ssh_result(session->wireless, &ticket,
						     &error) &&
	    pending->pending && ticket == session->ssh_ticket) {
		pending->pending = false;
		if (settings && settings->policy.pid == pending->pid &&
		    settings->policy.token == pending->token) {
			ssh_publish(session, settings, pending->serial, error);
			return;
		}
	}
	ssh_publish(session, settings, 0, 0);
}

static void dispatch_wireless(struct fplinux_session *session)
{
	struct fplinux_ui_session_message message = {
		.setting.kind = FPLINUX_UI_SETTING_WIFI,
	};
	struct fplinux_session_wireless_state state;
	struct fplinux_ui_wifi_state station;
	struct fplinux_ui_wifi_network connected;
	struct process *process;
	struct process *settings =
		task_for_id(session, FPLINUX_SESSION_SETTINGS);
	enum fplinux_ui_wifi_result result;
	uint32_t ticket;
	bool has_wifi_result;
	bool settings_published = false;
	int error;

	fplinux_session_wireless_dispatch(session->wireless);
	dispatch_ssh(session, settings);
	session->wireless_initialized = true;
	state = fplinux_session_wireless_state(session->wireless);
	has_wifi_result = fplinux_session_wireless_take_wifi_result(
		session->wireless, &ticket, &result, &connected);
	fplinux_session_wireless_wifi_state(session->wireless, &station);
	status_bar_set_wifi(session, station.power, station.link);
	if (session->wifi_notice_deadline_ms &&
	    !wifi_connected_to(&station, &session->wifi_notice)) {
		session->wifi_notice_deadline_ms = 0;
		changed(session);
	}
	if (has_wifi_result && session->wifi_request.pending &&
	    ticket == session->wifi_ticket) {
		/* A backgrounded Settings may need to clear a pending request. */
		const struct setting_request *request = &session->wifi_request;

		if (session->wifi_power_transition &&
		    !session->wireless_request.pending) {
			session->wifi_power_transition = 0;
			session->wifi_power_timed_out =
				result == FPLINUX_UI_WIFI_POWER_TIMEOUT;
			if (result == FPLINUX_UI_WIFI_APPLIED)
				wifi_power_applied(session,
						   station.power ==
							   FPLINUX_UI_WIFI_ON);
		}

		process = process_for_pid(session, request->pid);
		if (process && process->policy.token == request->token &&
		    process->control_fd >= 0) {
			if (process == settings) {
				wifi_publish(session, settings);
				settings_published = true;
			}
			wifi_result(process, request->serial, result);
		}
		if (wifi_connected_to(&station, &connected) &&
		    !session->power.locked && !clock_due(session) &&
		    !notice_due(session) && !bluetooth_due(session) &&
		    session->power.display != FPLINUX_UI_SESSION_DISPLAY_OFF) {
			session->wifi_notice = connected;
			session->wifi_notice_deadline_ms =
				fplinux_session_now_ms(session) +
				FPLINUX_SESSION_WIFI_NOTICE_MS;
			changed(session);
		}
		session->wifi_request.pending = false;
	}
	if (fplinux_session_wireless_take_result(session->wireless, &error)) {
		const struct setting_request *request =
			&session->wireless_request;

		session->wifi_power_transition = 0;
		session->wifi_power_timed_out = error == ETIMEDOUT;
		if (request->pending && !error)
			wifi_power_applied(session, state.enabled);
		if (!request->pending && session->wifi_restore_attempts) {
			if (!state.enabled &&
			    (error == EIO || error == ETIMEDOUT))
				session->wifi_restore_deadline_ms =
					fplinux_session_now_ms(session) +
					FPLINUX_SESSION_WIFI_RESTORE_RETRY_MS;
			else
				wifi_cancel_restore(session);
		}
		process = request->pending ?
				  process_for_pid(session, request->pid) :
				  NULL;
		session->wireless_request.pending = false;
		if (process && process->policy.token == request->token &&
		    process->control_fd >= 0) {
			message.serial = request->serial;
			message.setting.operation = FPLINUX_UI_SETTING_SET;
			message.setting.value.enabled = request->level;
			wireless_reply(process, state, true, error, &message);
		}
	} else if (!session->wireless_request.pending &&
		   fplinux_session_quick_settings_shown(session)) {
		wireless_reply(&session->launcher, state, true, 0, &message);
	}
	if (!settings_published)
		wifi_publish(session, settings);
	wifi_publish(session, &session->launcher);
}

static void
bluetooth_power_reply(struct process *process,
		      struct fplinux_ui_bluetooth_power_status status,
		      uint32_t serial)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_BLUETOOTH_POWER_STATUS,
		.serial = serial,
		.bluetooth_power = status,
	};

	if (!process || process->control_fd < 0 || !process->policy.ready ||
	    process->policy.closing)
		return;
	fplinux_ui_session_send(process->control_fd, &message);
}

static void
publish_bluetooth_power(struct fplinux_session *session,
			struct fplinux_ui_bluetooth_power_status status)
{
	struct fplinux_ui_bluetooth_power_status old =
		session->bluetooth_power_status;

	if (session->bluetooth_power_user_request &&
	    status.phase == FPLINUX_UI_BLUETOOTH_POWER_IDLE &&
	    (status.error != ETIMEDOUT || status.powered == status.requested)) {
		session->bluetooth_power_user_request = false;
		if (status.available && status.powered == status.requested &&
		    session->settings.bluetooth_enabled != status.powered) {
			session->settings.bluetooth_enabled = status.powered;
			fplinux_session_save_settings(session);
		}
	}
	if (old.available == status.available &&
	    old.powered == status.powered &&
	    old.requested == status.requested && old.phase == status.phase &&
	    old.error == status.error &&
	    old.visibility_deadline_ms == status.visibility_deadline_ms)
		return;
	session->bluetooth_power_status = status;
	bluetooth_power_reply(&session->launcher, status, 0);
	bluetooth_power_reply(task_for_id(session, FPLINUX_SESSION_SETTINGS),
			      status, 0);
	if ((old.available && old.powered) != bluetooth_powered(session)) {
		fplinux_session_bluetooth_configure(
			session->bluetooth, bluetooth_powered(session),
			!session->settings.bluetooth_receive_disabled);
		bluetooth_ready(session,
				task_for_id(session, FPLINUX_SESSION_SETTINGS));
		bluetooth_ready(session,
				task_for_id(session, FPLINUX_SESSION_FILES));
	}
}

static void
bluetooth_power_request(struct fplinux_session *session,
			struct process *process,
			const struct fplinux_ui_session_message *message)
{
	bool allowed = process == &session->launcher ?
			       fplinux_session_quick_settings_shown(session) :
			       process == session->app &&
				       app_in_foreground(session) &&
				       !launcher_on_top(session);
	struct fplinux_ui_bluetooth_power_status status;
	int error = allowed ?
			    fplinux_session_bluetooth_power_request(
				    session->bluetooth_power, message->enabled,
				    fplinux_session_now_ms(session)) :
			    EPERM;

	status =
		fplinux_session_bluetooth_power_state(session->bluetooth_power);
	if (!error) {
		session->bluetooth_power_user_request = true;
		publish_bluetooth_power(session, status);
	} else {
		status.error = error;
		if (status.phase == FPLINUX_UI_BLUETOOTH_POWER_IDLE)
			status.requested = message->enabled;
	}
	bluetooth_power_reply(process, status, message->serial);
}

/* A preview ends when Settings leaves the foreground or its process ends. */
static void settings_gone(struct fplinux_session *session,
			  const struct process *process)
{
	if (!strcmp(process->policy.app_id, FPLINUX_SESSION_SETTINGS) &&
	    session->preview_active && !session->preview_launcher) {
		fprintf(stderr,
			"fplinux-session: restoring brightness after a preview\n");
		end_brightness_preview(session);
	}
	if (!strcmp(process->policy.app_id, FPLINUX_SESSION_SETTINGS))
		fplinux_session_volume_end_app_previews(session);
}

/*
 * Leaving Quick settings in any way, its process included, restores the level
 * from before an unsaved preview.
 */
static void quick_settings_gone(struct fplinux_session *session)
{
	if (session->preview_active && session->preview_launcher &&
	    !fplinux_session_quick_settings_shown(session)) {
		fprintf(stderr, "fplinux-session: restoring brightness after "
				"a Quick settings preview\n");
		end_brightness_preview(session);
	}
	if (!fplinux_session_quick_settings_shown(session))
		fplinux_session_volume_end_quick_settings_preview(session);
}

/*
 * Applications read the system language and theme when they start. A new
 * language or theme therefore closes every client, saving state through the
 * usual CLOSE and forced termination, except the requesting Settings
 * application: it switches live and keeps the focus. The launcher restarts
 * with the new CONFIG.
 */
static void close_for_restart(struct fplinux_session *session,
			      const struct process *requester)
{
	unsigned int i;

	for (i = 0; i <= FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		struct process *process = process_at(session, i);

		if (process != requester)
			request_close(session, process);
	}
}

/* Retained applications keep their draft and learn the default for new fields. */
static void send_input_locale(struct fplinux_session *session,
			      const struct process *requester)
{
	struct fplinux_ui_session_message message = {
		.type = FPLINUX_UI_SESSION_SETTING,
		.applied = true,
		.setting = { .kind = FPLINUX_UI_SETTING_INPUT_LOCALE,
			     .operation = FPLINUX_UI_SETTING_RESULT },
	};
	unsigned int i;

	strcpy(message.setting.value.locale, session->settings.input_locale);
	for (i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		struct process *process = &session->tasks[i];

		if (process != requester && is_running(process) &&
		    process->control_fd >= 0)
			fplinux_ui_session_send(process->control_fd, &message);
	}
	send_active(session);
}

static void refresh_default_titles(struct fplinux_session *session)
{
	for (unsigned int i = 0; i <= FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		struct process *process = process_at(session, i);
		struct fplinux_desktop_entry entry;

		if (process->policy.pid && !process->title_supplied &&
		    read_entry(session, process->policy.app_id, &entry))
			fplinux_session_copy_value(
				process->policy.title,
				sizeof(process->policy.title), entry.title);
	}
	send_active(session);
	send_tasks(session);
}

static void outputs_reply(struct fplinux_session *session,
			  struct process *process, uint32_t serial)
{
	unsigned int routes = FPLINUX_UI_AUDIO_OUTPUT(FPLINUX_AUDIO_ROUTE_AUTO);

	if (session->audio_speaker)
		routes |= FPLINUX_UI_AUDIO_OUTPUT(FPLINUX_AUDIO_ROUTE_SPEAKER);
	if (session->audio_headphones)
		routes |=
			FPLINUX_UI_AUDIO_OUTPUT(FPLINUX_AUDIO_ROUTE_HEADPHONES);
	if (session->bluetooth_audio_peer[0])
		routes |=
			FPLINUX_UI_AUDIO_OUTPUT(FPLINUX_AUDIO_ROUTE_BLUETOOTH);
	fplinux_session_setting_reply(
		session, process, FPLINUX_UI_SETTING_AUDIO_OUTPUTS,
		(union fplinux_ui_setting_value){ .routes = routes }, serial,
		false);
}

static const char *active_bluetooth_audio(struct fplinux_session *session)
{
	if (session->audio.output_known &&
	    session->audio.applied_output == FPLINUX_AUDIO_ROUTE_BLUETOOTH &&
	    fplinux_session_bluealsa_available(
		    session->bluealsa, session->audio.applied_bluetooth))
		return session->audio.applied_bluetooth;
	return "";
}

static void bluetooth_audio_reply(struct fplinux_session *session,
				  struct process *process, uint32_t serial)
{
	union fplinux_ui_setting_value value = { 0 };

	strcpy(value.bluetooth_address, active_bluetooth_audio(session));
	fplinux_session_setting_reply(session, process,
				      FPLINUX_UI_SETTING_BLUETOOTH_AUDIO, value,
				      serial, false);
}

static void publish_bluetooth_output(struct fplinux_session *session)
{
	struct process *process =
		task_for_id(session, FPLINUX_SESSION_SETTINGS);

	if (!process || process->control_fd < 0)
		return;
	bluetooth_audio_reply(session, process, 0);
	if (session->audio_capabilities_known)
		outputs_reply(session, process, 0);
	enum fplinux_audio_route route = session->audio.applied_output;

	if (!session->audio.output_known ||
	    (route == FPLINUX_AUDIO_ROUTE_BLUETOOTH &&
	     !*active_bluetooth_audio(session)))
		route = session->audio.local_output;
	fplinux_session_setting_reply(
		session, process, FPLINUX_UI_SETTING_AUDIO_OUTPUT,
		(union fplinux_ui_setting_value){ .route = route }, 0, false);
}

static void query_outputs(struct fplinux_session *session,
			  struct process *process,
			  const struct fplinux_ui_session_message *message)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	char *slash;
	int fd;

	if (message->setting.kind == FPLINUX_UI_SETTING_AUDIO_OUTPUTS &&
	    session->audio_capabilities_known) {
		outputs_reply(session, process, message->serial);
		return;
	}
	if (!session->has_audio || session->audio_status_fd >= 0 ||
	    strlen(session->audio.socket_path) >= sizeof(address.sun_path)) {
		fplinux_session_setting_error(process, message, "unavailable");
		return;
	}
	strcpy(address.sun_path, session->audio.socket_path);
	slash = strrchr(address.sun_path, '/');
	if (!slash ||
	    (size_t)(slash - address.sun_path) + sizeof("/status.sock") >
		    sizeof(address.sun_path)) {
		fplinux_session_setting_error(process, message, "unavailable");
		return;
	}
	strcpy(slash, "/status.sock");
	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0 ||
	    connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0 ||
	    !add_fd(session, fd)) {
		if (fd >= 0)
			close(fd);
		fplinux_session_setting_error(process, message, "unavailable");
		return;
	}
	session->audio_status_fd = fd;
	session->audio_status_deadline_ms =
		fplinux_session_now_ms(session) +
		FPLINUX_SESSION_AUDIO_VOLUME_TIMEOUT_MS;
	fplinux_session_remember_setting_request(&session->capabilities_request,
						 process, message);
}

static void finish_outputs_query(struct fplinux_session *session, uint64_t time,
				 uint64_t *earliest)
{
	struct setting_request *request = &session->capabilities_request;
	struct process *process;
	struct fplinux_audio_status snapshot;
	bool valid;

	if (session->audio_status_fd < 0)
		return;
	valid = fplinux_audio_status_receive(session->audio_status_fd,
					     &snapshot) == 0;
	if (!valid &&
	    (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) &&
	    time < session->audio_status_deadline_ms) {
		if (!*earliest || session->audio_status_deadline_ms < *earliest)
			*earliest = session->audio_status_deadline_ms;
		return;
	}
	if (valid) {
		session->audio_speaker = snapshot.speaker;
		session->audio_headphones = snapshot.headphones;
	}
	remove_fd(session, session->audio_status_fd);
	session->audio_status_fd = -1;
	request->pending = false;
	process = fplinux_session_setting_requester(session, request);
	session->audio_capabilities_known = valid;
	if (!process)
		return;
	if (valid && request->kind == FPLINUX_UI_SETTING_AUDIO_OUTPUT_ACTIVE) {
		fplinux_session_setting_reply(
			session, process, request->kind,
			(union fplinux_ui_setting_value){
				.route = snapshot.applied_route },
			request->serial, false);
	} else if (valid)
		outputs_reply(session, process, request->serial);
	else {
		struct fplinux_ui_session_message query = {
			.serial = request->serial,
			.setting.kind = request->kind,
		};

		fplinux_session_setting_error(process, &query, "unavailable");
	}
}

static void start_output_change(struct fplinux_session *session,
				enum fplinux_audio_route route,
				const char *peer, uint64_t now)
{
	struct setting_request *request = &session->output_request;
	struct fplinux_session_audio *audio = &session->audio;

	session->output_restore = audio->applied_output;
	request->route = route;
	request->audio_fd = audio->fd;
	request->pending = true;
	if (route == FPLINUX_AUDIO_ROUTE_BLUETOOTH) {
		strcpy(session->output_request_bluetooth, peer);
		fplinux_session_audio_set_bluetooth(audio, peer, now);
	} else {
		fplinux_session_audio_set_output(audio, route, now);
	}
}

static void output_setting(struct fplinux_session *session,
			   struct process *process,
			   const struct fplinux_ui_session_message *message)
{
	struct setting_request *request = &session->output_request;
	const bool bluetooth = message->setting.kind ==
			       FPLINUX_UI_SETTING_BLUETOOTH_AUDIO;
	const char *peer = session->bluetooth_audio_peer;
	const enum fplinux_audio_route route = message->setting.value.route;
	uint64_t now = fplinux_session_now_ms(session);

	if (bluetooth) {
		struct setting_request *connect =
			&session->bluetooth_connect_request;
		const char *address = message->setting.value.bluetooth_address;

		if (message->setting.operation == FPLINUX_UI_SETTING_GET) {
			bluetooth_audio_reply(session, process,
					      message->serial);
		} else if (!session->bluealsa ||
			   !fplinux_audio_bluetooth_address_valid(address)) {
			fplinux_session_setting_error(process, message,
						      "unavailable");
		} else if (connect->pending ||
			   (request->pending &&
			    request->kind ==
				    FPLINUX_UI_SETTING_BLUETOOTH_AUDIO)) {
			fplinux_session_setting_error(process, message, "busy");
		} else {
			strcpy(session->bluetooth_connect_address, address);
			session->bluetooth_connect_deadline_ms =
				now + BLUETOOTH_PCM_TIMEOUT_MS;
			fplinux_session_remember_setting_request(
				connect, process, message);
		}
		return;
	}
	if (!session->audio.output_known) {
		fplinux_session_setting_error(process, message, "unavailable");
		return;
	}
	if (message->setting.operation == FPLINUX_UI_SETTING_GET) {
		fplinux_session_setting_reply(
			session, process, message->setting.kind,
			(union fplinux_ui_setting_value){
				.route = session->audio.applied_output },
			message->serial, false);
		return;
	}
	if (request->pending) {
		fplinux_session_setting_error(process, message, "busy");
		return;
	}
	if (route == FPLINUX_AUDIO_ROUTE_BLUETOOTH &&
	    !fplinux_session_bluealsa_available(session->bluealsa, peer)) {
		fplinux_session_setting_error(process, message, "unavailable");
		return;
	}
	fplinux_session_remember_setting_request(request, process, message);
	start_output_change(session, route, peer, now);
}

static struct process *
bluetooth_audio_requester(struct fplinux_session *session,
			  const struct setting_request *request)
{
	/* The request is still valid if Settings was parked. */
	struct process *process = process_for_pid(session, request->pid);

	return process && process->policy.token == request->token &&
			       process->control_fd >= 0 ?
		       process :
		       NULL;
}

static void finish_output_request(struct fplinux_session *session)
{
	struct setting_request *request = &session->output_request;
	struct process *process;
	bool failed, bluetooth;

	if (!request->pending)
		return;
	failed = session->audio.fd < 0 ||
		 session->audio.fd != request->audio_fd ||
		 session->audio.output_error;
	if (!failed && session->audio.output_waiting)
		return;
	failed = failed || !session->audio.output_known ||
		 request->route != session->audio.applied_output;
	if (request->route == FPLINUX_AUDIO_ROUTE_BLUETOOTH)
		failed = failed ||
			 strcasecmp(session->output_request_bluetooth,
				    session->audio.applied_bluetooth) ||
			 !fplinux_session_bluealsa_available(
				 session->bluealsa,
				 session->output_request_bluetooth);
	bluetooth = request->kind == FPLINUX_UI_SETTING_BLUETOOTH_AUDIO;
	request->pending = false;
	process = bluetooth ?
			  bluetooth_audio_requester(session, request) :
		  request->kind == FPLINUX_UI_SETTING_NONE ?
			  NULL :
			  fplinux_session_setting_requester(session, request);
	if (failed) {
		struct fplinux_ui_session_message attempted = {
			.serial = request->serial,
			.setting = { .kind = request->kind,
				     .operation = FPLINUX_UI_SETTING_SET,
				     .value.route = request->route },
		};

		uint64_t now = fplinux_session_now_ms(session);

		if (request->route == FPLINUX_AUDIO_ROUTE_BLUETOOTH)
			strcpy(session->bluetooth_audio_failed,
			       session->output_request_bluetooth);
		if (bluetooth)
			strcpy(attempted.setting.value.bluetooth_address,
			       session->output_request_bluetooth);
		if (session->output_restore == FPLINUX_AUDIO_ROUTE_BLUETOOTH &&
		    session->bluetooth_audio_peer[0] &&
		    fplinux_session_bluealsa_available(
			    session->bluealsa, session->bluetooth_audio_peer))
			fplinux_session_audio_set_bluetooth(
				&session->audio, session->bluetooth_audio_peer,
				now);
		else
			fplinux_session_audio_set_output(
				&session->audio, session->audio.local_output,
				now);
		if (process)
			fplinux_session_setting_error(process, &attempted,
						      "unavailable");
		return;
	}
	if (request->route == FPLINUX_AUDIO_ROUTE_BLUETOOTH) {
		strcpy(session->bluetooth_audio_peer,
		       session->audio.applied_bluetooth);
		session->bluetooth_audio_failed[0] = '\0';
		session->bluetooth_audio_manual =
			request->kind == FPLINUX_UI_SETTING_AUDIO_OUTPUT;
		if (process && bluetooth)
			bluetooth_audio_reply(session, process,
					      request->serial);
		else if (process)
			fplinux_session_setting_reply(
				session, process, request->kind,
				(union fplinux_ui_setting_value){
					.route = request->route },
				request->serial, false);
		return;
	}
	session->bluetooth_audio_manual = false;
	strcpy(session->settings.audio_output,
	       fplinux_audio_route_name(session->audio.applied_output));
	session->settings_retry_delay_ms = 0;
	fplinux_session_save_settings(session);
	if (process)
		fplinux_session_setting_reply(
			session, process, request->kind,
			(union fplinux_ui_setting_value){
				.route = session->audio.applied_output },
			request->serial, true);
}

static bool bluetooth_audio_auto(const struct fplinux_session *session)
{
	return session->audio.local_output == FPLINUX_AUDIO_ROUTE_AUTO &&
	       !session->audio.headphones_plugged &&
	       !session->bluetooth_audio_manual;
}

static void advance_bluetooth_connect(struct fplinux_session *session,
				      uint64_t now, uint64_t *earliest)
{
	struct setting_request *request = &session->bluetooth_connect_request;
	const char *peer = session->bluetooth_connect_address;
	uint64_t deadline = session->bluetooth_connect_deadline_ms;
	struct process *process;

	if (!request->pending)
		return;
	if (!session->output_request.pending && session->audio.output_known &&
	    fplinux_session_bluealsa_available(session->bluealsa, peer)) {
		request->pending = false;
		if (bluetooth_audio_auto(session)) {
			session->output_request = *request;
			session->bluetooth_arrivals_at_loss = 0;
			start_output_change(session,
					    FPLINUX_AUDIO_ROUTE_BLUETOOTH, peer,
					    now);
			return;
		}
		if (!session->bluetooth_audio_manual)
			strcpy(session->bluetooth_audio_peer, peer);
		process = bluetooth_audio_requester(session, request);
		if (process)
			bluetooth_audio_reply(session, process,
					      request->serial);
		return;
	}
	if (now < deadline) {
		if (!*earliest || deadline < *earliest)
			*earliest = deadline;
		return;
	}
	request->pending = false;
	process = bluetooth_audio_requester(session, request);
	if (process) {
		struct fplinux_ui_session_message attempted = {
			.serial = request->serial,
			.setting = { .kind = request->kind,
				     .operation = FPLINUX_UI_SETTING_SET },
		};

		strcpy(attempted.setting.value.bluetooth_address, peer);
		fplinux_session_setting_error(process, &attempted,
					      "unavailable");
	}
}

static void reconcile_bluetooth_output(struct fplinux_session *session,
				       uint64_t now, uint64_t *earliest)
{
	struct fplinux_session_audio *audio = &session->audio;
	char *peer = session->bluetooth_audio_peer;
	char *failed = session->bluetooth_audio_failed;
	const char *active;
	uint64_t arrivals =
		fplinux_session_bluealsa_arrivals(session->bluealsa);
	char previous_peer[FPLINUX_AUDIO_BLUETOOTH_ADDRESS_BYTES];

	if (!session->bluealsa)
		return;
	strcpy(previous_peer, peer);
	if (fplinux_session_bluealsa_known(session->bluealsa) &&
	    !fplinux_session_bluealsa_available(session->bluealsa, failed))
		failed[0] = '\0';
	if (audio->bluetooth_lost ||
	    (peer[0] && fplinux_session_bluealsa_known(session->bluealsa) &&
	     !fplinux_session_bluealsa_available(session->bluealsa, peer))) {
		if (audio->bluetooth_lost ||
		    audio->desired_output == FPLINUX_AUDIO_ROUTE_BLUETOOTH)
			session->bluetooth_arrivals_at_loss = arrivals;
		if (audio->bluetooth_lost)
			strcpy(failed, peer);
		audio->bluetooth_lost = false;
		session->bluetooth_audio_manual = false;
		peer[0] = '\0';
	}
	if (audio->desired_output == FPLINUX_AUDIO_ROUTE_BLUETOOTH &&
	    !session->output_request.pending &&
	    (!peer[0] ||
	     (audio->headphones_plugged && !session->bluetooth_audio_manual)))
		fplinux_session_audio_set_output(audio, audio->local_output,
						 now);

	advance_bluetooth_connect(session, now, earliest);
	if (!session->output_request.pending &&
	    !session->bluetooth_connect_request.pending &&
	    arrivals != session->bluetooth_arrivals_at_loss) {
		if (!peer[0]) {
			const char *candidate =
				fplinux_session_bluealsa_first_available(
					session->bluealsa);

			if (candidate && strcasecmp(candidate, failed))
				strcpy(peer, candidate);
		}
		if (peer[0] && strcasecmp(peer, failed) &&
		    bluetooth_audio_auto(session) && audio->output_known &&
		    !audio->output_waiting &&
		    audio->applied_output != FPLINUX_AUDIO_ROUTE_BLUETOOTH) {
			session->output_request = (struct setting_request){ 0 };
			start_output_change(session,
					    FPLINUX_AUDIO_ROUTE_BLUETOOTH, peer,
					    now);
		}
	}
	active = active_bluetooth_audio(session);
	if (strcasecmp(active, session->bluetooth_audio_active) ||
	    strcasecmp(peer, previous_peer)) {
		strcpy(session->bluetooth_audio_active, active);
		publish_bluetooth_output(session);
	}
}

static void close_midi_consumers(struct fplinux_session *session)
{
	for (unsigned int i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		struct process *process = &session->tasks[i];

		if (uses_midi_soundfont(process->policy.app_id))
			request_close(session, process);
	}
}

static void
midi_soundfont_setting(struct fplinux_session *session, struct process *process,
		       const struct fplinux_ui_session_message *message)
{
	const struct fplinux_ui_setting *setting = &message->setting;
	bool set = setting->operation == FPLINUX_UI_SETTING_SET;

	if (set) {
		struct fplinux_session_settings next = session->settings;
		char path[PATH_MAX];

		if (!fplinux_session_settings_apply(
			    &next, session->options.languages_dir, setting) ||
		    (strcmp(next.midi_soundfont,
			    FPLINUX_SESSION_SOUNDFONT_DEFAULT) &&
		     !fplinux_session_soundfont_path(
			     session->options.soundfonts_dir,
			     next.midi_soundfont, path, sizeof(path)))) {
			fplinux_session_setting_error(process, message,
						      "invalid-value");
			return;
		}
		if (strcmp(next.midi_soundfont,
			   session->settings.midi_soundfont)) {
			session->settings = next;
			close_midi_consumers(session);
		}
		session->settings_retry_delay_ms = 0;
		fplinux_session_save_settings(session);
	}
	fplinux_session_setting_reply(
		session, process, setting->kind,
		fplinux_session_settings_value(&session->settings,
					       setting->kind),
		0, set);
}

static void handle_setting(struct fplinux_session *session,
			   struct process *process,
			   const struct fplinux_ui_session_message *message)
{
	const struct fplinux_ui_setting *setting = &message->setting;
	struct fplinux_session_settings next = session->settings;
	bool set = setting->operation == FPLINUX_UI_SETTING_SET;
	bool input_changed = false;
	bool locale_changed = false;
	uint32_t visual_serial = 0;

	if (setting->operation == FPLINUX_UI_SETTING_INVALID) {
		fplinux_session_setting_error(
			process, message,
			setting->kind == FPLINUX_UI_SETTING_UNKNOWN ?
				"unknown-setting" :
				"invalid-value");
		return;
	}
	switch (setting->kind) {
	case FPLINUX_UI_SETTING_AUTOSLEEP_MODES:
		fplinux_session_setting_reply(
			session, process, setting->kind,
			(union fplinux_ui_setting_value){
				.autosleep_modes = session->autosleep_modes,
			},
			0, false);
		return;
	case FPLINUX_UI_SETTING_AUTOSLEEP:
		if (set &&
		    setting->value.autosleep != FPLINUX_UI_AUTOSLEEP_OFF &&
		    !(session->autosleep_modes &
		      (1U << setting->value.autosleep))) {
			fplinux_session_setting_error(process, message,
						      "unavailable");
			return;
		}
		break;
	case FPLINUX_UI_SETTING_AUDIO_OUTPUTS:
	case FPLINUX_UI_SETTING_AUDIO_OUTPUT_ACTIVE:
		query_outputs(session, process, message);
		return;
	case FPLINUX_UI_SETTING_AUDIO_OUTPUT:
	case FPLINUX_UI_SETTING_BLUETOOTH_AUDIO:
		output_setting(session, process, message);
		return;
	case FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW:
		brightness_preview(session, process, message);
		return;
	case FPLINUX_UI_SETTING_WIFI:
		wireless_setting(session, process, message);
		return;
	case FPLINUX_UI_SETTING_BLUETOOTH_RECEIVE:
		bluetooth_receive_setting(session, process, message);
		return;
	case FPLINUX_UI_SETTING_MIDI_SOUNDFONT:
		midi_soundfont_setting(session, process, message);
		return;
	case FPLINUX_UI_SETTING_TIME:
		time_setting(session, process, message);
		return;
	case FPLINUX_UI_SETTING_BRIGHTNESS:
		brightness_setting(session, process, message);
		return;
	default:
		break;
	}
	if (fplinux_session_volume_setting(session, process, message))
		return;
	if (set) {
		if (!fplinux_session_settings_apply(
			    &next, session->options.languages_dir, setting)) {
			fplinux_session_setting_error(process, message,
						      "invalid-value");
			return;
		}
		if (strcmp(next.locale, session->settings.locale) ||
		    next.theme != session->settings.theme) {
			hold_scene(session, HELD_SCENE_APPEARANCE);
			if (!++session->visual_serial)
				++session->visual_serial;
			visual_serial = session->visual_serial;
			session->redraw_serial = visual_serial;
			session->redraw_pid = process->policy.pid;
			session->redraw_token = process->policy.token;
			session->redraw_ready = false;
			close_for_restart(session, process);
		}
		locale_changed =
			strcmp(next.locale, session->settings.locale) != 0;
		if (locale_changed) {
			fprintf(stderr, "fplinux-session: locale %s\n",
				next.locale);
		}
		if (next.theme != session->settings.theme) {
			fprintf(stderr, "fplinux-session: theme %s\n",
				next.theme == FPLINUX_UI_SESSION_THEME_LIGHT ?
					"light" :
					"dark");
		}
		input_changed = strcmp(next.input_locale,
				       session->settings.input_locale) != 0;
		if (next.autosleep != session->settings.autosleep) {
			fplinux_session_wakeup_cancel(
				&session->autosleep_wakeup);
			session->autosleep_retry_ms = 0;
		}
		session->settings = next;
		if (locale_changed)
			refresh_default_titles(session);
		fplinux_session_power_configure(
			&session->power, next.screen_off_seconds,
			next.auto_lock_seconds,
			fplinux_session_now_ms(session));
		if (input_changed)
			send_input_locale(session, process);
		session->settings_retry_delay_ms = 0;
		fplinux_session_save_settings(session);
	}
	fplinux_session_setting_reply(
		session, process, setting->kind,
		fplinux_session_settings_value(&session->settings,
					       setting->kind),
		visual_serial, set);
}

static bool public_setting(const struct fplinux_ui_setting *setting)
{
	switch (setting->kind) {
	case FPLINUX_UI_SETTING_MEDIA_VOLUME_STEP:
		return true;
	case FPLINUX_UI_SETTING_VOLUME:
	case FPLINUX_UI_SETTING_ALARM_VOLUME:
	case FPLINUX_UI_SETTING_AUDIO_OUTPUT:
	case FPLINUX_UI_SETTING_AUDIO_OUTPUTS:
	case FPLINUX_UI_SETTING_AUDIO_OUTPUT_ACTIVE:
		return setting->operation == FPLINUX_UI_SETTING_GET;
	default:
		return false;
	}
}

static bool quick_setting(enum fplinux_ui_setting_kind kind)
{
	switch (kind) {
	case FPLINUX_UI_SETTING_BRIGHTNESS:
	case FPLINUX_UI_SETTING_BRIGHTNESS_PREVIEW:
	case FPLINUX_UI_SETTING_VOLUME:
	case FPLINUX_UI_SETTING_VOLUME_PREVIEW:
	case FPLINUX_UI_SETTING_VOLUME_STEP:
	case FPLINUX_UI_SETTING_VOLUME_COMMIT:
	case FPLINUX_UI_SETTING_WIFI:
		return true;
	default:
		return false;
	}
}

static void clock_reply(struct fplinux_session *session,
			struct process *process, uint32_t serial,
			enum clock_request_op operation,
			const struct clock_result *result)
{
	struct fplinux_ui_session_message response = {
		.type = FPLINUX_UI_SESSION_CLOCK_REPLY,
		.serial = serial,
	};

	response.clock_reply.operation = operation;
	if (!session->clock_ready) {
		response.clock_reply.kind = FPLINUX_UI_CLOCK_UNAVAILABLE;
		fplinux_ui_session_send(process->control_fd, &response);
		return;
	}
	if (process == &session->launcher) {
		response.clock_reply.kind = FPLINUX_UI_CLOCK_RING;
		response.clock_reply.status = result->status;
		clock_cbor_ring_from_model(&session->clock.model,
					   &response.clock_reply.ring);
	} else {
		response.clock_reply.kind = FPLINUX_UI_CLOCK_SNAPSHOT;
		response.clock_reply.snapshot = session->clock.model;
		response.clock_reply.result = *result;
	}
	fplinux_ui_session_send(process->control_fd, &response);
}

static bool handle_clock(struct fplinux_session *session,
			 struct process *process,
			 const struct fplinux_ui_session_message *message)
{
	struct clock_request request = message->clock_request;
	struct clock_result result = {
		.storage = session->clock.storage,
	};

	if (process != &session->launcher) {
		if (strcmp(process->policy.app_id, FPLINUX_SESSION_CLOCK))
			return false;
		/* Commands queued before Home cannot control a retained app. */
		if (process != session->app || !app_in_foreground(session))
			return true;
	}
	if (process->policy.closing || process->leaving)
		return true;
	result.status = CLOCK_OK;
	if (result.status == CLOCK_OK && process == &session->launcher &&
	    request.op != CLOCK_REQUEST_DISMISS &&
	    request.op != CLOCK_REQUEST_SNOOZE)
		return false;
	if (result.status == CLOCK_OK && session->clock_ready) {
		if (request.op != CLOCK_REQUEST_SNAPSHOT &&
		    process->clock_serial == message->serial) {
			if (clock_cbor_request_equal(&process->clock_request,
						     &request))
				result = fplinux_session_clock_retry(
					&session->clock,
					fplinux_session_now_ms(session));
			else
				result.status = CLOCK_INVALID;
		} else {
			result = fplinux_session_clock_apply(
				&session->clock, &request, wall_utc(session),
				fplinux_session_now_ms(session));
			if (result.applied &&
			    request.op != CLOCK_REQUEST_SNAPSHOT) {
				process->clock_serial = message->serial;
				process->clock_request = request;
			}
		}
	}
	clock_reply(session, process, message->serial, request.op, &result);
	clock_power(session, fplinux_session_now_ms(session));
	send_active(session);
	changed(session);
	return true;
}

static unsigned int system_sleep_modes(const char *path)
{
	char mode[32];
	FILE *file;
	unsigned int modes = 0;

	if (!path || !(file = fopen(path, "re")))
		return 0;
	while (fscanf(file, "%31s", mode) == 1) {
		if (!strcmp(mode, "freeze"))
			modes |= 1U << FPLINUX_UI_AUTOSLEEP_NORMAL;
		else if (!strcmp(mode, "standby"))
			modes |= 1U << FPLINUX_UI_AUTOSLEEP_DEEP;
	}
	fclose(file);
	return modes;
}

static int enter_system_standby(const struct fplinux_session *session,
				enum fplinux_ui_autosleep_mode mode,
				const char *count, size_t length,
				const char **blocker)
{
	const char *command = mode == FPLINUX_UI_AUTOSLEEP_NORMAL ? "freeze\n" :
								    "standby\n";
	const char *lock_path = session->options.card_lock_path;
	int lock = -1;
	int error = 0;

	if (lock_path) {
		lock = open(lock_path, O_RDONLY | O_CREAT | O_CLOEXEC, 0600);
		if (lock < 0)
			return errno;
		if (flock(lock, LOCK_EX | LOCK_NB) < 0) {
			error = errno;
			if (blocker && error == EWOULDBLOCK)
				*blocker = FPLINUX_UI_STANDBY_STORAGE_BUSY;
		}
	}
	if (!error && count) {
		error = fplinux_session_write_power(
			session->options.wakeup_count_path, count, length);
		/* The kernel rejected a stale wakeup_count before entering sleep. */
		if (error == EINVAL)
			error = ECANCELED;
	}
	if (!error)
		error = fplinux_session_write_power(
			session->options.standby_path, command,
			strlen(command));
	if (lock >= 0)
		close(lock);
	return error;
}

static const char *pcm_blocker(const char *path, const char *busy_reason)
{
	char state[64];
	FILE *status = path ? fopen(path, "re") : NULL;
	const char *reason;

	if (!status)
		return path && errno != ENOENT ? FPLINUX_UI_STANDBY_FAILED :
						 NULL;
	/* ALSA reports "closed" when the substream has no owner. */
	if (!fgets(state, sizeof(state), status))
		reason = FPLINUX_UI_STANDBY_FAILED;
	else if (!strcmp(state, "closed\n"))
		reason = NULL;
	else if (!strncmp(state, "state:", sizeof("state:") - 1))
		reason = busy_reason;
	else
		reason = FPLINUX_UI_STANDBY_FAILED;
	fclose(status);
	return reason;
}

static bool file_jobs_busy(const struct fplinux_session *session)
{
	for (unsigned int i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		const struct process *process = &session->tasks[i];

		if (!is_running(process))
			continue;
		if (process->file_job_active ||
		    (!strcmp(process->policy.app_id, FPLINUX_SESSION_FILES) &&
		     (!process->file_job_known || process->control_fd < 0)))
			return true;
	}
	return false;
}

static const char *standby_blocker(const struct fplinux_session *session)
{
	int64_t alarm = fplinux_session_clock_alarm_deadline(&session->clock);
	const char *reason;

	if (clock_due(session) || (alarm && (!session->alarm_wakes_system ||
					     session->alarm_due_utc != alarm ||
					     alarm <= wall_utc(session))))
		return FPLINUX_UI_STANDBY_CLOCK_BUSY;
	if (fplinux_session_storage_busy(session->storage) ||
	    fplinux_session_bluetooth_busy(session->bluetooth) ||
	    file_jobs_busy(session))
		return FPLINUX_UI_STANDBY_STORAGE_BUSY;
	if (fplinux_session_audio_playing(&session->audio) ||
	    fplinux_session_bluetooth_power_link_active(
		    session->bluetooth_power))
		return FPLINUX_UI_STANDBY_BUSY;
	reason = pcm_blocker(session->options.audio_capture_status_path,
			     FPLINUX_UI_STANDBY_CAPTURE_BUSY);
	return reason ? reason :
			pcm_blocker(session->options.audio_playback_status_path,
				    FPLINUX_UI_STANDBY_BUSY);
}

static bool standby_busy(const struct fplinux_session *session)
{
	return standby_blocker(session) != NULL;
}

static bool standby_home(const struct fplinux_session *session)
{
	const struct process *launcher = &session->launcher;

	return session->startup_presented && is_running(launcher) &&
	       launcher->control_fd >= 0 && launcher->policy.ready &&
	       session->launcher_home_view && !session->launcher_tasks_view &&
	       !app_in_foreground(session) && !session->app->policy.shown &&
	       !launch_in_progress(session) && !clock_due(session) &&
	       !notice_due(session) && !bluetooth_due(session);
}

static void standby_reply(const struct process *launcher, uint32_t serial,
			  const char *reason)
{
	struct fplinux_ui_session_message response = {
		.type = reason ? FPLINUX_UI_SESSION_ERROR :
				 FPLINUX_UI_SESSION_STANDBY,
		.serial = serial,
	};

	if (launcher->control_fd < 0)
		return;
	if (reason)
		fplinux_session_copy_value(response.reason,
					   sizeof(response.reason), reason);
	fplinux_ui_session_send(launcher->control_fd, &response);
}

static void finish_manual_standby(struct fplinux_session *session,
				  const char *reason)
{
	struct manual_standby *standby = &session->manual_standby;
	uint32_t serial = standby->serial;
	pid_t pid = standby->launcher_pid;

	fplinux_session_wakeup_cancel(&standby->wakeup);
	*standby = (struct manual_standby){ 0 };
	if (session->launcher.policy.pid == pid)
		standby_reply(&session->launcher, serial, reason);
}

static void cancel_manual_standby(struct fplinux_session *session,
				  const char *reason)
{
	if (!session->manual_standby.serial)
		return;
	fplinux_session_power_cancel_standby(&session->power,
					     fplinux_session_now_ms(session));
	session->light_pending = true;
	session->wake_submission = (struct wake_submission){ 0 };
	update_visibility(session);
	send_active(session);
	finish_manual_standby(session, reason);
}

static void standby_request(struct fplinux_session *session,
			    const struct fplinux_ui_session_message *request)
{
	struct process *launcher = &session->launcher;
	struct manual_standby *standby = &session->manual_standby;
	struct fplinux_ui_session_message prepare = {
		.type = FPLINUX_UI_SESSION_STANDBY_PREPARE,
		.serial = request->serial,
	};
	uint64_t now = fplinux_session_now_ms(session);
	const char *reason;

	if (standby->serial == request->serial)
		return;
	if (standby->serial || !standby_home(session) ||
	    !fplinux_session_quick_settings_shown(session) ||
	    !fplinux_session_power_is_visible(&session->power) ||
	    session->light_pending || session->power.red_pressed) {
		standby_reply(launcher, request->serial, NULL);
		return;
	}
	reason = standby_blocker(session);
	if (!session->standby_available)
		reason = FPLINUX_UI_STANDBY_FAILED;
	if (reason || !show_backlight(session, 0)) {
		standby_reply(launcher, request->serial,
			      reason ? reason : FPLINUX_UI_STANDBY_FAILED);
		return;
	}
	*standby = (struct manual_standby){
		.serial = request->serial,
		.launcher_pid = launcher->policy.pid,
		.deadline_ms = now + FPLINUX_SESSION_STANDBY_PREPARE_MS,
	};
	standby->power_key_count_known =
		power_key_wakeups(session, &standby->power_key_wakeups);
	session->standby_ok_held = fplinux_session_power_key_is_down(
		&session->power, FPLINUX_KEY_OK);
	fplinux_session_power_blank_for_standby(&session->power, now);
	/* Even cancellation in this dispatch must wait for a new visible frame. */
	session->lit_display = FPLINUX_UI_SESSION_DISPLAY_OFF;
	update_visibility(session);
	if ((session->options.wakeup_count_path &&
	     fplinux_session_wakeup_start(
		     &standby->wakeup, session->options.wakeup_count_path)) ||
	    !fplinux_ui_session_send(launcher->control_fd, &prepare))
		cancel_manual_standby(session, FPLINUX_UI_STANDBY_FAILED);
}

static bool receive_message(struct fplinux_session *session, struct peer *peer,
			    const struct fplinux_ui_session_message *message)
{
	struct process *process = process_for_pid(session, peer->pid);

	if (!process || peer->uid != process->uid)
		return false;
	if (!peer->authenticated) {
		if (message->type != FPLINUX_UI_SESSION_HELLO ||
		    strcmp(message->app_id, process->policy.app_id) ||
		    process->control_fd >= 0)
			return false;
		peer->authenticated = true;
		process->control_fd = peer->fd;
		process->connected = true;
		send_config(session, process);
		send_modem_to(session, process, &session->modem);
		return true;
	}
	switch (message->type) {
	case FPLINUX_UI_SESSION_STANDBY:
		if (process != &session->launcher)
			return false;
		standby_request(session, message);
		break;
	case FPLINUX_UI_SESSION_STANDBY_PREPARE:
		if (process != &session->launcher)
			return false;
		if (session->manual_standby.serial == message->serial &&
		    session->manual_standby.launcher_pid == peer->pid &&
		    session->launcher_quick_settings_view)
			session->manual_standby.prepared = true;
		break;
	case FPLINUX_UI_SESSION_WIFI_REQUEST:
		if (strcmp(process->policy.app_id, FPLINUX_SESSION_SETTINGS))
			return false;
		wifi_request(session, process, message);
		break;
	case FPLINUX_UI_SESSION_SSH_REQUEST:
		if (strcmp(process->policy.app_id, FPLINUX_SESSION_SETTINGS))
			return false;
		ssh_request(session, process, message);
		break;
	case FPLINUX_UI_SESSION_BLUETOOTH_POWER:
		if (process != &session->launcher &&
		    strcmp(process->policy.app_id, FPLINUX_SESSION_SETTINGS))
			return false;
		bluetooth_power_request(session, process, message);
		break;
	case FPLINUX_UI_SESSION_STORAGE_REQUEST:
		if (process == &session->launcher)
			return false;
		storage_request(session, process, message);
		break;
	case FPLINUX_UI_SESSION_FILE_JOB:
		if (strcmp(process->policy.app_id, FPLINUX_SESSION_FILES) &&
		    strcmp(process->policy.app_id, FPLINUX_SESSION_SETTINGS))
			return false;
		process->file_job_known = true;
		process->file_job_active = message->enabled;
		break;
	case FPLINUX_UI_SESSION_OPEN_FILE:
		if (process == &session->launcher)
			return false;
		open_document(session, process, message);
		break;
	case FPLINUX_UI_SESSION_BLUETOOTH_SEND:
		if (strcmp(process->policy.app_id, FPLINUX_SESSION_FILES))
			return false;
		open_document(session, process, message);
		break;
	case FPLINUX_UI_SESSION_BLUETOOTH_ACTION:
		if (process != &session->launcher)
			return false;
		bluetooth_action(session, message);
		break;
	case FPLINUX_UI_SESSION_DOCUMENT_CHOICE:
		if (process->policy.token != session->document.origin_token ||
		    message->serial != session->document.request_id)
			break;
		if (!message->app_id[0])
			document_result(session, FPLINUX_UI_DOCUMENT_CANCELLED,
					0);
		else
			open_document_with(session, message->app_id);
		break;
	case FPLINUX_UI_SESSION_DOCUMENT_RESULT:
		if (process == &session->launcher)
			return false;
		handler_document_result(session, process, message);
		break;
	case FPLINUX_UI_SESSION_READY:
		if (!process->policy.ready && process->drawn)
			process->handoff_ms = fplinux_session_now_ms(session);
		process->policy.ready = true;
		bluetooth_ready(session, process);
		if (process == session->app)
			finish_activation(session);
		send_active(session);
		if (process == &session->launcher ||
		    !strcmp(process->policy.app_id, FPLINUX_SESSION_SETTINGS)) {
			wifi_publish(session, process);
			bluetooth_power_reply(
				process, session->bluetooth_power_status, 0);
		}
		if (!strcmp(process->policy.app_id, FPLINUX_SESSION_SETTINGS))
			ssh_publish(session, process, 0, 0);
		break;
	case FPLINUX_UI_SESSION_LAUNCH:
		if (process != &session->launcher)
			return false;
		if (launch_in_progress(session) || clock_due(session))
			break;
		if (process->policy.closing)
			return false;
		/* Nothing starts behind the keyguard. */
		if (!session->power.locked) {
			cancel_manual_standby(session, NULL);
			clear_tasks_return(session);
			launch(session, message->app_id,
			       FPLINUX_UI_SESSION_ACTIVATION_OPEN,
			       message->has_frame ? message->frame_fd : -1,
			       message->has_frame ? message->width : 0,
			       message->has_frame ? message->height : 0);
		}
		break;
	case FPLINUX_UI_SESSION_SELECT:
		if (process != &session->launcher)
			return false;
		if (message->launcher_view == FPLINUX_UI_LAUNCHER_VIEW_TASKS) {
			if (message->enabled)
				cancel_manual_standby(session, NULL);
			session->launcher_tasks_view = message->enabled;
			break;
		}
		if (message->launcher_view ==
		    FPLINUX_UI_LAUNCHER_VIEW_QUICK_SETTINGS) {
			session->launcher_quick_settings_view =
				message->enabled;
			if (message->enabled ||
			    !session->manual_standby.prepared)
				cancel_manual_standby(session, NULL);
			if (fplinux_session_quick_settings_shown(session))
				send_system_levels(session, process);
			break;
		}
		if (message->selected_id[0] &&
		    !fplinux_desktop_entry_valid_id(message->selected_id))
			return false;
		if (message->launcher_view == FPLINUX_UI_LAUNCHER_VIEW_HOME)
			session->launcher_home_view = true;
		else if (message->launcher_view ==
			 FPLINUX_UI_LAUNCHER_VIEW_CATALOGUE) {
			cancel_manual_standby(session, NULL);
			session->launcher_home_view = false;
		}
		if (message->launcher_catalogue ==
		    FPLINUX_UI_LAUNCHER_CATALOGUE_GRID)
			session->launcher_list = false;
		else if (message->launcher_catalogue ==
			 FPLINUX_UI_LAUNCHER_CATALOGUE_LIST)
			session->launcher_list = true;
		fplinux_session_copy_value(session->selected_id,
					   sizeof(session->selected_id),
					   message->selected_id);
		break;
	case FPLINUX_UI_SESSION_ACTIVE_ACK:
		if (process != &session->launcher)
			return false;
		/* The runtime has received a sync reply after this ACTIVE's commit. */
		if (message->serial &&
		    message->serial == session->last_active.serial) {
			session->launcher_ack_serial = message->serial;
			if (!session->startup_presented)
				session->startup_ack_serial =
					session->startup_commit_serial;
			session->bluetooth_drawn_id =
				session->last_active.bluetooth_prompt.id;
			session->bluetooth_drawn_phase =
				session->last_active.bluetooth_prompt.phase;
			session->clock_drawn_event =
				session->last_active_clock_event;
			if (session->battery_notice !=
				    FPLINUX_SESSION_BATTERY_ALERT_NONE &&
			    !strcmp(session->last_active.notice,
				    battery_notice_code(
					    session->battery_notice)))
				session->battery_notice_drawn = true;
		}
		if (message->serial &&
		    message->serial == session->launcher_wait_serial) {
			session->launcher_wait_serial = 0;
			session->launcher_draws_app =
				session->launcher_named_app;
		}
		break;
	case FPLINUX_UI_SESSION_REDRAW_ACK:
		if (process->policy.pid == session->redraw_pid &&
		    process->policy.token == session->redraw_token &&
		    message->serial &&
		    message->serial == session->redraw_serial)
			session->redraw_ready = true;
		break;
	case FPLINUX_UI_SESSION_ACTIVATION_ACK:
		if (process == &session->launcher)
			return false;
		if (session->launch_starting && !session->pending_id[0] &&
		    process == session->app && !process->policy.closing &&
		    !strcmp(process->policy.app_id, session->launch_id) &&
		    message->serial == session->launch_generation) {
			session->activation_ready = true;
			finish_activation(session);
			send_active(session);
		}
		break;
	case FPLINUX_UI_SESSION_CLOSE_ACK:
		if (process->policy.pid == session->close_pid &&
		    process->policy.token == session->close_token &&
		    message->serial == session->close_scene_serial)
			session->close_frame_ready = true;
		break;
	case FPLINUX_UI_SESSION_TITLE:
		process->title_supplied = true;
		fplinux_session_copy_value(process->policy.title,
					   sizeof(process->policy.title),
					   message->title);
		send_active(session);
		send_tasks(session);
		break;
	case FPLINUX_UI_SESSION_SOFTKEYS:
		process->local_softkeys = message->visible;
		fplinux_session_copy_value(process->left, sizeof(process->left),
					   message->left);
		fplinux_session_copy_value(process->centre,
					   sizeof(process->centre),
					   message->centre);
		fplinux_session_copy_value(
			process->right, sizeof(process->right), message->right);
		send_active(session);
		break;
	case FPLINUX_UI_SESSION_HOME:
		if (clock_due(session))
			break;
		/* A queued Home from a retained task cannot send another app Home. */
		if (process != session->app && process != &session->launcher)
			break;
		fplinux_session_home(session);
		break;
	case FPLINUX_UI_SESSION_BACK_KEEP_RUNNING:
		if (process == &session->launcher)
			return false;
		back_keep_running(session, process);
		break;
	case FPLINUX_UI_SESSION_CANCEL:
		if (process != &session->launcher)
			return false;
		if (!session->power.locked && !notice_covers_app(session) &&
		    !clock_due(session))
			fplinux_session_cancel_launch(session);
		break;
	case FPLINUX_UI_SESSION_BUSY:
		/* A command queued before Home cannot start a hidden launch modal. */
		if (process != session->app && process != &session->launcher)
			break;
		if (process != session->app)
			return false;
		set_busy(session, message);
		break;
	case FPLINUX_UI_SESSION_EXIT:
		if (process == &session->launcher) {
			if (!process->policy.closing)
				process->failed = true;
			request_close(session, process);
		} else if (!process->policy.closing) {
			/* A document can finish before it has a frame to activate. */
			if (owns_document_request(&session->document, process,
						  message->serial)) {
				set_document_return_origin(process,
							   &session->document);
				document_result(session,
						FPLINUX_UI_DOCUMENT_ACCEPTED,
						0);
			}
			prepare_user_close(session, process);
		}
		break;
	case FPLINUX_UI_SESSION_CLOSE_REPLY:
		if (process == &session->launcher)
			return false;
		close_reply(session, process, message);
		break;
	case FPLINUX_UI_SESSION_KEEP_SCREEN_ON:
		process->keep_screen_on = message->enabled;
		break;
	case FPLINUX_UI_SESSION_VIBRATE:
		if (process != session->app)
			break;
		if (!message->pattern_count) {
			fplinux_session_vibration_stop(&session->vibration);
		} else if (!session->has_vibrator ||
			   !foreground_media_eligible(session)) {
			reply(process, FPLINUX_UI_SESSION_ERROR, "vibration",
			      "",
			      strerror(session->has_vibrator ? EAGAIN :
							       ENODEV));
		} else {
			session->vibration_pid = process->policy.pid;
			fplinux_session_vibration_play(
				&session->vibration, message->pattern,
				message->pattern_count, message->repeat,
				fplinux_session_now_ms(session));
		}
		break;
	case FPLINUX_UI_SESSION_LIGHT_EFFECT:
		handle_light_effect(session, process, message);
		break;
	case FPLINUX_UI_SESSION_SETTING:
		if (message->setting.operation == FPLINUX_UI_SETTING_RESULT)
			return false;
		if (process == &session->launcher) {
			if (!quick_setting(message->setting.kind))
				return false;
			if (fplinux_session_quick_settings_shown(session))
				handle_setting(session, process, message);
			else
				fplinux_session_setting_error(process, message,
							      "not-foreground");
			break;
		}
		if (!public_setting(&message->setting) &&
		    strcmp(process->policy.app_id, FPLINUX_SESSION_SETTINGS))
			return false;
		/* Settings parked on Home has no active settings authority. */
		if (process != session->app || !app_in_foreground(session) ||
		    launcher_on_top(session)) {
			fplinux_session_setting_error(process, message,
						      "not-foreground");
			break;
		}
		handle_setting(session, process, message);
		break;
	case FPLINUX_UI_SESSION_CLOCK:
		return handle_clock(session, process, message);
	case FPLINUX_UI_SESSION_DISMISS:
		if (process != &session->launcher ||
		    (strcmp(message->notice, "battery-low") &&
		     strcmp(message->notice, "battery-critical")))
			return false;
		/* A low notice closed after it became critical leaves that. */
		if (!strcmp(message->notice,
			    battery_notice_code(session->battery_notice))) {
			session->battery_notice =
				FPLINUX_SESSION_BATTERY_ALERT_NONE;
			session->battery_notice_drawn = false;
		}
		break;
	case FPLINUX_UI_SESSION_MODE:
		if (process == &session->launcher ||
		    (message->mode != FPLINUX_UI_SESSION_INTEGRATED &&
		     message->mode != FPLINUX_UI_SESSION_FULLSCREEN))
			return false;
		/* switch_mode() applies retained requests when the task returns. */
		if (!process->policy.closing &&
		    process->policy.lifecycle != FPLINUX_UI_SESSION_CLOSING &&
		    message->mode != process->requested_mode) {
			process->requested_mode = message->mode;
			process->mode_ms = fplinux_session_now_ms(session);
			process->placed_by_buffer = true;
		}
		break;
	case FPLINUX_UI_SESSION_TASKS:
		if (process != &session->launcher || message->has_tasks)
			return false;
		send_tasks(session);
		break;
	case FPLINUX_UI_SESSION_ACTIVATE:
	case FPLINUX_UI_SESSION_CLOSE_TASK: {
		struct process *task;

		if (process != &session->launcher)
			return false;
		task = task_for_id(session, message->app_id);
		if (!task || task->policy.token != message->token ||
		    task->policy.closing ||
		    task->policy.lifecycle == FPLINUX_UI_SESSION_CLOSING ||
		    session->power.locked || notice_covers_app(session) ||
		    launch_in_progress(session) || clock_due(session)) {
			reply(process, FPLINUX_UI_SESSION_ERROR, "", "",
			      "task-unavailable");
			send_tasks(session);
			break;
		}
		clear_tasks_return(session);
		if (message->type == FPLINUX_UI_SESSION_ACTIVATE) {
			launch(session, message->app_id,
			       FPLINUX_UI_SESSION_ACTIVATION_RESUME, -1, 0, 0);
		} else {
			task->close_return_tasks = session->launcher_tasks_view;
			prepare_user_close(session, task);
		}
		break;
	}
	case FPLINUX_UI_SESSION_SYSTEM_LEVELS:
		return false;
	default:
		return false;
	}
	return true;
}

static void accept_peers(struct fplinux_session *session)
{
	int fd;

	while ((fd = accept4(session->listener_fd, NULL, NULL,
			     SOCK_CLOEXEC | SOCK_NONBLOCK)) >= 0) {
		struct ucred credentials = { 0 };
		socklen_t bytes = sizeof(credentials);
		struct process *process = NULL;
		struct peer *peer = NULL;
		unsigned int i;

		for (i = 0; i < FPLINUX_SESSION_PEERS; ++i)
			if (session->peers[i].fd < 0) {
				peer = &session->peers[i];
				break;
			}
		if (peer && getsockopt(fd, SOL_SOCKET, SO_PEERCRED,
				       &credentials, &bytes) == 0)
			process = process_for_pid(session, credentials.pid);
		if (!process || credentials.uid != process->uid ||
		    !add_fd(session, fd)) {
			close(fd);
			continue;
		}
		peer->fd = fd;
		peer->pid = credentials.pid;
		peer->uid = credentials.uid;
		peer->accepted_ms = fplinux_session_now_ms(session);
	}
}

static void disconnect_peer(struct fplinux_session *session, struct peer *peer)
{
	struct process *process = process_for_pid(session, peer->pid);

	if (peer->fd == session->storage_origin_fd) {
		session->storage_origin_token = 0;
		session->storage_origin_fd = -1;
	}
	if (process && process->control_fd == peer->fd) {
		if (!process->policy.closing)
			process->disconnected = true;
		process->control_fd = -1;
		settings_gone(session, process);
		request_close(session, process);
	}
	remove_fd(session, peer->fd);
	memset(peer, 0, sizeof(*peer));
	peer->fd = -1;
}

static void reap_process(struct fplinux_session *session,
			 struct process *process)
{
	int status = -1;
	pid_t pid = process->policy.pid;
	pid_t reaped;
	unsigned int i;
	bool restart_document;

	if (!pid)
		return;
	reaped = waitpid(pid, &status, WNOHANG);
	if (reaped != pid && !(reaped < 0 && errno == ECHILD))
		return;
	restart_document =
		session->document.request_id && session->document.restarting &&
		session->document.handler_token == process->policy.token;
	if (session->document.request_id &&
	    session->document.origin_token == process->policy.token) {
		bool delivered = document_delivered(session);
		bool owns_launch = session->launch_starting &&
				   session->document.serial ==
					   session->launch_generation;

		if (restart_document && session->document.self_target) {
			/* The reply owner exits intentionally; the saved return target
			 * belongs to the relaunched handler, not to the dead peer. */
			session->document.origin_token = 0;
		} else {
			memset(&session->document, 0,
			       sizeof(session->document));
		}
		if (!restart_document && owns_launch) {
			if (delivered)
				finish_launch(session);
			else
				fplinux_session_cancel_launch(session);
		}
	}
	if (session->document.request_id &&
	    session->document.handler_token == process->policy.token &&
	    !restart_document)
		document_result(session, FPLINUX_UI_DOCUMENT_ERROR,
				process->failed ? ETIMEDOUT : EIO);
	if (!restart_document && process == session->app &&
	    process->policy.closing && !process->failed &&
	    !process->disconnected && process->return_origin)
		session->return_token = process->return_origin;
	/* Descendants cannot outlive the application process group. */
	kill(-pid, SIGKILL);
	/*
	 * An unrequested exit hangs up first, which marks the process closing;
	 * its exit status still decides whether that was a crash. A child that
	 * never connected and exited with the exec/credential failure status
	 * could not start.
	 */
	if (!process->cancelled &&
	    (!process->policy.closing || process->disconnected) &&
	    process != &session->launcher &&
	    (status < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0)) {
		bool start_failed = !process->connected && WIFEXITED(status) &&
				    (WEXITSTATUS(status) == 126 ||
				     WEXITSTATUS(status) == 127);

		fplinux_session_copy_value(
			session->error, sizeof(session->error),
			start_failed ? "app-start-failed" : "app-crashed");
	}
	if (process == &session->launcher &&
	    (!process->policy.closing || process->disconnected ||
	     process->failed))
		++session->launcher_failures;
	for (i = 0; i < FPLINUX_SESSION_PEERS; ++i)
		if (session->peers[i].fd >= 0 && session->peers[i].pid == pid) {
			remove_fd(session, session->peers[i].fd);
			memset(&session->peers[i], 0,
			       sizeof(session->peers[i]));
			session->peers[i].fd = -1;
		}
	remove_fd(session, process->pid_fd);
	fplinux_session_audio_gone(&session->audio, pid,
				   fplinux_session_now_ms(session));
	fprintf(stderr, "fplinux-session: reaped %s pid=%ld status=%d\n",
		process->policy.app_id, (long)pid, status);
	settings_gone(session, process);
	if (process == session->app && !session->pending_id[0])
		finish_launch(session);
	if (process == session->app) {
		session->app = &session->idle_app;
	}
	initialize_process(process);
	if (restart_document) {
		session->document.waiting = false;
		session->document.handler_token = 0;
	}
	fplinux_session_power_activity(&session->power, false,
				       fplinux_session_now_ms(session));
	send_active(session);
	send_tasks(session);
	changed(session);
}

/*
 * Swaps the foreground application and the launcher in one repaint, so that
 * no frame shows neither. An application is shown with its first buffer, an
 * integrated one only with the launcher's frame that draws its bars. A
 * leaving application gets CLOSE with the launcher's frame that no longer
 * draws them; the launcher of a fullscreen application starts for it first.
 * After FPLINUX_SESSION_HANDOFF_MS the swap no longer waits for the launcher.
 */
static void hand_off(struct fplinux_session *session, uint64_t time,
		     bool *needs_tick)
{
	struct process *app = session->app;
	const struct process *launcher = &session->launcher;
	bool connected = is_running(launcher) && launcher->control_fd >= 0;
	bool settled = connected && !session->launcher_wait_serial;
	bool waits;

	if (!is_running(app) || !app->drawn || !app->policy.ready ||
	    (app->policy.shown && !app->leaving))
		return;
	/* An old buffer and the launcher timeout cannot acknowledge activation. */
	if (!app->leaving && session->launch_starting &&
	    !session->activation_ready) {
		*needs_tick = true;
		return;
	}
	/* Nothing to swap on screen; a hidden launcher does not draw either. */
	if (launcher_on_top(session) ||
	    session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF)
		waits = false;
	else if (app->leaving)
		waits = !(settled && !session->launcher_draws_app) &&
			(connected || (!session->destroying &&
				       session->launcher_failures < 3));
	else
		waits = app->policy.mode == FPLINUX_UI_SESSION_INTEGRATED &&
			connected && !(settled && session->launcher_draws_app);
	if (waits && time - app->handoff_ms < FPLINUX_SESSION_HANDOFF_MS) {
		*needs_tick = true;
		return;
	}
	if (waits) {
		fprintf(stderr,
			"fplinux-session: the launcher did not draw within %u ms; %s %s without it\n",
			FPLINUX_SESSION_HANDOFF_MS,
			app->leaving ? "closing" : "showing",
			app->policy.app_id);
		/* Later swaps wait for its answers afresh. */
		session->launcher_wait_serial = 0;
		session->launcher_draws_app = session->launcher_named_app;
	}
	if (app->leaving) {
		if (app->park_on_leave)
			park_app(session);
		else
			request_close(session, app);
		*needs_tick = true;
		return;
	}
	app->policy.shown = true;
	changed(session);
}

/*
 * Configures the foreground application for the mode that MODE asked for.
 * Going fullscreen is configured at once. A shown application goes between
 * the bars only once the launcher has drawn them for it, which the launcher
 * of a fullscreen application starts for; after FPLINUX_SESSION_HANDOFF_MS
 * it no longer waits. The shell places the surface in the new box with the
 * first buffer of its size; see place_app().
 */
static void switch_mode(struct fplinux_session *session, uint64_t time,
			bool *needs_tick)
{
	struct process *app = session->app;
	const struct process *launcher = &session->launcher;
	bool connected = is_running(launcher) && launcher->control_fd >= 0;
	bool settled = connected && !session->launcher_wait_serial;
	bool waits = false;

	if (!app_in_foreground(session) ||
	    app->requested_mode == app->policy.configured_mode)
		return;
	/* Nothing to wait for off screen; a hidden launcher does not draw. */
	if (app->requested_mode == FPLINUX_UI_SESSION_INTEGRATED &&
	    app->policy.shown && !launcher_on_top(session) &&
	    session->power.display != FPLINUX_UI_SESSION_DISPLAY_OFF)
		waits = !(settled && session->launcher_draws_app) &&
			(connected || (!session->destroying &&
				       session->launcher_failures < 3));
	if (waits && time - app->mode_ms < FPLINUX_SESSION_HANDOFF_MS) {
		*needs_tick = true;
		return;
	}
	if (waits) {
		fprintf(stderr,
			"fplinux-session: the launcher did not draw within %u ms; %s goes between the bars without it\n",
			FPLINUX_SESSION_HANDOFF_MS, app->policy.app_id);
		/* Later swaps wait for its answers afresh. */
		session->launcher_wait_serial = 0;
		session->launcher_draws_app = session->launcher_named_app;
	}
	app->policy.configured_mode = app->requested_mode;
	changed(session);
}

/*
 * A fullscreen application runs without the launcher, unless it asked for
 * the integrated mode: the launcher then draws the bars, until the
 * application is configured and placed fullscreen again.
 */
static bool app_runs_alone(const struct fplinux_session *session)
{
	const struct process *app = session->app;

	return app->declared_mode == FPLINUX_UI_SESSION_FULLSCREEN &&
	       app->requested_mode == FPLINUX_UI_SESSION_FULLSCREEN &&
	       app->policy.configured_mode == FPLINUX_UI_SESSION_FULLSCREEN &&
	       app->policy.mode == FPLINUX_UI_SESSION_FULLSCREEN;
}

static void manage_processes(struct fplinux_session *session, uint64_t time,
			     bool *needs_tick)
{
	struct fplinux_desktop_entry entry;
	bool locked = session->power.locked;
	unsigned int i;

	for (i = 0; i <= FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		struct process *process = process_at(session, i);
		bool startup_scene_missing;

		reap_process(session, process);
		if (!process->policy.pid)
			continue;
		startup_scene_missing =
			process == &session->launcher &&
			!session->startup_presented &&
			!session->startup_submission &&
			session->power.display !=
				FPLINUX_UI_SESSION_DISPLAY_OFF &&
			!startup_launcher(session);
		if (!process->policy.ready || !process->policy.framed ||
		    startup_scene_missing) {
			*needs_tick = true;
			uint64_t started =
				process == session->app &&
						session->launch_starting ?
					session->launch_ms :
					process->started_ms;

			if (time - started >= FPLINUX_SESSION_STARTUP_MS &&
			    !process->policy.closing &&
			    !(session->document.waiting &&
			      session->document.handler_token ==
				      process->policy.token) &&
			    !(process == session->app &&
			      session->launch_retained)) {
				fprintf(stderr,
					"fplinux-session: startup timed out for %s ready=%d frame=%d scene_missing=%d\n",
					process->policy.app_id,
					process->policy.ready,
					process->policy.framed,
					startup_scene_missing);
				process->failed = true;
				request_close(session, process);
			}
		}
		if (process->policy.closing) {
			*needs_tick = true;
			if (time - process->closing_ms >=
				    FPLINUX_SESSION_CLOSE_KILL_MS &&
			    !process->killed) {
				kill(-process->policy.pid, SIGKILL);
				process->killed = true;
			} else if (time - process->closing_ms >=
				   FPLINUX_SESSION_CLOSE_TERM_MS) {
				kill(-process->policy.pid, SIGTERM);
			}
		}
		if (process->close_serial && !process->close_waiting) {
			*needs_tick = true;
			if (time - process->close_requested_ms >=
			    FPLINUX_SESSION_PREPARE_CLOSE_MS)
				finish_user_close(session, process);
		}
		if (process->pid_fd < 0)
			*needs_tick = true;
	}
	if (session->document.cancel_requested) {
		*needs_tick = true;
		if (time - session->document.cancel_requested_ms >=
		    FPLINUX_SESSION_DOCUMENT_CANCEL_MS) {
			/* An unresponsive handler must not resume the cancelled VM. */
			session->launch_retained = false;
			fplinux_session_cancel_launch(session);
		}
	}
	if (session->launch_starting && !session->document.waiting) {
		*needs_tick = true;
		if (time - session->launch_ms >= FPLINUX_SESSION_STARTUP_MS) {
			document_launch_result(
				session, FPLINUX_UI_DOCUMENT_ERROR, ETIMEDOUT);
			fplinux_session_cancel_launch(session);
			fplinux_session_copy_value(session->error,
						   sizeof(session->error),
						   "app-start-failed");
			send_active(session);
		}
	}
	if (session->return_token && !launch_in_progress(session) &&
	    !session->power.locked && !clock_due(session)) {
		struct process *origin =
			task_for_token(session, session->return_token);

		session->return_token = 0;
		if (origin && is_running(origin) && !origin->policy.closing)
			launch(session, origin->policy.app_id,
			       FPLINUX_UI_SESSION_ACTIVATION_RESUME, -1, 0, 0);
	}
	if (session->document.restarting && !session->document.handler_token &&
	    !launch_in_progress(session)) {
		session->document.restarting = false;
		open_document_with(session, session->document.handler_id);
	}
	if (!session->destroying && !launch_in_progress(session) &&
	    !session->power.locked && !notice_covers_app(session) &&
	    !clock_due(session)) {
		for (i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i) {
			struct process *process = &session->tasks[i];

			if (!process->close_activate ||
			    !process->close_waiting || !is_running(process))
				continue;
			process->close_activate = false;
			launch(session, process->policy.app_id,
			       FPLINUX_UI_SESSION_ACTIVATION_RESUME, -1, 0, 0);
			break;
		}
	}
	if (!session->destroying && session->pending_id[0] &&
	    !session->app->policy.pid) {
		struct process *existing =
			task_for_id(session, session->pending_id);

		if (session->launch_activation ==
			    FPLINUX_UI_SESSION_ACTIVATION_RESUME &&
		    (!existing || !is_running(existing))) {
			reply(&session->launcher, FPLINUX_UI_SESSION_ERROR, "",
			      "", "task-unavailable");
			clear_pending_launch(session);
			finish_launch(session);
			send_tasks(session);
		} else if (!read_entry(session, session->pending_id, &entry) ||
			   entry.mode == FPLINUX_UI_SESSION_LAUNCHER) {
			document_launch_result(
				session, FPLINUX_UI_DOCUMENT_ERROR, ENOENT);
			fplinux_session_copy_value(session->error,
						   sizeof(session->error),
						   "app-unavailable");
			clear_pending_launch(session);
			finish_launch(session);
		} else if (existing && existing->policy.closing) {
			/* No replacement fork before the old instance is reaped. */
			request_close(session, existing);
			*needs_tick = true;
		} else if (entry.mode == FPLINUX_UI_SESSION_FULLSCREEN &&
			   !clock_due(session) &&
			   session->launcher.policy.pid) {
			/* A Home handoff may have restarted the fullscreen launcher. */
			request_close(session, &session->launcher);
			*needs_tick = true;
		} else if (entry.mode != FPLINUX_UI_SESSION_FULLSCREEN ||
			   !session->launcher.policy.pid) {
			if (existing && is_running(existing)) {
				session->app = existing;
				session->app->policy.shown = false;
				session->app->handoff_ms = time;
				set_lifecycle(session, session->app,
					      FPLINUX_UI_SESSION_FOREGROUND);
				send_activation(session, session->app);
				fplinux_session_power_activity(&session->power,
							       false, time);
				changed(session);
			} else {
				struct process *slot = free_task(session);

				if (!slot) {
					document_launch_result(
						session,
						FPLINUX_UI_DOCUMENT_ERROR,
						EUSERS);
					fplinux_session_copy_value(
						session->error,
						sizeof(session->error),
						"tasks-full");
					finish_launch(session);
				} else {
					session->app = slot;
					session->launch_retained = false;
					if (!start_process(session, slot,
							   &entry)) {
						document_launch_result(
							session,
							FPLINUX_UI_DOCUMENT_ERROR,
							errno ? errno : EIO);
						session->app =
							&session->idle_app;
						fplinux_session_copy_value(
							session->error,
							sizeof(session->error),
							"app-start-failed");
						finish_launch(session);
					}
				}
			}
			clear_pending_launch(session);
			send_active(session);
			*needs_tick = true;
		}
	}
	/*
	 * The keyguard, a notice and a leaving application need
	 * the launcher even above a fullscreen application.
	 */
	if (!session->destroying && !session->launcher.policy.pid &&
	    (!session->app->policy.pid || session->app->policy.closing ||
	     !app_runs_alone(session) || session->app->leaving || locked ||
	     notice_due(session) || bluetooth_due(session) ||
	     clock_due(session)) &&
	    (!session->pending_id[0] || session->app->leaving ||
	     clock_due(session)) &&
	    session->launcher_failures < 3) {
		if (!read_entry(session, FPLINUX_SESSION_LAUNCHER, &entry) ||
		    !start_process(session, &session->launcher, &entry))
			++session->launcher_failures;
		*needs_tick = true;
	}
	/* An unanswered notice keeps it, also while the display is off. */
	if (!locked && app_in_foreground(session) && app_runs_alone(session) &&
	    session->battery_notice == FPLINUX_SESSION_BATTERY_ALERT_NONE &&
	    !bluetooth_due(session) && !clock_due(session) &&
	    is_running(&session->launcher))
		request_close(session, &session->launcher);
	for (i = 0; i < FPLINUX_SESSION_PEERS; ++i) {
		struct peer *peer = &session->peers[i];

		if (peer->fd < 0 || peer->authenticated)
			continue;
		*needs_tick = true;
		if (time - peer->accepted_ms >= 1000)
			disconnect_peer(session, peer);
	}
	if (is_running(&session->launcher) && session->launcher.policy.ready &&
	    session->launcher.policy.framed) {
		if (session->startup_presented)
			session->launcher_failures = 0;
		if (!session->ready) {
			session->ready = true;
			changed(session);
		}
	}
	hand_off(session, time, needs_tick);
	switch_mode(session, time, needs_tick);
}

static void consider(uint64_t *earliest, uint64_t time)
{
	if (!*earliest || time < *earliest)
		*earliest = time;
}

static void settle_held_scene(struct fplinux_session *session)
{
	const struct process *launcher = &session->launcher;
	const struct process *requester;
	bool launcher_ready = is_running(launcher) && launcher->policy.ready &&
			      launcher->policy.framed &&
			      session->last_active_sent;
	bool launcher_current = launcher_ready &&
				session->launcher_ack_serial ==
					session->last_active.serial;

	if (session->held_scene == HELD_SCENE_NONE)
		return;
	if (session->power.locked ||
	    session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF) {
		clear_held_scene(session);
		return;
	}
	if (session->held_scene & HELD_SCENE_APPEARANCE) {
		requester = process_for_pid(session, session->redraw_pid);
		if (!requester || !is_running(requester) ||
		    requester->policy.token != session->redraw_token ||
		    requester != session->app || requester->leaving ||
		    (session->redraw_ready &&
		     (launcher_current || session->launcher_failures >= 3)))
			release_scene(session, HELD_SCENE_APPEARANCE);
	}
	if (session->held_scene & HELD_SCENE_CLOSE) {
		requester = process_for_pid(session, session->close_pid);
		if (!requester || !is_running(requester) ||
		    requester->policy.token != session->close_token ||
		    (requester == session->app && requester->policy.shown &&
		     session->close_frame_ready &&
		     (requester->policy.mode == FPLINUX_UI_SESSION_FULLSCREEN ||
		      launcher_current || session->launcher_failures >= 3)))
			release_scene(session, HELD_SCENE_CLOSE);
	}
	if (launch_in_progress(session) || session->pending_id[0])
		return;
	if ((session->held_scene & HELD_SCENE_LAUNCH) &&
	    app_in_foreground(session) && session->app->policy.shown)
		release_scene(session, HELD_SCENE_LAUNCH | HELD_SCENE_HOME);
	if (((launcher_ready && !session->launcher_wait_serial &&
	      !session->launcher_draws_app) ||
	     session->launcher_failures >= 3) &&
	    (!is_running(session->app) || !session->app->policy.shown))
		release_scene(session, HELD_SCENE_HOME | HELD_SCENE_LAUNCH);
}

static void arm_alarm(struct fplinux_session *session)
{
	int64_t due = fplinux_session_clock_alarm_deadline(&session->clock);
	struct itimerspec timer = { 0 };

	if (due == session->alarm_due_utc)
		return;
	timer.it_value.tv_sec = due;
	if (timerfd_settime(session->alarm_fd,
			    TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &timer,
			    NULL) < 0) {
		fprintf(stderr, "fplinux-session: cannot arm alarm: %s\n",
			strerror(errno));
		return;
	}
	session->alarm_due_utc = due;
}

static bool manual_standby_valid(const struct fplinux_session *session)
{
	return standby_home(session) &&
	       session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF &&
	       session->launcher.policy.pid ==
		       session->manual_standby.launcher_pid;
}

static bool autosleep_clock_busy(const struct clock_model *clock)
{
	if (clock->timer.state == CLOCK_TIMER_RUNNING ||
	    clock->stopwatch.running)
		return true;
	for (size_t i = 0; i < clock->alarm_count; ++i)
		if (clock->alarms[i].snoozed)
			return true;
	return false;
}

static bool power_key_wakeups(const struct fplinux_session *session,
			      unsigned long *count)
{
	const char *path = session->options.power_key_wakeups_path;
	FILE *file = path ? fopen(path, "re") : NULL;
	bool valid;

	if (!file)
		return false;
	valid = fscanf(file, "%lu", count) == 1;
	fclose(file);
	return valid;
}

static bool standby_resume_red(const struct fplinux_session *session)
{
	unsigned long count;

	return session->standby_resume_manual ||
	       (power_key_wakeups(session, &count) &&
		count != session->standby_power_key_wakeups);
}

static void finish_standby_resume(struct fplinux_session *session, uint64_t now,
				  uint64_t *earliest)
{
	if (!session->standby_resume_ms)
		return;
	if (now >= session->standby_resume_ms) {
		/* EIC1 can wake the AP after the user has already released Red. */
		if (session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF &&
		    standby_resume_red(session))
			fplinux_session_power_activity(&session->power, true,
						       now);
		session->standby_resume_ms = 0;
	} else {
		consider(earliest, session->standby_resume_ms);
	}
}

static bool autosleep_ready(struct fplinux_session *session)
{
	const struct fplinux_session_power *power = &session->power;
	struct fplinux_ui_ssh_state ssh;
	struct fplinux_ui_wifi_state wifi;

	if (!(session->autosleep_modes & (1U << session->settings.autosleep)) ||
	    session->manual_standby.serial || session->standby_resume_ms ||
	    !session->startup_presented || !session->launcher_home_view ||
	    session->launcher.control_fd < 0 || session->launcher_tasks_view ||
	    session->launcher_quick_settings_view ||
	    app_in_foreground(session) || launch_in_progress(session) ||
	    power->display != FPLINUX_UI_SESSION_DISPLAY_OFF ||
	    power->red_pressed ||
	    (!power->locked &&
	     power->auto_lock_seconds != FPLINUX_SESSION_AUTO_LOCK_OFF) ||
	    session->charger_online || standby_busy(session) ||
	    autosleep_clock_busy(&session->clock.model) ||
	    session->bluetooth_connect_request.pending ||
	    fplinux_session_bluetooth_power_discoverable(
		    session->bluetooth_power) ||
	    session->bluetooth_power_status.phase !=
		    FPLINUX_UI_BLUETOOTH_POWER_IDLE)
		return false;

	/* The PTY may be running work for which Session has no state. */
	if (task_for_id(session, FPLINUX_SESSION_TERMINAL))
		return false;
	fplinux_session_wireless_ssh_state(session->wireless, &ssh);
	fplinux_session_wireless_wifi_state(session->wireless, &wifi);
	/* Keeping the phone reachable takes precedence until network wake is ready. */
	return !ssh.enabled && !ssh.listening &&
	       !session->ssh_request.pending &&
	       !session->wifi_request.pending &&
	       (wifi.power == FPLINUX_UI_WIFI_UNAVAILABLE ||
		wifi.power == FPLINUX_UI_WIFI_OFF);
}

static uint64_t autosleep_due_ms(const struct fplinux_session *session)
{
	uint64_t idle =
		session->power.off_ms + FPLINUX_SESSION_AUTOSLEEP_IDLE_MS;

	if (session->autosleep_wakeup.pid > 0)
		return session->autosleep_deadline_ms;
	return idle > session->autosleep_retry_ms ? idle :
						    session->autosleep_retry_ms;
}

static int usb_link_flag(const char *path)
{
	FILE *file;
	char flag, trailing;
	int value = -EINVAL;

	if (!path)
		return -ENOENT;
	file = fopen(path, "re");
	if (!file)
		return -errno;
	if (fscanf(file, " %c %c", &flag, &trailing) == 1 && !ferror(file) &&
	    (flag == '0' || flag == '1'))
		value = flag - '0';
	fclose(file);
	return value;
}

static bool autosleep_usb_offline(const struct fplinux_session *session)
{
	int carrier;

	if (fplinux_session_external_power_read(
		    session->options.power_supply_dir,
		    session->options.autosleep_supply) !=
	    FPLINUX_SESSION_EXTERNAL_POWER_OFFLINE)
		return false;
	carrier = usb_link_flag(session->options.usb_carrier_path);
	if (carrier == 0 || carrier == -ENOENT)
		return true;
	/* Carrier can persist after unplug while the gadget bus is suspended. */
	return carrier == 1 &&
	       usb_link_flag(session->options.usb_suspended_path) == 1;
}

static void advance(struct fplinux_session *session)
{
	struct itimerspec timer = { 0 };
	struct fplinux_ui_session_clock_presentation clock_presentation;
	struct fplinux_ui_status_bar status_bar;
	struct fplinux_ui_bluetooth_power_status bluetooth;
	uint64_t time = fplinux_session_now_ms(session);
	uint64_t earliest = 0;
	bool needs_tick = false;
	uint64_t old_clock_event = session->clock.model.active.id;
	uint64_t old_clock_missed = session->clock.model.missed_total;
	uint64_t bluetooth_deadline = fplinux_session_bluetooth_power_advance(
		session->bluetooth_power, time);

	if (bluetooth_deadline)
		consider(&earliest, bluetooth_deadline);
	bluetooth =
		fplinux_session_bluetooth_power_state(session->bluetooth_power);
	/* A powered adapter confirms that the system bus is available. */
	if (bluetooth.powered && session->bluealsa_installed &&
	    !session->bluealsa) {
		session->bluealsa = fplinux_session_bluealsa_create();
		if (session->bluealsa &&
		    !add_fd(session,
			    fplinux_session_bluealsa_fd(session->bluealsa))) {
			fplinux_session_bluealsa_destroy(session->bluealsa);
			session->bluealsa = NULL;
		}
	}
	publish_bluetooth_power(session, bluetooth);
	fplinux_session_power_advance(&session->power, time);
	fplinux_session_bluealsa_dispatch(session->bluealsa);
	fplinux_session_audio_dispatch(&session->audio, time);
	/* An ACK may already have sent the next coalesced desired level. */
	publish_system_levels(session);
	refresh_audio_activity(session);
	fplinux_session_volume_finish_requests(session);
	finish_output_request(session);
	reconcile_bluetooth_output(session, time, &earliest);
	finish_outputs_query(session, time, &earliest);
	fplinux_session_volume_repeat_keys(session, time, &earliest);
	if (!session->clock_ready) {
		struct clock_result result = fplinux_session_clock_init(
			&session->clock, wall_utc(session), time,
			session->options.clock_preferences_directory);

		session->clock_ready = result.applied;
	} else {
		fplinux_session_clock_tick(&session->clock, wall_utc(session),
					   time);
	}
	arm_alarm(session);
	fplinux_session_clock_presentation(&session->clock,
					   &clock_presentation);
	if (session->settings_retry_ms && time >= session->settings_retry_ms)
		fplinux_session_save_settings(session);
	clock_power(session, time);
	manage_clock_signal(session, time, &needs_tick);
	if (clock_due(session))
		clear_held_scene(session);
	poll_power(session, time);
	poll_modem(session, time);
	if (session->manual_standby.serial && !manual_standby_valid(session))
		cancel_manual_standby(session, NULL);
	finish_standby_resume(session, time, &earliest);
	manage_processes(session, time, &needs_tick);
	quick_settings_gone(session);
	if (!app_in_foreground(session) || launcher_on_top(session))
		fplinux_session_volume_end_app_previews(session);
	settle_held_scene(session);
	fplinux_session_power_set_keep_screen_on(
		&session->power,
		keeps_screen_on(session) ||
			(bluetooth_due(session) &&
			 session->bluetooth_prompt.phase ==
				 FPLINUX_UI_BLUETOOTH_OFFER),
		time);
	if (session->lit_display == FPLINUX_UI_SESSION_DISPLAY_OFF &&
	    session->power.display != FPLINUX_UI_SESSION_DISPLAY_OFF) {
		/* Clients redraw before the backlight comes back. */
		session->light_pending = true;
		session->wake_submission = (struct wake_submission){ 0 };
	}
	session->lit_display = session->power.display;
	if (session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF) {
		session->light_pending = false;
		session->wake_submission = (struct wake_submission){ 0 };
	}
	if (session->was_locked != session->power.locked) {
		session->was_locked = session->power.locked;
		fprintf(stderr, "fplinux-session: keyguard %s\n",
			session->power.locked ? "engaged" : "released");
		changed(session);
	}
	if (session->was_raised != fplinux_session_launcher_on_top(session) ||
	    session->was_on_top != launcher_on_top(session)) {
		session->was_raised = fplinux_session_launcher_on_top(session);
		session->was_on_top = launcher_on_top(session);
		changed(session);
	}
	update_visibility(session);
	advance_media(session, time, &earliest);
	if (session->launch_shown != launch_is_shown(session)) {
		session->launch_shown = launch_is_shown(session);
		changed(session);
	}
	status_bar_snapshot(session, &clock_presentation, &status_bar);
	if (old_clock_event != session->clock.model.active.id ||
	    old_clock_missed != session->clock.model.missed_total ||
	    memcmp(&clock_presentation,
		   &session->last_active.clock_presentation,
		   sizeof(clock_presentation)) ||
	    !session->active_known ||
	    session->active_display != session->power.display ||
	    session->active_locked != session->power.locked ||
	    session->active_notice != session->power.notice ||
	    session->active_battery_notice != session->battery_notice ||
	    (bluetooth_due(session) ? session->bluetooth_prompt.id : 0) !=
		    session->last_active.bluetooth_prompt.id ||
	    memcmp(&status_bar, &session->last_active.status_bar,
		   sizeof(status_bar)) ||
	    memcmp(&session->modem, &session->last_active.modem,
		   sizeof(session->modem)))
		send_active(session);
	apply_lights(session);
	publish_system_levels(session);
	bool indicator_softkeys =
		launcher_on_top(session) || !app_in_foreground(session) ||
		!session->app->policy.shown ||
		session->app->policy.mode != FPLINUX_UI_SESSION_FULLSCREEN ||
		session->app->local_softkeys;

	if (fplinux_session_volume_advance_indicator(
		    session, time, &earliest,
		    notice_due(session) || bluetooth_due(session),
		    indicator_softkeys))
		changed(session);
	if (session->wifi_notice_deadline_ms) {
		if (time >= session->wifi_notice_deadline_ms ||
		    session->power.locked || clock_due(session) ||
		    notice_due(session) || bluetooth_due(session) ||
		    session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF) {
			session->wifi_notice_deadline_ms = 0;
			changed(session);
		} else {
			consider(&earliest, session->wifi_notice_deadline_ms);
		}
	}
	wifi_advance_restore(session, time);
	if (session->wifi_restore_deadline_ms)
		consider(&earliest, session->wifi_restore_deadline_ms);
	if (needs_tick)
		consider(&earliest, time + FPLINUX_SESSION_PROCESS_TICK_MS);
	if (launch_in_progress(session) &&
	    time - session->launch_ms < FPLINUX_SESSION_PROGRESS_MS)
		consider(&earliest,
			 session->launch_ms + FPLINUX_SESSION_PROGRESS_MS);
	if (fplinux_session_power_deadline(&session->power))
		consider(&earliest,
			 fplinux_session_power_deadline(&session->power));
	if (session->options.power_supply_dir)
		consider(&earliest, session->charger_poll_ms);
	if (session->options.modem_dir)
		consider(&earliest, session->modem_poll_ms);
	if (autosleep_ready(session))
		consider(&earliest, autosleep_due_ms(session));
	if (session->settings_retry_ms)
		consider(&earliest, session->settings_retry_ms);
	if (session->options.brightness_socket && session->brightness.fd < 0)
		consider(&earliest, session->brightness_retry_ms);
	if (fplinux_session_clock_deadline(&session->clock, time))
		consider(&earliest,
			 fplinux_session_clock_deadline(&session->clock, time));
	if (session->manual_standby.serial) {
		consider(&earliest, session->manual_standby.deadline_ms);
		if (session->manual_standby.prepared &&
		    !session->launcher_quick_settings_view)
			consider(&earliest,
				 time + FPLINUX_SESSION_PROCESS_TICK_MS);
	}
	if (earliest) {
		uint64_t delay = earliest > time ? earliest - time : 1;

		timer.it_value.tv_sec = delay / 1000;
		timer.it_value.tv_nsec = (long)(delay % 1000) * 1000000;
	}
	timerfd_settime(session->timer_fd, 0, &timer, NULL);
}

static void enter_manual_standby(struct fplinux_session *session)
{
	struct manual_standby *standby = &session->manual_standby;
	enum fplinux_ui_autosleep_mode mode = session->settings.autosleep;
	char count[FPLINUX_SESSION_WAKEUP_BYTES];
	unsigned long key_wakeups;
	uint64_t now = fplinux_session_now_ms(session);
	const char *reason;
	int error, length = 0;

	if (!standby->serial)
		return;
	if (now >= standby->deadline_ms) {
		cancel_manual_standby(session, FPLINUX_UI_STANDBY_FAILED);
		return;
	}
	if (!standby->prepared || session->launcher_quick_settings_view)
		return;
	if (standby->wakeup.pid > 0) {
		length = fplinux_session_wakeup_take(&standby->wakeup, count);
		if (!length)
			return;
	}
	if (standby->power_key_count_known &&
	    power_key_wakeups(session, &key_wakeups) &&
	    key_wakeups != standby->power_key_wakeups) {
		cancel_manual_standby(session, NULL);
		return;
	}
	reason = standby_blocker(session);
	if (length < 0 || reason || !show_backlight(session, 0)) {
		cancel_manual_standby(
			session, reason ? reason : FPLINUX_UI_STANDBY_FAILED);
		return;
	}
	fplinux_session_power_lock_for_standby(&session->power);
	send_active(session);
	if (!(session->autosleep_modes & (1U << mode)))
		mode = FPLINUX_UI_AUTOSLEEP_DEEP;
	error = enter_system_standby(session, mode, length ? count : NULL,
				     (size_t)length, &reason);
	if (error == ECANCELED) {
		cancel_manual_standby(session, NULL);
	} else if (error) {
		fprintf(stderr, "fplinux-session: standby: %s\n",
			strerror(error));
		cancel_manual_standby(
			session, reason ? reason : FPLINUX_UI_STANDBY_FAILED);
	} else {
		session->standby_resume_manual =
			!standby->power_key_count_known;
		session->standby_wake_frame = true;
		session->standby_power_key_wakeups = standby->power_key_wakeups;
		session->standby_resume_ms = fplinux_session_now_ms(session) +
					     FPLINUX_SESSION_STANDBY_RESUME_MS;
		finish_manual_standby(session, NULL);
	}
	advance(session);
}

static bool enter_automatic_standby(struct fplinux_session *session)
{
	struct fplinux_session_wakeup *wakeup = &session->autosleep_wakeup;
	enum fplinux_ui_autosleep_mode mode = session->settings.autosleep;
	uint64_t now = fplinux_session_now_ms(session);
	char count[FPLINUX_SESSION_WAKEUP_BYTES];
	unsigned long key_wakeups;
	int length, error;

	if (!autosleep_ready(session)) {
		fplinux_session_wakeup_cancel(wakeup);
		if (session->power.display != FPLINUX_UI_SESSION_DISPLAY_OFF)
			session->autosleep_retry_ms = 0;
		return false;
	}
	if (wakeup->pid <= 0) {
		if (now < autosleep_due_ms(session))
			return false;
		if (autosleep_usb_offline(session) &&
		    !fplinux_session_wakeup_start(
			    wakeup, session->options.wakeup_count_path) &&
		    add_fd(session, wakeup->reply)) {
			session->autosleep_deadline_ms =
				now + FPLINUX_SESSION_WAKEUP_COUNT_MS;
			return true;
		}
		fplinux_session_wakeup_cancel(wakeup);
		session->autosleep_retry_ms =
			now + FPLINUX_SESSION_AUTOSLEEP_RETRY_MS;
		return true;
	}
	length = now < session->autosleep_deadline_ms ?
			 fplinux_session_wakeup_take(wakeup, count) :
			 -ETIMEDOUT;
	if (!length && now < session->autosleep_deadline_ms)
		return false;
	fplinux_session_wakeup_cancel(wakeup);
	session->autosleep_retry_ms = now + FPLINUX_SESSION_AUTOSLEEP_RETRY_MS;
	if (length > 0 && autosleep_usb_offline(session) &&
	    power_key_wakeups(session, &key_wakeups)) {
		fprintf(stderr, "fplinux-session: automatic %s requested\n",
			mode == FPLINUX_UI_AUTOSLEEP_NORMAL ? "s2idle" :
							      "standby");
		error = enter_system_standby(session, mode, count,
					     (size_t)length, NULL);
		if (error && error != ECANCELED)
			fprintf(stderr,
				"fplinux-session: automatic standby: %s\n",
				strerror(error));
		else if (!error) {
			session->standby_resume_manual = false;
			session->standby_power_key_wakeups = key_wakeups;
			session->standby_resume_ms =
				fplinux_session_now_ms(session) +
				FPLINUX_SESSION_STANDBY_RESUME_MS;
		}
		session->autosleep_retry_ms =
			fplinux_session_now_ms(session) +
			FPLINUX_SESSION_AUTOSLEEP_RETRY_MS;
	}
	return true;
}

void fplinux_session_dispatch(struct fplinux_session *session)
{
	struct epoll_event events[FPLINUX_SESSION_PEERS + 4];
	struct fplinux_ui_session_message message;
	uint64_t ticks;
	unsigned int i;

	int event_count = epoll_wait(session->epoll_fd, events,
				     sizeof(events) / sizeof(events[0]), 0);

	for (int event = 0; event < event_count; ++event) {
		if (session->wireless &&
		    events[event].data.fd ==
			    fplinux_session_wireless_fd(session->wireless))
			dispatch_wireless(session);
		if (session->bluetooth_power &&
		    events[event].data.fd == fplinux_session_bluetooth_power_fd(
						     session->bluetooth_power))
			fplinux_session_bluetooth_power_dispatch(
				session->bluetooth_power);
		if (session->bluetooth &&
		    events[event].data.fd ==
			    fplinux_session_bluetooth_fd(session->bluetooth)) {
			struct fplinux_session_bluetooth_event incoming;
			bool received = false;

			while (fplinux_session_bluetooth_receive(
				session->bluetooth, &incoming)) {
				bluetooth_event(session, &incoming);
				received = true;
			}
			if (received) {
				send_active(session);
				changed(session);
			}
		}
	}
	read(session->timer_fd, &ticks, sizeof(ticks));
	if (read(session->alarm_fd, &ticks, sizeof(ticks)) < 0 &&
	    errno == ECANCELED)
		/* The next advance reticks wall alarms and rearms the same UTC. */
		session->alarm_due_utc = -1;
	accept_peers(session);
	for (i = 0; i < FPLINUX_SESSION_PEERS; ++i) {
		struct peer *peer = &session->peers[i];
		unsigned int count;

		if (peer->fd < 0)
			continue;
		for (count = 0; count < 32; ++count) {
			int result =
				fplinux_ui_session_receive(peer->fd, &message);

			if (!result)
				break;
			bool accepted =
				result > 0 &&
				receive_message(session, peer, &message);

			if (result > 0 &&
			    message.type == FPLINUX_UI_SESSION_WIFI_REQUEST)
				explicit_bzero(
					message.wifi_request.key,
					sizeof(message.wifi_request.key));
			if (result > 0 &&
			    message.type == FPLINUX_UI_SESSION_SSH_REQUEST)
				explicit_bzero(
					message.ssh_request.value,
					sizeof(message.ssh_request.value));
			/* receive() owns ancillary fds until this borrowed callback ends. */
			if (result > 0 && message.has_frame)
				close(message.frame_fd);
			if (!accepted) {
				disconnect_peer(session, peer);
				break;
			}
		}
	}
	dispatch_storage(session);
	advance(session);
	enter_manual_standby(session);
	if (enter_automatic_standby(session))
		advance(session);
}

static void load_settings(struct fplinux_session *session)
{
	const char *path = session->options.settings_path;

	fplinux_session_settings_defaults(&session->settings,
					  session->options.languages_dir);
	if (path &&
	    !fplinux_session_settings_load(
		    &session->settings, session->options.languages_dir, path))
		fprintf(stderr, "fplinux-session: cannot read %s: %s\n", path,
			strerror(errno));
	else if (path && access(path, F_OK) == 0)
		session->settings_storage.state = FPLINUX_STORAGE_DURABLE;
	/* The user's saved level replaces the service's boot default. */
	session->brightness_pending_set = session->settings.has_brightness;
	session->user_level = session->settings.brightness;
}

enum session_feature {
	SESSION_FEATURE_AUDIO = 1U << 0,
	SESSION_FEATURE_BLUETOOTH = 1U << 1,
	SESSION_FEATURE_FM = 1U << 2,
	SESSION_FEATURE_WIFI = 1U << 3,
	SESSION_FEATURE_ALL = SESSION_FEATURE_AUDIO |
		SESSION_FEATURE_BLUETOOTH | SESSION_FEATURE_FM |
		SESSION_FEATURE_WIFI,
};

static bool read_handoff_u32(const char *path, uint32_t *result)
{
	unsigned char value[5];
	FILE *file;
	size_t length;

	if (!path)
		return false;
	file = fopen(path, "rb");
	if (!file)
		return false;
	length = fread(value, 1, sizeof(value), file);
	fclose(file);
	if (length != 4)
		return false;
	*result = (uint32_t)value[0] << 24 | (uint32_t)value[1] << 16 |
		  (uint32_t)value[2] << 8 | value[3];
	return true;
}

struct fplinux_session *
fplinux_session_create(const struct fplinux_session_options *options)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	const struct fplinux_ui_profile_spec *smallest =
		fplinux_ui_profile_spec(0);
	const struct fplinux_ui_profile_spec *profile;
	struct fplinux_session *session;
	unsigned int i, sleep_modes;
	uint32_t features = 0, purpose = 0;
	int error;

	if (!options || options->width <= 0 || options->height <= 0 ||
	    strlen(options->socket_path) >= sizeof(address.sun_path)) {
		errno = EINVAL;
		return NULL;
	}
	/* An integrated application needs at least one row between the bars. */
	profile = fplinux_ui_profile_spec(
		fplinux_ui_profile_for_screen(options->width, options->height));
	if (options->height <=
	    profile->status_height + profile->softkey_height) {
		errno = EINVAL;
		return NULL;
	}
	if (options->width < smallest->width ||
	    options->height < smallest->height)
		fprintf(stderr,
			"fplinux-session: output %dx%d is below the smallest profile %dx%d\n",
			options->width, options->height, smallest->width,
			smallest->height);
	session = calloc(1, sizeof(*session));
	if (!session)
		return NULL;
	session->options = *options;
	session->modem.signal = -1;
	if (!read_handoff_u32(options->features_path, &features) ||
	    !read_handoff_u32(options->boot_purpose_path, &purpose) ||
	    purpose != 0 || (features & ~SESSION_FEATURE_ALL))
		features = 0;
	session->audio_available = (features & SESSION_FEATURE_AUDIO) != 0;
	session->output_width = options->width;
	session->output_height = options->height;
	session->profile = profile;
	/* The profile's catalogue presentation, until the user picks one. */
	session->launcher_list = profile->catalogue_list;
	session->epoll_fd = -1;
	session->listener_fd = -1;
	session->timer_fd = -1;
	session->alarm_fd = -1;
	session->storage_origin_fd = -1;
	session->clock_signal_fd = -1;
	session->audio_status_fd = -1;
	fplinux_session_vibrator_init(&session->vibrator);
	fplinux_session_audio_init(&session->audio, NULL, -1);
	fplinux_session_vibration_init(&session->vibration,
				       fplinux_session_now_ms(session));
	session->brightness.fd = -1;
	session->brightness_shown = -1;
	session->led_state = -1;
	session->launcher_home_view = true;
	initialize_process(&session->launcher);
	initialize_process(&session->idle_app);
	session->app = &session->idle_app;
	for (i = 0; i < FPLINUX_UI_SESSION_TASK_MAX; ++i)
		initialize_process(&session->tasks[i]);
	for (i = 0; i < FPLINUX_SESSION_PEERS; ++i)
		session->peers[i].fd = -1;
	load_settings(session);
	/* A reset RTC must not prevent the graphical session from starting. */
	session->clock.model.snooze_minutes = 5;
	fplinux_session_power_init(&session->power,
				   session->settings.screen_off_seconds,
				   session->settings.auto_lock_seconds,
				   fplinux_session_now_ms(session));
	session->lit_display = session->power.display;
	session->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
	session->listener_fd = socket(
		AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	session->timer_fd =
		timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	sleep_modes = system_sleep_modes(options->standby_path);
	session->standby_available = sleep_modes &
				     (1U << FPLINUX_UI_AUTOSLEEP_DEEP);
	if (sleep_modes && options->rtc_wakeup_enabled) {
		session->alarm_fd = timerfd_create(CLOCK_REALTIME_ALARM,
						   TFD_CLOEXEC | TFD_NONBLOCK);
		session->alarm_wakes_system = session->alarm_fd >= 0;
	}
	if (options->autosleep_supply && options->wakeup_count_path &&
	    options->power_key_wakeups_path && options->rtc_wakeup_enabled)
		session->autosleep_modes = sleep_modes;
	if (!session->settings.has_autosleep &&
	    (session->autosleep_modes & (1U << FPLINUX_UI_AUTOSLEEP_NORMAL)))
		session->settings.autosleep = FPLINUX_UI_AUTOSLEEP_NORMAL;
	if (!session->alarm_wakes_system)
		session->alarm_fd = timerfd_create(CLOCK_REALTIME,
						   TFD_CLOEXEC | TFD_NONBLOCK);
	if (session->epoll_fd < 0 || session->listener_fd < 0 ||
	    session->timer_fd < 0 || session->alarm_fd < 0)
		goto fail;
	strcpy(address.sun_path, options->socket_path);
	if (bind(session->listener_fd, (struct sockaddr *)&address,
		 sizeof(address)) < 0)
		goto fail;
	session->owns_socket = true;
	if (chmod(options->socket_path, 0600) < 0 ||
	    (geteuid() == 0 && chown(options->socket_path, options->app_uid,
				     options->app_gid) < 0) ||
	    listen(session->listener_fd, FPLINUX_SESSION_PEERS) < 0 ||
	    !add_fd(session, session->listener_fd) ||
	    !add_fd(session, session->timer_fd) ||
	    !add_fd(session, session->alarm_fd))
		goto fail;
	open_keypad_light(session);
	session->has_audio = session->audio_available &&
			     options->audio_socket && options->audio_service &&
			     options->audio_device &&
			     access(options->audio_service, X_OK) == 0 &&
			     access(options->audio_device, F_OK) == 0;
	fplinux_session_audio_init(&session->audio,
				   session->has_audio ? options->audio_socket :
							NULL,
				   session->epoll_fd);
	fplinux_session_volume_load(session);
	enum fplinux_audio_route route = FPLINUX_AUDIO_ROUTE_AUTO;

	fplinux_audio_route_parse(session->settings.audio_output, &route);
	fplinux_session_audio_set_output(&session->audio, route,
					 fplinux_session_now_ms(session));
	session->bluealsa_installed = session->has_audio &&
				      (features & SESSION_FEATURE_BLUETOOTH) &&
				      access("/usr/bin/bluealsad", X_OK) == 0;
	session->wireless = fplinux_session_wireless_create(
		(features & SESSION_FEATURE_WIFI) != 0);
	if (session->wireless &&
	    !add_fd(session, fplinux_session_wireless_fd(session->wireless))) {
		fplinux_session_wireless_destroy(session->wireless);
		session->wireless = NULL;
	}
	if ((features & SESSION_FEATURE_WIFI) && session->settings.wifi_enabled)
		session->wifi_restore_attempts =
			FPLINUX_SESSION_WIFI_RESTORE_ATTEMPTS;
	if (features & SESSION_FEATURE_BLUETOOTH)
		session->bluetooth_power =
			fplinux_session_bluetooth_power_create();
	if (session->bluetooth_power &&
	    !add_fd(session, fplinux_session_bluetooth_power_fd(
				     session->bluetooth_power))) {
		fplinux_session_bluetooth_power_destroy(
			session->bluetooth_power);
		session->bluetooth_power = NULL;
	}
	if (session->bluetooth_power && session->settings.bluetooth_enabled)
		fplinux_session_bluetooth_power_request(
			session->bluetooth_power, true,
			fplinux_session_now_ms(session));
	session->bluetooth_power_status =
		fplinux_session_bluetooth_power_state(session->bluetooth_power);
	if (features & SESSION_FEATURE_BLUETOOTH)
		session->bluetooth = fplinux_session_bluetooth_create(options);
	if (session->bluetooth &&
	    !add_fd(session,
		    fplinux_session_bluetooth_fd(session->bluetooth))) {
		fplinux_session_bluetooth_destroy(session->bluetooth);
		session->bluetooth = NULL;
	}
	fplinux_session_bluetooth_configure(
		session->bluetooth, bluetooth_powered(session),
		!session->settings.bluetooth_receive_disabled);
	if (options->vibrate)
		session->has_vibrator = true;
	else if (options->input_dir) {
		session->has_vibrator = fplinux_session_vibrator_open(
			&session->vibrator, options->input_dir,
			FPLINUX_SESSION_VIBRATION_PULSE_MS, UINT16_MAX);
		if (!session->has_vibrator)
			fprintf(stderr,
				"fplinux-session: vibration unavailable: %s\n",
				strerror(errno));
	}
	advance(session);
	return session;
fail:
	error = errno;
	fplinux_session_destroy(session);
	errno = error;
	return NULL;
}

void fplinux_session_destroy(struct fplinux_session *session)
{
	uint64_t started;
	unsigned int i;

	if (!session)
		return;
	session->destroying = true;
	fplinux_session_wakeup_cancel(&session->autosleep_wakeup);
	fplinux_session_wakeup_cancel(&session->manual_standby.wakeup);
	fplinux_session_vibration_stop(&session->vibration);
	show_vibration(session, false);
	clear_held_scene(session);
	/* All clients get the same save window, independent of the session clock. */
	started = system_ms();
	stop_clock_signal(session, started);
	for (i = 0; i <= FPLINUX_UI_SESSION_TASK_MAX; ++i)
		request_close(session, process_at(session, i));
	for (;;) {
		struct timespec pause = { .tv_nsec = 10000000 };
		uint64_t elapsed_ms = system_ms() - started;
		bool waiting = false;

		if (session->clock_signal_pid) {
			pid_t reaped = waitpid(session->clock_signal_pid, NULL,
					       WNOHANG);

			if (reaped == session->clock_signal_pid ||
			    (reaped < 0 && errno == ECHILD)) {
				session->clock_signal_pid = 0;
			} else if (elapsed_ms >=
				   FPLINUX_SESSION_CLOSE_KILL_MS) {
				kill(session->clock_signal_pid, SIGKILL);
				while (waitpid(session->clock_signal_pid, NULL,
					       0) < 0 &&
				       errno == EINTR)
					;
				session->clock_signal_pid = 0;
			} else {
				waiting = true;
			}
		}

		for (i = 0; i <= FPLINUX_UI_SESSION_TASK_MAX; ++i) {
			struct process *process = process_at(session, i);
			pid_t pid = process->policy.pid;
			pid_t reaped;

			if (!pid)
				continue;
			reaped = waitpid(pid, NULL, WNOHANG);
			if (reaped == pid || (reaped < 0 && errno == ECHILD)) {
				kill(-pid, SIGKILL);
				process->policy.pid = 0;
				continue;
			}
			if (elapsed_ms >= FPLINUX_SESSION_CLOSE_KILL_MS) {
				kill(-pid, SIGKILL);
				while (waitpid(pid, NULL, 0) < 0 &&
				       errno == EINTR)
					;
				process->policy.pid = 0;
			} else {
				waiting = true;
				if (elapsed_ms >= FPLINUX_SESSION_CLOSE_TERM_MS)
					kill(-pid, SIGTERM);
			}
		}
		if (!waiting)
			break;
		nanosleep(&pause, NULL);
	}
	for (i = 0; i <= FPLINUX_UI_SESSION_TASK_MAX; ++i) {
		struct process *process = process_at(session, i);

		remove_fd(session, process->pid_fd);
	}
	for (i = 0; i < FPLINUX_SESSION_PEERS; ++i)
		remove_fd(session, session->peers[i].fd);
	remove_fd(session, session->alarm_fd);
	remove_fd(session, session->timer_fd);
	remove_fd(session, session->listener_fd);
	remove_fd(session, session->clock_signal_fd);
	remove_fd(session, session->audio_status_fd);
	fplinux_session_bluealsa_destroy(session->bluealsa);
	if (session->bluetooth_power) {
		epoll_ctl(session->epoll_fd, EPOLL_CTL_DEL,
			  fplinux_session_bluetooth_power_fd(
				  session->bluetooth_power),
			  NULL);
		fplinux_session_bluetooth_power_destroy(
			session->bluetooth_power);
	}
	fplinux_session_bluetooth_destroy(session->bluetooth);
	if (session->wireless) {
		epoll_ctl(session->epoll_fd, EPOLL_CTL_DEL,
			  fplinux_session_wireless_fd(session->wireless), NULL);
		fplinux_session_wireless_destroy(session->wireless);
	}
	fplinux_session_volume_end_previews(session);
	fplinux_session_audio_close(&session->audio);
	if (session->storage) {
		epoll_ctl(session->epoll_fd, EPOLL_CTL_DEL,
			  fplinux_session_storage_fd(session->storage), NULL);
		fplinux_session_storage_destroy(session->storage);
	}
	fplinux_session_clock_cleanup(&session->clock);
	if (!fplinux_session_vibrator_close(&session->vibrator))
		fprintf(stderr, "fplinux-session: cannot close vibrator: %s\n",
			strerror(errno));
	if (session->epoll_fd >= 0)
		close(session->epoll_fd);
	if (session->owns_socket)
		unlink(session->options.socket_path);
	/* The service keeps the last SET level; a preview must not stay. */
	end_brightness_preview(session);
	/* Closing the client ends any lease; the service restores the level. */
	fplinux_brightness_close(&session->brightness);
	fplinux_keypad_light_close(&session->keypad_light);
	free(session);
}

int fplinux_session_get_fd(struct fplinux_session *session)
{
	return session->epoll_fd;
}

const struct fplinux_session_process *
fplinux_session_find_process(struct fplinux_session *session, pid_t pid)
{
	struct process *process = process_for_pid(session, pid);

	return process ? &process->policy : NULL;
}

pid_t fplinux_session_focused_pid(struct fplinux_session *session)
{
	if (launcher_on_top(session))
		return is_running(&session->launcher) ?
			       session->launcher.policy.pid :
			       0;
	if (launch_in_progress(session))
		return 0;
	if (app_in_foreground(session))
		return session->app->policy.pid;
	if (!session->launcher.policy.closing)
		return session->launcher.policy.pid;
	return 0;
}

bool fplinux_session_is_ready(struct fplinux_session *session)
{
	return session->ready;
}

bool fplinux_session_startup_cover_needed(const struct fplinux_session *session,
					  pid_t launcher)
{
	return !session->startup_presented && !session->startup_submission &&
	       (!launcher || launcher != startup_launcher(session));
}

void fplinux_session_startup_latched(struct fplinux_session *session,
				     uint64_t serial, pid_t launcher)
{
	if (!session->startup_presented)
		session->startup_submission =
			launcher && launcher == startup_launcher(session) ?
				serial :
				0;
}

bool fplinux_session_startup_presented(struct fplinux_session *session,
				       uint64_t serial)
{
	if (!serial || serial != session->startup_submission)
		return false;
	session->startup_submission = 0;
	session->startup_presented = true;
	session->launcher_failures = 0;
	return true;
}

void fplinux_session_get_launch(struct fplinux_session *session,
				struct fplinux_session_launch *state)
{
	*state = (struct fplinux_session_launch){
		.active = launch_in_progress(session),
		.shown = launch_is_shown(session),
		.generation = session->launch_generation,
		.app_id = session->launch_id,
		.title = session->launch_title,
	};
}

bool fplinux_session_is_locked(struct fplinux_session *session)
{
	return session->power.locked;
}

bool fplinux_session_launcher_on_top(struct fplinux_session *session)
{
	return session->power.locked || notice_raises_launcher(session) ||
	       clock_raises_launcher(session) ||
	       bluetooth_raises_launcher(session);
}

/*
 * Focus and key routing read the new state at once. Visibility messages
 * follow from the next dispatch, which the timer makes immediate, so the
 * shell's placement pass does not run back into the manager.
 */
void fplinux_session_set_launcher_shown(struct fplinux_session *session,
					bool shown)
{
	struct itimerspec soon = { .it_value.tv_nsec = 1000000 };

	if (session->launcher_shown == shown)
		return;
	session->launcher_shown = shown;
	timerfd_settime(session->timer_fd, 0, &soon, NULL);
}

void fplinux_session_surface_box(struct fplinux_session *session,
				 enum fplinux_ui_session_mode mode, int *x,
				 int *y, int *width, int *height)
{
	int bars = session->profile->status_height +
		   session->profile->softkey_height;

	*x = 0;
	*y = 0;
	*width = session->output_width;
	*height = session->output_height;
	if (mode != FPLINUX_UI_SESSION_INTEGRATED)
		return;
	*y = session->profile->status_height;
	/* Only a resize after start can leave less; the surface keeps a row. */
	*height = session->output_height > bars ?
			  session->output_height - bars :
			  1;
}

void fplinux_session_output_resized(struct fplinux_session *session, int width,
				    int height)
{
	if (width <= 0 || height <= 0 ||
	    (width == session->output_width &&
	     height == session->output_height))
		return;
	cancel_manual_standby(session, FPLINUX_UI_STANDBY_FAILED);
	fprintf(stderr, "fplinux-session: output resized to %dx%d\n", width,
		height);
	session->output_width = width;
	session->output_height = height;
	clear_held_scene(session);
	session->profile = fplinux_ui_profile_spec(
		fplinux_ui_profile_for_screen(width, height));
	if (!session->startup_presented) {
		session->startup_commit_serial = 0;
		session->startup_ack_serial = 0;
		session->startup_submission = 0;
		/* CONFIG sets the display metrics for the lifetime of the UI. */
		request_close(session, &session->launcher);
	}
	send_active(session);
}

enum fplinux_ui_session_theme
fplinux_session_theme(struct fplinux_session *session)
{
	return session->settings.theme;
}

void fplinux_session_frame(struct fplinux_session *session, pid_t pid)
{
	struct process *process = process_for_pid(session, pid);

	if (process && !process->policy.framed) {
		process->policy.framed = true;
		advance(session);
	}
}

/*
 * An application that asked for another mode is placed in the box whose size
 * its buffer has, so that the placement matches the buffer on the screen
 * whatever the order of its configures and commits. A buffer of neither size
 * keeps the placement, and so does a closing application. Returns whether the
 * placement changed.
 */
static bool place_app(struct fplinux_session *session, int width, int height)
{
	static const enum fplinux_ui_session_mode modes[] = {
		FPLINUX_UI_SESSION_FULLSCREEN,
		FPLINUX_UI_SESSION_INTEGRATED,
	};
	struct process *app = session->app;
	unsigned int i;

	if (!app->placed_by_buffer || app->policy.closing)
		return false;
	for (i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
		int x, y, box_width, box_height;

		fplinux_session_surface_box(session, modes[i], &x, &y,
					    &box_width, &box_height);
		if (width != box_width || height != box_height)
			continue;
		if (app->policy.mode == modes[i])
			return false;
		app->policy.mode = modes[i];
		changed(session);
		return true;
	}
	return false;
}

void fplinux_session_surface_committed(struct fplinux_session *session,
				       pid_t pid, int width, int height)
{
	struct process *process = process_for_pid(session, pid);

	/* A late buffer cannot reappear or finish a replacement launch. */
	if (!process || process->policy.closing || process->leaving)
		return;
	if (process == &session->launcher && !session->startup_presented)
		session->startup_commit_serial =
			width == session->output_width &&
					height == session->output_height ?
				session->last_active.serial :
				0;
	bool placed = process == session->app &&
		      place_app(session, width, height);
	bool busy_finished = process == session->app && process->policy.ready &&
			     session->app_busy_finishing;

	if (process->wake_due)
		process->wake_committed = true;
	if (busy_finished) {
		session->app_busy_finishing = false;
		if (!session->app_busy && !session->launch_starting)
			finish_launch(session);
	}
	if (process == session->app && !process->drawn) {
		process->drawn = true;
		process->handoff_ms = fplinux_session_now_ms(session);
		finish_activation(session);
		/* The launcher may draw its bars now. */
		send_active(session);
	} else if (busy_finished) {
		send_active(session);
	} else if (!placed) {
		return;
	}
	/* A swap may be due, or a new placement closes the launcher. */
	advance(session);
}

void fplinux_session_surface_removed(struct fplinux_session *session, pid_t pid)
{
	if (pid == session->manual_standby.launcher_pid)
		cancel_manual_standby(session, FPLINUX_UI_STANDBY_FAILED);
}

/* The launcher supplies the whole view, or the bars of an integrated app. */
static void wake_clients(struct fplinux_session *session,
			 struct process **launcher, struct process **app)
{
	bool show_app = session->app->policy.shown &&
			is_running(session->app) &&
			!fplinux_session_launcher_on_top(session);

	*app = show_app ? session->app : NULL;
	*launcher = !show_app || session->app->policy.mode !=
					    FPLINUX_UI_SESSION_FULLSCREEN ?
			    &session->launcher :
			    NULL;
}

static bool wake_client_ready(const struct fplinux_session *session,
			      const struct process *process, const pid_t *pids,
			      size_t count)
{
	if (!process)
		return true;
	if (!is_running(process) || process->control_fd < 0 ||
	    !process->policy.ready || !process->visible ||
	    (process->wake_due && !process->wake_committed))
		return false;
	/* ACTIVE_ACK follows the commit containing the current launcher view. */
	if (process == &session->launcher &&
	    (!session->last_active_sent ||
	     session->launcher_ack_serial != session->last_active.serial))
		return false;
	for (size_t i = 0; i < count; ++i)
		if (pids[i] == process->policy.pid)
			return true;
	return false;
}

void fplinux_session_output_latched(struct fplinux_session *session,
				    uint64_t serial, const pid_t *pids,
				    size_t count)
{
	struct process *launcher, *app;

	if (!session->light_pending)
		return;
	wake_clients(session, &launcher, &app);
	session->wake_submission = (struct wake_submission){
		.serial = serial,
		.launcher_pid = launcher ? launcher->policy.pid : 0,
		.app_pid = app ? app->policy.pid : 0,
		.active_serial = launcher ? session->last_active.serial : 0,
		.ready = wake_client_ready(session, launcher, pids, count) &&
			 wake_client_ready(session, app, pids, count),
	};
}

void fplinux_session_output_presented(struct fplinux_session *session,
				      uint64_t serial)
{
	const struct wake_submission *submission = &session->wake_submission;
	struct process *launcher, *app;

	if (!session->light_pending || !serial ||
	    serial != submission->serial || !submission->ready)
		return;
	wake_clients(session, &launcher, &app);
	if (submission->launcher_pid != (launcher ? launcher->policy.pid : 0) ||
	    submission->app_pid != (app ? app->policy.pid : 0) ||
	    submission->active_serial !=
		    (launcher ? session->last_active.serial : 0))
		return;
	session->light_pending = false;
	session->standby_wake_frame = false;
	session->wake_submission = (struct wake_submission){ 0 };
	advance(session);
}

void fplinux_session_output_reset(struct fplinux_session *session)
{
	cancel_manual_standby(session, FPLINUX_UI_STANDBY_FAILED);
	session->wake_submission = (struct wake_submission){ 0 };
	session->startup_submission = 0;
}

bool fplinux_session_wake_pending(const struct fplinux_session *session)
{
	return session->light_pending;
}

static int clock_key_slot(unsigned int code)
{
	switch (code) {
	case FPLINUX_KEY_SOFT_LEFT:
		return 0;
	case FPLINUX_KEY_SOFT_RIGHT:
		return 1;
	case KEY_UP:
		return 2;
	case KEY_DOWN:
		return 3;
	case KEY_LEFT:
		return 4;
	case KEY_RIGHT:
		return 5;
	default:
		return -1;
	}
}

/* A press/release belongs to one shown ring, including across queue promotion. */
static bool clock_key(struct fplinux_session *session, unsigned int code,
		      bool pressed, bool *deliver)
{
	int slot = clock_key_slot(code);
	uint64_t event_id = session->clock.model.active.id;
	bool eligible = fplinux_session_clock_keys_eligible(session);

	*deliver = false;
	if (code < KEY_CNT && session->clock_blocked_keys[code]) {
		if (!pressed)
			session->clock_blocked_keys[code] = false;
		return true;
	}
	if (eligible && (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN)) {
		*deliver = true;
		return true;
	}
	if (slot >= 0) {
		uint64_t *owner = &session->clock_key_events[slot];

		if (!pressed && *owner) {
			*deliver = eligible && *owner == event_id;
			*owner = 0;
			return true;
		}
		if (eligible) {
			if (pressed && !*owner)
				*owner = event_id;
			/* A release from the application never becomes a ring action. */
			*deliver = pressed && *owner == event_id;
			return true;
		}
	}
	if (pressed && clock_due(session) && session->power.locked) {
		if (session->power.display == FPLINUX_UI_SESSION_DISPLAY_OFF) {
			fplinux_session_power_activity(
				&session->power, true,
				fplinux_session_now_ms(session));
			session->clock_display_suppressed = false;
		}
		if (code < KEY_CNT)
			session->clock_blocked_keys[code] = true;
		return true;
	}
	return false;
}

bool fplinux_session_key(struct fplinux_session *session, unsigned int code,
			 bool pressed, uint64_t time_ms)
{
	uint64_t time = fplinux_session_now_ms(session);
	bool deliver = false;

	if (code == FPLINUX_KEY_OK && session->standby_ok_held) {
		if (pressed)
			return false;
		session->standby_ok_held = false;
		fplinux_session_power_key(&session->power, code, false, time);
		advance(session);
		return false;
	}

	if (pressed &&
	    (code == FPLINUX_KEY_POWER ?
		     !session->power.red_pressed :
		     !fplinux_session_power_key_is_down(&session->power, code)))
		cancel_manual_standby(session, NULL);

	if (code == FPLINUX_KEY_POWER) {
		bool resume_press = pressed && session->standby_resume_ms &&
				    time < session->standby_resume_ms &&
				    standby_resume_red(session);
		bool home_view = !launch_in_progress(session) &&
				 !app_in_foreground(session) &&
				 session->launcher_home_view &&
				 !session->launcher_tasks_view &&
				 !session->launcher_quick_settings_view &&
				 !clock_due(session);

		if (fplinux_session_power_red_key(&session->power, pressed,
						  time_ms, home_view, time) ==
			    FPLINUX_SESSION_RED_HOME &&
		    !clock_due(session)) {
			if (launch_in_progress(session))
				fplinux_session_cancel_launch(session);
			else
				fplinux_session_home(session);
		}
		if (resume_press)
			session->power.red_waking = true;
		if (clock_due(session) && !pressed)
			session->clock_display_suppressed =
				session->power.display ==
				FPLINUX_UI_SESSION_DISPLAY_OFF;
	} else {
		bool clock_handled =
			clock_key(session, code, pressed, &deliver);

		if (!clock_handled && session->standby_wake_frame &&
		    session->light_pending)
			fplinux_session_power_consume_key(&session->power, code,
							  pressed);
		else if (!clock_handled)
			deliver = fplinux_session_power_key(
				&session->power, code, pressed, time);
		else if (!pressed)
			fplinux_session_power_key(&session->power, code, false,
						  time);
		deliver = fplinux_session_volume_key(session, code, pressed,
						     deliver);

		if (code == FPLINUX_KEY_SOFT_RIGHT &&
		    session->launch_right_held) {
			if (!pressed)
				session->launch_right_held = false;
			deliver = false;
		} else if (deliver && pressed &&
			   code == FPLINUX_KEY_SOFT_RIGHT &&
			   launch_in_progress(session) &&
			   !launcher_on_top(session)) {
			session->launch_right_held = true;
			if (!cancel_self_document(session))
				fplinux_session_cancel_launch(session);
			deliver = false;
		}
	}
	advance(session);
	return deliver;
}

void fplinux_session_cancel_input(struct fplinux_session *session)
{
	cancel_manual_standby(session, NULL);
	session->standby_ok_held = false;
	fplinux_session_power_cancel_input(&session->power);
	fplinux_session_volume_cancel_input(session);
	memset(session->clock_key_events, 0, sizeof(session->clock_key_events));
	memset(session->clock_blocked_keys, 0,
	       sizeof(session->clock_blocked_keys));
	session->launch_right_held = false;
	advance(session);
}
