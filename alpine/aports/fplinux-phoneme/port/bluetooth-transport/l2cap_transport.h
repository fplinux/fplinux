/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FPLINUX_L2CAP_TRANSPORT_H
#define FPLINUX_L2CAP_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define L2CAP_ADDRESS_TEXT 13
#define L2CAP_DEFAULT_MTU 672
#define L2CAP_MIN_MTU 48
#define L2CAP_MAX_MTU 65535
#define L2CAP_PSM_AUTO 0
#define L2CAP_PSM_MIN 0x1001

enum l2cap_error {
	L2CAP_OK = 0,
	L2CAP_ERR_INVALID = -1,
	L2CAP_ERR_IO = -2,
	L2CAP_ERR_TIMEOUT = -3,
	L2CAP_ERR_CANCELLED = -4,
	L2CAP_ERR_PEER = -5,
	L2CAP_ERR_SECURITY = -6,
	L2CAP_ERR_UNSUPPORTED = -7,
	L2CAP_ERR_CLOSED = -8,
	L2CAP_ERR_PSM = -9,
	L2CAP_ERR_AGAIN = -10,
	L2CAP_ERR_PENDING = -11,
	L2CAP_ERR_MTU = -12,
	L2CAP_ERR_MODE = -13,
	L2CAP_ERR_NOMEM = -14,
	L2CAP_ERR_EOF = -15,
	/* The peer refused this L2CAP connection with L2CAP_CR_NO_MEM.
	 * Local allocation failures keep L2CAP_ERR_NOMEM. */
	L2CAP_ERR_NO_RESOURCES = -17,
};

enum l2cap_mode {
	L2CAP_MODE_BASIC_ONLY = 0,
	L2CAP_MODE_ERTM_ONLY = 3,
};

enum l2cap_security_flag {
	L2CAP_SEC_NONE = 0,
	L2CAP_SEC_AUTH = 1u << 0,
	L2CAP_SEC_ENCRYPT = 1u << 1,
};

struct l2cap_diag {
	const char *phase;
	int system_error;
};

struct l2cap_request {
	/* Connect: required 12-hex peer. Listen: ignored. */
	const char *peer_address;
	/* Listen: optional 12-hex local address; NULL/empty = BDADDR_ANY. */
	const char *local_address;
	/* Listen: 0 = kernel auto-allocation, otherwise 0x1001..0xffff.
	 * Connect: required 0x1001..0xffff. */
	uint16_t psm;
	/* L2CAP_MODE_ERTM_ONLY or L2CAP_MODE_BASIC_ONLY. */
	uint8_t mode;
	/* L2CAP_SEC_* bits. */
	uint32_t security;
	/* Both are unsupported and must be false; authorization/master are
	 * not claimed without a live ACL/role proof. */
	bool authorize;
	bool master;
	/* 0 = leave SIMTU default; explicit is >= L2CAP_MIN_MTU. */
	uint16_t receive_mtu;
	/* Explicit Java TransmitMTU cap; it is not sent as a kernel omtu
	 * request. 0 is a valid cap.  The cap must fit the live peer omtu. */
	bool transmit_mtu_set;
	uint16_t transmit_mtu;
	/* <0 = block, 0 = immediate, >0 = bounded milliseconds. */
	int timeout_ms;
	/* Optional eventfd/pipe read end used to cancel waits; -1 = none. */
	int cancel_fd;
};

struct l2cap_endpoint {
	int fd;
	uint8_t local_address[6];
	uint8_t peer_address[6];
	uint16_t local_psm;
	uint16_t peer_psm;
	uint16_t local_cid;
	uint16_t peer_cid;
	uint16_t hci_handle;
	/* Negotiated L2CAP_OPTIONS values. tx_mtu is the live peer omtu,
	 * not the Java TransmitMTU cap. */
	uint16_t rx_mtu;
	uint16_t tx_mtu;
	uint8_t mode;
	uint8_t requested_mode;
	uint8_t fcs;
	uint8_t max_tx;
	uint16_t txwin_size;
	/* Effective Java send cap; an explicit 0 is retained. On a listener
	 * this is the configured cap, not a negotiated peer limit. */
	uint16_t tx_cap;
	bool tx_cap_explicit;
	uint32_t security_requested;
	uint32_t security_observed;
	struct l2cap_diag diag;
};

struct l2cap_connect_state {
	int fd;
	int cancel_fd;
	uint8_t peer_address[6];
	uint16_t psm;
	uint8_t mode;
	uint16_t receive_mtu;
	bool transmit_mtu_set;
	uint16_t transmit_mtu;
	uint32_t security;
	uint32_t security_observed;
	struct l2cap_diag diag;
};

struct l2cap_recv_result {
	size_t received;
	bool eor;
	bool truncated;
};

int l2cap_listen(const struct l2cap_request *request,
		 struct l2cap_endpoint *out);
int l2cap_connect_begin(const struct l2cap_request *request,
			struct l2cap_connect_state *state);
int l2cap_connect_finish(struct l2cap_connect_state *state, int timeout_ms,
			 struct l2cap_endpoint *out);
void l2cap_connect_abort(struct l2cap_connect_state *state);
int l2cap_connect(const struct l2cap_request *request,
		  struct l2cap_endpoint *out);
int l2cap_accept(const struct l2cap_endpoint *listener,
		 const char *expected_peer, int timeout_ms, int cancel_fd,
		 struct l2cap_endpoint *out);

/* One nonblocking SDU call. cap is the endpoint effective send cap: the
 * explicit Java TransmitMTU when present, otherwise the live peer omtu, and
 * 0 when that is 0. The buffer is truncated to cap before any size check and
 * is sent as one packet; the call never retries. */
int l2cap_send_once(int fd, const void *buffer, size_t length, uint16_t cap,
		    size_t *sent_out);
/* One nonblocking SDU call. A terminal-looking result is rechecked once with
 * a no-wait syscall before returning EOF, so a queued SDU hidden by the first
 * post-teardown receive is observed. There is no retry loop or timer. */
int l2cap_recv_once(int fd, void *buffer, size_t length,
		    struct l2cap_recv_result *result);

/* Read-only readiness probe using MSG_PEEK|MSG_DONTWAIT and a zero-length
 * iov. ready=1 only for a real queued record with MSG_EOR; empty and nonempty
 * records both count. A terminal-looking result is rechecked once with the
 * same no-wait peek before EOF. */
int l2cap_ready(int fd, int *ready, bool *eor);

/* Close the selected fd. A connected ERTM fd with unacked frames can make
 * the kernel close wait for an ACK (up to L2CAP_WAIT_ACK_TIMEOUT, 10 s) even
 * when the fd is nonblocking. Call this only from the fd owner or a deferred
 * close context, never from a VM thread. */
int l2cap_close(int fd);

int l2cap_address_parse(const char *text, uint8_t address[6]);
int l2cap_address_text(const uint8_t address[6], char text[L2CAP_ADDRESS_TEXT]);
int l2cap_address_equal(const uint8_t left[6], const uint8_t right[6]);
int l2cap_psm_valid(uint16_t psm, bool listen);
int l2cap_mode_valid(uint8_t mode);
/* Negotiated result guard: BASIC and ERTM are usable; STREAMING and unknown
 * values must not be returned to the MIDlet. */
int l2cap_negotiated_mode_valid(uint8_t mode);
int l2cap_mtu_valid(uint16_t mtu, bool receive, bool explicit_mtu);
int l2cap_security_check_request(uint32_t requested, bool authorize,
				 bool master);
int l2cap_security_apply(int fd, uint32_t requested, uint32_t *observed);
const char *l2cap_error_name(int error);

#ifdef L2CAP_TRANSPORT_TEST
void l2cap_test_force_eof_once(void);
int l2cap_test_last_attempts(void);
#endif

#endif /* FPLINUX_L2CAP_TRANSPORT_H */
