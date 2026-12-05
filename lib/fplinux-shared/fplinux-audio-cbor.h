/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef FPLINUX_AUDIO_CBOR_H
#define FPLINUX_AUDIO_CBOR_H

#include <tinycbor/cbor.h>

static inline bool fplinux_audio_cbor_read_array(const uint8_t *packet,
						 size_t size,
						 CborParser *parser,
						 CborValue *root,
						 CborValue *fields)
{
	return !cbor_parser_init(packet, size, 0, parser, root) &&
	       cbor_value_is_array(root) && cbor_value_is_length_known(root) &&
	       !cbor_value_enter_container(root, fields);
}

static inline bool fplinux_audio_cbor_read_end(CborValue *root,
					       const CborValue *fields,
					       const uint8_t *end)
{
	return cbor_value_at_end(fields) &&
	       !cbor_value_leave_container(root, fields) &&
	       cbor_value_get_next_byte(root) == end;
}

static inline bool fplinux_audio_cbor_read_uint(CborValue *field, uint64_t min,
						uint64_t max, uint64_t *value)
{
	return cbor_value_is_unsigned_integer(field) &&
	       !cbor_value_get_uint64(field, value) && *value >= min &&
	       *value <= max && !cbor_value_advance_fixed(field);
}

static inline bool fplinux_audio_cbor_read_bool(CborValue *field, bool *value)
{
	return cbor_value_is_boolean(field) &&
	       !cbor_value_get_boolean(field, value) &&
	       !cbor_value_advance_fixed(field);
}

#endif
