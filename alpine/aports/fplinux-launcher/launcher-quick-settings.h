/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_LAUNCHER_QUICK_SETTINGS_H
#define FPLINUX_LAUNCHER_QUICK_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fplinux-ui-screen.h"
#include "fplinux-ui-session.h"

struct fplinux_ui;

enum fplinux_launcher_quick_setting {
	FPLINUX_LAUNCHER_QUICK_SETTING_BRIGHTNESS,
	FPLINUX_LAUNCHER_QUICK_SETTING_VOLUME,
	FPLINUX_LAUNCHER_QUICK_SETTING_WIFI,
	FPLINUX_LAUNCHER_QUICK_SETTING_BLUETOOTH,
	FPLINUX_LAUNCHER_QUICK_SETTING_STANDBY,
	FPLINUX_LAUNCHER_QUICK_SETTING_COUNT,
};

struct fplinux_launcher_quick_settings_listener {
	void (*view_changed)(void *context);
	void *context;
};

struct fplinux_launcher_quick_level {
	int value;
	bool known;
	bool unavailable;
};

struct fplinux_launcher_quick_settings {
	struct fplinux_ui *ui;
	struct fplinux_launcher_quick_settings_listener listener;
	struct fplinux_ui_screen *list;
	struct fplinux_ui_screen *alert;
	enum fplinux_launcher_quick_setting
		rows[FPLINUX_LAUNCHER_QUICK_SETTING_COUNT];
	size_t row_count;
	struct fplinux_launcher_quick_level levels[2];
	enum fplinux_launcher_quick_setting editing_row;
	int draft;
	int preview_sent;
	uint32_t setting_serial;
	uint32_t preview_serial;
	uint32_t save_serial;
	bool editing;
	bool preview_pending;
	bool save_requested;
	bool save_pending;
	struct fplinux_ui_wifi_status wifi_status;
	uint32_t wifi_serial;
	bool wifi_pending;
	bool wifi_turning_on;
	struct fplinux_ui_bluetooth_power_status bluetooth_power;
	uint32_t bluetooth_pending;
	bool bluetooth_turning_on;
	uint32_t standby_serial;
	bool blocked;
};

void fplinux_launcher_quick_settings_init(
	struct fplinux_launcher_quick_settings *quick, struct fplinux_ui *ui,
	const struct fplinux_launcher_quick_settings_listener *listener);
bool fplinux_launcher_quick_settings_is_open(
	const struct fplinux_launcher_quick_settings *quick);
void fplinux_launcher_quick_settings_open(
	struct fplinux_launcher_quick_settings *quick);
void fplinux_launcher_quick_settings_close(
	struct fplinux_launcher_quick_settings *quick);
void fplinux_launcher_quick_settings_clear_home_standby(
	struct fplinux_launcher_quick_settings *quick);
void fplinux_launcher_quick_settings_set_blocked(
	struct fplinux_launcher_quick_settings *quick, bool blocked);
bool fplinux_launcher_quick_settings_receive(
	struct fplinux_launcher_quick_settings *quick,
	const struct fplinux_ui_session_message *message, bool home_available);
void fplinux_launcher_quick_settings_levels_changed(
	struct fplinux_launcher_quick_settings *quick);

#endif
