/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Narrow cancellable remote SDP client contract for the phoneME GCF.
 *
 * The caller owns one transaction and drives it from a 20 ms pump:
 * begin once, then finish until DONE/FAILED/CANCELLED. finish is a
 * zero-timeout state step and never waits for the remote response.
 *
 * Transport is a single non-blocking BR/EDR L2CAP PSM 1 socket per
 * transaction. The SDP layer is a bounded one-in-flight packet pump:
 * 0x06 -> 0x07 for combined search and 0x04 -> 0x05 for a specific record.
 * It does not use BlueZ sdp_process(), select(FD_SET), or the 20-second
 * response timeout.
 */
#ifndef SDP_CLIENT_BACKEND_H
#define SDP_CLIENT_BACKEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <bluetooth/bluetooth.h>
#include <bluetooth/sdp.h>
#include <bluetooth/sdp_lib.h>

#define SDP_CLIENT_MAX_UUIDS 12
/* Five JSR-82 defaults and up to 59 application IDs. The wire request may
 * add one internal 0x0006 without making it visible. */
#define SDP_CLIENT_MAX_REQUEST_ATTRS 64
#define SDP_CLIENT_MAX_RESULT_ATTRS 256
#define SDP_CLIENT_MAX_RECORDS 64
#define SDP_CLIENT_MAX_VALUES 1024
#define SDP_CLIENT_MAX_RESPONSE_BYTES (1024U * 1024U)
#define SDP_CLIENT_MAX_TIMEOUT_MS (10U * 60U * 1000U)
#define SDP_CLIENT_MAX_PDU_BYTES 65540U
#define SDP_CLIENT_MAX_CONTINUATION 16

/* Parsed data-element type values used by sdp_client_value.type. */
#define SDP_DE_NIL 0
#define SDP_DE_UINT 1
#define SDP_DE_SINT 2
#define SDP_DE_UUID 3
#define SDP_DE_TEXT 4
#define SDP_DE_BOOL 5
#define SDP_DE_SEQ 6
#define SDP_DE_ALT 7
#define SDP_DE_URL 8

enum sdp_client_state {
	SDP_CLIENT_CONNECTING = 1,
	SDP_CLIENT_SENDING,
	SDP_CLIENT_RECEIVING,
	SDP_CLIENT_DONE,
	SDP_CLIENT_FAILED,
	SDP_CLIENT_CANCELLED,
};

enum sdp_client_error {
	SDP_CLIENT_OK = 0,
	SDP_CLIENT_ERR_ARGUMENT,
	SDP_CLIENT_ERR_CONNECT,
	SDP_CLIENT_ERR_TRANSPORT,
	SDP_CLIENT_ERR_TIMEOUT,
	SDP_CLIENT_ERR_CANCELLED,
	SDP_CLIENT_ERR_SDP,
	SDP_CLIENT_ERR_PROTOCOL,
	SDP_CLIENT_ERR_TOO_LARGE,
	SDP_CLIENT_ERR_NO_MEMORY,
};

enum sdp_client_continue {
	SDP_CLIENT_CONTINUE_BUFFERED = 2,
	SDP_CLIENT_CONTINUE_SENT = 1,
	SDP_CLIENT_CONTINUE_DONE = 0,
	SDP_CLIENT_CONTINUE_FAILED = -1,
};

/*
 * A bounded typed data element view. `offset`/`length` refer to
 * sdp_client_result.raw for scalar bytes, text/URL bytes and sequence
 * content. `first_child` is the first direct child index and
 * `next_sibling` chains only direct siblings; `child_count` is the number
 * of direct children, not DFS descendants. 0xffff means no child/sibling.
 *
 * The language-base attribute requested internally for text decoding does
 * not occupy this array. Its compact per-record view is described by
 * sdp_client_record.language_offset/language_length and the result's
 * `language` buffer. An explicitly requested 0x0006 remains an ordinary
 * visible attribute and value here.
 */
struct sdp_client_value {
	uint8_t type;
	uint8_t size_index;
	bool boolean;
	bool integer_valid;
	uint64_t integer;
	uuid_t uuid;
	uint32_t offset;
	uint32_t length;
	uint16_t first_child;
	uint16_t child_count;
	uint16_t next_sibling;
};

struct sdp_client_attr {
	uint16_t id;
	uint16_t value_index;
};

struct sdp_client_record {
	uint32_t handle; /* successful records always have a handle */
	bool handle_present;
	size_t raw_offset;
	size_t raw_length;
	size_t attr_start;
	size_t attr_count;
	/* Offset and byte length in sdp_client_result.language. Each pair is
	 * a big-endian MIBenum and base attribute ID. Zero means no table. */
	uint32_t language_offset;
	uint16_t language_length;
};

struct sdp_client_result {
	uint8_t pdu_id;
	uint16_t status;
	size_t raw_length;
	/* Owned by the result. The caller must not free it. */
	const uint8_t *raw;
	/* Compact language-base pairs for all records. Owned by the result. */
	const uint8_t *language;
	size_t language_length;
	size_t record_count;
	struct sdp_client_record records[SDP_CLIENT_MAX_RECORDS];
	size_t attr_count;
	struct sdp_client_attr attrs[SDP_CLIENT_MAX_RESULT_ATTRS];
	size_t value_count;
	struct sdp_client_value values[SDP_CLIENT_MAX_VALUES];
};

typedef struct sdp_client sdp_client_t;

/*
 * JSR-82 searchServices attribute list helper. The defaults are
 * 0x0000,0x0001,0x0002,0x0003,0x0004. User IDs must be unique; an ID equal
 * to a default is ignored. The combined output is sorted ascending.
 * Returns the count written, or 0 for invalid input/insufficient capacity.
 */
size_t sdp_client_build_default_attrs(const uint16_t *user, size_t user_count,
				      uint16_t *out, size_t capacity);

/*
 * Combined search: ServiceSearchAttributeRequest (0x06). `uuids` may mix
 * 16/32/128-bit values and must contain 1..12 unique UUIDs. `attrs` is the
 * unique requested set and must include 0x0000; the backend sorts it before
 * encoding. When `attrs` contains an attribute in 0x0100..0x01ff and no
 * explicit 0x0006, the backend adds one internal 0x0006 to the wire request
 * for text decoding; that attribute is not returned as a visible result
 * attribute. max_response_bytes is the total accumulated attribute-list
 * budget and is checked before each fragment is appended. The advertised
 * per-fragment maximum has a separate normative minimum of 7.
 *
 * `_peer` opens a direct non-blocking BR/EDR L2CAP PSM 1 socket.
 * `_fd` adopts an already connected SOCK_SEQPACKET socket with no positive
 * SO_LINGER; ownership transfers only when a client is returned. Invalid
 * arguments return NULL with errno=EINVAL and leave the descriptor with the
 * caller; a created client that later fails is returned in
 * SDP_CLIENT_FAILED state.
 */
sdp_client_t *sdp_client_begin_search(const bdaddr_t *peer, const uuid_t *uuids,
				      size_t uuid_count, const uint16_t *attrs,
				      size_t attr_count, size_t max_records,
				      size_t max_response_bytes,
				      uint32_t timeout_ms);
sdp_client_t *sdp_client_begin_search_fd(int fd, const uuid_t *uuids,
					 size_t uuid_count,
					 const uint16_t *attrs,
					 size_t attr_count, size_t max_records,
					 size_t max_response_bytes,
					 uint32_t timeout_ms);

/*
 * selectService() search. It consumes whole records incrementally and
 * returns SDP_CLIENT_DONE as soon as at least one whole record is present,
 * without sending the retained continuation. The caller applies its
 * UUID/URL rule and calls sdp_client_continue() only when every presented
 * record was unsuitable.
 */
sdp_client_t *sdp_client_begin_select(const bdaddr_t *peer, const uuid_t *uuids,
				      size_t uuid_count, const uint16_t *attrs,
				      size_t attr_count, size_t max_records,
				      size_t max_response_bytes,
				      uint32_t timeout_ms);
sdp_client_t *sdp_client_begin_select_fd(int fd, const uuid_t *uuids,
					 size_t uuid_count,
					 const uint16_t *attrs,
					 size_t attr_count, size_t max_records,
					 size_t max_response_bytes,
					 uint32_t timeout_ms);

/*
 * Specific record: ServiceAttributeRequest (0x04) for populateRecord().
 * `handle` may be 0. `attrs` must be unique; the request uses those IDs
 * sorted ascending (no defaults are added), plus the same internal 0x0006
 * rule as combined search. If 0x0000 is requested it must be returned and
 * match the handle; if not requested, the known handle is retained. `_fd`
 * follows the same ownership/SEQPACKET/linger rules.
 */
sdp_client_t *sdp_client_begin_attr(const bdaddr_t *peer, uint32_t handle,
				    const uint16_t *attrs, size_t attr_count,
				    size_t max_response_bytes,
				    uint32_t timeout_ms);
sdp_client_t *sdp_client_begin_attr_fd(int fd, uint32_t handle,
				       const uint16_t *attrs, size_t attr_count,
				       size_t max_response_bytes,
				       uint32_t timeout_ms);

/* One non-blocking state step. The pump calls this every 20 ms. */
enum sdp_client_state sdp_client_finish(sdp_client_t *client);

/*
 * Sends the retained continuation of a select transaction that stopped at
 * whole records. DONE means no continuation remains, FAILED is a local or
 * contradictory-response error.
 */
enum sdp_client_continue sdp_client_continue(sdp_client_t *client);

enum sdp_client_state sdp_client_state(const sdp_client_t *client);
enum sdp_client_error sdp_client_error(const sdp_client_t *client);
uint16_t sdp_client_sdp_status(const sdp_client_t *client);
const struct sdp_client_result *sdp_client_result(const sdp_client_t *client);
int sdp_client_fd(const sdp_client_t *client);

/* Cancellation affects only this transaction. */
void sdp_client_cancel(sdp_client_t *client);

/* Releases the result, closes an unfinished socket, and frees the client. */
void sdp_client_free(sdp_client_t *client);

#endif /* SDP_CLIENT_BACKEND_H */
