/* SPDX-License-Identifier: 0BSD */
enum wps_result {
	WPS_OK = 0,
	WPS_SEND_ERROR = 2,
	WPS_INVALID_PARAM = 3,
	WPS_INVALID_HEADER = 4,
	WPS_INVALID_CHANNEL = 5,
	WPS_INVALID_REQUEST = 6,
	WPS_INVALID_SEQUENCE = 7,
	WPS_INVALID_PROFILE = 8,
	WPS_INACTIVE_CHANNEL = 9,
	WPS_NO_RESOURCE = 11,
	WPS_ACCESS_DENIED = 12,
	WPS_PENDING = 13,
	WPS_TOO_LARGE = 17,
	WPS_UNSUPPORTED = 18,
	WPS_DNS_ERROR = 19,
	WPS_NOT_READY = 21,
	WPS_NO_CONTEXT = 22,
	WPS_NOT_REGISTERED = 23,
};

enum wps_option {
	WPS_ALWAYS_CACHE = 0x00000004,
	WPS_CACHE_ONLY = 0x00000008,
	WPS_STALE_CACHE = 0x00000010,
	WPS_NO_SERVER_AUTH = 0x00008000,
	WPS_NO_PROXY_AUTH = 0x00010000,
	WPS_NO_REDIRECT = 0x00020000,
};

struct sdk_wps_request {
	uint32_t url_bytes, url, header_bytes, headers;
	uint32_t body_bytes, body, entries, content;
};
_Static_assert(sizeof(struct sdk_wps_request) == 32, "WPS request ABI");

struct wps_callback {
	uintptr_t callback;
	uint32_t arguments[3];
};

static struct {
	bool registered;
	uint8_t apn, channel;
	uintptr_t set, unset, release, termination, response, read, cancel,
		status;
	char proxy[32], proxy_user[41], proxy_password[41];
	char server_user[129], server_password[129];
	char headers[MRE_HTTP_REQUEST_HEADERS];
	uint32_t header_bytes;
	struct wps_callback callbacks[8];
	unsigned queued;
} https;

static void https_queue(uintptr_t callback, uint32_t first, uint32_t second,
			uint32_t third)
{
	if (callback)
		https.callbacks[https.queued++] = (struct wps_callback){
			.callback = callback,
			.arguments = { first, second, third },
		};
}

static bool https_callbacks_pending(void)
{
	return https.queued != 0;
}

static void https_dispatch_callbacks(void)
{
	unsigned queued = https.queued;
	while (queued-- && https.queued && !app.exited) {
		struct wps_callback event = https.callbacks[0];
		--https.queued;
		memmove(&https.callbacks[0], &https.callbacks[1],
			https.queued * sizeof(https.callbacks[0]));
		callback_call(event.callback, event.arguments[0],
			      event.arguments[1], event.arguments[2], 0);
	}
}

int32_t MRE_ABI host_https_is_supported(void)
{
	check_guest_api_stack();
	return http_available() && (app.shared->http_available &
				    MRE_HTTPS_AVAILABLE) ?
		       0 :
		       1;
}

uint8_t MRE_ABI host_https_register(int32_t apn, uintptr_t set, uintptr_t unset,
				    uintptr_t release, uintptr_t termination,
				    uintptr_t response, uintptr_t read,
				    uintptr_t cancel, uintptr_t status)
{
	check_guest_api_stack();
	if (!http_available())
		return WPS_NOT_READY;
	if (https.channel || https.queued == 8)
		return WPS_PENDING;
	if (apn < 1 || apn > 3)
		return WPS_INVALID_PARAM;
	const uintptr_t callbacks[] = { set,	  unset, release, termination,
					response, read,	 cancel,  status };
	for (size_t i = 0; i < sizeof(callbacks) / sizeof(callbacks[0]); ++i)
		if (callbacks[i] && !guest_code(callbacks[i]))
			return WPS_INVALID_PARAM;
	https.registered = true;
	https.apn = (uint8_t)apn;
	https.set = set;
	https.unset = unset;
	https.release = release;
	https.termination = termination;
	https.response = response;
	https.read = read;
	https.cancel = cancel;
	https.status = status;
	return WPS_OK;
}

static bool https_copy_text(char *out, size_t capacity,
			    const unsigned char *guest, uint32_t bytes)
{
	if (bytes >= capacity || (bytes && !guest_data(guest, bytes, PF_R)))
		return false;
	if (bytes) {
		if (guest[bytes - 1] == 0)
			--bytes;
		if (memchr(guest, 0, bytes))
			return false;
		memcpy(out, guest, bytes);
	}
	out[bytes] = 0;
	return true;
}

static bool https_copy_headers(char *out, const unsigned char *source,
			       uint32_t *total, uint32_t bytes)
{
	if (bytes > MRE_HTTP_REQUEST_HEADERS - *total ||
	    (bytes && !guest_data(source, bytes, PF_R)))
		return false;
	if (!bytes)
		return true;
	if (source[bytes - 1] == 0)
		--bytes;
	if (memchr(source, 0, bytes))
		return false;
	while (bytes >= 4 && !memcmp(source + bytes - 4, "\r\n\r\n", 4))
		bytes -= 2;
	if (!bytes)
		return true;
	bool add_newline = source[bytes - 1] != '\n';
	if (add_newline && bytes + 2 > MRE_HTTP_REQUEST_HEADERS - *total)
		return false;
	memcpy(out + *total, source, bytes);
	*total += bytes;
	if (add_newline) {
		memcpy(out + *total, "\r\n", 2);
		*total += 2;
	}
	return true;
}

uint8_t MRE_ABI host_https_set_channel(
	uint16_t request_id, uint8_t use_proxy, const unsigned char *proxy_ip,
	uint16_t proxy_port, const unsigned char *username,
	uint8_t username_bytes, const unsigned char *password,
	uint8_t password_bytes, const unsigned char *server_user,
	uint8_t server_user_bytes, const unsigned char *server_password,
	uint8_t server_password_bytes, uint32_t header_bytes,
	const unsigned char *headers)
{
	check_guest_api_stack();
	if (!https.registered)
		return WPS_NOT_REGISTERED;
	if (https.channel || https.queued == 8)
		return WPS_PENDING;
	if (use_proxy > 1 || (use_proxy && !guest_data(proxy_ip, 4, PF_R)))
		return WPS_INVALID_PARAM;
	if (!use_proxy && https.apn == 2) {
		https_queue(https.set, request_id, 0, WPS_INVALID_PROFILE);
		return WPS_OK;
	}
	if (use_proxy &&
	    !(proxy_ip[0] | proxy_ip[1] | proxy_ip[2] | proxy_ip[3]))
		return WPS_INVALID_PARAM;
	https.header_bytes = 0;
	https.proxy[0] = 0;
	if ((use_proxy &&
	     (!https_copy_text(https.proxy_user, sizeof(https.proxy_user),
			       username, username_bytes) ||
	      !https_copy_text(https.proxy_password,
			       sizeof(https.proxy_password), password,
			       password_bytes))) ||
	    !https_copy_text(https.server_user, sizeof(https.server_user),
			     server_user, server_user_bytes) ||
	    !https_copy_text(https.server_password,
			     sizeof(https.server_password), server_password,
			     server_password_bytes))
		return WPS_INVALID_PARAM;
	if (!https_copy_headers(https.headers, headers, &https.header_bytes,
				header_bytes))
		return WPS_INVALID_HEADER;
	if (use_proxy)
		snprintf(https.proxy, sizeof(https.proxy), "%u.%u.%u.%u:%u",
			 proxy_ip[0], proxy_ip[1], proxy_ip[2], proxy_ip[3],
			 proxy_port ? proxy_port : 8080U);
	else
		https.proxy_user[0] = https.proxy_password[0] = 0;
	https.channel = 1;
	https_queue(https.set, request_id, https.channel, WPS_OK);
	return WPS_OK;
}

uint8_t MRE_ABI host_https_unset_channel(uint8_t channel)
{
	check_guest_api_stack();
	if (!https.registered)
		return WPS_NOT_REGISTERED;
	if (!channel || channel != https.channel)
		return WPS_INVALID_CHANNEL;
	if (https.queued > 6)
		return WPS_PENDING;
	bool released = false;
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i) {
		struct native_http_slot *slot = &http_slots[i];
		if (slot->handle && slot->kind == HTTP_CHANNEL) {
			http_cancel(slot);
			released = true;
		}
	}
	https.channel = 0;
	if (released)
		https_queue(https.release, WPS_OK, 0, 0);
	https_queue(https.unset, channel, WPS_OK, 0);
	return WPS_OK;
}

static uint8_t https_method(uint8_t method)
{
	switch (method) {
	case 0x40:
		return 1;
	case 0x60:
		return 2;
	case 0x42:
		return 3;
	case 0x61:
		return 4;
	case 0x43:
		return 5;
	default:
		return 0;
	}
}

static uint8_t https_submit(uint16_t id, uint8_t method, uint32_t option,
			    uint8_t reply_type, uint32_t reply_size, bool more,
			    uint32_t url_bytes, const unsigned char *url,
			    uint32_t header_bytes, const unsigned char *headers,
			    uint32_t body_bytes, const unsigned char *body,
			    uintptr_t post)
{
	if (!https.registered)
		return WPS_NOT_REGISTERED;
	if (!https.channel)
		return WPS_INACTIVE_CHANNEL;
	uint8_t wire_method = https_method(method);
	if (!wire_method || reply_type ||
	    (option & (WPS_CACHE_ONLY | WPS_ALWAYS_CACHE | WPS_STALE_CACHE)))
		return WPS_UNSUPPORTED;
	if (http_find_request(HTTP_CHANNEL, id))
		return WPS_PENDING;
	if (!https.response || (more && !guest_code(post)) ||
	    (body_bytes && !guest_data(body, body_bytes, PF_R)))
		return WPS_INVALID_PARAM;
	if (body_bytes > MRE_HTTP_CHUNK_BYTES)
		return WPS_TOO_LARGE;
	if ((body_bytes || more) && wire_method != 2 && wire_method != 4)
		return WPS_INVALID_PARAM;
	memset(&http_wire, 0, sizeof(http_wire));
	if (!https_copy_text(http_wire.url, sizeof(http_wire.url), url,
			     url_bytes) ||
	    !http_wire.url[0])
		return WPS_INVALID_PARAM;
	memcpy(http_wire.headers, https.headers, https.header_bytes);
	http_wire.header_bytes = https.header_bytes;
	if (!https_copy_headers(http_wire.headers, headers,
				&http_wire.header_bytes, header_bytes))
		return WPS_INVALID_HEADER;
	memcpy(http_wire.proxy, https.proxy, sizeof(http_wire.proxy));
	if (!(option & WPS_NO_PROXY_AUTH)) {
		memcpy(http_wire.proxy_user, https.proxy_user,
		       sizeof(http_wire.proxy_user));
		memcpy(http_wire.proxy_password, https.proxy_password,
		       sizeof(http_wire.proxy_password));
	}
	if (!(option & WPS_NO_SERVER_AUTH)) {
		memcpy(http_wire.server_user, https.server_user,
		       sizeof(http_wire.server_user));
		memcpy(http_wire.server_password, https.server_password,
		       sizeof(http_wire.server_password));
	}
	http_wire.method = wire_method;
	http_wire.wifi = https.apn == 3;
	http_wire.follow_redirect = !(option & WPS_NO_REDIRECT);
	http_wire.more_upload = http_wire.unknown_upload_size = more;
	http_wire.body_bytes = http_wire.upload_size = body_bytes;
	if (body_bytes)
		memcpy(http_wire.body, body, body_bytes);
	struct native_http_slot *slot = http_new_slot(HTTP_CHANNEL, id);
	if (!slot)
		return WPS_NO_RESOURCE;
	slot->request_id = id;
	slot->post_callback = post;
	slot->reply_size = reply_size ? reply_size : MRE_HTTP_CHUNK_BYTES;
	int32_t result = http_begin(slot);
	if (!result)
		return WPS_OK;
	http_release(slot);
	return result == -1 ? WPS_INVALID_PARAM : WPS_NO_RESOURCE;
}

uint8_t MRE_ABI host_https_send_req(
	uint16_t request, uint8_t method, uint32_t option, uint8_t reply_type,
	uint32_t reply_size, uint32_t url_bytes, const unsigned char *url,
	uint32_t header_bytes, const unsigned char *headers,
	uint32_t body_bytes, const unsigned char *body)
{
	check_guest_api_stack();
	return https_submit(request, method, option, reply_type, reply_size,
			    false, url_bytes, url, header_bytes, headers,
			    body_bytes, body, 0);
}

int32_t MRE_ABI host_https_send_req_ext(uint16_t request_id, uint8_t method,
					uint32_t option, uint8_t reply_type,
					uint32_t reply_size, uint8_t more,
					uint8_t post_type,
					const struct sdk_wps_request *request,
					uintptr_t post)
{
	check_guest_api_stack();
	if (post_type)
		return WPS_UNSUPPORTED;
	if (((uintptr_t)request & 3) ||
	    !guest_data(request, sizeof(*request), PF_R) || request->entries ||
	    (post && !guest_code(post)))
		return WPS_INVALID_PARAM;
	return https_submit(request_id, method, option, reply_type, reply_size,
			    more != 0, request->url_bytes,
			    (const void *)(uintptr_t)request->url,
			    request->header_bytes,
			    (const void *)(uintptr_t)request->headers,
			    request->body_bytes,
			    (const void *)(uintptr_t)request->body, post);
}

uint8_t MRE_ABI host_https_read(uint16_t request, uint8_t sequence,
				uint32_t bytes)
{
	check_guest_api_stack();
	struct native_http_slot *slot =
		http_find_request(HTTP_CHANNEL, request);
	if (!slot || !slot->response_started)
		return WPS_INVALID_REQUEST;
	if (slot->read_requested)
		return WPS_PENDING;
	if (!bytes || !https.read)
		return WPS_INVALID_PARAM;
	slot->read_sequence = sequence;
	slot->reply_size = bytes;
	slot->read_requested = true;
	return WPS_OK;
}

uint8_t MRE_ABI host_https_cancel(uint16_t request)
{
	check_guest_api_stack();
	struct native_http_slot *slot =
		http_find_request(HTTP_CHANNEL, request);
	if (!slot)
		return WPS_INVALID_REQUEST;
	if (https.queued == 8)
		return WPS_PENDING;
	http_cancel(slot);
	https_queue(https.cancel, request, WPS_OK, 0);
	return WPS_OK;
}

int32_t MRE_ABI host_https_send_post(uint16_t request, uint8_t sequence,
				     uint8_t more, uint32_t bytes,
				     const unsigned char *body)
{
	check_guest_api_stack();
	struct native_http_slot *slot =
		http_find_request(HTTP_CHANNEL, request);
	if (!slot || !slot->upload_requested)
		return WPS_INVALID_REQUEST;
	if (sequence != slot->post_sequence)
		return WPS_INVALID_SEQUENCE;
	if ((bytes && !guest_data(body, bytes, PF_R)) || (!bytes && more))
		return WPS_INVALID_PARAM;
	if (bytes > MRE_HTTP_CHUNK_BYTES)
		return WPS_TOO_LARGE;
	return http_upload_segment(slot, body, bytes, more != 0) ?
		       WPS_OK :
		       WPS_SEND_ERROR;
}

static bool http_dispatch_pending(const struct native_http_slot *slot)
{
	if (slot->kind != HTTP_CHANNEL && slot->upload_requested)
		return !slot->retry_ms || monotonic_ms() >= slot->retry_ms;
	if (!slot->ready || slot->response.event == MRE_HTTP_NEED_UPLOAD)
		return slot->ready;
	if (slot->kind == HTTP_CHANNEL)
		return !slot->response_started || slot->read_requested;
	return !slot->retry_ms || monotonic_ms() >= slot->retry_ms;
}

static uint32_t https_result(int32_t cause)
{
	switch (cause) {
	case 0:
		return WPS_OK;
	case 5: /* libcurl CURLE_COULDNT_RESOLVE_PROXY */
	case 6: /* libcurl CURLE_COULDNT_RESOLVE_HOST */
		return WPS_DNS_ERROR;
	case 60: /* libcurl CURLE_PEER_FAILED_VERIFICATION */
		return WPS_ACCESS_DENIED;
	default:
		return WPS_SEND_ERROR;
	}
}

static void https_dispatch_transfer(struct native_http_slot *slot)
{
	const struct mre_http_response *response = &slot->response;
	if (response->event == MRE_HTTP_NEED_UPLOAD) {
		slot->ready = false;
		slot->upload_requested = true;
		++slot->post_sequence;
		if (slot->post_callback)
			callback_call(slot->post_callback, slot->request_id,
				      slot->post_sequence, WPS_OK, 0);
		return;
	}
	uint32_t available = response->body_bytes - slot->received;
	uint32_t bytes = available < slot->reply_size ? available :
							slot->reply_size;
	uint32_t more = response->event == MRE_HTTP_DATA || bytes < available;
	int32_t cause = response->transport;
	uint32_t result = https_result(cause);
	bool first = !slot->response_started;
	struct http_field field;
	const char *type = NULL;
	uint32_t type_bytes = 0;
	uint32_t url_bytes =
		first ? (uint32_t)strnlen(response->redirected_url,
					  sizeof(response->redirected_url)) :
			0;
	uint32_t header_bytes = first ? response->header_bytes : 0;
	if (header_bytes) {
		size_t offset = 0;
		while (http_next_field(response->headers, header_bytes, &offset,
				       &field)) {
			if (field.name_bytes == sizeof("Content-Type") - 1 &&
			    !strncasecmp(field.name, "Content-Type",
					 field.name_bytes)) {
				type = field.value;
				type_bytes =
					field.value_bytes > 254 ?
						254 :
						(uint32_t)field.value_bytes;
				break;
			}
		}
	}
	uint32_t storage_bytes =
		header_bytes + url_bytes + type_bytes + bytes + 2;
	unsigned char *storage = http_allocate(NULL, storage_bytes, 0);
	if (!storage) {
		if (response->event != MRE_HTTP_DONE)
			send_control((struct mre_control_message){
				.opcode = MRE_CONTROL_HTTP_CANCEL,
				.http_id = slot->id,
			});
		header_bytes = url_bytes = type_bytes = bytes = more = 0;
		result = WPS_NO_RESOURCE;
	}
	uint32_t type_ptr = 0, url_ptr = 0, headers_ptr = 0, body_ptr = 0;
	if (storage) {
		unsigned char *next = storage;
		if (type_bytes) {
			memcpy(next, type, type_bytes);
			next[type_bytes] = 0;
			type_ptr = (uint32_t)(uintptr_t)next;
			next += type_bytes + 1;
		}
		if (url_bytes) {
			memcpy(next, response->redirected_url, url_bytes);
			next[url_bytes] = 0;
			url_ptr = (uint32_t)(uintptr_t)next;
			next += url_bytes + 1;
		}
		if (header_bytes) {
			memcpy(next, response->headers, header_bytes);
			headers_ptr = (uint32_t)(uintptr_t)next;
			next += header_bytes;
		}
		if (bytes) {
			memcpy(next, response->body + slot->received, bytes);
			body_ptr = (uint32_t)(uintptr_t)next;
		}
	}
	slot->received += bytes;
	slot->response_started = true;
	slot->read_requested = false;
	uint32_t request = slot->request_id;
	uint32_t sequence = slot->read_sequence;
	uint32_t status = response->status;
	uint32_t protocol = response->encrypted ? 6 : 5;
	uint32_t content_length = response->content_length;
	if (!more) {
		http_release(slot);
	} else if (slot->received == response->body_bytes &&
		   !http_continue(slot)) {
		http_cancel(slot);
		more = 0;
		result = WPS_SEND_ERROR;
	}
	if (first) {
		const uint32_t args[] = {
			request,     result,	 status,   (uint32_t)cause,
			protocol,    type_bytes, type_ptr, content_length,
			more,	     url_bytes,	 url_ptr,  header_bytes,
			headers_ptr, bytes,	 body_ptr
		};
		callback_call_vector(https.response, args,
				     sizeof(args) / sizeof(args[0]));
	} else if (https.read) {
		const uint32_t args[] = { request, sequence, result,
					  more,	   bytes,    body_ptr };
		callback_call_vector(https.read, args,
				     sizeof(args) / sizeof(args[0]));
	}
	http_free(storage);
}
