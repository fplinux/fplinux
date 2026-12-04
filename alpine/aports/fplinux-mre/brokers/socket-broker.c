/* SPDX-License-Identifier: 0BSD */
#define _GNU_SOURCE
#include "socket-broker.h"
#include "network-interface.h"
#include "socket-tls.h"

#include <ares.h>
#include <arpa/inet.h>
#include <errno.h>
#include <mbedtls/x509_crt.h>
#include <net/if.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define CONNECT_TIMEOUT_MS 30000U
#define TLS_CLOSE_TIMEOUT_MS 2000U
#define ENDPOINT_COUNT (MRE_SOCKET_BSD_COUNT + MRE_SOCKET_EVENT_COUNT)
#define LOOKUP_COUNT (MRE_SOCKET_DNS_COUNT + MRE_SOCKET_EVENT_COUNT)
#define SOCKET_CA_FILE "/etc/ssl/certs/ca-certificates.crt"
#define SDK_FD_MASK ((1U << MRE_SOCKET_BSD_COUNT) - 1U)

enum endpoint_state {
	ENDPOINT_READY,
	ENDPOINT_RESOLVING,
	ENDPOINT_CONNECTING,
	ENDPOINT_TLS_PENDING,
	ENDPOINT_HANDSHAKE,
	ENDPOINT_CLOSED,
};

struct endpoint {
	int fd, handle, family, type;
	uint32_t kind;
	enum endpoint_state state;
	int status, event;
	char interface[IF_NAMESIZE];
	bool nonblocking, notify_read, notify_write;
	bool tls_allowed, read_eof;
	uint64_t deadline_ms;
	struct mre_socket_address connect_candidates[MRE_SOCKET_DNS_ADDRESSES];
	size_t candidate_next, candidate_count;
	struct mre_socket_tls *tls;
};

struct lookup {
	uint32_t id;
	int handle, result;
	size_t length;
	bool used, done, notified, asynchronous;
	struct mre_socket_address dns[MRE_SOCKET_DNS_ADDRESSES];
};

struct resolver {
	ares_channel_t *channel;
	struct pollfd fds[ARES_GETSOCK_MAXNUM];
	char interface[IF_NAMESIZE];
};

struct mre_socket_broker {
	struct endpoint endpoints[ENDPOINT_COUNT];
	struct lookup lookups[LOOKUP_COUNT];
	struct resolver resolvers[2];
	struct mre_socket_request *pending;
	struct mre_socket_response response;
	uint32_t last_sequence;
	int next_handle;
	bool ares_initialized, ca_loaded;
	mbedtls_x509_crt system_ca;
	mre_socket_reply_fn reply;
	mre_socket_event_fn event;
	void *context;
};

static int socket_error(int error)
{
	switch (error) {
	case EAGAIN:
	case EINPROGRESS:
		return MRE_SOCKET_WOULD_BLOCK;
	case ENOMEM:
	case ENOBUFS:
	case EMFILE:
	case ENFILE:
		return MRE_SOCKET_LIMIT;
	case EBADF:
	case ENOTSOCK:
		return MRE_SOCKET_INVALID;
	case EALREADY:
		return MRE_SOCKET_ALREADY;
	case EAFNOSUPPORT:
	case ENOPROTOOPT:
	case EPROTONOSUPPORT:
	case EOPNOTSUPP:
		return MRE_SOCKET_UNSUPPORTED;
	case ECONNABORTED:
	case ECONNREFUSED:
	case ETIMEDOUT:
		return MRE_SOCKET_ABORTED;
	case EINVAL:
	case EDESTADDRREQ:
		return MRE_SOCKET_ARGUMENT;
	case EPIPE:
		return MRE_SOCKET_PIPE;
	case ENOTCONN:
		return MRE_SOCKET_NOT_CONNECTED;
	case EMSGSIZE:
		return MRE_SOCKET_SIZE;
	case ENETDOWN:
	case ENETUNREACH:
	case EHOSTUNREACH:
	case EADDRNOTAVAIL:
	case ENODEV:
		return MRE_SOCKET_BEARER;
	case ECONNRESET:
		return MRE_SOCKET_RESET;
	case EADDRINUSE:
		return MRE_SOCKET_ADDRESS_IN_USE;
	default:
		return MRE_SOCKET_ERROR;
	}
}

static int native_family(uint32_t family)
{
	switch (family) {
	case MRE_SOCKET_IPV4:
		return AF_INET;
	case MRE_SOCKET_IPV6:
		return AF_INET6;
	case MRE_SOCKET_ANY:
		return AF_UNSPEC;
	default:
		return -1;
	}
}

static socklen_t native_address(const struct mre_socket_address *address,
				struct sockaddr_storage *native)
{
	memset(native, 0, sizeof(*native));
	if (address->family == MRE_SOCKET_IPV4) {
		struct sockaddr_in *ipv4 = (void *)native;

		ipv4->sin_family = AF_INET;
		ipv4->sin_port = htons(address->port);
		memcpy(&ipv4->sin_addr, address->bytes, 4);
		return sizeof(*ipv4);
	}
	if (address->family == MRE_SOCKET_IPV6) {
		struct sockaddr_in6 *ipv6 = (void *)native;

		ipv6->sin6_family = AF_INET6;
		ipv6->sin6_port = htons(address->port);
		ipv6->sin6_flowinfo = address->flow_info;
		ipv6->sin6_scope_id = address->scope;
		memcpy(&ipv6->sin6_addr, address->bytes, 16);
		return sizeof(*ipv6);
	}
	return 0;
}

static bool wire_address(const struct sockaddr *native,
			 struct mre_socket_address *address)
{
	*address = (struct mre_socket_address){ 0 };
	if (native->sa_family == AF_INET) {
		const struct sockaddr_in *ipv4 = (const void *)native;

		address->family = MRE_SOCKET_IPV4;
		address->port = ntohs(ipv4->sin_port);
		memcpy(address->bytes, &ipv4->sin_addr, 4);
		return true;
	}
	if (native->sa_family == AF_INET6) {
		const struct sockaddr_in6 *ipv6 = (const void *)native;

		address->family = MRE_SOCKET_IPV6;
		address->port = ntohs(ipv6->sin6_port);
		address->flow_info = ipv6->sin6_flowinfo;
		address->scope = ipv6->sin6_scope_id;
		memcpy(address->bytes, &ipv6->sin6_addr, 16);
		return true;
	}
	return false;
}

static int socket_interface(uint32_t account, char interface[IF_NAMESIZE])
{
	interface[0] = 0;
	switch (account) {
	case 0:
	case 1:
	case 2:
		return 0;
	case 3:
		return mre_wifi_interface(interface, true) ? 0 :
							     MRE_SOCKET_BEARER;
	default:
		return MRE_SOCKET_ACCOUNT;
	}
}

static struct endpoint *find_endpoint(struct mre_socket_broker *broker,
				      uint32_t kind, int handle)
{
	if (kind == MRE_SOCKET_BSD) {
		if (handle >= 0 && handle < MRE_SOCKET_BSD_COUNT &&
		    broker->endpoints[handle].kind == kind)
			return &broker->endpoints[handle];
		return NULL;
	}
	for (size_t i = MRE_SOCKET_BSD_COUNT; i < ENDPOINT_COUNT; ++i) {
		struct endpoint *endpoint = &broker->endpoints[i];

		if (endpoint->kind == kind && endpoint->handle == handle)
			return endpoint;
	}
	return NULL;
}

static void close_fd(struct endpoint *endpoint)
{
	if (endpoint->fd >= 0) {
		close(endpoint->fd);
		endpoint->fd = -1;
	}
}

static void release_endpoint(struct endpoint *endpoint)
{
	mre_socket_tls_destroy(endpoint->tls);
	close_fd(endpoint);
	*endpoint = (struct endpoint){ .fd = -1 };
}

static struct endpoint *reserve_endpoint(struct mre_socket_broker *broker,
					 uint32_t kind)
{
	size_t first = kind == MRE_SOCKET_BSD ? 0 : MRE_SOCKET_BSD_COUNT;
	size_t end = kind == MRE_SOCKET_BSD ? MRE_SOCKET_BSD_COUNT :
					      ENDPOINT_COUNT;

	for (size_t i = first; i < end; ++i) {
		struct endpoint *endpoint = &broker->endpoints[i];

		if (endpoint->kind)
			continue;
		if (kind != MRE_SOCKET_BSD && broker->next_handle == INT32_MAX)
			return NULL;
		endpoint->kind = kind;
		endpoint->handle =
			kind == MRE_SOCKET_BSD ? (int)i : ++broker->next_handle;
		return endpoint;
	}
	return NULL;
}

static int endpoint_socket(struct endpoint *endpoint, int family, int type)
{
	int fd = socket(family, type | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);

	if (fd < 0)
		return socket_error(errno);
	if (endpoint->interface[0] &&
	    setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, endpoint->interface,
		       strlen(endpoint->interface) + 1) < 0) {
		close(fd);
		return MRE_SOCKET_BEARER;
	}
	endpoint->fd = fd;
	endpoint->type = type;
	endpoint->family = family;
	return 0;
}

static void lookup_ready(void *context, int status, int timeouts,
			 struct ares_addrinfo *results)
{
	struct lookup *lookup = context;
	(void)timeouts;

	if (status == ARES_SUCCESS) {
		for (const struct ares_addrinfo_node *it = results->nodes;
		     it && lookup->length < MRE_SOCKET_DNS_ADDRESSES;
		     it = it->ai_next) {
			struct mre_socket_address address;

			if (!wire_address(it->ai_addr, &address))
				continue;
			size_t i = 0;

			while (i < lookup->length &&
			       (lookup->dns[i].family != address.family ||
				memcmp(lookup->dns[i].bytes, address.bytes,
				       sizeof(address.bytes))))
				++i;
			if (i == lookup->length)
				lookup->dns[lookup->length++] = address;
		}
	}
	ares_freeaddrinfo(results);
	lookup->result = lookup->length ? 0 : MRE_SOCKET_ERROR;
	lookup->done = true;
}

static void resolver_socket(void *context, ares_socket_t fd, int read_ready,
			    int write_ready)
{
	struct resolver *resolver = context;
	struct pollfd *available = NULL;

	for (size_t i = 0; i < ARES_GETSOCK_MAXNUM; ++i) {
		struct pollfd *entry = &resolver->fds[i];

		if (entry->fd == fd) {
			available = entry;
			break;
		}
		if (entry->fd < 0 && !available)
			available = entry;
	}
	if (available)
		*available = (struct pollfd){
			.fd = read_ready || write_ready ? fd : -1,
			.events = (read_ready ? POLLIN : 0) |
				  (write_ready ? POLLOUT : 0),
		};
}

static int resolver_configure(struct mre_socket_broker *broker,
			      struct resolver *resolver, const char *interface)
{
	if (resolver->channel && !strcmp(interface, resolver->interface)) {
		/* Reload the system resolver after Wi-Fi or PAN has moved the
		 * default route, leaving in-flight lookups on their original route. */
		if (!ares_queue_active_queries(resolver->channel) &&
		    ares_reinit(resolver->channel) != ARES_SUCCESS)
			return MRE_SOCKET_ERROR;
		return 0;
	}
	if (resolver->channel && ares_queue_active_queries(resolver->channel))
		return MRE_SOCKET_BEARER;
	if (resolver->channel) {
		ares_destroy(resolver->channel);
		resolver->channel = NULL;
	}
	if (!broker->ares_initialized) {
		if (ares_library_init(ARES_LIB_INIT_ALL) != ARES_SUCCESS)
			return MRE_SOCKET_ERROR;
		broker->ares_initialized = true;
	}
	struct ares_options options = {
		.sock_state_cb = resolver_socket,
		.sock_state_cb_data = resolver,
		.timeout = 2000,
		.tries = 2,
	};

	if (ares_init_options(&resolver->channel, &options,
			      ARES_OPT_SOCK_STATE_CB | ARES_OPT_TIMEOUTMS |
				      ARES_OPT_TRIES) != ARES_SUCCESS)
		return MRE_SOCKET_ERROR;
	snprintf(resolver->interface, sizeof(resolver->interface), "%s",
		 interface);
	for (size_t i = 0; i < ARES_GETSOCK_MAXNUM; ++i)
		resolver->fds[i].fd = -1;
	if (interface[0])
		ares_set_local_dev(resolver->channel, interface);
	return 0;
}

static int lookup_start(struct mre_socket_broker *broker, struct lookup **out,
			const char *host, const char *interface, int family,
			uint16_t port, uint32_t id, int handle,
			bool asynchronous)
{
	struct lookup *lookup = NULL;
	size_t first = handle < 0 ? 0 : MRE_SOCKET_DNS_COUNT;
	size_t end = handle < 0 ? MRE_SOCKET_DNS_COUNT : LOOKUP_COUNT;

	for (size_t i = first; i < end; ++i) {
		if (!broker->lookups[i].used) {
			lookup = &broker->lookups[i];
			break;
		}
	}
	if (!lookup)
		return MRE_SOCKET_LIMIT;
	struct resolver *resolver = &broker->resolvers[interface[0] ? 1 : 0];
	int status = resolver_configure(broker, resolver, interface);

	if (status < 0)
		return status;
	*lookup = (struct lookup){
		.id = id,
		.handle = handle,
		.used = true,
		.asynchronous = asynchronous,
	};
	struct ares_addrinfo_hints hints = {
		.ai_family = family,
		.ai_socktype = SOCK_STREAM,
		.ai_flags = ARES_AI_NOSORT,
	};
	char service[6];

	snprintf(service, sizeof(service), "%u", (unsigned int)port);
	ares_getaddrinfo(resolver->channel, host, service, &hints, lookup_ready,
			 lookup);
	*out = lookup;
	return 0;
}

static void resolver_poll(struct resolver *resolver)
{
	if (!resolver->channel || !ares_queue_active_queries(resolver->channel))
		return;
	ares_fd_events_t events[ARES_GETSOCK_MAXNUM];
	size_t count = 0;

	if (poll(resolver->fds, ARES_GETSOCK_MAXNUM, 0) > 0) {
		for (size_t i = 0; i < ARES_GETSOCK_MAXNUM; ++i) {
			const struct pollfd *fd = &resolver->fds[i];
			unsigned int ready = 0;

			if (fd->revents & (POLLIN | POLLERR | POLLHUP))
				ready |= ARES_FD_EVENT_READ;
			if (fd->revents & (POLLOUT | POLLERR | POLLHUP))
				ready |= ARES_FD_EVENT_WRITE;
			if (ready)
				events[count++] =
					(ares_fd_events_t){ fd->fd, ready };
		}
	}
	(void)ares_process_fds(resolver->channel, events, count,
			       ARES_PROCESS_FLAG_NONE);
}

static void start_tls(struct mre_socket_broker *broker,
		      struct endpoint *endpoint)
{
	if (!broker->ca_loaded) {
		/* A session-supplied trust chain takes precedence when present. */
		(void)mbedtls_x509_crt_parse_file(&broker->system_ca,
						  SOCKET_CA_FILE);
		broker->ca_loaded = true;
	}
	int event = mre_socket_tls_start(endpoint->tls, endpoint->fd,
					 &broker->system_ca);

	if (event) {
		close_fd(endpoint);
		endpoint->state = ENDPOINT_CLOSED;
		endpoint->event = event;
	} else {
		endpoint->state = ENDPOINT_HANDSHAKE;
	}
}

static void connected(struct mre_socket_broker *broker,
		      struct endpoint *endpoint)
{
	if (endpoint->tls) {
		if (endpoint->tls_allowed)
			start_tls(broker, endpoint);
		else
			endpoint->state = ENDPOINT_TLS_PENDING;
		return;
	}
	endpoint->state = ENDPOINT_READY;
	endpoint->event = MRE_SOCKET_CONNECTED;
}

static void connect_candidate(struct mre_socket_broker *broker,
			      struct endpoint *endpoint)
{
	close_fd(endpoint);
	while (endpoint->candidate_next < endpoint->candidate_count) {
		const struct mre_socket_address *candidate =
			&endpoint->connect_candidates[endpoint->candidate_next++];
		struct sockaddr_storage native;
		socklen_t size = native_address(candidate, &native);

		if (endpoint_socket(endpoint, native.ss_family, SOCK_STREAM) <
		    0)
			continue;
		if (connect(endpoint->fd, (const struct sockaddr *)&native,
			    size) == 0) {
			connected(broker, endpoint);
			return;
		}
		if (errno == EINPROGRESS || errno == EINTR) {
			endpoint->state = ENDPOINT_CONNECTING;
			return;
		}
		close_fd(endpoint);
	}
	endpoint->state = ENDPOINT_CLOSED;
	endpoint->event = MRE_SOCKET_BROKEN;
}

static int legacy_open(struct mre_socket_broker *broker,
		       const struct mre_socket_request *request,
		       uint64_t now_ms)
{
	struct endpoint *endpoint = reserve_endpoint(broker, request->kind);
	int result = MRE_SOCKET_LIMIT;

	if (!endpoint)
		return result;
	result = socket_interface(request->account, endpoint->interface);
	if (result < 0)
		goto failed;
	endpoint->nonblocking = true;
	endpoint->notify_read = endpoint->notify_write = true;
	if (request->kind == MRE_SOCKET_LEGACY_UDP) {
		struct mre_socket_address address = request->address;
		struct sockaddr_storage native;
		socklen_t size = native_address(&address, &native);

		result = endpoint_socket(endpoint, AF_INET, SOCK_DGRAM);
		if (result < 0)
			goto failed;
		unsigned char loopback = request->argument != 0;

		if (setsockopt(endpoint->fd, IPPROTO_IP, IP_MULTICAST_LOOP,
			       &loopback, sizeof(loopback)) < 0 ||
		    bind(endpoint->fd, (const struct sockaddr *)&native, size) <
			    0) {
			result = socket_error(errno);
			goto failed;
		}
		return endpoint->handle;
	}
	if (request->kind == MRE_SOCKET_LEGACY_TLS) {
		endpoint->tls =
			mre_socket_tls_create(request->host, request->argument);
		if (!endpoint->tls) {
			result = MRE_SOCKET_LIMIT;
			goto failed;
		}
	}
	struct lookup *lookup;

	endpoint->state = ENDPOINT_RESOLVING;
	endpoint->deadline_ms = now_ms + CONNECT_TIMEOUT_MS;
	result = lookup_start(broker, &lookup, request->host,
			      endpoint->interface, AF_UNSPEC,
			      request->address.port, request->sequence,
			      endpoint->handle, false);
	if (result >= 0)
		return endpoint->handle;
failed:
	release_endpoint(endpoint);
	return result;
}

static int bsd_open(struct mre_socket_broker *broker,
		    const struct mre_socket_request *request)
{
	int family = native_family(request->address.family);
	int type = request->argument == 0 ? SOCK_STREAM : SOCK_DGRAM;
	int protocol = type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP;

	if (family <= 0 || request->argument < 0 || request->argument > 1 ||
	    (request->flags != 0 && request->flags != protocol))
		return MRE_SOCKET_ARGUMENT;
	struct endpoint *endpoint = reserve_endpoint(broker, MRE_SOCKET_BSD);

	if (!endpoint)
		return MRE_SOCKET_LIMIT;
	int result = socket_interface(request->account, endpoint->interface);

	if (!result)
		result = endpoint_socket(endpoint, family, type);
	if (result < 0) {
		release_endpoint(endpoint);
		return result;
	}
	return endpoint->handle;
}

static int socket_status(int fd)
{
	int status = 0;
	socklen_t size = sizeof(status);

	if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &status, &size) < 0)
		status = errno;
	return status ? socket_error(status) : 0;
}

static int socket_select(struct mre_socket_broker *broker,
			 const struct mre_socket_request *request)
{
	struct pollfd fds[MRE_SOCKET_BSD_COUNT];
	uint32_t selected = request->select.read | request->select.write |
			    request->select.except;

	for (size_t i = 0; i < MRE_SOCKET_BSD_COUNT; ++i) {
		struct endpoint *endpoint = &broker->endpoints[i];
		uint32_t mask = 1U << i;

		fds[i] = (struct pollfd){ .fd = -1 };
		if (!(selected & mask))
			continue;
		if (!endpoint->kind)
			return MRE_SOCKET_INVALID;
		fds[i].fd = endpoint->fd;
		if (request->select.read & mask)
			fds[i].events |= POLLIN;
		if (request->select.write & mask)
			fds[i].events |= POLLOUT;
		if (request->select.except & mask)
			fds[i].events |= POLLPRI;
	}
	if (poll(fds, MRE_SOCKET_BSD_COUNT, 0) < 0)
		return errno == EINTR ? 0 : socket_error(errno);
	int ready = 0;

	for (size_t i = 0; i < MRE_SOCKET_BSD_COUNT; ++i) {
		uint32_t mask = 1U << i;
		struct endpoint *endpoint = &broker->endpoints[i];
		short events = fds[i].revents;

		if (!events)
			continue;
		if (endpoint->state == ENDPOINT_CONNECTING) {
			endpoint->status = socket_status(endpoint->fd);
			endpoint->state = ENDPOINT_READY;
		}
		if (endpoint->status < 0)
			broker->response.error = endpoint->status;
		if ((request->select.read & mask) &&
		    (events & (POLLIN | POLLHUP | POLLERR)))
			broker->response.select.read |= mask;
		if ((request->select.write & mask) && (events & POLLOUT) &&
		    endpoint->status >= 0)
			broker->response.select.write |= mask;
		if ((request->select.except & mask) &&
		    ((events & (POLLPRI | POLLERR)) || endpoint->status < 0))
			broker->response.select.except |= mask;
		if ((broker->response.select.read |
		     broker->response.select.write |
		     broker->response.select.except) &
		    mask)
			++ready;
	}
	return ready;
}

static int socket_option(struct endpoint *endpoint,
			 const struct mre_socket_request *request,
			 uint8_t *data)
{
	int level = SOL_SOCKET, option = 0, value = 0;
	bool set = request->operation == MRE_SOCKET_SET_OPTION;
	bool boolean = false;
	struct linger linger = { 0 };
	bool is_linger = false;

	switch (request->option) {
	case 1U << 1:
		is_linger = true;
		option = SO_LINGER;
		break;
	case 1U << 2:
		boolean = true;
		break;
	case 1U << 4:
		level = IPPROTO_TCP;
		option = TCP_NODELAY;
		boolean = true;
		break;
	case 1U << 5:
		option = SO_KEEPALIVE;
		boolean = true;
		break;
	case 1U << 6:
		option = SO_RCVBUF;
		break;
	case 1U << 7:
		option = SO_SNDBUF;
		break;
	case 1U << 8:
	case 1U << 9:
		break;
	case 1U << 12:
		level = IPPROTO_TCP;
		option = TCP_MAXSEG;
		break;
	case 1U << 13:
		level = endpoint->family == AF_INET ? IPPROTO_IP : IPPROTO_IPV6;
		option = endpoint->family == AF_INET ? IP_TTL :
						       IPV6_UNICAST_HOPS;
		break;
	case 1U << 17:
		if (endpoint->type != SOCK_DGRAM)
			return MRE_SOCKET_UNSUPPORTED;
		level = endpoint->family == AF_INET ? IPPROTO_IP : IPPROTO_IPV6;
		option = endpoint->family == AF_INET ? IP_RECVERR :
						       IPV6_RECVERR;
		boolean = true;
		break;
	default:
		return MRE_SOCKET_UNSUPPORTED;
	}
	if (is_linger) {
		if (request->length != sizeof(uint32_t))
			return MRE_SOCKET_ARGUMENT;
	} else if (request->length != sizeof(value) &&
		   (!boolean || request->length != 1)) {
		return MRE_SOCKET_ARGUMENT;
	}
	if (set) {
		if (is_linger) {
			uint16_t packed[2];

			memcpy(packed, request->data, sizeof(packed));
			linger.l_onoff = packed[0] != 0;
			linger.l_linger = packed[1];
			/* Positive linger can block close on the UI thread. */
			if (linger.l_onoff && linger.l_linger)
				return MRE_SOCKET_UNSUPPORTED;
		} else {
			memcpy(&value, request->data, request->length);
		}
		if (request->option == (1U << 2)) {
			endpoint->nonblocking = value != 0;
			return 0;
		}
		if (!option)
			return MRE_SOCKET_UNSUPPORTED;
		const void *arg = is_linger ? (const void *)&linger : &value;
		socklen_t size = is_linger ? sizeof(linger) : sizeof(value);

		return setsockopt(endpoint->fd, level, option, arg, size) < 0 ?
			       socket_error(errno) :
			       0;
	}
	if (request->option == (1U << 2)) {
		value = endpoint->nonblocking;
	} else if (request->option == (1U << 8)) {
		if (ioctl(endpoint->fd, FIONREAD, &value) < 0)
			return socket_error(errno);
	} else if (request->option == (1U << 9)) {
		if (endpoint->type != SOCK_DGRAM)
			return MRE_SOCKET_UNSUPPORTED;
		value = endpoint->family == AF_INET ? 65507 : 65527;
	} else {
		void *arg = is_linger ? (void *)&linger : &value;
		socklen_t size = is_linger ? sizeof(linger) : sizeof(value);

		if (getsockopt(endpoint->fd, level, option, arg, &size) < 0)
			return socket_error(errno);
	}
	if (is_linger) {
		uint16_t packed[2] = { linger.l_onoff != 0,
				       (uint16_t)linger.l_linger };

		memcpy(data, packed, sizeof(packed));
	} else {
		memcpy(data, &value, request->length);
	}
	return 0;
}

static bool waiting_for_fd(const struct endpoint *endpoint, short events)
{
	struct pollfd fd = { endpoint->fd, events, 0 };

	return poll(&fd, 1, 0) <= 0;
}

static int socket_io(struct endpoint *endpoint,
		     const struct mre_socket_request *request,
		     struct mre_socket_response *response)
{
	bool send_data = request->operation == MRE_SOCKET_SEND ||
			 request->operation == MRE_SOCKET_SENDTO;
	bool with_address = request->operation == MRE_SOCKET_SENDTO ||
			    request->operation == MRE_SOCKET_RECEIVEFROM;
	if (endpoint->read_eof && !send_data)
		return 0;
	if (endpoint->kind != MRE_SOCKET_BSD &&
	    endpoint->state != ENDPOINT_READY &&
	    endpoint->state != ENDPOINT_CLOSED)
		return MRE_SOCKET_WOULD_BLOCK;
	if (endpoint->state != ENDPOINT_READY || endpoint->fd < 0)
		return MRE_SOCKET_NOT_CONNECTED;
	if (!request->length && endpoint->type == SOCK_STREAM)
		return 0;
	if (endpoint->tls)
		return send_data ? mre_socket_tls_write(endpoint->tls,
							request->data,
							request->length) :
				   mre_socket_tls_read(endpoint->tls,
						       response->data,
						       request->length);
	struct sockaddr_storage native;
	socklen_t size = sizeof(native);
	int flags = 0;

	if (request->flags & 1)
		flags |= MSG_OOB;
	if (request->flags & 2)
		flags |= MSG_PEEK;
	if (request->flags & ~3)
		return MRE_SOCKET_UNSUPPORTED;
	if (send_data && with_address) {
		size = native_address(&request->address, &native);
		if (!size)
			return MRE_SOCKET_ARGUMENT;
	}
	ssize_t transferred;

	do {
		if (send_data)
			transferred = sendto(
				endpoint->fd, request->data, request->length,
				flags | MSG_NOSIGNAL,
				with_address ?
					(const struct sockaddr *)&native :
					NULL,
				with_address ? size : 0);
		else
			transferred = recvfrom(
				endpoint->fd, response->data, request->length,
				flags,
				with_address ? (struct sockaddr *)&native :
					       NULL,
				with_address ? &size : NULL);
	} while (transferred < 0 && errno == EINTR);
	if (transferred < 0)
		return socket_error(errno);
	if (!send_data && with_address &&
	    !wire_address((const struct sockaddr *)&native, &response->address))
		return MRE_SOCKET_ERROR;
	return (int)transferred;
}

static int endpoint_request(struct mre_socket_broker *broker,
			    struct endpoint *endpoint,
			    const struct mre_socket_request *request)
{
	struct sockaddr_storage native;
	socklen_t size = sizeof(native);
	int result;

	switch (request->operation) {
	case MRE_SOCKET_CLOSE:
		release_endpoint(endpoint);
		return 0;
	case MRE_SOCKET_TLS_CA:
		return endpoint->tls ? mre_socket_tls_load_ca(endpoint->tls,
							      request->data,
							      request->length) :
				       MRE_SOCKET_INVALID;
	case MRE_SOCKET_TLS_VERIFY:
		return endpoint->tls ? mre_socket_tls_verify(endpoint->tls) :
				       MRE_SOCKET_INVALID;
	case MRE_SOCKET_TLS_START:
		if (!endpoint->tls)
			return MRE_SOCKET_INVALID;
		endpoint->tls_allowed = true;
		if (endpoint->state == ENDPOINT_TLS_PENDING)
			start_tls(broker, endpoint);
		return 0;
	case MRE_SOCKET_SEND:
	case MRE_SOCKET_RECEIVE:
	case MRE_SOCKET_SENDTO:
	case MRE_SOCKET_RECEIVEFROM:
		result = socket_io(endpoint, request, &broker->response);
		if (request->operation == MRE_SOCKET_RECEIVE ||
		    request->operation == MRE_SOCKET_RECEIVEFROM) {
			broker->response.length =
				result > 0 ? (uint32_t)result : 0;
			endpoint->notify_read = result != 0 ||
						endpoint->type == SOCK_DGRAM;
			if (result == 0 && request->length &&
			    !endpoint->read_eof &&
			    endpoint->type == SOCK_STREAM &&
			    endpoint->kind != MRE_SOCKET_BSD) {
				if (endpoint->tls &&
				    mre_socket_tls_has_pending(endpoint->tls))
					endpoint->status = MRE_SOCKET_PIPE;
				endpoint->read_eof = true;
				endpoint->state = ENDPOINT_CLOSED;
				endpoint->event = MRE_SOCKET_CLOSED;
				close_fd(endpoint);
			}
		} else if (result == MRE_SOCKET_WOULD_BLOCK ||
			   (result >= 0 &&
			    (uint32_t)result < request->length)) {
			endpoint->notify_write = true;
		}
		if (endpoint->kind != MRE_SOCKET_BSD &&
		    (result == MRE_SOCKET_PIPE || result == MRE_SOCKET_RESET)) {
			close_fd(endpoint);
			endpoint->state = ENDPOINT_CLOSED;
			endpoint->event = MRE_SOCKET_BROKEN;
		}
		return result;
	default:
		break;
	}
	if (endpoint->kind != MRE_SOCKET_BSD)
		return MRE_SOCKET_INVALID;
	switch (request->operation) {
	case MRE_SOCKET_BIND:
		size = native_address(&request->address, &native);
		if (!size || request->argument < 0 || request->argument > 1 ||
		    (request->argument == 0 && endpoint->type != SOCK_STREAM) ||
		    (request->argument == 1 && endpoint->type != SOCK_DGRAM))
			return MRE_SOCKET_ARGUMENT;
		result = bind(endpoint->fd, (const struct sockaddr *)&native,
			      size);
		break;
	case MRE_SOCKET_LISTEN:
		if (request->argument < 0)
			return MRE_SOCKET_ARGUMENT;
		result = listen(endpoint->fd, request->argument);
		break;
	case MRE_SOCKET_ACCEPT: {
		struct endpoint *accepted =
			reserve_endpoint(broker, MRE_SOCKET_BSD);

		if (!accepted)
			return MRE_SOCKET_LIMIT;
		int fd = accept4(endpoint->fd, (struct sockaddr *)&native,
				 &size, SOCK_CLOEXEC | SOCK_NONBLOCK);

		if (fd < 0) {
			result = socket_error(errno);
			release_endpoint(accepted);
			return result;
		}
		accepted->fd = fd;
		accepted->family = endpoint->family;
		accepted->type = endpoint->type;
		accepted->nonblocking = endpoint->nonblocking;
		(void)wire_address((const struct sockaddr *)&native,
				   &broker->response.address);
		return accepted->handle;
	}
	case MRE_SOCKET_CONNECT:
		if (endpoint->state == ENDPOINT_CONNECTING) {
			if (waiting_for_fd(endpoint, POLLIN | POLLOUT))
				return MRE_SOCKET_WOULD_BLOCK;
			endpoint->state = ENDPOINT_READY;
			endpoint->status = socket_status(endpoint->fd);
			return endpoint->status;
		}
		size = native_address(&request->address, &native);
		if (!size)
			return MRE_SOCKET_ARGUMENT;
		endpoint->status = 0;
		result = connect(endpoint->fd, (const struct sockaddr *)&native,
				 size);
		if (result < 0 && (errno == EINPROGRESS || errno == EINTR)) {
			endpoint->state = ENDPOINT_CONNECTING;
			return MRE_SOCKET_WOULD_BLOCK;
		}
		if (result < 0 && errno == EISCONN)
			return 0;
		break;
	case MRE_SOCKET_SHUTDOWN:
		if (request->argument < 1 || request->argument > 3)
			return MRE_SOCKET_ARGUMENT;
		result = shutdown(endpoint->fd, request->argument - 1);
		break;
	case MRE_SOCKET_SET_OPTION:
	case MRE_SOCKET_GET_OPTION:
		result =
			socket_option(endpoint, request, broker->response.data);
		if (request->operation == MRE_SOCKET_GET_OPTION && result == 0)
			broker->response.length = request->length;
		return result;
	case MRE_SOCKET_LOCAL:
	case MRE_SOCKET_PEER:
		result = request->operation == MRE_SOCKET_LOCAL ?
				 getsockname(endpoint->fd,
					     (struct sockaddr *)&native,
					     &size) :
				 getpeername(endpoint->fd,
					     (struct sockaddr *)&native, &size);
		if (result == 0 &&
		    !wire_address((const struct sockaddr *)&native,
				  &broker->response.address))
			return MRE_SOCKET_ERROR;
		break;
	default:
		return MRE_SOCKET_ARGUMENT;
	}
	return result < 0 ? socket_error(errno) : result;
}

static int lookup_result(struct mre_socket_broker *broker, uint32_t id)
{
	for (size_t i = 0; i < MRE_SOCKET_DNS_COUNT; ++i) {
		struct lookup *lookup = &broker->lookups[i];

		if (!lookup->used || lookup->id != id)
			continue;
		if (!lookup->done)
			return MRE_SOCKET_WOULD_BLOCK;
		broker->response.length = (uint32_t)lookup->length;
		memcpy(broker->response.dns, lookup->dns,
		       lookup->length * sizeof(*lookup->dns));
		lookup->used = false;
		return lookup->result;
	}
	return MRE_SOCKET_INVALID;
}

static bool valid_request(const struct mre_socket_request *request)
{
	if (request->length > MRE_SOCKET_DATA_BYTES)
		return false;
	switch (request->operation) {
	case MRE_SOCKET_OPEN:
		return request->kind == MRE_SOCKET_BSD;
	case MRE_SOCKET_TCP:
	case MRE_SOCKET_TLS:
		return request->kind == (request->operation == MRE_SOCKET_TCP ?
						 MRE_SOCKET_LEGACY_TCP :
						 MRE_SOCKET_LEGACY_TLS) &&
		       request->address.port && request->host[0] &&
		       memchr(request->host, 0, sizeof(request->host)) &&
		       (request->operation != MRE_SOCKET_TLS ||
			(request->argument >= 0 && request->argument <= 2));
	case MRE_SOCKET_UDP:
		return request->kind == MRE_SOCKET_LEGACY_UDP &&
		       request->address.family == MRE_SOCKET_IPV4;
	case MRE_SOCKET_SELECT:
		return !((request->select.read | request->select.write |
			  request->select.except) &
			 ~SDK_FD_MASK) &&
		       (request->timeout_ms == UINT64_MAX ||
			request->timeout_ms <=
				(uint64_t)UINT32_MAX * 1000U + 1000U);
	case MRE_SOCKET_DNS:
		return request->host[0] &&
		       memchr(request->host, 0, sizeof(request->host)) &&
		       native_family(request->address.family) >= 0 &&
		       (request->argument == 0 || request->argument == 1);
	case MRE_SOCKET_WIFI:
		return request->argument == 0 || request->argument == 1;
	default:
		return request->operation >= MRE_SOCKET_CLOSE &&
		       request->operation <= MRE_SOCKET_TLS_START;
	}
}

static bool reply_result(struct mre_socket_broker *broker, uint32_t sequence,
			 int result)
{
	broker->response.sequence = sequence;
	broker->response.result = result;
	if (result < 0)
		broker->response.error = result;
	return broker->reply(&broker->response, broker->context);
}

static bool defer_request(struct mre_socket_broker *broker,
			  const struct mre_socket_request *request,
			  uint64_t now_ms)
{
	broker->pending = malloc(sizeof(*request));
	if (!broker->pending)
		return reply_result(broker, request->sequence,
				    MRE_SOCKET_LIMIT);
	*broker->pending = *request;
	if (request->operation == MRE_SOCKET_SELECT &&
	    request->timeout_ms != UINT64_MAX)
		broker->pending->timeout_ms += now_ms;
	return true;
}

static int close_endpoint(struct endpoint *endpoint, uint64_t now_ms)
{
	int result = endpoint->tls ? endpoint->status : 0;

	if (endpoint->tls && endpoint->fd >= 0 && !result) {
		if (!endpoint->deadline_ms)
			endpoint->deadline_ms = now_ms + TLS_CLOSE_TIMEOUT_MS;
		result = mre_socket_tls_shutdown(endpoint->tls);
		if (result == MRE_SOCKET_WOULD_BLOCK &&
		    now_ms < endpoint->deadline_ms)
			return result;
		if (result == MRE_SOCKET_WOULD_BLOCK)
			result = MRE_SOCKET_PIPE;
	}
	release_endpoint(endpoint);
	return result;
}

static void reset_response(struct mre_socket_broker *broker)
{
	memset(&broker->response, 0, sizeof(broker->response));
}

bool mre_socket_broker_request(struct mre_socket_broker *broker,
			       const struct mre_socket_request *request,
			       uint64_t now_ms)
{
	if (!request->sequence || request->sequence > INT32_MAX ||
	    request->sequence <= broker->last_sequence || broker->pending)
		return false;
	broker->last_sequence = request->sequence;
	reset_response(broker);
	int result = MRE_SOCKET_ARGUMENT;

	if (!valid_request(request))
		return reply_result(broker, request->sequence, result);
	switch (request->operation) {
	case MRE_SOCKET_OPEN:
		result = bsd_open(broker, request);
		break;
	case MRE_SOCKET_TCP:
	case MRE_SOCKET_UDP:
	case MRE_SOCKET_TLS:
		result = legacy_open(broker, request, now_ms);
		break;
	case MRE_SOCKET_SELECT:
		result = socket_select(broker, request);
		if (result == 0 && request->timeout_ms &&
		    !broker->response.error)
			return defer_request(broker, request, now_ms);
		break;
	case MRE_SOCKET_DNS: {
		char interface[IF_NAMESIZE];
		struct lookup *lookup;

		result = socket_interface(request->account, interface);
		if (!result)
			result = lookup_start(
				broker, &lookup, request->host, interface,
				native_family(request->address.family),
				request->address.port, request->sequence, -1,
				request->argument != 0);
		if (result)
			break;
		if (lookup->done)
			result = lookup_result(broker, request->sequence);
		else if (request->argument)
			result = MRE_SOCKET_WOULD_BLOCK;
		else
			return defer_request(broker, request, now_ms);
		break;
	}
	case MRE_SOCKET_DNS_RESULT:
		result = lookup_result(broker, (uint32_t)request->handle);
		break;
	case MRE_SOCKET_WIFI: {
		char interface[IF_NAMESIZE];

		result = mre_wifi_interface(interface, request->argument != 0);
		break;
	}
	default: {
		struct endpoint *endpoint =
			find_endpoint(broker, request->kind, request->handle);

		if (endpoint && request->operation == MRE_SOCKET_CLOSE) {
			/* Connection setup used this deadline; close owns a new one. */
			endpoint->deadline_ms = 0;
			result = close_endpoint(endpoint, now_ms);
			if (result == MRE_SOCKET_WOULD_BLOCK) {
				bool accepted =
					defer_request(broker, request, now_ms);

				if (!broker->pending)
					release_endpoint(endpoint);
				return accepted;
			}
		} else {
			result = endpoint ? endpoint_request(broker, endpoint,
							     request) :
					    MRE_SOCKET_INVALID;
		}
		if (result == MRE_SOCKET_WOULD_BLOCK && endpoint &&
		    endpoint->kind == MRE_SOCKET_BSD && !endpoint->nonblocking)
			return defer_request(broker, request, now_ms);
		break;
	}
	}
	return reply_result(broker, request->sequence, result);
}

static bool finish_pending(struct mre_socket_broker *broker, uint64_t now_ms)
{
	struct mre_socket_request *request = broker->pending;
	int result;

	if (!request)
		return true;
	reset_response(broker);
	if (request->operation == MRE_SOCKET_DNS) {
		result = lookup_result(broker, request->sequence);
	} else if (request->operation == MRE_SOCKET_SELECT) {
		result = socket_select(broker, request);
		if (result == 0 && !broker->response.error &&
		    now_ms < request->timeout_ms)
			return true;
	} else {
		struct endpoint *endpoint =
			find_endpoint(broker, request->kind, request->handle);

		result = !endpoint ?
				 MRE_SOCKET_INVALID :
			 request->operation == MRE_SOCKET_CLOSE ?
				 close_endpoint(endpoint, now_ms) :
				 endpoint_request(broker, endpoint, request);
	}
	if (result == MRE_SOCKET_WOULD_BLOCK)
		return true;
	uint32_t sequence = request->sequence;

	free(request);
	broker->pending = NULL;
	return reply_result(broker, sequence, result);
}

static bool poll_lookups(struct mre_socket_broker *broker)
{
	for (size_t i = 0; i < LOOKUP_COUNT; ++i) {
		struct lookup *lookup = &broker->lookups[i];

		if (!lookup->used || !lookup->done)
			continue;
		if (lookup->handle < 0) {
			if (!lookup->asynchronous || lookup->notified)
				continue;
			if (!broker->event(lookup->id, MRE_SOCKET_RESOLVED,
					   broker->context))
				return false;
			lookup->notified = true;
			continue;
		}
		struct endpoint *endpoint = find_endpoint(
			broker, MRE_SOCKET_LEGACY_TCP, lookup->handle);

		if (!endpoint)
			endpoint = find_endpoint(broker, MRE_SOCKET_LEGACY_TLS,
						 lookup->handle);
		if (endpoint && endpoint->state == ENDPOINT_RESOLVING) {
			if (lookup->result < 0) {
				endpoint->state = ENDPOINT_CLOSED;
				endpoint->event = MRE_SOCKET_HOST_NOT_FOUND;
			} else {
				endpoint->candidate_count = lookup->length;
				memcpy(endpoint->connect_candidates,
				       lookup->dns,
				       lookup->length * sizeof(*lookup->dns));
				connect_candidate(broker, endpoint);
			}
		}
		lookup->used = false;
	}
	return true;
}

static void poll_connection(struct mre_socket_broker *broker,
			    struct endpoint *endpoint, uint64_t now_ms)
{
	if (endpoint->state == ENDPOINT_READY ||
	    endpoint->state == ENDPOINT_CLOSED)
		return;
	if (now_ms >= endpoint->deadline_ms) {
		close_fd(endpoint);
		endpoint->event = endpoint->state == ENDPOINT_RESOLVING ?
					  MRE_SOCKET_HOST_NOT_FOUND :
					  MRE_SOCKET_BROKEN;
		endpoint->state = ENDPOINT_CLOSED;
	} else if (endpoint->state == ENDPOINT_CONNECTING &&
		   !waiting_for_fd(endpoint, POLLOUT)) {
		if (socket_status(endpoint->fd))
			connect_candidate(broker, endpoint);
		else
			connected(broker, endpoint);
	} else if (endpoint->state == ENDPOINT_HANDSHAKE &&
		   !waiting_for_fd(endpoint,
				   mre_socket_tls_events(endpoint->tls, 0))) {
		int event = mre_socket_tls_handshake(endpoint->tls);

		if (event) {
			endpoint->event = event;
			endpoint->state = event == MRE_SOCKET_CONNECTED ?
						  ENDPOINT_READY :
						  ENDPOINT_CLOSED;
			if (endpoint->state == ENDPOINT_CLOSED)
				close_fd(endpoint);
		}
	}
}

static bool poll_endpoint(struct mre_socket_broker *broker,
			  struct endpoint *endpoint, uint64_t now_ms)
{
	poll_connection(broker, endpoint, now_ms);
	if (endpoint->event) {
		if (!broker->event((uint32_t)endpoint->handle, endpoint->event,
				   broker->context))
			return false;
		if (!endpoint->tls &&
		    (endpoint->event == MRE_SOCKET_BROKEN ||
		     endpoint->event == MRE_SOCKET_HOST_NOT_FOUND)) {
			release_endpoint(endpoint);
			return true;
		}
		endpoint->event = 0;
	}
	if (endpoint->state != ENDPOINT_READY)
		return true;
	short requested = (endpoint->notify_read ? POLLIN : 0) |
			  (endpoint->notify_write ? POLLOUT : 0);
	struct pollfd fd = {
		.fd = endpoint->fd,
		.events = endpoint->tls ? mre_socket_tls_events(endpoint->tls,
								requested) :
					  requested,
	};
	if (endpoint->kind == MRE_SOCKET_LEGACY_TCP)
		fd.events |= POLLRDHUP;
	short ready = poll(&fd, 1, 0) > 0 ? fd.revents : 0;

	if (endpoint->tls) {
		if (mre_socket_tls_flush(endpoint->tls, ready) < 0) {
			endpoint->status = MRE_SOCKET_PIPE;
			ready = POLLERR;
		} else {
			ready = mre_socket_tls_ready(endpoint->tls, requested,
						     ready);
		}
	}
	bool ended = endpoint->tls && (ready & POLLHUP);

	if (endpoint->kind == MRE_SOCKET_LEGACY_TCP &&
	    (ready & (POLLHUP | POLLRDHUP))) {
		uint8_t byte;

		/* A half-close can arrive with unread bytes in the stream. */
		ended = recv(endpoint->fd, &byte, sizeof(byte), MSG_PEEK) == 0;
	}
	if (ended) {
		if (endpoint->tls && mre_socket_tls_has_pending(endpoint->tls))
			endpoint->status = MRE_SOCKET_PIPE;
		close_fd(endpoint);
		endpoint->read_eof = true;
		endpoint->state = ENDPOINT_CLOSED;
		return broker->event((uint32_t)endpoint->handle,
				     MRE_SOCKET_CLOSED, broker->context);
	}
	if (ready & POLLERR && !(ready & POLLIN)) {
		close_fd(endpoint);
		endpoint->state = ENDPOINT_CLOSED;
		endpoint->event = MRE_SOCKET_BROKEN;
		return true;
	}
	if (endpoint->notify_write && ready & POLLOUT) {
		if (!broker->event((uint32_t)endpoint->handle,
				   MRE_SOCKET_WRITABLE, broker->context))
			return false;
		endpoint->notify_write = false;
	}
	if (endpoint->notify_read && ready & (POLLIN | POLLHUP)) {
		if (!broker->event((uint32_t)endpoint->handle,
				   MRE_SOCKET_READABLE, broker->context))
			return false;
		endpoint->notify_read = false;
	}
	return true;
}

struct mre_socket_broker *mre_socket_broker_create(mre_socket_reply_fn reply,
						   mre_socket_event_fn event,
						   void *context)
{
	struct mre_socket_broker *broker = calloc(1, sizeof(*broker));

	if (!broker)
		return NULL;
	broker->reply = reply;
	broker->event = event;
	broker->context = context;
	broker->next_handle = MRE_SOCKET_BSD_COUNT - 1;
	for (size_t i = 0; i < ENDPOINT_COUNT; ++i)
		broker->endpoints[i].fd = -1;
	mbedtls_x509_crt_init(&broker->system_ca);
	return broker;
}

void mre_socket_broker_destroy(struct mre_socket_broker *broker)
{
	if (!broker)
		return;
	for (size_t i = 0; i < ENDPOINT_COUNT; ++i)
		release_endpoint(&broker->endpoints[i]);
	for (size_t i = 0;
	     i < sizeof(broker->resolvers) / sizeof(broker->resolvers[0]);
	     ++i) {
		if (broker->resolvers[i].channel)
			ares_destroy(broker->resolvers[i].channel);
	}
	if (broker->ares_initialized)
		ares_library_cleanup();
	mbedtls_x509_crt_free(&broker->system_ca);
	free(broker->pending);
	free(broker);
}

bool mre_socket_broker_poll(struct mre_socket_broker *broker, uint64_t now_ms)
{
	for (size_t i = 0;
	     i < sizeof(broker->resolvers) / sizeof(broker->resolvers[0]); ++i)
		resolver_poll(&broker->resolvers[i]);
	if (!poll_lookups(broker) || !finish_pending(broker, now_ms))
		return false;
	for (size_t i = MRE_SOCKET_BSD_COUNT; i < ENDPOINT_COUNT; ++i) {
		struct endpoint *endpoint = &broker->endpoints[i];

		if (broker->pending &&
		    broker->pending->operation == MRE_SOCKET_CLOSE &&
		    broker->pending->kind == endpoint->kind &&
		    broker->pending->handle == endpoint->handle)
			continue;
		if (endpoint->kind && !poll_endpoint(broker, endpoint, now_ms))
			return false;
	}
	return true;
}
