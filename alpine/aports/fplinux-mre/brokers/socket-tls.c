/* SPDX-License-Identifier: 0BSD */
#define _POSIX_C_SOURCE 200809L
#include "socket-tls.h"
#include "../ipc/mre-socket.h"
#include "fplinux-tls-fd.h"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define TLS_RECORD_BYTES 16384U

struct mre_socket_tls {
	mbedtls_entropy_context entropy;
	mbedtls_ctr_drbg_context rng;
	mbedtls_ssl_config config;
	mbedtls_ssl_context ssl;
	mbedtls_x509_crt ca;
	char *host;
	int fd;
	short handshake_events, read_events, write_events;
	uint8_t incoming[TLS_RECORD_BYTES];
	size_t incoming_start, incoming_end;
	int incoming_status;
	uint8_t *outgoing;
	size_t outgoing_length;
	bool started, established, eof;
};

static short retry_events(int result)
{
	if (result == MBEDTLS_ERR_SSL_WANT_READ)
		return POLLIN;
	if (result == MBEDTLS_ERR_SSL_WANT_WRITE)
		return POLLOUT;
	return 0;
}

struct mre_socket_tls *mre_socket_tls_create(const char *host, int auth)
{
	struct mre_socket_tls *tls = calloc(1, sizeof(*tls));

	if (!tls)
		return NULL;
	tls->host = strdup(host);
	if (!tls->host) {
		free(tls);
		return NULL;
	}
	/* Legacy callers pass an auth mode, but must not disable verification. */
	(void)auth;
	tls->fd = -1;
	mbedtls_entropy_init(&tls->entropy);
	mbedtls_ctr_drbg_init(&tls->rng);
	mbedtls_ssl_config_init(&tls->config);
	mbedtls_ssl_init(&tls->ssl);
	mbedtls_x509_crt_init(&tls->ca);
	return tls;
}

void mre_socket_tls_destroy(struct mre_socket_tls *tls)
{
	if (!tls)
		return;
	mbedtls_ssl_free(&tls->ssl);
	mbedtls_ssl_config_free(&tls->config);
	mbedtls_ctr_drbg_free(&tls->rng);
	mbedtls_entropy_free(&tls->entropy);
	mbedtls_x509_crt_free(&tls->ca);
	free(tls->outgoing);
	free(tls->host);
	free(tls);
}

int mre_socket_tls_load_ca(struct mre_socket_tls *tls, const uint8_t *data,
			   size_t length)
{
	if (tls->started || !length)
		return -0x1800;
	mbedtls_x509_crt chain;
	int result;

	mbedtls_x509_crt_init(&chain);
	if (length >= 10 && !memcmp(data, "-----BEGIN", 10)) {
		uint8_t *pem = malloc(length + 1);

		if (!pem)
			return -0x1000;
		memcpy(pem, data, length);
		pem[length] = 0;
		result = mbedtls_x509_crt_parse(&chain, pem, length + 1);
		free(pem);
	} else {
		result = mbedtls_x509_crt_parse_der(&chain, data, length);
	}
	if (result) {
		mbedtls_x509_crt_free(&chain);
		return -0x0060;
	}
	mbedtls_x509_crt_free(&tls->ca);
	tls->ca = chain;
	return 0;
}

static int socket_send(void *context, const unsigned char *data, size_t length)
{
	struct mre_socket_tls *tls = context;
	return fplinux_tls_fd_send(tls->fd, data, length,
				   MBEDTLS_ERR_SSL_INTERNAL_ERROR);
}

static int socket_receive(void *context, unsigned char *data, size_t length)
{
	struct mre_socket_tls *tls = context;
	return fplinux_tls_fd_receive(tls->fd, data, length,
				      MBEDTLS_ERR_SSL_INTERNAL_ERROR);
}

int mre_socket_tls_start(struct mre_socket_tls *tls, int fd,
			 struct mbedtls_x509_crt *system_ca)
{
	static const unsigned char personalization[] = "fplinux MRE TLS";

	tls->fd = fd;
	tls->started = true;
	if (mbedtls_ctr_drbg_seed(&tls->rng, mbedtls_entropy_func,
				  &tls->entropy, personalization,
				  sizeof(personalization)) ||
	    mbedtls_ssl_config_defaults(&tls->config, MBEDTLS_SSL_IS_CLIENT,
					MBEDTLS_SSL_TRANSPORT_STREAM,
					MBEDTLS_SSL_PRESET_DEFAULT))
		return MRE_SOCKET_HANDSHAKE_FAILED;
	mbedtls_ssl_conf_authmode(&tls->config, MBEDTLS_SSL_VERIFY_REQUIRED);
	mbedtls_ssl_conf_ca_chain(&tls->config,
				  tls->ca.raw.p ? &tls->ca : system_ca, NULL);
	mbedtls_ssl_conf_min_tls_version(&tls->config,
					 MBEDTLS_SSL_VERSION_TLS1_2);
	mbedtls_ssl_conf_rng(&tls->config, mbedtls_ctr_drbg_random, &tls->rng);
	if (mbedtls_ssl_setup(&tls->ssl, &tls->config) ||
	    mbedtls_ssl_set_hostname(&tls->ssl, tls->host))
		return MRE_SOCKET_HANDSHAKE_FAILED;
	mbedtls_ssl_set_bio(&tls->ssl, tls, socket_send, socket_receive, NULL);
	tls->handshake_events = POLLOUT;
	return 0;
}

int mre_socket_tls_verify(const struct mre_socket_tls *tls)
{
	if (!tls->started)
		return -0x1800;
	uint32_t flags = mbedtls_ssl_get_verify_result(&tls->ssl);

	if (flags == UINT32_MAX)
		return -0x1800;
	int result = 0;
	if (flags &
	    (MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE))
		result |= 0x01;
	if (flags & MBEDTLS_X509_BADCERT_REVOKED)
		result |= 0x02;
	if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH)
		result |= 0x04;
	if (flags &
	    ~(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE |
	      MBEDTLS_X509_BADCERT_REVOKED | MBEDTLS_X509_BADCERT_CN_MISMATCH |
	      MBEDTLS_X509_BADCERT_SKIP_VERIFY))
		result |= 0x08;
	return result;
}

int mre_socket_tls_handshake(struct mre_socket_tls *tls)
{
	int result = mbedtls_ssl_handshake(&tls->ssl);

	tls->handshake_events = retry_events(result);
	if (tls->handshake_events)
		return 0;
	if (!result) {
		tls->established = true;
		return MRE_SOCKET_CONNECTED;
	}
	if (result == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED ||
	    result == MBEDTLS_ERR_SSL_CA_CHAIN_REQUIRED ||
	    mre_socket_tls_verify(tls) > 0)
		return MRE_SOCKET_CERTIFICATE_FAILED;
	return MRE_SOCKET_HANDSHAKE_FAILED;
}

short mre_socket_tls_events(const struct mre_socket_tls *tls, short events)
{
	if (!tls->established)
		return tls->handshake_events;
	short needed = tls->write_events;

	if (events & POLLIN)
		needed |= tls->read_events ? tls->read_events : POLLIN;
	if ((events & POLLOUT) && !tls->outgoing)
		needed |= POLLOUT;
	return needed;
}

static int read_record(struct mre_socket_tls *tls, uint8_t *data, size_t length)
{
	int result = mbedtls_ssl_read(&tls->ssl, data, length);

	tls->read_events = retry_events(result);
	if (result == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
		tls->read_events = POLLIN;
	if (tls->read_events)
		return MRE_SOCKET_WOULD_BLOCK;
	if (result == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
		return 0;
	return result < 0 ? MRE_SOCKET_PIPE : result;
}

int mre_socket_tls_read(struct mre_socket_tls *tls, uint8_t *data,
			size_t length)
{
	if (!tls->established)
		return MRE_SOCKET_NOT_CONNECTED;
	if (!length || tls->eof)
		return 0;
	if (tls->incoming_status)
		return tls->incoming_status;
	size_t buffered = tls->incoming_end - tls->incoming_start;

	if (!buffered)
		return read_record(tls, data, length);
	if (length > buffered)
		length = buffered;
	memcpy(data, tls->incoming + tls->incoming_start, length);
	tls->incoming_start += length;
	return (int)length;
}

/* A pending TLS record retains the same bytes and address across WANT_*
 * retries. The call reports the bytes accepted into that one record. */
int mre_socket_tls_write(struct mre_socket_tls *tls, const uint8_t *data,
			 size_t length)
{
	if (!tls->established)
		return MRE_SOCKET_NOT_CONNECTED;
	if (!length)
		return 0;
	if (tls->outgoing)
		return MRE_SOCKET_WOULD_BLOCK;
	if (length > TLS_RECORD_BYTES)
		length = TLS_RECORD_BYTES;
	int limit = mbedtls_ssl_get_max_out_record_payload(&tls->ssl);

	if (limit <= 0)
		return MRE_SOCKET_PIPE;
	if (length > (size_t)limit)
		length = (size_t)limit;
	tls->outgoing = malloc(length);
	if (!tls->outgoing)
		return MRE_SOCKET_LIMIT;
	memcpy(tls->outgoing, data, length);
	tls->outgoing_length = length;
	int result = mbedtls_ssl_write(&tls->ssl, tls->outgoing, length);

	tls->write_events = retry_events(result);
	if (tls->write_events)
		return (int)length;
	free(tls->outgoing);
	tls->outgoing = NULL;
	return result < 0 ? MRE_SOCKET_PIPE : result;
}

int mre_socket_tls_flush(struct mre_socket_tls *tls, short events)
{
	if (!tls->outgoing ||
	    !(events & (tls->write_events | POLLERR | POLLHUP)))
		return 0;
	int result = mbedtls_ssl_write(&tls->ssl, tls->outgoing,
				       tls->outgoing_length);

	tls->write_events = retry_events(result);
	if (tls->write_events)
		return 0;
	free(tls->outgoing);
	tls->outgoing = NULL;
	return result == (int)tls->outgoing_length ? 0 : MRE_SOCKET_PIPE;
}

bool mre_socket_tls_has_pending(const struct mre_socket_tls *tls)
{
	return tls->outgoing != NULL;
}

short mre_socket_tls_ready(struct mre_socket_tls *tls, short requested,
			   short events)
{
	short ready = 0;
	short read_events = tls->read_events ? tls->read_events : POLLIN;

	/* Socket readability may contain only TLS handshake messages. Read one
	 * record ahead to notify the guest of application data or closure. */
	if ((requested & POLLIN) && tls->incoming_start == tls->incoming_end &&
	    !tls->eof && !tls->incoming_status &&
	    ((events & (read_events | POLLERR | POLLHUP)) ||
	     mbedtls_ssl_check_pending(&tls->ssl))) {
		int result =
			read_record(tls, tls->incoming, sizeof(tls->incoming));

		if (result > 0) {
			tls->incoming_start = 0;
			tls->incoming_end = (size_t)result;
		} else if (result == 0) {
			tls->eof = true;
		} else if (result != MRE_SOCKET_WOULD_BLOCK) {
			tls->incoming_status = result;
		}
	}
	if (tls->incoming_start != tls->incoming_end)
		ready |= POLLIN;
	if (tls->eof)
		ready |= POLLHUP;
	if (tls->incoming_status || (events & POLLERR && !(requested & POLLIN)))
		ready |= POLLERR;
	if (!tls->outgoing && events & POLLOUT)
		ready |= POLLOUT;
	return ready;
}

int mre_socket_tls_shutdown(struct mre_socket_tls *tls)
{
	if (!tls->established)
		return 0;
	if (mre_socket_tls_flush(tls, POLLIN | POLLOUT) < 0)
		return MRE_SOCKET_PIPE;
	if (tls->outgoing)
		return MRE_SOCKET_WOULD_BLOCK;
	int result = mbedtls_ssl_close_notify(&tls->ssl);

	if (retry_events(result))
		return MRE_SOCKET_WOULD_BLOCK;
	return result ? MRE_SOCKET_PIPE : 0;
}
