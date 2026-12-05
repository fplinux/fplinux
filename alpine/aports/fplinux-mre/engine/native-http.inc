/* SPDX-License-Identifier: 0BSD */
/* The engine owns SDK handles and callback lifetimes. The parent owns I/O. */
typedef void(MRE_ABI *sdk_http_hook_fn)(int32_t, void *);
typedef void(MRE_ABI *sdk_http_notify_fn)(int32_t, int32_t, void *);
typedef int32_t(MRE_ABI *sdk_http_data_fn)(int32_t, void *);

struct sdk_asyn_http_request {
	uint8_t method, proxy, padding[2];
	uint32_t request;
};
struct sdk_http_request {
	char url[255];
	uint8_t padding;
	int32_t header_count;
	uint32_t headers;
	int32_t body_bytes;
	uint32_t body;
};
struct sdk_http_header {
	char name[20], value[100];
};
struct sdk_http_session {
	int32_t socket;
	char url[255], host[100];
	uint8_t ip_address[4], ip_address_bytes;
	int32_t port, request_bytes;
	char request[4096];
	int32_t status, header_bytes;
	unsigned char headers[8192];
	int32_t body_bytes;
	uint32_t body, hook;
	uint16_t last_error[50];
};
_Static_assert(sizeof(struct sdk_asyn_http_request) == 8 &&
		       offsetof(struct sdk_asyn_http_request, proxy) == 1 &&
		       offsetof(struct sdk_asyn_http_request, request) == 4,
	       "HTTP short-enum request ABI");
_Static_assert(sizeof(struct sdk_http_request) == 272 &&
		       offsetof(struct sdk_http_request, header_count) == 256 &&
		       offsetof(struct sdk_http_request, headers) == 260 &&
		       offsetof(struct sdk_http_request, body_bytes) == 264 &&
		       offsetof(struct sdk_http_request, body) == 268 &&
		       sizeof(struct sdk_http_header) == 120,
	       "HTTP request/header ABI");
_Static_assert(sizeof(struct sdk_http_session) == 12780 &&
		       offsetof(struct sdk_http_session, host) == 259 &&
		       offsetof(struct sdk_http_session, port) == 364 &&
		       offsetof(struct sdk_http_session, status) == 4468 &&
		       offsetof(struct sdk_http_session, header_bytes) ==
			       4472 &&
		       offsetof(struct sdk_http_session, headers) == 4476 &&
		       offsetof(struct sdk_http_session, body_bytes) == 12668 &&
		       offsetof(struct sdk_http_session, body) == 12672 &&
		       offsetof(struct sdk_http_session, hook) == 12676 &&
		       offsetof(struct sdk_http_session, last_error) == 12680,
	       "HTTP session ABI");

enum native_http_kind {
	HTTP_ASYNC,
	HTTP_LEGACY,
	HTTP_CHANNEL,
};

struct native_http_slot {
	uint32_t handle, id;
	enum native_http_kind kind;
	uintptr_t identity;
	struct sdk_http_session *session;
	uintptr_t hook, notify, sender, receiver;
	unsigned char *body;
	uint32_t body_bytes, body_capacity, received;
	bool owns_session, configured, dispatching, cancelled, response_started;
	bool async_compat;
	bool ready, upload_requested, chunk_notified;
	uint64_t retry_ms;
	const unsigned char *upload;
	uint32_t upload_length, upload_offset;
	char url[MRE_HTTP_URL_BYTES];
	char headers[MRE_HTTP_REQUEST_HEADERS];
	uint32_t header_bytes;
	bool has_body;
	struct mre_http_response response;
	uint16_t request_id;
	uint8_t post_sequence, read_sequence;
	uintptr_t post_callback;
	uint32_t reply_size;
	bool read_requested;
};

static struct native_http_slot http_slots[MRE_HTTP_TRANSFERS];
static struct mre_http_request http_wire;
static struct mre_http_response http_received;
static uint32_t http_next_id, http_next_handle, http_current;
static uintptr_t http_legacy_notify;
static bool http_legacy_proxy;
static struct sdk_http_session *http_callback_session;

static bool http_available(void)
{
	return app.shared && (app.http_available & MRE_HTTP_AVAILABLE) &&
	       !app.exited;
}

static struct native_http_slot *http_find_handle(uint32_t handle)
{
	if (!handle)
		return NULL;
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i)
		if (http_slots[i].handle == handle && !http_slots[i].cancelled)
			return &http_slots[i];
	return NULL;
}

static struct native_http_slot *http_find_request(enum native_http_kind kind,
						  uintptr_t identity)
{
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i) {
		struct native_http_slot *slot = &http_slots[i];
		if (slot->handle && !slot->cancelled && slot->kind == kind &&
		    slot->identity == identity)
			return slot;
	}
	return NULL;
}

static struct native_http_slot *http_new_slot(enum native_http_kind kind,
					      uintptr_t identity)
{
	if (http_next_handle == INT32_MAX)
		return NULL;
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i) {
		struct native_http_slot *slot = &http_slots[i];
		if (!slot->handle) {
			slot->handle = ++http_next_handle;
			slot->kind = kind;
			slot->identity = identity;
			return slot;
		}
	}
	return NULL;
}

static void *http_allocate(void *pointer, uint32_t bytes, uint32_t old_bytes)
{
	if (app.canvas_bytes > app.ram_limit ||
	    app.memory.bytes > app.ram_limit - app.canvas_bytes ||
	    bytes - old_bytes >
		    app.ram_limit - app.canvas_bytes - app.memory.bytes)
		return NULL;
	void *result = mre_memory_realloc(&app.memory, pointer, (int32_t)bytes);
	service_memory_refresh();
	return result;
}

static void http_free(void *pointer)
{
	if (pointer) {
		(void)mre_memory_free(&app.memory, pointer, NULL);
		service_memory_refresh();
	}
}

static void http_release(struct native_http_slot *slot)
{
	if (http_current == slot->handle)
		http_current = 0;
	http_free(slot->body);
	if (slot->owns_session)
		http_free(slot->session);
	memset(slot, 0, sizeof(*slot));
}

static void http_cancel(struct native_http_slot *slot)
{
	if (slot->id && !slot->cancelled)
		send_control((struct mre_control_message){
			.opcode = MRE_CONTROL_HTTP_CANCEL,
			.http_id = slot->id,
		});
	slot->cancelled = true;
	if (!slot->dispatching)
		http_release(slot);
}

static void native_http_cancel_all(void)
{
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i)
		if (http_slots[i].handle)
			http_cancel(&http_slots[i]);
}

static bool native_http_active(void)
{
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i)
		if (http_slots[i].id)
			return true;
	return false;
}

static int32_t http_exchange(uint32_t operation, uint32_t id)
{
	http_wire.operation = operation;
	http_wire.id = id;
	if (!mre_http_encode_request(&app.shared->http_request_meta,
				     &http_wire))
		fail("invalid HTTP request metadata");
	memcpy(app.shared->http_request_headers, http_wire.headers,
	       http_wire.header_bytes);
	memcpy(app.shared->http_request_body, http_wire.body,
	       http_wire.body_bytes);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	send_control((struct mre_control_message){
		.opcode = MRE_CONTROL_HTTP_REQUEST,
		.http_id = id,
	});
	return utility_http_accept(id);
}

static int32_t http_begin(struct native_http_slot *slot)
{
	if (http_next_id == INT32_MAX)
		return -2;
	slot->id = ++http_next_id;
	int32_t result = http_exchange(MRE_HTTP_START, slot->id);
	if (result)
		slot->id = 0;
	return result;
}

static bool http_copy_string(char *out, size_t capacity, const char *guest)
{
	for (size_t i = 0; i < capacity; ++i) {
		const char *byte = (const char *)((uintptr_t)guest + i);
		if (!guest_data(byte, 1, PF_R))
			return false;
		out[i] = *byte;
		if (!out[i])
			return true;
	}
	return false;
}

static bool http_token(unsigned char byte)
{
	return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
	       (byte >= '0' && byte <= '9') ||
	       (byte && strchr("!#$%&'*+-.^_`|~", byte));
}

static bool http_add_header(char *headers, uint32_t *used, const char *name,
			    const char *value)
{
	size_t name_bytes = strlen(name), value_bytes = strlen(value);
	if (!name_bytes || name_bytes + value_bytes > 400 ||
	    name_bytes + value_bytes + 4 > MRE_HTTP_REQUEST_HEADERS - *used)
		return false;
	for (size_t i = 0; i < name_bytes; ++i)
		if (!http_token((unsigned char)name[i]))
			return false;
	for (size_t i = 0; i < value_bytes; ++i) {
		unsigned char byte = (unsigned char)value[i];
		if ((byte < 32 && byte != '\t') || byte >= 127)
			return false;
	}
	char *out = headers + *used;
	memcpy(out, name, name_bytes);
	memcpy(out + name_bytes, ": ", 2);
	memcpy(out + name_bytes + 2, value, value_bytes);
	memcpy(out + name_bytes + 2 + value_bytes, "\r\n", 2);
	*used += (uint32_t)(name_bytes + value_bytes + 4);
	return true;
}

static bool http_async_headers_valid(const char *headers, uint32_t bytes)
{
	if (!bytes)
		return true;
	if (bytes < sizeof("Range: \r\n") - 1 ||
	    strncasecmp(headers, "Range: ", sizeof("Range: ") - 1) ||
	    headers[bytes - 2] != '\r' || headers[bytes - 1] != '\n')
		return false;
	return !memchr(headers, '\n', bytes - 1);
}

static bool http_url_parts(const char *url, char host[100], int32_t *port)
{
	const char *authority;
	if (!strncmp(url, "https://", 8)) {
		authority = url + 8;
		*port = 443;
	} else if (!strncmp(url, "http://", 7)) {
		authority = url + 7;
		*port = 80;
	} else {
		return false;
	}
	const char *end = authority + strcspn(authority, "/?#");
	const char *host_end = end;
	if (*authority == '[') {
		const char *right =
			memchr(authority, ']', (size_t)(end - authority));
		if (!right)
			return false;
		host_end = right + 1;
	} else {
		const char *colon =
			memchr(authority, ':', (size_t)(end - authority));
		if (colon)
			host_end = colon;
	}
	if (host_end < end) {
		if (*host_end != ':' || host_end + 1 == end)
			return false;
		int32_t number = 0;
		for (const char *p = host_end + 1; p < end; ++p) {
			if (*p < '0' || *p > '9' || number > 65535 / 10)
				return false;
			number = number * 10 + *p - '0';
		}
		if (number < 1 || number > 65535)
			return false;
		*port = number;
	}
	size_t bytes = (size_t)(host_end - authority);
	if (!bytes || bytes >= 100)
		return false;
	memcpy(host, authority, bytes);
	host[bytes] = 0;
	return true;
}

/* Preserve the existing async HTTP URL contract, adding only HTTPS. */
static bool http_async_url_valid(const char *url)
{
	const char *authority;

	if (!strncmp(url, "https://", 8))
		authority = url + 8;
	else if (!strncmp(url, "http://", 7))
		authority = url + 7;
	else
		return false;
	for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
		if (*p < 33 || *p > 126 || *p == '#')
			return false;
	const char *end = strchr(authority, '/');
	if (!end || end == authority)
		return false;
	bool colon = false;
	for (const char *p = authority; p < end; ++p) {
		unsigned char byte = (unsigned char)*p;
		if (byte == ':') {
			if (colon || p == authority)
				return false;
			colon = true;
		} else if (colon) {
			if (byte < '0' || byte > '9')
				return false;
		} else if (!((byte >= 'a' && byte <= 'z') ||
			     (byte >= 'A' && byte <= 'Z') ||
			     (byte >= '0' && byte <= '9') || byte == '.' ||
			     byte == '-')) {
			return false;
		}
	}
	return true;
}

static void http_prepare_upload(struct native_http_slot *slot)
{
	http_wire.upload_size = slot->upload_length;
	uint32_t remaining = slot->upload_length - slot->upload_offset;
	if (slot->upload && remaining) {
		http_wire.body_bytes = remaining < sizeof(http_wire.body) ?
					       remaining :
					       sizeof(http_wire.body);
		memcpy(http_wire.body, slot->upload + slot->upload_offset,
		       http_wire.body_bytes);
	}
	http_wire.more_upload = remaining > http_wire.body_bytes;
}

static int32_t http_submit(const struct sdk_http_request *request,
			   struct sdk_http_session *session, int32_t method,
			   uint8_t proxy, uintptr_t identity, uintptr_t hook,
			   uintptr_t notify, enum native_http_kind kind)
{
	if (!http_available())
		return 2;
	if (method < 1 || method > 7)
		return 1;
	if (kind == HTTP_ASYNC && proxy != 2)
		return 3;
	if (proxy == 1 || proxy > 4 ||
	    (kind == HTTP_LEGACY && http_legacy_proxy))
		return 3;
	if (!request || ((uintptr_t)request & 3) ||
	    !guest_data(request, sizeof(*request), PF_R) || !guest_code(hook) ||
	    (notify && !guest_code(notify)))
		return 4;
	struct native_http_slot *slot = http_find_request(kind, identity);
	if (kind == HTTP_ASYNC && method != 1 &&
	    (method != 2 || !slot || !slot->configured || !slot->has_body ||
	     !slot->sender))
		return 1;
	bool async_compat = kind == HTTP_ASYNC && method == 1;
	if (async_compat)
		for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i)
			if (http_slots[i].async_compat && http_slots[i].id)
				return 4;
	if ((slot && slot->id) ||
	    (!slot && !(slot = http_new_slot(kind, identity))))
		return 4;
	memset(&http_wire, 0, sizeof(http_wire));
	int32_t result = 4;
	if (slot->url[0])
		memcpy(http_wire.url, slot->url, sizeof(http_wire.url));
	else if (!memchr(request->url, 0, sizeof(request->url))) {
		result = 5;
		goto failure;
	} else {
		memcpy(http_wire.url, request->url, sizeof(request->url));
	}
	char host[100] = { 0 };
	int32_t port;
	if ((kind == HTTP_ASYNC && !http_async_url_valid(http_wire.url)) ||
	    !http_url_parts(http_wire.url, host, &port)) {
		result = 5;
		goto failure;
	}
	if (!strncmp(http_wire.url, "https://", 8) &&
	    !(app.http_available & MRE_HTTPS_AVAILABLE)) {
		result = 2;
		goto failure;
	}
	const struct sdk_http_header *headers =
		(const void *)(uintptr_t)request->headers;
	int32_t count = request->header_count;
	if (async_compat && count > 1)
		goto failure;
	if (count < 0 || count > (int32_t)(MRE_HTTP_REQUEST_HEADERS / 4) ||
	    (count &&
	     !guest_data(headers, (size_t)count * sizeof(*headers), PF_R)))
		goto failure;
	for (int32_t i = 0; i < count; ++i) {
		if (!memchr(headers[i].name, 0, sizeof(headers[i].name)) ||
		    !memchr(headers[i].value, 0, sizeof(headers[i].value)) ||
		    !http_add_header(http_wire.headers, &http_wire.header_bytes,
				     headers[i].name, headers[i].value))
			goto failure;
	}
	if (slot->header_bytes >
	    sizeof(http_wire.headers) - http_wire.header_bytes)
		goto failure;
	memcpy(http_wire.headers + http_wire.header_bytes, slot->headers,
	       slot->header_bytes);
	http_wire.header_bytes += slot->header_bytes;
	if (async_compat && !http_async_headers_valid(http_wire.headers,
						      http_wire.header_bytes))
		goto failure;
	if (!slot->has_body) {
		if (request->body_bytes < 0)
			goto failure;
		if (async_compat && request->body_bytes > 200)
			goto failure;
		slot->upload_length = (uint32_t)request->body_bytes;
		slot->upload = (const void *)(uintptr_t)request->body;
	}
	if (slot->upload_length &&
	    ((slot->upload &&
	      !guest_data(slot->upload, slot->upload_length, PF_R)) ||
	     (!slot->upload && !slot->sender) || method == 3 || method == 7))
		goto failure;
	if (async_compat && slot->upload_length)
		goto failure;
	if (!session) {
		session = http_allocate(NULL, sizeof(*session), 0);
		if (!session)
			goto failure;
		slot->owns_session = true;
	}
	slot->session = session;
	slot->hook = hook;
	slot->notify = notify;
	slot->async_compat = async_compat;
	slot->upload_offset = 0;
	http_wire.method = kind == HTTP_LEGACY && slot->upload_length ? 2 :
									method;
	http_wire.wifi = proxy == 4;
	http_wire.report_progress = notify != 0;
	http_wire.async_compat = async_compat;
	http_prepare_upload(slot);
	int32_t accepted = http_begin(slot);
	if (accepted) {
		result = accepted == -1 ? 5 : accepted == -4 ? 2 : 4;
		goto failure;
	}
	slot->upload_offset = http_wire.body_bytes;
	memset(session, 0, sizeof(*session));
	session->socket = (int32_t)slot->handle;
	size_t url_bytes = strlen(http_wire.url);
	if (url_bytes >= sizeof(session->url))
		url_bytes = sizeof(session->url) - 1;
	memcpy(session->url, http_wire.url, url_bytes);
	memcpy(session->host, host, strlen(host) + 1);
	session->port = port;
	session->hook = (uint32_t)hook;
	session->request_bytes = (int32_t)http_wire.header_bytes;
	memcpy(session->request, http_wire.headers, http_wire.header_bytes);
	http_current = slot->handle;
	return 0;
failure:
	if (slot->configured) {
		if (slot->owns_session)
			http_free(slot->session);
		slot->owns_session = false;
		slot->session = NULL;
	} else {
		http_release(slot);
	}
	return result;
}

int32_t MRE_ABI host_asyn_http_req(struct sdk_asyn_http_request *request,
				   sdk_http_hook_fn hook,
				   sdk_http_notify_fn notify)
{
	check_guest_api_stack();
	if (!request)
		return 0;
	if (((uintptr_t)request & 3) ||
	    !guest_data(request, sizeof(*request), PF_R))
		return 4;
	return http_submit((const void *)(uintptr_t)request->request, NULL,
			   request->method, request->proxy, (uintptr_t)request,
			   (uintptr_t)hook, (uintptr_t)notify, HTTP_ASYNC);
}

int32_t MRE_ABI host_http_request(struct sdk_http_request *request,
				  struct sdk_http_session *session)
{
	check_guest_api_stack();
	if (!session || ((uintptr_t)session & 3) ||
	    !guest_data(session, sizeof(*session), PF_R | PF_W))
		return 4;
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i)
		if (http_slots[i].session == session && http_slots[i].id)
			return 4;
	return http_submit(request, session, 1, 2, (uintptr_t)request,
			   session->hook, http_legacy_notify, HTTP_LEGACY);
}

void MRE_ABI host_reg_http_notification(uintptr_t callback)
{
	check_guest_api_stack();
	if (!callback || guest_code(callback))
		http_legacy_notify = callback;
}

void MRE_ABI host_enable_proxy(int32_t enabled)
{
	check_guest_api_stack();
	http_legacy_proxy = enabled != 0;
}

int32_t MRE_ABI host_get_asyn_http_req_handle(
	struct sdk_asyn_http_request *request, int32_t *handle)
{
	check_guest_api_stack();
	if (!request || ((uintptr_t)request & 3) ||
	    !guest_data(request, sizeof(*request), PF_R) || !handle ||
	    ((uintptr_t)handle & 3) ||
	    !guest_data(handle, sizeof(*handle), PF_W))
		return -2;
	struct native_http_slot *slot =
		http_find_request(HTTP_ASYNC, (uintptr_t)request);
	if (!slot || !slot->id)
		return -1;
	*handle = (int32_t)slot->handle;
	return 0;
}

int32_t MRE_ABI host_cancel_asyn_http_req(int32_t handle)
{
	check_guest_api_stack();
	struct native_http_slot *slot = http_find_handle((uint32_t)handle);
	if (!slot || slot->kind != HTTP_ASYNC || !slot->id)
		return -1;
	http_cancel(slot);
	return 0;
}

void MRE_ABI host_cancel_all_http_sessions(void)
{
	check_guest_api_stack();
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i)
		if (http_slots[i].handle && http_slots[i].kind != HTTP_CHANNEL)
			http_cancel(&http_slots[i]);
}

struct http_field {
	const char *name, *value;
	size_t name_bytes, value_bytes;
};

static bool http_next_field(const unsigned char *headers, size_t bytes,
			    size_t *offset, struct http_field *field)
{
	while (*offset < bytes) {
		const char *line = (const char *)headers + *offset;
		const char *newline = memchr(line, '\n', bytes - *offset);
		size_t line_bytes = newline ? (size_t)(newline - line) :
					      bytes - *offset;
		*offset += line_bytes + (newline != NULL);
		if (line_bytes && line[line_bytes - 1] == '\r')
			--line_bytes;
		if (!line_bytes)
			return false;
		const char *colon = memchr(line, ':', line_bytes);
		if (!colon || colon == line)
			continue;
		const char *end = line + line_bytes;
		const char *value = colon + 1;
		while (value < end && (*value == ' ' || *value == '\t'))
			++value;
		while (end > value && (end[-1] == ' ' || end[-1] == '\t'))
			--end;
		*field = (struct http_field){
			.name = line,
			.name_bytes = (size_t)(colon - line),
			.value = value,
			.value_bytes = (size_t)(end - value),
		};
		return true;
	}
	return false;
}

static bool http_valid_session(const struct sdk_http_session *session)
{
	return session && !((uintptr_t)session & 3) &&
	       guest_data(session, sizeof(*session), PF_R) &&
	       session->header_bytes >= 0 &&
	       session->header_bytes <= (int32_t)sizeof(session->headers);
}

static bool http_head_session_allowed(const struct sdk_http_session *session)
{
	if (session == http_callback_session && session)
		return true;
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i)
		if (http_slots[i].handle && !http_slots[i].cancelled &&
		    http_slots[i].kind == HTTP_LEGACY &&
		    http_slots[i].session == session)
			return true;
	return false;
}

static bool http_copy_field(char *out, const char *data, size_t bytes)
{
	if (bytes > 254 || !guest_data(out, bytes + 1, PF_W))
		return false;
	memmove(out, data, bytes);
	out[bytes] = 0;
	return true;
}

int32_t MRE_ABI host_get_http_head(struct sdk_http_session *session,
				   const char *name, char *value)
{
	check_guest_api_stack();
	char wanted[255];
	if (!http_head_session_allowed(session) ||
	    !http_valid_session(session) ||
	    !http_copy_string(wanted, sizeof(wanted), name) || !wanted[0])
		return -1;
	size_t offset = 0, wanted_bytes = strlen(wanted);
	struct http_field field;
	while (http_next_field(session->headers, (size_t)session->header_bytes,
			       &offset, &field))
		if (field.name_bytes == wanted_bytes &&
		    !strncasecmp(field.name, wanted, wanted_bytes))
			return http_copy_field(value, field.value,
					       field.value_bytes) ?
				       0 :
				       -1;
	return -1;
}

int32_t MRE_ABI host_get_http_head_number(struct sdk_http_session *session)
{
	check_guest_api_stack();
	if (!http_valid_session(session))
		return 0;
	size_t offset = 0;
	int32_t count = 0;
	struct http_field field;
	while (http_next_field(session->headers, (size_t)session->header_bytes,
			       &offset, &field))
		++count;
	return count;
}

int32_t MRE_ABI host_get_http_head_by_index(struct sdk_http_session *session,
					    int32_t index, char *name,
					    char *value)
{
	check_guest_api_stack();
	if (!http_valid_session(session) || index < 0)
		return -1;
	size_t offset = 0;
	struct http_field field;
	while (http_next_field(session->headers, (size_t)session->header_bytes,
			       &offset, &field))
		if (!index--)
			return http_copy_field(name, field.name,
					       field.name_bytes) &&
					       http_copy_field(
						       value, field.value,
						       field.value_bytes) ?
				       0 :
				       -1;
	return -1;
}

int32_t MRE_ABI host_http_fetch_handle(int32_t type, void *request)
{
	check_guest_api_stack();
	if (type < HTTP_ASYNC || type > HTTP_LEGACY || !request ||
	    ((uintptr_t)request & 3) ||
	    !guest_data(request,
			type == HTTP_ASYNC ?
				sizeof(struct sdk_asyn_http_request) :
				sizeof(struct sdk_http_request),
			PF_R))
		return -1;
	struct native_http_slot *slot = http_find_request(
		(enum native_http_kind)type, (uintptr_t)request);
	if (!slot)
		slot = http_new_slot((enum native_http_kind)type,
				     (uintptr_t)request);
	if (!slot)
		return -1;
	slot->configured = true;
	http_current = slot->handle;
	return (int32_t)slot->handle;
}

int32_t MRE_ABI host_http_get_current_handle(void)
{
	check_guest_api_stack();
	return http_current ? (int32_t)http_current : -1;
}

int32_t MRE_ABI host_http_set_current_handle(int32_t handle)
{
	check_guest_api_stack();
	struct native_http_slot *slot = http_find_handle((uint32_t)handle);
	if (!slot || slot->kind == HTTP_CHANNEL)
		return -1;
	http_current = slot->handle;
	return handle;
}

void MRE_ABI host_http_free_handle(int32_t handle)
{
	check_guest_api_stack();
	struct native_http_slot *slot = http_find_handle((uint32_t)handle);
	if (slot && slot->kind != HTTP_CHANNEL)
		http_cancel(slot);
}

int32_t MRE_ABI host_http_add_header(int32_t handle, char *name, char *value)
{
	check_guest_api_stack();
	struct native_http_slot *slot = http_find_handle((uint32_t)handle);
	char field[401], contents[401];
	if (!slot || slot->kind == HTTP_CHANNEL || slot->id ||
	    !http_copy_string(field, sizeof(field), name) ||
	    !http_copy_string(contents, sizeof(contents), value))
		return -1;
	return http_add_header(slot->headers, &slot->header_bytes, field,
			       contents) ?
		       0 :
		       -1;
}

int32_t MRE_ABI host_http_set_url(int32_t handle, char *url, int32_t bytes)
{
	check_guest_api_stack();
	struct native_http_slot *slot = http_find_handle((uint32_t)handle);
	if (!slot || slot->kind == HTTP_CHANNEL || slot->id || bytes <= 0 ||
	    (size_t)bytes >= sizeof(slot->url) ||
	    !guest_data(url, (size_t)bytes, PF_R))
		return -1;
	memcpy(slot->url, url, (size_t)bytes);
	slot->url[bytes] = 0;
	return 0;
}

int32_t MRE_ABI host_http_set_body(int32_t handle, unsigned char *data,
				   int32_t bytes)
{
	check_guest_api_stack();
	struct native_http_slot *slot = http_find_handle((uint32_t)handle);
	if (!slot || slot->kind == HTTP_CHANNEL || slot->id || bytes < 0 ||
	    (data && bytes && !guest_data(data, (size_t)bytes, PF_R)))
		return -1;
	slot->has_body = true;
	slot->upload = data;
	slot->upload_length = (uint32_t)bytes;
	return 0;
}

int32_t MRE_ABI host_http_reg_sender(int32_t handle, sdk_http_data_fn sender)
{
	check_guest_api_stack();
	struct native_http_slot *slot = http_find_handle((uint32_t)handle);
	if (!slot || slot->kind == HTTP_CHANNEL ||
	    (sender && !guest_code((uintptr_t)sender)))
		return -1;
	slot->sender = (uintptr_t)sender;
	return 0;
}

int32_t MRE_ABI host_http_reg_receiver(int32_t handle,
				       sdk_http_data_fn receiver)
{
	check_guest_api_stack();
	struct native_http_slot *slot = http_find_handle((uint32_t)handle);
	if (!slot || slot->kind == HTTP_CHANNEL ||
	    (receiver && !guest_code((uintptr_t)receiver)) ||
	    (slot->response_started && !receiver))
		return -1;
	slot->receiver = (uintptr_t)receiver;
	return 0;
}

static bool http_upload_segment(struct native_http_slot *slot, const void *data,
				uint32_t bytes, bool more)
{
	if (!slot->upload_requested || bytes > sizeof(http_wire.body))
		return false;
	memset(&http_wire, 0, sizeof(http_wire));
	if (bytes)
		memcpy(http_wire.body, data, bytes);
	http_wire.body_bytes = bytes;
	http_wire.more_upload = more;
	if (http_exchange(MRE_HTTP_UPLOAD, slot->id))
		return false;
	slot->upload_requested = false;
	slot->upload_offset += bytes;
	return true;
}

int32_t MRE_ABI host_http_send_data(int32_t handle, unsigned char *data,
				    int32_t bytes)
{
	check_guest_api_stack();
	struct native_http_slot *slot = http_find_handle((uint32_t)handle);
	if (!slot || slot->kind == HTTP_CHANNEL || slot->upload || bytes <= 0 ||
	    (uint32_t)bytes > slot->upload_length - slot->upload_offset ||
	    !guest_data(data, (size_t)bytes, PF_R))
		return -1;
	bool more = (uint32_t)bytes < slot->upload_length - slot->upload_offset;
	return http_upload_segment(slot, data, (uint32_t)bytes, more) ? 0 : -1;
}

int32_t MRE_ABI host_http_recv_data(int32_t handle, unsigned char *data,
				    int32_t bytes)
{
	check_guest_api_stack();
	struct native_http_slot *slot = http_find_handle((uint32_t)handle);
	if (!slot || slot->kind == HTTP_CHANNEL || !slot->receiver ||
	    bytes < 0 || (bytes && !guest_data(data, (size_t)bytes, PF_W)))
		return -1;
	if (!slot->ready || slot->response.event > MRE_HTTP_DATA)
		return 0;
	uint32_t available = slot->response.body_bytes - slot->received;
	uint32_t copied = (uint32_t)bytes < available ? (uint32_t)bytes :
							available;
	if (copied) {
		memcpy(data, slot->response.body + slot->received, copied);
		slot->received += copied;
	}
	return (int32_t)copied;
}

static int native_http_receive_response(uint32_t id)
{
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	struct mre_http_meta meta;
	struct mre_http_response *response = &http_received;

	memcpy(&meta, &app.shared->http_response_meta, sizeof(meta));
	if (!mre_http_decode_response(&meta, response) || !id ||
	    response->id != id || response->event > MRE_HTTP_PROGRESS ||
	    response->body_bytes > sizeof(response->body) ||
	    response->header_bytes > sizeof(response->headers))
		fail("invalid HTTP broker response");
	memcpy(response->headers, app.shared->http_response_headers,
	       response->header_bytes);
	memcpy(response->body, app.shared->http_response_body,
	       response->body_bytes);
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i) {
		struct native_http_slot *slot = &http_slots[i];
		if (slot->id != id || slot->cancelled || app.exited)
			continue;
		if (slot->ready &&
		    !(slot->response.event == MRE_HTTP_NEED_UPLOAD &&
		      response->event == MRE_HTTP_DONE))
			fail("HTTP broker sent a second unconsumed transfer event");
		memcpy(&slot->response, response, sizeof(slot->response));
		slot->received = 0;
		slot->chunk_notified = false;
		slot->retry_ms = 0;
		if (response->event == MRE_HTTP_DONE)
			slot->upload_requested = false;
		slot->ready = true;
		break;
	}
	send_control((struct mre_control_message){
		.opcode = MRE_CONTROL_HTTP_CONSUMED,
		.http_id = id,
	});
	return 1;
}

static bool http_continue(struct native_http_slot *slot)
{
	slot->ready = false;
	memset(&http_wire, 0, sizeof(http_wire));
	return http_exchange(MRE_HTTP_CONTINUE, slot->id) == 0;
}

static bool http_append_response(struct native_http_slot *slot)
{
	uint32_t chunk = slot->response.body_bytes;
	if (!chunk)
		return true;
	/* The original buffered async GET has a 200-byte response window;
	 * registered streaming receivers are not subject to that window. */
	if (slot->async_compat &&
	    (slot->body_bytes > 200 || chunk > 200 - slot->body_bytes))
		return false;
	if (chunk > MRE_FILE_BYTES - slot->body_bytes)
		return false;
	uint32_t needed = slot->body_bytes + chunk;
	if (needed > slot->body_capacity) {
		uint32_t capacity =
			slot->body_capacity ? slot->body_capacity * 2 : chunk;
		if (capacity < needed)
			capacity = needed;
		if (capacity > MRE_FILE_BYTES)
			capacity = MRE_FILE_BYTES;
		void *buffer = http_allocate(slot->body, capacity,
					     slot->body_capacity);
		if (!buffer)
			return false;
		slot->body = buffer;
		slot->body_capacity = capacity;
	}
	memcpy(slot->body + slot->body_bytes, slot->response.body, chunk);
	slot->body_bytes = needed;
	return true;
}

/* The original async GET rejects unsafe raw headers and numeric resource
 * totals above the file budget, even when the requested range is smaller. */
static bool http_async_response_valid(const struct mre_http_response *response)
{
	for (uint32_t i = 0; i < response->header_bytes; ++i) {
		unsigned char byte = response->headers[i];
		if (!byte || byte == 127 ||
		    (byte < 32 && byte != '\t' && byte != '\r' &&
		     byte != '\n') ||
		    (byte == '\r' && (i + 1 == response->header_bytes ||
				      response->headers[i + 1] != '\n')))
			return false;
	}
	size_t offset = 0;
	struct http_field field;
	while (http_next_field(response->headers, response->header_bytes,
			       &offset, &field)) {
		if (field.name_bytes != sizeof("Content-Range") - 1 ||
		    strncasecmp(field.name, "Content-Range", field.name_bytes))
			continue;
		/* Match the original lookup's 254-byte value limit. */
		if (field.value_bytes > 254)
			return true;
		const char *slash = memchr(field.value, '/', field.value_bytes);
		const char *end = field.value + field.value_bytes;
		if (!slash || slash + 1 == end || slash[1] < '0' ||
		    slash[1] > '9')
			return true;
		uint32_t total = 0;
		for (const char *p = slash + 1;
		     p < end && *p >= '0' && *p <= '9'; ++p) {
			unsigned digit = (unsigned)(*p - '0');
			if (total > (MRE_FILE_BYTES - digit) / 10U)
				return false;
			total = total * 10U + digit;
		}
		return true;
	}
	return true;
}

static void http_notify(struct native_http_slot *slot, uint32_t state,
			uint32_t param)
{
	if (!slot->cancelled && !app.exited && slot->notify) {
		struct sdk_http_session *previous = http_callback_session;
		http_callback_session = slot->session;
		callback_call(slot->notify, state, param,
			      slot->kind == HTTP_ASYNC ?
				      (uint32_t)(uintptr_t)slot->session :
				      0,
			      0);
		http_callback_session = previous;
	}
}

static void http_finish(struct native_http_slot *slot, bool failed)
{
	struct sdk_http_session *session = slot->session;
	uintptr_t hook = slot->hook;
	unsigned char *body = slot->body;
	bool owned = slot->owns_session;
	uint32_t handle = slot->handle;
	if (!http_valid_session(session) || slot->cancelled || app.exited) {
		http_release(slot);
		return;
	}
	session->body = (uint32_t)(uintptr_t)body;
	session->body_bytes = (int32_t)slot->body_bytes;
	if (failed) {
		session->status = -1;
		static const char error[] = "HTTP transfer failed";
		for (size_t i = 0; i < sizeof(error); ++i)
			session->last_error[i] = (unsigned char)error[i];
	}
	debug_trace("DISPATCH HTTP id=%" PRIu32
		    " failure=%d status=%d bytes=%d\n",
		    slot->id, failed, session->status, session->body_bytes);
	slot->body = NULL;
	slot->owns_session = false;
	http_release(slot);
	struct sdk_http_session *previous = http_callback_session;
	http_callback_session = session;
	callback_call(hook, failed, (uint32_t)(uintptr_t)session, 0, 0);
	http_callback_session = previous;
	if (owned) {
		http_free(session);
	} else if (guest_data(session, sizeof(*session), PF_W) &&
		   session->socket == (int32_t)handle) {
		session->body = 0;
		session->body_bytes = 0;
	}
	http_free(body);
}

static void http_dispatch_legacy(struct native_http_slot *slot)
{
	struct mre_http_response *response = &slot->response;
	struct sdk_http_session *session = slot->session;
	if (!http_valid_session(session) ||
	    !guest_data(session, sizeof(*session), PF_W)) {
		http_cancel(slot);
		return;
	}
	if (response->event == MRE_HTTP_PROGRESS) {
		http_notify(slot, response->progress, response->percent);
		if (!slot->cancelled && !app.exited && !http_continue(slot))
			http_finish(slot, true);
		return;
	}
	if (response->event == MRE_HTTP_NEED_UPLOAD || slot->upload_requested) {
		slot->ready = false;
		slot->upload_requested = true;
		if (slot->upload) {
			uint32_t remaining =
				slot->upload_length - slot->upload_offset;
			uint32_t bytes = remaining < MRE_HTTP_CHUNK_BYTES ?
						 remaining :
						 MRE_HTTP_CHUNK_BYTES;
			const unsigned char *data =
				slot->upload + slot->upload_offset;
			if (guest_data(data, bytes, PF_R) &&
			    http_upload_segment(slot, data, bytes,
						remaining > bytes))
				return;
		} else if (slot->sender) {
			int32_t result = (int32_t)callback_call(
				slot->sender, slot->handle, 0, 0, 0);
			if (slot->cancelled || app.exited)
				return;
			if (result >= 0) {
				if (slot->upload_requested)
					slot->retry_ms = monotonic_ms() + 50;
				return;
			}
		}
		/* The broker may finish while the upload exchange is waiting for
		 * its acknowledgement. Deliver that response instead of replacing
		 * it with a local upload failure. */
		if (slot->cancelled || app.exited ||
		    (slot->ready && slot->response.event == MRE_HTTP_DONE))
			return;
		send_control((struct mre_control_message){
			.opcode = MRE_CONTROL_HTTP_CANCEL,
			.http_id = slot->id,
		});
		http_finish(slot, true);
		return;
	}
	bool invalid = slot->async_compat && !slot->response_started &&
		       !http_async_response_valid(response);
	session->status = response->status;
	if (!slot->response_started) {
		slot->response_started = true;
		session->header_bytes = (int32_t)response->header_bytes;
		memcpy(session->headers, response->headers,
		       response->header_bytes);
		session->ip_address_bytes = response->address_bytes;
		memcpy(session->ip_address, response->address,
		       sizeof(session->ip_address));
		if (!response->transport && !invalid) {
			http_notify(slot, 4, 0);
			http_notify(slot, 5, 0);
		}
	}
	if (response->body_bytes && !response->transport && !invalid &&
	    !slot->chunk_notified)
		http_notify(slot, 6, 0);
	if (slot->cancelled || app.exited)
		return;
	bool failed = response->transport != 0 || invalid;
	if (!failed && slot->receiver &&
	    (!slot->chunk_notified || slot->received < response->body_bytes)) {
		slot->chunk_notified = true;
		uint32_t before = slot->received;
		int32_t result = (int32_t)callback_call(slot->receiver,
							slot->handle, 0, 0, 0);
		if (slot->cancelled || app.exited)
			return;
		failed = result < 0;
		if (!failed && slot->received == before &&
		    slot->received < response->body_bytes)
			slot->retry_ms = monotonic_ms() + 50;
		else
			slot->retry_ms = 0;
	} else if (!failed && !slot->receiver) {
		failed = !http_append_response(slot);
	}
	if (!failed && response->event == MRE_HTTP_DATA) {
		if (slot->receiver && slot->received != response->body_bytes)
			return;
		if (http_continue(slot))
			return;
		failed = true;
	}
	if (!failed && slot->receiver && slot->received != response->body_bytes)
		return;
	if (failed && response->event != MRE_HTTP_DONE)
		send_control((struct mre_control_message){
			.opcode = MRE_CONTROL_HTTP_CANCEL,
			.http_id = slot->id,
		});
	http_finish(slot, failed);
}

static bool http_url_unreserved(unsigned char byte)
{
	return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
	       (byte >= '0' && byte <= '9') || byte == '-' || byte == '_' ||
	       byte == '.' || byte == '~';
}

static int http_hex_value(unsigned char byte)
{
	if (byte >= '0' && byte <= '9')
		return byte - '0';
	if (byte >= 'a' && byte <= 'f')
		return byte - 'a' + 10;
	if (byte >= 'A' && byte <= 'F')
		return byte - 'A' + 10;
	return -1;
}

static uint32_t http_url_codec(char *out, uint32_t capacity, const char *in,
			       bool encode)
{
	if (!capacity || !guest_data(out, capacity, PF_W))
		return 0;
	size_t length = 0;
	while (length < MRE_FILE_BYTES) {
		const char *byte = (const char *)((uintptr_t)in + length);
		if (!guest_data(byte, 1, PF_R))
			return 0;
		if (!*byte)
			break;
		++length;
	}
	if (length == MRE_FILE_BYTES)
		return 0;
	size_t bound = encode ? length * 3 + 1 : length + 1;
	size_t temporary_bytes = bound < capacity ? bound : capacity;
	char *temporary = malloc(temporary_bytes);
	if (!temporary)
		return 0;
	size_t output = 0;
	for (size_t i = 0; i < length; ++i) {
		unsigned char byte = (unsigned char)in[i];
		if (encode && !http_url_unreserved(byte)) {
			static const char hex[] = "0123456789ABCDEF";
			if (temporary_bytes - output < 4)
				goto failure;
			temporary[output++] = '%';
			temporary[output++] = hex[byte >> 4];
			temporary[output++] = hex[byte & 15];
			continue;
		}
		if (!encode && byte == '%') {
			if (i + 2 >= length)
				goto failure;
			int high = http_hex_value((unsigned char)in[i + 1]);
			int low = http_hex_value((unsigned char)in[i + 2]);
			if (high < 0 || low < 0 || !(high || low))
				goto failure;
			byte = (unsigned char)(high * 16 + low);
			i += 2;
		}
		if (temporary_bytes - output < 2)
			goto failure;
		temporary[output++] = (char)byte;
	}
	temporary[output] = 0;
	memcpy(out, temporary, output + 1);
	free(temporary);
	return (uint32_t)output;
failure:
	free(temporary);
	return 0;
}

uint32_t MRE_ABI host_url_encode_gb2312(char *out, uint32_t size,
					const char *in)
{
	check_guest_api_stack();
	return http_url_codec(out, size, in, true);
}

uint32_t MRE_ABI host_url_decode_gb2312(char *out, uint32_t size,
					const char *in)
{
	check_guest_api_stack();
	return http_url_codec(out, size, in, false);
}

#include "native-https.inc"

/* Retry callbacks after a short delay only when they made no progress. A
 * sender should call send_data; a receiver should consume with recv_data.
 * A nonnegative return without doing so defers the same window, while a
 * negative return aborts it. Partial consumption is notified again promptly. */
static int native_http_timeout_ms(uint64_t now)
{
	int timeout = -1;
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i) {
		const struct native_http_slot *slot = &http_slots[i];
		if (!slot->handle || slot->cancelled || !slot->retry_ms ||
		    (!slot->ready && !slot->upload_requested))
			continue;
		uint64_t delay = slot->retry_ms > now ? slot->retry_ms - now :
							0;
		int candidate = delay > INT32_MAX ? INT32_MAX : (int)delay;
		if (timeout < 0 || candidate < timeout)
			timeout = candidate;
	}
	return timeout;
}

static int native_http_response_pending(void)
{
	if (https_callbacks_pending())
		return 1;
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS; ++i)
		if (http_dispatch_pending(&http_slots[i]))
			return 1;
	return 0;
}

static void native_http_dispatch_response(void)
{
	if (app.phase)
		fail("HTTP callback attempted guest reentry");
	if (app.exited) {
		native_http_cancel_all();
		return;
	}
	https_dispatch_callbacks();
	for (size_t i = 0; i < MRE_HTTP_TRANSFERS && !app.exited; ++i) {
		struct native_http_slot *slot = &http_slots[i];
		if (!http_dispatch_pending(slot))
			continue;
		slot->dispatching = true;
		if (slot->kind == HTTP_CHANNEL)
			https_dispatch_transfer(slot);
		else
			http_dispatch_legacy(slot);
		slot->dispatching = false;
		if (slot->cancelled)
			http_release(slot);
	}
}
