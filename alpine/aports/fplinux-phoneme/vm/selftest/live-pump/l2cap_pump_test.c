/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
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
#include "fplinux-pm-l2cap.h"
#include "fplinux-pm-link-state.h"
#include "fplinux-pm-link.h"
#include "l2cap_transport.h"
#include "l2cap_uapi.h"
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

int Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect(void);
void Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close(void);
int Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0(void);
int Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0(void);

struct test_jvmspi_thread {
	void *thread_id;
	void *reentry_data;
	int reentry_data_size;
};
#define JVMSPI_ThreadID void *

bool fplinux_pm_network_check_events(struct test_jvmspi_thread *threads,
				     int count);
bool fplinux_pm_endpoint_prepare_wait(void);
struct fplinux_pm_endpoint *fplinux_pm_endpoint_get(int id);

static int passed;
static int failed;
static int wait_calls;
static int unblock_calls;
static int setter_calls;
static uint16_t acl_handle = 7;
static uint32_t acl_bits;
static int handle_override = -1;
static int sock_error;
static int set_sock_error;
static int stock_calls;
static int last_level;
static int last_optname;
static int last_option_fd;
static socklen_t last_optlen;
static bool last_optval_null;
static struct test_reentry *reentry;
static uint64_t fake_now = 1000;
static uint64_t read_advance;
static uint32_t read_bits;
static int read_advance_after;
static int conninfo_reads;
static int peer_fd = -1;
static int connected_fd = -1;
static uint8_t security_accepted = 1;
static bool address_text_error;
static char peer_text[32] = "001122334455";

static void ok(int condition, const char *name)
{
	if (condition)
		++passed;
	else {
		++failed;
		printf("L2CAP-PUMP FAIL %s\n", name);
	}
}

static void eq(int expected, int actual, const char *name)
{
	if (expected == actual)
		++passed;
	else {
		++failed;
		printf("L2CAP-PUMP FAIL %s expected=%d actual=%d\n", name,
		       expected, actual);
	}
}

int test_getsockopt(int fd, int level, int optname, void *optval,
		    socklen_t *optlen)
{
	struct l2cap_conninfo *info = optval;
	(void)fd;
	(void)optlen;
	if (level == SOL_BLUETOOTH && optname == BT_SECURITY_ACCEPTED) {
		*(uint8_t *)optval = security_accepted;
		*optlen = 1;
		return 0;
	}
	if (level == SOL_L2CAP && optname == L2CAP_CONNINFO) {
		if (sock_error) {
			errno = sock_error;
			return -1;
		}
		++conninfo_reads;
		info->hci_handle = acl_handle;
		/* Controlled clock: the read itself can cross the deadline. */
		if (read_advance_after &&
		    conninfo_reads == read_advance_after) {
			if (read_advance)
				fake_now = read_advance;
			if (read_bits)
				acl_bits = read_bits;
		}
		return 0;
	}
	return -1;
}

int fplinux_pm_acl_query(const uint8_t local[6], const uint8_t peer[6],
			 uint16_t *handle, uint32_t *bits, const char **phase)
{
	(void)local;
	(void)peer;
	if (handle)
		*handle = handle_override >= 0 ? (uint16_t)handle_override :
						 acl_handle;
	if (bits)
		*bits = acl_bits;
	if (phase)
		*phase = "ok";
	return FPLINUX_PM_LINK_QUERY_PRESENT;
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
		++setter_calls;
		if (set_sock_error) {
			errno = set_sock_error;
			return -1;
		}
		return 0;
	}
	if (level == SOL_BLUETOOTH && optname == BT_SECURITY)
		++stock_calls;
	return 0;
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

void fplinux_pm_tls_free(struct fplinux_pm_tls *tls, bool notify)
{
	(void)tls;
	(void)notify;
}

int test_clock_gettime(clockid_t id, struct timespec *time)
{
	(void)id;
	time->tv_sec = (time_t)(fake_now / 1000);
	time->tv_nsec = (long)((fake_now % 1000) * 1000000);
	return 0;
}

static int make_pair(int *local, int *remote)
{
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) < 0)
		return -1;
	*local = pair[0];
	*remote = pair[1];
	return 0;
}

int l2cap_connect_begin(const struct l2cap_request *request,
			struct l2cap_connect_state *state)
{
	(void)request;
	memset(state, 0, sizeof(*state));
	if (make_pair(&state->fd, &peer_fd) < 0)
		return L2CAP_ERR_IO;
	connected_fd = state->fd;
	return L2CAP_OK;
}

int l2cap_connect_finish(struct l2cap_connect_state *state, int timeout_ms,
			 struct l2cap_endpoint *out)
{
	(void)timeout_ms;
	memset(out, 0, sizeof(*out));
	out->fd = state->fd;
	out->rx_mtu = 100;
	out->tx_mtu = 200;
	out->tx_cap = 200;
	out->mode = L2CAP_MODE_ERTM_ONLY;
	out->requested_mode = L2CAP_MODE_ERTM_ONLY;
	state->fd = -1;
	return L2CAP_OK;
}

void l2cap_connect_abort(struct l2cap_connect_state *state)
{
	if (state->fd >= 0)
		close(state->fd);
}

int l2cap_listen(const struct l2cap_request *request,
		 struct l2cap_endpoint *out)
{
	(void)request;
	(void)out;
	return L2CAP_ERR_UNSUPPORTED;
}

int l2cap_accept(const struct l2cap_endpoint *listener,
		 const char *expected_peer, int timeout_ms, int cancel_fd,
		 struct l2cap_endpoint *out)
{
	(void)listener;
	(void)expected_peer;
	(void)timeout_ms;
	(void)cancel_fd;
	(void)out;
	return L2CAP_ERR_UNSUPPORTED;
}

int l2cap_send_once(int fd, const void *buffer, size_t length, uint16_t cap,
		    size_t *sent_out)
{
	(void)fd;
	(void)buffer;
	*sent_out = length < cap ? length : cap;
	return L2CAP_OK;
}

int l2cap_recv_once(int fd, void *buffer, size_t length,
		    struct l2cap_recv_result *result)
{
	(void)fd;
	(void)buffer;
	(void)length;
	memset(result, 0, sizeof(*result));
	return L2CAP_ERR_AGAIN;
}

int l2cap_ready(int fd, int *ready, bool *eor)
{
	(void)fd;
	*ready = 0;
	if (eor)
		*eor = false;
	return L2CAP_OK;
}

int l2cap_close(int fd)
{
	return close(fd);
}

int l2cap_address_text(const uint8_t address[6], char text[13])
{
	(void)address;
	if (address_text_error)
		return L2CAP_ERR_INVALID;
	memcpy(text, "001122334455", 13);
	return L2CAP_OK;
}

const char *l2cap_error_name(int error)
{
	(void)error;
	return "test";
}

enum fplinux_pm_bluetooth_transport_state
fplinux_pm_bluetooth_transport_state(void)
{
	return FPLINUX_PM_BLUETOOTH_TRANSPORT_READY;
}

int main(void)
{
	struct test_reentry data;
	struct test_jvmspi_thread thread;
	struct fplinux_pm_endpoint *timeout_endpoint;
	int id;
	int result;

	fplinux_pm_l2cap_close_init();
	memset(&data, 0, sizeof(data));
	reentry = &data;
	test_reentry_data = NULL;
	test_int_params[1] = 0;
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
	id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	ok(id > 0, "connect");
	test_int_params[1] = id;

	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	security_accepted = 0;
	eq(0, fplinux_pm_network_peer_encrypted("001122334455", "001122334455"),
	   "retained L2CAP pending blocks fallback");
	eq(-1,
	   fplinux_pm_network_peer_encrypted("001122334455", "001122334456"),
	   "unrelated L2CAP peer permits external query");
	address_text_error = true;
	eq(0, fplinux_pm_network_peer_encrypted("001122334455", "001122334456"),
	   "unknown L2CAP identity blocks fallback");
	address_text_error = false;
	security_accepted = 1;
	eq(1, fplinux_pm_network_peer_encrypted("001122334455", "001122334455"),
	   "confirmed L2CAP endpoint succeeds");

	/* Start with matching ACL, no bits: one setter and one real wait. */
	acl_handle = 7;
	handle_override = -1;
	acl_bits = 0;
	setter_calls = 0;
	wait_calls = 0;
	{
		char fill[4096];
		memset(fill, 0x5a, sizeof(fill));
		while (send(connected_fd, fill, sizeof(fill), MSG_DONTWAIT) > 0)
			;
		ok(errno == EAGAIN || errno == EWOULDBLOCK,
		   "send buffer full before upgrade");
	}
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(0, result, "pending result");
	eq(1, setter_calls, "one setter");
	eq(1, wait_calls, "one wait");
	eq(274, last_level, "live option level");
	eq(0x4001, last_optname, "live option name");
	eq(connected_fd, last_option_fd, "live option uses connected fd");
	eq(0, (int)last_optlen, "live option length");
	ok(last_optval_null, "live option takes no value");
	eq(0, stock_calls, "no stock BT_SECURITY fallback");

	/* Real pump: exact bits, no POLLOUT. */
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	thread.thread_id = (void *)1;
	thread.reentry_data = &data;
	thread.reentry_data_size = sizeof(data);
	unblock_calls = 0;
	ok(fplinux_pm_network_check_events(&thread, 1), "pump ready");
	eq(1, unblock_calls, "pump unblocks");
	eq(0, data.status, "pump status");
	test_reentry_data = &data;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_OK, result, "KNI complete after pump");
	eq(1, setter_calls, "pump success no second setter");

	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	close(peer_fd);
	fplinux_pm_l2cap_close_cleanup();

	/* One encrypt call waits through accepted 0 -> 1. Reentry must
	 * recheck after wake, not trust the earlier pump observation. */
	for (int revoked = 0; revoked < 2; revoked++) {
		test_reentry_data = NULL;
		memset(&data, 0, sizeof(data));
		test_int_params[1] = 0;
		fake_now = 1000;
		acl_bits = 0;
		security_accepted = 0;
		id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
		ok(id > 0, "acceptance transition connect");
		test_int_params[1] = id;
		test_bool_params[2] = 1;
		setter_calls = 0;
		result =
			Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
		eq(0, result, "acceptance transition pending");
		eq(1, setter_calls, "acceptance transition one request");
		acl_bits = FPLINUX_PM_LINK_ACL_AUTH |
			   FPLINUX_PM_LINK_ACL_ENCRYPT;
		unblock_calls = 0;
		ok(!fplinux_pm_network_check_events(&thread, 1),
		   "ENC without acceptance does not wake");
		eq(0, unblock_calls, "no unaccepted wake");
		security_accepted = 1;
		ok(fplinux_pm_network_check_events(&thread, 1),
		   "acceptance wakes real pump");
		eq(1, unblock_calls, "accepted wake once");
		if (revoked)
			security_accepted = 0;
		test_reentry_data = &data;
		result =
			Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
		eq(revoked ? FPLINUX_PM_LINK_FAILED : FPLINUX_PM_LINK_OK,
		   result,
		   revoked ? "revoked after wake fails" :
			     "accepted after wake succeeds");
		test_reentry_data = NULL;
		Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
		close(peer_fd);
		fplinux_pm_l2cap_close_cleanup();
	}
	security_accepted = 1;
	test_bool_params[2] = 0;

	/* EPIPE from the real pump: peer closes while security is pending. */
	test_reentry_data = NULL;
	test_int_params[1] = 0;
	id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	ok(id > 0, "EPIPE connect");
	test_int_params[1] = id;
	acl_handle = 7;
	handle_override = -1;
	acl_bits = 0;
	setter_calls = 0;
	wait_calls = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(0, result, "EPIPE pending");
	eq(1, setter_calls, "EPIPE one setter");
	eq(1, wait_calls, "EPIPE one wait");
	close(peer_fd);
	unblock_calls = 0;
	ok(fplinux_pm_network_check_events(&thread, 1), "EPIPE pump wakes");
	eq(EPIPE, data.status, "EPIPE status");
	/* Make the ACL itself satisfied: only the pump status can prevent a
	 * false success on this reentry. */
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	test_reentry_data = &data;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_FAILED, result, "EPIPE is not success");
	test_reentry_data = NULL;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	fplinux_pm_l2cap_close_cleanup();

	/* Readiness before the deadline, KNI reentry delayed past it. */
	fake_now = 1000;
	test_int_params[1] = 0;
	id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	ok(id > 0, "delayed reentry connect");
	test_int_params[1] = id;
	acl_handle = 7;
	handle_override = -1;
	acl_bits = 0;
	setter_calls = 0;
	wait_calls = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(0, result, "delayed reentry pending");
	eq(1, setter_calls, "delayed reentry one setter");
	eq(1, wait_calls, "delayed reentry one wait");
	fake_now = 15000;
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	unblock_calls = 0;
	ok(fplinux_pm_network_check_events(&thread, 1),
	   "delayed reentry pump ready before deadline");
	eq(1, unblock_calls, "delayed reentry unblocks");
	fake_now = 20000;
	test_reentry_data = &data;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_OK, result,
	   "ready before deadline survives delayed reentry");
	test_reentry_data = NULL;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	fplinux_pm_l2cap_close_cleanup();

	/* The controlled clock crosses the deadline during the exact read on
	 * the fast path: security_ready must judge the deadline after the read
	 * and start_security must report TIMEOUT, without a wait. */
	fake_now = 1000;
	test_int_params[1] = 0;
	id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	ok(id > 0, "read-crosses-deadline connect");
	conninfo_reads = 0;
	read_advance_after = 2; /* pre-read, then security_ready read */
	read_advance = 16000;
	test_int_params[1] = id;
	acl_handle = 7;
	handle_override = -1;
	acl_bits = 0;
	read_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	setter_calls = 0;
	wait_calls = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_TIMEOUT, result,
	   "deadline crossed during read is timeout");
	eq(1, setter_calls, "read-crosses-deadline one setter");
	eq(0, wait_calls, "read-crosses-deadline no wait");
	read_advance = 0;
	read_bits = 0;
	read_advance_after = 0;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	fplinux_pm_l2cap_close_cleanup();

	/* Pump path: the clock crosses the deadline during the exact read.
	 * The first pass must not report success; the next pass reports
	 * ETIMEDOUT once the deadline is visible before the read. */
	fake_now = 1000;
	test_int_params[1] = 0;
	id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	ok(id > 0, "pump-read-crosses-deadline connect");
	test_int_params[1] = id;
	acl_handle = 7;
	handle_override = -1;
	acl_bits = 0;
	setter_calls = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(0, result, "pump-read-crosses-deadline pending");
	eq(1, setter_calls, "pump-read-crosses-deadline one setter");
	conninfo_reads = 0;
	read_advance_after = 1;
	read_advance = 16000;
	read_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	unblock_calls = 0;
	ok(!fplinux_pm_network_check_events(&thread, 1),
	   "read crossing deadline is not ready");
	eq(0, unblock_calls, "read crossing deadline does not unblock");
	read_advance = 0;
	read_bits = 0;
	read_advance_after = 0;
	unblock_calls = 0;
	ok(fplinux_pm_network_check_events(&thread, 1),
	   "next pump pass reports timeout");
	eq(1, unblock_calls, "timeout next pass unblocks");
	eq(ETIMEDOUT, data.status, "timeout after crossing during read");
	test_reentry_data = &data;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_TIMEOUT, result,
	   "read crossing deadline is never success");
	test_reentry_data = NULL;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	fplinux_pm_l2cap_close_cleanup();

	/* Timeout through pump, without claiming kernel cancellation. */
	fake_now = 1000;
	test_int_params[1] = 0;
	id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	ok(id > 0, "timeout connect");
	timeout_endpoint = fplinux_pm_endpoint_get(id);
	ok(timeout_endpoint != NULL, "timeout endpoint exists before wait");
	test_int_params[1] = id;
	acl_handle = 7;
	handle_override = -1;
	acl_bits = 0;
	setter_calls = 0;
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
	eq(FPLINUX_PM_LINK_TIMEOUT, result, "timeout through pump false");
	test_reentry_data = NULL;
	/* A timeout is not an implicit close: the endpoint and fd stay alive
	 * and usable until the owner calls close explicitly. */
	{
		struct fplinux_pm_endpoint *endpoint =
			fplinux_pm_endpoint_get(id);
		char sent = 'T';
		char received = 0;

		ok(endpoint != NULL, "timeout keeps endpoint");
		ok(endpoint == timeout_endpoint, "timeout keeps same endpoint");
		eq(connected_fd, endpoint ? endpoint->fd : -1,
		   "timeout keeps same fd");
		eq(1, (int)send(connected_fd, &sent, 1, MSG_NOSIGNAL),
		   "timeout fd still sendable");
		eq(1, (int)recv(peer_fd, &received, 1, 0),
		   "timeout peer receives after timeout");
		ok(received == sent, "timeout forward data intact");
		sent = 'U';
		eq(1, (int)send(peer_fd, &sent, 1, MSG_NOSIGNAL),
		   "timeout peer still sendable");
		eq(1, (int)recv(connected_fd, &received, 1, 0),
		   "timeout fd receives after timeout");
		ok(received == sent, "timeout reverse data intact");
	}
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	fplinux_pm_l2cap_close_cleanup();

	/* Kernel without BT_SECURITY_UPGRADE: explicit unsupported result,
	 * no wait, no stock fallback and the live socket still works. */
	fake_now = 1000;
	test_int_params[1] = 0;
	id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	ok(id > 0, "unsupported connect");
	test_int_params[1] = id;
	acl_bits = 0;
	setter_calls = 0;
	wait_calls = 0;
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
		   "ENOPROTOOPT keeps fd sendable");
		eq(1, (int)recv(peer_fd, &received, 1, 0),
		   "ENOPROTOOPT peer receives");
		ok(received == sent, "ENOPROTOOPT data intact");
	}
	set_sock_error = 0;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	fplinux_pm_l2cap_close_cleanup();

	/* Kernel refusal: failure, no wait, no stock fallback, fd preserved. */
	fake_now = 1000;
	test_int_params[1] = 0;
	id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	ok(id > 0, "refused connect");
	test_int_params[1] = id;
	acl_bits = 0;
	setter_calls = 0;
	wait_calls = 0;
	set_sock_error = EOPNOTSUPP;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_FAILED, result, "EOPNOTSUPP refused");
	eq(1, setter_calls, "EOPNOTSUPP one attempt");
	eq(0, wait_calls, "EOPNOTSUPP no wait");
	eq(0, stock_calls, "EOPNOTSUPP no stock fallback");
	{
		char sent = 'R';
		char received = 0;

		eq(1, (int)send(connected_fd, &sent, 1, MSG_NOSIGNAL),
		   "refusal keeps fd sendable");
		eq(1, (int)recv(peer_fd, &received, 1, 0),
		   "refusal peer receives");
		ok(received == sent, "refusal data intact");
	}
	set_sock_error = 0;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	fplinux_pm_l2cap_close_cleanup();

	/* Close/cancel through pump. */
	test_int_params[1] = 0;
	id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	ok(id > 0, "cancel connect");
	test_int_params[1] = id;
	acl_bits = 0;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(0, result, "cancel pending");
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	unblock_calls = 0;
	ok(fplinux_pm_network_check_events(&thread, 1), "cancel pump wakes");
	eq(ECANCELED, data.status, "cancel pump status");
	test_reentry_data = &data;
	result =
		Java_org_fplinux_phoneme_bluetooth_LinkSecurity_authenticate0();
	eq(FPLINUX_PM_LINK_CANCELLED, result, "cancel through pump");
	test_reentry_data = NULL;
	fplinux_pm_l2cap_close_cleanup();

	/* EPIPE while AUTH is already present, encrypt still missing. */
	fake_now = 1000;
	test_int_params[1] = 0;
	id = Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_connect();
	ok(id > 0, "EPIPE-auth connect");
	test_int_params[1] = id;
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH;
	test_bool_params[2] = 1;
	setter_calls = 0;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	eq(0, result, "EPIPE-auth pending");
	eq(1, setter_calls, "EPIPE-auth one setter");
	close(peer_fd);
	unblock_calls = 0;
	ok(fplinux_pm_network_check_events(&thread, 1),
	   "EPIPE-auth pump wakes");
	eq(EPIPE, data.status, "EPIPE-auth pump status");
	acl_bits = FPLINUX_PM_LINK_ACL_AUTH | FPLINUX_PM_LINK_ACL_ENCRYPT;
	test_reentry_data = &data;
	result = Java_org_fplinux_phoneme_bluetooth_LinkSecurity_encrypt0();
	eq(FPLINUX_PM_LINK_FAILED, result, "EPIPE with AUTH is not success");
	test_reentry_data = NULL;
	Java_com_sun_midp_io_j2me_btl2cap_NativeL2cap_close();
	fplinux_pm_l2cap_close_cleanup();

	printf("L2CAP-PUMP-TESTS pass=%d fail=%d\n", passed, failed);
	return failed ? 1 : 0;
}
