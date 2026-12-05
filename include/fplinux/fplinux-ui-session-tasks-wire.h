/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef FPLINUX_UI_SESSION_TASKS_WIRE_H
#define FPLINUX_UI_SESSION_TASKS_WIRE_H

#include "fplinux-ui-session.h"

struct CborEncoder;
struct CborValue;

/* Decoders consume one payload item and publish fields only on success. */
bool fplinux_ui_session_tasks_encode(
	struct CborEncoder *parent,
	const struct fplinux_ui_session_message *message);
bool fplinux_ui_session_tasks_decode(
	struct CborValue *item, struct fplinux_ui_session_message *message);

/* The transport matches frame metadata to SCM_RIGHTS and owns the descriptor. */
bool fplinux_ui_session_launch_encode(
	struct CborEncoder *parent,
	const struct fplinux_ui_session_message *message);
bool fplinux_ui_session_launch_decode(
	struct CborValue *item, struct fplinux_ui_session_message *message);

#endif
