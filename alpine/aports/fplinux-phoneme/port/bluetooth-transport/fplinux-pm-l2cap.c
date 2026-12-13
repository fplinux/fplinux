/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
/*
 * KNI transport for com.sun.midp.io.j2me.btl2cap.
 *
 * The accepted private transport (l2cap_transport.c, exact-close fix) owns
 * the socket semantics. This file adapts it to the product network endpoint
 * table so one logical id, never a raw descriptor, crosses into Java. All
 * close operations go through the single deferred-close owner: a connected
 * ERTM descriptor can make close() wait for an ACK even when non-blocking.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/socket.h>

#include <commonKNIMacros.h>
#include <kni.h>
#include <midp_thread.h>
#include <sni.h>

#include "fplinux-pm-bluetooth.h"
#include "fplinux-pm-l2cap-close.h"
#include "fplinux-pm-l2cap.h"
#include "l2cap_transport.h"
#include "l2cap_uapi.h"
#include "port/bluetooth/fplinux-pm-acl.h"
#include "port/bluetooth/fplinux-pm-link.h"
#include "port/bluetooth/fplinux-pm-link-state.h"
#include "port/bluetooth/fplinux-pm-live-security.h"
#include "port/network/network-internal.h"

#define L2CAP_CONNECT_TIMEOUT_MS 10000

struct l2cap_state {
	struct l2cap_endpoint endpoint;
	struct l2cap_connect_state pending;
	int64_t deadline_ms;
	bool connecting;
	bool ready;
};

static int64_t now_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return 0;
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void release_state(void *pointer)
{
	free(pointer);
}

static struct l2cap_state *state_of(int id)
{
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);

	return endpoint ? endpoint->transport : NULL;
}

static int check_radio(void)
{
	switch (fplinux_pm_bluetooth_transport_state()) {
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_READY:
		return L2CAP_OK;
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_PENDING:
		return L2CAP_ERR_PENDING;
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_FAILED:
		return L2CAP_ERR_NOMEM;
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_OFF:
	case FPLINUX_PM_BLUETOOTH_TRANSPORT_UNAVAILABLE:
		return FPLINUX_PM_L2CAP_ERR_RADIO;
	}
	return FPLINUX_PM_L2CAP_ERR_RADIO;
}

/*
 * Verify the requested ACL security on the exact live connection. The legacy
 * L2CAP_LM getter reflects the request, not the current ACL, so it is not an
 * oracle for authentication or encryption.
 */
static int verify_acl(int fd, const struct l2cap_endpoint *endpoint,
		      uint32_t requested)
{
	struct l2cap_conninfo connection;
	const char *phase = NULL;
	uint16_t handle = 0;
	uint32_t bits = 0;
	socklen_t length = sizeof(connection);
	int result;

	if (!requested)
		return L2CAP_OK;
	if (fd < 0 || !endpoint)
		return L2CAP_ERR_SECURITY;
	if (getsockopt(fd, SOL_L2CAP, L2CAP_CONNINFO, &connection, &length) < 0)
		return L2CAP_ERR_SECURITY;
	result = fplinux_pm_acl_query(endpoint->local_address,
				      endpoint->peer_address, &handle, &bits,
				      &phase);
	if (result != FPLINUX_PM_ACL_PRESENT)
		return L2CAP_ERR_SECURITY;
	if (handle != connection.hci_handle)
		return L2CAP_ERR_SECURITY;
	if ((requested & L2CAP_SEC_AUTH) && !(bits & FPLINUX_PM_ACL_AUTH))
		return L2CAP_ERR_SECURITY;
	if ((requested & L2CAP_SEC_ENCRYPT) && !(bits & FPLINUX_PM_ACL_ENCRYPT))
		return L2CAP_ERR_SECURITY;
	return L2CAP_OK;
}

static int finish_connect(struct l2cap_state *state)
{
	int result;

	if (state->deadline_ms && now_ms() >= state->deadline_ms)
		return L2CAP_ERR_TIMEOUT;
	result = l2cap_connect_finish(&state->pending, 0, &state->endpoint);
	if (result == L2CAP_ERR_PENDING)
		return L2CAP_ERR_PENDING;
	if (result != L2CAP_OK)
		return result;
	if (state->deadline_ms && now_ms() >= state->deadline_ms)
		return L2CAP_ERR_TIMEOUT;
	state->connecting = false;
	state->ready = true;
	state->deadline_ms = 0;
	state->pending.fd = -1;
	return verify_acl(state->endpoint.fd, &state->endpoint,
			  state->pending.security);
}

static bool wait_for(int id, midpSignalType signal, short events)
{
	return fplinux_pm_endpoint_wait(id, signal, events);
}

static int read_acl(struct l2cap_state *state, uint16_t *current_out,
		    uint32_t *bits)
{
	struct l2cap_conninfo connection;
	socklen_t connection_length = sizeof(connection);
	const char *phase = NULL;
	uint16_t current = 0;
	uint16_t queried = 0;
	int result;

	if (current_out)
		*current_out = 0;
	if (!state || state->endpoint.fd < 0)
		return FPLINUX_PM_LINK_QUERY_UNAVAILABLE;
	if (getsockopt(state->endpoint.fd, SOL_L2CAP, L2CAP_CONNINFO,
		       &connection, &connection_length) < 0)
		return FPLINUX_PM_LINK_QUERY_UNAVAILABLE;
	current = connection.hci_handle;
	result = fplinux_pm_acl_query(state->endpoint.local_address,
				      state->endpoint.peer_address, &queried,
				      bits, &phase);
	if (result != FPLINUX_PM_LINK_QUERY_PRESENT)
		return result;
	if (queried != current)
		return FPLINUX_PM_LINK_QUERY_UNAVAILABLE;
	if (current_out)
		*current_out = current;
	return FPLINUX_PM_LINK_QUERY_PRESENT;
}

static int l2cap_live_read_acl(void *context, uint16_t *handle, uint32_t *bits)
{
	return read_acl(context, handle, bits);
}

static int l2cap_live_request(void *context)
{
	struct l2cap_state *state = context;

	if (!state || state->endpoint.fd < 0)
		return -ENOTCONN;
	/* The private kernel option accepts no value and only asks for
	 * MEDIUM on this already-connected fd. Success is decided solely by
	 * the exact ACL, never by this return value. */
	if (setsockopt(state->endpoint.fd, SOL_BLUETOOTH, BT_SECURITY_UPGRADE,
		       NULL, 0) < 0)
		return -errno;
	return 0;
}

static int l2cap_live_identity(void *context, char local[13], char peer[13])
{
	struct l2cap_state *state = context;

	if (!state || !state->ready || state->endpoint.fd < 0 ||
	    l2cap_address_text(state->endpoint.local_address, local) !=
		    L2CAP_OK ||
	    l2cap_address_text(state->endpoint.peer_address, peer) !=
		    L2CAP_OK ||
	    !strcmp(local, "000000000000") || !strcmp(peer, "000000000000"))
		return -1;
	return 0;
}

const struct fplinux_pm_live_ops fplinux_pm_l2cap_live_ops = {
	.read_acl = l2cap_live_read_acl,
	.request = l2cap_live_request,
	.identity = l2cap_live_identity,
};

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_linkState0(void)
{
	struct l2cap_state *state = state_of(KNI_GetParameterAsInt(1));
	uint32_t bits = 0;
	int result;

	if (!state || !state->ready || state->endpoint.fd < 0)
		return FPLINUX_PM_LINK_STATE_UNAVAILABLE;
	result = read_acl(state, NULL, &bits);
	if (result == FPLINUX_PM_LINK_QUERY_ABSENT)
		return FPLINUX_PM_LINK_STATE_ABSENT;
	if (result != FPLINUX_PM_LINK_QUERY_PRESENT)
		return FPLINUX_PM_LINK_STATE_UNAVAILABLE;
	return FPLINUX_PM_LINK_STATE_PRESENT | (int)bits;
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect(void)
{
	MidpReentryData *info = SNI_GetReentryData(NULL);
	struct fplinux_pm_endpoint *endpoint;
	struct l2cap_state *state;
	struct l2cap_request request;
	char peer[32];
	bool valid;
	int result;
	int id;

	if (info && (info->waitingFor == NETWORK_WRITE_SIGNAL ||
		     info->waitingFor == NETWORK_READ_SIGNAL)) {
		id = info->descriptor;
		state = state_of(id);
		if (!state || !state->connecting) {
			KNI_ThrowNew("java/io/InterruptedIOException",
				     "L2CAP connect cancelled");
			KNI_ReturnInt(0);
		}
		if (info->status == ETIMEDOUT) {
			fplinux_pm_network_close_endpoint(id);
			KNI_ReturnInt(L2CAP_ERR_TIMEOUT);
		}
		if (info->status == ECANCELED) {
			fplinux_pm_network_close_endpoint(id);
			KNI_ThrowNew("java/io/InterruptedIOException",
				     "L2CAP connect cancelled");
			KNI_ReturnInt(0);
		}
		if (info->status) {
			fplinux_pm_network_close_endpoint(id);
			KNI_ReturnInt(L2CAP_ERR_IO);
		}
		result = finish_connect(state);
		if (result == L2CAP_ERR_PENDING) {
			if (!wait_for(id, NETWORK_WRITE_SIGNAL, POLLOUT)) {
				fplinux_pm_network_close_endpoint(id);
				KNI_ReturnInt(0);
			}
			KNI_ReturnInt(0);
		}
		if (result != L2CAP_OK) {
			fplinux_pm_network_close_endpoint(id);
			KNI_ReturnInt(result);
		}
		endpoint = fplinux_pm_endpoint_get(id);
		if (endpoint) {
			fplinux_pm_live_security_attach(
				id, &fplinux_pm_l2cap_live_ops, state);
			endpoint->timeout_ms = 0;
		}
		KNI_ReturnInt(id);
	}

	KNI_StartHandles(1);
	KNI_DeclareHandle(text);
	KNI_GetParameterAsObject(1, text);
	valid = fplinux_pm_network_string(text, peer, sizeof(peer));
	KNI_EndHandles();
	if (!valid)
		KNI_ReturnInt(L2CAP_ERR_INVALID);
	result = check_radio();
	if (result == L2CAP_ERR_PENDING)
		KNI_ReturnInt(0);
	if (result != L2CAP_OK)
		KNI_ReturnInt(result);
	if (!fplinux_pm_l2cap_close_reserve())
		KNI_ReturnInt(L2CAP_ERR_NOMEM);

	state = calloc(1, sizeof(*state));
	if (!state) {
		fplinux_pm_l2cap_close_release();
		KNI_ReturnInt(L2CAP_ERR_NOMEM);
	}
	memset(&request, 0, sizeof(request));
	request.peer_address = peer;
	request.psm = (uint16_t)KNI_GetParameterAsInt(2);
	request.mode = L2CAP_MODE_ERTM_ONLY;
	request.security = (uint32_t)KNI_GetParameterAsInt(3);
	request.authorize = KNI_GetParameterAsBoolean(4);
	request.master = KNI_GetParameterAsBoolean(5);
	request.receive_mtu = (uint16_t)KNI_GetParameterAsInt(6);
	request.transmit_mtu_set = KNI_GetParameterAsBoolean(8);
	request.transmit_mtu = (uint16_t)KNI_GetParameterAsInt(7);
	request.timeout_ms = 0;
	request.cancel_fd = -1;
	result = l2cap_connect_begin(&request, &state->pending);
	if (result != L2CAP_OK) {
		fplinux_pm_l2cap_close_release();
		free(state);
		KNI_ReturnInt(result);
	}
	if (KNI_GetParameterAsBoolean(9))
		state->deadline_ms = now_ms() + L2CAP_CONNECT_TIMEOUT_MS;
	id = fplinux_pm_network_adopt_l2cap(state->pending.fd, state,
					    release_state);
	if (!id) {
		int saved = errno;
		int fd = state->pending.fd;

		/* The reservation is already held. A descriptor that had
		 * completed its connect must not be closed on the VM thread;
		 * defer it and consume that reservation. */
		state->pending.fd = -1;
		if (fd >= 0)
			fplinux_pm_l2cap_close_defer(fd);
		else
			fplinux_pm_l2cap_close_release();
		free(state);
		KNI_ReturnInt(saved == ENOMEM ? L2CAP_ERR_NOMEM : L2CAP_ERR_IO);
	}
	state->connecting = true;
	endpoint = fplinux_pm_endpoint_get(id);
	if (!endpoint) {
		fplinux_pm_network_close_endpoint(id);
		KNI_ReturnInt(L2CAP_ERR_IO);
	}
	endpoint->timeout_ms = (uint64_t)state->deadline_ms;
	result = finish_connect(state);
	if (result == L2CAP_ERR_PENDING) {
		if (!wait_for(id, NETWORK_WRITE_SIGNAL, POLLOUT)) {
			fplinux_pm_network_close_endpoint(id);
			KNI_ReturnInt(0);
		}
		KNI_ReturnInt(0);
	}
	if (result != L2CAP_OK) {
		fplinux_pm_network_close_endpoint(id);
		KNI_ReturnInt(result);
	}
	fplinux_pm_live_security_attach(id, &fplinux_pm_l2cap_live_ops, state);
	endpoint->timeout_ms = 0;
	KNI_ReturnInt(id);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_listen(void)
{
	struct l2cap_state *state;
	struct l2cap_request request;
	char local_address[L2CAP_ADDRESS_TEXT];
	int result;
	int id;

	result = check_radio();
	if (result == L2CAP_ERR_PENDING)
		KNI_ReturnInt(0);
	if (result != L2CAP_OK)
		KNI_ReturnInt(result);
	/* Bind the same adapter that owns the local SDP record. The kernel
	 * allocates a PSM per adapter; a wildcard bind can share BlueZ's. */
	if (!fplinux_pm_bluetooth_local_address(local_address))
		KNI_ReturnInt(FPLINUX_PM_L2CAP_ERR_RADIO);

	state = calloc(1, sizeof(*state));
	if (!state)
		KNI_ReturnInt(L2CAP_ERR_NOMEM);
	memset(&request, 0, sizeof(request));
	request.local_address = local_address;
	request.psm = (uint16_t)KNI_GetParameterAsInt(1);
	request.mode = L2CAP_MODE_ERTM_ONLY;
	request.security = (uint32_t)KNI_GetParameterAsInt(2);
	request.authorize = KNI_GetParameterAsBoolean(3);
	request.master = KNI_GetParameterAsBoolean(4);
	request.receive_mtu = (uint16_t)KNI_GetParameterAsInt(5);
	request.transmit_mtu_set = KNI_GetParameterAsBoolean(7);
	request.transmit_mtu = (uint16_t)KNI_GetParameterAsInt(6);
	request.timeout_ms = 0;
	request.cancel_fd = -1;
	result = l2cap_listen(&request, &state->endpoint);
	if (result != L2CAP_OK) {
		free(state);
		KNI_ReturnInt(result);
	}
	state->ready = true;
	id = fplinux_pm_network_adopt_l2cap_listener(state->endpoint.fd, state,
						     release_state);
	if (!id) {
		int saved = errno;

		l2cap_close(state->endpoint.fd);
		free(state);
		KNI_ReturnInt(saved == ENOMEM ? L2CAP_ERR_NOMEM : L2CAP_ERR_IO);
	}
	KNI_ReturnInt(id);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_psm(void)
{
	struct l2cap_state *state = state_of(KNI_GetParameterAsInt(1));

	if (!state || !state->ready || state->endpoint.local_psm < 0x1001) {
		KNI_ThrowNew("java/io/IOException", "L2CAP listener PSM");
		KNI_ReturnInt(0);
	}
	KNI_ReturnInt(state->endpoint.local_psm);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_receiveMtu(void)
{
	struct l2cap_state *state = state_of(KNI_GetParameterAsInt(1));

	if (!state || !state->ready) {
		KNI_ThrowNew("java/io/IOException", "L2CAP connection closed");
		KNI_ReturnInt(0);
	}
	KNI_ReturnInt(state->endpoint.rx_mtu);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_transmitMtu(void)
{
	struct l2cap_state *state = state_of(KNI_GetParameterAsInt(1));

	if (!state || !state->ready) {
		KNI_ThrowNew("java/io/IOException", "L2CAP connection closed");
		KNI_ReturnInt(0);
	}
	KNI_ReturnInt(state->endpoint.tx_cap);
}

KNIEXPORT KNI_RETURNTYPE_OBJECT
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_peer(void)
{
	struct l2cap_state *state = state_of(KNI_GetParameterAsInt(1));
	char text[L2CAP_ADDRESS_TEXT];
	bool valid;

	KNI_StartHandles(1);
	KNI_DeclareHandle(result);
	valid = state && state->ready &&
		l2cap_address_text(state->endpoint.peer_address, text) ==
			L2CAP_OK;
	if (valid)
		KNI_NewStringUTF(text, result);
	else
		KNI_ThrowNew("java/io/IOException",
			     "L2CAP peer address unavailable");
	KNI_EndHandlesAndReturnObject(result);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_accept(void)
{
	MidpReentryData *info = SNI_GetReentryData(NULL);
	int id = info ? info->descriptor : KNI_GetParameterAsInt(1);
	struct l2cap_state *listener = state_of(id);
	struct l2cap_endpoint accepted;
	struct l2cap_state *state;
	int result;
	int accepted_id;

	if (!listener || !listener->ready) {
		KNI_ThrowNew("java/io/InterruptedIOException",
			     "L2CAP accept cancelled");
		KNI_ReturnInt(0);
	}
	if (info && info->status == ECANCELED) {
		KNI_ThrowNew("java/io/InterruptedIOException",
			     "L2CAP accept cancelled");
		KNI_ReturnInt(0);
	}
	if (info && info->status) {
		KNI_ReturnInt(L2CAP_ERR_IO);
	}
	if (!fplinux_pm_l2cap_close_reserve())
		KNI_ReturnInt(L2CAP_ERR_NOMEM);
	result = l2cap_accept(&listener->endpoint, NULL, 0, -1, &accepted);
	if (result == L2CAP_ERR_TIMEOUT) {
		fplinux_pm_l2cap_close_release();
		if (!wait_for(id, NETWORK_READ_SIGNAL, POLLIN))
			KNI_ReturnInt(0);
		KNI_ReturnInt(0);
	}
	if (result == L2CAP_ERR_MTU || result == L2CAP_ERR_MODE ||
	    result == L2CAP_ERR_PEER) {
		/* The accepted fd was closed by the transport. Keep the
		 * listener and this acceptAndOpen() alive for the next peer;
		 * an unusable peer must not tear down the server. */
		fplinux_pm_l2cap_close_release();
		if (!wait_for(id, NETWORK_READ_SIGNAL, POLLIN))
			KNI_ReturnInt(0);
		KNI_ReturnInt(0);
	}
	if (result != L2CAP_OK) {
		fplinux_pm_l2cap_close_release();
		KNI_ReturnInt(result);
	}
	state = calloc(1, sizeof(*state));
	if (!state) {
		/* The accepted descriptor is connected; consume the held
		 * reservation in the deferred-close owner instead of closing
		 * it on the VM thread. */
		fplinux_pm_l2cap_close_defer(accepted.fd);
		KNI_ReturnInt(L2CAP_ERR_NOMEM);
	}
	state->endpoint = accepted;
	state->ready = true;
	accepted_id = fplinux_pm_network_adopt_l2cap_accepted(
		accepted.fd, state, release_state);
	if (!accepted_id) {
		int saved = errno;

		/* The reservation is already held and the descriptor is
		 * connected. Do not close it on the VM thread. */
		fplinux_pm_l2cap_close_defer(accepted.fd);
		free(state);
		KNI_ReturnInt(saved == ENOMEM ? L2CAP_ERR_NOMEM : L2CAP_ERR_IO);
	}
	result = verify_acl(accepted.fd, &state->endpoint,
			    state->endpoint.security_requested);
	if (result != L2CAP_OK) {
		fplinux_pm_network_close_endpoint(accepted_id);
		KNI_ReturnInt(result);
	}
	fplinux_pm_live_security_attach(accepted_id, &fplinux_pm_l2cap_live_ops,
					state);
	KNI_ReturnInt(accepted_id);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_send(void)
{
	int id = KNI_GetParameterAsInt(1);
	int offset = KNI_GetParameterAsInt(3);
	int length = KNI_GetParameterAsInt(4);
	struct l2cap_state *state = state_of(id);
	uint8_t empty = 0;
	int result;
	size_t sent = 0;
	bool valid;

	if (!state || !state->ready || state->endpoint.fd < 0) {
		if (fplinux_pm_endpoint_interrupted())
			KNI_ThrowNew("java/io/InterruptedIOException",
				     "L2CAP write cancelled");
		else
			KNI_ThrowNew("java/io/IOException",
				     "L2CAP connection closed");
		KNI_ReturnInt(0);
	}
	KNI_StartHandles(1);
	KNI_DeclareHandle(data);
	KNI_GetParameterAsObject(2, data);
	valid = offset >= 0 && length >= 0 &&
		length <= KNI_GetArrayLength(data) &&
		offset <= KNI_GetArrayLength(data) - length;
	if (!valid) {
		KNI_ThrowNew("java/lang/IndexOutOfBoundsException",
			     "L2CAP buffer range");
	} else if (length > 0) {
		SNI_BEGIN_RAW_POINTERS;
		unsigned char *buffer =
			(unsigned char *)JavaByteArray(data) + offset;

		result = l2cap_send_once(state->endpoint.fd, buffer,
					 (size_t)length, state->endpoint.tx_cap,
					 &sent);
		SNI_END_RAW_POINTERS;
	} else {
		result = l2cap_send_once(state->endpoint.fd, &empty, 0,
					 state->endpoint.tx_cap, &sent);
	}
	KNI_EndHandles();
	if (!valid) {
		KNI_ReturnInt(0);
	}
	if (result == L2CAP_ERR_AGAIN) {
		/* Non-blocking send: never wait for POLLOUT and never retry. */
		KNI_ThrowNew("java/io/IOException", "L2CAP send would block");
		KNI_ReturnInt(0);
	}
	if (result != L2CAP_OK) {
		KNI_ThrowNew("java/io/IOException", l2cap_error_name(result));
		KNI_ReturnInt(0);
	}
	KNI_ReturnInt((int)sent);
}

KNIEXPORT KNI_RETURNTYPE_INT
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_receive(void)
{
	int id = KNI_GetParameterAsInt(1);
	int offset = KNI_GetParameterAsInt(3);
	int length = KNI_GetParameterAsInt(4);
	struct l2cap_state *state = state_of(id);
	struct l2cap_recv_result received;
	int result;
	bool valid;

	if (!state || !state->ready || state->endpoint.fd < 0) {
		if (fplinux_pm_endpoint_interrupted())
			KNI_ThrowNew("java/io/InterruptedIOException",
				     "L2CAP read cancelled");
		else
			KNI_ThrowNew("java/io/IOException",
				     "L2CAP connection closed");
		KNI_ReturnInt(0);
	}
	KNI_StartHandles(1);
	KNI_DeclareHandle(data);
	KNI_GetParameterAsObject(2, data);
	valid = offset >= 0 && length >= 0 &&
		length <= KNI_GetArrayLength(data) &&
		offset <= KNI_GetArrayLength(data) - length;
	if (!valid) {
		KNI_ThrowNew("java/lang/IndexOutOfBoundsException",
			     "L2CAP buffer range");
	} else {
		SNI_BEGIN_RAW_POINTERS;
		unsigned char *buffer =
			(unsigned char *)JavaByteArray(data) + offset;

		result = l2cap_recv_once(state->endpoint.fd, buffer,
					 (size_t)length, &received);
		SNI_END_RAW_POINTERS;
	}
	KNI_EndHandles();
	if (!valid) {
		KNI_ReturnInt(0);
	}
	if (result == L2CAP_ERR_AGAIN) {
		if (!wait_for(id, NETWORK_READ_SIGNAL, POLLIN))
			KNI_ReturnInt(0);
		KNI_ReturnInt(0);
	}
	if (result == L2CAP_ERR_EOF) {
		KNI_ThrowNew("java/io/IOException", "L2CAP connection closed");
		KNI_ReturnInt(0);
	}
	if (result != L2CAP_OK) {
		KNI_ThrowNew("java/io/IOException", l2cap_error_name(result));
		KNI_ReturnInt(0);
	}
	KNI_ReturnInt((int)received.received);
}

KNIEXPORT KNI_RETURNTYPE_BOOLEAN
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_ready(void)
{
	struct l2cap_state *state = state_of(KNI_GetParameterAsInt(1));
	int ready = 0;
	bool eor = false;
	int result;

	if (!state || !state->ready || state->endpoint.fd < 0) {
		KNI_ThrowNew("java/io/IOException", "L2CAP connection closed");
		KNI_ReturnBoolean(KNI_FALSE);
	}
	result = l2cap_ready(state->endpoint.fd, &ready, &eor);
	if (result == L2CAP_ERR_EOF) {
		KNI_ThrowNew("java/io/IOException", "L2CAP connection closed");
		KNI_ReturnBoolean(KNI_FALSE);
	}
	if (result != L2CAP_OK) {
		KNI_ThrowNew("java/io/IOException", l2cap_error_name(result));
		KNI_ReturnBoolean(KNI_FALSE);
	}
	KNI_ReturnBoolean(ready ? KNI_TRUE : KNI_FALSE);
}

KNIEXPORT KNI_RETURNTYPE_VOID
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close(void)
{
	fplinux_pm_network_close_endpoint(KNI_GetParameterAsInt(1));
	KNI_ReturnVoid();
}
