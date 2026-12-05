/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef FPLINUX_UI_SESSION_SETTINGS_WIRE_H
#define FPLINUX_UI_SESSION_SETTINGS_WIRE_H

#include "fplinux-ui-session.h"

struct CborEncoder;
struct CborValue;

/* The caller supplies the message type. The codec consumes one payload. */
bool fplinux_ui_session_settings_encode(
	struct CborEncoder *parent,
	const struct fplinux_ui_session_message *message);
bool fplinux_ui_session_settings_decode(
	struct CborValue *item, struct fplinux_ui_session_message *message);

#endif
