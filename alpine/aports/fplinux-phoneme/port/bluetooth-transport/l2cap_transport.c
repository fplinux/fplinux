/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "l2cap_transport.h"
#include "l2cap_uapi.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#define L2CAP_BACKLOG 4
#define L2CAP_CONNECT_TIMEOUT 60000

#ifdef L2CAP_TRANSPORT_TEST
static int test_force_eof_once;
static int test_last_attempts;

void l2cap_test_force_eof_once(void)
{
	test_force_eof_once = 1;
}

int l2cap_test_last_attempts(void)
{
	return test_last_attempts;
}
#endif

static int64_t monotonic_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return 0;
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int poll_timeout(int64_t deadline, int timeout_ms)
{
	int64_t remaining;

	if (timeout_ms < 0)
		return -1;
	if (!deadline)
		return 0;
	remaining = deadline - monotonic_ms();
	if (remaining <= 0)
		return 0;
	if (remaining > INT32_MAX)
		return INT32_MAX;
	return (int)remaining;
}

static int wait_fd_events(int fd, int cancel_fd, short events, int timeout_ms,
			  short *revents)
{
	int64_t deadline = 0;
	struct pollfd descriptors[2];
	int count;
	int result;

	if (revents)
		*revents = 0;
	if (timeout_ms > 0)
		deadline = monotonic_ms() + timeout_ms;
	for (;;) {
		descriptors[0].fd = fd;
		descriptors[0].events = events;
		descriptors[0].revents = 0;
		count = 1;
		if (cancel_fd >= 0) {
			descriptors[1].fd = cancel_fd;
			descriptors[1].events = POLLIN;
			descriptors[1].revents = 0;
			count = 2;
		}
		result = poll(descriptors, (nfds_t)count,
			      poll_timeout(deadline, timeout_ms));
		if (result < 0) {
			if (errno == EINTR)
				continue;
			return L2CAP_ERR_IO;
		}
		if (result == 0)
			return L2CAP_ERR_TIMEOUT;
		if (cancel_fd >= 0 &&
		    (descriptors[1].revents & (POLLIN | POLLHUP)))
			return L2CAP_ERR_CANCELLED;
		if (descriptors[0].revents &
		    (events | POLLERR | POLLHUP | POLLNVAL)) {
			if (revents)
				*revents = descriptors[0].revents;
			return L2CAP_OK;
		}
	}
}

static int status_error(int error)
{
	switch (error) {
	case EACCES:
	case EPERM:
		return L2CAP_ERR_SECURITY;
	case ECONNREFUSED:
	case EHOSTUNREACH:
	case ENETUNREACH:
	case ENOTCONN:
		return L2CAP_ERR_PEER;
	case ETIMEDOUT:
		return L2CAP_ERR_TIMEOUT;
	case ECANCELED:
		return L2CAP_ERR_CANCELLED;
	case EBADF:
	case ECONNRESET:
	case EPIPE:
		return L2CAP_ERR_CLOSED;
	case EADDRINUSE:
		/* A local PSM or address conflict is a local resource
		 * failure.  It is not a peer response that the requested
		 * PSM is unknown. */
		return L2CAP_ERR_NO_RESOURCES;
	case EINVAL:
		return L2CAP_ERR_INVALID;
	case EAFNOSUPPORT:
	case EOPNOTSUPP:
	case ENOPROTOOPT:
		return L2CAP_ERR_UNSUPPORTED;
	default:
		return L2CAP_ERR_IO;
	}
}

/*
 * ECONNREFUSED is one kernel errno for L2CAP_CR_BAD_PSM, SEC_BLOCK, NO_MEM
 * and other response codes.  Only a matching connection response recorded by
 * the kernel may change the reason; no local error or guessed status does.
 * Kernels without BT_L2CAP_CONNECT_RESULT fail the read-only query and keep
 * the existing peer-failure mapping.
 */
static int connect_status_error(int fd, int error)
{
	uint16_t result = 0;
	socklen_t length = sizeof(result);

	if (error == ECONNREFUSED &&
	    getsockopt(fd, SOL_BLUETOOTH, BT_L2CAP_CONNECT_RESULT, &result,
		       &length) == 0 &&
	    length == sizeof(result)) {
		switch (result) {
		case L2CAP_CR_BAD_PSM:
			return L2CAP_ERR_PSM;
		case L2CAP_CR_SEC_BLOCK:
			return L2CAP_ERR_SECURITY;
		case L2CAP_CR_NO_MEM:
			return L2CAP_ERR_NO_RESOURCES;
		default:
			break;
		}
	}
	return status_error(error);
}

static void diag_set(struct l2cap_diag *diag, const char *phase, int error)
{
	if (!diag)
		return;
	diag->phase = phase;
	diag->system_error = error;
}

static uint16_t l2cap_le16(uint16_t value)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	return value;
#else
	return __builtin_bswap16(value);
#endif
}

static int hex_value(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

int l2cap_address_parse(const char *text, uint8_t address[6])
{
	char digits[12];
	size_t used = 0;

	if (!text || !address)
		return L2CAP_ERR_INVALID;
	for (const char *at = text; *at; ++at) {
		if (*at == ':' || *at == '-' || *at == ' ' || *at == '\t')
			continue;
		if (hex_value(*at) < 0 || used == sizeof(digits))
			return L2CAP_ERR_INVALID;
		digits[used++] = *at;
	}
	if (used != sizeof(digits))
		return L2CAP_ERR_INVALID;
	for (size_t i = 0; i < 6; ++i) {
		int high = hex_value(digits[i * 2]);
		int low = hex_value(digits[i * 2 + 1]);

		if (high < 0 || low < 0)
			return L2CAP_ERR_INVALID;
		address[5 - i] = (uint8_t)((high << 4) | low);
	}
	return L2CAP_OK;
}

int l2cap_address_text(const uint8_t address[6], char text[L2CAP_ADDRESS_TEXT])
{
	static const char hex[] = "0123456789ABCDEF";

	if (!address || !text)
		return L2CAP_ERR_INVALID;
	for (size_t i = 0; i < 6; ++i) {
		uint8_t value = address[5 - i];

		text[i * 2] = hex[value >> 4];
		text[i * 2 + 1] = hex[value & 0x0f];
	}
	text[12] = '\0';
	return L2CAP_OK;
}

int l2cap_address_equal(const uint8_t left[6], const uint8_t right[6])
{
	if (!left || !right)
		return 0;
	return memcmp(left, right, 6) == 0;
}

int l2cap_psm_valid(uint16_t psm, bool listen)
{
	if (psm == 0)
		return listen;
	return psm >= L2CAP_PSM_MIN && (psm & 0x0101) == 0x0001;
}

int l2cap_mode_valid(uint8_t mode)
{
	return mode == L2CAP_MODE_BASIC_ONLY || mode == L2CAP_MODE_ERTM_ONLY;
}

int l2cap_negotiated_mode_valid(uint8_t mode)
{
	return mode == L2CAP_MODE_BASIC_ONLY || mode == L2CAP_MODE_ERTM_ONLY;
}

int l2cap_mtu_valid(uint16_t mtu, bool receive, bool explicit_mtu)
{
	if (!explicit_mtu)
		return 1;
	if (receive)
		return mtu >= L2CAP_MIN_MTU;
	return 1;
}

int l2cap_security_check_request(uint32_t requested, bool authorize,
				 bool master)
{
	/* BCC authorization is a Java/server accept gate, not a socket
	 * option. The listener still requests the authentication bit. */
	(void)authorize;
	if (master)
		return L2CAP_ERR_UNSUPPORTED;
	if (requested & ~(L2CAP_SEC_AUTH | L2CAP_SEC_ENCRYPT))
		return L2CAP_ERR_INVALID;
	if ((requested & L2CAP_SEC_ENCRYPT) && !(requested & L2CAP_SEC_AUTH))
		return L2CAP_ERR_INVALID;
	return L2CAP_OK;
}

int l2cap_security_apply(int fd, uint32_t requested, uint32_t *observed)
{
	uint32_t bits = 0;
	uint32_t value = 0;
	socklen_t length = sizeof(value);
	int result;

	if (fd < 0 || !observed)
		return L2CAP_ERR_INVALID;
	result = l2cap_security_check_request(requested, false, false);
	if (result != L2CAP_OK)
		return result;
	if (requested & L2CAP_SEC_AUTH)
		bits |= L2CAP_LM_AUTH;
	if (requested & L2CAP_SEC_ENCRYPT)
		bits |= L2CAP_LM_ENCRYPT;
	if (bits &&
	    setsockopt(fd, SOL_L2CAP, L2CAP_LM, &bits, sizeof(bits)) < 0)
		return L2CAP_ERR_SECURITY;
	if (requested) {
		struct bt_security security = {
			.level = BT_SECURITY_MEDIUM,
			.key_size = 0,
		};

		if (setsockopt(fd, SOL_BLUETOOTH, BT_SECURITY, &security,
			       sizeof(security)) < 0)
			return L2CAP_ERR_SECURITY;
	}
	if (getsockopt(fd, SOL_L2CAP, L2CAP_LM, &value, &length) < 0)
		return L2CAP_ERR_SECURITY;
	*observed = value &
		    (L2CAP_LM_MASTER | L2CAP_LM_AUTH | L2CAP_LM_ENCRYPT |
		     L2CAP_LM_TRUSTED | L2CAP_LM_RELIABLE | L2CAP_LM_SECURE |
		     L2CAP_LM_FIPS);
	if ((requested & L2CAP_SEC_AUTH) && !(*observed & L2CAP_LM_AUTH))
		return L2CAP_ERR_SECURITY;
	if ((requested & L2CAP_SEC_ENCRYPT) && !(*observed & L2CAP_LM_ENCRYPT))
		return L2CAP_ERR_SECURITY;
	return L2CAP_OK;
}

static int apply_options(int fd, const struct l2cap_request *request)
{
	struct l2cap_options options;
	socklen_t length = sizeof(options);

	if (getsockopt(fd, SOL_L2CAP, L2CAP_OPTIONS, &options, &length) < 0)
		return L2CAP_ERR_IO;
	options.mode = request->mode;
	if (request->receive_mtu)
		options.imtu = request->receive_mtu;
	if (setsockopt(fd, SOL_L2CAP, L2CAP_OPTIONS, &options,
		       sizeof(options)) < 0)
		return L2CAP_ERR_MODE;
	return L2CAP_OK;
}

static int read_options(int fd, struct l2cap_endpoint *endpoint)
{
	struct l2cap_options options;
	struct l2cap_conninfo info;
	socklen_t info_length = sizeof(info);
	socklen_t length = sizeof(options);
	uint32_t observed = 0;
	socklen_t observed_length = sizeof(observed);

	if (getsockopt(fd, SOL_L2CAP, L2CAP_OPTIONS, &options, &length) < 0)
		return L2CAP_ERR_IO;
	endpoint->rx_mtu = options.imtu;
	endpoint->tx_mtu = options.omtu;
	endpoint->mode = options.mode;
	endpoint->fcs = options.fcs;
	endpoint->max_tx = options.max_tx;
	endpoint->txwin_size = options.txwin_size;
	if (getsockopt(fd, SOL_L2CAP, L2CAP_CONNINFO, &info, &info_length) == 0)
		endpoint->hci_handle = info.hci_handle;
	if (getsockopt(fd, SOL_L2CAP, L2CAP_LM, &observed, &observed_length) ==
	    0)
		endpoint->security_observed = observed;
	return L2CAP_OK;
}

static int endpoint_names(int fd, bool peer_required,
			  struct l2cap_endpoint *endpoint)
{
	struct sockaddr_l2 local;
	struct sockaddr_l2 peer;
	socklen_t length = sizeof(local);

	if (getsockname(fd, (struct sockaddr *)&local, &length) < 0)
		return L2CAP_ERR_IO;
	memcpy(endpoint->local_address, local.l2_bdaddr.b, 6);
	endpoint->local_psm = l2cap_le16(local.l2_psm);
	endpoint->local_cid = l2cap_le16(local.l2_cid);
	if (peer_required) {
		length = sizeof(peer);
		if (getpeername(fd, (struct sockaddr *)&peer, &length) < 0)
			return L2CAP_ERR_PEER;
		memcpy(endpoint->peer_address, peer.l2_bdaddr.b, 6);
		endpoint->peer_psm = l2cap_le16(peer.l2_psm);
		endpoint->peer_cid = l2cap_le16(peer.l2_cid);
	}
	return read_options(fd, endpoint);
}

static int create_socket(void)
{
	return socket(AF_BLUETOOTH,
		      SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC,
		      BTPROTO_L2CAP);
}

static int connect_wait(int fd, int cancel_fd, int timeout_ms,
			struct l2cap_diag *diag)
{
	int error = 0;
	socklen_t length = sizeof(error);
	short revents = 0;
	int result =
		wait_fd_events(fd, cancel_fd, POLLOUT, timeout_ms, &revents);

	if (result == L2CAP_ERR_TIMEOUT) {
		diag_set(diag, "connect-poll", 0);
		return L2CAP_ERR_PENDING;
	}
	if (result != L2CAP_OK) {
		diag_set(diag, "connect-poll", errno);
		return result;
	}
	if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0) {
		diag_set(diag, "so-error-read", errno);
		return L2CAP_ERR_IO;
	}
	if (error) {
		diag_set(diag, "so-error", error);
		return connect_status_error(fd, error);
	}
	if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
		diag_set(diag, "connect-hup", 0);
		return L2CAP_ERR_CLOSED;
	}
	diag_set(diag, "connected", 0);
	return L2CAP_OK;
}

static int finish_endpoint(struct l2cap_endpoint *endpoint,
			   uint8_t requested_mode, uint16_t requested_rx,
			   bool tx_set, uint16_t requested_tx,
			   uint32_t requested_security)
{
	uint16_t rx_limit = requested_rx ? requested_rx : L2CAP_DEFAULT_MTU;

	if (!l2cap_negotiated_mode_valid(endpoint->mode))
		return L2CAP_ERR_MODE;
	if (endpoint->rx_mtu < L2CAP_MIN_MTU || endpoint->rx_mtu > rx_limit)
		return L2CAP_ERR_MTU;
	/* The kernel omtu is the live peer receive limit, not our requested
	 * TransmitMTU.  An explicit Java cap must fit it; an absent cap uses
	 * that live value.  Zero is valid and is retained. */
	if (tx_set && requested_tx > endpoint->tx_mtu)
		return L2CAP_ERR_MTU;
	/* Keep the requested mode separately.  Ordinary Linux btl2cap may
	 * negotiate BASIC for an ERTM request; that is a live peer outcome,
	 * not a local validation failure.  Only BASIC and ERTM may be
	 * returned; STREAMING/unknown fails here before the MIDlet sees it.
	 * Strict ERTM callers compare mode with requested_mode themselves. */
	endpoint->requested_mode = requested_mode;
	endpoint->security_requested = requested_security;
	endpoint->tx_cap_explicit = tx_set;
	endpoint->tx_cap = tx_set ? requested_tx : endpoint->tx_mtu;
	return L2CAP_OK;
}

int l2cap_listen(const struct l2cap_request *request,
		 struct l2cap_endpoint *out)
{
	struct sockaddr_l2 address;
	int fd;
	int result;

	if (!request || !out)
		return L2CAP_ERR_INVALID;
	memset(out, 0, sizeof(*out));
	out->fd = -1;
	diag_set(&out->diag, "validate", 0);
	if (!l2cap_psm_valid(request->psm, true) ||
	    !l2cap_mode_valid(request->mode) ||
	    !l2cap_mtu_valid(request->receive_mtu, true,
			     request->receive_mtu != 0) ||
	    !l2cap_mtu_valid(request->transmit_mtu, false,
			     request->transmit_mtu_set))
		return L2CAP_ERR_INVALID;
	result = l2cap_security_check_request(
		request->security, request->authorize, request->master);
	if (result != L2CAP_OK)
		return result;
	memset(&address, 0, sizeof(address));
	address.l2_family = AF_BLUETOOTH;
	address.l2_psm = l2cap_le16(request->psm);
	address.l2_bdaddr_type = BDADDR_BREDR;
	if (request->local_address && request->local_address[0]) {
		result = l2cap_address_parse(request->local_address,
					     address.l2_bdaddr.b);
		if (result != L2CAP_OK)
			return result;
	}
	fd = create_socket();
	if (fd < 0) {
		diag_set(&out->diag, "open", errno);
		return status_error(errno);
	}
	result = l2cap_security_apply(fd, request->security,
				      &out->security_observed);
	if (result != L2CAP_OK) {
		diag_set(&out->diag, "security", errno);
		goto fail;
	}
	result = apply_options(fd, request);
	if (result != L2CAP_OK) {
		diag_set(&out->diag, "options", errno);
		goto fail;
	}
	if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
		result = status_error(errno);
		diag_set(&out->diag, "bind", errno);
		goto fail;
	}
	if (listen(fd, L2CAP_BACKLOG) < 0) {
		result = status_error(errno);
		diag_set(&out->diag, "listen", errno);
		goto fail;
	}
	out->fd = -1;
	result = endpoint_names(fd, false, out);
	if (result != L2CAP_OK) {
		diag_set(&out->diag, "names", errno);
		goto fail;
	}
	if (!out->local_psm) {
		/* The kernel failed to allocate a local PSM.  No peer
		 * response said the requested PSM is unknown. */
		diag_set(&out->diag, "psm", 0);
		result = L2CAP_ERR_NO_RESOURCES;
		goto fail;
	}
	result = finish_endpoint(out, request->mode, request->receive_mtu,
				 false, 0, request->security);
	if (result != L2CAP_OK) {
		diag_set(&out->diag, "negotiated", 0);
		goto fail;
	}
	out->tx_cap_explicit = request->transmit_mtu_set;
	out->tx_cap = request->transmit_mtu_set ? request->transmit_mtu : 0;
	out->fd = fd;
	diag_set(&out->diag, "listening", 0);
	return L2CAP_OK;

fail:
	if (fd >= 0)
		close(fd);
	out->fd = -1;
	return result;
}

int l2cap_connect_begin(const struct l2cap_request *request,
			struct l2cap_connect_state *state)
{
	struct sockaddr_l2 address;
	int result;

	if (!request || !state)
		return L2CAP_ERR_INVALID;
	memset(state, 0, sizeof(*state));
	state->fd = -1;
	diag_set(&state->diag, "validate", 0);
	if (!request->peer_address || !request->peer_address[0] ||
	    !l2cap_psm_valid(request->psm, false) ||
	    !l2cap_mode_valid(request->mode) ||
	    !l2cap_mtu_valid(request->receive_mtu, true,
			     request->receive_mtu != 0) ||
	    !l2cap_mtu_valid(request->transmit_mtu, false,
			     request->transmit_mtu_set))
		return L2CAP_ERR_INVALID;
	result = l2cap_security_check_request(
		request->security, request->authorize, request->master);
	if (result != L2CAP_OK)
		return result;
	memset(&address, 0, sizeof(address));
	address.l2_family = AF_BLUETOOTH;
	address.l2_psm = l2cap_le16(request->psm);
	address.l2_bdaddr_type = BDADDR_BREDR;
	result =
		l2cap_address_parse(request->peer_address, address.l2_bdaddr.b);
	if (result != L2CAP_OK)
		return result;
	state->fd = create_socket();
	if (state->fd < 0) {
		diag_set(&state->diag, "open", errno);
		return status_error(errno);
	}
	result = l2cap_security_apply(state->fd, request->security,
				      &state->security_observed);
	if (result != L2CAP_OK) {
		diag_set(&state->diag, "security", errno);
		goto fail;
	}
	result = apply_options(state->fd, request);
	if (result != L2CAP_OK) {
		diag_set(&state->diag, "options", errno);
		goto fail;
	}
	memcpy(state->peer_address, address.l2_bdaddr.b, 6);
	state->psm = request->psm;
	state->mode = request->mode;
	state->receive_mtu = request->receive_mtu;
	state->transmit_mtu_set = request->transmit_mtu_set;
	state->transmit_mtu = request->transmit_mtu;
	state->security = request->security;
	state->cancel_fd = request->cancel_fd;
	if (connect(state->fd, (struct sockaddr *)&address, sizeof(address)) <
		    0 &&
	    errno != EINPROGRESS && errno != EAGAIN) {
		int saved = errno;

		result = connect_status_error(state->fd, saved);
		diag_set(&state->diag, "connect", saved);
		goto fail;
	}
	diag_set(&state->diag, "connecting", 0);
	return L2CAP_OK;

fail:
	close(state->fd);
	state->fd = -1;
	return result;
}

int l2cap_connect_finish(struct l2cap_connect_state *state, int timeout_ms,
			 struct l2cap_endpoint *out)
{
	int fd;
	int result;

	if (!state || state->fd < 0 || !out)
		return L2CAP_ERR_INVALID;
	memset(out, 0, sizeof(*out));
	out->fd = -1;
	result = connect_wait(state->fd, state->cancel_fd, timeout_ms,
			      &state->diag);
	if (result != L2CAP_OK) {
		out->diag = state->diag;
		return result;
	}
	fd = state->fd;
	out->security_requested = state->security;
	result = endpoint_names(fd, true, out);
	if (result != L2CAP_OK) {
		diag_set(&out->diag, "names", errno);
		return result;
	}
	if (out->peer_psm && out->peer_psm != state->psm) {
		diag_set(&out->diag, "peer-psm", 0);
		return L2CAP_ERR_PEER;
	}
	if (!l2cap_address_equal(out->peer_address, state->peer_address)) {
		diag_set(&out->diag, "peer-address", 0);
		return L2CAP_ERR_PEER;
	}
	result = finish_endpoint(out, state->mode, state->receive_mtu,
				 state->transmit_mtu_set, state->transmit_mtu,
				 state->security);
	if (result != L2CAP_OK) {
		diag_set(&out->diag, "negotiated", 0);
		return result;
	}
	out->fd = fd;
	state->fd = -1;
	diag_set(&out->diag, "connected", 0);
	return L2CAP_OK;
}

void l2cap_connect_abort(struct l2cap_connect_state *state)
{
	if (state && state->fd >= 0) {
		close(state->fd);
		state->fd = -1;
	}
}

int l2cap_connect(const struct l2cap_request *request,
		  struct l2cap_endpoint *out)
{
	struct l2cap_connect_state state;
	int result;

	if (!request || !out)
		return L2CAP_ERR_INVALID;
	memset(out, 0, sizeof(*out));
	out->fd = -1;
	result = l2cap_connect_begin(request, &state);
	if (result != L2CAP_OK) {
		out->diag = state.diag;
		return result;
	}
	result = l2cap_connect_finish(&state, request->timeout_ms, out);
	if (result == L2CAP_ERR_PENDING) {
		out->diag = state.diag;
		l2cap_connect_abort(&state);
		return L2CAP_ERR_TIMEOUT;
	}
	if (result != L2CAP_OK)
		l2cap_connect_abort(&state);
	return result;
}

int l2cap_accept(const struct l2cap_endpoint *listener,
		 const char *expected_peer, int timeout_ms, int cancel_fd,
		 struct l2cap_endpoint *out)
{
	uint8_t expected[6];
	bool expect = false;
	int accepted;
	int result;

	if (!listener || listener->fd < 0 || !out)
		return L2CAP_ERR_INVALID;
	memset(out, 0, sizeof(*out));
	out->fd = -1;
	diag_set(&out->diag, "validate", 0);
	if (expected_peer && expected_peer[0]) {
		result = l2cap_address_parse(expected_peer, expected);
		if (result != L2CAP_OK)
			return result;
		expect = true;
	}
	for (;;) {
		accepted = accept4(listener->fd, NULL, NULL,
				   SOCK_NONBLOCK | SOCK_CLOEXEC);
		if (accepted >= 0)
			break;
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK) {
			short revents = 0;

			result = wait_fd_events(listener->fd, cancel_fd, POLLIN,
						timeout_ms, &revents);
			if (result != L2CAP_OK) {
				diag_set(&out->diag, "accept-poll", errno);
				return result;
			}
			if (revents & (POLLERR | POLLNVAL)) {
				diag_set(&out->diag, "accept-error", 0);
				return L2CAP_ERR_IO;
			}
			if (revents & POLLHUP) {
				diag_set(&out->diag, "accept-hup", 0);
				return L2CAP_ERR_CLOSED;
			}
			continue;
		}
		diag_set(&out->diag, "accept", errno);
		return status_error(errno);
	}
	out->fd = -1;
	result = endpoint_names(accepted, true, out);
	if (result != L2CAP_OK) {
		diag_set(&out->diag, "names", errno);
		close(accepted);
		return result;
	}
	if (listener->local_psm && out->peer_psm &&
	    out->peer_psm != listener->local_psm) {
		diag_set(&out->diag, "peer-psm", 0);
		close(accepted);
		return L2CAP_ERR_PEER;
	}
	if (expect && !l2cap_address_equal(out->peer_address, expected)) {
		diag_set(&out->diag, "peer-address", 0);
		close(accepted);
		return L2CAP_ERR_PEER;
	}
	result = finish_endpoint(out, listener->requested_mode,
				 listener->rx_mtu, listener->tx_cap_explicit,
				 listener->tx_cap,
				 listener->security_requested);
	if (result != L2CAP_OK) {
		diag_set(&out->diag, "negotiated", 0);
		close(accepted);
		return result;
	}
	out->fd = accepted;
	diag_set(&out->diag, "accepted", 0);
	return L2CAP_OK;
}

int l2cap_send_once(int fd, const void *buffer, size_t length, uint16_t cap,
		    size_t *sent_out)
{
	size_t send_length;
	ssize_t sent;

	if (fd < 0 || !sent_out || (length && !buffer))
		return L2CAP_ERR_INVALID;
	send_length = length < cap ? length : cap;
	do {
		sent = send(fd, buffer, send_length, MSG_NOSIGNAL);
	} while (sent < 0 && errno == EINTR);
	if (sent < 0) {
		if (errno == EAGAIN || errno == EWOULDBLOCK)
			return L2CAP_ERR_AGAIN;
		return status_error(errno);
	}
	if ((size_t)sent != send_length)
		return L2CAP_ERR_IO;
	*sent_out = (size_t)sent;
	return L2CAP_OK;
}

static int again_or_terminal(int fd)
{
	struct pollfd descriptor = { .fd = fd,
				     .events = POLLIN | POLLHUP | POLLERR };
	int result;

	do {
		result = poll(&descriptor, 1, 0);
	} while (result < 0 && errno == EINTR);
	if (result > 0 &&
	    (descriptor.revents & (POLLHUP | POLLERR | POLLNVAL)) &&
	    !(descriptor.revents & POLLIN))
		return L2CAP_ERR_CLOSED;
	return L2CAP_ERR_AGAIN;
}

static ssize_t recv_sdu(int fd, void *buffer, size_t length, int flags,
			int *msg_flags, int *error)
{
	struct iovec vector;
	struct msghdr message;
	uint8_t unused = 0;
	ssize_t received;

	memset(&message, 0, sizeof(message));
	vector.iov_base = length ? buffer : &unused;
	vector.iov_len = length;
	message.msg_iov = &vector;
	message.msg_iovlen = 1;
	errno = 0;
	do {
		received = recvmsg(fd, &message, flags);
	} while (received < 0 && errno == EINTR);
	*msg_flags = message.msg_flags;
	*error = errno;
	return received;
}

static int recv_attempt(int fd, void *buffer, size_t length,
			struct l2cap_recv_result *result)
{
	int msg_flags = 0;
	int error = 0;
	ssize_t received;

	memset(result, 0, sizeof(*result));
	received =
		recv_sdu(fd, buffer, length, MSG_DONTWAIT, &msg_flags, &error);
	if (received < 0) {
		if (error == EAGAIN || error == EWOULDBLOCK) {
			int terminal = again_or_terminal(fd);

			return terminal == L2CAP_ERR_CLOSED ? L2CAP_ERR_EOF :
							      L2CAP_ERR_AGAIN;
		}
		return status_error(error);
	}
	result->received = (size_t)received;
	result->eor = !!(msg_flags & MSG_EOR);
	result->truncated = !!(msg_flags & MSG_TRUNC);
	if (received == 0 && !result->eor)
		return L2CAP_ERR_EOF;
	return L2CAP_OK;
}

static int ready_attempt(int fd, int *ready, bool *eor)
{
	int msg_flags = 0;
	int error = 0;
	ssize_t received;

	*ready = 0;
	*eor = false;
	received = recv_sdu(fd, NULL, 0, MSG_PEEK | MSG_DONTWAIT, &msg_flags,
			    &error);
	if (received < 0) {
		if (error == EAGAIN || error == EWOULDBLOCK) {
			int terminal = again_or_terminal(fd);

			return terminal == L2CAP_ERR_CLOSED ? L2CAP_ERR_EOF :
							      L2CAP_OK;
		}
		return status_error(error);
	}
	if (received == 0 && !(msg_flags & MSG_EOR))
		return L2CAP_ERR_EOF;
	*ready = 1;
	*eor = !!(msg_flags & MSG_EOR);
	return L2CAP_OK;
}

int l2cap_recv_once(int fd, void *buffer, size_t length,
		    struct l2cap_recv_result *result)
{
	int first;

	if (fd < 0 || !result || (length && !buffer))
		return L2CAP_ERR_INVALID;
	memset(result, 0, sizeof(*result));
#ifdef L2CAP_TRANSPORT_TEST
	test_last_attempts = 0;
	++test_last_attempts;
	if (test_force_eof_once) {
		test_force_eof_once = 0;
		first = L2CAP_ERR_EOF;
	} else
#endif
	{
		first = recv_attempt(fd, buffer, length, result);
	}
	if (first != L2CAP_ERR_EOF)
		return first;
	/* A terminal-looking first result can be the post-teardown recvmsg
	 * whose sock_error() cleared sk_err before the queue lookup.  Recheck
	 * once without waiting so a queued SDU is observed; never loop. */
#ifdef L2CAP_TRANSPORT_TEST
	++test_last_attempts;
#endif
	first = recv_attempt(fd, buffer, length, result);
	/* The recheck may only upgrade terminal-looking EOF to a queued SDU.
	 * If it still has no packet, retain the original EOF result. */
	return first == L2CAP_ERR_AGAIN ? L2CAP_ERR_EOF : first;
}

int l2cap_ready(int fd, int *ready, bool *eor)
{
	int first;

	if (fd < 0 || !ready || !eor)
		return L2CAP_ERR_INVALID;
	*ready = 0;
	*eor = false;
#ifdef L2CAP_TRANSPORT_TEST
	test_last_attempts = 0;
	++test_last_attempts;
	if (test_force_eof_once) {
		test_force_eof_once = 0;
		first = L2CAP_ERR_EOF;
	} else
#endif
	{
		first = ready_attempt(fd, ready, eor);
	}
	if (first != L2CAP_ERR_EOF)
		return first;
	/* Same one-shot no-wait recheck for a queued empty or nonempty SDU.
	 * The second attempt preserves zero-iov MSG_EOR/MSG_TRUNC meaning. */
#ifdef L2CAP_TRANSPORT_TEST
	++test_last_attempts;
#endif
	first = ready_attempt(fd, ready, eor);
	/* A recheck with no queued record preserves the original EOF; it only
	 * upgrades the result when a real record is now visible. */
	if (first == L2CAP_OK && !*ready)
		return L2CAP_ERR_EOF;
	return first;
}

int l2cap_close(int fd)
{
	if (fd < 0)
		return L2CAP_ERR_INVALID;
	return close(fd) == 0 ? L2CAP_OK : status_error(errno);
}

const char *l2cap_error_name(int error)
{
	switch (error) {
	case L2CAP_OK:
		return "ok";
	case L2CAP_ERR_INVALID:
		return "invalid";
	case L2CAP_ERR_IO:
		return "io";
	case L2CAP_ERR_TIMEOUT:
		return "timeout";
	case L2CAP_ERR_CANCELLED:
		return "cancelled";
	case L2CAP_ERR_PEER:
		return "peer";
	case L2CAP_ERR_SECURITY:
		return "security";
	case L2CAP_ERR_UNSUPPORTED:
		return "unsupported";
	case L2CAP_ERR_CLOSED:
		return "closed";
	case L2CAP_ERR_PSM:
		return "psm";
	case L2CAP_ERR_AGAIN:
		return "again";
	case L2CAP_ERR_PENDING:
		return "pending";
	case L2CAP_ERR_MTU:
		return "mtu";
	case L2CAP_ERR_MODE:
		return "mode";
	case L2CAP_ERR_NOMEM:
		return "nomem";
	case L2CAP_ERR_EOF:
		return "eof";
	case L2CAP_ERR_NO_RESOURCES:
		return "no-resources";
	default:
		return "unknown";
	}
}

/*
 * Product-boundary guard: the library object must not carry the probe CLI or
 * a second main(). The accepted transport logic above is unchanged; only this
 * opt-in wrapper differs from the private source snapshot.
 */
#ifdef L2CAP_TRANSPORT_CLI
static int self_test(void)
{
	struct l2cap_request request;
	struct l2cap_endpoint endpoint;
	uint8_t address[6];
	char text[L2CAP_ADDRESS_TEXT];
	int result;

	memset(&request, 0, sizeof(request));
	request.psm = L2CAP_PSM_AUTO;
	request.mode = L2CAP_MODE_ERTM_ONLY;
	request.transmit_mtu_set = true;
	request.transmit_mtu = 512;
	request.timeout_ms = 0;
	request.cancel_fd = -1;
	if (l2cap_address_parse("001122334455", address) != L2CAP_OK ||
	    l2cap_address_text(address, text) != L2CAP_OK ||
	    strcmp(text, "001122334455") != 0 ||
	    !l2cap_psm_valid(0x1001, true) || l2cap_psm_valid(0x1002, true) ||
	    !l2cap_mode_valid(L2CAP_MODE_ERTM_ONLY) ||
	    !l2cap_mode_valid(L2CAP_MODE_BASIC_ONLY) || l2cap_mode_valid(1) ||
	    !l2cap_mtu_valid(48, true, true) ||
	    l2cap_mtu_valid(47, true, true) ||
	    !l2cap_mtu_valid(0, false, true)) {
		printf("L2CAP-SELF-TEST FAIL static\n");
		return 1;
	}
	result = l2cap_listen(&request, &endpoint);
	if (result != L2CAP_OK) {
		printf("L2CAP-SELF-TEST FAIL allocation=%s phase=%s errno=%d\n",
		       l2cap_error_name(result),
		       endpoint.diag.phase ? endpoint.diag.phase : "?",
		       endpoint.diag.system_error);
		return 1;
	}
	printf("L2CAP-SELF-TEST PASS allocation psm=0x%04x mode=%u rx=%u tx=%u "
	       "tx_cap=%u\n",
	       endpoint.local_psm, endpoint.mode, endpoint.rx_mtu,
	       endpoint.tx_mtu, endpoint.tx_cap);
	l2cap_close(endpoint.fd);
	return 0;
}

static void usage(const char *program)
{
	printf("usage: %s --self-test\n", program);
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--self-test"))
		return self_test();
	if (argc == 2 &&
	    (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) {
		usage(argv[0]);
		return 0;
	}
	usage(argv[0]);
	return 1;
}
#endif
