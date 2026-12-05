/* SPDX-License-Identifier: 0BSD */
#include "mre-socket.h"

#include <limits.h>
#include <string.h>
#include <tinycbor/cbor.h>

static bool put_address(CborEncoder *out, const struct mre_socket_address *a)
{
	CborEncoder fields;

	return !cbor_encoder_create_array(out, &fields, 5) &&
	       !cbor_encode_uint(&fields, a->family) &&
	       !cbor_encode_uint(&fields, a->port) &&
	       !cbor_encode_byte_string(&fields, a->bytes, sizeof(a->bytes)) &&
	       !cbor_encode_uint(&fields, a->flow_info) &&
	       !cbor_encode_uint(&fields, a->scope) &&
	       !cbor_encoder_close_container_checked(out, &fields);
}

static bool put_select(CborEncoder *out, const struct mre_socket_select *s)
{
	CborEncoder fields;

	return !cbor_encoder_create_array(out, &fields, 3) &&
	       !cbor_encode_uint(&fields, s->read) &&
	       !cbor_encode_uint(&fields, s->write) &&
	       !cbor_encode_uint(&fields, s->except) &&
	       !cbor_encoder_close_container_checked(out, &fields);
}

static bool put_option(CborEncoder *out,
		       const struct mre_socket_option_value *v)
{
	CborEncoder fields;

	return !cbor_encoder_create_array(out, &fields, 3) &&
	       !cbor_encode_int(&fields, v->scalar) &&
	       !cbor_encode_uint(&fields, v->linger_on) &&
	       !cbor_encode_uint(&fields, v->linger_seconds) &&
	       !cbor_encoder_close_container_checked(out, &fields);
}

static bool finish_encode(struct mre_socket_meta *meta, CborEncoder *encoder,
			  CborEncoder *fields)
{
	if (cbor_encoder_close_container_checked(encoder, fields))
		return false;
	meta->length = cbor_encoder_get_buffer_size(encoder, meta->bytes);
	return true;
}

bool mre_socket_encode_request(struct mre_socket_meta *meta,
			       const struct mre_socket_request *r)
{
	CborEncoder encoder, fields;
	const char *end = memchr(r->host, 0, sizeof(r->host));

	if (!end || r->length > MRE_SOCKET_DATA_BYTES)
		return false;
	cbor_encoder_init(&encoder, meta->bytes, sizeof(meta->bytes), 0);
	if (cbor_encoder_create_array(&encoder, &fields, 14) ||
	    cbor_encode_uint(&fields, r->sequence) ||
	    cbor_encode_uint(&fields, r->operation) ||
	    cbor_encode_uint(&fields, r->kind) ||
	    cbor_encode_int(&fields, r->handle) ||
	    cbor_encode_int(&fields, r->argument) ||
	    cbor_encode_int(&fields, r->flags) ||
	    cbor_encode_uint(&fields, r->account) ||
	    cbor_encode_uint(&fields, r->option) ||
	    cbor_encode_uint(&fields, r->length) ||
	    !put_address(&fields, &r->address) ||
	    !put_select(&fields, &r->select) ||
	    cbor_encode_uint(&fields, r->timeout_ms) ||
	    cbor_encode_byte_string(&fields, (const uint8_t *)r->host,
				    (size_t)(end - r->host)) ||
	    !put_option(&fields, &r->option_value))
		return false;
	return finish_encode(meta, &encoder, &fields);
}

bool mre_socket_encode_response(struct mre_socket_meta *meta,
				const struct mre_socket_response *r)
{
	CborEncoder encoder, fields, dns;

	if (r->length > MRE_SOCKET_DATA_BYTES)
		return false;
	cbor_encoder_init(&encoder, meta->bytes, sizeof(meta->bytes), 0);
	if (cbor_encoder_create_array(&encoder, &fields, 8) ||
	    cbor_encode_uint(&fields, r->sequence) ||
	    cbor_encode_uint(&fields, r->length) ||
	    cbor_encode_int(&fields, r->result) ||
	    cbor_encode_int(&fields, r->error) ||
	    !put_address(&fields, &r->address) ||
	    !put_select(&fields, &r->select) ||
	    cbor_encoder_create_array(&fields, &dns, MRE_SOCKET_DNS_ADDRESSES))
		return false;
	for (size_t i = 0; i < MRE_SOCKET_DNS_ADDRESSES; ++i)
		if (!put_address(&dns, &r->dns[i]))
			return false;
	if (cbor_encoder_close_container_checked(&fields, &dns) ||
	    !put_option(&fields, &r->option_value))
		return false;
	return finish_encode(meta, &encoder, &fields);
}

static bool get_u64(CborValue *in, uint64_t *out)
{
	return cbor_value_is_unsigned_integer(in) &&
	       !cbor_value_get_uint64(in, out) && !cbor_value_advance_fixed(in);
}

static bool get_u32(CborValue *in, uint32_t *out)
{
	uint64_t value;

	if (!get_u64(in, &value) || value > UINT32_MAX)
		return false;
	*out = value;
	return true;
}

static bool get_i32(CborValue *in, int32_t *out)
{
	int64_t value;

	if (!cbor_value_is_integer(in) ||
	    cbor_value_get_int64_checked(in, &value) || value < INT32_MIN ||
	    value > INT32_MAX || cbor_value_advance_fixed(in))
		return false;
	*out = value;
	return true;
}

static bool enter_array(CborValue *in, CborValue *fields, size_t expected)
{
	size_t count;

	return cbor_value_is_array(in) &&
	       !cbor_value_get_array_length(in, &count) && count == expected &&
	       !cbor_value_enter_container(in, fields);
}

static bool get_address(CborValue *in, struct mre_socket_address *a)
{
	CborValue fields;
	uint32_t port;
	size_t length;

	if (!enter_array(in, &fields, 5) || !get_u32(&fields, &a->family) ||
	    !get_u32(&fields, &port) || port > UINT16_MAX ||
	    !cbor_value_is_byte_string(&fields) ||
	    cbor_value_get_string_length(&fields, &length) ||
	    length != sizeof(a->bytes) ||
	    cbor_value_copy_byte_string(&fields, a->bytes, &length, &fields) ||
	    length != sizeof(a->bytes) || !get_u32(&fields, &a->flow_info) ||
	    !get_u32(&fields, &a->scope) || !cbor_value_at_end(&fields) ||
	    cbor_value_leave_container(in, &fields))
		return false;
	a->port = port;
	return true;
}

static bool get_select(CborValue *in, struct mre_socket_select *s)
{
	CborValue fields;

	return enter_array(in, &fields, 3) && get_u32(&fields, &s->read) &&
	       get_u32(&fields, &s->write) && get_u32(&fields, &s->except) &&
	       cbor_value_at_end(&fields) &&
	       !cbor_value_leave_container(in, &fields);
}

static bool get_option(CborValue *in, struct mre_socket_option_value *v)
{
	CborValue fields;
	uint32_t on, seconds;

	if (!enter_array(in, &fields, 3) || !get_i32(&fields, &v->scalar) ||
	    !get_u32(&fields, &on) || on > UINT16_MAX ||
	    !get_u32(&fields, &seconds) || seconds > UINT16_MAX ||
	    !cbor_value_at_end(&fields) ||
	    cbor_value_leave_container(in, &fields))
		return false;
	v->linger_on = on;
	v->linger_seconds = seconds;
	return true;
}

static bool start_decode(const struct mre_socket_meta *meta, CborParser *parser,
			 CborValue *root, CborValue *fields, size_t count)
{
	return meta->length <= sizeof(meta->bytes) &&
	       !cbor_parser_init(meta->bytes, meta->length, 0, parser, root) &&
	       enter_array(root, fields, count);
}

static bool finish_decode(const struct mre_socket_meta *meta, CborValue *root,
			  CborValue *fields)
{
	return cbor_value_at_end(fields) &&
	       !cbor_value_leave_container(root, fields) &&
	       cbor_value_get_next_byte(root) == meta->bytes + meta->length;
}

bool mre_socket_decode_request(const struct mre_socket_meta *meta,
			       struct mre_socket_request *r)
{
	CborParser parser;
	CborValue root, fields;
	size_t length;

	memset(r, 0, offsetof(struct mre_socket_request, data));
	if (!start_decode(meta, &parser, &root, &fields, 14) ||
	    !get_u32(&fields, &r->sequence) ||
	    !get_u32(&fields, &r->operation) || !get_u32(&fields, &r->kind) ||
	    !get_i32(&fields, &r->handle) || !get_i32(&fields, &r->argument) ||
	    !get_i32(&fields, &r->flags) || !get_u32(&fields, &r->account) ||
	    !get_u32(&fields, &r->option) || !get_u32(&fields, &r->length) ||
	    r->length > MRE_SOCKET_DATA_BYTES ||
	    !get_address(&fields, &r->address) ||
	    !get_select(&fields, &r->select) ||
	    !get_u64(&fields, &r->timeout_ms) ||
	    !cbor_value_is_byte_string(&fields) ||
	    cbor_value_get_string_length(&fields, &length) ||
	    length >= sizeof(r->host) ||
	    cbor_value_copy_byte_string(&fields, (uint8_t *)r->host, &length,
					&fields) ||
	    length >= sizeof(r->host) || memchr(r->host, 0, length) ||
	    !get_option(&fields, &r->option_value) ||
	    !finish_decode(meta, &root, &fields))
		return false;
	r->host[length] = 0;
	return true;
}

bool mre_socket_decode_response(const struct mre_socket_meta *meta,
				struct mre_socket_response *r)
{
	CborParser parser;
	CborValue root, fields, dns;

	memset(r, 0, offsetof(struct mre_socket_response, data));
	if (!start_decode(meta, &parser, &root, &fields, 8) ||
	    !get_u32(&fields, &r->sequence) || !get_u32(&fields, &r->length) ||
	    r->length > MRE_SOCKET_DATA_BYTES ||
	    !get_i32(&fields, &r->result) || !get_i32(&fields, &r->error) ||
	    !get_address(&fields, &r->address) ||
	    !get_select(&fields, &r->select) ||
	    !enter_array(&fields, &dns, MRE_SOCKET_DNS_ADDRESSES))
		return false;
	for (size_t i = 0; i < MRE_SOCKET_DNS_ADDRESSES; ++i)
		if (!get_address(&dns, &r->dns[i]))
			return false;
	return cbor_value_at_end(&dns) &&
	       !cbor_value_leave_container(&fields, &dns) &&
	       get_option(&fields, &r->option_value) &&
	       finish_decode(meta, &root, &fields);
}
