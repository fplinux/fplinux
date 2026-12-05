/* SPDX-License-Identifier: 0BSD */
#include "mre-http.h"

#include <stddef.h>
#include <string.h>
#include <tinycbor/cbor.h>

static bool put_string(CborEncoder *fields, const char *s, size_t capacity)
{
	const char *end = memchr(s, 0, capacity);

	return end && !cbor_encode_byte_string(fields, (const uint8_t *)s,
					       (size_t)(end - s));
}

static bool finish_encode(struct mre_http_meta *meta, CborEncoder *encoder,
			  CborEncoder *fields)
{
	if (cbor_encoder_close_container_checked(encoder, fields))
		return false;
	meta->length = cbor_encoder_get_buffer_size(encoder, meta->bytes);
	return true;
}

bool mre_http_encode_request(struct mre_http_meta *meta,
			     const struct mre_http_request *r)
{
	CborEncoder encoder, fields;

	if (r->body_bytes > sizeof(r->body) ||
	    r->header_bytes > sizeof(r->headers))
		return false;
	cbor_encoder_init(&encoder, meta->bytes, sizeof(meta->bytes), 0);
	if (cbor_encoder_create_array(&encoder, &fields, 18) ||
	    cbor_encode_uint(&fields, r->id) ||
	    cbor_encode_uint(&fields, r->operation) ||
	    cbor_encode_uint(&fields, r->method) ||
	    cbor_encode_uint(&fields, r->body_bytes) ||
	    cbor_encode_uint(&fields, r->header_bytes) ||
	    cbor_encode_uint(&fields, r->more_upload) ||
	    cbor_encode_uint(&fields, r->unknown_upload_size) ||
	    cbor_encode_uint(&fields, r->follow_redirect) ||
	    cbor_encode_uint(&fields, r->wifi) ||
	    cbor_encode_uint(&fields, r->report_progress) ||
	    cbor_encode_uint(&fields, r->async_compat) ||
	    cbor_encode_uint(&fields, r->upload_size) ||
	    !put_string(&fields, r->url, sizeof(r->url)) ||
	    !put_string(&fields, r->proxy, sizeof(r->proxy)) ||
	    !put_string(&fields, r->proxy_user, sizeof(r->proxy_user)) ||
	    !put_string(&fields, r->proxy_password,
			sizeof(r->proxy_password)) ||
	    !put_string(&fields, r->server_user, sizeof(r->server_user)) ||
	    !put_string(&fields, r->server_password,
			sizeof(r->server_password)))
		return false;
	return finish_encode(meta, &encoder, &fields);
}

bool mre_http_encode_response(struct mre_http_meta *meta,
			      const struct mre_http_response *r)
{
	CborEncoder encoder, fields;

	if (r->body_bytes > sizeof(r->body) ||
	    r->header_bytes > sizeof(r->headers))
		return false;
	cbor_encoder_init(&encoder, meta->bytes, sizeof(meta->bytes), 0);
	if (cbor_encoder_create_array(&encoder, &fields, 13) ||
	    cbor_encode_uint(&fields, r->id) ||
	    cbor_encode_uint(&fields, r->event) ||
	    cbor_encode_int(&fields, r->transport) ||
	    cbor_encode_int(&fields, r->status) ||
	    cbor_encode_uint(&fields, r->progress) ||
	    cbor_encode_uint(&fields, r->percent) ||
	    cbor_encode_uint(&fields, r->content_length) ||
	    cbor_encode_uint(&fields, r->encrypted) ||
	    cbor_encode_byte_string(&fields, r->address, sizeof(r->address)) ||
	    cbor_encode_uint(&fields, r->address_bytes) ||
	    !put_string(&fields, r->redirected_url,
			sizeof(r->redirected_url)) ||
	    cbor_encode_uint(&fields, r->header_bytes) ||
	    cbor_encode_uint(&fields, r->body_bytes))
		return false;
	return finish_encode(meta, &encoder, &fields);
}

static bool get_u32(CborValue *in, uint32_t *out)
{
	uint64_t value;

	if (!cbor_value_is_unsigned_integer(in) ||
	    cbor_value_get_uint64(in, &value) || value > UINT32_MAX ||
	    cbor_value_advance_fixed(in))
		return false;
	*out = value;
	return true;
}

static bool get_u8(CborValue *in, uint8_t *out)
{
	uint32_t value;

	if (!get_u32(in, &value) || value > UINT8_MAX)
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

static bool get_string(CborValue *in, char *out, size_t capacity)
{
	size_t length;

	if (!cbor_value_is_byte_string(in) ||
	    cbor_value_get_string_length(in, &length) || length >= capacity ||
	    cbor_value_copy_byte_string(in, (uint8_t *)out, &length, in) ||
	    memchr(out, 0, length))
		return false;
	out[length] = 0;
	return true;
}

static bool start_decode(const struct mre_http_meta *meta, CborParser *parser,
			 CborValue *root, CborValue *fields, size_t expected)
{
	size_t count;

	return meta->length <= sizeof(meta->bytes) &&
	       !cbor_parser_init(meta->bytes, meta->length, 0, parser, root) &&
	       cbor_value_is_array(root) &&
	       !cbor_value_get_array_length(root, &count) &&
	       count == expected && !cbor_value_enter_container(root, fields);
}

static bool finish_decode(const struct mre_http_meta *meta, CborValue *root,
			  CborValue *fields)
{
	return cbor_value_at_end(fields) &&
	       !cbor_value_leave_container(root, fields) &&
	       cbor_value_get_next_byte(root) == meta->bytes + meta->length;
}

bool mre_http_decode_request(const struct mre_http_meta *meta,
			     struct mre_http_request *r)
{
	CborParser parser;
	CborValue root, fields;

	memset(r, 0, sizeof(*r));
	return start_decode(meta, &parser, &root, &fields, 18) &&
	       get_u32(&fields, &r->id) && get_u32(&fields, &r->operation) &&
	       get_u32(&fields, &r->method) &&
	       get_u32(&fields, &r->body_bytes) &&
	       r->body_bytes <= sizeof(r->body) &&
	       get_u32(&fields, &r->header_bytes) &&
	       r->header_bytes <= sizeof(r->headers) &&
	       get_u8(&fields, &r->more_upload) &&
	       get_u8(&fields, &r->unknown_upload_size) &&
	       get_u8(&fields, &r->follow_redirect) &&
	       get_u8(&fields, &r->wifi) &&
	       get_u8(&fields, &r->report_progress) &&
	       get_u8(&fields, &r->async_compat) &&
	       get_u32(&fields, &r->upload_size) &&
	       get_string(&fields, r->url, sizeof(r->url)) &&
	       get_string(&fields, r->proxy, sizeof(r->proxy)) &&
	       get_string(&fields, r->proxy_user, sizeof(r->proxy_user)) &&
	       get_string(&fields, r->proxy_password,
			  sizeof(r->proxy_password)) &&
	       get_string(&fields, r->server_user, sizeof(r->server_user)) &&
	       get_string(&fields, r->server_password,
			  sizeof(r->server_password)) &&
	       finish_decode(meta, &root, &fields);
}

bool mre_http_decode_response(const struct mre_http_meta *meta,
			      struct mre_http_response *r)
{
	CborParser parser;
	CborValue root, fields;
	size_t address_length;

	memset(r, 0, sizeof(*r));
	return start_decode(meta, &parser, &root, &fields, 13) &&
	       get_u32(&fields, &r->id) && get_u32(&fields, &r->event) &&
	       get_i32(&fields, &r->transport) &&
	       get_i32(&fields, &r->status) && get_u32(&fields, &r->progress) &&
	       get_u32(&fields, &r->percent) &&
	       get_u32(&fields, &r->content_length) &&
	       get_u8(&fields, &r->encrypted) &&
	       cbor_value_is_byte_string(&fields) &&
	       !cbor_value_get_string_length(&fields, &address_length) &&
	       address_length == sizeof(r->address) &&
	       !cbor_value_copy_byte_string(&fields, r->address,
					    &address_length, &fields) &&
	       get_u8(&fields, &r->address_bytes) &&
	       get_string(&fields, r->redirected_url,
			  sizeof(r->redirected_url)) &&
	       get_u32(&fields, &r->header_bytes) &&
	       r->header_bytes <= sizeof(r->headers) &&
	       get_u32(&fields, &r->body_bytes) &&
	       r->body_bytes <= sizeof(r->body) &&
	       finish_decode(meta, &root, &fields);
}
