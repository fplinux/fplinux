/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef FPLINUX_UI_SESSION_WIFI_H
#define FPLINUX_UI_SESSION_WIFI_H

#include "fplinux-ui-session.h"

struct CborEncoder;
struct CborValue;

/* Decoders consume one payload item and publish outputs only on success. */
bool fplinux_ui_session_wifi_request_encode(
	struct CborEncoder *parent, uint32_t serial,
	const struct fplinux_ui_wifi_request *request);
bool fplinux_ui_session_wifi_request_decode(
	struct CborValue *item, uint32_t *serial,
	struct fplinux_ui_wifi_request *request);
bool fplinux_ui_session_wifi_state_encode(
	struct CborEncoder *parent, const struct fplinux_ui_wifi_state *state);
bool fplinux_ui_session_wifi_state_decode(struct CborValue *item,
					  struct fplinux_ui_wifi_state *state);
bool fplinux_ui_session_wifi_result_encode(struct CborEncoder *parent,
					   uint32_t serial,
					   enum fplinux_ui_wifi_result result);
bool fplinux_ui_session_wifi_result_decode(struct CborValue *item,
					   uint32_t *serial,
					   enum fplinux_ui_wifi_result *result);
bool fplinux_ui_session_wifi_status_encode(
	struct CborEncoder *parent,
	const struct fplinux_ui_wifi_status *status);
bool fplinux_ui_session_wifi_status_decode(
	struct CborValue *item, struct fplinux_ui_wifi_status *status);

#endif
