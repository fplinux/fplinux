/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
/*
 * Bounded remote SDP client: one in-flight 0x06/0x07 or 0x04/0x05 PDU,
 * direct non-blocking BR/EDR L2CAP PSM 1 socket, no libbluetooth async
 * response path and no select()/20-second timeout.
 */
#define _GNU_SOURCE

#include "fplinux-pm-sdp-client.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <bluetooth/l2cap.h>

#include <commonKNIMacros.h>
#include <kni.h>
#include <midp_thread.h>
#include <sni.h>

#include "fplinux-pm-bluetooth.h"
#include "fplinux-pm-sdp.h"
#include "port/network/network-internal.h"

#define SDP_PDU_SEARCH_ATTR_REQ 0x06
#define SDP_PDU_SEARCH_ATTR_RSP 0x07
#define SDP_PDU_ATTR_REQ 0x04
#define SDP_PDU_ATTR_RSP 0x05
#define SDP_PDU_ERROR_RSP 0x01
#define SDP_PSM 0x0001
#define SDP_ATTR_LANGUAGE_BASE 0x0006
#define SDP_ATTR_LANGUAGE_MIN 0x0100
#define SDP_ATTR_LANGUAGE_MAX 0x01ff
#define SDP_MAX_WIRE_ATTRS (SDP_CLIENT_MAX_REQUEST_ATTRS + 1)
#define SDP_LANGUAGE_PAIR_BYTES 4U
#define SDP_MAX_PDU 65540
#define SDP_REQUEST_MAX 2048
#define SDP_MAX_FRAGMENTS 64
#define SDP_MAX_DEPTH 16

struct sdp_client {
	int fd;
	enum sdp_client_state state;
	enum sdp_client_error error;
	uint16_t sdp_status;
	bool is_attr;
	bool owns_fd;
	uuid_t uuids[SDP_CLIENT_MAX_UUIDS];
	size_t uuid_count;
	uint16_t attrs[SDP_MAX_WIRE_ATTRS];
	size_t attr_count;
	bool language_added;
	uint32_t handle;
	size_t max_records;
	size_t max_response_bytes;
	uint32_t timeout_ms;
	int64_t deadline_ms;
	uint16_t tid;
	uint16_t tid_next;
	uint8_t cstate[SDP_CLIENT_MAX_CONTINUATION];
	uint8_t cstate_len;
	unsigned fragments;
	/* selectService() consumes whole records incrementally so Java can
	 * decide before the next continuation. Other transactions always
	 * follow every continuation to the complete response. */
	bool select_early;
	bool select_list;
	bool select_final;
	size_t select_offset;
	size_t select_used;
	uint32_t select_length;
	uint8_t tx[SDP_REQUEST_MAX];
	size_t tx_length;
	size_t tx_offset;
	uint8_t rx[SDP_MAX_PDU];
	uint8_t *raw;
	size_t raw_length;
	uint8_t *language;
	size_t language_length;
	size_t language_capacity;
	struct sdp_client_result result;
};

static const uint16_t default_attrs[] = {
	0x0000, 0x0001, 0x0002, 0x0003, 0x0004,
};

static int64_t monotonic_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return -1;
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int compare_u16(const void *left, const void *right)
{
	uint16_t a = *(const uint16_t *)left;
	uint16_t b = *(const uint16_t *)right;

	return (a > b) - (a < b);
}

static bool attr_exists(const uint16_t *attrs, size_t count, uint16_t id)
{
	for (size_t index = 0; index < count; index++) {
		if (attrs[index] == id)
			return true;
	}
	return false;
}

/* Text attributes get their language table from one internal 0x0006. An
 * explicit request keeps the attribute visible and is not duplicated. */
static bool language_base_needed(const uint16_t *attrs, size_t count)
{
	bool text = false;

	for (size_t index = 0; index < count; index++) {
		if (attrs[index] == SDP_ATTR_LANGUAGE_BASE)
			return false;
		if (attrs[index] >= SDP_ATTR_LANGUAGE_MIN &&
		    attrs[index] <= SDP_ATTR_LANGUAGE_MAX)
			text = true;
	}
	return text;
}

size_t sdp_client_build_default_attrs(const uint16_t *user, size_t user_count,
				      uint16_t *out, size_t capacity)
{
	uint16_t combined[SDP_CLIENT_MAX_REQUEST_ATTRS];
	size_t count = 0;

	if (!out || user_count > SDP_CLIENT_MAX_REQUEST_ATTRS ||
	    (user_count && !user))
		return 0;
	for (size_t index = 0; index < user_count; index++) {
		for (size_t other = 0; other < index; other++) {
			if (user[index] == user[other])
				return 0;
		}
	}
	for (size_t index = 0;
	     index < sizeof default_attrs / sizeof default_attrs[0]; index++)
		combined[count++] = default_attrs[index];
	for (size_t index = 0; index < user_count; index++) {
		if (attr_exists(default_attrs,
				sizeof default_attrs / sizeof default_attrs[0],
				user[index]))
			continue;
		if (count >= sizeof combined / sizeof combined[0])
			return 0;
		combined[count++] = user[index];
	}
	qsort(combined, count, sizeof combined[0], compare_u16);
	if (capacity < count)
		return 0;
	memcpy(out, combined, count * sizeof combined[0]);
	return count;
}

static bool uuid_set_valid(const uuid_t *uuids, size_t count)
{
	if (!uuids || count == 0 || count > SDP_CLIENT_MAX_UUIDS)
		return false;
	for (size_t index = 0; index < count; index++) {
		if (uuids[index].type != SDP_UUID16 &&
		    uuids[index].type != SDP_UUID32 &&
		    uuids[index].type != SDP_UUID128)
			return false;
		for (size_t other = 0; other < index; other++) {
			if (sdp_uuid_cmp(&uuids[index], &uuids[other]) == 0)
				return false;
		}
	}
	return true;
}

static bool attr_specs_valid(const uint16_t *attrs, size_t count)
{
	if (!attrs || count == 0 || count > SDP_CLIENT_MAX_REQUEST_ATTRS)
		return false;
	for (size_t index = 0; index < count; index++) {
		for (size_t other = 0; other < index; other++) {
			if (attrs[index] == attrs[other])
				return false;
		}
	}
	return true;
}

static bool common_limits_valid(size_t max_records, size_t max_response_bytes,
				uint32_t timeout_ms)
{
	return max_records > 0 && max_records <= SDP_CLIENT_MAX_RECORDS &&
	       max_response_bytes > 0 &&
	       max_response_bytes <= SDP_CLIENT_MAX_RESPONSE_BYTES &&
	       timeout_ms > 0 && timeout_ms <= SDP_CLIENT_MAX_TIMEOUT_MS;
}

static uint16_t next_tid(struct sdp_client *client)
{
	uint16_t tid = client->tid_next++;

	if (client->tid_next == 0)
		client->tid_next = 1;
	return tid;
}

static void uuid_to_128(const uuid_t *input, uuid_t *output)
{
	static const uint8_t base[16] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
		0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb,
	};

	memset(output, 0, sizeof *output);
	if (input->type == SDP_UUID128) {
		*output = *input;
		return;
	}
	output->type = SDP_UUID128;
	memcpy(output->value.uuid128.data, base, sizeof base);
	if (input->type == SDP_UUID16) {
		uint16_t value = htons(input->value.uuid16);

		memcpy(output->value.uuid128.data + 2, &value, sizeof value);
	} else if (input->type == SDP_UUID32) {
		uint32_t value = htonl(input->value.uuid32);

		memcpy(output->value.uuid128.data, &value, sizeof value);
	}
}

static size_t put_sequence(uint8_t *out, size_t capacity,
			   const uint8_t *content, size_t length)
{
	size_t header;

	if (length <= 0xff)
		header = 2;
	else if (length <= 0xffff)
		header = 3;
	else
		return 0;
	if (capacity < header + length)
		return 0;
	if (header == 2) {
		out[0] = 0x35;
		out[1] = (uint8_t)length;
	} else {
		out[0] = 0x36;
		out[1] = (uint8_t)(length >> 8);
		out[2] = (uint8_t)length;
	}
	memcpy(out + header, content, length);
	return header + length;
}

static size_t build_attr_list(uint8_t *out, size_t capacity,
			      const uint16_t *attrs, size_t count)
{
	uint8_t content[SDP_MAX_WIRE_ATTRS * 3] = { 0 };
	size_t used = 0;

	for (size_t index = 0; index < count; index++) {
		content[used++] = 0x09;
		content[used++] = (uint8_t)(attrs[index] >> 8);
		content[used++] = (uint8_t)attrs[index];
	}
	return put_sequence(out, capacity, content, used);
}

static size_t build_search_request(struct sdp_client *client, uint8_t *out,
				   size_t capacity, uint16_t tid,
				   const uint8_t *cstate, uint8_t cstate_len)
{
	uint8_t uuid_content[SDP_CLIENT_MAX_UUIDS * 17] = { 0 };
	uint8_t pattern[2 + sizeof uuid_content] = { 0 };
	uint8_t attr_list[2 + SDP_MAX_WIRE_ATTRS * 3] = { 0 };
	size_t uuid_used = 0;
	size_t pattern_len;
	size_t attr_len;
	size_t parameter_len;
	size_t offset = 5;
	uint16_t max_attr = client->max_response_bytes > 0xffff ?
				    0xffff :
				    (uint16_t)client->max_response_bytes;

	if (max_attr < 7)
		max_attr = 7; /* normative minimum independent of the budget */

	for (size_t index = 0; index < client->uuid_count; index++) {
		uuid_t uuid128;

		uuid_to_128(&client->uuids[index], &uuid128);
		uuid_content[uuid_used++] = 0x1c;
		memcpy(uuid_content + uuid_used, uuid128.value.uuid128.data,
		       16);
		uuid_used += 16;
	}
	pattern_len =
		put_sequence(pattern, sizeof pattern, uuid_content, uuid_used);
	attr_len = build_attr_list(attr_list, sizeof attr_list, client->attrs,
				   client->attr_count);
	if (!pattern_len || !attr_len)
		return 0;
	parameter_len = pattern_len + 2 + attr_len + 1 + cstate_len;
	if (capacity < 5 + parameter_len)
		return 0;
	out[0] = SDP_PDU_SEARCH_ATTR_REQ;
	out[1] = (uint8_t)(tid >> 8);
	out[2] = (uint8_t)tid;
	out[3] = (uint8_t)(parameter_len >> 8);
	out[4] = (uint8_t)parameter_len;
	memcpy(out + offset, pattern, pattern_len);
	offset += pattern_len;
	out[offset++] = (uint8_t)(max_attr >> 8);
	out[offset++] = (uint8_t)max_attr;
	memcpy(out + offset, attr_list, attr_len);
	offset += attr_len;
	out[offset++] = cstate_len;
	if (cstate_len) {
		memcpy(out + offset, cstate, cstate_len);
		offset += cstate_len;
	}
	return offset;
}

static size_t build_attr_request(struct sdp_client *client, uint8_t *out,
				 size_t capacity, uint16_t tid,
				 const uint8_t *cstate, uint8_t cstate_len)
{
	uint8_t attr_list[2 + SDP_MAX_WIRE_ATTRS * 3] = { 0 };
	size_t attr_len;
	size_t parameter_len;
	size_t offset = 5;
	uint16_t max_attr = client->max_response_bytes > 0xffff ?
				    0xffff :
				    (uint16_t)client->max_response_bytes;

	if (max_attr < 7)
		max_attr = 7; /* normative minimum independent of the budget */

	attr_len = build_attr_list(attr_list, sizeof attr_list, client->attrs,
				   client->attr_count);
	if (!attr_len)
		return 0;
	parameter_len = 4 + 2 + attr_len + 1 + cstate_len;
	if (capacity < 5 + parameter_len)
		return 0;
	out[0] = SDP_PDU_ATTR_REQ;
	out[1] = (uint8_t)(tid >> 8);
	out[2] = (uint8_t)tid;
	out[3] = (uint8_t)(parameter_len >> 8);
	out[4] = (uint8_t)parameter_len;
	out[offset++] = (uint8_t)(client->handle >> 24);
	out[offset++] = (uint8_t)(client->handle >> 16);
	out[offset++] = (uint8_t)(client->handle >> 8);
	out[offset++] = (uint8_t)client->handle;
	out[offset++] = (uint8_t)(max_attr >> 8);
	out[offset++] = (uint8_t)max_attr;
	memcpy(out + offset, attr_list, attr_len);
	offset += attr_len;
	out[offset++] = cstate_len;
	if (cstate_len) {
		memcpy(out + offset, cstate, cstate_len);
		offset += cstate_len;
	}
	return offset;
}

static bool build_request(struct sdp_client *client, const uint8_t *cstate,
			  uint8_t cstate_len)
{
	uint16_t tid = next_tid(client);
	size_t length;

	client->tid = tid;
	length = client->is_attr ? build_attr_request(client, client->tx,
						      sizeof client->tx, tid,
						      cstate, cstate_len) :
				   build_search_request(client, client->tx,
							sizeof client->tx, tid,
							cstate, cstate_len);
	if (!length)
		return false;
	client->tx_length = length;
	client->tx_offset = 0;
	return true;
}

static bool set_nonblocking(int fd)
{
	int flags = fcntl(fd, F_GETFL, 0);

	if (flags < 0)
		return false;
	return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static bool adopted_fd_valid(int fd)
{
	int socket_type = 0;
	socklen_t length = sizeof socket_type;
	struct linger linger;

	if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &socket_type, &length) < 0)
		return false;
	if (socket_type != SOCK_SEQPACKET) {
		errno = EINVAL;
		return false;
	}
	length = sizeof linger;
	if (getsockopt(fd, SOL_SOCKET, SO_LINGER, &linger, &length) < 0)
		return false;
	if (linger.l_onoff && linger.l_linger > 0) {
		errno = EINVAL;
		return false;
	}
	return true;
}

static void close_client_fd(struct sdp_client *client)
{
	if (client->owns_fd && client->fd >= 0) {
		close(client->fd);
		client->fd = -1;
	}
}

static void fail_client(struct sdp_client *client, enum sdp_client_error error)
{
	client->error = error;
	client->state = SDP_CLIENT_FAILED;
	close_client_fd(client);
}

static sdp_client_t *allocate_client(void)
{
	struct sdp_client *client = calloc(1, sizeof *client);

	if (!client) {
		errno = ENOMEM;
		return NULL;
	}
	client->fd = -1;
	client->tid_next = 1;
	client->state = SDP_CLIENT_CONNECTING;
	return client;
}

static void free_client_raw(struct sdp_client *client)
{
	free(client->raw);
	client->raw = NULL;
	free(client->language);
	client->language = NULL;
	client->language_length = 0;
	client->language_capacity = 0;
}

static int open_peer_socket(const bdaddr_t *peer)
{
	struct sockaddr_l2 address;
	int fd = socket(AF_BLUETOOTH,
			SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC,
			BTPROTO_L2CAP);

	if (fd < 0)
		return -1;
	memset(&address, 0, sizeof address);
	address.l2_family = AF_BLUETOOTH;
	address.l2_psm = htobs(SDP_PSM);
	address.l2_bdaddr = *peer;
	address.l2_bdaddr_type = BDADDR_BREDR;
	if (connect(fd, (struct sockaddr *)&address, sizeof address) < 0 &&
	    errno != EINPROGRESS && errno != EAGAIN) {
		int saved = errno;

		close(fd);
		errno = saved;
		return -1;
	}
	return fd;
}

static sdp_client_t *begin_client(const bdaddr_t *peer, int fd, bool use_fd,
				  const uuid_t *uuids, size_t uuid_count,
				  const uint16_t *attrs, size_t attr_count,
				  size_t max_records, size_t max_response_bytes,
				  uint32_t timeout_ms, bool is_attr,
				  uint32_t handle, bool select_early)
{
	struct sdp_client *client;

	if (use_fd) {
		if (fd < 0) {
			errno = EINVAL;
			return NULL;
		}
		if (!adopted_fd_valid(fd))
			return NULL;
	} else if (!peer) {
		errno = EINVAL;
		return NULL;
	}
	if (!common_limits_valid(max_records, max_response_bytes, timeout_ms)) {
		errno = EINVAL;
		return NULL;
	}
	if (is_attr) {
		if (uuid_count != 0 || !attr_specs_valid(attrs, attr_count)) {
			errno = EINVAL;
			return NULL;
		}
	} else if (!uuid_set_valid(uuids, uuid_count) ||
		   !attr_specs_valid(attrs, attr_count) ||
		   !attr_exists(attrs, attr_count, 0x0000)) {
		errno = EINVAL;
		return NULL;
	}
	client = allocate_client();
	if (!client)
		return NULL;
	if (uuid_count)
		memcpy(client->uuids, uuids, uuid_count * sizeof *uuids);
	client->uuid_count = uuid_count;
	memcpy(client->attrs, attrs, attr_count * sizeof *attrs);
	client->attr_count = attr_count;
	client->language_added =
		language_base_needed(client->attrs, client->attr_count);
	if (client->language_added)
		client->attrs[client->attr_count++] = SDP_ATTR_LANGUAGE_BASE;
	qsort(client->attrs, client->attr_count, sizeof client->attrs[0],
	      compare_u16);
	client->is_attr = is_attr;
	client->handle = handle;
	client->select_early = select_early && !is_attr;
	client->max_records = max_records;
	client->max_response_bytes = max_response_bytes;
	client->timeout_ms = timeout_ms;
	client->raw = malloc(max_response_bytes);
	if (!client->raw) {
		free(client);
		errno = ENOMEM;
		return NULL;
	}
	int64_t now = monotonic_ms();

	if (now < 0) {
		free_client_raw(client);
		free(client);
		errno = EIO;
		return NULL;
	}
	client->deadline_ms = now + timeout_ms;
	if (!build_request(client, NULL, 0)) {
		free_client_raw(client);
		free(client);
		errno = EINVAL;
		return NULL;
	}
	if (use_fd) {
		if (!set_nonblocking(fd)) {
			free_client_raw(client);
			free(client);
			return NULL;
		}
		client->fd = fd;
		client->owns_fd = true;
		client->state = SDP_CLIENT_SENDING;
	} else {
		client->fd = open_peer_socket(peer);
		if (client->fd < 0) {
			client->error = errno == ENOMEM ?
						SDP_CLIENT_ERR_NO_MEMORY :
						SDP_CLIENT_ERR_CONNECT;
			client->state = SDP_CLIENT_FAILED;
			free_client_raw(client);
			return client;
		}
		client->owns_fd = true;
		client->state = SDP_CLIENT_CONNECTING;
	}
	return client;
}

sdp_client_t *sdp_client_begin_search(const bdaddr_t *peer, const uuid_t *uuids,
				      size_t uuid_count, const uint16_t *attrs,
				      size_t attr_count, size_t max_records,
				      size_t max_response_bytes,
				      uint32_t timeout_ms)
{
	return begin_client(peer, -1, false, uuids, uuid_count, attrs,
			    attr_count, max_records, max_response_bytes,
			    timeout_ms, false, 0, false);
}

sdp_client_t *sdp_client_begin_search_fd(int fd, const uuid_t *uuids,
					 size_t uuid_count,
					 const uint16_t *attrs,
					 size_t attr_count, size_t max_records,
					 size_t max_response_bytes,
					 uint32_t timeout_ms)
{
	return begin_client(NULL, fd, true, uuids, uuid_count, attrs,
			    attr_count, max_records, max_response_bytes,
			    timeout_ms, false, 0, false);
}

sdp_client_t *sdp_client_begin_select(const bdaddr_t *peer, const uuid_t *uuids,
				      size_t uuid_count, const uint16_t *attrs,
				      size_t attr_count, size_t max_records,
				      size_t max_response_bytes,
				      uint32_t timeout_ms)
{
	return begin_client(peer, -1, false, uuids, uuid_count, attrs,
			    attr_count, max_records, max_response_bytes,
			    timeout_ms, false, 0, true);
}

sdp_client_t *sdp_client_begin_select_fd(int fd, const uuid_t *uuids,
					 size_t uuid_count,
					 const uint16_t *attrs,
					 size_t attr_count, size_t max_records,
					 size_t max_response_bytes,
					 uint32_t timeout_ms)
{
	return begin_client(NULL, fd, true, uuids, uuid_count, attrs,
			    attr_count, max_records, max_response_bytes,
			    timeout_ms, false, 0, true);
}

sdp_client_t *sdp_client_begin_attr(const bdaddr_t *peer, uint32_t handle,
				    const uint16_t *attrs, size_t attr_count,
				    size_t max_response_bytes,
				    uint32_t timeout_ms)
{
	return begin_client(peer, -1, false, NULL, 0, attrs, attr_count, 1,
			    max_response_bytes, timeout_ms, true, handle,
			    false);
}

sdp_client_t *sdp_client_begin_attr_fd(int fd, uint32_t handle,
				       const uint16_t *attrs, size_t attr_count,
				       size_t max_response_bytes,
				       uint32_t timeout_ms)
{
	return begin_client(NULL, fd, true, NULL, 0, attrs, attr_count, 1,
			    max_response_bytes, timeout_ms, true, handle,
			    false);
}

static uint32_t read_be32(const uint8_t *data)
{
	return (uint32_t)data[0] << 24 | (uint32_t)data[1] << 16 |
	       (uint32_t)data[2] << 8 | data[3];
}

static uint16_t read_be16(const uint8_t *data)
{
	return (uint16_t)((uint16_t)data[0] << 8 | data[1]);
}

struct de_view {
	uint8_t type;
	uint8_t size_index;
	const uint8_t *value;
	size_t value_length;
	size_t header_length;
};

static bool descriptor_shape_valid(uint8_t type, uint8_t size_index)
{
	switch (type) {
	case SDP_DE_NIL:
		return size_index == 0;
	case SDP_DE_UINT:
	case SDP_DE_SINT:
		return size_index <= 4;
	case SDP_DE_UUID:
		return size_index == 1 || size_index == 2 || size_index == 4;
	case SDP_DE_TEXT:
	case SDP_DE_URL:
		return size_index == 5 || size_index == 6 || size_index == 7;
	case SDP_DE_BOOL:
		return size_index == 0;
	case SDP_DE_SEQ:
	case SDP_DE_ALT:
		return size_index == 5 || size_index == 6 || size_index == 7;
	default:
		return false;
	}
}

enum de_header_status {
	DE_HEADER_OK,
	DE_HEADER_INCOMPLETE,
	DE_HEADER_INVALID,
};

/*
 * Parses only the descriptor header. The value bytes are not required here,
 * so a selectService() fragment may end anywhere after a complete header.
 * Callers that need the whole value use the explicit range check below.
 */
static enum de_header_status
parse_de_header(const uint8_t *cursor, const uint8_t *end, struct de_view *view)
{
	uint8_t header;
	size_t header_length = 1;
	size_t value_length;

	if (cursor >= end)
		return DE_HEADER_INCOMPLETE;
	header = *cursor;
	view->type = header >> 3;
	view->size_index = header & 0x07;
	if (!descriptor_shape_valid(view->type, view->size_index))
		return DE_HEADER_INVALID;
	if (view->type == SDP_DE_NIL) {
		if (header != 0x00)
			return DE_HEADER_INVALID;
		value_length = 0;
		goto done;
	}
	switch (view->size_index) {
	case 0:
		value_length = 1;
		break;
	case 1:
		value_length = 2;
		break;
	case 2:
		value_length = 4;
		break;
	case 3:
		value_length = 8;
		break;
	case 4:
		value_length = 16;
		break;
	case 5:
		if (end - cursor < 2)
			return DE_HEADER_INCOMPLETE;
		value_length = cursor[1];
		header_length = 2;
		break;
	case 6:
		if (end - cursor < 3)
			return DE_HEADER_INCOMPLETE;
		value_length = read_be16(cursor + 1);
		header_length = 3;
		break;
	case 7:
		if (end - cursor < 5)
			return DE_HEADER_INCOMPLETE;
		value_length = read_be32(cursor + 1);
		header_length = 5;
		break;
	default:
		return DE_HEADER_INVALID;
	}
done:
	view->value = cursor + header_length;
	view->value_length = value_length;
	view->header_length = header_length;
	return DE_HEADER_OK;
}

static bool parse_de(const uint8_t *cursor, const uint8_t *end,
		     struct de_view *view)
{
	if (parse_de_header(cursor, end, view) != DE_HEADER_OK)
		return false;
	if (view->value_length > (size_t)(end - cursor) - view->header_length)
		return false;
	return true;
}

static uint64_t read_integer(const uint8_t *data, size_t length, bool *valid,
			     bool is_signed)
{
	uint64_t value = 0;

	*valid = length > 0 && length <= 8;
	if (!*valid)
		return 0;
	for (size_t index = 0; index < length; index++)
		value = value << 8 | data[index];
	if (is_signed && length < 8 && (data[0] & 0x80)) {
		uint64_t mask = ~0ULL << (length * 8);

		value |= mask;
	}
	return value;
}

static enum sdp_client_error add_value(struct sdp_client *client,
				       const uint8_t *raw,
				       const struct de_view *view, int depth,
				       uint16_t *value_index);

static enum sdp_client_error
add_children(struct sdp_client *client, const uint8_t *raw,
	     const uint8_t *cursor, const uint8_t *end, int depth,
	     uint16_t *first_child, uint16_t *child_count)
{
	uint16_t first = 0xffff;
	uint16_t previous = 0xffff;
	uint16_t direct = 0;

	while (cursor < end) {
		struct de_view child;
		enum sdp_client_error error;
		uint16_t child_index;

		if (!parse_de(cursor, end, &child))
			return SDP_CLIENT_ERR_PROTOCOL;
		error = add_value(client, raw, &child, depth + 1, &child_index);
		if (error != SDP_CLIENT_OK)
			return error;
		if (first == 0xffff)
			first = child_index;
		if (previous != 0xffff)
			client->result.values[previous].next_sibling =
				child_index;
		previous = child_index;
		direct++;
		cursor += child.header_length + child.value_length;
	}
	if (cursor != end)
		return SDP_CLIENT_ERR_PROTOCOL;
	if (previous != 0xffff)
		client->result.values[previous].next_sibling = 0xffff;
	*first_child = first;
	*child_count = direct;
	return SDP_CLIENT_OK;
}

static enum sdp_client_error add_value(struct sdp_client *client,
				       const uint8_t *raw,
				       const struct de_view *view, int depth,
				       uint16_t *value_index)
{
	struct sdp_client_value *value;

	if (depth > SDP_MAX_DEPTH)
		return SDP_CLIENT_ERR_PROTOCOL;
	if (client->result.value_count >= SDP_CLIENT_MAX_VALUES)
		return SDP_CLIENT_ERR_TOO_LARGE;
	*value_index = (uint16_t)client->result.value_count;
	value = &client->result.values[client->result.value_count++];
	memset(value, 0, sizeof *value);
	value->type = view->type;
	value->size_index = view->size_index;
	value->offset = (uint32_t)(view->value - raw);
	value->length = (uint32_t)view->value_length;
	value->first_child = 0xffff;
	value->child_count = 0;
	value->next_sibling = 0xffff;
	switch (view->type) {
	case SDP_DE_NIL:
		break;
	case SDP_DE_UINT:
	case SDP_DE_SINT:
		if (view->value_length != 1 && view->value_length != 2 &&
		    view->value_length != 4 && view->value_length != 8 &&
		    view->value_length != 16)
			return SDP_CLIENT_ERR_PROTOCOL;
		value->integer = read_integer(view->value, view->value_length,
					      &value->integer_valid,
					      view->type == SDP_DE_SINT);
		break;
	case SDP_DE_BOOL:
		if (view->value_length != 1)
			return SDP_CLIENT_ERR_PROTOCOL;
		value->boolean = view->value[0] != 0;
		break;
	case SDP_DE_UUID:
		if (view->value_length == 2) {
			sdp_uuid16_create(&value->uuid, read_be16(view->value));
		} else if (view->value_length == 4) {
			sdp_uuid32_create(&value->uuid, read_be32(view->value));
		} else if (view->value_length == 16) {
			sdp_uuid128_create(&value->uuid, view->value);
			sdp_uuid128_to_uuid(&value->uuid);
		} else {
			return SDP_CLIENT_ERR_PROTOCOL;
		}
		break;
	case SDP_DE_TEXT:
	case SDP_DE_URL:
		/* Any valid descriptor size, including STR32/URL32, is data. */
		break;
	case SDP_DE_SEQ:
	case SDP_DE_ALT:
		return add_children(client, raw, view->value,
				    view->value + view->value_length, depth,
				    &value->first_child, &value->child_count);
	default:
		return SDP_CLIENT_ERR_PROTOCOL;
	}
	return SDP_CLIENT_OK;
}

/*
 * Validates one LanguageBaseAttributeIDList and copies only the MIBenum/base
 * pairs used for text decoding. The SDP representation (sequence headers and
 * language IDs) stays out of the visible attr/value arrays and out of Java.
 * `record->language_length` is committed only after the whole list is valid.
 */
static enum sdp_client_error
parse_language_table(struct sdp_client *client, const struct de_view *list,
		     struct sdp_client_record *record)
{
	const uint8_t *cursor;
	const uint8_t *end;
	size_t items = 0;
	size_t triplets;
	size_t bytes;
	uint8_t *table;

	if (list->type != SDP_DE_SEQ)
		return SDP_CLIENT_ERR_PROTOCOL;
	cursor = list->value;
	end = list->value + list->value_length;
	while (cursor < end) {
		struct de_view item;

		if (!parse_de(cursor, end, &item) || item.type != SDP_DE_UINT ||
		    item.value_length != 2)
			return SDP_CLIENT_ERR_PROTOCOL;
		items++;
		cursor += item.header_length + item.value_length;
	}
	if (cursor != end || items == 0 || items % 3 != 0)
		return SDP_CLIENT_ERR_PROTOCOL;
	triplets = items / 3;
	if (triplets > UINT16_MAX / SDP_LANGUAGE_PAIR_BYTES)
		return SDP_CLIENT_ERR_TOO_LARGE;
	bytes = triplets * SDP_LANGUAGE_PAIR_BYTES;
	if (bytes > SIZE_MAX - client->language_length)
		return SDP_CLIENT_ERR_TOO_LARGE;
	size_t needed = client->language_length + bytes;

	if (needed > client->language_capacity) {
		uint8_t *grown = realloc(client->language, needed);

		if (!grown)
			return SDP_CLIENT_ERR_NO_MEMORY;
		client->language = grown;
		client->language_capacity = needed;
	}
	table = client->language + client->language_length;
	cursor = list->value;
	for (size_t index = 0; index < triplets; index++) {
		struct de_view language;
		struct de_view encoding;
		struct de_view base;
		uint16_t base_id;

		if (!parse_de(cursor, end, &language) ||
		    language.type != SDP_DE_UINT || language.value_length != 2)
			return SDP_CLIENT_ERR_PROTOCOL;
		cursor += language.header_length + language.value_length;
		if (!parse_de(cursor, end, &encoding) ||
		    encoding.type != SDP_DE_UINT || encoding.value_length != 2)
			return SDP_CLIENT_ERR_PROTOCOL;
		cursor += encoding.header_length + encoding.value_length;
		if (!parse_de(cursor, end, &base) || base.type != SDP_DE_UINT ||
		    base.value_length != 2)
			return SDP_CLIENT_ERR_PROTOCOL;
		cursor += base.header_length + base.value_length;
		base_id = read_be16(base.value);
		if (base_id < SDP_ATTR_LANGUAGE_MIN ||
		    base_id > SDP_ATTR_LANGUAGE_MAX)
			return SDP_CLIENT_ERR_PROTOCOL;
		if (index == 0 && base_id != SDP_ATTR_LANGUAGE_MIN)
			return SDP_CLIENT_ERR_PROTOCOL;
		table[index * SDP_LANGUAGE_PAIR_BYTES] = encoding.value[0];
		table[index * SDP_LANGUAGE_PAIR_BYTES + 1] = encoding.value[1];
		table[index * SDP_LANGUAGE_PAIR_BYTES + 2] = base.value[0];
		table[index * SDP_LANGUAGE_PAIR_BYTES + 3] = base.value[1];
	}
	if (cursor != end)
		return SDP_CLIENT_ERR_PROTOCOL;
	record->language_offset = (uint32_t)client->language_length;
	record->language_length = (uint16_t)bytes;
	client->language_length += bytes;
	return SDP_CLIENT_OK;
}

static bool attr_was_requested(const struct sdp_client *client, uint16_t id)
{
	for (size_t index = 0; index < client->attr_count; index++) {
		if (client->attrs[index] == id)
			return true;
	}
	return false;
}

static enum sdp_client_error
parse_attributes(struct sdp_client *client, struct sdp_client_record *record,
		 const uint8_t *raw, const uint8_t *cursor, const uint8_t *end,
		 bool expected_handle, uint32_t expected)
{
	record->attr_start = client->result.attr_count;
	record->attr_count = 0;
	record->handle_present = false;
	record->handle = 0;
	record->language_offset = 0;
	record->language_length = 0;
	bool previous_present = false;
	uint16_t previous_id = 0;
	while (cursor < end) {
		struct de_view id_view;
		struct de_view value_view;
		uint16_t value_index;
		uint16_t id;
		enum sdp_client_error error;

		if (!parse_de(cursor, end, &id_view) ||
		    id_view.type != SDP_DE_UINT || id_view.value_length != 2)
			return SDP_CLIENT_ERR_PROTOCOL;
		id = read_be16(id_view.value);
		cursor += id_view.header_length + id_view.value_length;
		if (!parse_de(cursor, end, &value_view))
			return SDP_CLIENT_ERR_PROTOCOL;
		if (previous_present && id <= previous_id)
			return SDP_CLIENT_ERR_PROTOCOL;
		previous_present = true;
		previous_id = id;
		if (!attr_was_requested(client, id))
			return SDP_CLIENT_ERR_PROTOCOL;
		if (id == SDP_ATTR_LANGUAGE_BASE) {
			error = parse_language_table(client, &value_view,
						     record);
			if (error != SDP_CLIENT_OK)
				return error;
			if (client->language_added) {
				cursor += value_view.header_length +
					  value_view.value_length;
				continue;
			}
		}
		if (client->result.attr_count >= SDP_CLIENT_MAX_RESULT_ATTRS)
			return SDP_CLIENT_ERR_TOO_LARGE;
		struct sdp_client_attr *attr =
			&client->result.attrs[client->result.attr_count++];

		attr->id = id;
		error = add_value(client, raw, &value_view, 0, &value_index);
		if (error != SDP_CLIENT_OK)
			return error;
		attr->value_index = value_index;
		record->attr_count++;
		if (id == 0x0000) {
			uint64_t handle;
			bool valid;

			if (value_view.type != SDP_DE_UINT ||
			    value_view.value_length != 4)
				return SDP_CLIENT_ERR_PROTOCOL;
			handle = read_integer(value_view.value, 4, &valid,
					      false);
			if (!valid || handle > 0xffffffffULL)
				return SDP_CLIENT_ERR_PROTOCOL;
			record->handle = (uint32_t)handle;
			record->handle_present = true;
			if (expected_handle && record->handle != expected)
				return SDP_CLIENT_ERR_PROTOCOL;
		}
		cursor += value_view.header_length + value_view.value_length;
	}
	if (cursor != end)
		return SDP_CLIENT_ERR_PROTOCOL;
	bool requested_handle = attr_was_requested(client, 0x0000);

	if (requested_handle && !record->handle_present)
		return SDP_CLIENT_ERR_PROTOCOL;
	if (!record->handle_present) {
		if (!client->is_attr)
			return SDP_CLIENT_ERR_PROTOCOL;
		record->handle = expected;
		record->handle_present = true;
	}
	return SDP_CLIENT_OK;
}

static enum sdp_client_error parse_attr_response(struct sdp_client *client)
{
	const uint8_t *raw = client->raw;
	size_t length = client->raw_length;
	struct sdp_client_record *record;

	if (client->result.record_count >= SDP_CLIENT_MAX_RECORDS)
		return SDP_CLIENT_ERR_TOO_LARGE;
	record = &client->result.records[client->result.record_count];
	memset(record, 0, sizeof *record);
	record->raw_offset = 0;
	record->raw_length = length;
	if (length == 0)
		return SDP_CLIENT_ERR_PROTOCOL;
	struct de_view sequence;

	if (!parse_de(raw, raw + length, &sequence) ||
	    sequence.type != SDP_DE_SEQ ||
	    sequence.header_length + sequence.value_length != length)
		return SDP_CLIENT_ERR_PROTOCOL;
	enum sdp_client_error error = parse_attributes(
		client, record, raw, sequence.value,
		sequence.value + sequence.value_length, true, client->handle);

	if (error != SDP_CLIENT_OK)
		return error;
	client->result.record_count = 1;
	return SDP_CLIENT_OK;
}

/*
 * Incremental selectService() record parser. It delivers at most one whole
 * record per call and leaves a split header/value in raw for the next call.
 * The result view contains only that record, not all earlier ones. Declared
 * lengths are compared with subtraction so a 32-bit size_t cannot wrap.
 */
static enum sdp_client_error parse_select_record(struct sdp_client *client,
						 bool final, bool *delivered)
{
	const uint8_t *raw = client->raw;
	size_t available;
	struct de_view outer;
	enum de_header_status status;

	*delivered = false;
	if (!client->select_list) {
		status = parse_de_header(raw, raw + client->raw_length, &outer);
		if (status == DE_HEADER_INCOMPLETE)
			return final ? SDP_CLIENT_ERR_PROTOCOL : SDP_CLIENT_OK;
		if (status != DE_HEADER_OK || outer.type != SDP_DE_SEQ)
			return SDP_CLIENT_ERR_PROTOCOL;
		client->select_list = true;
		client->select_offset = outer.header_length;
		client->select_length = outer.value_length;
		client->select_used = 0;
	}
	if (client->select_offset > client->raw_length)
		return SDP_CLIENT_ERR_PROTOCOL;
	available = client->raw_length - client->select_offset;
	if (available > client->select_length)
		return SDP_CLIENT_ERR_PROTOCOL;
	if (final && available != client->select_length)
		return SDP_CLIENT_ERR_PROTOCOL;
	if (client->select_used < client->select_length) {
		const uint8_t *cursor;
		struct de_view inner;
		size_t here;
		size_t record_length;
		struct sdp_client_record *record;
		enum sdp_client_error error;

		if (client->select_used > available)
			return SDP_CLIENT_ERR_PROTOCOL;
		cursor = raw + client->select_offset + client->select_used;
		here = client->raw_length - (size_t)(cursor - raw);
		status = parse_de_header(cursor, raw + client->raw_length,
					 &inner);
		if (status == DE_HEADER_INCOMPLETE)
			return final ? SDP_CLIENT_ERR_PROTOCOL : SDP_CLIENT_OK;
		if (status != DE_HEADER_OK || inner.type != SDP_DE_SEQ)
			return SDP_CLIENT_ERR_PROTOCOL;
		if (inner.value_length > here - inner.header_length)
			return final ? SDP_CLIENT_ERR_PROTOCOL : SDP_CLIENT_OK;
		record_length = inner.header_length + inner.value_length;
		if (record_length > client->select_length - client->select_used)
			return SDP_CLIENT_ERR_PROTOCOL;
		client->result.record_count = 0;
		client->result.attr_count = 0;
		client->result.value_count = 0;
		record = &client->result.records[0];
		memset(record, 0, sizeof *record);
		record->raw_offset = (size_t)(cursor - raw);
		record->raw_length = record_length;
		error = parse_attributes(client, record, raw, inner.value,
					 inner.value + inner.value_length,
					 false, 0);
		if (error != SDP_CLIENT_OK)
			return error;
		client->result.record_count = 1;
		client->select_used += record_length;
		*delivered = true;
		return SDP_CLIENT_OK;
	}
	return SDP_CLIENT_OK;
}

static enum sdp_client_error
parse_search_attr_response(struct sdp_client *client)
{
	const uint8_t *raw = client->raw;
	size_t length = client->raw_length;

	if (length == 0)
		return SDP_CLIENT_ERR_PROTOCOL;
	struct de_view outer;

	if (!parse_de(raw, raw + length, &outer) || outer.type != SDP_DE_SEQ ||
	    outer.header_length + outer.value_length != length)
		return SDP_CLIENT_ERR_PROTOCOL;
	const uint8_t *cursor = outer.value;
	const uint8_t *end = outer.value + outer.value_length;

	while (cursor < end) {
		struct de_view inner;

		if (client->result.record_count >= client->max_records ||
		    client->result.record_count >= SDP_CLIENT_MAX_RECORDS)
			return SDP_CLIENT_ERR_TOO_LARGE;
		if (!parse_de(cursor, end, &inner) || inner.type != SDP_DE_SEQ)
			return SDP_CLIENT_ERR_PROTOCOL;
		size_t raw_offset = (size_t)(cursor - raw);
		size_t raw_length = inner.header_length + inner.value_length;
		struct sdp_client_record *record =
			&client->result.records[client->result.record_count];

		memset(record, 0, sizeof *record);
		record->raw_offset = raw_offset;
		record->raw_length = raw_length;
		enum sdp_client_error error = parse_attributes(
			client, record, raw, inner.value,
			inner.value + inner.value_length, false, 0);

		if (error != SDP_CLIENT_OK)
			return error;
		client->result.record_count++;
		cursor += raw_length;
	}
	return cursor == end ? SDP_CLIENT_OK : SDP_CLIENT_ERR_PROTOCOL;
}

static void process_response(struct sdp_client *client, size_t length)
{
	uint8_t pdu_id;
	uint16_t tid;
	uint16_t parameter_length;
	const uint8_t *parameters;

	if (length < 5) {
		fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
		return;
	}
	pdu_id = client->rx[0];
	tid = read_be16(client->rx + 1);
	parameter_length = read_be16(client->rx + 3);
	parameters = client->rx + 5;
	if (parameter_length != length - 5) {
		fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
		return;
	}
	if (tid != client->tid) {
		fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
		return;
	}
	if (pdu_id == SDP_PDU_ERROR_RSP) {
		uint16_t code = 0;

		if (parameter_length < 2) {
			fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
			return;
		}
		code = read_be16(parameters);
		/*
		 * The Core definition for the ordinary defined codes is
		 * exactly the two-byte ErrorCode. Do not invent a rejection
		 * for a reserved code that may carry extra ErrorInfo.
		 */
		if (code >= 0x0001 && code <= 0x0006 && parameter_length != 2) {
			fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
			return;
		}
		client->sdp_status = code;
		fail_client(client, SDP_CLIENT_ERR_SDP);
		return;
	}
	if (pdu_id !=
	    (client->is_attr ? SDP_PDU_ATTR_RSP : SDP_PDU_SEARCH_ATTR_RSP)) {
		fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
		return;
	}
	if (parameter_length < 3) {
		fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
		return;
	}
	uint16_t list_length = read_be16(parameters);
	if ((size_t)list_length + 3 > parameter_length) {
		fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
		return;
	}
	uint8_t cstate_length = parameters[2 + list_length];
	if (cstate_length > SDP_CLIENT_MAX_CONTINUATION ||
	    (size_t)list_length + 3 + cstate_length != parameter_length) {
		fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
		return;
	}
	/*
	 * A legal empty list is the two-byte sequence 35 00, not zero bytes.
	 * Reject a zero-byte fragment, including a continuation fragment,
	 * before it is accumulated. A one-byte final remainder is accepted
	 * (BlueZ 5.88 can emit it), but a one-byte fragment with continuation
	 * is not a final remainder and is rejected.
	 */
	if (list_length == 0 || (list_length == 1 && cstate_length > 0)) {
		fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
		return;
	}
	if (list_length > client->max_response_bytes - client->raw_length) {
		fail_client(client, SDP_CLIENT_ERR_TOO_LARGE);
		return;
	}
	if (list_length)
		memcpy(client->raw + client->raw_length, parameters + 2,
		       list_length);
	client->raw_length += list_length;
	client->fragments++;
	if (cstate_length) {
		memcpy(client->cstate, parameters + 2 + list_length + 1,
		       cstate_length);
		client->cstate_len = cstate_length;
		if (client->select_early) {
			bool delivered;
			enum sdp_client_error early;

			client->result.pdu_id = pdu_id;
			client->result.status = 0;
			client->result.raw = client->raw;
			client->result.raw_length = client->raw_length;
			early = parse_select_record(client, false, &delivered);
			if (early != SDP_CLIENT_OK) {
				fail_client(client, early);
				return;
			}
			if (delivered) {
				client->state = SDP_CLIENT_DONE;
				return;
			}
			if (client->select_list &&
			    client->raw_length - client->select_offset ==
				    client->select_length) {
				fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
				return;
			}
		}
		if (client->fragments >= SDP_MAX_FRAGMENTS) {
			fail_client(client, SDP_CLIENT_ERR_TOO_LARGE);
			return;
		}
		if (!build_request(client, client->cstate, cstate_length)) {
			fail_client(client, SDP_CLIENT_ERR_TOO_LARGE);
			return;
		}
		client->state = SDP_CLIENT_SENDING;
		return;
	}
	client->result.pdu_id = pdu_id;
	client->result.status = 0;
	client->result.raw = client->raw;
	client->result.raw_length = client->raw_length;
	enum sdp_client_error error;

	if (client->select_early) {
		bool delivered;

		client->select_final = true;
		error = parse_select_record(client, true, &delivered);
		if (error == SDP_CLIENT_OK && !delivered) {
			if (client->select_used != client->select_length ||
			    client->raw_length - client->select_offset !=
				    client->select_length)
				error = SDP_CLIENT_ERR_PROTOCOL;
			else {
				client->result.record_count = 0;
				client->result.attr_count = 0;
				client->result.value_count = 0;
			}
		}
	} else {
		client->result.record_count = 0;
		client->result.attr_count = 0;
		client->result.value_count = 0;
		error = client->is_attr ? parse_attr_response(client) :
					  parse_search_attr_response(client);
	}
	if (error != SDP_CLIENT_OK) {
		fail_client(client, error);
		return;
	}
	client->result.language = client->language;
	client->result.language_length = client->language_length;
	client->cstate_len = 0;
	client->state = SDP_CLIENT_DONE;
	close_client_fd(client);
}

enum sdp_client_state sdp_client_finish(sdp_client_t *client)
{
	if (!client)
		return SDP_CLIENT_FAILED;
	if (client->state == SDP_CLIENT_DONE ||
	    client->state == SDP_CLIENT_FAILED ||
	    client->state == SDP_CLIENT_CANCELLED)
		return client->state;
	int64_t now = monotonic_ms();

	if (now < 0) {
		fail_client(client, SDP_CLIENT_ERR_TRANSPORT);
		return client->state;
	}
	if (now >= client->deadline_ms) {
		fail_client(client, SDP_CLIENT_ERR_TIMEOUT);
		return client->state;
	}
	if (client->state == SDP_CLIENT_CONNECTING) {
		struct pollfd descriptor = { .fd = client->fd,
					     .events = POLLOUT };
		int ready = poll(&descriptor, 1, 0);

		if (ready == 0)
			return client->state;
		if (ready < 0) {
			fail_client(client, SDP_CLIENT_ERR_TRANSPORT);
			return client->state;
		}
		if (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) {
			fail_client(client, SDP_CLIENT_ERR_CONNECT);
			return client->state;
		}
		int socket_error = 0;
		socklen_t error_length = sizeof socket_error;

		if (getsockopt(client->fd, SOL_SOCKET, SO_ERROR, &socket_error,
			       &error_length) < 0 ||
		    socket_error != 0) {
			fail_client(client, SDP_CLIENT_ERR_CONNECT);
			return client->state;
		}
		client->state = SDP_CLIENT_SENDING;
		return client->state;
	}
	if (client->state == SDP_CLIENT_SENDING) {
		struct pollfd descriptor = { .fd = client->fd,
					     .events = POLLOUT };
		int ready = poll(&descriptor, 1, 0);

		if (ready == 0)
			return client->state;
		if (ready < 0) {
			fail_client(client, SDP_CLIENT_ERR_TRANSPORT);
			return client->state;
		}
		size_t remaining = client->tx_length - client->tx_offset;
		ssize_t sent = send(client->fd, client->tx + client->tx_offset,
				    remaining, MSG_NOSIGNAL);
		if (sent == (ssize_t)remaining) {
			client->tx_offset = client->tx_length;
			client->state = SDP_CLIENT_RECEIVING;
			return client->state;
		}
		if (sent < 0 &&
		    (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
			return client->state;
		fail_client(client, SDP_CLIENT_ERR_TRANSPORT);
		return client->state;
	}
	if (client->state == SDP_CLIENT_RECEIVING) {
		struct pollfd descriptor = { .fd = client->fd,
					     .events = POLLIN };
		int ready = poll(&descriptor, 1, 0);

		if (ready == 0)
			return client->state;
		if (ready < 0) {
			fail_client(client, SDP_CLIENT_ERR_TRANSPORT);
			return client->state;
		}
		ssize_t received = recv(client->fd, client->rx,
					sizeof client->rx, MSG_TRUNC);
		if (received <= 0) {
			if (received < 0 &&
			    (errno == EAGAIN || errno == EWOULDBLOCK ||
			     errno == EINTR))
				return client->state;
			fail_client(client, SDP_CLIENT_ERR_TRANSPORT);
			return client->state;
		}
		if ((size_t)received > sizeof client->rx) {
			fail_client(client, SDP_CLIENT_ERR_TOO_LARGE);
			return client->state;
		}
		process_response(client, (size_t)received);
	}
	return client->state;
}

enum sdp_client_continue sdp_client_continue(sdp_client_t *client)
{
	bool delivered;
	bool outer_complete;
	enum sdp_client_error error;

	if (!client || !client->select_early ||
	    client->state != SDP_CLIENT_DONE)
		return SDP_CLIENT_CONTINUE_DONE;
	error = parse_select_record(client, client->select_final, &delivered);
	if (error != SDP_CLIENT_OK) {
		fail_client(client, error);
		return SDP_CLIENT_CONTINUE_FAILED;
	}
	if (delivered)
		return SDP_CLIENT_CONTINUE_BUFFERED;
	if (!client->select_list)
		outer_complete = false;
	else
		outer_complete = client->raw_length - client->select_offset ==
				 client->select_length;
	if (outer_complete) {
		if (client->cstate_len) {
			/*
			 * The peer declared the whole outer sequence and then
			 * echoed a continuation state. Java rejected every
			 * presented record, so appending past the declared end
			 * is a protocol error, not a clean completion.
			 */
			fail_client(client, SDP_CLIENT_ERR_PROTOCOL);
			return SDP_CLIENT_CONTINUE_FAILED;
		}
		return SDP_CLIENT_CONTINUE_DONE;
	}
	if (client->select_final || client->cstate_len == 0)
		return SDP_CLIENT_CONTINUE_DONE;
	if (client->fd < 0)
		return SDP_CLIENT_CONTINUE_DONE;
	if (client->fragments >= SDP_MAX_FRAGMENTS) {
		fail_client(client, SDP_CLIENT_ERR_TOO_LARGE);
		return SDP_CLIENT_CONTINUE_FAILED;
	}
	if (!build_request(client, client->cstate, client->cstate_len)) {
		fail_client(client, SDP_CLIENT_ERR_TOO_LARGE);
		return SDP_CLIENT_CONTINUE_FAILED;
	}
	client->state = SDP_CLIENT_SENDING;
	return SDP_CLIENT_CONTINUE_SENT;
}

enum sdp_client_state sdp_client_state(const sdp_client_t *client)
{
	return client ? client->state : SDP_CLIENT_FAILED;
}

enum sdp_client_error sdp_client_error(const sdp_client_t *client)
{
	return client ? client->error : SDP_CLIENT_ERR_ARGUMENT;
}

uint16_t sdp_client_sdp_status(const sdp_client_t *client)
{
	return client ? client->sdp_status : 0;
}

const struct sdp_client_result *sdp_client_result(const sdp_client_t *client)
{
	if (!client || client->state != SDP_CLIENT_DONE)
		return NULL;
	return &client->result;
}

int sdp_client_fd(const sdp_client_t *client)
{
	return client ? client->fd : -1;
}

void sdp_client_cancel(sdp_client_t *client)
{
	if (!client)
		return;
	if (client->state == SDP_CLIENT_DONE ||
	    client->state == SDP_CLIENT_FAILED ||
	    client->state == SDP_CLIENT_CANCELLED)
		return;
	close_client_fd(client);
	client->error = SDP_CLIENT_ERR_CANCELLED;
	client->state = SDP_CLIENT_CANCELLED;
}

void sdp_client_free(sdp_client_t *client)
{
	if (!client)
		return;
	close_client_fd(client);
	free_client_raw(client);
	free(client);
}

/*
 * phoneME KNI/SNI integration.
 *
 * Two slots share the reviewed non-blocking backend: one asynchronous
 * searchServices transaction and one synchronous populate/selectService
 * transaction. Both are driven by fplinux_pm_sdp_pump() from the existing
 * Bluetooth poller. KNI has no Java invocation API, so Java reads the
 * bounded result indexes through primitive accessors and frees the result
 * when its DataElement/ServiceRecord objects are complete.
 */

#define SDP_RESULT_ASYNC 1
#define SDP_RESULT_SYNC 2
#define SDP_WAIT_DESCRIPTOR FPLINUX_PM_SDP_WAIT_DESCRIPTOR
#define SDP_SEARCH_MAX_RECORDS 64
#define SDP_SEARCH_MAX_BYTES 65535
#define SDP_SEARCH_TIMEOUT_MS 15000

#define SDP_JAVA_COMPLETED 0x01
#define SDP_JAVA_TERMINATED 0x02
#define SDP_JAVA_ERROR 0x03
#define SDP_JAVA_NO_RECORDS 0x04
#define SDP_JAVA_NOT_REACHABLE 0x06

enum fplinux_sdp_status {
	FPLINUX_SDP_OK = 0,
	FPLINUX_SDP_BUSY = -1,
	FPLINUX_SDP_RADIO = -2,
	FPLINUX_SDP_INVALID = -3,
	FPLINUX_SDP_NOMEM = -4,
	FPLINUX_SDP_IO = -5,
	FPLINUX_SDP_NOT_FOUND = -6,
};

struct sdp_slot {
	sdp_client_t *client;
	bool active;
	bool result;
	int trans_id;
	enum fplinux_sdp_status status;
};

static struct sdp_slot async_slot;
static struct sdp_slot sync_slot;

static bool sdp_wait_native(void)
{
	return midp_thread_wait(AMS_SIGNAL, SDP_WAIT_DESCRIPTOR, NULL) >= 0;
}

static bool sdp_reentry(void)
{
	MidpReentryData *info = SNI_GetReentryData(NULL);

	return info && info->waitingFor == AMS_SIGNAL &&
	       info->descriptor == SDP_WAIT_DESCRIPTOR;
}

static const struct sdp_client_result *sdp_result_for(int handle)
{
	struct sdp_slot *slot;

	if (handle == SDP_RESULT_ASYNC)
		slot = &async_slot;
	else if (handle == SDP_RESULT_SYNC)
		slot = &sync_slot;
	else
		return NULL;
	if (!slot->result || !slot->client)
		return NULL;
	return sdp_client_result(slot->client);
}

static void sdp_slot_release(struct sdp_slot *slot)
{
	if (slot->client)
		sdp_client_free(slot->client);
	slot->client = NULL;
	slot->active = false;
	slot->result = false;
}

static int sdp_error_status(enum sdp_client_error error)
{
	switch (error) {
	case SDP_CLIENT_ERR_CONNECT:
	case SDP_CLIENT_ERR_TIMEOUT:
		return SDP_JAVA_NOT_REACHABLE;
	case SDP_CLIENT_ERR_CANCELLED:
		return SDP_JAVA_TERMINATED;
	case SDP_CLIENT_ERR_TRANSPORT:
	case SDP_CLIENT_ERR_SDP:
	case SDP_CLIENT_ERR_PROTOCOL:
	case SDP_CLIENT_ERR_TOO_LARGE:
	case SDP_CLIENT_ERR_NO_MEMORY:
	default:
		return SDP_JAVA_ERROR;
	}
}

static void sdp_async_terminal(int code)
{
	int trans_id = async_slot.trans_id;

	if (!fplinux_pm_bluetooth_queue_service(4, trans_id, 0, 0, code)) {
		sdp_slot_release(&async_slot);
		return;
	}
	sdp_slot_release(&async_slot);
}

static int sdp_terminal_status(enum sdp_client_error error,
			       enum sdp_client_state previous)
{
	if (error == SDP_CLIENT_ERR_TIMEOUT)
		return previous == SDP_CLIENT_CONNECTING ?
			       SDP_JAVA_NOT_REACHABLE :
			       SDP_JAVA_ERROR;
	return sdp_error_status(error);
}

static void sdp_async_finish(bool adapter_ready)
{
	enum sdp_client_state previous;
	enum sdp_client_state state;
	const struct sdp_client_result *result;

	if (!async_slot.active)
		return;
	if (!adapter_ready) {
		sdp_async_terminal(SDP_JAVA_NOT_REACHABLE);
		return;
	}
	previous = sdp_client_state(async_slot.client);
	state = sdp_client_finish(async_slot.client);
	if (state == SDP_CLIENT_DONE) {
		result = sdp_client_result(async_slot.client);
		if (result && result->record_count) {
			if (!fplinux_pm_bluetooth_queue_service(
				    3, async_slot.trans_id,
				    (int)result->record_count, SDP_RESULT_ASYNC,
				    0)) {
				fplinux_pm_bluetooth_drop_service_records(
					async_slot.trans_id);
				sdp_async_terminal(SDP_JAVA_ERROR);
				return;
			}
			if (!fplinux_pm_bluetooth_queue_service(
				    4, async_slot.trans_id, 0, 0,
				    SDP_JAVA_COMPLETED)) {
				fplinux_pm_bluetooth_drop_service_records(
					async_slot.trans_id);
				sdp_async_terminal(SDP_JAVA_ERROR);
				return;
			}
			async_slot.active = false;
			async_slot.result = true;
			return;
		}
		sdp_async_terminal(SDP_JAVA_NO_RECORDS);
	} else if (state == SDP_CLIENT_FAILED) {
		sdp_async_terminal(sdp_terminal_status(
			sdp_client_error(async_slot.client), previous));
	} else if (state == SDP_CLIENT_CANCELLED) {
		sdp_async_terminal(SDP_JAVA_TERMINATED);
	}
}

static void sdp_sync_finish(bool adapter_ready)
{
	enum sdp_client_state state;

	if (!sync_slot.active)
		return;
	if (!adapter_ready) {
		sync_slot.status = FPLINUX_SDP_RADIO;
		sdp_slot_release(&sync_slot);
		return;
	}
	state = sdp_client_finish(sync_slot.client);
	if (state == SDP_CLIENT_DONE) {
		sync_slot.active = false;
		sync_slot.result = true;
		sync_slot.status = FPLINUX_SDP_OK;
	} else if (state == SDP_CLIENT_FAILED) {
		switch (sdp_client_error(sync_slot.client)) {
		case SDP_CLIENT_ERR_SDP:
			sync_slot.status = FPLINUX_SDP_IO;
			break;
		case SDP_CLIENT_ERR_CANCELLED:
			sync_slot.status = FPLINUX_SDP_IO;
			break;
		case SDP_CLIENT_ERR_NO_MEMORY:
			sync_slot.status = FPLINUX_SDP_NOMEM;
			break;
		default:
			sync_slot.status = FPLINUX_SDP_IO;
			break;
		}
		sdp_slot_release(&sync_slot);
	} else if (state == SDP_CLIENT_CANCELLED) {
		sync_slot.status = FPLINUX_SDP_IO;
		sdp_slot_release(&sync_slot);
	}
}

void fplinux_pm_sdp_pump(bool adapter_ready)
{
	static bool pumping;

	if (pumping)
		return;
	pumping = true;
	sdp_async_finish(adapter_ready);
	sdp_sync_finish(adapter_ready);
	pumping = false;
}

bool fplinux_pm_sdp_pending(void)
{
	return async_slot.active || async_slot.result || sync_slot.active ||
	       sync_slot.result;
}

bool fplinux_pm_sdp_event_pending(void)
{
	return async_slot.active || async_slot.result;
}

void fplinux_pm_sdp_reset(void)
{
	sdp_slot_release(&async_slot);
	sdp_slot_release(&sync_slot);
	fplinux_pm_bluetooth_drop_service_events();
}

static bool sdp_parse_uuids(jobject array, jobject item, uuid_t *uuids,
			    size_t *count)
{
	int length;
	int index;

	if (KNI_IsNullHandle(array))
		return false;
	length = KNI_GetArrayLength(array);
	if (length < 1 || (size_t)length > SDP_CLIENT_MAX_UUIDS)
		return false;
	for (index = 0; index < length; index++) {
		uint8_t bytes[16];
		int size;

		KNI_GetObjectArrayElement(array, index, item);
		if (KNI_IsNullHandle(item))
			return false;
		size = KNI_GetArrayLength(item);
		if (size != 2 && size != 4 && size != 16)
			return false;
		KNI_GetRawArrayRegion(item, 0, size, (jbyte *)bytes);
		if (size == 2) {
			sdp_uuid16_create(&uuids[index],
					  (uint16_t)((bytes[0] << 8) |
						     bytes[1]));
		} else if (size == 4) {
			uint32_t value = ((uint32_t)bytes[0] << 24) |
					 ((uint32_t)bytes[1] << 16) |
					 ((uint32_t)bytes[2] << 8) | bytes[3];

			sdp_uuid32_create(&uuids[index], value);
		} else {
			sdp_uuid128_create(&uuids[index], bytes);
		}
	}
	*count = (size_t)length;
	return true;
}

static bool sdp_parse_attrs(jobject array, uint16_t *attrs, size_t *count)
{
	int length;
	int index;

	if (KNI_IsNullHandle(array))
		return false;
	length = KNI_GetArrayLength(array);
	if (length < 1 || (size_t)length > SDP_CLIENT_MAX_REQUEST_ATTRS)
		return false;
	for (index = 0; index < length; index++) {
		int value = KNI_GetIntArrayElement(array, index);

		if (value < 0 || value > 0xffff)
			return false;
		attrs[index] = (uint16_t)value;
	}
	*count = (size_t)length;
	return true;
}

static int sdp_hex_digit(char value)
{
	if (value >= '0' && value <= '9')
		return value - '0';
	if (value >= 'a' && value <= 'f')
		return value - 'a' + 10;
	if (value >= 'A' && value <= 'F')
		return value - 'A' + 10;
	return -1;
}

static bool sdp_parse_address(jobject text, bdaddr_t *peer)
{
	char address[32];
	size_t length;

	if (!fplinux_pm_network_string(text, address, sizeof(address)))
		return false;
	length = strlen(address);
	if (length != 12)
		return false;
	for (size_t i = 0; i < 6; i++) {
		int high = sdp_hex_digit(address[i * 2]);
		int low = sdp_hex_digit(address[i * 2 + 1]);

		if (high < 0 || low < 0)
			return false;
		peer->b[5 - i] = (uint8_t)((high << 4) | low);
	}
	return true;
}

static int sdp_transport_ready(void)
{
	switch (fplinux_pm_bluetooth_transport_state()) {
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_READY:
		return FPLINUX_SDP_OK;
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_PENDING:
		return FPLINUX_SDP_RADIO;
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_FAILED:
		return FPLINUX_SDP_NOMEM;
	default:
		return FPLINUX_SDP_RADIO;
	}
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceSearch0(void)
{
	bdaddr_t peer;
	uuid_t uuids[SDP_CLIENT_MAX_UUIDS];
	uint16_t attrs[SDP_CLIENT_MAX_REQUEST_ATTRS];
	size_t uuid_count = 0;
	size_t attr_count = 0;
	int trans_id = KNI_GetParameterAsInt(4);
	int status;
	bool valid;
	sdp_client_t *client;

	KNI_StartHandles(4);
	KNI_DeclareHandle(address);
	KNI_DeclareHandle(uuids_handle);
	KNI_DeclareHandle(attrs_handle);
	KNI_DeclareHandle(item);
	KNI_GetParameterAsObject(1, address);
	KNI_GetParameterAsObject(2, uuids_handle);
	KNI_GetParameterAsObject(3, attrs_handle);
	valid = sdp_parse_address(address, &peer) &&
		sdp_parse_uuids(uuids_handle, item, uuids, &uuid_count) &&
		sdp_parse_attrs(attrs_handle, attrs, &attr_count);
	KNI_EndHandles();
	if (!valid)
		KNI_ReturnInt(FPLINUX_SDP_INVALID);
	if (async_slot.active || async_slot.result)
		KNI_ReturnInt(FPLINUX_SDP_BUSY);
	status = sdp_transport_ready();
	if (status != FPLINUX_SDP_OK)
		KNI_ReturnInt(status);
	client = sdp_client_begin_search(&peer, uuids, uuid_count, attrs,
					 attr_count, SDP_SEARCH_MAX_RECORDS,
					 SDP_SEARCH_MAX_BYTES,
					 SDP_SEARCH_TIMEOUT_MS);
	if (!client)
		KNI_ReturnInt(errno == ENOMEM ? FPLINUX_SDP_NOMEM :
						FPLINUX_SDP_IO);
	async_slot.client = client;
	async_slot.active = true;
	async_slot.result = false;
	async_slot.trans_id = trans_id;
	async_slot.status = FPLINUX_SDP_OK;
	KNI_ReturnInt(FPLINUX_SDP_OK);
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceCancel0(void)
{
	int trans_id = KNI_GetParameterAsInt(1);

	if (!async_slot.active || async_slot.trans_id != trans_id) {
		KNI_ReturnBoolean(KNI_FALSE);
	}
	sdp_client_cancel(async_slot.client);
	sdp_slot_release(&async_slot);
	fplinux_pm_bluetooth_drop_service_records(trans_id);
	if (!fplinux_pm_bluetooth_queue_service(4, trans_id, 0, 0,
						SDP_JAVA_TERMINATED)) {
		KNI_ReturnBoolean(KNI_FALSE);
	}
	KNI_ReturnBoolean(KNI_TRUE);
}

static int sdp_sync_wait(void)
{
	if (!sync_slot.active)
		return sync_slot.result ? SDP_RESULT_SYNC : sync_slot.status;
	if (!sdp_wait_native()) {
		sync_slot.status = FPLINUX_SDP_NOMEM;
		sdp_slot_release(&sync_slot);
		return FPLINUX_SDP_NOMEM;
	}
	return 0;
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_servicePopulate0(void)
{
	bdaddr_t peer;
	uint16_t attrs[SDP_CLIENT_MAX_REQUEST_ATTRS];
	size_t attr_count = 0;
	int handle;
	int status;
	bool valid;
	sdp_client_t *client;

	if (sdp_reentry())
		KNI_ReturnInt(sdp_sync_wait());
	if (sync_slot.active || sync_slot.result)
		KNI_ReturnInt(FPLINUX_SDP_BUSY);
	handle = KNI_GetParameterAsInt(2);
	KNI_StartHandles(3);
	KNI_DeclareHandle(address);
	KNI_DeclareHandle(attrs_handle);
	KNI_GetParameterAsObject(1, address);
	KNI_GetParameterAsObject(3, attrs_handle);
	valid = sdp_parse_address(address, &peer) &&
		sdp_parse_attrs(attrs_handle, attrs, &attr_count);
	KNI_EndHandles();
	if (!valid)
		KNI_ReturnInt(FPLINUX_SDP_INVALID);
	status = sdp_transport_ready();
	if (status != FPLINUX_SDP_OK)
		KNI_ReturnInt(status);
	client = sdp_client_begin_attr(&peer, (uint32_t)handle, attrs,
				       attr_count, SDP_SEARCH_MAX_BYTES,
				       SDP_SEARCH_TIMEOUT_MS);
	if (!client)
		KNI_ReturnInt(errno == ENOMEM ? FPLINUX_SDP_NOMEM :
						FPLINUX_SDP_IO);
	sync_slot.client = client;
	sync_slot.active = true;
	sync_slot.result = false;
	sync_slot.trans_id = 0;
	sync_slot.status = FPLINUX_SDP_OK;
	KNI_ReturnInt(sdp_sync_wait());
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceSelectSync0(void)
{
	bdaddr_t peer;
	uuid_t uuids[SDP_CLIENT_MAX_UUIDS];
	uint16_t attrs[SDP_CLIENT_MAX_REQUEST_ATTRS];
	size_t uuid_count = 0;
	size_t attr_count = 0;
	int status;
	bool valid;
	sdp_client_t *client;

	if (sdp_reentry())
		KNI_ReturnInt(sdp_sync_wait());
	if (sync_slot.active || sync_slot.result)
		KNI_ReturnInt(FPLINUX_SDP_BUSY);
	KNI_StartHandles(4);
	KNI_DeclareHandle(address);
	KNI_DeclareHandle(uuids_handle);
	KNI_DeclareHandle(attrs_handle);
	KNI_DeclareHandle(item);
	KNI_GetParameterAsObject(1, address);
	KNI_GetParameterAsObject(2, uuids_handle);
	KNI_GetParameterAsObject(3, attrs_handle);
	valid = sdp_parse_address(address, &peer) &&
		sdp_parse_uuids(uuids_handle, item, uuids, &uuid_count) &&
		sdp_parse_attrs(attrs_handle, attrs, &attr_count);
	KNI_EndHandles();
	if (!valid)
		KNI_ReturnInt(FPLINUX_SDP_INVALID);
	status = sdp_transport_ready();
	if (status != FPLINUX_SDP_OK)
		KNI_ReturnInt(status);
	client = sdp_client_begin_select(&peer, uuids, uuid_count, attrs,
					 attr_count, SDP_SEARCH_MAX_RECORDS,
					 SDP_SEARCH_MAX_BYTES,
					 SDP_SEARCH_TIMEOUT_MS);
	if (!client)
		KNI_ReturnInt(errno == ENOMEM ? FPLINUX_SDP_NOMEM :
						FPLINUX_SDP_IO);
	sync_slot.client = client;
	sync_slot.active = true;
	sync_slot.result = false;
	sync_slot.trans_id = 0;
	sync_slot.status = FPLINUX_SDP_OK;
	KNI_ReturnInt(sdp_sync_wait());
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceSelectContinue0(void)
{
	int handle;

	if (sdp_reentry())
		KNI_ReturnInt(sdp_sync_wait());
	handle = KNI_GetParameterAsInt(1);
	if (handle != SDP_RESULT_SYNC || !sync_slot.result || !sync_slot.client)
		KNI_ReturnInt(FPLINUX_SDP_NOT_FOUND);
	switch (sdp_client_continue(sync_slot.client)) {
	case SDP_CLIENT_CONTINUE_BUFFERED:
		KNI_ReturnInt(SDP_RESULT_SYNC);
	case SDP_CLIENT_CONTINUE_SENT:
		sync_slot.active = true;
		sync_slot.result = false;
		sync_slot.status = FPLINUX_SDP_OK;
		KNI_ReturnInt(sdp_sync_wait());
	case SDP_CLIENT_CONTINUE_DONE:
		KNI_ReturnInt(FPLINUX_SDP_NOT_FOUND);
	case SDP_CLIENT_CONTINUE_FAILED:
	default:
		sync_slot.status = FPLINUX_SDP_IO;
		sdp_slot_release(&sync_slot);
		KNI_ReturnInt(FPLINUX_SDP_IO);
	}
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceResultFree0(void)
{
	int handle = KNI_GetParameterAsInt(1);
	struct sdp_slot *slot;

	if (handle == SDP_RESULT_ASYNC)
		slot = &async_slot;
	else if (handle == SDP_RESULT_SYNC)
		slot = &sync_slot;
	else
		KNI_ReturnBoolean(KNI_FALSE);
	if (!slot->result || !slot->client)
		KNI_ReturnBoolean(KNI_FALSE);
	sdp_slot_release(slot);
	KNI_ReturnBoolean(KNI_TRUE);
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceResultRaw0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));

	KNI_StartHandles(1);
	KNI_DeclareHandle(array);
	if (result && result->raw_length) {
		SNI_NewArray(SNI_BYTE_ARRAY, result->raw_length, array);
		if (KNI_IsNullHandle(array)) {
			KNI_ThrowNew("java/lang/OutOfMemoryError", NULL);
		} else {
			KNI_SetRawArrayRegion(array, 0, result->raw_length,
					      (const jbyte *)result->raw);
		}
	}
	KNI_EndHandlesAndReturnObject(array);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceRecordCount0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));

	KNI_ReturnInt(result ? (int)result->record_count : 0);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceRecordHandle0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->record_count)
		KNI_ReturnInt(0);
	KNI_ReturnInt((int)result->records[index].handle);
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceRecordHandlePresent0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	KNI_ReturnBoolean(
		result && index >= 0 && (size_t)index < result->record_count &&
				result->records[index].handle_present ?
			KNI_TRUE :
			KNI_FALSE);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceRecordAttrStart0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->record_count)
		KNI_ReturnInt(0);
	KNI_ReturnInt((int)result->records[index].attr_start);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceRecordAttrCount0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->record_count)
		KNI_ReturnInt(0);
	KNI_ReturnInt((int)result->records[index].attr_count);
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceRecordLanguage0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);
	size_t length = 0;
	size_t offset = 0;

	KNI_StartHandles(1);
	KNI_DeclareHandle(array);
	if (result && index >= 0 && (size_t)index < result->record_count) {
		length = result->records[index].language_length;
		offset = result->records[index].language_offset;
	}
	if (result && length && result->language &&
	    offset <= result->language_length &&
	    length <= result->language_length - offset) {
		SNI_NewArray(SNI_BYTE_ARRAY, length, array);
		if (KNI_IsNullHandle(array)) {
			KNI_ThrowNew("java/lang/OutOfMemoryError", NULL);
		} else {
			KNI_SetRawArrayRegion(
				array, 0, length,
				(const jbyte *)(result->language + offset));
		}
	}
	KNI_EndHandlesAndReturnObject(array);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceAttrCount0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));

	KNI_ReturnInt(result ? (int)result->attr_count : 0);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceAttrId0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->attr_count)
		KNI_ReturnInt(0);
	KNI_ReturnInt(result->attrs[index].id);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceAttrValueIndex0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->attr_count)
		KNI_ReturnInt(0);
	KNI_ReturnInt(result->attrs[index].value_index);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceValueCount0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));

	KNI_ReturnInt(result ? (int)result->value_count : 0);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceValueType0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->value_count)
		KNI_ReturnInt(0);
	KNI_ReturnInt(result->values[index].type);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceValueSize0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->value_count)
		KNI_ReturnInt(0);
	KNI_ReturnInt(result->values[index].size_index);
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceValueIntegerValid0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	KNI_ReturnBoolean(result && index >= 0 &&
					  (size_t)index < result->value_count &&
					  result->values[index].integer_valid ?
				  KNI_TRUE :
				  KNI_FALSE);
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceValueBoolean0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	KNI_ReturnBoolean(result && index >= 0 &&
					  (size_t)index < result->value_count &&
					  result->values[index].boolean ?
				  KNI_TRUE :
				  KNI_FALSE);
}

KNIEXPORT KNI_RETURNTYPE_LONG
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceValueInteger0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->value_count)
		KNI_ReturnLong(0);
	KNI_ReturnLong((jlong)result->values[index].integer);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceValueOffset0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->value_count)
		KNI_ReturnInt(0);
	KNI_ReturnInt((int)result->values[index].offset);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceValueLength0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->value_count)
		KNI_ReturnInt(0);
	KNI_ReturnInt((int)result->values[index].length);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceValueFirstChild0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->value_count)
		KNI_ReturnInt(0xffff);
	KNI_ReturnInt(result->values[index].first_child);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceValueChildCount0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->value_count)
		KNI_ReturnInt(0);
	KNI_ReturnInt(result->values[index].child_count);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_org_fplinux_phoneme_bluetooth_Bluetooth_serviceValueNextSibling0(void)
{
	const struct sdp_client_result *result =
		sdp_result_for(KNI_GetParameterAsInt(1));
	int index = KNI_GetParameterAsInt(2);

	if (!result || index < 0 || (size_t)index >= result->value_count)
		KNI_ReturnInt(0xffff);
	KNI_ReturnInt(result->values[index].next_sibling);
}
