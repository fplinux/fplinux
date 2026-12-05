/* SPDX-License-Identifier: 0BSD */
#define _POSIX_C_SOURCE 200809L
#include "brokers/socket-broker.h"

#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct mre_socket_request request;
static struct mre_socket_response response;
static bool replied;
static uint32_t read_handle, closed_handle;
static int last_event;

static bool receive_reply(const struct mre_socket_response *value,
			  void *context)
{
	(void)context;
	assert(!replied);
	response = *value;
	replied = true;
	return true;
}

static bool receive_event(uint32_t handle, int32_t event, void *context)
{
	(void)context;
	if (event == MRE_SOCKET_CONNECTED ||
	    event == MRE_SOCKET_CERTIFICATE_FAILED ||
	    event == MRE_SOCKET_HANDSHAKE_FAILED)
		last_event = event;
	if (event == 3)
		read_handle = handle;
	if (event == 6)
		closed_handle = handle;
	return true;
}

static void begin(uint32_t operation, uint32_t kind, int32_t handle)
{
	uint32_t sequence = request.sequence + 1;

	memset(&request, 0, sizeof(request));
	request.sequence = sequence;
	request.operation = operation;
	request.kind = kind;
	request.handle = handle;
	replied = false;
}

static int exchange(struct mre_socket_broker *broker)
{
	assert(mre_socket_broker_request(broker, &request, 1000));
	assert(replied && response.sequence == request.sequence);
	return response.result;
}

static int option_exchange(struct mre_socket_broker *broker)
{
	struct mre_socket_meta meta;
	static struct mre_socket_request decoded;
	static struct mre_socket_response decoded_response;

	assert(mre_socket_encode_request(&meta, &request));
	assert(mre_socket_decode_request(&meta, &decoded));
	assert(mre_socket_broker_request(broker, &decoded, 1000));
	assert(replied && response.sequence == request.sequence);
	assert(mre_socket_encode_response(&meta, &response));
	assert(mre_socket_decode_response(&meta, &decoded_response));
	response = decoded_response;
	return response.result;
}

static void test_options(struct mre_socket_broker *broker, int handle)
{
	begin(MRE_SOCKET_SET_OPTION, MRE_SOCKET_BSD, handle);
	request.option = 4;
	request.length = 1;
	request.option_value.scalar = 0xa5;
	assert(option_exchange(broker) == 0);
	begin(MRE_SOCKET_GET_OPTION, MRE_SOCKET_BSD, handle);
	request.option = 4;
	request.length = 1;
	assert(option_exchange(broker) == 0 && response.length == 1 &&
	       response.option_value.scalar == 1);
	begin(MRE_SOCKET_SET_OPTION, MRE_SOCKET_BSD, handle);
	request.option = 32;
	request.length = 4;
	request.option_value.scalar = -7;
	assert(option_exchange(broker) == 0);
	begin(MRE_SOCKET_GET_OPTION, MRE_SOCKET_BSD, handle);
	request.option = 32;
	request.length = 4;
	assert(option_exchange(broker) == 0 && response.length == 4 &&
	       response.option_value.scalar == 1);
	begin(MRE_SOCKET_SET_OPTION, MRE_SOCKET_BSD, handle);
	request.option = 2;
	request.length = 4;
	request.option_value.linger_on = 9;
	assert(option_exchange(broker) == 0);
	begin(MRE_SOCKET_GET_OPTION, MRE_SOCKET_BSD, handle);
	request.option = 2;
	request.length = 4;
	assert(option_exchange(broker) == 0 && response.length == 4 &&
	       response.option_value.linger_on == 1 &&
	       response.option_value.linger_seconds == 0);
	begin(MRE_SOCKET_SET_OPTION, MRE_SOCKET_BSD, handle);
	request.option = 2;
	request.length = 4;
	request.option_value.linger_on = 1;
	request.option_value.linger_seconds = 3;
	assert(option_exchange(broker) == MRE_SOCKET_UNSUPPORTED);
	begin(MRE_SOCKET_SET_OPTION, MRE_SOCKET_BSD, handle);
	request.option = 2;
	request.length = 1;
	assert(option_exchange(broker) == MRE_SOCKET_ARGUMENT);
	begin(MRE_SOCKET_GET_OPTION, MRE_SOCKET_BSD, handle);
	request.option = 1;
	request.length = 4;
	assert(option_exchange(broker) == MRE_SOCKET_UNSUPPORTED);
}

static void test_stream(struct mre_socket_broker *broker)
{
	begin(MRE_SOCKET_OPEN, MRE_SOCKET_BSD, 0);
	int listener = exchange(broker);

	assert(listener >= 0 && listener < 25);
	begin(MRE_SOCKET_BIND, MRE_SOCKET_BSD, listener);
	request.address.bytes[0] = 127;
	request.address.bytes[3] = 1;
	assert(exchange(broker) == 0);
	begin(MRE_SOCKET_LOCAL, MRE_SOCKET_BSD, listener);
	assert(exchange(broker) == 0 && response.address.port != 0);
	struct sockaddr_in address = {
		.sin_family = AF_INET,
		.sin_port = htons(response.address.port),
	};
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	begin(MRE_SOCKET_LISTEN, MRE_SOCKET_BSD, listener);
	request.argument = 1;
	assert(exchange(broker) == 0);

	begin(MRE_SOCKET_SELECT, MRE_SOCKET_BSD, 0);
	request.select.read = 1U << listener;
	request.timeout_ms = 100;
	assert(mre_socket_broker_request(broker, &request, 1000));
	assert(!replied);
	assert(mre_socket_broker_poll(broker, 1099) && !replied);
	assert(mre_socket_broker_poll(broker, 1100) && replied);
	assert(response.result == 0 && response.select.read == 0);

	int peer = socket(AF_INET, SOCK_STREAM, 0);

	assert(peer >= 0 && connect(peer, (struct sockaddr *)&address,
				    sizeof(address)) == 0);
	begin(MRE_SOCKET_SELECT, MRE_SOCKET_BSD, 0);
	request.select.read = 1U << listener;
	assert(exchange(broker) == 1 &&
	       response.select.read == (1U << listener));
	begin(MRE_SOCKET_ACCEPT, MRE_SOCKET_BSD, listener);
	int accepted = exchange(broker);

	assert(accepted >= 0 && accepted != listener);
	test_options(broker, accepted);
	begin(MRE_SOCKET_RECEIVE, MRE_SOCKET_BSD, accepted);
	request.length = 8;
	assert(exchange(broker) == MRE_SOCKET_WOULD_BLOCK);
	begin(MRE_SOCKET_SET_OPTION, MRE_SOCKET_BSD, accepted);
	request.option = 4;
	request.length = 1;
	request.option_value.scalar = 0;
	assert(option_exchange(broker) == 0);
	begin(MRE_SOCKET_RECEIVE, MRE_SOCKET_BSD, accepted);
	request.length = 8;
	assert(mre_socket_broker_request(broker, &request, 1100));
	assert(!replied);
	static const char message[] = { 5, '\0', 3 };

	assert(write(peer, message, sizeof(message)) == sizeof(message));
	assert(shutdown(peer, SHUT_WR) == 0);
	assert(mre_socket_broker_poll(broker, 1101) && replied);
	assert(response.result == sizeof(message) &&
	       response.length == sizeof(message));
	assert(!memcmp(response.data, message, sizeof(message)));
	begin(MRE_SOCKET_RECEIVE, MRE_SOCKET_BSD, accepted);
	request.length = 8;
	assert(exchange(broker) == 0);
	begin(MRE_SOCKET_SEND, MRE_SOCKET_BSD, accepted);
	request.length = 1;
	request.data[0] = 94;
	assert(exchange(broker) == 1);
	uint8_t byte;

	assert(read(peer, &byte, 1) == 1 && byte == 94);
	close(peer);
	begin(MRE_SOCKET_CLOSE, MRE_SOCKET_BSD, accepted);
	assert(exchange(broker) == 0);
	begin(MRE_SOCKET_RECEIVE, MRE_SOCKET_BSD, accepted);
	request.length = 1;
	assert(exchange(broker) == -4);
}

static void test_datagram(struct mre_socket_broker *broker)
{
	int peer = socket(AF_INET, SOCK_DGRAM, 0);
	struct sockaddr_in address = { .sin_family = AF_INET };
	socklen_t address_length = sizeof(address);
	static const char sent[] = { '\0', 1, 2, 3, 4, 5 };

	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	assert(peer >= 0 &&
	       bind(peer, (struct sockaddr *)&address, sizeof(address)) == 0);
	assert(getsockname(peer, (struct sockaddr *)&address,
			   &address_length) == 0);
	uint16_t source_port = ntohs(address.sin_port);

	begin(MRE_SOCKET_UDP, MRE_SOCKET_LEGACY_UDP, 0);
	request.account = 1;
	int handle = exchange(broker);

	assert(handle >= 25);
	begin(MRE_SOCKET_SENDTO, MRE_SOCKET_LEGACY_UDP, handle);
	request.address.port = source_port;
	request.address.bytes[0] = 127;
	request.address.bytes[3] = 1;
	request.length = sizeof(sent) + MRE_SOCKET_DATA_BYTES;
	assert(exchange(broker) == -10);
	begin(MRE_SOCKET_SENDTO, MRE_SOCKET_LEGACY_UDP, handle);
	request.address.port = source_port;
	request.address.bytes[0] = 127;
	request.address.bytes[3] = 1;
	request.length = sizeof(sent);
	memcpy(request.data, sent, sizeof(sent));
	assert(exchange(broker) == sizeof(sent));
	char actual[sizeof(sent)];

	assert(recvfrom(peer, actual, sizeof(actual), 0,
			(struct sockaddr *)&address,
			&address_length) == sizeof(sent));
	assert(!memcmp(actual, sent, sizeof(actual)));
	assert(sendto(peer, sent, sizeof(sent), 0, (struct sockaddr *)&address,
		      address_length) == sizeof(sent));
	assert(mre_socket_broker_poll(broker, 1000));
	assert(read_handle == (uint32_t)handle);
	begin(MRE_SOCKET_RECEIVEFROM, MRE_SOCKET_LEGACY_UDP, handle);
	request.length = 3;
	assert(exchange(broker) == 3 && response.length == 3);
	assert(response.address.port == source_port &&
	       response.address.bytes[0] == 127);
	assert(!memcmp(response.data, sent, 3));
	begin(MRE_SOCKET_RECEIVEFROM, MRE_SOCKET_LEGACY_UDP, handle);
	request.length = 3;
	assert(exchange(broker) == -2);
	close(peer);
}

static void test_legacy_close(struct mre_socket_broker *broker)
{
	int peer = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in address = { .sin_family = AF_INET };
	socklen_t address_length = sizeof(address);

	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	assert(peer >= 0 &&
	       bind(peer, (struct sockaddr *)&address, sizeof(address)) == 0);
	assert(getsockname(peer, (struct sockaddr *)&address,
			   &address_length) == 0);
	assert(listen(peer, 1) == 0);

	begin(MRE_SOCKET_TCP, MRE_SOCKET_LEGACY_TCP, 0);
	request.address.port = ntohs(address.sin_port);
	request.account = 1;
	strcpy(request.host, "127.0.0.1");
	int handle = exchange(broker);

	assert(handle >= 25);
	begin(MRE_SOCKET_RECEIVE, MRE_SOCKET_LEGACY_TCP, handle);
	request.length = 1;
	assert(exchange(broker) == -2);
	assert(mre_socket_broker_poll(broker, 1000));
	int accepted = accept(peer, NULL, NULL);

	assert(accepted >= 0);
	assert(shutdown(accepted, SHUT_WR) == 0);
	assert(mre_socket_broker_poll(broker, 1100));
	assert(closed_handle == (uint32_t)handle);
	begin(MRE_SOCKET_RECEIVE, MRE_SOCKET_LEGACY_TCP, handle);
	request.length = 1;
	assert(exchange(broker) == 0);
	close(accepted);
	close(peer);
}

static void test_dns(struct mre_socket_broker *broker)
{
	begin(MRE_SOCKET_DNS, 0, 0);
	strcpy(request.host, "localhost");
	request.address.family = MRE_SOCKET_IPV4;
	assert(mre_socket_broker_request(broker, &request, 1000));
	for (int i = 0; !replied && i < 1000; ++i) {
		struct timespec delay = { .tv_nsec = 1000000 };
		nanosleep(&delay, NULL);
		assert(mre_socket_broker_poll(broker, 1000 + i));
	}
	assert(replied && response.result == 0 && response.length > 0);
	assert(response.dns[0].family == MRE_SOCKET_IPV4);
	assert(response.dns[0].bytes[0] == 127);
}

static void test_tls(struct mre_socket_broker *broker, const char *port,
		     const char *host, const char *ca, bool success)
{
	begin(MRE_SOCKET_TLS, MRE_SOCKET_LEGACY_TLS, 0);
	request.address.port = (uint16_t)atoi(port);
	strcpy(request.host, host);
	/* Zero-initialized legacy auth must not turn verification off. */
	int handle = exchange(broker);
	assert(handle >= 25);
	if (strcmp(ca, "-")) {
		FILE *file = fopen(ca, "rb");
		assert(file);
		begin(MRE_SOCKET_TLS_CA, MRE_SOCKET_LEGACY_TLS, handle);
		request.length = (uint32_t)fread(request.data, 1,
						 sizeof(request.data), file);
		assert(!ferror(file) && fclose(file) == 0);
		assert(exchange(broker) == 0);
	}
	begin(MRE_SOCKET_TLS_START, MRE_SOCKET_LEGACY_TLS, handle);
	assert(exchange(broker) == 0);
	last_event = 0;
	for (int i = 0; i < 5000; ++i) {
		struct timespec delay = { .tv_nsec = 1000000 };
		assert(mre_socket_broker_poll(broker, 1000 + i));
		if (last_event == MRE_SOCKET_CONNECTED ||
		    last_event == MRE_SOCKET_CERTIFICATE_FAILED ||
		    last_event == MRE_SOCKET_HANDSHAKE_FAILED)
			break;
		nanosleep(&delay, NULL);
	}
	assert(last_event == (success ? MRE_SOCKET_CONNECTED :
					MRE_SOCKET_CERTIFICATE_FAILED));
	if (success) {
		static const char data[] = "accepted TLS data";

		begin(MRE_SOCKET_SEND, MRE_SOCKET_LEGACY_TLS, handle);
		memcpy(request.data, data, sizeof(data));
		request.length = sizeof(data);
		assert(exchange(broker) == sizeof(data));
		begin(MRE_SOCKET_CLOSE, MRE_SOCKET_LEGACY_TLS, handle);
		assert(mre_socket_broker_request(broker, &request, 7000));
		for (int i = 0; !replied && i < 2001; ++i)
			assert(mre_socket_broker_poll(broker, 7000 + i));
		assert(replied && response.result == 0);
	}
}

int main(int argc, char **argv)
{
	struct mre_socket_broker *broker =
		mre_socket_broker_create(receive_reply, receive_event, NULL);

	assert(broker);
	if (argc == 2 && !strcmp(argv[1], "--options")) {
		begin(MRE_SOCKET_OPEN, MRE_SOCKET_BSD, 0);
		int handle = exchange(broker);

		assert(handle >= 0);
		test_options(broker, handle);
		mre_socket_broker_destroy(broker);
		return 0;
	}
	if (argc == 5) {
		test_tls(broker, argv[1], argv[2], argv[3], atoi(argv[4]));
		mre_socket_broker_destroy(broker);
		return 0;
	}
	test_stream(broker);
	test_datagram(broker);
	test_legacy_close(broker);
	test_dns(broker);
	mre_socket_broker_destroy(broker);
	return 0;
}
