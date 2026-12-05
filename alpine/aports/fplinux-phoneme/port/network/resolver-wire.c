/* SPDX-License-Identifier: GPL-2.0-only */
#include "resolver-wire.h"

#include <arpa/inet.h>
#include <errno.h>
#include <string.h>
#include <tinycbor/cbor.h>
#include <unistd.h>

int resolver_wire_read(int fd, struct resolver_wire_input *input)
{
	for (;;) {
		ssize_t count = read(fd, input->bytes + input->length,
				     sizeof(input->bytes) - input->length);

		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0)
			return errno == EAGAIN ? 0 : -1;
		if (count == 0)
			return 1;
		input->length += (size_t)count;
		if (input->length > RESOLVER_WIRE_MAX)
			return -1;
	}
}

bool resolver_wire_encode(const struct resolver_result *result, uint8_t *buffer,
			  size_t capacity, size_t *length)
{
	CborEncoder root, list;

	if (result->count < 0 || result->count > RESOLVER_ADDRESSES)
		return false;
	cbor_encoder_init(&root, buffer, capacity, 0);
	if (cbor_encoder_create_array(&root, &list, result->count))
		return false;
	for (int i = 0; i < result->count; i++) {
		const struct network_address *address = &result->addresses[i];
		bool v6 = address->socket.sa.sa_family == AF_INET6;
		const uint8_t *bytes;
		unsigned port;
		uint32_t scope;
		CborEncoder entry;

		if (!v6 && address->socket.sa.sa_family != AF_INET)
			return false;
		bytes = v6 ? (const uint8_t *)&address->socket.ipv6.sin6_addr :
			     (const uint8_t *)&address->socket.ipv4.sin_addr;
		port = ntohs(v6 ? address->socket.ipv6.sin6_port :
				  address->socket.ipv4.sin_port);
		scope = v6 ? address->socket.ipv6.sin6_scope_id : 0;
		if (cbor_encoder_create_array(&list, &entry, v6 ? 4 : 3) ||
		    cbor_encode_uint(&entry, v6 ? 6 : 4) ||
		    cbor_encode_byte_string(&entry, bytes, v6 ? 16 : 4) ||
		    cbor_encode_uint(&entry, port) ||
		    (v6 && cbor_encode_uint(&entry, scope)) ||
		    cbor_encoder_close_container_checked(&list, &entry))
			return false;
	}
	if (cbor_encoder_close_container_checked(&root, &list))
		return false;
	*length = cbor_encoder_get_buffer_size(&root, buffer);
	return true;
}

static bool take_uint(CborValue *value, uint64_t *out)
{
	return cbor_value_is_unsigned_integer(value) &&
	       !cbor_value_get_uint64(value, out) &&
	       !cbor_value_advance_fixed(value);
}

bool resolver_wire_decode(const uint8_t *buffer, size_t length,
			  struct resolver_result *result)
{
	CborParser parser;
	CborValue root, list;
	struct resolver_result decoded = { 0 };
	size_t count;

	if (length > RESOLVER_WIRE_MAX ||
	    cbor_parser_init(buffer, length, 0, &parser, &root) ||
	    !cbor_value_is_array(&root) ||
	    cbor_value_get_array_length(&root, &count) ||
	    count > RESOLVER_ADDRESSES ||
	    cbor_value_enter_container(&root, &list))
		return false;
	for (size_t i = 0; i < count; i++) {
		struct network_address *address = &decoded.addresses[i];
		CborValue entry;
		uint64_t family, port, scope = 0;
		uint8_t bytes[16];
		size_t fields, bytes_length = sizeof(bytes);

		if (!cbor_value_is_array(&list) ||
		    cbor_value_get_array_length(&list, &fields) ||
		    cbor_value_enter_container(&list, &entry) ||
		    !take_uint(&entry, &family) ||
		    (family != 4 && family != 6) ||
		    fields != (family == 6 ? 4u : 3u) ||
		    !cbor_value_is_byte_string(&entry) ||
		    !cbor_value_is_length_known(&entry) ||
		    cbor_value_copy_byte_string(&entry, bytes, &bytes_length,
						&entry) ||
		    bytes_length != (family == 6 ? 16u : 4u) ||
		    !take_uint(&entry, &port) || port > UINT16_MAX ||
		    (family == 6 &&
		     (!take_uint(&entry, &scope) || scope > UINT32_MAX)) ||
		    !cbor_value_at_end(&entry) ||
		    cbor_value_leave_container(&list, &entry))
			return false;
		if (family == 6) {
			address->socket.ipv6.sin6_family = AF_INET6;
			address->socket.ipv6.sin6_port = htons((uint16_t)port);
			address->socket.ipv6.sin6_scope_id = (uint32_t)scope;
			memcpy(&address->socket.ipv6.sin6_addr, bytes, 16);
			address->length = sizeof(address->socket.ipv6);
		} else {
			address->socket.ipv4.sin_family = AF_INET;
			address->socket.ipv4.sin_port = htons((uint16_t)port);
			memcpy(&address->socket.ipv4.sin_addr, bytes, 4);
			address->length = sizeof(address->socket.ipv4);
		}
		decoded.count++;
	}
	if (!cbor_value_at_end(&list) ||
	    cbor_value_leave_container(&root, &list) ||
	    cbor_value_get_next_byte(&root) != buffer + length)
		return false;
	*result = decoded;
	return true;
}
