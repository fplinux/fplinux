/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Separately linked product transport test for l2cap_connect_begin() and
 * l2cap_connect_finish().  The transport is linked, not included, so the
 * public begin/finish boundary is exercised exactly as the KNI uses it.
 *
 * Wrapped syscalls provide a fake BR/EDR socket.  The wire result is served
 * only through the read-only 0x4003 query.  The diagnostic errno must remain
 * the original SO_ERROR/connect() errno even when the option query changes
 * errno (successful query sets ENOENT in this harness on purpose).
 */
#define _GNU_SOURCE

#include "l2cap_transport.h"
#include "l2cap_uapi.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define REFUSAL_BT_OPTION 0x4003
#define REFUSAL_CR_BAD_PSM 0x0002
#define REFUSAL_CR_SEC_BLOCK 0x0003
#define REFUSAL_CR_NO_MEM 0x0004
#define REFUSAL_ERR_NO_RESOURCES (-17)

enum option_mode {
	OPTION_VALID,
	OPTION_ENOENT,
	OPTION_ENOPROTOOPT,
};

static int passed;
static int failed;
static int fake_so_error;
static int fake_connect_errno;
static int fake_local_psm = 0x1003;
static enum option_mode fake_option_mode;
static uint16_t fake_wire;
static int last_connect_fd = -1;
static int last_option_fd = -1;
static int last_option_used;
static int option_fd_open;

int __real_socket(int domain, int type, int protocol);
int __real_close(int fd);

int __wrap_socket(int domain, int type, int protocol)
{
	(void)domain;
	(void)type;
	(void)protocol;
	return __real_socket(AF_UNIX, SOCK_STREAM, 0);
}

int __wrap_connect(int fd, const struct sockaddr *address, socklen_t length)
{
	(void)address;
	(void)length;
	last_connect_fd = fd;
	if (fake_connect_errno) {
		errno = fake_connect_errno;
		return -1;
	}
	return 0;
}

int __wrap_setsockopt(int fd, int level, int optname, const void *optval,
		      socklen_t optlen)
{
	(void)fd;
	(void)level;
	(void)optname;
	(void)optval;
	(void)optlen;
	return 0;
}

int __wrap_getsockopt(int fd, int level, int optname, void *optval,
		      socklen_t *optlen)
{
	(void)fd;
	if (level == SOL_L2CAP && optname == L2CAP_LM) {
		uint32_t value = 0;

		if (!optval || !optlen || *optlen < sizeof(value)) {
			errno = EINVAL;
			return -1;
		}
		memcpy(optval, &value, sizeof(value));
		*optlen = sizeof(value);
		return 0;
	}
	if (level == SOL_L2CAP && optname == L2CAP_OPTIONS) {
		struct l2cap_options options;

		if (!optval || !optlen || *optlen < sizeof(options)) {
			errno = EINVAL;
			return -1;
		}
		memset(&options, 0, sizeof(options));
		options.imtu = 672;
		options.omtu = 672;
		options.mode = L2CAP_MODE_BASIC;
		memcpy(optval, &options, sizeof(options));
		*optlen = sizeof(options);
		return 0;
	}
	if (level == SOL_L2CAP && optname == L2CAP_CONNINFO) {
		struct l2cap_conninfo info;

		if (!optval || !optlen || *optlen < sizeof(info)) {
			errno = EINVAL;
			return -1;
		}
		memset(&info, 0, sizeof(info));
		memcpy(optval, &info, sizeof(info));
		*optlen = sizeof(info);
		return 0;
	}
	if (level == SOL_SOCKET && optname == SO_ERROR) {
		if (!optval || !optlen || *optlen < sizeof(int)) {
			errno = EINVAL;
			return -1;
		}
		*(int *)optval = fake_so_error;
		*optlen = sizeof(int);
		return 0;
	}
	if (level == SOL_BLUETOOTH && optname == REFUSAL_BT_OPTION) {
		last_option_used = 1;
		last_option_fd = fd;
		option_fd_open = fcntl(fd, F_GETFD) >= 0;
		if (!optval || !optlen || *optlen < sizeof(fake_wire)) {
			errno = EINVAL;
			return -1;
		}
		if (fake_option_mode == OPTION_ENOENT) {
			errno = ENOENT;
			return -1;
		}
		if (fake_option_mode == OPTION_ENOPROTOOPT) {
			errno = ENOPROTOOPT;
			return -1;
		}
		memcpy(optval, &fake_wire, sizeof(fake_wire));
		*optlen = sizeof(fake_wire);
		/* The caller must not use this errno for the diagnostic. */
		errno = ENOENT;
		return 0;
	}
	errno = ENOPROTOOPT;
	return -1;
}

int __wrap_bind(int fd, const struct sockaddr *address, socklen_t length)
{
	(void)fd;
	(void)address;
	(void)length;
	return 0;
}

int __wrap_listen(int fd, int backlog)
{
	(void)fd;
	(void)backlog;
	return 0;
}

int __wrap_getsockname(int fd, struct sockaddr *address, socklen_t *length)
{
	struct sockaddr_l2 *local = (struct sockaddr_l2 *)address;

	(void)fd;
	if (!address || !length || *length < sizeof(*local)) {
		errno = EINVAL;
		return -1;
	}
	memset(local, 0, sizeof(*local));
	local->l2_family = AF_BLUETOOTH;
	local->l2_psm = fake_local_psm;
	*length = sizeof(*local);
	return 0;
}

int __wrap_poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
	(void)timeout;
	if (nfds == 0)
		return 0;
	fds[0].revents = POLLOUT;
	return 1;
}

int __wrap_close(int fd)
{
	return __real_close(fd);
}

static void check(int condition, const char *what)
{
	++passed;
	if (condition)
		return;
	++failed;
	printf("FAIL: %s\n", what);
}

static void reset_fakes(void)
{
	fake_so_error = 0;
	fake_connect_errno = 0;
	fake_local_psm = 0x1003;
	fake_option_mode = OPTION_VALID;
	fake_wire = 0;
	last_connect_fd = -1;
	last_option_fd = -1;
	last_option_used = 0;
	option_fd_open = 0;
}

static struct l2cap_request client_request(void)
{
	struct l2cap_request request;

	memset(&request, 0, sizeof(request));
	request.peer_address = "001122334455";
	request.psm = 0x1001;
	request.mode = L2CAP_MODE_ERTM_ONLY;
	request.timeout_ms = 0;
	request.cancel_fd = -1;
	return request;
}

static void check_wire(const char *name, int connect_errno, int so_error,
		       uint16_t wire, enum option_mode mode, int expected)
{
	struct l2cap_request request = client_request();
	struct l2cap_connect_state state;
	struct l2cap_endpoint endpoint;
	int result;

	reset_fakes();
	fake_connect_errno = connect_errno;
	fake_so_error = so_error;
	fake_option_mode = mode;
	fake_wire = wire;
	result = l2cap_connect_begin(&request, &state);
	check(result == L2CAP_OK, name);
	if (result != L2CAP_OK)
		return;
	result = l2cap_connect_finish(&state, 0, &endpoint);
	check(result == expected, name);
	check(state.diag.phase != NULL &&
		      strcmp(state.diag.phase, "so-error") == 0,
	      name);
	check(state.diag.system_error == so_error, name);
	if (so_error == ECONNREFUSED) {
		check(last_option_used, name);
		check(last_option_fd == last_connect_fd, name);
		check(option_fd_open, name);
	}
	l2cap_connect_abort(&state);
}

static void check_immediate(const char *name, int error, enum option_mode mode,
			    uint16_t wire, int expected)
{
	struct l2cap_request request = client_request();
	struct l2cap_connect_state state;
	int result;

	reset_fakes();
	fake_connect_errno = error;
	fake_option_mode = mode;
	fake_wire = wire;
	result = l2cap_connect_begin(&request, &state);
	check(result == expected, name);
	check(state.diag.phase != NULL &&
		      strcmp(state.diag.phase, "connect") == 0,
	      name);
	check(state.diag.system_error == error, name);
	if (error == ECONNREFUSED) {
		check(last_option_used, name);
		check(last_option_fd == last_connect_fd, name);
		check(option_fd_open, name);
	}
}

static void check_local_psm_zero(void)
{
	struct l2cap_request request;
	struct l2cap_endpoint endpoint;
	int result;

	reset_fakes();
	memset(&request, 0, sizeof(request));
	request.psm = L2CAP_PSM_AUTO;
	request.mode = L2CAP_MODE_ERTM_ONLY;
	request.timeout_ms = 0;
	request.cancel_fd = -1;
	fake_local_psm = 0;
	result = l2cap_listen(&request, &endpoint);
	check(result == REFUSAL_ERR_NO_RESOURCES, "local PSM zero");
	check(endpoint.diag.phase != NULL &&
		      strcmp(endpoint.diag.phase, "psm") == 0,
	      "local PSM zero phase");
	check(endpoint.diag.system_error == 0, "local PSM zero errno");
	check(endpoint.fd == -1, "local PSM zero fd");
}

int main(void)
{
	check_wire("wire BAD_PSM", 0, ECONNREFUSED, REFUSAL_CR_BAD_PSM,
		   OPTION_VALID, L2CAP_ERR_PSM);
	check_wire("wire SEC_BLOCK", 0, ECONNREFUSED, REFUSAL_CR_SEC_BLOCK,
		   OPTION_VALID, L2CAP_ERR_SECURITY);
	check_wire("wire NO_MEM", 0, ECONNREFUSED, REFUSAL_CR_NO_MEM,
		   OPTION_VALID, REFUSAL_ERR_NO_RESOURCES);
	check_wire("wire unknown", 0, ECONNREFUSED, 0x7fff, OPTION_VALID,
		   L2CAP_ERR_PEER);
	check_wire("option ENOENT", 0, ECONNREFUSED, REFUSAL_CR_BAD_PSM,
		   OPTION_ENOENT, L2CAP_ERR_PEER);
	check_wire("option ENOPROTOOPT", 0, ECONNREFUSED, REFUSAL_CR_BAD_PSM,
		   OPTION_ENOPROTOOPT, L2CAP_ERR_PEER);
	check_wire("SO_ERROR EADDRINUSE", 0, EADDRINUSE, 0, OPTION_ENOENT,
		   REFUSAL_ERR_NO_RESOURCES);

	check_wire("EINPROGRESS BAD_PSM", EINPROGRESS, ECONNREFUSED,
		   REFUSAL_CR_BAD_PSM, OPTION_VALID, L2CAP_ERR_PSM);
	check_wire("EINPROGRESS SEC_BLOCK", EINPROGRESS, ECONNREFUSED,
		   REFUSAL_CR_SEC_BLOCK, OPTION_VALID, L2CAP_ERR_SECURITY);
	check_wire("EINPROGRESS NO_MEM", EINPROGRESS, ECONNREFUSED,
		   REFUSAL_CR_NO_MEM, OPTION_VALID, REFUSAL_ERR_NO_RESOURCES);
	check_wire("EINPROGRESS unknown", EINPROGRESS, ECONNREFUSED, 0x7fff,
		   OPTION_VALID, L2CAP_ERR_PEER);
	check_wire("EINPROGRESS option ENOENT", EINPROGRESS, ECONNREFUSED,
		   REFUSAL_CR_BAD_PSM, OPTION_ENOENT, L2CAP_ERR_PEER);
	check_wire("EINPROGRESS option ENOPROTOOPT", EINPROGRESS, ECONNREFUSED,
		   REFUSAL_CR_BAD_PSM, OPTION_ENOPROTOOPT, L2CAP_ERR_PEER);

	check_immediate("immediate EADDRINUSE", EADDRINUSE, OPTION_ENOENT, 0,
			REFUSAL_ERR_NO_RESOURCES);
	check_immediate("immediate ECONNREFUSED without result", ECONNREFUSED,
			OPTION_ENOENT, 0, L2CAP_ERR_PEER);
	check_immediate("immediate ECONNREFUSED BAD_PSM", ECONNREFUSED,
			OPTION_VALID, REFUSAL_CR_BAD_PSM, L2CAP_ERR_PSM);
	check_immediate("immediate ECONNREFUSED SEC_BLOCK", ECONNREFUSED,
			OPTION_VALID, REFUSAL_CR_SEC_BLOCK, L2CAP_ERR_SECURITY);
	check_immediate("immediate ECONNREFUSED NO_MEM", ECONNREFUSED,
			OPTION_VALID, REFUSAL_CR_NO_MEM,
			REFUSAL_ERR_NO_RESOURCES);
	check_immediate("immediate ECONNREFUSED unknown", ECONNREFUSED,
			OPTION_VALID, 0x7fff, L2CAP_ERR_PEER);
	check_immediate("immediate ECONNREFUSED ENOPROTOOPT", ECONNREFUSED,
			OPTION_ENOPROTOOPT, 0, L2CAP_ERR_PEER);
	check_local_psm_zero();

	printf("L2CAP-REFUSAL-BEGIN-FINISH pass=%d fail=%d\n", passed, failed);
	return failed ? 1 : 0;
}
