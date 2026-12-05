/* SPDX-License-Identifier: 0BSD */
#ifndef FPLINUX_MRE_SOCKET_H
#define FPLINUX_MRE_SOCKET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MRE_SOCKET_DATA_BYTES 65535U
#define MRE_SOCKET_HOST_BYTES 256U
#define MRE_SOCKET_BSD_COUNT 25
#define MRE_SOCKET_EVENT_COUNT 16
#define MRE_SOCKET_DNS_COUNT 8
#define MRE_SOCKET_DNS_ADDRESSES 5
#define MRE_SOCKET_META_BYTES 512U

struct mre_socket_meta {
	uint32_t length;
	uint8_t bytes[MRE_SOCKET_META_BYTES];
};

enum mre_socket_operation {
	MRE_SOCKET_OPEN = 1,
	MRE_SOCKET_TCP,
	MRE_SOCKET_UDP,
	MRE_SOCKET_TLS,
	MRE_SOCKET_CLOSE,
	MRE_SOCKET_BIND,
	MRE_SOCKET_LISTEN,
	MRE_SOCKET_ACCEPT,
	MRE_SOCKET_CONNECT,
	MRE_SOCKET_SEND,
	MRE_SOCKET_RECEIVE,
	MRE_SOCKET_SENDTO,
	MRE_SOCKET_RECEIVEFROM,
	MRE_SOCKET_SELECT,
	MRE_SOCKET_SHUTDOWN,
	MRE_SOCKET_SET_OPTION,
	MRE_SOCKET_GET_OPTION,
	MRE_SOCKET_LOCAL,
	MRE_SOCKET_PEER,
	MRE_SOCKET_DNS,
	MRE_SOCKET_DNS_RESULT,
	MRE_SOCKET_TLS_CA,
	MRE_SOCKET_TLS_VERIFY,
	MRE_SOCKET_TLS_START,
	MRE_SOCKET_WIFI,
};

enum mre_socket_kind {
	MRE_SOCKET_BSD = 1,
	MRE_SOCKET_LEGACY_TCP,
	MRE_SOCKET_LEGACY_UDP,
	MRE_SOCKET_LEGACY_TLS,
};

enum mre_socket_error {
	MRE_SOCKET_ERROR = -1,
	MRE_SOCKET_WOULD_BLOCK = -2,
	MRE_SOCKET_LIMIT = -3,
	MRE_SOCKET_INVALID = -4,
	MRE_SOCKET_ACCOUNT = -5,
	MRE_SOCKET_NAME = -6,
	MRE_SOCKET_ALREADY = -7,
	MRE_SOCKET_UNSUPPORTED = -8,
	MRE_SOCKET_ABORTED = -9,
	MRE_SOCKET_ARGUMENT = -10,
	MRE_SOCKET_PIPE = -11,
	MRE_SOCKET_NOT_CONNECTED = -12,
	MRE_SOCKET_SIZE = -13,
	MRE_SOCKET_BEARER = -14,
	MRE_SOCKET_RESET = -15,
	MRE_SOCKET_ADDRESS_IN_USE = -18,
};

enum mre_socket_event {
	MRE_SOCKET_CONNECTED = 1,
	MRE_SOCKET_WRITABLE,
	MRE_SOCKET_READABLE,
	MRE_SOCKET_BROKEN,
	MRE_SOCKET_HOST_NOT_FOUND,
	MRE_SOCKET_CLOSED,
	MRE_SOCKET_HANDSHAKE_FAILED,
	MRE_SOCKET_CERTIFICATE_FAILED,
	MRE_SOCKET_RESOLVED,
};

enum mre_socket_family {
	MRE_SOCKET_IPV4 = 0,
	MRE_SOCKET_IPV6 = 1,
	MRE_SOCKET_ANY = 2,
};

struct mre_socket_address {
	uint32_t family;
	uint16_t port;
	uint8_t bytes[16];
	uint32_t flow_info, scope;
};

struct mre_socket_select {
	uint32_t read, write, except;
};

struct mre_socket_option_value {
	int32_t scalar;
	uint16_t linger_on, linger_seconds;
};

/* Numeric endpoints use network-order address bytes and a host-order port.
 * A request and its matching reply are exclusive to one engine exchange. */
struct mre_socket_request {
	uint32_t sequence, operation, kind;
	int32_t handle, argument, flags;
	uint32_t account, option, length;
	struct mre_socket_address address;
	struct mre_socket_select select;
	uint64_t timeout_ms;
	char host[MRE_SOCKET_HOST_BYTES];
	struct mre_socket_option_value option_value;
	uint8_t data[MRE_SOCKET_DATA_BYTES];
};

struct mre_socket_response {
	uint32_t sequence, length;
	int32_t result, error;
	struct mre_socket_address address;
	struct mre_socket_select select;
	struct mre_socket_address dns[MRE_SOCKET_DNS_ADDRESSES];
	struct mre_socket_option_value option_value;
	uint8_t data[MRE_SOCKET_DATA_BYTES];
};

bool mre_socket_encode_request(struct mre_socket_meta *meta,
			       const struct mre_socket_request *request);
bool mre_socket_decode_request(const struct mre_socket_meta *meta,
			       struct mre_socket_request *request);
bool mre_socket_encode_response(struct mre_socket_meta *meta,
				const struct mre_socket_response *response);
bool mre_socket_decode_response(const struct mre_socket_meta *meta,
				struct mre_socket_response *response);

#endif
