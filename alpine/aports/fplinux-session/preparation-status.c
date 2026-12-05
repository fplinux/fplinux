/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "preparation.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tinycbor/cbor.h>
#include <unistd.h>

#define PREPARATION_STATUS_BYTES 20

static const char *const stage_names[] = {
	[FPLINUX_PREPARATION_WAITING] = "waiting",
	[FPLINUX_PREPARATION_READING] = "reading",
	[FPLINUX_PREPARATION_EXTRACTING] = "extracting",
	[FPLINUX_PREPARATION_READY] = "ready",
	[FPLINUX_PREPARATION_ERROR] = "error",
	[FPLINUX_PREPARATION_CANCELLED] = "cancelled",
	[FPLINUX_PREPARATION_CARD_SENDING] = "card-sending",
	[FPLINUX_PREPARATION_CARD_WRITING] = "card-writing",
	[FPLINUX_PREPARATION_CARD_VERIFYING] = "card-verifying",
	[FPLINUX_PREPARATION_CARD_READY] = "card-ready",
	[FPLINUX_PREPARATION_IDENTIFYING] = "identifying",
	[FPLINUX_PREPARATION_CARD_CONSENT] = "card-consent",
	[FPLINUX_PREPARATION_CARD_SELECTING] = "card-selecting",
	[FPLINUX_PREPARATION_CARD_SYNCING] = "card-syncing",
	[FPLINUX_PREPARATION_CARD_PENDING] = "card-pending",
};

bool fplinux_preparation_parse_stage(const char *name,
				     enum fplinux_preparation_stage *stage)
{
	for (size_t index = 0;
	     index < sizeof(stage_names) / sizeof(stage_names[0]); ++index) {
		if (!strcmp(name, stage_names[index])) {
			*stage = (enum fplinux_preparation_stage)index;
			return true;
		}
	}
	return false;
}

bool fplinux_preparation_is_busy(const struct fplinux_preparation_status *status)
{
	enum fplinux_preparation_stage stage = status->stage;

	return stage == FPLINUX_PREPARATION_WAITING ||
	       stage == FPLINUX_PREPARATION_EXTRACTING ||
	       ((stage == FPLINUX_PREPARATION_CARD_SENDING ||
		 stage == FPLINUX_PREPARATION_CARD_WRITING ||
		 stage == FPLINUX_PREPARATION_CARD_VERIFYING) &&
		!status->total) ||
	       stage == FPLINUX_PREPARATION_IDENTIFYING ||
	       stage == FPLINUX_PREPARATION_CARD_CONSENT ||
	       stage == FPLINUX_PREPARATION_CARD_SELECTING ||
	       stage == FPLINUX_PREPARATION_CARD_SYNCING;
}

bool fplinux_preparation_has_counts(enum fplinux_preparation_stage stage)
{
	return stage == FPLINUX_PREPARATION_READING ||
	       stage == FPLINUX_PREPARATION_CARD_SENDING ||
	       stage == FPLINUX_PREPARATION_CARD_WRITING ||
	       stage == FPLINUX_PREPARATION_CARD_VERIFYING;
}

static bool read_count(CborValue *field, uint64_t *value)
{
	return cbor_value_is_unsigned_integer(field) &&
	       cbor_value_get_uint64(field, value) == CborNoError &&
	       cbor_value_advance_fixed(field) == CborNoError;
}

static bool parse_status(const uint8_t *packet, size_t size,
			 struct fplinux_preparation_status *status)
{
	struct fplinux_preparation_status parsed = { 0 };
	CborParser parser;
	CborValue root, fields;
	uint64_t stage;
	size_t count;

	if (cbor_parser_init(packet, size, 0, &parser, &root) != CborNoError ||
	    !cbor_value_is_array(&root) ||
	    cbor_value_get_array_length(&root, &count) != CborNoError ||
	    (count != 1 && count != 3) ||
	    cbor_value_enter_container(&root, &fields) != CborNoError ||
	    !read_count(&fields, &stage) ||
	    stage >= sizeof(stage_names) / sizeof(stage_names[0]))
		goto invalid;
	parsed.stage = (enum fplinux_preparation_stage)stage;
	if (count == 3) {
		if (!fplinux_preparation_has_counts(parsed.stage) ||
		    !read_count(&fields, &parsed.completed) ||
		    !read_count(&fields, &parsed.total) || !parsed.total ||
		    parsed.completed > parsed.total)
			goto invalid;
	} else if (parsed.stage == FPLINUX_PREPARATION_READING) {
		goto invalid;
	}
	if (!cbor_value_at_end(&fields) ||
	    cbor_value_leave_container(&root, &fields) != CborNoError ||
	    cbor_value_get_next_byte(&root) != packet + size)
		goto invalid;
	*status = parsed;
	return true;
invalid:
	errno = EINVAL;
	return false;
}

bool fplinux_preparation_read(const char *path,
			      struct fplinux_preparation_status *status)
{
	uint8_t text[PREPARATION_STATUS_BYTES + 1];
	size_t used = 0;
	ssize_t count;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	int saved_errno;
	bool valid = false;

	if (fd < 0) {
		if (errno != ENOENT)
			return false;
		*status = (struct fplinux_preparation_status){
			.stage = FPLINUX_PREPARATION_WAITING,
		};
		return true;
	}
	while (used < sizeof(text)) {
		count = read(fd, text + used, sizeof(text) - used);
		if (count < 0) {
			if (errno == EINTR)
				continue;
			goto done;
		}
		if (!count) {
			valid = parse_status(text, used, status);
			goto done;
		}
		used += (size_t)count;
	}
	errno = EFBIG;
done:
	saved_errno = errno;
	close(fd);
	errno = saved_errno;
	return valid;
}

bool fplinux_preparation_write(const char *path,
			       const struct fplinux_preparation_status *status)
{
	uint8_t text[PREPARATION_STATUS_BYTES];
	CborEncoder encoder, fields;
	bool counted = fplinux_preparation_has_counts(status->stage) &&
		       status->total;
	char *temporary = NULL;
	size_t size;
	size_t written = 0;
	int fd = -1;
	int saved_errno;
	bool success = false;

	cbor_encoder_init(&encoder, text, sizeof(text), 0);
	if ((unsigned int)status->stage >=
		    sizeof(stage_names) / sizeof(stage_names[0]) ||
	    (status->stage == FPLINUX_PREPARATION_READING && !counted) ||
	    (counted && status->completed > status->total) ||
	    cbor_encoder_create_array(&encoder, &fields, counted ? 3 : 1) !=
		    CborNoError ||
	    cbor_encode_uint(&fields, status->stage) != CborNoError ||
	    (counted &&
	     (cbor_encode_uint(&fields, status->completed) != CborNoError ||
	      cbor_encode_uint(&fields, status->total) != CborNoError)) ||
	    cbor_encoder_close_container_checked(&encoder, &fields) !=
		    CborNoError) {
		errno = EINVAL;
		return false;
	}
	size = cbor_encoder_get_buffer_size(&encoder, text);
	temporary = malloc(strlen(path) + sizeof(".XXXXXX"));
	if (!temporary)
		goto done;
	sprintf(temporary, "%s.XXXXXX", path);
	fd = mkostemp(temporary, O_CLOEXEC);
	if (fd < 0)
		goto done;
	while (written < size) {
		ssize_t count = write(fd, text + written, size - written);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0) {
			if (!count)
				errno = EIO;
			goto done;
		}
		written += (size_t)count;
	}
	if (close(fd) < 0) {
		fd = -1;
		goto done;
	}
	fd = -1;
	if (rename(temporary, path) < 0)
		goto done;
	success = true;
done:
	saved_errno = errno;
	if (fd >= 0)
		close(fd);
	if (temporary && !success)
		unlink(temporary);
	free(temporary);
	errno = saved_errno;
	return success;
}
