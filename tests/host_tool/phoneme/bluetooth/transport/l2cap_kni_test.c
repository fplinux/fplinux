/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Host/ARM KNI-boundary harness for the exact fplinux-pm-l2cap.c source.
 *
 * KNI, the MIDP wait API, the product endpoint table and the transport are
 * faked.  This checks ownership, the fixed deferred-close reservation, KNI
 * buffer bounds, Java exception classes and user-visible status mapping.
 * The real transport SDU/MTU semantics are covered by the separate
 * transport and edge tests.
 */
#define _GNU_SOURCE

#include "test_kni.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "fplinux-pm-bluetooth.h"
#include "fplinux-pm-l2cap-close.h"
#include "fplinux-pm-l2cap.h"
#include "fplinux-pm-link-state.h"
#include "fplinux-pm-link.h"
#include "l2cap_uapi.h"
#include "l2cap_transport.h"
#include "port/network/network-internal.h"

#define TEST_PEER_TEXT "001122334455"

/* The host harness does not open a controller; exact-ACL queries are
 * unavailable, matching the no-radio boundary of this test. */
static uint16_t acl_handle = 7;
static uint32_t acl_bits;
static bool acl_present = true;
static int security_apply_calls;
static int security_apply_mode;
static int security_apply_ok = 1;
static int test_handle_override = -1;
static int test_getsockopt_error;
static uint8_t security_accepted = 1;
static socklen_t accepted_length = 1;
static int accepted_error;
static int accepted_reads;
static int accepted_bad_arguments;
static int getter_read_count;
static bool getter_change_handle;
static bool change_acl_on_acceptance;
static int set_sock_error;
static int stock_calls;
static int last_level;
static int last_optname;
static int last_option_fd;
static socklen_t last_optlen;
static bool last_optval_null;

int fplinux_pm_acl_query(const uint8_t local[6], const uint8_t peer[6],
			 uint16_t *handle, uint32_t *bits, const char **phase)
{
	(void)local;
	(void)peer;
	if (!acl_present) {
		if (handle)
			*handle = 0;
		if (bits)
			*bits = 0;
		if (phase)
			*phase = "no-link";
		return FPLINUX_PM_LINK_QUERY_ABSENT;
	}
	if (handle)
		*handle = test_handle_override >= 0 ?
				  (uint16_t)test_handle_override :
				  acl_handle;
	if (bits)
		*bits = acl_bits;
	if (phase)
		*phase = "ok";
	return FPLINUX_PM_LINK_QUERY_PRESENT;
}

bool fplinux_pm_endpoint_prepare_wait(void)
{
	return true;
}

int test_setsockopt(int fd, int level, int optname, const void *optval,
		    socklen_t optlen)
{
	last_option_fd = fd;
	last_level = level;
	last_optname = optname;
	last_optlen = optlen;
	last_optval_null = optval == NULL;
	if (level == 274 && optname == 0x4001) {
		++security_apply_calls;
		if (!security_apply_ok) {
			errno = set_sock_error ? set_sock_error : EOPNOTSUPP;
			return -1;
		}
		return 0;
	}
	if (level == SOL_BLUETOOTH && optname == BT_SECURITY)
		++stock_calls;
	return 0;
}

int test_getsockopt(int fd, int level, int optname, void *optval,
		    socklen_t *optlen)
{
	struct l2cap_conninfo *info = optval;

	(void)fd;
	(void)optlen;
	if (level == 274 && optname == 0x4002) {
		++accepted_reads;
		if (change_acl_on_acceptance)
			acl_bits = 0;
		if (!optval || !optlen || *optlen != 1)
			++accepted_bad_arguments;
		if (accepted_error) {
			errno = accepted_error;
			return -1;
		}
		*(uint8_t *)optval = security_accepted;
		*optlen = accepted_length;
		return 0;
	}
	if (level == SOL_L2CAP && optname == L2CAP_CONNINFO) {
		if (test_getsockopt_error) {
			errno = test_getsockopt_error;
			return -1;
		}
		if (getter_change_handle && ++getter_read_count == 2)
			acl_handle++;
		info->hci_handle = acl_handle;
		return 0;
	}
	return -1;
}

int Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect(void);
int Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_listen(void);
int Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_accept(void);
int Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_psm(void);
jobject Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_peer(void);
int Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_receiveMtu(void);
int Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_transmitMtu(void);
int Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_send(void);
int Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_receive(void);
int Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_ready(void);
void Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close(void);
int Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_linkState0(void);
int Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0(void);
int Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0(void);
int Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(void);

/* The pre-peer negative control does not define peer(); keep the harness
 * linkable so the other fixed behaviours can still be compared. */
jobject __attribute__((weak))
Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_peer(void)
{
	return (jobject)0;
}

struct test_reentry *test_reentry_data;
jint test_int_params[16];
jboolean test_bool_params[16];
jobject test_object_handles[16];
unsigned char *test_array_data;
int test_array_length;
char test_string_value[32];
char test_exception_class[128];
char test_exception_message[256];
int test_exception_count;

static int passed;
static int failed;

static char peer_text[32];
static struct fplinux_pm_endpoint endpoints[8];
static int next_endpoint_id = 1;
static int adopt_fail;
static int accept_result = L2CAP_OK;
static int connect_finish_result = L2CAP_OK;
static bool connect_pending;
static bool endpoint_interrupted;
static bool wait_result = true;
static int wait_calls;
static int wait_id;
static int wait_signal;
static short wait_events;
static int transport_close_calls;
static int transport_listen_calls;
static int transport_accept_calls;
static int transport_connect_calls;
static int transport_abort_calls;
static struct l2cap_request last_listen_request;
static char last_listen_local[32];
static bool last_listen_local_set;
static const char test_adapter_address[] = "021122334466";
static bool test_adapter_address_known = true;
static int peer_fd = -1;
static int accepted_fd = -1;
static int listener_fd = -1;
static int connected_fd = -1;
static bool simulate_protected_open;
static bool send_again;
static int send_again_calls;

static void ok(int condition, const char *what)
{
	if (condition) {
		++passed;
		return;
	}
	++failed;
	printf("FAIL: %s\n", what);
}

static void equal_int(long expected, long actual, const char *what)
{
	if (expected == actual) {
		++passed;
		return;
	}
	++failed;
	printf("FAIL: %s expected=%ld actual=%ld\n", what, expected, actual);
}

static int fd_open(int fd)
{
	return fd >= 0 && fcntl(fd, F_GETFD) >= 0;
}

static void reset_exception(void)
{
	test_exception_class[0] = '\0';
	test_exception_message[0] = '\0';
	test_exception_count = 0;
}

static void reset_state(void)
{
	memset(endpoints, 0, sizeof(endpoints));
	next_endpoint_id = 1;
	adopt_fail = 0;
	accept_result = L2CAP_OK;
	connect_finish_result = L2CAP_OK;
	connect_pending = false;
	endpoint_interrupted = false;
	wait_result = true;
	wait_calls = 0;
	wait_id = -1;
	wait_signal = -1;
	wait_events = 0;
	transport_close_calls = 0;
	transport_listen_calls = 0;
	transport_accept_calls = 0;
	transport_connect_calls = 0;
	transport_abort_calls = 0;
	memset(&last_listen_request, 0, sizeof(last_listen_request));
	last_listen_local[0] = '\0';
	last_listen_local_set = false;
	test_adapter_address_known = true;
	peer_fd = -1;
	accepted_fd = -1;
	listener_fd = -1;
	connected_fd = -1;
	simulate_protected_open = false;
	send_again = false;
	send_again_calls = 0;
	acl_handle = 7;
	acl_bits = 0;
	acl_present = true;
	security_apply_calls = 0;
	security_apply_mode = 0;
	security_apply_ok = 1;
	set_sock_error = 0;
	test_handle_override = -1;
	test_getsockopt_error = 0;
	test_reentry_data = NULL;
	test_array_data = NULL;
	test_array_length = 0;
	reset_exception();
}

jobject test_kni_new_string(const char *text)
{
	snprintf(test_string_value, sizeof(test_string_value), "%s",
		 text ? text : "");
	return (jobject)1;
}

void test_kni_throw(const char *class_name, const char *message)
{
	snprintf(test_exception_class, sizeof(test_exception_class), "%s",
		 class_name ? class_name : "");
	snprintf(test_exception_message, sizeof(test_exception_message), "%s",
		 message ? message : "");
	++test_exception_count;
}

struct test_reentry *SNI_GetReentryData(void *unused)
{
	(void)unused;
	return test_reentry_data;
}

enum fplinux_pm_bluetooth_transport_state
fplinux_pm_bluetooth_transport_state(void)
{
	return FPLINUX_PM_BLUETOOTH_TRANSPORT_READY;
}

bool fplinux_pm_bluetooth_local_address(char text[13])
{
	if (!test_adapter_address_known)
		return false;
	memcpy(text, test_adapter_address, sizeof(test_adapter_address));
	return true;
}

bool fplinux_pm_network_string(jobject string, char *out, size_t capacity)
{
	(void)string;
	if (strlen(peer_text) + 1 > capacity)
		return false;
	strcpy(out, peer_text);
	return true;
}

struct fplinux_pm_endpoint *fplinux_pm_endpoint_get(int id)
{
	for (size_t i = 0; i < sizeof(endpoints) / sizeof(endpoints[0]); ++i) {
		if (endpoints[i].id == id)
			return &endpoints[i];
	}
	return NULL;
}

static int adopt_endpoint(int fd, void *transport,
			  void (*release_transport)(void *), bool deferred)
{
	struct fplinux_pm_endpoint *endpoint;

	if (adopt_fail) {
		errno = ENOMEM;
		return 0;
	}
	for (size_t i = 0; i < sizeof(endpoints) / sizeof(endpoints[0]); ++i) {
		if (endpoints[i].id == 0) {
			endpoint = &endpoints[i];
			memset(endpoint, 0, sizeof(*endpoint));
			endpoint->id = next_endpoint_id++;
			endpoint->fd = fd;
			endpoint->transport = transport;
			endpoint->release_transport = release_transport;
			endpoint->deferred_close = deferred;
			return endpoint->id;
		}
	}
	errno = ENOMEM;
	return 0;
}

int fplinux_pm_network_adopt_l2cap(int fd, void *transport,
				   void (*release_transport)(void *))
{
	return adopt_endpoint(fd, transport, release_transport, true);
}

int fplinux_pm_network_adopt_l2cap_listener(int fd, void *transport,
					    void (*release_transport)(void *))
{
	return adopt_endpoint(fd, transport, release_transport, false);
}

int fplinux_pm_network_adopt_l2cap_accepted(int fd, void *transport,
					    void (*release_transport)(void *))
{
	return adopt_endpoint(fd, transport, release_transport, true);
}

void fplinux_pm_network_close_endpoint(int id)
{
	struct fplinux_pm_endpoint *endpoint = fplinux_pm_endpoint_get(id);

	if (!endpoint)
		return;
	if (endpoint->fd >= 0) {
		if (endpoint->deferred_close)
			fplinux_pm_l2cap_close_defer(endpoint->fd);
		else
			close(endpoint->fd);
		endpoint->fd = -1;
	}
	if (endpoint->release_transport)
		endpoint->release_transport(endpoint->transport);
	endpoint->transport = NULL;
	endpoint->release_transport = NULL;
	endpoint->id = 0;
}

bool fplinux_pm_endpoint_wait(int id, midpSignalType signal, short events)
{
	++wait_calls;
	wait_id = id;
	wait_signal = signal;
	wait_events = events;
	if (security_apply_mode == 1)
		acl_bits = FPLINUX_PM_LINK_ACL_AUTH |
			   FPLINUX_PM_LINK_ACL_ENCRYPT;
	return wait_result;
}

bool fplinux_pm_endpoint_interrupted(void)
{
	return endpoint_interrupted;
}

static void set_peer_address(uint8_t address[6])
{
	static const uint8_t peer[6] = { 0x55, 0x44, 0x33, 0x22, 0x11, 0x00 };

	memcpy(address, peer, sizeof(peer));
}

static int make_pair(int *local, int *remote)
{
	int pair[2];

	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC,
		       0, pair) != 0)
		return -1;
	*local = pair[0];
	*remote = pair[1];
	return 0;
}

int l2cap_connect_begin(const struct l2cap_request *request,
			struct l2cap_connect_state *state)
{
	++transport_connect_calls;
	memset(state, 0, sizeof(*state));
	state->fd = -1;
	if (make_pair(&state->fd, &peer_fd) != 0)
		return L2CAP_ERR_IO;
	connected_fd = state->fd;
	/* The transport double models open-time verification itself. */
	state->security = L2CAP_SEC_NONE;
	if (simulate_protected_open &&
	    request->security == (L2CAP_SEC_AUTH | L2CAP_SEC_ENCRYPT))
		acl_bits = FPLINUX_PM_LINK_ACL_AUTH |
			   FPLINUX_PM_LINK_ACL_ENCRYPT;
	return L2CAP_OK;
}

int l2cap_connect_finish(struct l2cap_connect_state *state, int timeout_ms,
			 struct l2cap_endpoint *out)
{
	(void)timeout_ms;
	if (connect_pending)
		return L2CAP_ERR_PENDING;
	if (connect_finish_result != L2CAP_OK)
		return connect_finish_result;
	memset(out, 0, sizeof(*out));
	out->fd = state->fd;
	out->rx_mtu = 100;
	out->tx_mtu = 200;
	out->tx_cap = 200;
	out->mode = L2CAP_MODE_ERTM_ONLY;
	out->requested_mode = L2CAP_MODE_ERTM_ONLY;
	set_peer_address(out->peer_address);
	connected_fd = out->fd;
	state->fd = -1;
	return L2CAP_OK;
}

void l2cap_connect_abort(struct l2cap_connect_state *state)
{
	++transport_abort_calls;
	if (state->fd >= 0) {
		close(state->fd);
		state->fd = -1;
	}
}

int l2cap_listen(const struct l2cap_request *request,
		 struct l2cap_endpoint *out)
{
	++transport_listen_calls;
	last_listen_request = *request;
	last_listen_local_set = request->local_address != NULL;
	if (last_listen_local_set)
		snprintf(last_listen_local, sizeof(last_listen_local), "%s",
			 request->local_address);
	memset(out, 0, sizeof(*out));
	out->fd = -1;
	if (make_pair(&out->fd, &listener_fd) != 0)
		return L2CAP_ERR_IO;
	out->local_psm = 0x1003;
	out->rx_mtu = 100;
	out->tx_mtu = 200;
	out->tx_cap = 200;
	out->mode = L2CAP_MODE_ERTM_ONLY;
	out->requested_mode = L2CAP_MODE_ERTM_ONLY;
	set_peer_address(out->peer_address);
	return L2CAP_OK;
}

int l2cap_accept(const struct l2cap_endpoint *listener,
		 const char *expected_peer, int timeout_ms, int cancel_fd,
		 struct l2cap_endpoint *out)
{
	(void)listener;
	(void)expected_peer;
	(void)timeout_ms;
	(void)cancel_fd;
	++transport_accept_calls;
	memset(out, 0, sizeof(*out));
	out->fd = -1;
	if (accept_result != L2CAP_OK)
		return accept_result;
	if (make_pair(&out->fd, &accepted_fd) != 0)
		return L2CAP_ERR_IO;
	connected_fd = out->fd;
	out->rx_mtu = 100;
	out->tx_mtu = 200;
	out->tx_cap = 200;
	out->mode = L2CAP_MODE_ERTM_ONLY;
	out->requested_mode = L2CAP_MODE_ERTM_ONLY;
	set_peer_address(out->peer_address);
	return L2CAP_OK;
}

int l2cap_send_once(int fd, const void *buffer, size_t length, uint16_t cap,
		    size_t *sent_out)
{
	size_t send_length = length < cap ? length : cap;
	ssize_t sent;

	if (send_again) {
		send_again_calls++;
		return L2CAP_ERR_AGAIN;
	}
	sent = send(fd, buffer, send_length, 0);
	if (sent < 0)
		return L2CAP_ERR_IO;
	*sent_out = (size_t)sent;
	return L2CAP_OK;
}

int l2cap_recv_once(int fd, void *buffer, size_t length,
		    struct l2cap_recv_result *result)
{
	uint8_t unused = 0;
	ssize_t received;

	memset(result, 0, sizeof(*result));
	if (length == 0) {
		received = recv(fd, &unused, 0, 0);
		if (received < 0)
			return L2CAP_ERR_IO;
		result->received = 0;
		result->truncated = true;
		result->eor = true;
		return L2CAP_OK;
	}
	received = recv(fd, buffer, length, 0);
	if (received < 0)
		return L2CAP_ERR_IO;
	result->received = (size_t)received;
	result->eor = true;
	return L2CAP_OK;
}

int l2cap_ready(int fd, int *ready, bool *eor)
{
	int available = 0;

	*ready = 0;
	*eor = false;
	if (ioctl(fd, FIONREAD, &available) < 0)
		return L2CAP_ERR_IO;
	*ready = available > 0;
	return L2CAP_OK;
}

int l2cap_close(int fd)
{
	++transport_close_calls;
	return close(fd) == 0 ? L2CAP_OK : L2CAP_ERR_CLOSED;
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

const char *l2cap_error_name(int error)
{
	switch (error) {
	case L2CAP_OK:
		return "ok";
	case L2CAP_ERR_IO:
		return "io";
	case L2CAP_ERR_CLOSED:
		return "closed";
	default:
		return "error";
	}
}

static int call_connect(void)
{
	test_int_params[2] = 0x1003;
	test_int_params[3] = 0;
	test_int_params[4] = 0;
	test_int_params[5] = 0;
	test_int_params[6] = 0;
	test_int_params[7] = 0;
	test_int_params[8] = 0;
	test_int_params[9] = 0;
	test_bool_params[4] = 0;
	test_bool_params[5] = 0;
	test_bool_params[8] = 0;
	test_bool_params[9] = 0;
	test_object_handles[1] = (jobject)1;
	return Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
}

static void prepare_array(const void *data, int length)
{
	test_array_data = (unsigned char *)data;
	test_array_length = length;
	test_object_handles[2] = (jobject)1;
}

static void test_connect_and_sdu(void)
{
	uint8_t received[64];
	char outgoing[8];
	int id;
	int result;

	reset_state();
	snprintf(peer_text, sizeof(peer_text), "%s", TEST_PEER_TEXT);
	id = call_connect();
	ok(id > 0, "connect id");
	equal_int(1, transport_connect_calls, "connect begin once");
	equal_int(1, transport_connect_calls, "connect once");

	test_int_params[1] = id;
	test_string_value[0] = '\0';
	ok(Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_peer() != (jobject)0,
	   "peer object returned");
	ok(strcmp(test_string_value, "001122334455") == 0, "peer address text");
	test_int_params[3] = 0;
	test_int_params[4] = 3;
	memcpy(outgoing, "abc", 3);
	prepare_array(outgoing, 3);
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_send();
	equal_int(3, result, "send count");
	equal_int(3, (long)recv(peer_fd, received, sizeof(received), 0),
		  "peer send bytes");
	ok(memcmp(received, "abc", 3) == 0, "peer send exact");

	test_int_params[4] = 0;
	prepare_array(outgoing, 0);
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_send();
	equal_int(0, result, "empty send count");
	equal_int(0, (long)recv(peer_fd, received, sizeof(received), 0),
		  "peer empty record");

	test_int_params[3] = 0;
	test_int_params[4] = 3;
	prepare_array(outgoing, 3);
	send_again = true;
	reset_exception();
	{
		int waits = wait_calls;

		result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_send();
		equal_int(0, result, "EAGAIN send result");
		equal_int(1, test_exception_count, "EAGAIN send exception");
		ok(strcmp(test_exception_class, "java/io/IOException") == 0,
		   "EAGAIN send exception class");
		equal_int(waits, wait_calls, "EAGAIN send did not wait");
		equal_int(1, send_again_calls, "EAGAIN send single attempt");
	}
	send_again = false;

	test_int_params[3] = -1;
	test_int_params[4] = 1;
	prepare_array(outgoing, 1);
	reset_exception();
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_send();
	equal_int(0, result, "bad range send result");
	equal_int(1, test_exception_count, "bad range exception");
	ok(strcmp(test_exception_class,
		  "java/lang/IndexOutOfBoundsException") == 0,
	   "bad range exception class");

	test_int_params[3] = 0;
	test_int_params[4] = sizeof(received);
	prepare_array(received, sizeof(received));
	ok(send(peer_fd, "xyz", 3, 0) == 3, "peer receive write");
	reset_exception();
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_receive();
	equal_int(3, result, "receive count");
	ok(memcmp(received, "xyz", 3) == 0, "receive bytes");
	equal_int(0, test_exception_count, "receive no exception");

	test_int_params[4] = 2;
	prepare_array(received, 2);
	ok(send(peer_fd, "12345", 5, 0) == 5, "peer short write");
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_receive();
	equal_int(2, result, "short receive count");
	ok(memcmp(received, "12", 2) == 0, "short receive prefix");

	test_int_params[4] = 0;
	prepare_array(received, 0);
	ok(send(peer_fd, "1234", 4, 0) == 4, "peer zero write");
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_receive();
	equal_int(0, result, "zero receive count");

	test_int_params[1] = id;
	prepare_array(received, sizeof(received));
	ok(send(peer_fd, "r", 1, 0) == 1, "peer ready write");
	reset_exception();
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_ready();
	equal_int(KNI_TRUE, result, "ready true");
	equal_int(1, (long)recv(connected_fd, received, sizeof(received), 0),
		  "ready drain");
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_ready();
	equal_int(KNI_FALSE, result, "ready false");

	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	equal_int(0, transport_close_calls, "close deferred, not direct");
	fplinux_pm_l2cap_close_cleanup();
	equal_int(1, transport_connect_calls, "connect count stable");
}

static void test_missing_state(void)
{
	int result;

	reset_state();
	test_int_params[1] = 99;
	test_int_params[3] = 0;
	test_int_params[4] = 1;
	prepare_array("x", 1);
	reset_exception();
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_send();
	equal_int(0, result, "missing state send");
	ok(strcmp(test_exception_class, "java/io/IOException") == 0,
	   "closed send is IOException");

	reset_exception();
	endpoint_interrupted = true;
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_receive();
	equal_int(0, result, "cancelled receive result");
	ok(strcmp(test_exception_class, "java/io/InterruptedIOException") == 0,
	   "cancelled receive is InterruptedIOException");

	reset_exception();
	endpoint_interrupted = false;
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_ready();
	equal_int(KNI_FALSE, result, "closed ready result");
	ok(strcmp(test_exception_class, "java/io/IOException") == 0,
	   "closed ready is IOException");

	test_int_params[1] = 99;
	test_string_value[0] = '\0';
	reset_exception();
	ok(Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_peer() == (jobject)0,
	   "missing peer object");
	ok(strcmp(test_exception_class, "java/io/IOException") == 0,
	   "missing peer is IOException");
}

static void test_connect_cancel(void)
{
	struct test_reentry reentry;
	int id;
	int result;

	reset_state();
	snprintf(peer_text, sizeof(peer_text), "%s", TEST_PEER_TEXT);
	connect_pending = true;
	id = call_connect();
	equal_int(0, id, "pending connect returns zero");
	ok(fplinux_pm_endpoint_get(1) != NULL, "pending connect adopted");
	memset(&reentry, 0, sizeof(reentry));
	reentry.waitingFor = NETWORK_WRITE_SIGNAL;
	reentry.descriptor = 1;
	reentry.status = ECANCELED;
	test_reentry_data = &reentry;
	reset_exception();
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	equal_int(0, result, "cancelled connect result");
	ok(strcmp(test_exception_class, "java/io/InterruptedIOException") == 0,
	   "cancelled connect exception");
	ok(fplinux_pm_endpoint_get(1) == NULL, "cancelled connect removed");
	fplinux_pm_l2cap_close_cleanup();

	reset_state();
	snprintf(peer_text, sizeof(peer_text), "%s", TEST_PEER_TEXT);
	connect_pending = true;
	equal_int(0, call_connect(), "async connect starts pending");
	connect_pending = false;
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	memset(&reentry, 0, sizeof(reentry));
	reentry.waitingFor = NETWORK_WRITE_SIGNAL;
	reentry.descriptor = 1;
	test_reentry_data = &reentry;
	id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	equal_int(1, id, "async connect completes");
	test_reentry_data = NULL;
	test_int_params[1] = id;
	test_bool_params[2] = 1;
	accepted_error = ENOPROTOOPT;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(FPLINUX_PM_LINK_ALREADY, result,
		  "async preencrypted old-kernel attachment");
	accepted_error = 0;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	fplinux_pm_l2cap_close_cleanup();
}

static void test_connect_reentry_no_resources(void)
{
	struct test_reentry reentry;
	int result;

	reset_state();
	snprintf(peer_text, sizeof(peer_text), "%s", TEST_PEER_TEXT);
	connect_pending = true;
	equal_int(0, call_connect(), "pending refusal connect");
	ok(fplinux_pm_endpoint_get(1) != NULL, "pending refusal adopted");
	memset(&reentry, 0, sizeof(reentry));
	reentry.waitingFor = NETWORK_WRITE_SIGNAL;
	reentry.descriptor = 1;
	test_reentry_data = &reentry;
	connect_pending = false;
	connect_finish_result = L2CAP_ERR_NO_RESOURCES;
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	equal_int(-17, result, "reentry preserves no-resources ABI");
	equal_int(0, test_exception_count, "refusal has no KNI exception");
	ok(fplinux_pm_endpoint_get(1) == NULL, "refusal removes endpoint");
	test_reentry_data = NULL;
	fplinux_pm_l2cap_close_cleanup();
}

static void test_accept_cancel(void)
{
	struct test_reentry reentry;
	int listen_id;
	int result;

	reset_state();
	test_int_params[1] = 0;
	listen_id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_listen();
	ok(listen_id > 0, "accept cancel listen");
	memset(&reentry, 0, sizeof(reentry));
	reentry.waitingFor = NETWORK_READ_SIGNAL;
	reentry.descriptor = listen_id;
	reentry.status = ECANCELED;
	test_reentry_data = &reentry;
	reset_exception();
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_accept();
	equal_int(0, result, "cancelled accept result");
	ok(strcmp(test_exception_class, "java/io/InterruptedIOException") == 0,
	   "cancelled accept exception");
	test_reentry_data = NULL;
	test_int_params[1] = listen_id;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
}

static void test_connect_adopt_failure(void)
{
	int result;

	reset_state();
	snprintf(peer_text, sizeof(peer_text), "%s", TEST_PEER_TEXT);
	adopt_fail = 1;
	result = call_connect();
	equal_int(L2CAP_ERR_NOMEM, result, "connect adopt failure result");
	equal_int(0, transport_close_calls, "connect adopt not direct close");
	equal_int(0, transport_abort_calls,
		  "connect adopt not transport abort");
	ok(fplinux_pm_l2cap_close_reserve() == 1,
	   "connect adopt consumed reservation");
	fplinux_pm_l2cap_close_release();
	fplinux_pm_l2cap_close_cleanup();
	ok(!fd_open(connected_fd), "connect adopt descriptor closed by worker");
}

static void test_listen_and_accept_failure(void)
{
	int listen_id;
	int result;
	int fd;

	reset_state();
	test_int_params[1] = 0;
	test_int_params[2] = 0;
	test_int_params[3] = 0;
	test_int_params[4] = 0;
	test_int_params[5] = 0;
	test_int_params[6] = 0;
	test_int_params[7] = 0;
	test_bool_params[3] = 0;
	test_bool_params[4] = 0;
	test_bool_params[7] = 0;
	listen_id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_listen();
	ok(listen_id > 0, "listen id");
	equal_int(1, transport_listen_calls, "listen call");
	test_int_params[1] = listen_id;
	equal_int(0x1003, Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_psm(),
		  "listener PSM");
	equal_int(100,
		  Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_receiveMtu(),
		  "listener receive MTU");
	equal_int(200,
		  Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_transmitMtu(),
		  "listener transmit MTU");

	adopt_fail = 1;
	reset_exception();
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_accept();
	equal_int(L2CAP_ERR_NOMEM, result, "accept adopt failure result");
	equal_int(0, test_exception_count, "accept adopt has no exception");
	equal_int(0, transport_close_calls, "accept adopt not direct close");
	ok(fplinux_pm_l2cap_close_reserve() == 1,
	   "accept adopt consumed reservation");
	fplinux_pm_l2cap_close_release();
	fplinux_pm_l2cap_close_cleanup();
	ok(!fd_open(connected_fd), "accept adopt descriptor closed by worker");

	adopt_fail = 0;
	accept_result = L2CAP_ERR_MTU;
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_accept();
	equal_int(0, result, "rejected peer returns zero");
	equal_int(NETWORK_READ_SIGNAL, wait_signal, "rejected peer waits read");
	ok(fplinux_pm_l2cap_close_reserve() == 1,
	   "rejected peer released reservation");
	fplinux_pm_l2cap_close_release();
	accept_result = L2CAP_OK;
	fd = listener_fd;
	(void)fd;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	fplinux_pm_l2cap_close_cleanup();
}

static void test_accept_success_and_close(void)
{
	int listen_id;
	int accepted_id;

	reset_state();
	test_int_params[1] = 0;
	listen_id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_listen();
	ok(listen_id > 0, "accept success listen");
	test_int_params[1] = listen_id;
	accepted_id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_accept();
	ok(accepted_id > 0, "accept success id");
	test_int_params[1] = accepted_id;
	equal_int(100,
		  Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_receiveMtu(),
		  "accepted receive MTU");
	equal_int(200,
		  Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_transmitMtu(),
		  "accepted transmit MTU");
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	equal_int(0, transport_close_calls, "accepted close deferred");
	fplinux_pm_l2cap_close_cleanup();
	test_int_params[1] = listen_id;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
}

static void test_listen_binds_adapter_address(void)
{
	int listen_id;

	reset_state();
	test_int_params[1] = 0;
	test_int_params[2] = 0;
	test_int_params[3] = 0;
	test_int_params[4] = 0;
	test_int_params[5] = 600;
	test_int_params[6] = 47;
	test_bool_params[3] = 0;
	test_bool_params[4] = 0;
	test_bool_params[7] = 1;
	listen_id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_listen();
	ok(listen_id > 0, "address-bound listen id");
	equal_int(1, transport_listen_calls, "address-bound listen call");
	ok(last_listen_local_set, "listener request carries a local address");
	ok(strcmp(last_listen_local, "021122334466") == 0,
	   "listener binds the active adapter address");
	equal_int(0, last_listen_request.psm,
		  "listener asks the kernel for a per-adapter PSM");
	equal_int(600, last_listen_request.receive_mtu,
		  "listener keeps the requested receive MTU");
	equal_int(47, last_listen_request.transmit_mtu,
		  "listener keeps the requested transmit MTU");
	ok(last_listen_request.transmit_mtu_set,
	   "listener keeps the explicit transmit cap");
	equal_int(L2CAP_MODE_ERTM_ONLY, last_listen_request.mode,
		  "listener mode");
	test_int_params[1] = listen_id;
	equal_int(0x1003, Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_psm(),
		  "listener reports the kernel PSM");
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	fplinux_pm_l2cap_close_cleanup();
}

static void test_listen_requires_adapter_address(void)
{
	int result;

	reset_state();
	test_adapter_address_known = false;
	test_int_params[1] = 0;
	result = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_listen();
	equal_int(FPLINUX_PM_L2CAP_ERR_RADIO, result,
		  "missing adapter address fails closed");
	equal_int(0, transport_listen_calls,
		  "no wildcard listener without an adapter address");
}

static int upgrade_connect(void)
{
	snprintf(peer_text, sizeof(peer_text), "%s", TEST_PEER_TEXT);
	return call_connect();
}

static void test_encrypt_fast_path_rechecks_acl(void)
{
	for (int old_kernel = 0; old_kernel < 2; old_kernel++) {
		for (int change = 0; change < 2; change++) {
			int id;
			int result;

			reset_state();
			id = upgrade_connect();
			test_int_params[1] = id;
			test_bool_params[2] = 1;
			acl_bits = FPLINUX_PM_LINK_ACL_AUTH |
				   FPLINUX_PM_LINK_ACL_ENCRYPT;
			security_accepted = 1;
			accepted_length = 1;
			accepted_error = old_kernel ? ENOPROTOOPT : 0;
			getter_read_count = 0;
			getter_change_handle = change == 0;
			change_acl_on_acceptance = change == 1;
			result =
				Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
			equal_int(FPLINUX_PM_LINK_FAILED, result,
				  "fast encryption rejects changed exact ACL");
			equal_int(0, security_apply_calls,
				  "fast recheck sends no setter");
			getter_change_handle = false;
			change_acl_on_acceptance = false;
			accepted_error = 0;
			Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
		}
	}
}

static void test_read_only_encrypted_getter(void)
{
	int id;

	reset_state();
	id = upgrade_connect();
	ok(id > 0, "getter endpoint opened");
	test_int_params[1] = id;
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	security_apply_calls = 0;
	accepted_error = 0;
	accepted_length = 1;
	security_accepted = 0;
	equal_int(0,
		  Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
		  "pending acceptance is not encrypted");
	security_accepted = 1;
	equal_int(1,
		  Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
		  "exact accepted ACL is encrypted");
	accepted_error = ENOPROTOOPT;
	equal_int(1,
		  Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
		  "old kernel exact ACL is encrypted");
	accepted_error = EIO;
	equal_int(0,
		  Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
		  "acceptance error is not encrypted");
	accepted_error = 0;
	accepted_length = 0;
	equal_int(0,
		  Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
		  "malformed acceptance is not encrypted");
	accepted_length = 2;
	equal_int(0,
		  Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
		  "oversized acceptance is not encrypted");
	accepted_length = 1;
	security_accepted = 2;
	equal_int(0,
		  Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
		  "invalid acceptance value is not encrypted");
	security_accepted = 1;
	acl_present = false;
	equal_int(0,
		  Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
		  "absent ACL is not encrypted");
	acl_present = true;
	acl_bits = FPLINUX_PM_LINK_ACL_ENCRYPT;
	equal_int(0,
		  Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
		  "encrypt without auth is not confirmed");
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	getter_read_count = 0;
	getter_change_handle = true;
	equal_int(0,
		  Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
		  "ACL replacement during read is rejected");
	getter_change_handle = false;
	acl_handle = 7;
	equal_int(0, security_apply_calls, "getter never sends setter");
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	equal_int(0,
		  Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
		  "closed endpoint is not encrypted");
}

static void test_malformed_acceptance_initial_states(void)
{
	static const uint32_t states[] = {
		0,
		FPLINUX_PM_LINK_ACL_AUTH,
		FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT,
	};
	static const struct {
		socklen_t length;
		uint8_t value;
	} malformed[] = {
		{ 0, 1 },
		{ 2, 1 },
		{ 1, 2 },
	};

	for (size_t state = 0; state < sizeof(states) / sizeof(states[0]);
	     state++) {
		for (size_t format = 0;
		     format < sizeof(malformed) / sizeof(malformed[0]);
		     format++) {
			int id;
			int result;

			reset_state();
			id = upgrade_connect();
			ok(id > 0, "malformed acceptance endpoint opened");
			test_int_params[1] = id;
			test_bool_params[2] = 1;
			acl_bits = states[state];
			accepted_error = 0;
			accepted_length = malformed[format].length;
			security_accepted = malformed[format].value;
			result =
				Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
			equal_int(FPLINUX_PM_LINK_FAILED, result,
				  "malformed acceptance fails for initial ACL");
			equal_int(0, security_apply_calls,
				  "malformed acceptance never invokes upgrade");
			equal_int(0, wait_calls,
				  "malformed acceptance never waits");
			accepted_length = 1;
			security_accepted = 1;
			Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
		}
	}
}

static void test_upgrade_reentry(void)
{
	struct test_reentry reentry;
	int id;
	int result;

	/* Setter succeeds but no bits: reentry must not claim success. */
	reset_state();
	id = upgrade_connect();
	ok(id > 0, "upgrade connect");
	test_int_params[1] = id;
	acl_bits = 0;
	security_apply_mode = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(0, result, "upgrade setter-without-bits pending");
	equal_int(1, security_apply_calls, "one setter before completion");
	equal_int(SOL_BLUETOOTH, last_level, "live option level");
	equal_int(0x4001, last_optname, "live option name");
	equal_int(connected_fd, last_option_fd,
		  "live option uses connected fd");
	equal_int(0, (int)last_optlen, "live option length");
	ok(last_optval_null, "live option takes no value");
	equal_int(0, stock_calls, "no stock BT_SECURITY fallback");
	memset(&reentry, 0, sizeof(reentry));
	reentry.descriptor = id;
	reentry.status = 0;
	test_reentry_data = &reentry;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(FPLINUX_PM_LINK_FAILED, result,
		  "setter success without bits is not success");
	test_reentry_data = NULL;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();

	/* Delayed success: bits appear while the SNI waiter is sleeping. */
	reset_state();
	id = upgrade_connect();
	test_int_params[1] = id;
	acl_bits = 0;
	security_apply_mode = 1;
	{
		char fill[4096];
		memset(fill, 0x5a, sizeof(fill));
		while (send(connected_fd, fill, sizeof(fill), MSG_DONTWAIT) > 0)
			;
		ok(errno == EAGAIN || errno == EWOULDBLOCK,
		   "send buffer intentionally full");
	}
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(0, result, "delayed upgrade pending with full send buffer");
	equal_int(1, security_apply_calls, "delayed upgrade one setter");
	memset(&reentry, 0, sizeof(reentry));
	reentry.descriptor = id;
	reentry.status = 0;
	test_reentry_data = &reentry;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(FPLINUX_PM_LINK_OK, result, "delayed exact bits success");
	equal_int(1, security_apply_calls, "delayed success did not resend");
	test_int_params[1] = id;
	equal_int(FPLINUX_PM_LINK_STATE_PRESENT | FPLINUX_PM_LINK_ACL_AUTH |
			  FPLINUX_PM_LINK_ACL_ENCRYPT,
		  Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_linkState0(),
		  "linkState0 exact present bits");
	test_reentry_data = NULL;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();

	/* encrypt(true) uses the same one-request delayed completion. */
	reset_state();
	id = upgrade_connect();
	test_int_params[1] = id;
	test_bool_params[2] = 1;
	acl_bits = 0;
	security_apply_mode = 1;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(0, result, "delayed encrypt pending");
	equal_int(1, security_apply_calls, "delayed encrypt one setter");
	memset(&reentry, 0, sizeof(reentry));
	reentry.descriptor = id;
	reentry.status = 0;
	test_reentry_data = &reentry;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(FPLINUX_PM_LINK_OK, result, "delayed encrypt exact bits");
	test_reentry_data = NULL;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();

	/* ENC can be transient: pending/absent acceptance must not succeed. */
	reset_state();
	id = upgrade_connect();
	test_int_params[1] = id;
	test_bool_params[2] = 1;
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	security_accepted = 0;
	accepted_reads = 0;
	accepted_bad_arguments = 0;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(0, result, "transient ENC remains pending");
	memset(&reentry, 0, sizeof(reentry));
	reentry.descriptor = id;
	test_reentry_data = &reentry;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(FPLINUX_PM_LINK_FAILED, result, "unaccepted ENC fails");
	ok(accepted_reads > 0, "read acceptance using 0x4002 on Bluetooth");
	equal_int(0, accepted_bad_arguments, "acceptance read uses one byte");
	test_reentry_data = NULL;
	security_apply_ok = false;
	set_sock_error = EOPNOTSUPP;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(FPLINUX_PM_LINK_FAILED, result,
		  "refusal after transient ENC fails");
	security_apply_ok = true;
	set_sock_error = 0;
	security_accepted = 1;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(FPLINUX_PM_LINK_ALREADY, result, "accepted ENC succeeds");
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();

	/* Old kernel: no live setter without the acceptance capability. */
	reset_state();
	acl_bits = 0;
	id = upgrade_connect();
	test_int_params[1] = id;
	test_bool_params[2] = 1;
	accepted_length = 0;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(FPLINUX_PM_LINK_FAILED, result, "short acceptance fails");
	equal_int(0, security_apply_calls, "short acceptance prevents setter");
	accepted_length = 2;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(FPLINUX_PM_LINK_FAILED, result, "long acceptance fails");
	equal_int(0, security_apply_calls, "long acceptance prevents setter");
	accepted_length = 1;
	security_accepted = 2;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(FPLINUX_PM_LINK_FAILED, result,
		  "invalid acceptance value fails");
	equal_int(0, security_apply_calls,
		  "invalid acceptance prevents setter");
	security_accepted = 1;
	accepted_error = ENOPROTOOPT;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(FPLINUX_PM_LINK_UNSUPPORTED, result,
		  "old kernel encrypt upgrade unsupported");
	equal_int(0, security_apply_calls,
		  "old kernel encrypt sends no upgrade");
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(FPLINUX_PM_LINK_UNSUPPORTED, result,
		  "old kernel auth upgrade unsupported");
	equal_int(0, security_apply_calls, "old kernel auth sends no upgrade");
	/* B shares the exact ACL with the earlier unencrypted endpoint A. */
	{
		int other;

		simulate_protected_open = true;
		test_int_params[2] = 0x1003;
		test_int_params[3] = L2CAP_SEC_AUTH | L2CAP_SEC_ENCRYPT;
		test_object_handles[1] = (jobject)1;
		other = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
		simulate_protected_open = false;
		ok(other > 0, "protected shared-ACL endpoint B opens");
		test_int_params[1] = id;
		result =
			Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
		equal_int(FPLINUX_PM_LINK_ALREADY, result,
			  "old kernel A sees shared protected ACL");
		equal_int(0, security_apply_calls,
			  "shared ACL needs no setter");
		test_int_params[1] = other;
		Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
		test_int_params[1] = id;
	}
	test_handle_override = acl_handle + 1;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(FPLINUX_PM_LINK_FAILED, result,
		  "foreign ACL is not accepted");
	test_handle_override = -1;
	accepted_error = 0;
	security_accepted = 0;
	security_apply_calls = 0;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	equal_int(0, result, "new kernel unaccepted still waits");
	equal_int(1, security_apply_calls, "new kernel requests upgrade");
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	security_accepted = 1;

	/* Preprotected: no setter. */
	reset_state();
	id = upgrade_connect();
	test_int_params[1] = id;
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	security_apply_mode = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(FPLINUX_PM_LINK_ALREADY, result, "preprotected already");
	equal_int(0, security_apply_calls, "preprotected no setter");

	/* Original matching ACL, one setter, then both current fd handle and
	 * queried handle change together to a different matching value. */
	acl_bits = 0;
	test_handle_override = -1;
	security_apply_mode = 0;
	reset_state();
	id = upgrade_connect();
	test_int_params[1] = id;
	acl_bits = 0;
	security_apply_mode = 0;
	{
		int waits = wait_calls;
		result =
			Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
		equal_int(0, result, "original handle upgrade pending");
		equal_int(1, security_apply_calls,
			  "original handle one setter");
		equal_int(waits + 1, wait_calls, "original handle one wait");
		equal_int(NETWORK_EXCEPTION_SIGNAL, wait_signal,
			  "original handle exception signal");
	}
	acl_handle = 8;
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	test_handle_override = 8;
	memset(&reentry, 0, sizeof(reentry));
	reentry.descriptor = id;
	reentry.status = 0;
	test_reentry_data = &reentry;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(FPLINUX_PM_LINK_FAILED, result,
		  "both handles changed to other matching value is failure");
	test_reentry_data = NULL;
	test_handle_override = -1;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();

	/* After one setter, the current fd reports ENOTCONN. */
	reset_state();
	id = upgrade_connect();
	test_int_params[1] = id;
	acl_bits = 0;
	security_apply_mode = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(0, result, "ENOTCONN upgrade pending");
	equal_int(1, security_apply_calls, "ENOTCONN one setter");
	test_getsockopt_error = ENOTCONN;
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	memset(&reentry, 0, sizeof(reentry));
	reentry.descriptor = id;
	reentry.status = 0;
	test_reentry_data = &reentry;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(FPLINUX_PM_LINK_FAILED, result,
		  "ENOTCONN current fd is not success");
	test_reentry_data = NULL;
	test_getsockopt_error = 0;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();

	/* Timeout is false and does not claim kernel cancellation. */
	reset_state();
	id = upgrade_connect();
	test_int_params[1] = id;
	acl_bits = 0;
	security_apply_mode = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(0, result, "timeout upgrade pending");
	memset(&reentry, 0, sizeof(reentry));
	reentry.descriptor = id;
	reentry.status = ETIMEDOUT;
	test_reentry_data = &reentry;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(FPLINUX_PM_LINK_TIMEOUT, result, "timeout is false result");
	test_reentry_data = NULL;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();

	/* Close/ECANCELED returns before endpoint/state lookup. */
	reset_state();
	id = upgrade_connect();
	test_int_params[1] = id;
	acl_bits = 0;
	security_apply_mode = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(0, result, "cancel upgrade pending");
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	memset(&reentry, 0, sizeof(reentry));
	reentry.descriptor = id;
	reentry.status = ECANCELED;
	test_reentry_data = &reentry;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	equal_int(FPLINUX_PM_LINK_CANCELLED, result,
		  "late ECANCELED does not dereference state");
	test_reentry_data = NULL;
}

static void test_live_option_errors(void)
{
	int id;
	int result;
	char sent;
	char received;

	/* Missing kernel option: distinct result, no wait, no fallback. */
	reset_state();
	id = upgrade_connect();
	ok(id > 0, "option unsupported connect");
	test_int_params[1] = id;
	acl_bits = 0;
	security_apply_ok = 0;
	set_sock_error = ENOPROTOOPT;
	{
		int waits = wait_calls;

		result =
			Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
		equal_int(FPLINUX_PM_LINK_UNSUPPORTED, result,
			  "ENOPROTOOPT unsupported");
		equal_int(1, security_apply_calls, "ENOPROTOOPT one attempt");
		equal_int(waits, wait_calls, "ENOPROTOOPT no wait");
		equal_int(0, stock_calls, "ENOPROTOOPT no stock fallback");
	}
	sent = 'N';
	equal_int(1, (int)send(connected_fd, &sent, 1, MSG_NOSIGNAL),
		  "ENOPROTOOPT fd sendable");
	received = 0;
	equal_int(1, (int)recv(peer_fd, &received, 1, 0),
		  "ENOPROTOOPT peer receive");
	ok(received == sent, "ENOPROTOOPT data intact");
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();

	/* Kernel refusal: generic failure, no wait, no fallback. */
	reset_state();
	id = upgrade_connect();
	ok(id > 0, "option refusal connect");
	test_int_params[1] = id;
	acl_bits = 0;
	security_apply_ok = 0;
	set_sock_error = EOPNOTSUPP;
	{
		int waits = wait_calls;

		result =
			Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
		equal_int(FPLINUX_PM_LINK_FAILED, result, "EOPNOTSUPP refused");
		equal_int(1, security_apply_calls, "EOPNOTSUPP one attempt");
		equal_int(waits, wait_calls, "EOPNOTSUPP no wait");
		equal_int(0, stock_calls, "EOPNOTSUPP no stock fallback");
	}
	sent = 'R';
	equal_int(1, (int)send(connected_fd, &sent, 1, MSG_NOSIGNAL),
		  "refusal fd sendable");
	received = 0;
	equal_int(1, (int)recv(peer_fd, &received, 1, 0),
		  "refusal peer receive");
	ok(received == sent, "refusal data intact");
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
}

int main(void)
{
	fplinux_pm_l2cap_close_init();
	test_connect_and_sdu();
	test_missing_state();
	test_connect_cancel();
	test_connect_reentry_no_resources();
	test_accept_cancel();
	test_connect_adopt_failure();
	test_listen_and_accept_failure();
	test_accept_success_and_close();
	test_upgrade_reentry();
	test_malformed_acceptance_initial_states();
	test_read_only_encrypted_getter();
	test_encrypt_fast_path_rechecks_acl();
	test_live_option_errors();
	test_listen_binds_adapter_address();
	test_listen_requires_adapter_address();
	printf("L2CAP-KNI-TESTS pass=%d fail=%d\n", passed, failed);
	return failed ? 1 : 0;
}
