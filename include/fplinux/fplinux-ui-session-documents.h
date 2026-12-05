/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef FPLINUX_UI_SESSION_DOCUMENTS_H
#define FPLINUX_UI_SESSION_DOCUMENTS_H

#include "fplinux-ui-session.h"

struct CborEncoder;
struct CborValue;

struct fplinux_ui_session_document_choices {
	uint32_t request_id;
	size_t count;
	struct fplinux_ui_session_document_choice
		choices[FPLINUX_UI_SESSION_DOCUMENT_CHOICE_MAX];
};

struct fplinux_ui_session_storage_request {
	uint32_t request_id;
	enum fplinux_volume_operation operation;
	uint32_t volume_id;
};

/* Decoders consume one payload item and publish outputs only on success. */
bool fplinux_ui_session_document_path_encode(struct CborEncoder *parent,
					     uint32_t serial, uint32_t origin,
					     const char *path);
bool fplinux_ui_session_document_path_decode(
	struct CborValue *item, uint32_t *serial, uint32_t *origin,
	char path[FPLINUX_UI_SESSION_PATH_BYTES]);
bool fplinux_ui_session_document_choices_encode(
	struct CborEncoder *parent,
	const struct fplinux_ui_session_document_choices *choices);
bool fplinux_ui_session_document_choices_decode(
	struct CborValue *item,
	struct fplinux_ui_session_document_choices *choices);
bool fplinux_ui_session_document_choice_encode(struct CborEncoder *parent,
					       uint32_t serial,
					       const char *app_id);
bool fplinux_ui_session_document_choice_decode(
	struct CborValue *item, uint32_t *serial,
	char app_id[FPLINUX_UI_SESSION_ID_BYTES]);
bool fplinux_ui_session_storage_request_encode(
	struct CborEncoder *parent,
	const struct fplinux_ui_session_storage_request *request);
bool fplinux_ui_session_storage_request_decode(
	struct CborValue *item,
	struct fplinux_ui_session_storage_request *request);
bool fplinux_ui_session_storage_result_encode(
	struct CborEncoder *parent, const struct fplinux_volume_result *result);
bool fplinux_ui_session_storage_result_decode(
	struct CborValue *item, struct fplinux_volume_result *result);

#endif
