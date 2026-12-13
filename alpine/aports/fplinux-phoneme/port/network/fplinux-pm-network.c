/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
#define _GNU_SOURCE

#include "fplinux-pm-network.h"
#include "network-internal.h"
#include "resolver-wire.h"
#include "port/bluetooth-transport/fplinux-pm-l2cap-close.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <commonKNIMacros.h>
#include <midp_constants_data.h>
#include <midp_net_events.h>
#include <ROMStructs.h>
#include <sni.h>

enum network_resource {
	NETWORK_TCP,
	NETWORK_LISTENER,
	NETWORK_UDP,
	NETWORK_UDP_LOOKUP,
	NETWORK_RFCOMM,
	NETWORK_RFCOMM_LISTENER,
	NETWORK_L2CAP,
	NETWORK_L2CAP_LISTENER,
};

static const int resource_limits[] = {
	[NETWORK_TCP] = TCP_CLI_GLOBAL_LIMIT,
	[NETWORK_LISTENER] = TCP_SER_GLOBAL_LIMIT,
	[NETWORK_UDP] = UDP_GLOBAL_LIMIT,
	[NETWORK_UDP_LOOKUP] = UDP_GLOBAL_LIMIT,
	[NETWORK_RFCOMM] = TCP_CLI_GLOBAL_LIMIT,
	[NETWORK_RFCOMM_LISTENER] = TCP_SER_GLOBAL_LIMIT,
	[NETWORK_L2CAP] = TCP_CLI_GLOBAL_LIMIT,
	[NETWORK_L2CAP_LISTENER] = TCP_SER_GLOBAL_LIMIT,
};

union resolver_pending {
	struct resolver_result result;
	struct resolver_wire_input wire;
};

struct network_handle {
	struct fplinux_pm_endpoint endpoint;
	struct network_handle *next;
	enum network_resource resource;
	union resolver_pending *pending;
	int next_address;
	pid_t resolver;
	int owner;
};

static struct network_handle *handles;
static bool network_canceled;
/* A suspended native call can never refer to a later socket. */
static int next_id = 1;

static uint64_t monotonic_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return 0;
	return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static struct network_handle *find_handle(int id)
{
	for (struct network_handle *item = handles; item; item = item->next) {
		if (id == item->endpoint.id)
			return item;
	}
	return NULL;
}

struct fplinux_pm_endpoint *fplinux_pm_endpoint_get(int id)
{
	struct network_handle *item = find_handle(id);

	return item ? &item->endpoint : NULL;
}

int fplinux_pm_endpoint_fd(int id)
{
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);

	return endpoint ? endpoint->fd : -1;
}

int fplinux_pm_network_peer_encrypted(const char *local, const char *peer)
{
	bool seen = false;

	for (struct network_handle *item = handles; item; item = item->next) {
		struct fplinux_pm_endpoint *endpoint = &item->endpoint;
		char observed_local[13];
		char observed_peer[13];

		if (!endpoint->live_ops || endpoint->fd < 0)
			continue;
		if (!endpoint->live_ops->identity ||
		    endpoint->live_ops->identity(endpoint->live_context,
						 observed_local,
						 observed_peer) != 0) {
			seen = true;
			continue;
		}
		if (strcmp(local, observed_local) ||
		    strcmp(peer, observed_peer))
			continue;
		seen = true;
		if (fplinux_pm_live_security_encrypted(endpoint->id) == 1 &&
		    endpoint->live_ops->identity(endpoint->live_context,
						 observed_local,
						 observed_peer) == 0 &&
		    !strcmp(local, observed_local) &&
		    !strcmp(peer, observed_peer))
			return 1;
	}
	return seen ? 0 : -1;
}

static struct network_handle *new_handle(int fd, enum network_resource resource)
{
	struct network_handle *item;
	int in_use = 0;

	if (network_canceled || next_id == INT_MAX) {
		errno = network_canceled ? ECANCELED : EMFILE;
		return NULL;
	}
	for (item = handles; item; item = item->next) {
		if (item->resource == resource)
			in_use++;
	}
	if (in_use >= resource_limits[resource]) {
		errno = EMFILE;
		return NULL;
	}
	item = calloc(1, sizeof(*item));
	if (!item)
		return NULL;
	item->endpoint.id = next_id++;
	item->endpoint.fd = fd;
	item->resource = resource;
	item->next = handles;
	handles = item;
	return item;
}

static void stop_resolver(struct network_handle *item)
{
	pid_t result;

	if (item->resolver <= 0)
		return;
	/* Closing a suite must not wait for an answer from the DNS server. */
	kill(item->resolver, SIGKILL);
	do {
		result = waitpid(item->resolver, NULL, 0);
	} while (result < 0 && errno == EINTR);
	item->resolver = 0;
}

static void release(struct network_handle *item, bool notify_tls)
{
	struct network_handle **link = &handles;

	while (*link != item)
		link = &(*link)->next;
	*link = item->next;
	fplinux_pm_tls_free(item->endpoint.tls, notify_tls);
	if (item->endpoint.fd >= 0) {
		if (item->endpoint.deferred_close) {
			fplinux_pm_l2cap_close_defer(item->endpoint.fd);
		} else {
			struct linger immediate = { 0 };

			/* A positive SO_LINGER may block close even on a
			 * nonblocking fd. */
			setsockopt(item->endpoint.fd, SOL_SOCKET, SO_LINGER,
				   &immediate, sizeof(immediate));
			close(item->endpoint.fd);
		}
		item->endpoint.fd = -1;
	}
	if (item->endpoint.release_transport)
		item->endpoint.release_transport(item->endpoint.transport);
	stop_resolver(item);
	free(item->pending);
	free(item);
}

void fplinux_pm_network_close_endpoint(int id)
{
	struct network_handle *item = find_handle(id);
	struct network_handle *pending = handles;

	if (!item)
		return;
	while (pending) {
		struct network_handle *next = pending->next;

		if (pending->owner == id)
			release(pending, false);
		pending = next;
	}
	release(item, true);
}

int fplinux_pm_network_adopt_rfcomm(int fd, void *transport,
				    void (*release_transport)(void *))
{
	struct network_handle *item = new_handle(fd, NETWORK_RFCOMM);

	if (!item)
		return 0;
	item->endpoint.transport = transport;
	item->endpoint.release_transport = release_transport;
	return item->endpoint.id;
}

int fplinux_pm_network_adopt_rfcomm_listener(int fd, uint32_t security)
{
	struct network_handle *item = new_handle(fd, NETWORK_RFCOMM_LISTENER);

	if (!item)
		return 0;
	item->endpoint.rfcomm_listener = true;
	item->endpoint.rfcomm_security = security;
	return item->endpoint.id;
}

int fplinux_pm_network_adopt_rfcomm_accepted(int fd)
{
	struct network_handle *item = new_handle(fd, NETWORK_RFCOMM);

	if (!item)
		return 0;
	return item->endpoint.id;
}

static int adopt_l2cap(int fd, enum network_resource resource, bool deferred,
		       void *transport, void (*release_transport)(void *))
{
	struct network_handle *item = new_handle(fd, resource);

	if (!item)
		return 0;
	item->endpoint.transport = transport;
	item->endpoint.release_transport = release_transport;
	item->endpoint.deferred_close = deferred;
	return item->endpoint.id;
}

int fplinux_pm_network_adopt_l2cap(int fd, void *transport,
				   void (*release_transport)(void *))
{
	return adopt_l2cap(fd, NETWORK_L2CAP, true, transport,
			   release_transport);
}

int fplinux_pm_network_adopt_l2cap_listener(int fd, void *transport,
					    void (*release_transport)(void *))
{
	/* A listener has no connected ERTM ACK wait. Close it immediately so
	 * close()/InterruptedIOException is not queued behind a long
	 * connected-descriptor close. */
	return adopt_l2cap(fd, NETWORK_L2CAP_LISTENER, false, transport,
			   release_transport);
}

int fplinux_pm_network_adopt_l2cap_accepted(int fd, void *transport,
					    void (*release_transport)(void *))
{
	return adopt_l2cap(fd, NETWORK_L2CAP, true, transport,
			   release_transport);
}

void fplinux_pm_endpoint_error(const char *operation, int error)
{
	char message[160];
	const char *type = "java/io/IOException";

	if (error == ECANCELED)
		type = "java/io/InterruptedIOException";
	else if (error == EHOSTUNREACH || error == ECONNREFUSED ||
		 error == ENETUNREACH)
		type = "javax/microedition/io/ConnectionNotFoundException";
	snprintf(message, sizeof(message), "%s: %s", operation,
		 strerror(error));
	KNI_ThrowNew(type, message);
}

bool fplinux_pm_network_string(jobject string, char *out, size_t capacity)
{
	jchar chars[NI_MAXHOST];
	int length = KNI_GetStringLength(string);

	if (length <= 0 || (size_t)length >= capacity ||
	    (size_t)length > sizeof(chars) / sizeof(chars[0]))
		return false;
	KNI_GetStringRegion(string, 0, length, chars);
	for (int i = 0; i < length; i++) {
		if (chars[i] == 0 || chars[i] > 127)
			return false;
		out[i] = (char)chars[i];
	}
	out[length] = '\0';
	return true;
}

static void child_close_descriptors(int result_fd, rlim_t descriptor_limit)
{
	DIR *directory = opendir("/proc/self/fd");
	struct dirent *entry;

	if (!directory) {
		for (rlim_t fd = 0; fd < descriptor_limit; fd++) {
			if (fd != (rlim_t)result_fd)
				close((int)fd);
		}
		return;
	}
	while ((entry = readdir(directory))) {
		char *end;
		long fd = strtol(entry->d_name, &end, 10);

		if (*end == '\0' && fd >= 0 && fd <= INT_MAX &&
		    fd != result_fd && fd != dirfd(directory))
			close((int)fd);
	}
	closedir(directory);
}

static int resolve(const char *host, int port, int type, int flags,
		   struct resolver_result *result)
{
	struct addrinfo hints = {
		.ai_family = AF_UNSPEC,
		.ai_socktype = type,
		.ai_flags = AI_NUMERICSERV | flags,
	};
	struct addrinfo *addresses;
	char service[6];
	int status;

	snprintf(service, sizeof(service), "%u", (unsigned)port);
	status = getaddrinfo(host, service, &hints, &addresses);
	if (status != 0)
		return status;
	for (struct addrinfo *address = addresses;
	     address && result->count < RESOLVER_ADDRESSES;
	     address = address->ai_next) {
		struct network_address *out = &result->addresses[result->count];

		if (address->ai_family != AF_INET &&
		    address->ai_family != AF_INET6)
			continue;
		memcpy(&out->socket, address->ai_addr, address->ai_addrlen);
		out->length = address->ai_addrlen;
		result->count++;
	}
	freeaddrinfo(addresses);
	return 0;
}

static struct network_handle *start_resolve(const char *host, int port,
					    int type, int owner)
{
	enum network_resource resource =
		type == SOCK_STREAM ? NETWORK_TCP : NETWORK_UDP_LOOKUP;
	struct network_handle *item = new_handle(-1, resource);
	struct resolver_result result = { 0 };
	struct rlimit limit;
	int descriptors[2];

	if (!item)
		return NULL;
	item->owner = owner;
	item->pending = calloc(1, sizeof(*item->pending));
	if (!item->pending)
		goto error;
	if (resolve(host, port, type, AI_NUMERICHOST, &item->pending->result) ==
	    0)
		return item;
	item->pending->wire = (struct resolver_wire_input){ 0 };
	if (getrlimit(RLIMIT_NOFILE, &limit) < 0 ||
	    pipe2(descriptors, O_CLOEXEC | O_NONBLOCK) < 0)
		goto error;
	item->endpoint.fd = descriptors[0];
	item->resolver = fork();
	if (item->resolver == 0) {
		ssize_t written;
		uint8_t wire[RESOLVER_WIRE_MAX];
		size_t length;

		child_close_descriptors(
			descriptors[1],
			limit.rlim_cur < INT_MAX ? limit.rlim_cur : INT_MAX);
		resolve(host, port, type, 0, &result);
		_Static_assert(RESOLVER_WIRE_MAX <= PIPE_BUF,
			       "atomic resolver reply");
		if (!resolver_wire_encode(&result, wire, sizeof(wire), &length))
			_exit(1);
		do {
			written = write(descriptors[1], wire, length);
		} while (written < 0 && errno == EINTR);
		_exit(written == (ssize_t)length ? 0 : 1);
	}
	close(descriptors[1]);
	if (item->resolver < 0)
		goto error;
	return item;

error:
	{
		int error = errno;

		release(item, false);
		errno = error;
		return NULL;
	}
}

/* Return true when the child has supplied its address list, or has exited. */
static bool finish_resolve(struct network_handle *item)
{
	struct resolver_result result = { 0 };
	int status;

	if (!item->resolver)
		return true;
	status = resolver_wire_read(item->endpoint.fd, &item->pending->wire);
	if (status == 0)
		return false;
	if (status < 0 ||
	    !resolver_wire_decode(item->pending->wire.bytes,
				  item->pending->wire.length, &result))
		result.count = 0;
	item->pending->result = result;
	close(item->endpoint.fd);
	item->endpoint.fd = -1;
	stop_resolver(item);
	return true;
}

bool fplinux_pm_endpoint_prepare_wait(void)
{
	MidpReentryData *info = SNI_GetReentryData(NULL);

	if (!info)
		info = (MidpReentryData *)SNI_AllocateReentryData(
			sizeof(*info));
	return info != NULL;
}

bool fplinux_pm_endpoint_wait(int id, midpSignalType signal, short events)
{
	if (midp_thread_wait(signal, id, (void *)(uintptr_t)events) == 0)
		return true;
	KNI_ThrowNew("java/lang/OutOfMemoryError", "Networking wait state");
	return false;
}

bool fplinux_pm_endpoint_interrupted(void)
{
	const MidpReentryData *info = SNI_GetReentryData(NULL);

	return info && info->status == ECANCELED;
}

static MidpReentryData *network_wait(JVMSPI_BlockedThreadInfo *thread)
{
	MidpReentryData *info = thread->reentry_data;

	if (!info || thread->reentry_data_size != sizeof(*info))
		return NULL;
	if (info->waitingFor == NETWORK_READ_SIGNAL ||
	    info->waitingFor == NETWORK_WRITE_SIGNAL ||
	    info->waitingFor == NETWORK_EXCEPTION_SIGNAL ||
	    info->waitingFor == HOST_NAME_LOOKUP_SIGNAL)
		return info;
	return NULL;
}

bool fplinux_pm_network_has_waiters(JVMSPI_BlockedThreadInfo *threads,
				    int count)
{
	for (int i = 0; i < count; i++) {
		if (network_wait(&threads[i]))
			return true;
	}
	return false;
}

bool fplinux_pm_network_check_events(JVMSPI_BlockedThreadInfo *threads,
				     int count)
{
	bool ready = false;

	for (int i = 0; i < count; i++) {
		MidpReentryData *info = network_wait(&threads[i]);
		struct network_handle *item;
		struct fplinux_pm_endpoint *endpoint;
		struct pollfd descriptor;

		if (!info)
			continue;
		item = find_handle(info->descriptor);
		endpoint = item ? &item->endpoint : NULL;
		if (!endpoint) {
			info->status = ECANCELED;
		} else if (info->waitingFor == NETWORK_EXCEPTION_SIGNAL) {
			if (!endpoint->link_deadline_ms) {
				info->status = ECANCELED;
			} else if (monotonic_ms() >=
				   endpoint->link_deadline_ms) {
				info->status = ETIMEDOUT;
			} else if (endpoint->link_ready &&
				   endpoint->link_ready(
					   endpoint->link_context)) {
				info->status = 0;
			} else {
				/* Detect a closed/erroring socket even when a
				 * full transmit buffer keeps POLLOUT away. */
				descriptor = (struct pollfd){
					.fd = endpoint->fd,
					.events = 0,
				};
				if (descriptor.fd < 0 && item->owner)
					descriptor.fd = fplinux_pm_endpoint_fd(
						item->owner);
				if (poll(&descriptor, 1, 0) <= 0 ||
				    !(descriptor.revents &
				      (POLLERR | POLLHUP | POLLNVAL)))
					continue;
				info->status = EPIPE;
			}
		} else if (endpoint->timeout_ms &&
			   monotonic_ms() >= endpoint->timeout_ms) {
			info->status = ETIMEDOUT;
		} else if ((info->waitingFor == NETWORK_READ_SIGNAL &&
			    endpoint->input_closed) ||
			   (info->waitingFor == NETWORK_WRITE_SIGNAL &&
			    endpoint->output_closed)) {
			info->status = ECANCELED;
		} else {
			descriptor = (struct pollfd){
				.fd = endpoint->fd,
				.events = (short)(uintptr_t)info->pResult,
			};
			if (descriptor.fd < 0 && item->owner)
				descriptor.fd =
					fplinux_pm_endpoint_fd(item->owner);
			if (poll(&descriptor, 1, 0) <= 0)
				continue;
			info->status = 0;
		}
		midp_thread_unblock(threads[i].thread_id);
		ready = true;
	}
	return ready;
}

void fplinux_pm_network_cleanup(void)
{
	while (handles)
		release(handles, false);
	fplinux_pm_tls_cleanup();
}

void fplinux_pm_network_cancel(void)
{
	int count;
	JVMSPI_BlockedThreadInfo *threads;

	network_canceled = true;
	fplinux_pm_network_cleanup();
	threads = SNI_GetBlockedThreads(&count);
	fplinux_pm_network_check_events(threads, count);
}

static int begin_connect(struct network_handle *item)
{
	struct resolver_result *result = &item->pending->result;
	int error = EHOSTUNREACH;

	while (item->next_address < result->count) {
		struct network_address *address =
			&result->addresses[item->next_address++];
		int fd = socket(address->socket.sa.sa_family,
				SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);

		if (fd < 0) {
			error = errno;
			continue;
		}
		if (connect(fd, &address->socket.sa, address->length) == 0) {
			item->endpoint.fd = fd;
			return 0;
		}
		error = errno;
		if (error == EINPROGRESS) {
			item->endpoint.fd = fd;
			return error;
		}
		close(fd);
	}
	return error;
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_socket_NativeNetwork_connect(void)
{
	MidpReentryData *info = SNI_GetReentryData(NULL);
	struct network_handle *item = info ? find_handle(info->descriptor) :
					     NULL;
	int error = 0;
	int id = 0;

	if (info && !item) {
		error = ECANCELED;
	} else if (!info) {
		char host[NI_MAXHOST];
		bool valid;

		KNI_StartHandles(1);
		KNI_DeclareHandle(name);
		KNI_GetParameterAsObject(1, name);
		valid = fplinux_pm_network_string(name, host, sizeof(host));
		KNI_EndHandles();
		if (valid)
			item = start_resolve(host, KNI_GetParameterAsInt(2),
					     SOCK_STREAM, 0);
		error = item ? 0 : valid ? errno : EINVAL;
	}
	if (item) {
		id = item->endpoint.id;
		if (!finish_resolve(item)) {
			if (!fplinux_pm_endpoint_wait(
				    id, HOST_NAME_LOOKUP_SIGNAL, POLLIN))
				release(item, false);
			KNI_ReturnInt(0);
		}
		if (item->endpoint.fd >= 0) {
			socklen_t length = sizeof(error);

			if (getsockopt(item->endpoint.fd, SOL_SOCKET, SO_ERROR,
				       &error, &length) < 0)
				error = errno;
			if (error != 0) {
				close(item->endpoint.fd);
				item->endpoint.fd = -1;
			}
		}
		if (item->endpoint.fd < 0)
			error = begin_connect(item);
		if (error == EINPROGRESS) {
			if (!fplinux_pm_endpoint_wait(id, NETWORK_WRITE_SIGNAL,
						      POLLOUT))
				release(item, false);
			KNI_ReturnInt(0);
		}
		free(item->pending);
		item->pending = NULL;
		if (error != 0)
			release(item, false);
	}
	if (error != 0)
		fplinux_pm_endpoint_error("TCP connection", error);
	KNI_ReturnInt(id);
}

static int bind_endpoint(int port, int type)
{
	struct sockaddr_in6 address6 = {
		.sin6_family = AF_INET6,
		.sin6_port = htons(port),
	};
	struct sockaddr_in address4 = {
		.sin_family = AF_INET,
		.sin_port = htons(port),
	};
	int fd = socket(AF_INET6, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	int disabled = 0;
	const struct sockaddr *address = (struct sockaddr *)&address6;
	socklen_t length = sizeof(address6);

	if (fd < 0 || setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &disabled,
				 sizeof(disabled)) < 0) {
		if (fd >= 0)
			close(fd);
		fd = socket(AF_INET, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
		address = (struct sockaddr *)&address4;
		length = sizeof(address4);
	}
	if (fd < 0)
		return -1;
	if (type == SOCK_STREAM) {
		int enabled = 1;

		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enabled,
			   sizeof(enabled));
	}
	if (bind(fd, address, length) < 0 ||
	    (type == SOCK_STREAM && listen(fd, SOMAXCONN) < 0)) {
		int error = errno;

		close(fd);
		errno = error;
		return -1;
	}
	return fd;
}

static int publish_endpoint(int fd, enum network_resource resource,
			    const char *operation)
{
	struct network_handle *item;

	if (fd >= 0) {
		item = new_handle(fd, resource);
		if (item)
			return item->endpoint.id;
		int error = errno;

		close(fd);
		errno = error;
	}
	fplinux_pm_endpoint_error(operation, errno);
	return 0;
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_socket_NativeNetwork_bind(void)
{
	int port = KNI_GetParameterAsInt(1);
	bool udp = KNI_GetParameterAsBoolean(2);

	int fd = bind_endpoint(port, udp ? SOCK_DGRAM : SOCK_STREAM);

	KNI_ReturnInt(publish_endpoint(fd, udp ? NETWORK_UDP : NETWORK_LISTENER,
				       udp ? "UDP bind" : "TCP listen"));
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_socket_NativeNetwork_accept(void)
{
	int id = KNI_GetParameterAsInt(1);
	int fd = fplinux_pm_endpoint_fd(id);
	int accepted;

	if (fd < 0) {
		fplinux_pm_endpoint_error(
			"TCP accept",
			fplinux_pm_endpoint_interrupted() ? ECANCELED : EBADF);
		KNI_ReturnInt(0);
	}
	do {
		accepted =
			accept4(fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
	} while (accepted < 0 && errno == EINTR);
	if (accepted < 0 && errno == EAGAIN) {
		fplinux_pm_endpoint_wait(id, NETWORK_READ_SIGNAL, POLLIN);
		KNI_ReturnInt(0);
	}
	KNI_ReturnInt(publish_endpoint(accepted, NETWORK_TCP, "TCP accept"));
}

static int endpoint_address(int id, bool local, struct network_address *address)
{
	int fd = fplinux_pm_endpoint_fd(id);

	address->length = sizeof(address->socket);
	if (local)
		return getsockname(fd, &address->socket.sa, &address->length);
	return getpeername(fd, &address->socket.sa, &address->length);
}

static void unmapped_address(struct network_address *address)
{
	struct sockaddr_in6 *ipv6 = &address->socket.ipv6;

	if (ipv6->sin6_family == AF_INET6 &&
	    IN6_IS_ADDR_V4MAPPED(&ipv6->sin6_addr)) {
		struct sockaddr_in ipv4 = {
			.sin_family = AF_INET,
			.sin_port = ipv6->sin6_port,
		};

		memcpy(&ipv4.sin_addr, &ipv6->sin6_addr.s6_addr[12],
		       sizeof(ipv4.sin_addr));
		address->socket.ipv4 = ipv4;
		address->length = sizeof(ipv4);
	}
}

static unsigned address_port(const struct network_address *address)
{
	return ntohs(address->socket.sa.sa_family == AF_INET6 ?
			     address->socket.ipv6.sin6_port :
			     address->socket.ipv4.sin_port);
}

static int address_text(struct network_address *address, char *text,
			size_t capacity)
{
	unmapped_address(address);
	return getnameinfo(&address->socket.sa, address->length, text, capacity,
			   NULL, 0, NI_NUMERICHOST);
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_com_sun_midp_io_j2me_socket_NativeNetwork_address(void)
{
	struct network_address address;
	char text[NI_MAXHOST];

	KNI_StartHandles(1);
	KNI_DeclareHandle(result);
	if (endpoint_address(KNI_GetParameterAsInt(1),
			     KNI_GetParameterAsBoolean(2), &address) < 0)
		fplinux_pm_endpoint_error("Socket address", errno);
	else if (address_text(&address, text, sizeof(text)) != 0)
		fplinux_pm_endpoint_error("Socket address", EINVAL);
	else
		KNI_NewStringUTF(text, result);
	KNI_EndHandlesAndReturnObject(result);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_socket_NativeNetwork_port(void)
{
	struct network_address address;
	int port = 0;

	if (endpoint_address(KNI_GetParameterAsInt(1),
			     KNI_GetParameterAsBoolean(2), &address) < 0)
		fplinux_pm_endpoint_error("Socket port", errno);
	else
		port = address_port(&address);
	KNI_ReturnInt(port);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_socket_NativeNetwork_available(void)
{
	struct fplinux_pm_endpoint *endpoint =
		fplinux_pm_endpoint_get(KNI_GetParameterAsInt(1));
	int count = 0;

	if (!endpoint || endpoint->input_closed)
		fplinux_pm_endpoint_error("Socket available", EBADF);
	else if (endpoint->tls)
		count = fplinux_pm_tls_available(endpoint->tls);
	else if (ioctl(endpoint->fd, FIONREAD, &count) < 0)
		fplinux_pm_endpoint_error("Socket available", errno);
	KNI_ReturnInt(count);
}

static const struct {
	int level;
	int option;
} socket_options[] = {
	{ IPPROTO_TCP, TCP_NODELAY }, { SOL_SOCKET, SO_LINGER },
	{ SOL_SOCKET, SO_KEEPALIVE }, { SOL_SOCKET, SO_RCVBUF },
	{ SOL_SOCKET, SO_SNDBUF },
};

static bool check_option(int option, int value)
{
	if (option < 0 ||
	    option >=
		    (int)(sizeof(socket_options) / sizeof(socket_options[0])) ||
	    value < 0 || ((option == 3 || option == 4) && value == 0)) {
		KNI_ThrowNew("java/lang/IllegalArgumentException",
			     "Invalid socket option or value");
		return false;
	}
	return true;
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_socket_NativeNetwork_getOption(void)
{
	int fd = fplinux_pm_endpoint_fd(KNI_GetParameterAsInt(1));
	int option = KNI_GetParameterAsByte(2);
	int value = 1;
	struct linger linger;
	void *data = option == 1 ? (void *)&linger : (void *)&value;
	socklen_t length = option == 1 ? sizeof(linger) : sizeof(value);

	if (!check_option(option, value))
		KNI_ReturnInt(0);
	if (getsockopt(fd, socket_options[option].level,
		       socket_options[option].option, data, &length) < 0) {
		fplinux_pm_endpoint_error("Get socket option", errno);
		KNI_ReturnInt(0);
	}
	if (option == 0)
		value = !value;
	else if (option == 1)
		value = linger.l_onoff ? linger.l_linger : 0;
	else if (option == 3 || option == 4)
		value /= 2; /* Linux includes the kernel's storage overhead. */
	KNI_ReturnInt(value);
}

KNIEXPORT KNI_RETURNTYPE_VOID
Java_com_sun_midp_io_j2me_socket_NativeNetwork_setOption(void)
{
	int fd = fplinux_pm_endpoint_fd(KNI_GetParameterAsInt(1));
	int option = KNI_GetParameterAsByte(2);
	int value = KNI_GetParameterAsInt(3);
	struct linger linger = { .l_onoff = value != 0, .l_linger = value };
	const void *data = option == 1 ? (const void *)&linger :
					 (const void *)&value;
	socklen_t length = option == 1 ? sizeof(linger) : sizeof(value);

	if (!check_option(option, value))
		KNI_ReturnVoid();
	if (option == 0)
		value = !value;
	if (setsockopt(fd, socket_options[option].level,
		       socket_options[option].option, data, length) < 0)
		fplinux_pm_endpoint_error("Set socket option", errno);
	KNI_ReturnVoid();
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_socket_NativeNetwork_transfer(void)
{
	int id = KNI_GetParameterAsInt(1);
	int offset = KNI_GetParameterAsInt(3);
	int length = KNI_GetParameterAsInt(4);
	bool output = KNI_GetParameterAsBoolean(5);
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);
	int count = 0;
	int error = 0;
	short events = 0;
	bool valid;

	if (!endpoint ||
	    (output ? endpoint->output_closed : endpoint->input_closed)) {
		fplinux_pm_endpoint_error(
			"Socket stream",
			fplinux_pm_endpoint_interrupted() ? ECANCELED : EBADF);
		KNI_ReturnInt(0);
	}
	KNI_StartHandles(1);
	KNI_DeclareHandle(data);
	KNI_GetParameterAsObject(2, data);
	valid = offset >= 0 && length >= 0 &&
		offset <= KNI_GetArrayLength(data) - length;
	if (!valid) {
		KNI_ThrowNew("java/lang/IndexOutOfBoundsException",
			     "Socket buffer range");
	} else if (length > 0) {
		SNI_BEGIN_RAW_POINTERS;
		unsigned char *buffer =
			(unsigned char *)JavaByteArray(data) + offset;

		if (endpoint->tls) {
			count = fplinux_pm_tls_transfer(endpoint->tls, output,
							buffer, length);
			events = fplinux_pm_tls_poll_events(count);
			error = count < 0 ? EIO : 0;
		} else {
			do {
				count = output ? send(endpoint->fd, buffer,
						      length, MSG_NOSIGNAL) :
						 recv(endpoint->fd, buffer,
						      length, 0);
			} while (count < 0 && errno == EINTR);
			error = count < 0 ? errno : 0;
			if (error == EAGAIN)
				events = output ? POLLOUT : POLLIN;
		}
		SNI_END_RAW_POINTERS;
	}
	KNI_EndHandles();
	if (events)
		fplinux_pm_endpoint_wait(
			id, output ? NETWORK_WRITE_SIGNAL : NETWORK_READ_SIGNAL,
			events);
	else if (error != 0)
		fplinux_pm_endpoint_error(
			output ? "Socket write" : "Socket read", error);
	KNI_ReturnInt(!output && length > 0 && count == 0 ? -1 : count);
}

KNIEXPORT KNI_RETURNTYPE_VOID
Java_com_sun_midp_io_j2me_socket_NativeNetwork_closeStream(void)
{
	struct fplinux_pm_endpoint *endpoint =
		fplinux_pm_endpoint_get(KNI_GetParameterAsInt(1));
	bool output = KNI_GetParameterAsBoolean(2);

	if (endpoint) {
		if (output)
			endpoint->output_closed = true;
		else
			endpoint->input_closed = true;
	}
	KNI_ReturnVoid();
}

KNIEXPORT KNI_RETURNTYPE_VOID
Java_com_sun_midp_io_j2me_socket_NativeNetwork_close(void)
{
	fplinux_pm_network_close_endpoint(KNI_GetParameterAsInt(1));
	KNI_ReturnVoid();
}

static int udp_send(int fd, struct network_handle *lookup,
		    const unsigned char *data, int length)
{
	struct network_address local;
	int error = EHOSTUNREACH;

	local.length = sizeof(local.socket);
	if (getsockname(fd, &local.socket.sa, &local.length) < 0)
		return errno;
	while (lookup->next_address < lookup->pending->result.count) {
		struct network_address address =
			lookup->pending->result.addresses[lookup->next_address];
		int family = address.socket.sa.sa_family;
		ssize_t sent;

		if (family == AF_INET &&
		    local.socket.sa.sa_family == AF_INET6) {
			struct sockaddr_in6 mapped = {
				.sin6_family = AF_INET6,
				.sin6_port = address.socket.ipv4.sin_port,
			};

			mapped.sin6_addr.s6_addr[10] = 0xff;
			mapped.sin6_addr.s6_addr[11] = 0xff;
			memcpy(&mapped.sin6_addr.s6_addr[12],
			       &address.socket.ipv4.sin_addr,
			       sizeof(address.socket.ipv4.sin_addr));
			address.socket.ipv6 = mapped;
			address.length = sizeof(mapped);
		} else if (family != local.socket.sa.sa_family) {
			lookup->next_address++;
			continue;
		}
		do {
			sent = sendto(fd, data, length, MSG_NOSIGNAL,
				      &address.socket.sa, address.length);
		} while (sent < 0 && errno == EINTR);
		if (sent >= 0)
			return sent == length ? 0 : EIO;
		error = errno;
		if (error == EAGAIN)
			return error;
		lookup->next_address++;
	}
	return error;
}

static bool valid_array_range(jarray array, int offset, int count)
{
	if (!KNI_IsNullHandle(array) && offset >= 0 && count >= 0 &&
	    offset <= KNI_GetArrayLength(array) - count)
		return true;
	KNI_ThrowNew("java/lang/IllegalArgumentException",
		     "Datagram buffer range");
	return false;
}

KNIEXPORT KNI_RETURNTYPE_VOID
Java_com_sun_midp_io_j2me_socket_NativeNetwork_send(void)
{
	int owner = KNI_GetParameterAsInt(1);
	int fd = fplinux_pm_endpoint_fd(owner);
	int offset = KNI_GetParameterAsInt(5);
	int length = KNI_GetParameterAsInt(6);
	MidpReentryData *info = SNI_GetReentryData(NULL);
	struct network_handle *lookup = info ? find_handle(info->descriptor) :
					       NULL;
	int error = 0;
	short events = 0;

	if (fd < 0 || (info && !lookup)) {
		fplinux_pm_endpoint_error("Datagram send",
					  info ? ECANCELED : EBADF);
		KNI_ReturnVoid();
	}
	KNI_StartHandles(2);
	KNI_DeclareHandle(name);
	KNI_DeclareHandle(data);
	KNI_GetParameterAsObject(4, data);
	if (!valid_array_range(data, offset, length)) {
		if (lookup)
			release(lookup, false);
		lookup = NULL;
	} else if (!lookup) {
		char host[NI_MAXHOST];

		KNI_GetParameterAsObject(2, name);
		if (fplinux_pm_network_string(name, host, sizeof(host))) {
			lookup = start_resolve(host, KNI_GetParameterAsInt(3),
					       SOCK_DGRAM, owner);
			error = lookup ? 0 : errno;
		} else {
			error = EINVAL;
		}
	}
	if (lookup) {
		if (!finish_resolve(lookup)) {
			events = POLLIN;
		} else {
			SNI_BEGIN_RAW_POINTERS;
			error = udp_send(fd, lookup,
					 (unsigned char *)JavaByteArray(data) +
						 offset,
					 length);
			SNI_END_RAW_POINTERS;
			if (error == EAGAIN)
				events = POLLOUT;
		}
	}
	KNI_EndHandles();
	if (events) {
		if (!fplinux_pm_endpoint_wait(lookup->endpoint.id,
					      HOST_NAME_LOOKUP_SIGNAL, events))
			release(lookup, false);
	} else {
		if (lookup)
			release(lookup, false);
		if (error != 0)
			fplinux_pm_endpoint_error("Datagram send", error);
	}
	KNI_ReturnVoid();
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_com_sun_midp_io_j2me_socket_NativeNetwork_receive(void)
{
	int id = KNI_GetParameterAsInt(1);
	int fd = fplinux_pm_endpoint_fd(id);
	int offset = KNI_GetParameterAsInt(3);
	int length = KNI_GetParameterAsInt(4);
	struct network_address address;
	ssize_t count;
	int error = 0;

	KNI_StartHandles(3);
	KNI_DeclareHandle(data);
	KNI_DeclareHandle(size);
	KNI_DeclareHandle(result);
	KNI_GetParameterAsObject(2, data);
	KNI_GetParameterAsObject(5, size);
	if (fd < 0) {
		fplinux_pm_endpoint_error(
			"Datagram receive",
			fplinux_pm_endpoint_interrupted() ? ECANCELED : EBADF);
	} else if (valid_array_range(data, offset, length)) {
		SNI_BEGIN_RAW_POINTERS;
		do {
			address.length = sizeof(address.socket);
			count = recvfrom(fd, JavaByteArray(data) + offset,
					 length, 0, &address.socket.sa,
					 &address.length);
		} while (count < 0 && errno == EINTR);
		error = count < 0 ? errno : 0;
		SNI_END_RAW_POINTERS;
		if (error == 0) {
			char host[NI_MAXHOST];
			char url[NI_MAXHOST + 24];

			if (address_text(&address, host, sizeof(host)) != 0) {
				fplinux_pm_endpoint_error("Datagram sender",
							  EINVAL);
			} else {
				const char *format =
					address.socket.sa.sa_family ==
							AF_INET6 ?
						"datagram://[%s]:%u" :
						"datagram://%s:%u";

				snprintf(url, sizeof(url), format, host,
					 address_port(&address));
				KNI_SetIntArrayElement(size, 0, count);
				KNI_NewStringUTF(url, result);
			}
		} else if (error != EAGAIN) {
			fplinux_pm_endpoint_error("Datagram receive", error);
		}
	}
	if (error == EAGAIN)
		fplinux_pm_endpoint_wait(id, NETWORK_READ_SIGNAL, POLLIN);
	KNI_EndHandlesAndReturnObject(result);
}
