/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
/*
 * Numeric RFCOMM client transport for com.sun.midp.io.j2me.btspp.
 *
 * The socket owns no lifecycle state of its own: the existing network
 * endpoint table owns the descriptor and the logical ID, and its poller
 * provides NETWORK_READ_SIGNAL/NETWORK_WRITE_SIGNAL readiness. Only a connect
 * that is still pending keeps a small state object attached to the endpoint.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/ioctl.h>
#include <sys/socket.h>

#include <commonKNIMacros.h>
#include <kni.h>
#include <midp_thread.h>
#include <sni.h>

#include "fplinux-pm-rfcomm-uapi.h"
#include "fplinux-pm-bluetooth.h"
#include "port/bluetooth/fplinux-pm-acl.h"
#include "port/bluetooth/fplinux-pm-address.h"
#include "port/bluetooth/fplinux-pm-link-state.h"
#include "port/bluetooth/fplinux-pm-live-security.h"
#include "port/network/network-internal.h"

enum rfcomm_status {
	RFCOMM_OK = 0,
	RFCOMM_ERR_INVALID = -1,
	RFCOMM_ERR_IO = -2,
	RFCOMM_ERR_TIMEOUT = -3,
	RFCOMM_ERR_CANCELLED = -4,
	RFCOMM_ERR_PEER = -5,
	RFCOMM_ERR_SECURITY = -6,
	RFCOMM_ERR_UNSUPPORTED = -7,
	RFCOMM_ERR_CLOSED = -9,
	RFCOMM_ERR_CHANNEL = -10,
	RFCOMM_ERR_NOMEM = -12,
	RFCOMM_ERR_AGAIN = -13,
	RFCOMM_ERR_PENDING = -14,
	RFCOMM_ERR_RADIO = -15,
};

enum rfcomm_security_flag {
	RFCOMM_SEC_NONE = 0,
	RFCOMM_SEC_AUTH = 1u << 0,
	RFCOMM_SEC_ENCRYPT = 1u << 1,
};

#define RFCOMM_MAX_CHANNEL 30
#define RFCOMM_CONNECT_TIMEOUT_MS 10000

struct pending_connect {
	int fd;
	int64_t deadline_ms;
	uint8_t peer[6];
	uint8_t channel;
	uint32_t security;
};

static int64_t monotonic_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return 0;
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

struct rfcomm_endpoint_names {
	uint8_t local_address[6];
	uint8_t peer_address[6];
	uint8_t peer_channel;
	uint32_t security_observed;
	uint16_t hci_handle;
	bool hci_handle_valid;
};

static int status_error(int error)
{
	switch (error) {
	case EACCES:
	case EPERM:
		return RFCOMM_ERR_SECURITY;
	case ECONNREFUSED:
	case EHOSTUNREACH:
	case ENETUNREACH:
	case ENOTCONN:
		return RFCOMM_ERR_PEER;
	case ETIMEDOUT:
		return RFCOMM_ERR_TIMEOUT;
	case ECANCELED:
		return RFCOMM_ERR_CANCELLED;
	case EBADF:
	case ECONNRESET:
	case EPIPE:
		return RFCOMM_ERR_CLOSED;
	case EADDRINUSE:
		return RFCOMM_ERR_CHANNEL;
	case EINVAL:
		return RFCOMM_ERR_INVALID;
	case EAFNOSUPPORT:
	case EOPNOTSUPP:
	case ENOPROTOOPT:
	case ENODEV:
		return RFCOMM_ERR_UNSUPPORTED;
	default:
		return RFCOMM_ERR_IO;
	}
}

static int status_errno(int result)
{
	switch (result) {
	case RFCOMM_ERR_CANCELLED:
		return ECANCELED;
	case RFCOMM_ERR_CLOSED:
		return EPIPE;
	case RFCOMM_ERR_PEER:
		return ECONNRESET;
	case RFCOMM_ERR_SECURITY:
		return EACCES;
	case RFCOMM_ERR_TIMEOUT:
		return ETIMEDOUT;
	case RFCOMM_ERR_INVALID:
		return EINVAL;
	case RFCOMM_ERR_UNSUPPORTED:
		return EOPNOTSUPP;
	default:
		return EIO;
	}
}

static bool address_equal(const uint8_t left[6], const uint8_t right[6])
{
	return memcmp(left, right, 6) == 0;
}

static int security_check(uint32_t requested)
{
	if (requested & ~(RFCOMM_SEC_AUTH | RFCOMM_SEC_ENCRYPT))
		return RFCOMM_ERR_INVALID;
	if ((requested & RFCOMM_SEC_ENCRYPT) && !(requested & RFCOMM_SEC_AUTH))
		return RFCOMM_ERR_INVALID;
	return RFCOMM_OK;
}

static int security_verify(uint32_t requested, uint32_t observed)
{
	if ((requested & RFCOMM_SEC_AUTH) && !(observed & RFCOMM_LM_AUTH))
		return RFCOMM_ERR_SECURITY;
	if ((requested & RFCOMM_SEC_ENCRYPT) && !(observed & RFCOMM_LM_ENCRYPT))
		return RFCOMM_ERR_SECURITY;
	return RFCOMM_OK;
}

static int security_apply(int fd, uint32_t requested, uint32_t *observed)
{
	uint32_t bits = 0;
	uint32_t value = 0;
	socklen_t length = sizeof(value);
	int result;

	if (fd < 0 || !observed)
		return RFCOMM_ERR_INVALID;
	result = security_check(requested);
	if (result != RFCOMM_OK)
		return result;
	if (requested & RFCOMM_SEC_AUTH)
		bits |= RFCOMM_LM_AUTH;
	if (requested & RFCOMM_SEC_ENCRYPT)
		bits |= RFCOMM_LM_ENCRYPT;
	if (bits &&
	    setsockopt(fd, SOL_RFCOMM, RFCOMM_LM, &bits, sizeof(bits)) < 0)
		return RFCOMM_ERR_SECURITY;
	if (requested) {
		struct bt_security security = {
			.level = BT_SECURITY_MEDIUM,
			.key_size = 0,
		};

		if (setsockopt(fd, SOL_BLUETOOTH, BT_SECURITY, &security,
			       sizeof(security)) < 0)
			return RFCOMM_ERR_SECURITY;
	}
	if (getsockopt(fd, SOL_RFCOMM, RFCOMM_LM, &value, &length) < 0)
		return RFCOMM_ERR_SECURITY;
	*observed = value & (RFCOMM_LM_AUTH | RFCOMM_LM_ENCRYPT);
	return security_verify(requested, *observed);
}

static int acl_verify(const struct rfcomm_endpoint_names *names,
		      uint32_t requested)
{
	uint16_t handle = 0;
	uint32_t bits = 0;
	const char *phase = NULL;
	int result;

	if (requested == RFCOMM_SEC_NONE)
		return RFCOMM_OK;
	if (!names->hci_handle_valid)
		return RFCOMM_ERR_SECURITY;
	result = fplinux_pm_acl_query(names->local_address, names->peer_address,
				      &handle, &bits, &phase);
	if (result != FPLINUX_PM_ACL_PRESENT)
		return RFCOMM_ERR_SECURITY;
	/* The exact peer/controller handle must match even when it is zero. */
	if (names->hci_handle != handle)
		return RFCOMM_ERR_SECURITY;
	if ((requested & RFCOMM_SEC_AUTH) && !(bits & FPLINUX_PM_ACL_AUTH))
		return RFCOMM_ERR_SECURITY;
	if ((requested & RFCOMM_SEC_ENCRYPT) &&
	    !(bits & FPLINUX_PM_ACL_ENCRYPT))
		return RFCOMM_ERR_SECURITY;
	return RFCOMM_OK;
}

static int endpoint_names(int fd, struct rfcomm_endpoint_names *names)
{
	struct sockaddr_rc local;
	struct sockaddr_rc peer;
	socklen_t length = sizeof(local);
	struct rfcomm_conninfo conninfo;
	socklen_t conninfo_length = sizeof(conninfo);
	socklen_t observed_length = sizeof(names->security_observed);

	memset(names, 0, sizeof(*names));
	if (getsockname(fd, (struct sockaddr *)&local, &length) < 0)
		return RFCOMM_ERR_IO;
	memcpy(names->local_address, local.rc_bdaddr, 6);
	length = sizeof(peer);
	if (getpeername(fd, (struct sockaddr *)&peer, &length) < 0)
		return RFCOMM_ERR_PEER;
	memcpy(names->peer_address, peer.rc_bdaddr, 6);
	names->peer_channel = peer.rc_channel;
	if (getsockopt(fd, SOL_RFCOMM, RFCOMM_LM, &names->security_observed,
		       &observed_length) < 0)
		names->security_observed = 0;
	if (getsockopt(fd, SOL_RFCOMM, RFCOMM_CONNINFO, &conninfo,
		       &conninfo_length) == 0) {
		names->hci_handle = conninfo.hci_handle;
		names->hci_handle_valid = true;
	}
	return RFCOMM_OK;
}

static int rfcomm_live_read_acl(void *context, uint16_t *handle, uint32_t *bits)
{
	struct fplinux_pm_endpoint *endpoint = context;
	struct rfcomm_endpoint_names names;
	const char *phase = NULL;
	uint16_t queried = 0;
	int result;

	if (bits)
		*bits = 0;
	if (handle)
		*handle = 0;
	if (!endpoint || endpoint->fd < 0)
		return FPLINUX_PM_LINK_QUERY_UNAVAILABLE;
	if (endpoint_names(endpoint->fd, &names) != RFCOMM_OK ||
	    !names.hci_handle_valid)
		return FPLINUX_PM_LINK_QUERY_UNAVAILABLE;
	result = fplinux_pm_acl_query(names.local_address, names.peer_address,
				      &queried, bits, &phase);
	if (result != FPLINUX_PM_LINK_QUERY_PRESENT)
		return result;
	if (queried != names.hci_handle)
		return FPLINUX_PM_LINK_QUERY_UNAVAILABLE;
	if (handle)
		*handle = queried;
	return FPLINUX_PM_LINK_QUERY_PRESENT;
}

static int rfcomm_live_request(void *context)
{
	struct fplinux_pm_endpoint *endpoint = context;

	if (!endpoint || endpoint->fd < 0)
		return -ENOTCONN;
	if (setsockopt(endpoint->fd, SOL_BLUETOOTH, BT_SECURITY_UPGRADE, NULL,
		       0) < 0)
		return -errno;
	return 0;
}

static int rfcomm_live_identity(void *context, char local[13], char peer[13])
{
	struct fplinux_pm_endpoint *endpoint = context;
	struct rfcomm_endpoint_names names;

	if (!endpoint || endpoint->fd < 0 ||
	    endpoint_names(endpoint->fd, &names) != RFCOMM_OK ||
	    fplinux_pm_address_text(names.local_address, local) != RFCOMM_OK ||
	    fplinux_pm_address_text(names.peer_address, peer) != RFCOMM_OK ||
	    !strcmp(local, "000000000000") || !strcmp(peer, "000000000000"))
		return -1;
	return 0;
}

const struct fplinux_pm_live_ops fplinux_pm_rfcomm_live_ops = {
	.read_acl = rfcomm_live_read_acl,
	.request = rfcomm_live_request,
	.identity = rfcomm_live_identity,
};

static int connect_begin(struct pending_connect *state, const char *peer_text,
			 int channel, uint32_t security, bool timeouts)
{
	struct sockaddr_rc peer;
	uint8_t expected[6];
	int result;
	int fd;

	memset(state, 0, sizeof(*state));
	state->fd = -1;
	if (timeouts)
		state->deadline_ms = monotonic_ms() + RFCOMM_CONNECT_TIMEOUT_MS;
	if (!peer_text || channel < 1 || channel > RFCOMM_MAX_CHANNEL)
		return RFCOMM_ERR_INVALID;
	result = security_check(security);
	if (result != RFCOMM_OK)
		return result;
	result = fplinux_pm_address_parse(peer_text, expected);
	if (result != RFCOMM_OK)
		return result;
	state->channel = (uint8_t)channel;
	state->security = security;
	memcpy(state->peer, expected, 6);
	memset(&peer, 0, sizeof(peer));
	peer.rc_family = AF_BLUETOOTH;
	peer.rc_channel = (uint8_t)channel;
	memcpy(peer.rc_bdaddr, expected, 6);
	fd = socket(AF_BLUETOOTH, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC,
		    BTPROTO_RFCOMM);
	if (fd < 0)
		return status_error(errno);
	{
		uint32_t observed = 0;

		result = security_apply(fd, security, &observed);
	}
	if (result != RFCOMM_OK) {
		close(fd);
		return result;
	}
	if (connect(fd, (struct sockaddr *)&peer, sizeof(peer)) < 0 &&
	    errno != EINPROGRESS && errno != EALREADY && errno != EISCONN) {
		result = status_error(errno);
		close(fd);
		return result;
	}
	state->fd = fd;
	return RFCOMM_OK;
}

static int connect_finish(struct pending_connect *state)
{
	struct rfcomm_endpoint_names names;
	struct pollfd descriptor;
	short revents;
	socklen_t length;
	int error = 0;
	int result;

	if (!state || state->fd < 0)
		return RFCOMM_ERR_INVALID;
	if (state->deadline_ms && monotonic_ms() >= state->deadline_ms)
		return RFCOMM_ERR_TIMEOUT;
	descriptor = (struct pollfd){
		.fd = state->fd,
		.events = POLLOUT,
	};
	do {
		result = poll(&descriptor, 1, 0);
	} while (result < 0 && errno == EINTR);
	if (result < 0)
		return RFCOMM_ERR_IO;
	if (result == 0)
		return RFCOMM_ERR_PENDING;
	revents = descriptor.revents;
	length = sizeof(error);
	if (getsockopt(state->fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0)
		return RFCOMM_ERR_IO;
	if (error)
		return status_error(error);
	if (revents & (POLLERR | POLLHUP | POLLNVAL))
		return RFCOMM_ERR_CLOSED;
	result = endpoint_names(state->fd, &names);
	if (result != RFCOMM_OK)
		return result;
	if (!address_equal(names.peer_address, state->peer) ||
	    (names.peer_channel && names.peer_channel != state->channel))
		return RFCOMM_ERR_PEER;
	result = security_verify(state->security, names.security_observed);
	if (result != RFCOMM_OK)
		return result;
	result = acl_verify(&names, state->security);
	if (result != RFCOMM_OK)
		return result;
	/* The network endpoint owns the descriptor from adoption onward. */
	return RFCOMM_OK;
}

/* Called only before the state is attached to a network endpoint. */
static void discard_connect(struct pending_connect *state)
{
	if (state && state->fd >= 0)
		close(state->fd);
	free(state);
}

/* Release callback for an endpoint that already owns the descriptor. */
static void release_connect(void *pointer)
{
	free(pointer);
}

static int terminal_events(int fd)
{
	struct pollfd descriptor = {
		.fd = fd,
		.events = POLLIN,
	};

	if (poll(&descriptor, 1, 0) <= 0)
		return 0;
	return descriptor.revents & (POLLERR | POLLHUP | POLLNVAL);
}

static int rfcomm_recv_once(int fd, void *buffer, size_t length,
			    size_t *read_out)
{
	ssize_t count;

	if (fd < 0 || !buffer || !read_out)
		return RFCOMM_ERR_INVALID;
	*read_out = 0;
	if (length == 0)
		return RFCOMM_OK;
	for (;;) {
		count = recv(fd, buffer, length, MSG_DONTWAIT);
		if (count > 0) {
			*read_out = (size_t)count;
			return RFCOMM_OK;
		}
		if (count == 0)
			return RFCOMM_OK;
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK)
			return RFCOMM_ERR_AGAIN;
		return status_error(errno);
	}
}

static int rfcomm_send_once(int fd, const void *buffer, size_t length,
			    size_t *written_out)
{
	ssize_t count;

	if (fd < 0 || !buffer || !written_out)
		return RFCOMM_ERR_INVALID;
	*written_out = 0;
	if (length == 0)
		return RFCOMM_OK;
	for (;;) {
		count = send(fd, buffer, length, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (count > 0) {
			*written_out = (size_t)count;
			return RFCOMM_OK;
		}
		if (count == 0)
			return RFCOMM_ERR_IO;
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK)
			return RFCOMM_ERR_AGAIN;
		return status_error(errno);
	}
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_connect(void)
{
	MidpReentryData *info = SNI_GetReentryData(NULL);
	struct fplinux_pm_endpoint *endpoint = NULL;
	struct pending_connect *state = NULL;
	int id = 0;
	int result = RFCOMM_ERR_INVALID;

	if (info && info->waitingFor == NETWORK_WRITE_SIGNAL) {
		endpoint = fplinux_pm_endpoint_get(info->descriptor);
		if (!endpoint || !endpoint->transport) {
			KNI_ThrowNew("java/io/InterruptedIOException",
				     "RFCOMM connect cancelled");
			KNI_ReturnInt(0);
		}
		state = endpoint->transport;
		id = endpoint->id;
	} else {
		char peer[32];
		bool valid;

		KNI_StartHandles(1);
		KNI_DeclareHandle(text);
		KNI_GetParameterAsObject(1, text);
		valid = fplinux_pm_network_string(text, peer, sizeof(peer));
		KNI_EndHandles();
		if (!valid) {
			KNI_ReturnInt(RFCOMM_ERR_INVALID);
		}
		switch (fplinux_pm_bluetooth_transport_state()) {
		case FPLINUX_PM_BLUETOOTH_TRANSPORT_READY:
			break;
		case FPLINUX_PM_BLUETOOTH_TRANSPORT_PENDING:
			/* The adapter wait already marked this Java thread
			 * blocked; re-entry re-fetches the arguments. */
			KNI_ReturnInt(0);
		case FPLINUX_PM_BLUETOOTH_TRANSPORT_FAILED:
			KNI_ReturnInt(RFCOMM_ERR_NOMEM);
		case FPLINUX_PM_BLUETOOTH_TRANSPORT_OFF:
		case FPLINUX_PM_BLUETOOTH_TRANSPORT_UNAVAILABLE:
			KNI_ReturnInt(RFCOMM_ERR_RADIO);
		}
		state = calloc(1, sizeof(*state));
		if (!state)
			KNI_ReturnInt(RFCOMM_ERR_NOMEM);
		result = connect_begin(state, peer, KNI_GetParameterAsInt(2),
				       (uint32_t)KNI_GetParameterAsInt(3),
				       KNI_GetParameterAsBoolean(4));
		if (result != RFCOMM_OK) {
			free(state);
			KNI_ReturnInt(result);
		}
		id = fplinux_pm_network_adopt_rfcomm(state->fd, state,
						     release_connect);
		if (!id) {
			int saved = errno;

			discard_connect(state);
			KNI_ReturnInt(saved == ENOMEM ? RFCOMM_ERR_NOMEM :
							RFCOMM_ERR_IO);
		}
		endpoint = fplinux_pm_endpoint_get(id);
		if (!endpoint) {
			fplinux_pm_network_close_endpoint(id);
			KNI_ReturnInt(RFCOMM_ERR_IO);
		}
		endpoint->timeout_ms = (uint64_t)state->deadline_ms;
	}
	result = connect_finish(state);
	if (result == RFCOMM_ERR_PENDING) {
		if (!fplinux_pm_endpoint_wait(id, NETWORK_WRITE_SIGNAL,
					      POLLOUT)) {
			fplinux_pm_network_close_endpoint(id);
			KNI_ReturnInt(0);
		}
		KNI_ReturnInt(0);
	}
	if (result != RFCOMM_OK) {
		fplinux_pm_network_close_endpoint(id);
		KNI_ReturnInt(result);
	}
	endpoint->transport = NULL;
	endpoint->release_transport = NULL;
	endpoint->timeout_ms = 0;
	fplinux_pm_live_security_attach(id, &fplinux_pm_rfcomm_live_ops,
					endpoint);
	free(state);
	KNI_ReturnInt(id);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_listen(void)
{
	int security = KNI_GetParameterAsInt(1);
	char local_text[13];
	uint8_t local_address[6];
	struct sockaddr_rc local;
	int fd;
	int result;
	int id;
	int hold = 1;
	uint32_t observed = 0;

	switch (fplinux_pm_bluetooth_transport_state()) {
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_READY:
		break;
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_PENDING:
		KNI_ReturnInt(0);
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_FAILED:
		KNI_ReturnInt(RFCOMM_ERR_NOMEM);
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_OFF:
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_UNAVAILABLE:
		KNI_ReturnInt(RFCOMM_ERR_RADIO);
	}
	result = security_check((uint32_t)security);
	if (result != RFCOMM_OK)
		KNI_ReturnInt(result);
	/* Bind the adapter that owns the current BlueZ inventory entry, as
	 * L2CAP does. A wildcard RFCOMM listener would not match the
	 * concrete source of accepted children in the kernel occupancy
	 * check. */
	if (!fplinux_pm_bluetooth_local_address(local_text) ||
	    fplinux_pm_address_parse(local_text, local_address) != RFCOMM_OK)
		KNI_ReturnInt(RFCOMM_ERR_RADIO);
	fd = socket(AF_BLUETOOTH, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC,
		    BTPROTO_RFCOMM);
	if (fd < 0)
		KNI_ReturnInt(status_error(errno));
	result = security_apply(fd, (uint32_t)security, &observed);
	if (result != RFCOMM_OK) {
		close(fd);
		KNI_ReturnInt(result);
	}
	memset(&local, 0, sizeof(local));
	local.rc_family = AF_BLUETOOTH;
	memcpy(local.rc_bdaddr, local_address, 6);
	local.rc_channel = 0;
	/* Opt in before bind()/listen(): the kernel accepts the request on an
	 * unbound socket, and only a later listen() makes it effective for
	 * accepted server children. Without this option the kernel keeps its
	 * stock listener-only occupancy. */
	if (setsockopt(fd, SOL_RFCOMM, RFCOMM_HOLD_CHANNEL, &hold,
		       sizeof(hold)) < 0) {
		result = status_error(errno);
		close(fd);
		KNI_ReturnInt(result);
	}
	if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) {
		result = status_error(errno);
		close(fd);
		KNI_ReturnInt(result);
	}
	if (listen(fd, 4) < 0) {
		result = errno == EINVAL ? RFCOMM_ERR_CHANNEL :
					   status_error(errno);
		close(fd);
		KNI_ReturnInt(result);
	}
	id = fplinux_pm_network_adopt_rfcomm_listener(fd, (uint32_t)security);
	if (!id) {
		int saved = errno;

		close(fd);
		KNI_ReturnInt(saved == ENOMEM ? RFCOMM_ERR_NOMEM :
						RFCOMM_ERR_IO);
	}
	KNI_ReturnInt(id);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_channel(void)
{
	int id = KNI_GetParameterAsInt(1);
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);
	struct sockaddr_rc local;
	socklen_t length = sizeof(local);

	if (!endpoint || !endpoint->rfcomm_listener ||
	    getsockname(endpoint->fd, (struct sockaddr *)&local, &length) < 0 ||
	    local.rc_channel < 1 || local.rc_channel > RFCOMM_MAX_CHANNEL) {
		fplinux_pm_endpoint_error(
			"RFCOMM listen channel",
			fplinux_pm_endpoint_interrupted() ? ECANCELED : EBADF);
		KNI_ReturnInt(0);
	}
	KNI_ReturnInt(local.rc_channel);
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_localAddress(void)
{
	char text[13];
	bool valid;

	KNI_StartHandles(1);
	KNI_DeclareHandle(result);
	valid = fplinux_pm_bluetooth_local_address(text);
	if (valid)
		KNI_NewStringUTF(text, result);
	else
		KNI_ThrowNew("java/io/IOException",
			     "Bluetooth address unavailable");
	KNI_EndHandlesAndReturnObject(result);
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_peer(void)
{
	int id = KNI_GetParameterAsInt(1);
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);
	struct sockaddr_rc peer;
	socklen_t length = sizeof(peer);
	char text[13];
	bool valid;

	KNI_StartHandles(1);
	KNI_DeclareHandle(result);
	valid = endpoint && endpoint->fd >= 0 &&
		getpeername(endpoint->fd, (struct sockaddr *)&peer, &length) ==
			0 &&
		fplinux_pm_address_text(peer.rc_bdaddr, text) == RFCOMM_OK;
	if (valid)
		KNI_NewStringUTF(text, result);
	else
		KNI_ThrowNew("java/io/IOException",
			     "RFCOMM peer address unavailable");
	KNI_EndHandlesAndReturnObject(result);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_linkState0(void)
{
	int id = KNI_GetParameterAsInt(1);
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);
	uint16_t handle = 0;
	uint32_t bits = 0;
	int result;

	if (!endpoint || endpoint->fd < 0)
		return FPLINUX_PM_LINK_STATE_UNAVAILABLE;
	result = rfcomm_live_read_acl(endpoint, &handle, &bits);
	if (result == FPLINUX_PM_LINK_QUERY_ABSENT)
		return FPLINUX_PM_LINK_STATE_ABSENT;
	if (result != FPLINUX_PM_LINK_QUERY_PRESENT)
		return FPLINUX_PM_LINK_STATE_UNAVAILABLE;
	return FPLINUX_PM_LINK_STATE_PRESENT | (int)bits;
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_accept(void)
{
	MidpReentryData *info = SNI_GetReentryData(NULL);
	int id = info ? info->descriptor : KNI_GetParameterAsInt(1);
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);
	struct rfcomm_endpoint_names names;
	int accepted;
	int result;

	if (!endpoint || !endpoint->rfcomm_listener) {
		KNI_ThrowNew("java/io/InterruptedIOException",
			     "RFCOMM accept cancelled");
		KNI_ReturnInt(0);
	}
	for (;;) {
		accepted = accept4(endpoint->fd, NULL, NULL,
				   SOCK_NONBLOCK | SOCK_CLOEXEC);
		if (accepted >= 0)
			break;
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK) {
			fplinux_pm_endpoint_wait(id, NETWORK_READ_SIGNAL,
						 POLLIN);
			KNI_ReturnInt(0);
		}
		result = status_error(errno);
		KNI_ReturnInt(result);
	}
	result = endpoint_names(accepted, &names);
	if (result == RFCOMM_OK)
		result = security_verify(endpoint->rfcomm_security,
					 names.security_observed);
	if (result == RFCOMM_OK)
		result = acl_verify(&names, endpoint->rfcomm_security);
	if (result != RFCOMM_OK) {
		close(accepted);
		KNI_ReturnInt(result);
	}
	id = fplinux_pm_network_adopt_rfcomm_accepted(accepted);
	if (!id) {
		int saved = errno;

		close(accepted);
		KNI_ReturnInt(saved == ENOMEM ? RFCOMM_ERR_NOMEM :
						RFCOMM_ERR_IO);
	}
	endpoint = fplinux_pm_endpoint_get(id);
	if (endpoint)
		fplinux_pm_live_security_attach(id, &fplinux_pm_rfcomm_live_ops,
						endpoint);
	KNI_ReturnInt(id);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_transfer(void)
{
	int id = KNI_GetParameterAsInt(1);
	int offset = KNI_GetParameterAsInt(3);
	int length = KNI_GetParameterAsInt(4);
	bool output = KNI_GetParameterAsBoolean(5);
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);
	int result = RFCOMM_OK;
	int count = 0;
	bool valid;
	bool terminal = false;

	if (!endpoint ||
	    (output ? endpoint->output_closed : endpoint->input_closed)) {
		fplinux_pm_endpoint_error(
			"RFCOMM stream",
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
			     "RFCOMM buffer range");
	} else if (length > 0) {
		SNI_BEGIN_RAW_POINTERS;
		unsigned char *buffer =
			(unsigned char *)JavaByteArray(data) + offset;

		if (output) {
			size_t written = 0;

			result = rfcomm_send_once(endpoint->fd, buffer,
						  (size_t)length, &written);
			count = (int)written;
		} else {
			size_t received = 0;

			result = rfcomm_recv_once(endpoint->fd, buffer,
						  (size_t)length, &received);
			count = (int)received;
		}
		if (result == RFCOMM_ERR_AGAIN) {
			int events = terminal_events(endpoint->fd);

			if (events) {
				if (output) {
					result = events & POLLERR ?
							 RFCOMM_ERR_IO :
							 RFCOMM_ERR_CLOSED;
				} else if (events & POLLERR) {
					result = RFCOMM_ERR_IO;
				} else {
					size_t received = 0;

					result = rfcomm_recv_once(
						endpoint->fd, buffer,
						(size_t)length, &received);
					count = (int)received;
					if (result == RFCOMM_ERR_AGAIN) {
						result = RFCOMM_OK;
						count = 0;
					}
					terminal = result == RFCOMM_OK &&
						   count == 0;
				}
			}
		}
		SNI_END_RAW_POINTERS;
	}
	KNI_EndHandles();
	if (result == RFCOMM_ERR_AGAIN) {
		fplinux_pm_endpoint_wait(
			id, output ? NETWORK_WRITE_SIGNAL : NETWORK_READ_SIGNAL,
			output ? POLLOUT : POLLIN);
		KNI_ReturnInt(0);
	}
	if (result != RFCOMM_OK) {
		fplinux_pm_endpoint_error(output ? "RFCOMM write" :
						   "RFCOMM read",
					  status_errno(result));
		KNI_ReturnInt(0);
	}
	KNI_ReturnInt(
		!output && length > 0 && (terminal || count == 0) ? -1 : count);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_available(void)
{
	struct fplinux_pm_endpoint *endpoint =
		fplinux_pm_endpoint_get(KNI_GetParameterAsInt(1));
	int count = 0;

	if (!endpoint || endpoint->input_closed)
		fplinux_pm_endpoint_error(
			"RFCOMM available",
			fplinux_pm_endpoint_interrupted() ? ECANCELED : EBADF);
	else if (ioctl(endpoint->fd, FIONREAD, &count) < 0)
		fplinux_pm_endpoint_error("RFCOMM available", errno);
	KNI_ReturnInt(count);
}

KNIEXPORT KNI_RETURNTYPE_VOID
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_closeStream(void)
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
Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_close(void)
{
	fplinux_pm_network_close_endpoint(KNI_GetParameterAsInt(1));
	KNI_ReturnVoid();
}
