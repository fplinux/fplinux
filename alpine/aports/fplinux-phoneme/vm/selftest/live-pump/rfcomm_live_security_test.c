/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
/*
 * Host/ARM integration for the live Classic ACL option on RFCOMM.
 *
 * This drives the real NativeRfcomm_connect and NativeRfcomm_accept entry
 * points, so the endpoint attachment is exercised through the production
 * paths rather than by a manual attach call.
 */
#include "test_kni.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "fplinux-pm-bluetooth.h"
#include "fplinux-pm-l2cap-close.h"
void fplinux_pm_l2cap_close_cleanup(void);
#include "fplinux-pm-link.h"
#include "fplinux-pm-live-security.h"
#include "fplinux-pm-rfcomm-uapi.h"
#include "port/network/network-internal.h"

typedef unsigned short jchar;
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

struct test_jvmspi_thread {
	void *thread_id;
	void *reentry_data;
	int reentry_data_size;
};
#define JVMSPI_ThreadID void *

bool fplinux_pm_network_check_events(struct test_jvmspi_thread *threads,
				     int count);
struct fplinux_pm_endpoint *fplinux_pm_endpoint_get(int id);

int Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_connect(void);
int Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_listen(void);
int Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_accept(void);
int Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0(void);
int Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0(void);
int Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(void);

static int passed;
static int failed;
static int wait_calls;
static int unblock_calls;
static int setter_calls;
static int stock_calls;
static int last_level;
static int last_optname;
static int last_option_fd;
static int last_optlen;
static bool last_optval_null;
static int set_sock_error;
static int sock_error;
static bool peer_name_error;
static int peer_name_count;
static int peer_name_change_at;
static bool blank_peer;
static bool local_name_error;
static uint16_t acl_handle = 7;
static uint32_t acl_bits;
static uint32_t rfcomm_lm_bits;
static uint8_t security_accepted = 1;
static int accepted_specific_fd = -1;
static uint8_t accepted_specific;
static int accepted_error;
static uint64_t fake_now = 1000;
static struct test_reentry *reentry;
static int peer_fd = -1;
static int connected_fd = -1;
static int listener_peer = -1;
static int accept_peer = -1;
static int last_socket_fd = -1;
static int last_socket_peer = -1;
static const char peer_text[] = "001122334455";

static void ok(int condition, const char *name)
{
	if (condition)
		++passed;
	else {
		++failed;
		printf("RFCOMM-LIVE FAIL %s\n", name);
	}
}

static void eq(int expected, int actual, const char *name)
{
	if (expected == actual)
		++passed;
	else {
		++failed;
		printf("RFCOMM-LIVE FAIL %s expected=%d actual=%d\n", name,
		       expected, actual);
	}
}

int test_clock_gettime(clockid_t id, struct timespec *time)
{
	(void)id;
	time->tv_sec = (time_t)(fake_now / 1000);
	time->tv_nsec = (long)((fake_now % 1000) * 1000000);
	return 0;
}

int test_socket(int domain, int type, int protocol)
{
	int pair[2];

	(void)domain;
	(void)type;
	(void)protocol;
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) < 0)
		return -1;
	last_socket_fd = pair[0];
	last_socket_peer = pair[1];
	return pair[0];
}

int test_connect(int fd, const struct sockaddr *address, socklen_t length)
{
	(void)fd;
	(void)address;
	(void)length;
	return 0;
}

int test_bind(int fd, const struct sockaddr *address, socklen_t length)
{
	(void)fd;
	(void)address;
	(void)length;
	return 0;
}

int test_listen(int fd, int backlog)
{
	(void)fd;
	(void)backlog;
	return 0;
}

int test_accept4(int fd, struct sockaddr *address, socklen_t *length, int flags)
{
	int pair[2];

	(void)fd;
	(void)address;
	(void)length;
	(void)flags;
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) < 0)
		return -1;
	last_socket_fd = pair[0];
	accept_peer = pair[1];
	return pair[0];
}

int test_setsockopt(int fd, int level, int optname, const void *optval,
		    socklen_t optlen)
{
	last_option_fd = fd;
	last_level = level;
	last_optname = optname;
	last_optlen = (int)optlen;
	last_optval_null = optval == NULL;
	if (level == SOL_RFCOMM && optname == RFCOMM_LM) {
		rfcomm_lm_bits = optval ? *(const uint32_t *)optval : 0;
		return 0;
	}
	if (level == SOL_BLUETOOTH && optname == BT_SECURITY) {
		++stock_calls;
		return 0;
	}
	if (level == 274 && optname == 0x4001) {
		++setter_calls;
		if (set_sock_error) {
			errno = set_sock_error;
			return -1;
		}
		return 0;
	}
	return 0;
}

int test_getsockopt(int fd, int level, int optname, void *optval,
		    socklen_t *optlen)
{
	(void)fd;
	(void)optlen;
	if (level == SOL_BLUETOOTH && optname == BT_SECURITY_ACCEPTED) {
		if (accepted_error) {
			errno = accepted_error;
			return -1;
		}
		*(uint8_t *)optval = fd == accepted_specific_fd ?
					     accepted_specific :
					     security_accepted;
		*optlen = 1;
		return 0;
	}
	if (level == SOL_SOCKET && optname == SO_ERROR) {
		*(int *)optval = 0;
		return 0;
	}
	if (level == SOL_RFCOMM && optname == RFCOMM_LM) {
		*(uint32_t *)optval = rfcomm_lm_bits;
		return 0;
	}
	if (level == SOL_RFCOMM && optname == RFCOMM_CONNINFO) {
		struct rfcomm_conninfo *info = optval;

		if (sock_error) {
			errno = sock_error;
			return -1;
		}
		info->hci_handle = acl_handle;
		return 0;
	}
	return -1;
}

int test_getsockname(int fd, struct sockaddr *address, socklen_t *length)
{
	struct sockaddr_rc *rc = (struct sockaddr_rc *)address;

	(void)fd;
	if (local_name_error) {
		errno = EIO;
		return -1;
	}
	memset(rc, 0, sizeof(*rc));
	rc->rc_family = AF_BLUETOOTH;
	rc->rc_channel = 1;
	rc->rc_bdaddr[0] = 0x60;
	rc->rc_bdaddr[1] = 0x50;
	rc->rc_bdaddr[2] = 0x40;
	rc->rc_bdaddr[3] = 0x30;
	rc->rc_bdaddr[4] = 0x20;
	rc->rc_bdaddr[5] = 0x10;
	*length = sizeof(*rc);
	return 0;
}

int test_getpeername(int fd, struct sockaddr *address, socklen_t *length)
{
	struct sockaddr_rc *rc = (struct sockaddr_rc *)address;

	(void)fd;
	if (peer_name_error) {
		errno = EIO;
		return -1;
	}
	memset(rc, 0, sizeof(*rc));
	rc->rc_family = AF_BLUETOOTH;
	rc->rc_channel = 1;
	rc->rc_bdaddr[0] = 0x55;
	rc->rc_bdaddr[1] = 0x44;
	rc->rc_bdaddr[2] = 0x33;
	rc->rc_bdaddr[3] = 0x22;
	rc->rc_bdaddr[4] = 0x11;
	rc->rc_bdaddr[5] = 0x00;
	if (blank_peer)
		memset(rc->rc_bdaddr, 0, sizeof(rc->rc_bdaddr));
	if (peer_name_change_at && ++peer_name_count == peer_name_change_at)
		rc->rc_bdaddr[0]++;
	*length = sizeof(*rc);
	return 0;
}

int fplinux_pm_acl_query(const uint8_t local[6], const uint8_t peer[6],
			 uint16_t *handle, uint32_t *bits, const char **phase)
{
	(void)local;
	(void)peer;
	if (handle)
		*handle = acl_handle;
	if (bits)
		*bits = acl_bits;
	if (phase)
		*phase = "test";
	return FPLINUX_PM_LINK_QUERY_PRESENT;
}

int midp_thread_wait(midpSignalType signal, int descriptor, void *result)
{
	++wait_calls;
	if (reentry) {
		reentry->waitingFor = signal;
		reentry->descriptor = descriptor;
		reentry->pResult = (intptr_t)result;
	}
	return 0;
}

void midp_thread_unblock(JVMSPI_ThreadID thread)
{
	(void)thread;
	++unblock_calls;
}

void *SNI_GetReentryData(int *size)
{
	if (size)
		*size = sizeof(struct test_reentry);
	return test_reentry_data;
}

void *SNI_AllocateReentryData(int size)
{
	(void)size;
	return reentry;
}

jint KNI_GetStringLength(jobject string)
{
	(void)string;
	return (jint)strlen(peer_text);
}

void KNI_GetStringRegion(jobject string, jint offset, jint length, jchar *out)
{
	(void)string;
	for (jint i = 0; i < length; ++i)
		out[i] = (jchar)(unsigned char)peer_text[offset + i];
}

#undef KNI_ThrowNew
void KNI_ThrowNew(const char *class_name, const char *message)
{
	(void)class_name;
	(void)message;
}

void test_kni_throw(const char *class_name, const char *message)
{
	(void)class_name;
	(void)message;
}

jobject test_kni_new_string(const char *text)
{
	(void)text;
	return (jobject)0;
}

void fplinux_pm_tls_free(struct fplinux_pm_tls *tls, bool notify)
{
	(void)tls;
	(void)notify;
}

enum fplinux_pm_bluetooth_transport_state
fplinux_pm_bluetooth_transport_state(void)
{
	return FPLINUX_PM_BLUETOOTH_TRANSPORT_READY;
}

bool fplinux_pm_bluetooth_local_address(char text[13])
{
	memcpy(text, "102030405060", 13);
	return true;
}

static void reset_live_counters(void)
{
	setter_calls = 0;
	stock_calls = 0;
	wait_calls = 0;
	set_sock_error = 0;
	if (reentry)
		reentry->status = 0;
}

static int connect_endpoint(void)
{
	test_int_params[1] = (jint)1;
	test_int_params[2] = 1;
	test_int_params[3] = 3;
	test_bool_params[4] = 0;
	acl_handle = 7;
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	rfcomm_lm_bits = RFCOMM_LM_AUTH | RFCOMM_LM_ENCRYPT;
	stock_calls = 0;
	{
		int id = Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_connect();

		if (id > 0) {
			connected_fd = last_socket_fd;
			peer_fd = last_socket_peer;
			test_int_params[1] = id;
		}
		return id;
	}
}

static int accept_endpoint(int *listener_out)
{
	int listener;

	test_int_params[1] = 3;
	acl_handle = 7;
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	rfcomm_lm_bits = RFCOMM_LM_AUTH | RFCOMM_LM_ENCRYPT;
	listener = Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_listen();
	if (listener <= 0)
		return 0;
	listener_peer = last_socket_peer;
	test_int_params[1] = listener;
	{
		int id = Java_com_sun_midp_io_j2me_btspp_NativeRfcomm_accept();

		if (id > 0) {
			connected_fd = last_socket_fd;
			peer_fd = accept_peer;
			test_int_params[1] = id;
		}
		*listener_out = listener;
		return id;
	}
}

static void close_endpoint(int id, int listener)
{
	fplinux_pm_network_close_endpoint(id);
	if (peer_fd >= 0) {
		close(peer_fd);
		peer_fd = -1;
	}
	if (listener) {
		fplinux_pm_network_close_endpoint(listener);
		if (listener_peer >= 0) {
			close(listener_peer);
			listener_peer = -1;
		}
	}
	fplinux_pm_l2cap_close_cleanup();
}

int main(void)
{
	struct test_reentry data;
	struct test_jvmspi_thread thread;
	int listener = 0;
	int id;
	int result;

	fplinux_pm_l2cap_close_init();
	memset(&data, 0, sizeof(data));
	reentry = &data;
	test_reentry_data = NULL;
	test_int_params[1] = 0;
	test_bool_params[2] = 0;

	/* Connect path attaches after the real connect completes. */
	id = connect_endpoint();
	ok(id > 0, "connect returns endpoint");
	ok(stock_calls > 0, "connect keeps open-time security");
	reset_live_counters();
	acl_bits = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(0, result, "connect live pending");
	eq(1, setter_calls, "connect live one setter");
	eq(1, wait_calls, "connect live one wait");
	eq(274, last_level, "connect option level");
	eq(0x4001, last_optname, "connect option name");
	eq(connected_fd, last_option_fd, "connect option uses connected fd");
	eq(0, last_optlen, "connect option length");
	ok(last_optval_null, "connect option takes no value");
	eq(0, stock_calls, "connect live no stock fallback");
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	thread.thread_id = (void *)1;
	thread.reentry_data = &data;
	thread.reentry_data_size = sizeof(data);
	unblock_calls = 0;
	ok(fplinux_pm_network_check_events(&thread, 1), "connect pump wakes");
	eq(1, unblock_calls, "connect pump unblocks");
	test_reentry_data = &data;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_OK, result, "connect exact ACL success");
	test_reentry_data = NULL;
	close_endpoint(id, 0);

	/* Accept path attaches after the real listener/accept completes. */
	id = accept_endpoint(&listener);
	ok(id > 0, "accept returns endpoint");
	ok(listener > 0, "listen returns endpoint");
	ok(stock_calls > 0, "listen keeps open-time security");
	reset_live_counters();
	acl_bits = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(0, result, "accept live pending");
	eq(1, setter_calls, "accept live one setter");
	eq(1, wait_calls, "accept live one wait");
	eq(274, last_level, "accept option level");
	eq(0x4001, last_optname, "accept option name");
	eq(connected_fd, last_option_fd, "accept option uses accepted fd");
	eq(0, last_optlen, "accept option length");
	ok(last_optval_null, "accept option takes no value");
	eq(0, stock_calls, "accept live no stock fallback");
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	unblock_calls = 0;
	ok(fplinux_pm_network_check_events(&thread, 1), "accept pump wakes");
	eq(1, unblock_calls, "accept pump unblocks");
	test_reentry_data = &data;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_OK, result, "accept exact ACL success");
	test_reentry_data = NULL;
	close_endpoint(id, listener);

	/* Changed handle after a real connect is still failure. */
	id = connect_endpoint();
	ok(id > 0, "handle-change connect");
	reset_live_counters();
	acl_bits = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(0, result, "handle-change pending");
	eq(1, setter_calls, "handle-change one setter");
	acl_handle = 8;
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	data.status = 0;
	test_reentry_data = &data;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_FAILED, result, "changed handle is not success");
	test_reentry_data = NULL;
	acl_handle = 7;
	close_endpoint(id, 0);

	/* Missing kernel option through a real connect. */
	id = connect_endpoint();
	ok(id > 0, "unsupported connect");
	reset_live_counters();
	acl_bits = 0;
	set_sock_error = ENOPROTOOPT;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_UNSUPPORTED, result, "ENOPROTOOPT unsupported");
	eq(1, setter_calls, "ENOPROTOOPT one attempt");
	eq(0, wait_calls, "ENOPROTOOPT no wait");
	eq(0, stock_calls, "ENOPROTOOPT no stock fallback");
	{
		char sent = 'N';
		char received = 0;

		eq(1, (int)send(connected_fd, &sent, 1, MSG_NOSIGNAL),
		   "ENOPROTOOPT fd sendable");
		eq(1, (int)recv(peer_fd, &received, 1, 0),
		   "ENOPROTOOPT peer receive");
		ok(received == sent, "ENOPROTOOPT data intact");
	}
	set_sock_error = 0;
	close_endpoint(id, 0);

	/* Kernel refusal through a real connect. */
	id = connect_endpoint();
	ok(id > 0, "refusal connect");
	reset_live_counters();
	acl_bits = 0;
	set_sock_error = EOPNOTSUPP;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_FAILED, result, "EOPNOTSUPP refused");
	eq(1, setter_calls, "EOPNOTSUPP one attempt");
	eq(0, wait_calls, "EOPNOTSUPP no wait");
	eq(0, stock_calls, "EOPNOTSUPP no stock fallback");
	set_sock_error = 0;
	close_endpoint(id, 0);

	/* Timeout keeps the same endpoint/fd and real I/O. */
	fake_now = 1000;
	id = connect_endpoint();
	ok(id > 0, "timeout connect");
	reset_live_counters();
	acl_bits = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(0, result, "timeout pending");
	fake_now = 20000;
	unblock_calls = 0;
	ok(fplinux_pm_network_check_events(&thread, 1), "timeout pump wakes");
	eq(ETIMEDOUT, data.status, "timeout pump status");
	test_reentry_data = &data;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_TIMEOUT, result, "timeout result");
	test_reentry_data = NULL;
	{
		struct fplinux_pm_endpoint *endpoint =
			fplinux_pm_endpoint_get(id);
		char sent = 'T';
		char received = 0;

		ok(endpoint != NULL, "timeout keeps endpoint");
		eq(connected_fd, endpoint ? endpoint->fd : -1,
		   "timeout keeps fd");
		eq(1, (int)send(connected_fd, &sent, 1, MSG_NOSIGNAL),
		   "timeout fd sendable");
		eq(1, (int)recv(peer_fd, &received, 1, 0),
		   "timeout peer receive");
		ok(received == sent, "timeout data intact");
	}
	close_endpoint(id, 0);

	/* Both attachment paths reject transient ENC without kernel acceptance. */
	for (int server = 0; server < 2; server++) {
		listener = 0;
		id = server ? accept_endpoint(&listener) : connect_endpoint();
		ok(id > 0, server ? "encrypt accept" : "encrypt connect");
		reset_live_counters();
		acl_bits = FPLINUX_PM_LINK_ACL_AUTH |
			   FPLINUX_PM_LINK_ACL_ENCRYPT;
		security_accepted = 0;
		test_bool_params[2] = 1;
		result =
			Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
		eq(0, result, "transient ENC remains pending");
		eq(1, setter_calls, "transient ENC requested upgrade");
		data.status = 0;
		test_reentry_data = &data;
		result =
			Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
		eq(FPLINUX_PM_LINK_FAILED, result, "unaccepted ENC rejected");
		test_reentry_data = NULL;
		security_accepted = 1;
		result =
			Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
		eq(FPLINUX_PM_LINK_ALREADY, result,
		   "accepted exact ACL succeeds");
		close_endpoint(id, listener);
	}

	id = connect_endpoint();
	ok(id > 0, "getter RFCOMM connect");
	reset_live_counters();
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	security_accepted = 0;
	eq(0, fplinux_pm_network_peer_encrypted("102030405060", "001122334455"),
	   "retained fd blocks address fallback while pending");
	eq(-1,
	   fplinux_pm_network_peer_encrypted("102030405060", "001122334456"),
	   "unrelated peer permits external query");
	eq(-1,
	   fplinux_pm_network_peer_encrypted("102030405061", "001122334455"),
	   "other controller does not match");
	peer_name_error = true;
	eq(0, fplinux_pm_network_peer_encrypted("102030405060", "001122334456"),
	   "unknown peer identity blocks external fallback");
	peer_name_error = false;
	blank_peer = true;
	eq(0, fplinux_pm_network_peer_encrypted("102030405060", "001122334456"),
	   "wildcard peer identity blocks external fallback");
	blank_peer = false;
	local_name_error = true;
	eq(0, fplinux_pm_network_peer_encrypted("102030405060", "001122334456"),
	   "unknown local identity blocks external fallback");
	local_name_error = false;
	eq(0, Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
	   "getter rejects pending acceptance");
	security_accepted = 1;
	eq(1, fplinux_pm_network_peer_encrypted("102030405060", "001122334455"),
	   "retained exact protected endpoint succeeds");
	peer_name_count = 0;
	peer_name_change_at = 4;
	eq(0, fplinux_pm_network_peer_encrypted("102030405060", "001122334455"),
	   "identity change after acceptance is not success");
	peer_name_change_at = 0;
	eq(1, Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
	   "getter accepts exact protected RFCOMM");
	accepted_error = ENOPROTOOPT;
	eq(1, Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
	   "getter permits old kernel exact RFCOMM");
	accepted_error = EIO;
	eq(0, Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
	   "getter rejects acceptance error");
	eq(0, setter_calls, "getter sends no upgrade");
	accepted_error = 0;
	close_endpoint(id, 0);
	eq(-1,
	   fplinux_pm_network_peer_encrypted("102030405060", "001122334455"),
	   "native close restores external lookup");
	eq(0, Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypted0(),
	   "getter rejects closed RFCOMM");

	/* Both fds have the same ACL; acceptance is read from each fd. */
	{
		int first = connect_endpoint();
		int first_fd = connected_fd;
		int first_peer = peer_fd;
		int second = connect_endpoint();
		int second_fd = connected_fd;
		int second_peer = peer_fd;

		ok(first > 0 && second > 0 && first_fd != second_fd,
		   "two distinct native endpoints");
		acl_bits = FPLINUX_PM_LINK_ACL_AUTH |
			   FPLINUX_PM_LINK_ACL_ENCRYPT;
		security_accepted = 0;
		accepted_specific_fd = first_fd;
		accepted_specific = 1;
		eq(1,
		   fplinux_pm_network_peer_encrypted("102030405060",
						     "001122334455"),
		   "first fd accepted while second is pending");
		accepted_specific_fd = second_fd;
		eq(1,
		   fplinux_pm_network_peer_encrypted("102030405060",
						     "001122334455"),
		   "second fd accepted while first is pending");
		accepted_specific = 0;
		eq(0,
		   fplinux_pm_network_peer_encrypted("102030405060",
						     "001122334455"),
		   "both fds pending are not confirmed");
		accepted_specific_fd = -1;
		peer_fd = first_peer;
		close_endpoint(first, 0);
		peer_fd = second_peer;
		close_endpoint(second, 0);
	}

	printf("RFCOMM-LIVE-TESTS pass=%d fail=%d\n", passed, failed);
	return failed ? 1 : 0;
}
