/* SPDX-License-Identifier: MIT */
#include "fplinux-wifi-ssh-wire.h"

#include <string.h>
#include <tinycbor/cbor.h>

static bool fingerprint_valid(const char *text, size_t length)
{
	if (!length)
		return true;
	if (length < 7 || memcmp(text, "SHA256:", 7))
		return false;
	for (size_t i = 7; i < length; i++) {
		unsigned char c = text[i];

		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
		      (c >= '0' && c <= '9') || c == '+' || c == '/' ||
		      c == '=')) {
			/* Keep the decoder's C string ASCII and NUL-free. */
			return false;
		}
	}
	return true;
}

static CborError encode_policy(CborEncoder *parent,
			       const struct fplinux_wifi_ssh_policy *policy)
{
	CborEncoder array;
	CborError error;

	error = cbor_encoder_create_array(parent, &array, 3);
	if (!error)
		error = cbor_encode_boolean(&array, policy->enabled);
	if (!error)
		error = cbor_encode_uint(&array, policy->auth);
	if (!error)
		error = cbor_encode_boolean(&array, policy->allow_root);
	if (!error)
		error = cbor_encoder_close_container(parent, &array);
	return error;
}

static bool decode_bool(CborValue *value, bool *result)
{
	return cbor_value_is_boolean(value) &&
	       !cbor_value_get_boolean(value, result) &&
	       !cbor_value_advance_fixed(value);
}

static bool enter_array(CborValue *value, CborValue *array, size_t expected)
{
	size_t count;

	return cbor_value_is_array(value) &&
	       cbor_value_is_length_known(value) &&
	       !cbor_value_get_array_length(value, &count) &&
	       count == expected && !cbor_value_enter_container(value, array);
}

static bool decode_policy(CborValue *value,
			  struct fplinux_wifi_ssh_policy *policy)
{
	CborValue array;
	uint64_t auth;

	if (!enter_array(value, &array, 3) ||
	    !decode_bool(&array, &policy->enabled) ||
	    !cbor_value_is_unsigned_integer(&array) ||
	    cbor_value_get_uint64(&array, &auth) || auth < 1 || auth > 3 ||
	    cbor_value_advance_fixed(&array) ||
	    !decode_bool(&array, &policy->allow_root) ||
	    !cbor_value_at_end(&array) ||
	    cbor_value_leave_container(value, &array))
		return false;
	policy->auth = auth;
	return true;
}

bool fplinux_wifi_ssh_policy_encode(const struct fplinux_wifi_ssh_policy *policy,
				    uint8_t *data, size_t capacity,
				    size_t *length)
{
	CborEncoder encoder;

	if (policy->auth < 1 || policy->auth > 3)
		return false;
	cbor_encoder_init(&encoder, data, capacity, 0);
	if (encode_policy(&encoder, policy))
		return false;
	*length = cbor_encoder_get_buffer_size(&encoder, data);
	return true;
}

bool fplinux_wifi_ssh_policy_decode(const uint8_t *data, size_t length,
				    struct fplinux_wifi_ssh_policy *policy)
{
	struct fplinux_wifi_ssh_policy decoded;
	CborParser parser;
	CborValue value;

	if (cbor_parser_init(data, length, 0, &parser, &value) ||
	    !decode_policy(&value, &decoded) || !cbor_value_at_end(&value) ||
	    cbor_value_get_next_byte(&value) != data + length)
		return false;
	*policy = decoded;
	return true;
}

bool fplinux_wifi_ssh_snapshot_encode(
	const struct fplinux_wifi_ssh_snapshot *snapshot, uint8_t *data,
	size_t capacity, size_t *length)
{
	CborEncoder encoder, array;
	const char *end = memchr(snapshot->fingerprint, '\0',
				 sizeof(snapshot->fingerprint));
	size_t text_length;
	CborError error;

	if (!end)
		return false;
	text_length = end - snapshot->fingerprint;
	if (snapshot->policy.auth < 1 || snapshot->policy.auth > 3 ||
	    !fingerprint_valid(snapshot->fingerprint, text_length))
		return false;
	cbor_encoder_init(&encoder, data, capacity, 0);
	error = cbor_encoder_create_array(&encoder, &array, 6);
	if (!error)
		error = encode_policy(&array, &snapshot->policy);
	if (!error)
		error = cbor_encode_boolean(&array, snapshot->has_password);
	if (!error)
		error = cbor_encode_boolean(&array, snapshot->has_key);
	if (!error)
		error = cbor_encode_boolean(&array,
					    snapshot->root_has_password);
	if (!error)
		error = cbor_encode_boolean(&array, snapshot->root_has_key);
	if (!error)
		error = cbor_encode_text_string(&array, snapshot->fingerprint,
						text_length);
	if (!error)
		error = cbor_encoder_close_container(&encoder, &array);
	if (error)
		return false;
	*length = cbor_encoder_get_buffer_size(&encoder, data);
	return true;
}

bool fplinux_wifi_ssh_snapshot_decode(const uint8_t *data, size_t length,
				      struct fplinux_wifi_ssh_snapshot *snapshot)
{
	struct fplinux_wifi_ssh_snapshot decoded = { 0 };
	CborParser parser;
	CborValue value, array;
	size_t text_length = sizeof(decoded.fingerprint);

	if (cbor_parser_init(data, length, 0, &parser, &value) ||
	    !enter_array(&value, &array, 6) ||
	    !decode_policy(&array, &decoded.policy) ||
	    !decode_bool(&array, &decoded.has_password) ||
	    !decode_bool(&array, &decoded.has_key) ||
	    !decode_bool(&array, &decoded.root_has_password) ||
	    !decode_bool(&array, &decoded.root_has_key) ||
	    !cbor_value_is_text_string(&array) ||
	    !cbor_value_is_length_known(&array) ||
	    cbor_value_copy_text_string(&array, decoded.fingerprint,
					&text_length, &array) ||
	    text_length >= sizeof(decoded.fingerprint) ||
	    !fingerprint_valid(decoded.fingerprint, text_length) ||
	    !cbor_value_at_end(&array) ||
	    cbor_value_leave_container(&value, &array) ||
	    !cbor_value_at_end(&value) ||
	    cbor_value_get_next_byte(&value) != data + length)
		return false;
	*snapshot = decoded;
	return true;
}
