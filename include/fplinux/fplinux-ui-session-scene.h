/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_UI_SESSION_SCENE_H
#define FPLINUX_UI_SESSION_SCENE_H

#include "fplinux-ui-session.h"

struct CborEncoder;
struct CborValue;
struct fplinux_ui;

/* One coherent update for the launcher. A zero serial denotes telemetry. */
struct fplinux_launcher_scene {
	uint32_t serial;
	uint32_t token;
	enum fplinux_ui_session_display display;
	enum fplinux_ui_session_theme theme;
	enum fplinux_ui_launcher_view launcher_view;
	enum fplinux_ui_launcher_catalogue launcher_catalogue;
	bool locked;
	bool enabled;
	bool tasks_view;
	char app_id[FPLINUX_UI_SESSION_ID_BYTES];
	char active_id[FPLINUX_UI_SESSION_ID_BYTES];
	char selected_id[FPLINUX_UI_SESSION_ID_BYTES];
	char title[FPLINUX_UI_SESSION_TEXT_BYTES];
	char left[FPLINUX_UI_SESSION_TEXT_BYTES];
	char centre[FPLINUX_UI_SESSION_TEXT_BYTES];
	char right[FPLINUX_UI_SESSION_TEXT_BYTES];
	char reason[FPLINUX_UI_SESSION_TEXT_BYTES];
	char notice[FPLINUX_UI_SESSION_NAME_BYTES];
	char locale[FPLINUX_UI_SESSION_LOCALE_BYTES];
	char input_locale[FPLINUX_UI_SESSION_LOCALE_BYTES];
	struct fplinux_ui_status_bar status_bar;
	struct fplinux_ui_session_clock_presentation clock_presentation;
	struct fplinux_ui_bluetooth_prompt bluetooth_prompt;
	struct clock_ring ring;
	struct fplinux_ui_session_modem modem;
};

bool fplinux_ui_session_scene_encode(
	struct CborEncoder *parent, const struct fplinux_launcher_scene *scene);
bool fplinux_ui_session_scene_decode(struct CborValue *item,
				     struct fplinux_launcher_scene *scene);
bool fplinux_ui_launcher_scene_applied(struct fplinux_ui *ui, uint32_t serial);

#endif
