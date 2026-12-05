/* SPDX-License-Identifier: 0BSD */
struct sdk_udp_address {
	int16_t size;
	uint16_t port;
	uint8_t address[28];
};

struct sdk_bsd_address {
	uint16_t family, port;
	union {
		struct {
			uint8_t ip[4], padding[8];
		} ipv4;
		struct {
			uint32_t flow_info;
			uint8_t ip[16];
			uint32_t scope;
		} ipv6;
	};
};

struct sdk_fd_set {
	uint8_t bits[MRE_SOCKET_BSD_COUNT];
};

struct sdk_socket_timeval {
	uint32_t seconds, microseconds;
};

struct sdk_dns_v4 {
	uint8_t addresses[5][4];
	int32_t count, error;
};

struct sdk_dns_v6 {
	uint8_t addresses[5][16];
	int32_t count, error;
};

struct sdk_addrinfo {
	int32_t flags, family, socktype, protocol;
	uint32_t addrlen;
	char *canonname;
	struct sdk_udp_address *address;
	struct sdk_addrinfo *next;
};

struct sdk_dns_indication {
	uint8_t ref_count;
	uint16_t length;
	int8_t error;
	int32_t detail_cause, request_id;
	uint32_t account;
	uint8_t access_id;
	int32_t result;
	struct sdk_addrinfo *addresses;
};

struct sdk_dns_addresses {
	struct sdk_addrinfo info[MRE_SOCKET_DNS_ADDRESSES];
	struct sdk_udp_address address[MRE_SOCKET_DNS_ADDRESSES];
};

struct sdk_ssl_connection {
	const char *host;
	int32_t port;
	event_fn callback;
	int32_t auth;
	const char *ua;
};

_Static_assert(sizeof(struct sdk_udp_address) == 32, "UDP address ABI");
_Static_assert(sizeof(struct sdk_bsd_address) == 28, "BSD address fields ABI");
_Static_assert(sizeof(struct sdk_fd_set) == 25, "select set ABI");
_Static_assert(sizeof(struct sdk_socket_timeval) == 8, "select timeout ABI");
_Static_assert(sizeof(struct sdk_dns_v4) == 28, "IPv4 DNS ABI");
_Static_assert(sizeof(struct sdk_dns_v6) == 88, "IPv6 DNS ABI");
_Static_assert(sizeof(struct sdk_addrinfo) == 32, "DNS address info ABI");
_Static_assert(sizeof(struct sdk_dns_indication) == 32 &&
		       offsetof(struct sdk_dns_indication, request_id) == 12 &&
		       offsetof(struct sdk_dns_indication, addresses) == 28,
	       "DNS indication ABI");
_Static_assert(sizeof(struct sdk_ssl_connection) == 20, "TLS context ABI");

enum sdk_dns_kind {
	SDK_DNS_V4,
	SDK_DNS_V6,
	SDK_DNS_ADDRINFO,
};

struct native_socket_slot {
	int32_t handle;
	event_fn callback;
	uint16_t events;
	uint32_t kind;
	bool tls_pending;
};

struct native_dns_slot {
	uint32_t id, account;
	uintptr_t callback, user_data;
	int32_t request_id, access_id, type, protocol;
	enum sdk_dns_kind kind;
	bool ready;
};

static struct {
	uint32_t sequence;
	int32_t last_error;
	struct native_socket_slot slots[MRE_SOCKET_EVENT_COUNT];
	struct native_dns_slot dns[MRE_SOCKET_DNS_COUNT];
	struct mre_socket_request request;
	struct mre_socket_response response;
	char *inet_text;
	struct sdk_dns_addresses *dns_addresses;
} native_sockets;

static bool native_socket_active(void)
{
	for (size_t i = 0; i < MRE_SOCKET_EVENT_COUNT; ++i)
		if (native_sockets.slots[i].handle)
			return true;
	for (size_t i = 0; i < MRE_SOCKET_DNS_COUNT; ++i)
		if (native_sockets.dns[i].id)
			return true;
	return false;
}

static bool wait_for_viewer_sequence(enum mre_control_opcode expected,
				     uint32_t sequence);

static int32_t socket_failure(int32_t error)
{
	native_sockets.last_error = error;
	return error;
}

static struct mre_socket_request *
socket_prepare_request(uint32_t operation, uint32_t kind, int32_t handle)
{
	if (!app.shared || app.exited) {
		socket_failure(MRE_SOCKET_BEARER);
		return NULL;
	}
	struct mre_socket_request *request = &native_sockets.request;

	memset(request, 0, offsetof(struct mre_socket_request, data));
	request->operation = operation;
	request->kind = kind;
	request->handle = handle;
	return request;
}

static struct mre_socket_request *socket_request(uint32_t operation,
						 uint32_t kind, int32_t handle)
{
	check_guest_api_stack();
	return socket_prepare_request(operation, kind, handle);
}

static int32_t socket_exchange(void)
{
	if (native_sockets.sequence == INT32_MAX)
		return socket_failure(MRE_SOCKET_LIMIT);
	uint32_t sequence = ++native_sockets.sequence;

	native_sockets.request.sequence = sequence;
	if (!mre_socket_encode_request(&app.shared->socket_request_meta,
				       &native_sockets.request))
		fail("invalid socket request metadata");
	if (native_sockets.request.operation != MRE_SOCKET_SET_OPTION &&
	    native_sockets.request.operation != MRE_SOCKET_GET_OPTION)
		memcpy(app.shared->socket_request_data,
		       native_sockets.request.data,
		       native_sockets.request.length);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	send_control((struct mre_control_message){
		.opcode = MRE_CONTROL_SOCKET_REQUEST,
		.sequence = sequence,
	});
	if (!wait_for_viewer_sequence(MRE_CONTROL_SOCKET_REPLY, sequence))
		_exit(0);
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	struct mre_socket_response *response = &native_sockets.response;
	struct mre_socket_meta meta;

	memcpy(&meta, &app.shared->socket_response_meta, sizeof(meta));
	if (!mre_socket_decode_response(&meta, response) ||
	    response->sequence != sequence ||
	    response->length > MRE_SOCKET_DATA_BYTES)
		fail("socket response sequence or length mismatch");
	if (native_sockets.request.operation != MRE_SOCKET_GET_OPTION)
		memcpy(response->data, app.shared->socket_response_data,
		       response->length);
	native_sockets.last_error = response->error;
	return response->result;
}

static bool socket_wifi(bool connected)
{
	struct mre_socket_request *request =
		socket_request(MRE_SOCKET_WIFI, 0, 0);
	if (!request)
		return false;
	request->argument = connected;
	return socket_exchange() > 0;
}

int32_t MRE_ABI host_is_support_wifi(void)
{
	return socket_wifi(false);
}

int32_t MRE_ABI host_wifi_is_connected(void)
{
	return socket_wifi(true);
}

int32_t MRE_ABI host_get_encoded_dtacct_id(int32_t apn, uint32_t *id)
{
	check_guest_api_stack();
	if (!guest_data(id, sizeof(*id), PF_W))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	if (apn != 1 && (apn != 3 || !socket_wifi(false)))
		return socket_failure(MRE_SOCKET_ACCOUNT);
	uint32_t account = (uint32_t)apn;

	memcpy(id, &account, sizeof(account));
	return 0;
}

static bool socket_string(const char *guest, char *out, size_t capacity)
{
	uintptr_t first = (uintptr_t)guest;

	if (!first || first > UINTPTR_MAX - (capacity - 1))
		return false;
	for (size_t i = 0; i < capacity; ++i) {
		const char *byte = (const char *)(first + i);

		if (!guest_data(byte, 1, PF_R))
			return false;
		out[i] = *byte;
		if (!out[i])
			return i != 0;
	}
	return false;
}

static struct native_socket_slot *socket_slot(int32_t handle)
{
	for (size_t i = 0; i < MRE_SOCKET_EVENT_COUNT; ++i) {
		if (native_sockets.slots[i].handle == handle)
			return &native_sockets.slots[i];
	}
	return NULL;
}

static int32_t socket_event_open(uint32_t kind, event_fn callback)
{
	if (!guest_code((uintptr_t)callback))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	struct native_socket_slot *slot = socket_slot(0);

	if (!slot)
		return socket_failure(MRE_SOCKET_LIMIT);
	int32_t handle = socket_exchange();

	if (handle >= MRE_SOCKET_BSD_COUNT) {
		*slot = (struct native_socket_slot){
			.handle = handle,
			.callback = callback,
			.kind = kind,
			.tls_pending = kind == MRE_SOCKET_LEGACY_TLS,
		};
	} else if (handle >= 0) {
		fail("network service returned invalid event handle");
	}
	return handle;
}

static int32_t socket_close(uint32_t kind, int32_t handle)
{
	if (!socket_request(MRE_SOCKET_CLOSE, kind, handle))
		return native_sockets.last_error;
	int32_t result = socket_exchange();

	if (kind != MRE_SOCKET_BSD && handle >= MRE_SOCKET_BSD_COUNT) {
		struct native_socket_slot *slot = socket_slot(handle);

		if (slot && slot->kind == kind)
			*slot = (struct native_socket_slot){ 0 };
	}
	return result;
}

static int socket_address_read(const void *guest, int32_t bytes,
			       struct mre_socket_address *address)
{
	struct sdk_bsd_address value = { 0 };
	size_t need;

	if (bytes < (int32_t)sizeof(value.family) ||
	    !guest_data(guest, sizeof(value.family), PF_R))
		return MRE_SOCKET_ARGUMENT;
	memcpy(&value.family, guest, sizeof(value.family));
	switch (value.family) {
	case MRE_SOCKET_IPV4:
		need = 16;
		break;
	case MRE_SOCKET_IPV6:
		need = 28;
		break;
	default:
		return MRE_SOCKET_ARGUMENT;
	}
	if ((size_t)bytes < need || !guest_data(guest, need, PF_R))
		return MRE_SOCKET_ARGUMENT;
	memcpy(&value, guest, need);
	address->family = value.family;
	address->port = ntohs(value.port);
	if (value.family == MRE_SOCKET_IPV4) {
		memcpy(address->bytes, value.ipv4.ip, sizeof(value.ipv4.ip));
	} else {
		memcpy(address->bytes, value.ipv6.ip, sizeof(value.ipv6.ip));
		address->flow_info = value.ipv6.flow_info;
		address->scope = value.ipv6.scope;
	}
	return 0;
}

static bool socket_address_output(void *address, const int32_t *size,
				  int32_t *out)
{
	if (!address && !size) {
		*out = 0;
		return true;
	}
	if (!guest_data(size, sizeof(*size), PF_R | PF_W))
		return false;
	memcpy(out, size, sizeof(*out));
	return *out >= 0 && guest_data(address, (size_t)*out, PF_W);
}

static void socket_address_write(const struct mre_socket_address *address,
				 void *guest, int32_t *size, int32_t capacity)
{
	if (!guest)
		return;
	struct sdk_bsd_address value = { .family = (uint16_t)address->family,
					 .port = htons(address->port) };
	int32_t need;

	if (address->family == MRE_SOCKET_IPV4) {
		need = 16;
		memcpy(value.ipv4.ip, address->bytes, sizeof(value.ipv4.ip));
	} else {
		need = capacity >= 32 ? 32 : 28;
		memcpy(value.ipv6.ip, address->bytes, sizeof(value.ipv6.ip));
		value.ipv6.flow_info = address->flow_info;
		value.ipv6.scope = address->scope;
	}
	size_t copied = (size_t)(capacity < need ? capacity : need);
	memcpy(guest, &value, copied > sizeof(value) ? sizeof(value) : copied);
	if (copied > sizeof(value))
		memset((uint8_t *)guest + sizeof(value), 0,
		       copied - sizeof(value));
	memcpy(size, &need, sizeof(need));
}

static int32_t socket_data(struct mre_socket_request *request, void *buffer,
			   int32_t length)
{
	if (!request)
		return native_sockets.last_error;
	bool send_data = request->operation == MRE_SOCKET_SEND ||
			 request->operation == MRE_SOCKET_SENDTO ||
			 request->operation == MRE_SOCKET_TLS_CA;
	bool whole = request->operation == MRE_SOCKET_SENDTO ||
		     request->operation == MRE_SOCKET_TLS_CA;

	if (length < 0 || (length && !guest_data(buffer, (size_t)length,
						 send_data ? PF_R : PF_W)))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	if (whole && (uint32_t)length > MRE_SOCKET_DATA_BYTES)
		return socket_failure(MRE_SOCKET_SIZE);
	request->length = (uint32_t)length > MRE_SOCKET_DATA_BYTES ?
				  MRE_SOCKET_DATA_BYTES :
				  (uint32_t)length;
	if (send_data && request->length)
		memcpy(request->data, buffer, request->length);
	int32_t result = socket_exchange();

	if (!send_data && result > 0) {
		const struct mre_socket_response *response =
			&native_sockets.response;

		if (response->length != (uint32_t)result ||
		    response->length > request->length)
			fail("socket response exceeds requested buffer");
		memcpy(buffer, response->data, response->length);
	}
	return result;
}

int32_t MRE_ABI host_tcp_connect(const char *host, int32_t port, int32_t apn,
				 event_fn callback)
{
	struct mre_socket_request *request =
		socket_request(MRE_SOCKET_TCP, MRE_SOCKET_LEGACY_TCP, 0);

	if (!request || port <= 0 || port > 65535 || apn < 1 || apn > 6 ||
	    !socket_string(host, request->host, sizeof(request->host)))
		return -2;
	request->address.port = (uint16_t)port;
	request->account = (uint32_t)apn;
	int32_t result = socket_event_open(MRE_SOCKET_LEGACY_TCP, callback);

	return result == MRE_SOCKET_LIMIT ? -1 : (result < 0 ? -2 : result);
}

void MRE_ABI host_tcp_close(int32_t handle)
{
	(void)socket_close(MRE_SOCKET_LEGACY_TCP, handle);
}

int32_t MRE_ABI host_tcp_read(int32_t handle, void *buffer, int32_t bytes)
{
	int32_t result =
		socket_data(socket_request(MRE_SOCKET_RECEIVE,
					   MRE_SOCKET_LEGACY_TCP, handle),
			    buffer, bytes);

	if (result == MRE_SOCKET_WOULD_BLOCK)
		return 0;
	if (bytes > 0 && result == 0)
		return -1;
	return result;
}

int32_t MRE_ABI host_tcp_write(int32_t handle, void *buffer, int32_t bytes)
{
	int32_t result = socket_data(
		socket_request(MRE_SOCKET_SEND, MRE_SOCKET_LEGACY_TCP, handle),
		buffer, bytes);

	return result == MRE_SOCKET_WOULD_BLOCK ? 0 : result;
}

int32_t MRE_ABI host_udp_create(int32_t port, int32_t apn, event_fn callback,
				int32_t loopback)
{
	struct mre_socket_request *request =
		socket_request(MRE_SOCKET_UDP, MRE_SOCKET_LEGACY_UDP, 0);

	if (!request || port < 0 || port > 65535 || apn < 1 || apn > 6)
		return MRE_SOCKET_ARGUMENT;
	request->address.port = (uint16_t)port;
	request->address.family = MRE_SOCKET_IPV4;
	request->account = (uint32_t)apn;
	request->argument = loopback;
	return socket_event_open(MRE_SOCKET_LEGACY_UDP, callback);
}

static struct sdk_udp_address
sdk_udp_address(const struct mre_socket_address *address)
{
	struct sdk_udp_address result = {
		.size = address->family == MRE_SOCKET_IPV4 ? 4 : 16,
		.port = address->port,
	};

	memcpy(result.address, address->bytes, (size_t)result.size);
	return result;
}

int32_t MRE_ABI host_udp_sendto(int32_t handle, const void *buffer,
				int32_t bytes,
				const struct sdk_udp_address *address)
{
	struct mre_socket_request *request = socket_request(
		MRE_SOCKET_SENDTO, MRE_SOCKET_LEGACY_UDP, handle);

	if (!request)
		return native_sockets.last_error;
	struct sdk_udp_address copied;

	if (!guest_data(address, sizeof(copied), PF_R))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	memcpy(&copied, address, sizeof(copied));
	if (copied.size != 4)
		return socket_failure(MRE_SOCKET_ARGUMENT);
	request->address.port = copied.port;
	memcpy(request->address.bytes, copied.address, 4);
	return socket_data(request, (void *)buffer, bytes);
}

int32_t MRE_ABI host_udp_recvfrom(int32_t handle, void *buffer, int32_t bytes,
				  struct sdk_udp_address *address)
{
	struct mre_socket_request *request = socket_request(
		MRE_SOCKET_RECEIVEFROM, MRE_SOCKET_LEGACY_UDP, handle);

	if (address && !guest_data(address, sizeof(*address), PF_W))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	int32_t result = socket_data(request, buffer, bytes);

	if (result >= 0 && address) {
		struct sdk_udp_address copied =
			sdk_udp_address(&native_sockets.response.address);

		memcpy(address, &copied, sizeof(copied));
	}
	return result;
}

int32_t MRE_ABI host_udp_close(int32_t handle)
{
	return socket_close(MRE_SOCKET_LEGACY_UDP, handle);
}

int32_t MRE_ABI host_socket_ex(int32_t family, int32_t type, int32_t protocol,
			       uint32_t account)
{
	struct mre_socket_request *request =
		socket_request(MRE_SOCKET_OPEN, MRE_SOCKET_BSD, 0);

	if (!request)
		return native_sockets.last_error;
	request->address.family = (uint32_t)family;
	request->argument = type;
	request->flags = protocol;
	request->account = account;
	return socket_exchange();
}

int32_t MRE_ABI host_socket(int32_t family, int32_t type, int32_t protocol)
{
	return host_socket_ex(family, type, protocol, 0);
}

int32_t MRE_ABI host_closesocket(int32_t handle)
{
	return socket_close(MRE_SOCKET_BSD, handle);
}

static int32_t socket_input_address(uint32_t operation, int32_t handle,
				    const void *address, int32_t length,
				    int32_t argument)
{
	struct mre_socket_request *request =
		socket_request(operation, MRE_SOCKET_BSD, handle);

	if (!request)
		return native_sockets.last_error;
	int result = socket_address_read(address, length, &request->address);

	if (result < 0)
		return socket_failure(result);
	request->argument = argument;
	return socket_exchange();
}

int32_t MRE_ABI host_bind(int32_t handle, const void *address, int32_t length,
			  int32_t type)
{
	return socket_input_address(MRE_SOCKET_BIND, handle, address, length,
				    type);
}

int32_t MRE_ABI host_connect(int32_t handle, void *address, int32_t length)
{
	return socket_input_address(MRE_SOCKET_CONNECT, handle, address, length,
				    0);
}

static int32_t socket_argument(uint32_t operation, int32_t handle,
			       int32_t argument)
{
	struct mre_socket_request *request =
		socket_request(operation, MRE_SOCKET_BSD, handle);

	if (!request)
		return native_sockets.last_error;
	request->argument = argument;
	return socket_exchange();
}

int32_t MRE_ABI host_listen(int32_t handle, int32_t backlog)
{
	return socket_argument(MRE_SOCKET_LISTEN, handle, backlog);
}

int32_t MRE_ABI host_shutdown(int32_t handle, int32_t how)
{
	return socket_argument(MRE_SOCKET_SHUTDOWN, handle, how);
}

static int32_t socket_output_address(uint32_t operation, int32_t handle,
				     void *address, int32_t *length)
{
	struct mre_socket_request *request =
		socket_request(operation, MRE_SOCKET_BSD, handle);
	int32_t capacity;

	if (!request)
		return native_sockets.last_error;
	if ((!address && operation != MRE_SOCKET_ACCEPT) ||
	    !socket_address_output(address, length, &capacity))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	int32_t result = socket_exchange();

	if (result >= 0)
		socket_address_write(&native_sockets.response.address, address,
				     length, capacity);
	return result;
}

int32_t MRE_ABI host_accept(int32_t handle, void *address, int32_t *length)
{
	return socket_output_address(MRE_SOCKET_ACCEPT, handle, address,
				     length);
}

int32_t MRE_ABI host_getsockname(int32_t handle, void *address, int32_t *length)
{
	return socket_output_address(MRE_SOCKET_LOCAL, handle, address, length);
}

int32_t MRE_ABI host_getpeername(int32_t handle, void *address, int32_t *length)
{
	return socket_output_address(MRE_SOCKET_PEER, handle, address, length);
}

int32_t MRE_ABI host_send(int32_t handle, const void *buffer, int32_t bytes,
			  int32_t flags)
{
	struct mre_socket_request *request =
		socket_request(MRE_SOCKET_SEND, MRE_SOCKET_BSD, handle);

	if (request)
		request->flags = flags;
	return socket_data(request, (void *)buffer, bytes);
}

int32_t MRE_ABI host_recv(int32_t handle, void *buffer, int32_t bytes,
			  int32_t flags)
{
	struct mre_socket_request *request =
		socket_request(MRE_SOCKET_RECEIVE, MRE_SOCKET_BSD, handle);

	if (request)
		request->flags = flags;
	return socket_data(request, buffer, bytes);
}

int32_t MRE_ABI host_sendto(int32_t handle, const void *buffer, int32_t bytes,
			    int32_t flags, const void *address, int32_t length)
{
	struct mre_socket_request *request =
		socket_request(MRE_SOCKET_SENDTO, MRE_SOCKET_BSD, handle);

	if (!request)
		return native_sockets.last_error;
	int result = socket_address_read(address, length, &request->address);

	if (result < 0)
		return socket_failure(result);
	request->flags = flags;
	return socket_data(request, (void *)buffer, bytes);
}

int32_t MRE_ABI host_recvfrom(int32_t handle, void *buffer, int32_t bytes,
			      int32_t flags, void *address, int32_t *length)
{
	struct mre_socket_request *request = socket_request(
		address ? MRE_SOCKET_RECEIVEFROM : MRE_SOCKET_RECEIVE,
		MRE_SOCKET_BSD, handle);
	int32_t capacity;

	if (!request)
		return native_sockets.last_error;
	if (!socket_address_output(address, length, &capacity))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	request->flags = flags;
	int32_t result = socket_data(request, buffer, bytes);

	if (result >= 0)
		socket_address_write(&native_sockets.response.address, address,
				     length, capacity);
	return result;
}

static bool socket_select_read(const struct sdk_fd_set *set, int32_t count,
			       uint32_t *mask)
{
	if (!set)
		return true;
	if (!guest_data(set, sizeof(*set), PF_R | PF_W))
		return false;
	for (int32_t i = 0; i < count; ++i) {
		if (set->bits[i] & 1)
			*mask |= 1U << i;
	}
	return true;
}

static void socket_select_write(struct sdk_fd_set *set, uint32_t ready)
{
	if (!set)
		return;
	for (size_t i = 0; i < sizeof(set->bits); ++i)
		set->bits[i] = (set->bits[i] & 1U) |
			       ((ready & (1U << i)) ? 2U : 0U);
}

int32_t MRE_ABI host_select(int32_t count, struct sdk_fd_set *read_set,
			    struct sdk_fd_set *write_set,
			    struct sdk_fd_set *except_set,
			    const struct sdk_socket_timeval *timeout)
{
	struct mre_socket_request *request =
		socket_request(MRE_SOCKET_SELECT, MRE_SOCKET_BSD, 0);

	if (!request)
		return native_sockets.last_error;
	if (count < 0 || count > MRE_SOCKET_BSD_COUNT ||
	    !socket_select_read(read_set, count, &request->select.read) ||
	    !socket_select_read(write_set, count, &request->select.write) ||
	    !socket_select_read(except_set, count, &request->select.except))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	request->timeout_ms = UINT64_MAX;
	if (timeout) {
		struct sdk_socket_timeval copied;

		if (!guest_data(timeout, sizeof(copied), PF_R))
			return socket_failure(MRE_SOCKET_ARGUMENT);
		memcpy(&copied, timeout, sizeof(copied));
		if (copied.microseconds >= 1000000)
			return socket_failure(MRE_SOCKET_ARGUMENT);
		request->timeout_ms = (uint64_t)copied.seconds * 1000U +
				      (copied.microseconds + 999U) / 1000U;
	}
	int32_t result = socket_exchange();

	if (result >= 0) {
		const struct mre_socket_select *set =
			&native_sockets.response.select;

		socket_select_write(read_set, set->read);
		socket_select_write(write_set, set->write);
		socket_select_write(except_set, set->except);
	}
	return result;
}

static int32_t socket_guest_option(uint32_t operation, int32_t handle,
				   uint32_t option, void *value, uint8_t size)
{
	struct mre_socket_request *request =
		socket_request(operation, MRE_SOCKET_BSD, handle);
	bool set = operation == MRE_SOCKET_SET_OPTION;

	if (!request)
		return native_sockets.last_error;
	if (!size || !guest_data(value, size, set ? PF_R : PF_W))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	request->option = option;
	request->length = size;
	if (set && option == (1U << 1) && size == 4) {
		uint16_t packed[2];

		memcpy(packed, value, sizeof(packed));
		request->option_value.linger_on = packed[0];
		request->option_value.linger_seconds = packed[1];
	} else if (set && size == 1) {
		request->option_value.scalar = *(const uint8_t *)value;
	} else if (set && size == 4) {
		memcpy(&request->option_value.scalar, value, 4);
	}
	int32_t result = socket_exchange();

	if (result == 0 && !set) {
		if (native_sockets.response.length != size ||
		    (size != 1 && size != 4) ||
		    (option == (1U << 1) && size != 4))
			fail("socket option reply length mismatch");
		const struct mre_socket_option_value *reply =
			&native_sockets.response.option_value;

		if (option == (1U << 1)) {
			uint16_t packed[2] = { reply->linger_on,
					       reply->linger_seconds };

			memcpy(value, packed, sizeof(packed));
		} else if (size == 1) {
			uint8_t scalar = (uint8_t)reply->scalar;

			memcpy(value, &scalar, sizeof(scalar));
		} else {
			memcpy(value, &reply->scalar, sizeof(reply->scalar));
		}
	}
	return result;
}

int32_t MRE_ABI host_setsockopt(int32_t handle, uint32_t option, void *value,
				uint8_t size)
{
	return socket_guest_option(MRE_SOCKET_SET_OPTION, handle, option, value,
				   size);
}

int32_t MRE_ABI host_getsockopt(int32_t handle, uint32_t option, void *value,
				uint8_t size)
{
	return socket_guest_option(MRE_SOCKET_GET_OPTION, handle, option, value,
				   size);
}

static int32_t socket_local_ip(int8_t handle, uint8_t *ip, uint32_t family)
{
	if (!socket_request(MRE_SOCKET_LOCAL, MRE_SOCKET_BSD, handle))
		return native_sockets.last_error;
	size_t size = family == MRE_SOCKET_IPV4 ? 4 : 16;

	if (!guest_data(ip, size, PF_W))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	int32_t result = socket_exchange();

	if (result < 0)
		return result;
	if (native_sockets.response.address.family != family)
		return socket_failure(MRE_SOCKET_ARGUMENT);
	memcpy(ip, native_sockets.response.address.bytes, size);
	return 0;
}

int32_t MRE_ABI host_soc_get_account_localip(int8_t handle, uint8_t *ip)
{
	return socket_local_ip(handle, ip, MRE_SOCKET_IPV4);
}

int32_t MRE_ABI host_soc_get_account_localipv6(int8_t handle, uint8_t *ip)
{
	return socket_local_ip(handle, ip, MRE_SOCKET_IPV6);
}

uint32_t MRE_ABI host_htonl(uint32_t word)
{
	check_guest_api_stack();
	return htonl(word);
}

uint16_t MRE_ABI host_htons(uint16_t word)
{
	check_guest_api_stack();
	return htons(word);
}

uint32_t MRE_ABI host_inet_addr(const char *text)
{
	check_guest_api_stack();
	char copied[64];

	return socket_string(text, copied, sizeof(copied)) ? inet_addr(copied) :
							     UINT32_MAX;
}

char *MRE_ABI host_inet_ntoa(uint32_t ipv4)
{
	check_guest_api_stack();
	if (!guest_data(native_sockets.inet_text, INET_ADDRSTRLEN, PF_W))
		native_sockets.inet_text = host_malloc(INET_ADDRSTRLEN);
	if (!native_sockets.inet_text)
		return NULL;
	return (char *)inet_ntop(AF_INET, &ipv4, native_sockets.inet_text,
				 INET_ADDRSTRLEN);
}

int32_t MRE_ABI host_inet_pton(int32_t family, const char *text, void *dst)
{
	check_guest_api_stack();
	char copied[INET6_ADDRSTRLEN];

	if (family < 0 || family > 1 ||
	    !guest_data(dst, family == 0 ? 4 : 16, PF_W) ||
	    !socket_string(text, copied, sizeof(copied)) ||
	    (family == 1 && strchr(copied, '.')))
		return 0;
	return inet_pton(family == 0 ? AF_INET : AF_INET6, copied, dst) == 1;
}

const char *MRE_ABI host_inet_ntop(int32_t family, const void *src, char *dst,
				   uint8_t size)
{
	check_guest_api_stack();
	if (family < 0 || family > 1 || !size ||
	    !guest_data(src, family == 0 ? 4 : 16, PF_R) ||
	    !guest_data(dst, size, PF_W))
		return NULL;
	uint8_t bytes[16];

	memcpy(bytes, src, family == 0 ? 4 : 16);
	if (family == 1 &&
	    !memcmp(bytes, (uint8_t[12]){ [10] = 255, [11] = 255 }, 12))
		return NULL;
	return inet_ntop(family == 0 ? AF_INET : AF_INET6, bytes, dst, size);
}

int32_t MRE_ABI host_soc_get_last_error(void)
{
	check_guest_api_stack();
	return native_sockets.last_error;
}

static void dns_copy(void *destination, enum sdk_dns_kind kind, int32_t result)
{
	const struct mre_socket_response *response = &native_sockets.response;
	size_t count = result == 0 ? response->length : 0;

	if (count > MRE_SOCKET_DNS_ADDRESSES)
		fail("DNS reply address count exceeds SDK bound");
	if (kind == SDK_DNS_V4) {
		struct sdk_dns_v4 result_data = { .count = (int32_t)count,
						  .error = result };

		for (size_t i = 0; i < count; ++i)
			memcpy(result_data.addresses[i], response->dns[i].bytes,
			       4);
		memcpy(destination, &result_data, sizeof(result_data));
	} else {
		struct sdk_dns_v6 result_data = { .count = (int32_t)count,
						  .error = result };

		for (size_t i = 0; i < count; ++i)
			memcpy(result_data.addresses[i], response->dns[i].bytes,
			       16);
		memcpy(destination, &result_data, sizeof(result_data));
	}
}

static struct native_dns_slot *dns_slot(uint32_t id)
{
	for (size_t i = 0; i < MRE_SOCKET_DNS_COUNT; ++i) {
		if (native_sockets.dns[i].id == id)
			return &native_sockets.dns[i];
	}
	return NULL;
}

static int32_t dns_request(const char *host, uint32_t family,
			   const struct native_dns_slot *task)
{
	struct mre_socket_request *request =
		socket_request(MRE_SOCKET_DNS, MRE_SOCKET_BSD, 0);

	if (!request)
		return native_sockets.last_error;
	struct native_dns_slot *slot = NULL;

	if (task->callback) {
		if (!guest_code(task->callback))
			return socket_failure(MRE_SOCKET_ARGUMENT);
		slot = dns_slot(0);
		if (!slot)
			return socket_failure(MRE_SOCKET_LIMIT);
	}
	if (!socket_string(host, request->host, sizeof(request->host)))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	request->account = task->account;
	request->address.family = family;
	request->argument = task->callback != 0;
	debug_trace("DNS submit host='%s' account=%" PRIu32 " family=%" PRIu32
		    " mode=%s\n",
		    request->host, task->account, family,
		    task->callback ? "async" : "sync");
	int32_t result = socket_exchange();

	debug_trace("DNS submit result=%" PRId32 " id=%" PRIu32
		    " count=%" PRIu32 "\n",
		    result,
		    result == MRE_SOCKET_WOULD_BLOCK && slot ?
			    native_sockets.sequence :
			    0,
		    result == 0 ? native_sockets.response.length : 0);
	if (result == MRE_SOCKET_WOULD_BLOCK && slot) {
		*slot = *task;
		slot->id = native_sockets.sequence;
	}
	return result;
}

int32_t MRE_ABI host_soc_get_host_by_name(int32_t apn, const char *host,
					  struct sdk_dns_v4 *result,
					  uintptr_t callback)
{
	check_guest_api_stack();
	if (!guest_data(result, sizeof(*result), PF_W))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	struct native_dns_slot task = {
		.account = (uint32_t)apn,
		.callback = callback,
		.kind = SDK_DNS_V4,
	};
	int32_t status = dns_request(host, MRE_SOCKET_IPV4, &task);

	if (status == 0)
		dns_copy(result, task.kind, status);
	return status;
}

int32_t MRE_ABI host_soc_gethostbynamev6(int32_t apn, const char *host,
					 struct sdk_dns_v6 *result,
					 uintptr_t callback, void *user_data)
{
	check_guest_api_stack();
	if (!guest_data(result, sizeof(*result), PF_W))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	struct native_dns_slot task = {
		.account = (uint32_t)apn,
		.callback = callback,
		.user_data = (uintptr_t)user_data,
		.kind = SDK_DNS_V6,
	};
	int32_t status = dns_request(host, MRE_SOCKET_IPV6, &task);

	if (status == 0)
		dns_copy(result, task.kind, status);
	return status;
}

static struct sdk_addrinfo *
dns_build_addresses(struct sdk_dns_addresses *storage,
		    const struct native_dns_slot *task)
{
	const struct mre_socket_response *response = &native_sockets.response;
	size_t count = response->length;

	if (count > MRE_SOCKET_DNS_ADDRESSES)
		fail("address info reply count exceeds SDK bound");
	for (size_t i = 0; i < count; ++i) {
		const struct mre_socket_address *address = &response->dns[i];

		storage->address[i] = sdk_udp_address(address);
		storage->info[i] = (struct sdk_addrinfo){
			.family = (int32_t)address->family,
			.socktype = task->type,
			.protocol = task->protocol,
			.addrlen = (uint32_t)storage->address[i].size,
			.address = &storage->address[i],
			.next = i + 1 < count ? &storage->info[i + 1] : NULL,
		};
	}
	return count ? &storage->info[0] : NULL;
}

int32_t MRE_ABI host_soc_getaddrinfo(int32_t blocking, int32_t request_id,
				     const char *node, const char *service,
				     const struct sdk_addrinfo *hints,
				     struct sdk_addrinfo **result,
				     int32_t access_id, uint32_t account,
				     uintptr_t callback)
{
	check_guest_api_stack();
	if (blocking || service || !guest_code(callback) || access_id < 0 ||
	    access_id > UINT8_MAX || !guest_data(result, sizeof(*result), PF_W))
		return socket_failure(MRE_SOCKET_ARGUMENT);
	struct sdk_addrinfo copied = { .family = MRE_SOCKET_ANY };

	if (hints) {
		if (!guest_data(hints, sizeof(copied), PF_R))
			return socket_failure(MRE_SOCKET_ARGUMENT);
		memcpy(&copied, hints, sizeof(copied));
		if (copied.family < 0 || copied.family > MRE_SOCKET_ANY ||
		    copied.flags || copied.socktype < 0 ||
		    copied.socktype > 1 ||
		    (copied.protocol &&
		     copied.protocol != (copied.socktype ? 17 : 6)))
			return socket_failure(MRE_SOCKET_ARGUMENT);
	}
	struct native_dns_slot task = {
		.account = account,
		.callback = callback,
		.request_id = request_id,
		.access_id = access_id,
		.kind = SDK_DNS_ADDRINFO,
		.type = copied.socktype,
		.protocol = copied.protocol,
	};
	int32_t status = dns_request(node, (uint32_t)copied.family, &task);

	if (status == 0) {
		if (!guest_data(native_sockets.dns_addresses,
				sizeof(*native_sockets.dns_addresses), PF_W))
			native_sockets.dns_addresses = host_malloc(
				sizeof(*native_sockets.dns_addresses));
		if (!native_sockets.dns_addresses)
			return socket_failure(MRE_SOCKET_LIMIT);
		struct sdk_addrinfo *addresses = dns_build_addresses(
			native_sockets.dns_addresses, &task);

		memcpy(result, &addresses, sizeof(addresses));
	}
	return status;
}

int32_t MRE_ABI host_ssl_is_support(void)
{
	check_guest_api_stack();
	return app.shared != NULL;
}

int32_t MRE_ABI host_ssl_connect(const struct sdk_ssl_connection *ctx)
{
	struct mre_socket_request *request =
		socket_request(MRE_SOCKET_TLS, MRE_SOCKET_LEGACY_TLS, 0);
	struct sdk_ssl_connection connection;

	if (!request || !guest_data(ctx, sizeof(connection), PF_R))
		return -0x1800;
	memcpy(&connection, ctx, sizeof(connection));
	if (connection.port <= 0 || connection.port > 65535 ||
	    connection.auth < 0 || connection.auth > 2 ||
	    !socket_string(connection.host, request->host,
			   sizeof(request->host)))
		return -0x1800;
	request->argument = connection.auth;
	request->address.port = (uint16_t)connection.port;
	return socket_event_open(MRE_SOCKET_LEGACY_TLS, connection.callback);
}

int32_t MRE_ABI host_ssl_read(int32_t handle, void *buffer, int32_t bytes)
{
	return socket_data(socket_request(MRE_SOCKET_RECEIVE,
					  MRE_SOCKET_LEGACY_TLS, handle),
			   buffer, bytes);
}

int32_t MRE_ABI host_ssl_write(int32_t handle, const void *buffer,
			       int32_t bytes)
{
	return socket_data(socket_request(MRE_SOCKET_SEND,
					  MRE_SOCKET_LEGACY_TLS, handle),
			   (void *)buffer, bytes);
}

int32_t MRE_ABI host_ssl_close(int32_t handle)
{
	return socket_close(MRE_SOCKET_LEGACY_TLS, handle);
}

int32_t MRE_ABI host_ssl_load_ca(int32_t handle, const void *data,
				 int32_t bytes)
{
	return socket_data(socket_request(MRE_SOCKET_TLS_CA,
					  MRE_SOCKET_LEGACY_TLS, handle),
			   (void *)data, bytes);
}

int32_t MRE_ABI host_ssl_get_verify_result(int32_t handle)
{
	if (!socket_request(MRE_SOCKET_TLS_VERIFY, MRE_SOCKET_LEGACY_TLS,
			    handle))
		return native_sockets.last_error;
	return socket_exchange();
}

static int32_t ssl_base64(bool encode, uint8_t *dst, int32_t *dst_bytes,
			  const uint8_t *src, int32_t src_bytes)
{
	check_guest_api_stack();
	int32_t capacity;

	if (!guest_data(dst_bytes, sizeof(*dst_bytes), PF_R | PF_W) ||
	    src_bytes < 0 ||
	    (src_bytes && !guest_data(src, (size_t)src_bytes, PF_R)))
		return -0x1800;
	memcpy(&capacity, dst_bytes, sizeof(capacity));
	if (capacity < 0 ||
	    (capacity && !guest_data(dst, (size_t)capacity, PF_W)))
		return -0x1800;
	size_t written = 0;
	int result =
		encode ? mbedtls_base64_encode(dst, (size_t)capacity, &written,
					       src, (size_t)src_bytes) :
			 mbedtls_base64_decode(dst, (size_t)capacity, &written,
					       src, (size_t)src_bytes);
	int32_t length = (int32_t)written;

	memcpy(dst_bytes, &length, sizeof(length));
	switch (result) {
	case MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL:
		return -0x0010;
	case MBEDTLS_ERR_BASE64_INVALID_CHARACTER:
		return -0x0012;
	default:
		return result;
	}
}

int32_t MRE_ABI host_ssl_base64_encode(uint8_t *dst, int32_t *dst_bytes,
				       const uint8_t *src, int32_t src_bytes)
{
	return ssl_base64(true, dst, dst_bytes, src, src_bytes);
}

int32_t MRE_ABI host_ssl_base64_decode(uint8_t *dst, int32_t *dst_bytes,
				       const uint8_t *src, int32_t src_bytes)
{
	return ssl_base64(false, dst, dst_bytes, src, src_bytes);
}

int32_t MRE_ABI host_ssl_sha1_hmac(const uint8_t *key, int32_t key_len,
				   const uint8_t *input, int32_t input_len,
				   uint8_t *out)
{
	check_guest_api_stack();
	if (key_len < 0 || input_len < 0 ||
	    (key_len && !guest_data(key, (size_t)key_len, PF_R)) ||
	    (input_len && !guest_data(input, (size_t)input_len, PF_R)) ||
	    !guest_data(out, 20, PF_W))
		return -0x1800;
	uint8_t mac[20];
	int result = mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA1),
				     key, (size_t)key_len, input,
				     (size_t)input_len, mac);

	if (result == 0)
		memcpy(out, mac, sizeof(mac));
	return result ? -0x1000 : 0;
}

static void native_socket_receive(uint32_t handle, int32_t event)
{
	if (event == MRE_SOCKET_RESOLVED) {
		struct native_dns_slot *slot = dns_slot(handle);

		if (slot && handle)
			slot->ready = true;
		return;
	}
	if (handle < MRE_SOCKET_BSD_COUNT || handle > INT32_MAX ||
	    event < MRE_SOCKET_CONNECTED ||
	    event > MRE_SOCKET_CERTIFICATE_FAILED)
		return;
	struct native_socket_slot *slot = socket_slot((int32_t)handle);

	if (slot)
		slot->events |= (uint16_t)(1U << event);
}

static bool native_socket_pending(void)
{
	for (size_t i = 0; i < MRE_SOCKET_EVENT_COUNT; ++i) {
		if (native_sockets.slots[i].events)
			return true;
	}
	for (size_t i = 0; i < MRE_SOCKET_DNS_COUNT; ++i) {
		if (native_sockets.dns[i].ready)
			return true;
	}
	return false;
}

static void dns_dispatch(struct native_dns_slot *slot)
{
	struct native_dns_slot task = *slot;

	*slot = (struct native_dns_slot){ 0 };
	if (!socket_prepare_request(MRE_SOCKET_DNS_RESULT, MRE_SOCKET_BSD,
				    (int32_t)task.id))
		return;
	int32_t result = socket_exchange();
	void *scratch = app.stack_top - 512;

	debug_trace("DNS dispatch id=%" PRIu32 " account=%" PRIu32
		    " result=%" PRId32 " count=%" PRIu32 "\n",
		    task.id, task.account, result,
		    result == 0 ? native_sockets.response.length : 0);
	if (task.kind == SDK_DNS_ADDRINFO) {
		struct sdk_dns_indication *indication = scratch;
		struct sdk_dns_addresses *addresses = (void *)(indication + 1);

		*indication = (struct sdk_dns_indication){
			.ref_count = 1,
			.length = sizeof(*indication),
			.request_id = task.request_id,
			.account = task.account,
			.access_id = (uint8_t)task.access_id,
			.error = (int8_t)result,
			.result = result == 0,
			.addresses = result == 0 ? dns_build_addresses(
							   addresses, &task) :
						   NULL,
		};
		callback_call_at(task.callback, scratch, (uintptr_t)indication,
				 0, 0, 0);
	} else {
		dns_copy(scratch, task.kind, result);
		if (task.kind == SDK_DNS_V4)
			callback_call_at(task.callback, scratch,
					 (uintptr_t)scratch, 0, 0, 0);
		else
			callback_call_at(task.callback, scratch, 0,
					 (uintptr_t)scratch, task.user_data, 0);
	}
}

static void native_socket_dispatch(void)
{
	for (size_t i = 0; i < MRE_SOCKET_EVENT_COUNT && !app.exited; ++i) {
		struct native_socket_slot *slot = &native_sockets.slots[i];
		int32_t handle = slot->handle;

		for (int32_t event = MRE_SOCKET_CONNECTED;
		     slot->handle == handle && !app.exited &&
		     event <= MRE_SOCKET_CERTIFICATE_FAILED;
		     ++event) {
			uint16_t mask = (uint16_t)(1U << event);

			if (!(slot->events & mask))
				continue;
			slot->events &= (uint16_t)~mask;
			event_fn callback = slot->callback;

			if (event == MRE_SOCKET_BROKEN ||
			    event == MRE_SOCKET_HOST_NOT_FOUND) {
				native_sockets.last_error = MRE_SOCKET_BEARER;
				if (slot->kind != MRE_SOCKET_LEGACY_TLS)
					*slot = (struct native_socket_slot){ 0 };
			}
			if (callback)
				callback_call((uintptr_t)callback,
					      (uint32_t)handle, (uint32_t)event,
					      0, 0);
		}
	}
	for (size_t i = 0; i < MRE_SOCKET_DNS_COUNT && !app.exited; ++i) {
		if (native_sockets.dns[i].ready)
			dns_dispatch(&native_sockets.dns[i]);
	}
}

/* Allow a guest to install its trust chain before yielding for CONNECTED. */
static void native_socket_start_tls(void)
{
	int32_t last_error = native_sockets.last_error;

	for (size_t i = 0; i < MRE_SOCKET_EVENT_COUNT; ++i) {
		struct native_socket_slot *slot = &native_sockets.slots[i];

		if (!slot->tls_pending)
			continue;
		slot->tls_pending = false;
		if (socket_prepare_request(MRE_SOCKET_TLS_START,
					   MRE_SOCKET_LEGACY_TLS, slot->handle))
			(void)socket_exchange();
	}
	native_sockets.last_error = last_error;
}

static void native_socket_cleanup(void)
{
	memset(&native_sockets, 0, sizeof(native_sockets));
}

static uintptr_t socket_resolve(const char *name)
{
#define MRE_SOCKET_API(symbol, function, words) \
	if (!strcmp(name, symbol))              \
		return (uintptr_t)function;
#include "socket-apis.inc"
#undef MRE_SOCKET_API
	return 0;
}
