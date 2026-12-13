/* SPDX-License-Identifier: GPL-2.0-only */
/* fplinux-check: package-embedded */
/*
 * Host/ARM check of the selectService() early-response contract in the real
 * SDP client. The product translation unit is compiled unchanged.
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
#include <sys/socket.h>
#include <unistd.h>

#include "fplinux-pm-sdp-client.h"

#define MAX_MSG 4096
#define MAX_CUT 512

static void die(const char *what)
{
	fprintf(stderr, "SDP-SELECT FAIL %s\n", what);
	exit(1);
}

static void require(bool condition, const char *what)
{
	if (!condition)
		die(what);
}

static void make_nonblocking(int fd)
{
	int flags = fcntl(fd, F_GETFL, 0);

	require(flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0,
		"nonblocking socket");
}

static void make_pair(int pair[2])
{
	if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) != 0) {
		perror("socketpair");
		exit(2);
	}
	make_nonblocking(pair[0]);
	make_nonblocking(pair[1]);
}

static size_t put_seq16(uint8_t *out, size_t capacity, const uint8_t *body,
			size_t length)
{
	if (length > 0xffff || capacity < 3 + length)
		return 0;
	out[0] = 0x36;
	out[1] = (uint8_t)(length >> 8);
	out[2] = (uint8_t)length;
	memcpy(out + 3, body, length);
	return 3 + length;
}

static size_t put_record(uint8_t *out, size_t capacity, uint32_t handle,
			 const uint8_t *text, size_t text_length)
{
	uint8_t attrs[512];
	size_t used = 0;

	attrs[used++] = 0x09;
	attrs[used++] = 0x00;
	attrs[used++] = 0x00;
	attrs[used++] = 0x0a;
	attrs[used++] = (uint8_t)(handle >> 24);
	attrs[used++] = (uint8_t)(handle >> 16);
	attrs[used++] = (uint8_t)(handle >> 8);
	attrs[used++] = (uint8_t)handle;
	if (text_length) {
		attrs[used++] = 0x09;
		attrs[used++] = 0x00;
		attrs[used++] = 0x01;
		attrs[used++] = 0x26;
		attrs[used++] = (uint8_t)(text_length >> 8);
		attrs[used++] = (uint8_t)text_length;
		memcpy(attrs + used, text, text_length);
		used += text_length;
	}
	if (used > 0xffff)
		return 0;
	return put_seq16(out, capacity, attrs, used);
}

static size_t put_search_response(uint8_t *out, size_t capacity, uint16_t tid,
				  const uint8_t *fragment,
				  size_t fragment_length, const uint8_t *cstate,
				  uint8_t cstate_length)
{
	size_t parameter_length = 2 + fragment_length + 1 + cstate_length;
	size_t offset = 0;

	if (parameter_length > 0xffff || capacity < 5 + parameter_length)
		return 0;
	out[offset++] = 0x07;
	out[offset++] = (uint8_t)(tid >> 8);
	out[offset++] = (uint8_t)tid;
	out[offset++] = (uint8_t)(parameter_length >> 8);
	out[offset++] = (uint8_t)parameter_length;
	out[offset++] = (uint8_t)(fragment_length >> 8);
	out[offset++] = (uint8_t)fragment_length;
	memcpy(out + offset, fragment, fragment_length);
	offset += fragment_length;
	out[offset++] = cstate_length;
	if (cstate_length) {
		memcpy(out + offset, cstate, cstate_length);
		offset += cstate_length;
	}
	return offset;
}

static size_t put_attr_response(uint8_t *out, size_t capacity, uint16_t tid,
				const uint8_t *fragment, size_t fragment_length,
				const uint8_t *cstate, uint8_t cstate_length)
{
	size_t parameter_length = 2 + fragment_length + 1 + cstate_length;
	size_t offset = 0;

	if (parameter_length > 0xffff || capacity < 5 + parameter_length)
		return 0;
	out[offset++] = 0x05;
	out[offset++] = (uint8_t)(tid >> 8);
	out[offset++] = (uint8_t)tid;
	out[offset++] = (uint8_t)(parameter_length >> 8);
	out[offset++] = (uint8_t)parameter_length;
	out[offset++] = (uint8_t)(fragment_length >> 8);
	out[offset++] = (uint8_t)fragment_length;
	memcpy(out + offset, fragment, fragment_length);
	offset += fragment_length;
	out[offset++] = cstate_length;
	if (cstate_length) {
		memcpy(out + offset, cstate, cstate_length);
		offset += cstate_length;
	}
	return offset;
}

static int recv_request(int fd, uint8_t *buffer, size_t capacity)
{
	struct pollfd descriptor = { .fd = fd, .events = POLLIN };
	ssize_t received;

	if (poll(&descriptor, 1, 500) <= 0)
		return -1;
	received = recv(fd, buffer, capacity, 0);
	return received < 0 ? -1 : (int)received;
}

static uint16_t request_tid(const uint8_t *request, int length)
{
	return length >= 5 ? (uint16_t)((request[1] << 8) | request[2]) : 0;
}

static bool no_request(int fd)
{
	uint8_t byte;

	return recv(fd, &byte, sizeof byte, MSG_DONTWAIT) < 0 &&
	       (errno == EAGAIN || errno == EWOULDBLOCK);
}

static enum sdp_client_state settle(sdp_client_t *client)
{
	for (int step = 0; step < 16; step++) {
		enum sdp_client_state state = sdp_client_finish(client);

		if (state != SDP_CLIENT_SENDING)
			return state;
	}
	die("request stayed in SENDING");
	return SDP_CLIENT_FAILED;
}

static void send_peer(int fd, const uint8_t *pdu, size_t length)
{
	require(send(fd, pdu, length, MSG_NOSIGNAL) == (ssize_t)length,
		"peer send");
}

static sdp_client_t *begin_select(int pair[2], const uint16_t *attrs,
				  size_t attr_count)
{
	uuid_t uuid;

	sdp_uuid16_create(&uuid, 0x1101);
	return sdp_client_begin_select_fd(pair[0], &uuid, 1, attrs, attr_count,
					  64, 65535, 5000);
}

static sdp_client_t *begin_full(int pair[2], const uint16_t *attrs,
				size_t attr_count, size_t max_response_bytes)
{
	uuid_t uuid;

	sdp_uuid16_create(&uuid, 0x1101);
	return sdp_client_begin_search_fd(pair[0], &uuid, 1, attrs, attr_count,
					  64, max_response_bytes, 5000);
}

static void first_request(sdp_client_t *client, int peer, uint8_t *request,
			  uint16_t *tid)
{
	int length;

	require(settle(client) != SDP_CLIENT_DONE, "start request not sent");
	length = recv_request(peer, request, MAX_MSG);
	require(length > 0, "first request missing");
	*tid = request_tid(request, length);
}

static void early_sequence(void)
{
	const uint16_t attrs[] = { 0x0000, 0x0001 };
	uint8_t request[MAX_MSG];
	uint8_t response[MAX_MSG];
	uint8_t body[MAX_MSG];
	uint8_t full[MAX_MSG];
	uint8_t record1[512];
	uint8_t record2[512];
	uint8_t fragment[MAX_MSG];
	uint8_t cstate[] = { 0x11 };
	size_t record1_length;
	size_t record2_length;
	size_t full_length;
	size_t sent;
	uint16_t tid;
	int pair[2];
	sdp_client_t *client;

	make_pair(pair);
	client = begin_select(pair, attrs, 2);
	require(client != NULL, "early begin");
	first_request(client, pair[1], request, &tid);
	record1_length = put_record(record1, sizeof record1, 1, NULL, 0);
	record2_length = put_record(record2, sizeof record2, 2, NULL, 0);
	memcpy(body, record1, record1_length);
	memcpy(body + record1_length, record2, record2_length);
	full_length = put_seq16(full, sizeof full, body,
				record1_length + record2_length);
	sent = 3 + record1_length;
	memcpy(fragment, full, sent);
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid, fragment,
				      sent, cstate, sizeof cstate));
	require(settle(client) == SDP_CLIENT_DONE,
		"whole record reaches Java before continuation");
	require(sdp_client_result(client)->record_count == 1,
		"first fragment exposes one whole record");
	require(no_request(pair[1]), "no continuation before Java decision");
	require(sdp_client_continue(client) == SDP_CLIENT_CONTINUE_SENT,
		"rejected record resumes");
	require(settle(client) != SDP_CLIENT_DONE, "continuation request sent");
	require(recv_request(pair[1], request, sizeof request) > 0,
		"continuation request missing");
	tid = request_tid(request, MAX_MSG);
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid,
				      full + sent, full_length - sent, NULL,
				      0));
	require(settle(client) == SDP_CLIENT_DONE, "final select fragment");
	require(sdp_client_result(client)->record_count == 1 &&
			sdp_client_result(client)->records[0].handle == 2,
		"final select delivers the second record only");
	require(sdp_client_continue(client) == SDP_CLIENT_CONTINUE_DONE,
		"final select has no continuation");
	sdp_client_free(client);
	close(pair[1]);
}

static void malformed_second_record(void)
{
	const uint16_t attrs[] = { 0x0000 };
	uint8_t request[MAX_MSG];
	uint8_t response[MAX_MSG];
	uint8_t record[512];
	uint8_t body[600];
	uint8_t full[700];
	uint8_t malformed[] = { 0x35, 0x02, 0xff, 0xff };
	size_t record_length;
	size_t full_length;
	uint16_t tid;
	int pair[2];
	sdp_client_t *client;

	make_pair(pair);
	client = begin_select(pair, attrs, 1);
	require(client != NULL, "malformed begin");
	first_request(client, pair[1], request, &tid);
	record_length = put_record(record, sizeof record, 1, NULL, 0);
	memcpy(body, record, record_length);
	memcpy(body + record_length, malformed, sizeof malformed);
	full_length = put_seq16(full, sizeof full, body,
				record_length + sizeof malformed);
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid, full,
				      full_length, NULL, 0));
	require(settle(client) == SDP_CLIENT_DONE,
		"first record survives a malformed second record");
	require(sdp_client_result(client)->record_count == 1 &&
			sdp_client_result(client)->records[0].handle == 1,
		"first record delivered before the malformed tail");
	require(sdp_client_continue(client) == SDP_CLIENT_CONTINUE_FAILED,
		"malformed second record fails only on resume");
	sdp_client_free(client);
	close(pair[1]);
}

static void split_after_resume(void)
{
	const uint16_t attrs[] = { 0x0000, 0x0001 };
	uint8_t request[MAX_MSG];
	uint8_t response[MAX_MSG];
	uint8_t body[MAX_MSG];
	uint8_t full[MAX_MSG];
	uint8_t record1[512];
	uint8_t record2[512];
	uint8_t cstate[] = { 0x14 };
	size_t record1_length;
	size_t record2_length;
	size_t full_length;
	size_t first;
	uint16_t tid;
	int pair[2];
	sdp_client_t *client;

	make_pair(pair);
	client = begin_select(pair, attrs, 2);
	require(client != NULL, "resume-split begin");
	first_request(client, pair[1], request, &tid);
	record1_length = put_record(record1, sizeof record1, 1, NULL, 0);
	record2_length = put_record(record2, sizeof record2, 2, NULL, 0);
	memcpy(body, record1, record1_length);
	memcpy(body + record1_length, record2, record2_length);
	full_length = put_seq16(full, sizeof full, body,
				record1_length + record2_length);
	first = 3 + record1_length;
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid, full,
				      first, cstate, sizeof cstate));
	require(settle(client) == SDP_CLIENT_DONE, "first record for resume");
	require(sdp_client_continue(client) == SDP_CLIENT_CONTINUE_SENT,
		"resume for split second record");
	require(settle(client) != SDP_CLIENT_DONE,
		"continuation with no new whole record keeps waiting");
	require(recv_request(pair[1], request, sizeof request) > 0,
		"split-second continuation request missing");
	tid = request_tid(request, MAX_MSG);
	/* Only the record header arrives; the value is still incomplete. */
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid,
				      full + first, 2, cstate, sizeof cstate));
	require(settle(client) != SDP_CLIENT_DONE,
		"split record value does not fabricate a record");
	require(recv_request(pair[1], request, sizeof request) > 0,
		"split-value continuation request missing");
	tid = request_tid(request, MAX_MSG);
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid,
				      full + first + 2, full_length - first - 2,
				      NULL, 0));
	require(settle(client) == SDP_CLIENT_DONE,
		"split second record completes");
	require(sdp_client_result(client)->record_count == 1 &&
			sdp_client_result(client)->records[0].handle == 2,
		"split second record delivered alone");
	sdp_client_free(client);
	close(pair[1]);
}

static void exhausted_contradiction(void)
{
	const uint16_t attrs[] = { 0x0000 };
	uint8_t request[MAX_MSG];
	uint8_t response[MAX_MSG];
	uint8_t record[512];
	uint8_t full[600];
	uint8_t cstate[] = { 0x13 };
	size_t record_length;
	size_t full_length;
	uint16_t tid;
	int pair[2];
	sdp_client_t *client;

	make_pair(pair);
	client = begin_select(pair, attrs, 1);
	require(client != NULL, "exhausted begin");
	first_request(client, pair[1], request, &tid);
	record_length = put_record(record, sizeof record, 1, NULL, 0);
	full_length = put_seq16(full, sizeof full, record, record_length);
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid, full,
				      full_length, cstate, sizeof cstate));
	require(settle(client) == SDP_CLIENT_DONE,
		"exhausted outer presents its record");
	require(sdp_client_result(client)->record_count == 1,
		"exhausted outer record visible");
	require(full_length == record_length + 3, "outer sequence is complete");
	require(sdp_client_continue(client) == SDP_CLIENT_CONTINUE_FAILED,
		"resume after a complete outer is not a clean DONE");
	sdp_client_free(client);
	close(pair[1]);
}

static void early_free_eof(void)
{
	const uint16_t attrs[] = { 0x0000, 0x0001 };
	uint8_t request[MAX_MSG];
	uint8_t response[MAX_MSG];
	uint8_t body[MAX_MSG];
	uint8_t full[MAX_MSG];
	uint8_t record1[512];
	uint8_t record2[512];
	uint8_t cstate[] = { 0x12 };
	size_t record1_length;
	size_t record2_length;
	size_t full_length;
	size_t sent;
	uint16_t tid;
	uint8_t byte;
	int pair[2];
	sdp_client_t *client;

	make_pair(pair);
	client = begin_select(pair, attrs, 2);
	require(client != NULL, "free begin");
	first_request(client, pair[1], request, &tid);
	record1_length = put_record(record1, sizeof record1, 1, NULL, 0);
	record2_length = put_record(record2, sizeof record2, 2, NULL, 0);
	memcpy(body, record1, record1_length);
	memcpy(body + record1_length, record2, record2_length);
	full_length = put_seq16(full, sizeof full, body,
				record1_length + record2_length);
	sent = 3 + record1_length;
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid, full,
				      sent, cstate, sizeof cstate));
	require(settle(client) == SDP_CLIENT_DONE,
		"unfinished outer exposes the first record");
	require(full_length > sent, "outer sequence is unfinished");
	sdp_client_free(client);
	require(recv(pair[1], &byte, sizeof byte, 0) == 0,
		"early free closes the socket");
	close(pair[1]);
}

static void run_cut(size_t cut, const uint8_t *full, size_t full_length,
		    const uint16_t *attrs, size_t attr_count)
{
	uint8_t request[MAX_MSG];
	uint8_t response[MAX_MSG];
	uint8_t cstate[] = { 0x21 };
	uint16_t tid;
	int handles[2];
	int count = 0;
	bool final_sent = false;
	int pair[2];
	sdp_client_t *client;

	make_pair(pair);
	client = begin_select(pair, attrs, attr_count);
	require(client != NULL, "cut begin");
	first_request(client, pair[1], request, &tid);
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid, full, cut,
				      cstate, sizeof cstate));
	for (int step = 0; step < 16; step++) {
		enum sdp_client_state state = settle(client);

		if (state == SDP_CLIENT_FAILED)
			die("cut failed");
		if (state == SDP_CLIENT_RECEIVING) {
			require(!final_sent,
				"cut sent the final fragment twice");
			require(recv_request(pair[1], request, sizeof request) >
					0,
				"cut request missing");
			tid = request_tid(request, MAX_MSG);
			send_peer(pair[1], response,
				  put_search_response(response, sizeof response,
						      tid, full + cut,
						      full_length - cut, NULL,
						      0));
			final_sent = true;
			continue;
		}
		if (state != SDP_CLIENT_DONE)
			die("cut did not settle");
		if (sdp_client_result(client)->record_count == 1) {
			require(count < 2, "cut delivered too many records");
			handles[count++] = (int)sdp_client_result(client)
						   ->records[0]
						   .handle;
		} else {
			require(count > 0, "cut returned no record and no end");
		}
		switch (sdp_client_continue(client)) {
		case SDP_CLIENT_CONTINUE_BUFFERED:
			break;
		case SDP_CLIENT_CONTINUE_SENT:
			require(!final_sent, "cut resumed after final");
			require(settle(client) == SDP_CLIENT_RECEIVING,
				"cut resume did not send");
			require(recv_request(pair[1], request, sizeof request) >
					0,
				"cut resume request missing");
			tid = request_tid(request, MAX_MSG);
			send_peer(pair[1], response,
				  put_search_response(response, sizeof response,
						      tid, full + cut,
						      full_length - cut, NULL,
						      0));
			final_sent = true;
			break;
		case SDP_CLIENT_CONTINUE_DONE:
			require(count == 2, "cut did not deliver both records");
			require(handles[0] == 1 && handles[1] == 2,
				"cut record order");
			sdp_client_free(client);
			close(pair[1]);
			return;
		default:
			die("cut continuation failed");
		}
	}
	die("cut loop did not finish");
}

static void all_cuts(void)
{
	const uint16_t attrs[] = { 0x0000, 0x0001 };
	uint8_t request[MAX_MSG];
	uint8_t response[MAX_MSG];
	uint8_t body[MAX_MSG];
	uint8_t full[MAX_MSG];
	uint8_t record1[512];
	uint8_t record2[512];
	uint8_t cstate[] = { 0x21 };
	size_t record1_length;
	size_t record2_length;
	size_t full_length;
	size_t cut;
	uint16_t tid;

	record1_length = put_record(record1, sizeof record1, 1, NULL, 0);
	record2_length = put_record(record2, sizeof record2, 2, NULL, 0);
	memcpy(body, record1, record1_length);
	memcpy(body + record1_length, record2, record2_length);
	full_length = put_seq16(full, sizeof full, body,
				record1_length + record2_length);
	require(full_length > 3 && full_length < MAX_CUT, "cut fixture size");

	/* A one-byte fragment with continuation is not a legal SDP split. */
	{
		int pair[2];
		sdp_client_t *client;

		make_pair(pair);
		client = begin_select(pair, attrs, 2);
		require(client != NULL, "one-byte begin");
		first_request(client, pair[1], request, &tid);
		send_peer(pair[1], response,
			  put_search_response(response, sizeof response, tid,
					      full, 1, cstate, sizeof cstate));
		require(settle(client) == SDP_CLIENT_FAILED,
			"one-byte continuation fragment rejected");
		sdp_client_free(client);
		close(pair[1]);
	}

	for (cut = 2; cut < full_length; cut++)
		run_cut(cut, full, full_length, attrs, 2);
}

static void record_limit(void)
{
	const uint16_t attrs[] = { 0x0000 };
	uint8_t response[MAX_MSG];
	uint8_t body[1024];
	uint8_t full[1200];
	uint8_t cstate[] = { 0x31 };
	uint8_t record[32];
	size_t body_length = 0;
	size_t full_length;
	size_t record_length;
	int pair[2];
	sdp_client_t *client;

	for (int index = 0; index < 65; index++) {
		record_length = put_record(record, sizeof record,
					   (uint32_t)(index + 1), NULL, 0);
		memcpy(body + body_length, record, record_length);
		body_length += record_length;
	}
	full_length = put_seq16(full, sizeof full, body, body_length);
	require(full_length > 0, "record-limit fixture");

	/* Final response with more than 64 records: the first whole record
	 * still reaches Java instead of failing the whole parse. */
	make_pair(pair);
	client = begin_select(pair, attrs, 1);
	require(client != NULL, "record-limit begin");
	{
		uint8_t request[MAX_MSG];
		uint16_t tid;

		first_request(client, pair[1], request, &tid);
		send_peer(pair[1], response,
			  put_search_response(response, sizeof response, tid,
					      full, full_length, NULL, 0));
	}
	require(settle(client) == SDP_CLIENT_DONE, "record-limit complete");
	require(sdp_client_result(client)->record_count == 1 &&
			sdp_client_result(client)->records[0].handle == 1,
		"record limit keeps the first record");
	{
		int delivered = 1;

		for (;;) {
			enum sdp_client_continue next =
				sdp_client_continue(client);

			if (next == SDP_CLIENT_CONTINUE_BUFFERED) {
				require((int)sdp_client_result(client)
							->records[0]
							.handle ==
						delivered + 1,
					"buffered record order");
				delivered++;
				continue;
			}
			require(next == SDP_CLIENT_CONTINUE_DONE,
				"buffer drain completes without a request");
			require(delivered == 65,
				"all 65 records came from the buffer");
			break;
		}
	}
	sdp_client_free(client);
	close(pair[1]);

	/* Same complete outer plus a contradictory continuation: all records
	 * are delivered from the buffer, but rejecting every one is not a
	 * clean completion. */
	make_pair(pair);
	client = begin_select(pair, attrs, 1);
	require(client != NULL, "contradictory begin");
	{
		uint8_t request[MAX_MSG];
		uint16_t tid;

		first_request(client, pair[1], request, &tid);
		send_peer(pair[1], response,
			  put_search_response(response, sizeof response, tid,
					      full, full_length, cstate,
					      sizeof cstate));
	}
	require(settle(client) == SDP_CLIENT_DONE,
		"complete outer presents the first record");
	{
		int delivered = 1;

		require(sdp_client_result(client)->records[0].handle == 1,
			"complete outer keeps the first record");
		for (;;) {
			enum sdp_client_continue next =
				sdp_client_continue(client);

			if (next == SDP_CLIENT_CONTINUE_BUFFERED) {
				require(sdp_client_result(client)
							->record_count == 1,
					"buffered record count");
				require((int)sdp_client_result(client)
							->records[0]
							.handle ==
						delivered + 1,
					"buffered record order");
				delivered++;
				continue;
			}
			require(next == SDP_CLIENT_CONTINUE_FAILED,
				"resume past the declared outer end fails");
			require(delivered == 65,
				"all buffered records were rejected first");
			break;
		}
	}
	sdp_client_free(client);
	close(pair[1]);
}

static void fragment_limit(void)
{
	const uint16_t attrs[] = { 0x0000, 0x0001 };
	uint8_t request[MAX_MSG];
	uint8_t response[MAX_MSG];
	uint8_t body[1024];
	uint8_t full[1200];
	uint8_t record2[32];
	uint8_t text[200];
	uint8_t cstate[] = { 0x41 };
	size_t record1_length;
	size_t record2_length;
	size_t full_length;
	size_t first_end;
	size_t offset = 0;
	size_t sent;
	uint16_t tid;
	int pair[2];
	sdp_client_t *client;

	memset(text, 0x5a, sizeof text);
	record1_length = put_record(body, sizeof body, 1, text, sizeof text);
	record2_length = put_record(record2, sizeof record2, 2, NULL, 0);
	require(record1_length > 0 && record2_length > 0,
		"fragment-limit records");
	memcpy(body + record1_length, record2, record2_length);
	full_length = put_seq16(full, sizeof full, body,
				record1_length + record2_length);
	first_end = 3 + record1_length;
	require(full_length > first_end && first_end > 126,
		"fragment-limit fixture");

	make_pair(pair);
	client = begin_select(pair, attrs, 2);
	require(client != NULL, "fragment-limit begin");
	first_request(client, pair[1], request, &tid);
	for (int fragment = 0; fragment < 63; fragment++) {
		sent = 2;
		send_peer(pair[1], response,
			  put_search_response(response, sizeof response, tid,
					      full + offset, sent, cstate,
					      sizeof cstate));
		offset += sent;
		require(settle(client) != SDP_CLIENT_DONE,
			"fragment limit not reached early");
		require(recv_request(pair[1], request, sizeof request) > 0,
			"fragment-limit request missing");
		tid = request_tid(request, MAX_MSG);
	}
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid,
				      full + offset, first_end - offset, cstate,
				      sizeof cstate));
	require(settle(client) == SDP_CLIENT_DONE,
		"whole record at the fragment limit returns to Java");
	require(sdp_client_result(client)->record_count == 1 &&
			sdp_client_result(client)->records[0].handle == 1,
		"fragment-limit record exposed");
	require(no_request(pair[1]), "no 65th continuation request");
	require(sdp_client_continue(client) == SDP_CLIENT_CONTINUE_FAILED,
		"rejecting the 64th-fragment record does not send a 65th");
	sdp_client_free(client);
	close(pair[1]);

	/* The other budget branch: the 64th fragment still has no whole
	 * record, so the pump must fail instead of sending a 65th request. */
	make_pair(pair);
	client = begin_select(pair, attrs, 2);
	require(client != NULL, "fragment-budget begin");
	first_request(client, pair[1], request, &tid);
	offset = 0;
	for (int fragment = 0; fragment < 64; fragment++) {
		sent = 2;
		send_peer(pair[1], response,
			  put_search_response(response, sizeof response, tid,
					      full + offset, sent, cstate,
					      sizeof cstate));
		offset += sent;
		if (fragment == 63) {
			uint8_t byte;

			require(settle(client) == SDP_CLIENT_FAILED,
				"64th fragment without a record hits the budget");
			require(recv(pair[1], &byte, sizeof byte, 0) == 0,
				"no 65th request on the budget failure");
			break;
		}
		require(settle(client) != SDP_CLIENT_DONE,
			"fragment budget branch has no early record");
		require(recv_request(pair[1], request, sizeof request) > 0,
			"fragment-budget request missing");
		tid = request_tid(request, MAX_MSG);
	}
	sdp_client_free(client);
	close(pair[1]);
}

static void declared_bounds(void)
{
	const uint16_t attrs[] = { 0x0000 };
	uint8_t request[MAX_MSG];
	uint8_t response[MAX_MSG];
	uint8_t cstate[] = { 0x51 };
	uint8_t huge_outer[] = { 0x37, 0xff, 0xff, 0xff, 0xff };
	uint8_t short_outer[] = { 0x35, 0x05, 0x35, 0x08, 0x09, 0x00,
				  0x00, 0x0a, 0x00, 0x00, 0x00, 0x01 };
	uint16_t tid;
	int pair[2];
	sdp_client_t *client;
	enum sdp_client_state state;

	/* A 32-bit declared length must not wrap size_t. */
	make_pair(pair);
	client = begin_select(pair, attrs, 1);
	require(client != NULL, "huge-outer begin");
	first_request(client, pair[1], request, &tid);
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid,
				      huge_outer, sizeof huge_outer, cstate,
				      sizeof cstate));
	state = settle(client);
	require(state != SDP_CLIENT_FAILED && state != SDP_CLIENT_DONE,
		"huge declared outer waits without wrapping");
	sdp_client_free(client);
	close(pair[1]);

	/* More bytes than the declared outer length is a protocol error. */
	make_pair(pair);
	client = begin_select(pair, attrs, 1);
	require(client != NULL, "short-outer begin");
	first_request(client, pair[1], request, &tid);
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid,
				      short_outer, sizeof short_outer, NULL,
				      0));
	require(settle(client) == SDP_CLIENT_FAILED,
		"outer length smaller than its records rejected");
	sdp_client_free(client);
	close(pair[1]);
}

static void async_and_populate(void)
{
	const uint16_t attrs[] = { 0x0000, 0x0001 };
	uint8_t request[MAX_MSG];
	uint8_t response[MAX_MSG];
	uint8_t body[MAX_MSG];
	uint8_t full[MAX_MSG];
	uint8_t record1[512];
	uint8_t record2[512];
	uint8_t cstate[] = { 0x61 };
	size_t record1_length;
	size_t record2_length;
	size_t full_length;
	size_t sent;
	uint16_t tid;
	int pair[2];
	sdp_client_t *client;

	make_pair(pair);
	client = begin_full(pair, attrs, 2, 65535);
	require(client != NULL, "async begin");
	first_request(client, pair[1], request, &tid);
	record1_length = put_record(record1, sizeof record1, 1, NULL, 0);
	record2_length = put_record(record2, sizeof record2, 2, NULL, 0);
	memcpy(body, record1, record1_length);
	memcpy(body + record1_length, record2, record2_length);
	full_length = put_seq16(full, sizeof full, body,
				record1_length + record2_length);
	sent = 3 + record1_length;
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid, full,
				      sent, cstate, sizeof cstate));
	require(settle(client) != SDP_CLIENT_DONE,
		"async search follows the continuation");
	require(recv_request(pair[1], request, sizeof request) > 0,
		"async continuation missing");
	tid = request_tid(request, MAX_MSG);
	send_peer(pair[1], response,
		  put_search_response(response, sizeof response, tid,
				      full + sent, full_length - sent, NULL,
				      0));
	require(settle(client) == SDP_CLIENT_DONE, "async complete");
	require(sdp_client_result(client)->record_count == 2,
		"async search keeps the whole response");
	sdp_client_free(client);
	close(pair[1]);

	/* ServiceAttributeResponse keeps its own continuation path. */
	make_pair(pair);
	client = sdp_client_begin_attr_fd(pair[0], 1, attrs, 2, 65535, 5000);
	require(client != NULL, "populate begin");
	first_request(client, pair[1], request, &tid);
	record1_length = put_record(record1, sizeof record1, 1, NULL, 0);
	send_peer(pair[1], response,
		  put_attr_response(response, sizeof response, tid, record1, 2,
				    cstate, sizeof cstate));
	require(settle(client) != SDP_CLIENT_DONE,
		"populate follows the continuation");
	require(recv_request(pair[1], request, sizeof request) > 0,
		"populate continuation missing");
	tid = request_tid(request, MAX_MSG);
	send_peer(pair[1], response,
		  put_attr_response(response, sizeof response, tid, record1 + 2,
				    record1_length - 2, NULL, 0));
	require(settle(client) == SDP_CLIENT_DONE, "populate complete");
	require(sdp_client_result(client)->record_count == 1,
		"populate result independent");
	sdp_client_free(client);
	close(pair[1]);
}

static size_t put_language_sequence(uint8_t *out, size_t capacity)
{
	uint8_t body[18];
	size_t used = 0;

	for (int i = 0; i < 2; i++) {
		uint16_t base = (uint16_t)(0x0100 + i * 3);

		body[used++] = 0x09;
		body[used++] = 0x65;
		body[used++] = 0x6e;
		body[used++] = 0x09;
		body[used++] = 0x00;
		body[used++] = 0x04;
		body[used++] = 0x09;
		body[used++] = (uint8_t)(base >> 8);
		body[used++] = (uint8_t)base;
	}
	if (capacity < 2 + used)
		return 0;
	out[0] = 0x35;
	out[1] = (uint8_t)used;
	memcpy(out + 2, body, used);
	return 2 + used;
}

static size_t put_language_record(uint8_t *out, size_t capacity,
				  uint32_t handle, size_t text_length)
{
	uint8_t attrs[1200];
	size_t used = 0;
	size_t language;

	attrs[used++] = 0x09;
	attrs[used++] = 0x00;
	attrs[used++] = 0x00;
	attrs[used++] = 0x0a;
	attrs[used++] = (uint8_t)(handle >> 24);
	attrs[used++] = (uint8_t)(handle >> 16);
	attrs[used++] = (uint8_t)(handle >> 8);
	attrs[used++] = (uint8_t)handle;
	attrs[used++] = 0x09;
	attrs[used++] = 0x00;
	attrs[used++] = 0x06;
	language = put_language_sequence(attrs + used, sizeof attrs - used);
	if (!language)
		return 0;
	used += language;
	attrs[used++] = 0x09;
	attrs[used++] = 0x01;
	attrs[used++] = 0x00;
	if (text_length > 0xffff || used + 3 + text_length > sizeof attrs)
		return 0;
	attrs[used++] = 0x26;
	attrs[used++] = (uint8_t)(text_length >> 8);
	attrs[used++] = (uint8_t)text_length;
	memset(attrs + used, 'x', text_length);
	used += text_length;
	if (used > 0xffff)
		return 0;
	return put_seq16(out, capacity, attrs, used);
}

static size_t build_language_response(uint8_t *out, size_t capacity)
{
	uint8_t body[65540];
	uint8_t record[1200];
	size_t body_length = 0;

	for (size_t i = 0; i < 64; i++) {
		size_t text_length = i < 60 ? 984 : 983;
		size_t length = put_language_record(
			record, sizeof record, (uint32_t)(i + 1), text_length);

		if (!length || body_length + length > sizeof body)
			return 0;
		memcpy(body + body_length, record, length);
		body_length += length;
	}
	return put_seq16(out, capacity, body, body_length);
}

static void run_language_budget(size_t budget, bool accepted)
{
	const uint16_t attrs[] = { 0x0000, 0x0100 };
	uint8_t request[MAX_MSG];
	uint8_t response[MAX_MSG];
	uint8_t full[65540];
	uint8_t cstate[1];
	size_t full_length;
	size_t offset = 0;
	uint16_t tid;
	int pair[2];
	sdp_client_t *client;

	full_length = build_language_response(full, sizeof full);
	require(full_length == 65535, "language response is 65535 bytes");
	make_pair(pair);
	client = begin_full(pair, attrs, 2, budget);
	require(client != NULL, "language begin");
	first_request(client, pair[1], request, &tid);
	while (offset < full_length) {
		size_t remaining = full_length - offset;
		size_t chunk = remaining > 2048 ? 2048 : remaining;
		bool more = chunk < remaining;

		cstate[0] = (uint8_t)(0x70 + offset / 2048);
		send_peer(pair[1], response,
			  put_search_response(response, sizeof response, tid,
					      full + offset, chunk,
					      more ? cstate : NULL,
					      more ? sizeof cstate : 0));
		offset += chunk;
		if (!more)
			break;
		require(settle(client) != SDP_CLIENT_DONE,
			"language continuation prepared");
		require(recv_request(pair[1], request, sizeof request) > 0,
			"language continuation missing");
		tid = request_tid(request, MAX_MSG);
	}
	require(offset == full_length, "language continuation sum");
	if (!accepted) {
		require(settle(client) == SDP_CLIENT_FAILED &&
				sdp_client_error(client) ==
					SDP_CLIENT_ERR_TOO_LARGE,
			"one-byte-short budget rejects the response");
		sdp_client_free(client);
		close(pair[1]);
		return;
	}
	require(settle(client) == SDP_CLIENT_DONE,
		"exact 65535-byte budget accepts the response");
	{
		const struct sdp_client_result *result =
			sdp_client_result(client);

		require(result != NULL && result->raw_length == full_length,
			"language raw length");
		require(result->record_count == 64, "language record count");
		require(result->attr_count == 128,
			"hidden language leaves visible attributes");
		require(result->value_count == 128,
			"hidden language leaves visible values");
		require(result->language_length == 64 * 8,
			"two compact languages per record");
		for (size_t i = 0; i < 64; i++) {
			const struct sdp_client_record *record =
				&result->records[i];
			const uint8_t *table =
				result->language + record->language_offset;

			require(record->handle == i + 1, "language handle");
			require(record->attr_count == 2,
				"language record has no hidden attribute");
			require(record->language_length == 8,
				"language record table length");
			require(table[0] == 0 && table[1] == 4 &&
					table[2] == 0x01 && table[3] == 0x00,
				"first language pair");
			require(table[4] == 0 && table[5] == 4 &&
					table[6] == 0x01 && table[7] == 0x03,
				"second language pair");
		}
	}
	sdp_client_free(client);
	close(pair[1]);
}

int main(void)
{
	early_sequence();
	malformed_second_record();
	split_after_resume();
	exhausted_contradiction();
	early_free_eof();
	all_cuts();
	record_limit();
	fragment_limit();
	declared_bounds();
	async_and_populate();
	run_language_budget(65535, true);
	run_language_budget(65534, false);
	printf("SDP-SELECT early=yes cuts=all one-record=yes buffer=yes "
	       "fragments=64 bounds=yes async=full populate=independent "
	       "language=64x2 budget=65535 control=65534\n");
	return 0;
}
